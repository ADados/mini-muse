/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
#include "notify_check.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"

#if CONFIG_MUSE_NOTIFY_CHECK

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "identity.h"
#include "minimp3.h"
#include "muse_audio.h"
#include "muse_lipo.h"
#include "muse_settings.h"
#include "muse_state.h"
#include "muse_voice.h"
#include "muse_wakeword_glue.h"
#include <math.h>
#include "notify_check_core.h"
#include "nvs.h"
#include "wifi_mgr.h"

static const char *TAG = "notify";

#define NS "muse_ntf"
#define KEY_URL "url"
#define KEY_KEY "key"
#define KEY_EVERY "every"
#define KEY_MODE "mode"
#define CHIRP_LISTEN_MS (10 * 1000)   /* after the chirp: "what was that?" without the wake word */
#define DEVICE_KEY_MAX 128
#define BODY_MAX 1024            /* what the speaker sends */
#define ANSWER_MAX 4096          /* what it reads back */
#define AUDIO_MAX (1536 * 1024)  /* one notification's audio file */
#define CLIP_MAX_S 60            /* longest clip played */
#define FIRST_POLL_MS (30 * 1000)
#define AFTER_PLAY_MS (3 * 1000) /* poll again soon: acknowledges what played */
#define IDLE_WAIT_MS (10 * 60 * 1000)

static TaskHandle_t s_task;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static char s_last[112] = "not checked yet";
static char s_last_text[NOTIFY_TEXT_MAX];
static int s_server_next_s;             /* the server's next_poll_s, 0: none */
static notify_ack_t s_acks[NOTIFY_ACK_MAX];
static int s_n_acks;
static char s_seen[8][NOTIFY_ID_MAX];   /* played lately: a repeat is acknowledged, not replayed */
static int s_seen_next;
static int s_played;

static void set_last(const char *fmt, const char *a)
{
    char text[sizeof(s_last)];
    snprintf(text, sizeof(text), fmt, a ? a : "");
    taskENTER_CRITICAL(&s_lock);
    memcpy(s_last, text, sizeof(s_last));
    taskEXIT_CRITICAL(&s_lock);
}

/* ---- settings ---- */

static void load_str(const char *key, char *out, size_t cap, const char *dflt)
{
    out[0] = '\0';
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        size_t n = cap;
        if (nvs_get_str(h, key, out, &n) != ESP_OK) out[0] = '\0';
        nvs_close(h);
    }
    if (!out[0] && dflt) strlcpy(out, dflt, cap);
}

static bool save_str(const char *key, const char *val)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t err = val[0] ? nvs_set_str(h, key, val) : nvs_erase_key(h, key);
    if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err == ESP_OK;
}

static int load_every(void)
{
    int32_t v = 0;
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_i32(h, KEY_EVERY, &v) != ESP_OK) v = 0;
        nvs_close(h);
    }
    return v >= NOTIFY_POLL_MIN_S && v <= NOTIFY_POLL_MAX_S ? (int)v : CONFIG_MUSE_NOTIFY_CHECK_SECS;
}

static bool save_every(int secs)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t err = nvs_set_i32(h, KEY_EVERY, secs);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err == ESP_OK;
}

/* The speaker's own notify.mode: "chirp" (the default) or "speak". */
static int load_mode(void)
{
    char v[8];
    load_str(KEY_MODE, v, sizeof(v), "chirp");
    return !strcmp(v, "speak") ? NOTIFY_MODE_SPEAK : NOTIFY_MODE_CHIRP;
}

/* ---- the Hudhud call ---- */

/* The hoopoe's (hudhud's) "oop-oop-oop": three soft hoots, each falling a
 * little in pitch, with a touch of second harmonic so a small speaker
 * carries it. n samples at MUSE_AUDIO_RATE, heap (the caller hands it on). */
static int16_t *hudhud_call(size_t *n)
{
    const int rate = MUSE_AUDIO_RATE;
    const int note = rate * 150 / 1000, gap = rate * 130 / 1000, notes = 3;
    *n = (size_t)notes * (note + gap);
    int16_t *pcm = heap_caps_calloc(*n, sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!pcm) pcm = calloc(*n, sizeof(int16_t));
    if (!pcm) return NULL;
    const float two_pi = 6.2831853f;
    for (int k = 0; k < notes; k++) {
        float phase = 0;
        int16_t *out = pcm + k * (note + gap);
        for (int i = 0; i < note; i++) {
            float t = (float)i / note;
            float f = 520.0f - 70.0f * t;                    /* a soft fall: "oop" */
            phase += two_pi * f / rate;
            float env = t < 0.12f ? t / 0.12f : t > 0.55f ? (1.0f - t) / 0.45f : 1.0f;
            env *= env;
            float s = sinf(phase) + 0.30f * sinf(2 * phase) + 0.08f * sinf(3 * phase);
            out[i] = (int16_t)(env * s * 0.55f * 32767 / 1.38f);
        }
    }
    return pcm;
}

/* ---- status ---- */

/* The battery now: mV (0 none) and percent (-1 none), from the board's reading. */
static void battery_now(int *mv, int *pct, bool *usb)
{
    muse_power_t p = muse_state_power();
    *mv = p.battery_mv;
    *pct = p.battery_pct >= 0 ? p.battery_pct : p.battery_mv > 0 ? muse_lipo_pct(p.battery_mv) : -1;
    *usb = p.usb;
}

static int rssi_now(void)
{
    wifi_ap_record_t ap;
    return wifi_mgr_is_connected() && esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.rssi : 0;
}

static void add_ack(const char *id, const char *result)
{
    for (int i = 0; i < s_n_acks; i++) {
        if (!strcmp(s_acks[i].id, id)) {
            s_acks[i].result = result;
            return;
        }
    }
    if (s_n_acks == NOTIFY_ACK_MAX) {   /* full: the oldest goes (the server sends it again) */
        memmove(s_acks, s_acks + 1, sizeof(s_acks[0]) * (NOTIFY_ACK_MAX - 1));
        s_n_acks--;
    }
    strlcpy(s_acks[s_n_acks].id, id, NOTIFY_ID_MAX);
    s_acks[s_n_acks++].result = result;
}

static bool seen(const char *id)
{
    for (int i = 0; i < 8; i++) {
        if (s_seen[i][0] && !strcmp(s_seen[i], id)) return true;
    }
    return false;
}

static void remember(const char *id)
{
    strlcpy(s_seen[s_seen_next], id, NOTIFY_ID_MAX);
    s_seen_next = (s_seen_next + 1) % 8;
}

/* ---- http ---- */

/* Same scheme and host: the device key may go along. */
static bool same_origin(const char *a, const char *b)
{
    const char *ea = strchr(a + 8, '/'), *eb = strchr(b + 8, '/');
    size_t la = ea ? (size_t)(ea - a) : strlen(a), lb = eb ? (size_t)(eb - b) : strlen(b);
    return la == lb && !strncmp(a, b, la);
}

static esp_http_client_handle_t open_client(const char *url, esp_http_client_method_t method, const char *key)
{
    esp_http_client_config_t cfg = {
        .url = url,
        .method = method,
        .timeout_ms = 15000,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .max_redirection_count = 3,
        .buffer_size = 2048,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (c && key && key[0]) {
        char auth[DEVICE_KEY_MAX + 8];
        snprintf(auth, sizeof(auth), "Bearer %s", key);
        esp_http_client_set_header(c, "Authorization", auth);
    }
    return c;
}

/* POSTs body to url; the answer (at most ANSWER_MAX - 1 bytes) into answer. The HTTP status, or -1. */
static int post_json(const char *url, const char *key, const char *body, char *answer)
{
    esp_http_client_handle_t c = open_client(url, HTTP_METHOD_POST, key);
    if (!c) return -1;
    esp_http_client_set_header(c, "Content-Type", "application/json");
    int status = -1, len = (int)strlen(body);
    answer[0] = '\0';
    if (esp_http_client_open(c, len) == ESP_OK && esp_http_client_write(c, body, len) == len &&
        esp_http_client_fetch_headers(c) >= 0) {
        status = esp_http_client_get_status_code(c);
        int got = 0, n;
        while (got < ANSWER_MAX - 1 && (n = esp_http_client_read(c, answer + got, ANSWER_MAX - 1 - got)) > 0) {
            got += n;
        }
        answer[got] = '\0';
    }
    esp_http_client_cleanup(c);
    return status;
}

/* GETs url into a new PSRAM buffer (*out, *len); the HTTP status, or -1. */
static int get_audio(const char *url, const char *key, uint8_t **out, size_t *len)
{
    *out = NULL;
    *len = 0;
    esp_http_client_handle_t c = open_client(url, HTTP_METHOD_GET, key);
    if (!c) return -1;
    int status = -1;
    if (esp_http_client_open(c, 0) == ESP_OK) {
        int64_t want = esp_http_client_fetch_headers(c);
        status = esp_http_client_get_status_code(c);
        size_t cap = want > 0 && want <= AUDIO_MAX ? (size_t)want : AUDIO_MAX;
        uint8_t *buf = status == 200 && want <= AUDIO_MAX ? heap_caps_malloc(cap, MALLOC_CAP_SPIRAM) : NULL;
        if (buf) {
            size_t got = 0;
            int n;
            while (got < cap && (n = esp_http_client_read(c, (char *)buf + got, (int)(cap - got))) > 0) {
                got += (size_t)n;
            }
            *out = buf;
            *len = got;
        } else if (status == 200) {
            status = -2;   /* too big, or no memory */
        }
    }
    esp_http_client_cleanup(c);
    return status;
}

/* ---- decoding (on a task with a big PSRAM stack: minimp3 wants ~16 KB) ---- */

typedef struct {
    const uint8_t *in;
    size_t len;
    int16_t *pcm;
    size_t n;
    TaskHandle_t caller;
} decode_job_t;

static void decode_mp3(decode_job_t *job, int16_t *out, size_t cap)
{
    mp3dec_t *dec = heap_caps_malloc(sizeof(mp3dec_t), MALLOC_CAP_SPIRAM);
    int16_t *frame = heap_caps_malloc(MINIMP3_MAX_SAMPLES_PER_FRAME * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    if (dec && frame) {
        mp3dec_init(dec);
        notify_rs_t rs = {0};   /* set by notify_rs_init on the first frame; zeroed to quiet -Wmaybe-uninitialized */
        int rate = 0;
        size_t off = 0;
        while (off < job->len && job->n < cap) {
            mp3dec_frame_info_t info;
            int samples = mp3dec_decode_frame(dec, job->in + off, (int)(job->len - off), frame, &info);
            if (!info.frame_bytes) break;
            off += (size_t)info.frame_bytes;
            if (samples <= 0) continue;
            if (info.channels == 2) {
                for (int k = 0; k < samples; k++) frame[k] = (int16_t)((frame[2 * k] + frame[2 * k + 1]) / 2);
            }
            if (info.hz != rate) {
                rate = info.hz;
                notify_rs_init(&rs, rate, MUSE_AUDIO_RATE);
            }
            job->n += notify_rs_run(&rs, frame, (size_t)samples, out + job->n, cap - job->n);
        }
    }
    free(dec);
    free(frame);
}

static void decode_wav(decode_job_t *job, int16_t *out, size_t cap, size_t data, size_t data_len, int rate, int ch)
{
    int16_t piece[256];
    notify_rs_t rs;
    notify_rs_init(&rs, rate, MUSE_AUDIO_RATE);
    const uint8_t *p = job->in + data;
    size_t frames = data_len / (2u * (unsigned)ch);
    for (size_t i = 0; i < frames && job->n < cap;) {
        size_t m = 0;
        for (; m < 256 && i < frames; m++, i++) {
            const uint8_t *s = p + i * 2u * (unsigned)ch;
            int v = (int16_t)(s[0] | s[1] << 8);
            if (ch == 2) v = (v + (int16_t)(s[2] | s[3] << 8)) / 2;
            piece[m] = (int16_t)v;
        }
        job->n += notify_rs_run(&rs, piece, m, out + job->n, cap - job->n);
    }
}

static void decode_task(void *arg)
{
    decode_job_t *job = arg;
    size_t cap = (size_t)CLIP_MAX_S * MUSE_AUDIO_RATE;
    int16_t *out = heap_caps_malloc(cap * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    if (out) {
        size_t data, data_len;
        int rate, ch;
        if (notify_wav(job->in, job->len, &data, &data_len, &rate, &ch)) {
            decode_wav(job, out, cap, data, data_len, rate, ch);
        } else {
            decode_mp3(job, out, cap);
        }
        if (job->n) {
            job->pcm = out;
        } else {
            free(out);
        }
    }
    xTaskNotifyGive(job->caller);
    vTaskSuspend(NULL);   /* the caller deletes it, which frees the PSRAM stack */
}

/* MP3 or WAV bytes -> mono samples at MUSE_AUDIO_RATE (heap, *pcm), how many; 0 on failure. */
static size_t decode(const uint8_t *in, size_t len, int16_t **pcm)
{
    decode_job_t job = { .in = in, .len = len, .caller = xTaskGetCurrentTaskHandle() };
    TaskHandle_t t;
    if (xTaskCreatePinnedToCoreWithCaps(decode_task, "notify_dec", 24 * 1024, &job, 3, &t, tskNO_AFFINITY,
                                        MALLOC_CAP_SPIRAM) != pdPASS) {
        return 0;
    }
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    vTaskDeleteWithCaps(t);
    *pcm = job.pcm;
    return job.n;
}

/* ---- the poll ---- */

static bool wait_idle(void)
{
    for (int waited = 0; waited < IDLE_WAIT_MS; waited += 1000) {
        if (muse_state_mode(NULL) == MUSE_MODE_IDLE) return true;
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    return false;
}

/* Plays one notification; what to acknowledge it with. */
static const char *play(const notify_item_t *m, const char *poll_url, const char *key)
{
    ESP_LOGI(TAG, "notification %s: \"%s\"%s", m->id, m->text, m->audio[0] ? "" : " (no audio: chime only)");
    taskENTER_CRITICAL(&s_lock);
    strlcpy(s_last_text, m->text, sizeof(s_last_text));
    taskEXIT_CRITICAL(&s_lock);
    if (!muse_settings_speaker_on()) return "muted";
    if ((m->mode ? m->mode : load_mode()) == NOTIFY_MODE_CHIRP) {
        /* Not read out: Muse reads it from the site when asked. */
        if (!wait_idle()) return "failed";
        size_t n;
        int16_t *call = hudhud_call(&n);
        if (!call) return "failed";
        for (int tries = 0;; tries++) {
            muse_wakeword_follow_up_next(CHIRP_LISTEN_MS);
            if (muse_voice_play_clip(call, n, false)) break;
            if (tries > 600) {
                muse_wakeword_follow_up_next(0);
                free(call);
                return "failed";
            }
            vTaskDelay(pdMS_TO_TICKS(500));
        }
        return "chirped";
    }
    int16_t *pcm = NULL;
    size_t n = 0;
    const char *result = "chime";
    if (m->audio[0]) {
        uint8_t *buf;
        size_t len;
        int status = get_audio(m->audio, same_origin(m->audio, poll_url) ? key : NULL, &buf, &len);
        if (status == 200 && buf) {
            n = decode(buf, len, &pcm);
            ESP_LOGI(TAG, "audio: %u bytes -> %.1f s", (unsigned)len, n / (double)MUSE_AUDIO_RATE);
        } else {
            ESP_LOGW(TAG, "audio: HTTP %d from %s", status, m->audio);
        }
        free(buf);
        result = n ? "played" : "failed";
        if (!n && !m->chime) return result;
    }
    if (!wait_idle()) {
        free(pcm);
        return "failed";
    }
    for (int tries = 0; !muse_voice_play_clip(pcm, n, m->chime || !n); tries++) {
        if (tries > 600) {   /* 5 min with another clip queued */
            free(pcm);
            return "failed";
        }
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    return result;
}

/* One poll; how long until the next one, in ms. */
static uint32_t poll_once(void)
{
    uint32_t every = (uint32_t)(s_server_next_s ? s_server_next_s : load_every()) * 1000u;
    char url[UPDATE_URL_MAX], key[DEVICE_KEY_MAX];
    load_str(KEY_URL, url, sizeof(url), CONFIG_MUSE_NOTIFY_URL);
    load_str(KEY_KEY, key, sizeof(key), NULL);
    if (!update_is_https(url)) {
        set_last("no poll address set%s", NULL);
        return every;
    }
    if (!wifi_mgr_is_connected()) {
        set_last("waiting for Wi-Fi%s", NULL);
        return every;
    }
    char *body = malloc(BODY_MAX), *answer = malloc(ANSWER_MAX);
    notify_item_t *items = calloc(NOTIFY_MAX, sizeof(notify_item_t));
    if (!body || !answer || !items) {
        free(body);
        free(answer);
        free(items);
        return every;
    }
    notify_status_t st = {
        .device = identity_ble_name(),
        .firmware = esp_app_get_description()->version,
        .rssi = rssi_now(),
        .uptime_s = (long)(esp_timer_get_time() / 1000000),
        .state = muse_state_mode(NULL) == MUSE_MODE_IDLE ? "idle" : "busy",
        .acks = s_acks,
        .n_acks = s_n_acks,
    };
    battery_now(&st.battery_mv, &st.battery_pct, &st.usb);
    uint32_t next = every;
    if (!notify_body(&st, body, BODY_MAX)) {
        set_last("couldn't build the status%s", NULL);
        goto done;
    }
    int status = post_json(url, key, body, answer);
    if (status == 401 || status == 403) {
        set_last("the site refused the device key (>notify.key=)%s", NULL);
        goto done;
    }
    if (status != 200 && status != 204) {
        char code[16];
        snprintf(code, sizeof(code), "%d", status);
        set_last("couldn't reach the site (HTTP %s)", code);
        ESP_LOGW(TAG, "%s", s_last);
        goto done;
    }
    s_n_acks = 0;   /* the server has them */
    int next_s = 0, n = status == 204 || !answer[0] ? 0 : notify_parse(answer, url, items, NOTIFY_MAX, &next_s);
    s_server_next_s = next_s;
    next = (uint32_t)(next_s ? next_s : load_every()) * 1000u;
    if (n < 0) {
        set_last("the site's answer isn't the JSON expected%s", NULL);
        ESP_LOGW(TAG, "%s: %.120s", s_last, answer);
        goto done;
    }
    if (!n) {
        set_last("no new notifications%s", NULL);
        goto done;
    }
    for (int i = 0; i < n; i++) {
        const char *result = seen(items[i].id) ? "played" : play(&items[i], url, key);
        if (!strcmp(result, "played") || !strcmp(result, "chime") || !strcmp(result, "chirped")) remember(items[i].id);
        add_ack(items[i].id, result);
        s_played++;
        set_last("last notification: %s", result);
    }
    next = AFTER_PLAY_MS;
done:
    free(body);
    free(answer);
    free(items);
    return next;
}

static void poll_task(void *arg)
{
    (void)arg;
    uint32_t wait = FIRST_POLL_MS;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait));
        wait = poll_once();
    }
}

void notify_check_start(void)
{
    if (s_task) return;
    if (xTaskCreate(poll_task, "notify", 7168, NULL, 3, &s_task) != pdPASS) {
        ESP_LOGE(TAG, "couldn't start the notification check");
        s_task = NULL;
    }
}

static void print_battery(void)
{
    int mv, pct;
    bool usb;
    battery_now(&mv, &pct, &usb);
    if (mv > 0) {
        printf("@battery {\"mv\":%d,\"percent\":%d,\"usb\":%s}\n", mv, pct, usb ? "true" : "false");
    } else {
        printf("@battery {\"mv\":null,\"percent\":null,\"usb\":%s,\"note\":\"no reading: the board's battery "
               "divider link (GPIO1) isn't fitted, or no battery\"}\n",
               usb ? "true" : "false");
    }
    fflush(stdout);
}

static void json_safe(char *s)
{
    for (; *s; s++) {
        if (*s == '"' || *s == '\\' || (unsigned char)*s < 0x20) *s = '\'';
    }
}

/* One notify.* setting, from the console or Bluetooth: NULL when it was taken,
 * else what was wrong. "notify" alone (the status) is not a setting. */
static const char *notify_apply(const char *line)
{
    const char *answer = NULL;
    if (!strncmp(line, "notify.url=", 11)) {
        const char *v = line + 11;
        if (v[0] && (!update_is_https(v) || strlen(v) >= UPDATE_URL_MAX || strchr(v, '"'))) {
            answer = "error: the address must start with https://";
        } else if (!save_str(KEY_URL, v)) {
            answer = "error: couldn't save it";
        } else if (s_task) {
            xTaskNotifyGive(s_task);
        }
    } else if (!strncmp(line, "notify.key=", 11)) {
        const char *v = line + 11;
        if (strlen(v) >= DEVICE_KEY_MAX || strpbrk(v, "\" \r\n")) {
            answer = "error: the key must be under 128 characters, no spaces or quotes";
        } else if (!save_str(KEY_KEY, v)) {
            answer = "error: couldn't save it";
        }
    } else if (!strncmp(line, "notify.every=", 13)) {
        int secs = atoi(line + 13);
        if (secs < NOTIFY_POLL_MIN_S || secs > NOTIFY_POLL_MAX_S) {
            answer = "error: 15 to 3600 seconds";
        } else if (!save_every(secs)) {
            answer = "error: couldn't save it";
        }
    } else if (!strncmp(line, "notify.mode=", 12)) {
        const char *v = line + 12;
        if (strcmp(v, "chirp") && strcmp(v, "speak")) {
            answer = "error: chirp or speak";
        } else if (!save_str(KEY_MODE, v)) {
            answer = "error: couldn't save it";
        }
    } else if (!strcmp(line, "notify.check")) {
        if (s_task) xTaskNotifyGive(s_task);
        answer = "checking";
    } else if (strcmp(line, "notify")) {
        answer = "error: unknown; try >notify.url= >notify.key= >notify.every= >notify.mode= >notify.check";
    }
    return answer;
}

const char *notify_check_ble(const char *cmd, const char *value)
{
    if (strncmp(cmd, "notify.", 7)) return NULL;
    const char *answer;
    if (!strcmp(cmd, "notify.check")) {
        answer = notify_apply(cmd);
    } else {
        char line[16 + UPDATE_URL_MAX];
        if (snprintf(line, sizeof(line), "%s=%s", cmd, value) >= (int)sizeof(line)) return "error: too long";
        answer = notify_apply(line);
    }
    return !answer || !strcmp(answer, "checking") ? "ok" : answer;
}

bool notify_check_status(bool *url_set, bool *key_set)
{
    char url[UPDATE_URL_MAX], key[DEVICE_KEY_MAX];
    load_str(KEY_URL, url, sizeof(url), CONFIG_MUSE_NOTIFY_URL);
    load_str(KEY_KEY, key, sizeof(key), NULL);
    *url_set = url[0] != '\0';
    *key_set = key[0] != '\0';
    return true;
}

bool notify_check_console(const char *line)
{
    if (!strcmp(line, "battery")) {
        print_battery();
        return true;
    }
    if (strcmp(line, "notify") && strncmp(line, "notify.", 7)) return false;
    const char *answer = strcmp(line, "notify") ? notify_apply(line) : NULL;
    char url[UPDATE_URL_MAX], key[DEVICE_KEY_MAX], last[sizeof(s_last)], text[NOTIFY_TEXT_MAX];
    load_str(KEY_URL, url, sizeof(url), CONFIG_MUSE_NOTIFY_URL);
    load_str(KEY_KEY, key, sizeof(key), NULL);
    taskENTER_CRITICAL(&s_lock);
    memcpy(last, s_last, sizeof(last));
    memcpy(text, s_last_text, sizeof(text));
    taskEXIT_CRITICAL(&s_lock);
    json_safe(last);
    json_safe(text);
    printf("@notify {\"url\":\"%s\",\"key_set\":%s,\"mode\":\"%s\",\"every_s\":%d,\"server_next_s\":%d,\"played\":%d,"
           "\"last\":\"%s\",\"last_text\":\"%s\"%s%s%s}\n",
           url, key[0] ? "true" : "false", load_mode() == NOTIFY_MODE_SPEAK ? "speak" : "chirp", load_every(), s_server_next_s, s_played, last, text,
           answer ? ",\"answer\":\"" : "", answer ? answer : "", answer ? "\"" : "");
    fflush(stdout);
    return true;
}

#else   /* no notification check in this build */

void notify_check_start(void) {}
const char *notify_check_ble(const char *cmd, const char *value)
{
    (void)cmd;
    (void)value;
    return NULL;
}
bool notify_check_status(bool *url_set, bool *key_set)
{
    *url_set = *key_set = false;
    return false;
}
bool notify_check_console(const char *line)
{
    (void)line;
    return false;
}

#endif
