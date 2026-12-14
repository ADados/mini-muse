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
#pragma once

/*
 * notify_check.c's pure parts, host-tested (tests/test_notify_check.py): the
 * poll's JSON body, the server's answer, WAV reading and a streaming
 * resampler for the spoken notifications.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "update_check_core.h"

#define NOTIFY_MAX 3            /* notifications taken per poll */
#define NOTIFY_ID_MAX 64
#define NOTIFY_TEXT_MAX 240
#define NOTIFY_ACK_MAX 8
#define NOTIFY_POLL_MIN_S 15
#define NOTIFY_POLL_MAX_S 3600

typedef struct {
    char id[NOTIFY_ID_MAX];
    char text[NOTIFY_TEXT_MAX];      /* for the log and the console */
    char audio[UPDATE_URL_MAX];      /* resolved https address, or "" */
    bool chime;                      /* the "ping" first (default true) */
    int mode;                        /* NOTIFY_MODE_*: "mode", or the speaker's setting */
} notify_item_t;

#define NOTIFY_MODE_DEFAULT 0        /* none given: the speaker's notify.mode */
#define NOTIFY_MODE_CHIRP 1          /* the Hudhud call only; Muse reads it when asked */
#define NOTIFY_MODE_SPEAK 2          /* the ping, then the audio */

typedef struct {
    char id[NOTIFY_ID_MAX];
    const char *result;              /* "played", "chime", "chirped", "muted", "failed" */
} notify_ack_t;

typedef struct {
    const char *device;              /* the speaker's name, MuseGadget-XXXXXX */
    const char *firmware;
    int battery_mv;                  /* 0: no reading */
    int battery_pct;                 /* -1: no reading */
    bool usb;                        /* a computer on the USB port */
    int rssi;                        /* 0: not on Wi-Fi */
    long uptime_s;
    const char *state;               /* "idle", "busy" */
    const notify_ack_t *acks;
    int n_acks;
} notify_status_t;

/* The poll's JSON body into out; false when it doesn't fit. */
static inline bool notify_body(const notify_status_t *st, char *out, size_t cap)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "device", st->device ? st->device : "");
    cJSON_AddStringToObject(root, "firmware", st->firmware ? st->firmware : "");
    cJSON *bat = cJSON_AddObjectToObject(root, "battery");
    if (st->battery_mv > 0) {
        cJSON_AddNumberToObject(bat, "mv", st->battery_mv);
    } else {
        cJSON_AddNullToObject(bat, "mv");
    }
    if (st->battery_pct >= 0) {
        cJSON_AddNumberToObject(bat, "percent", st->battery_pct);
    } else {
        cJSON_AddNullToObject(bat, "percent");
    }
    cJSON_AddBoolToObject(bat, "usb", st->usb);
    if (st->rssi) {
        cJSON_AddNumberToObject(root, "wifi_rssi", st->rssi);
    } else {
        cJSON_AddNullToObject(root, "wifi_rssi");
    }
    cJSON_AddNumberToObject(root, "uptime_s", (double)st->uptime_s);
    cJSON_AddStringToObject(root, "state", st->state ? st->state : "idle");
    cJSON *acks = cJSON_AddArrayToObject(root, "ack");
    for (int i = 0; i < st->n_acks; i++) {
        cJSON *a = cJSON_CreateObject();
        cJSON_AddStringToObject(a, "id", st->acks[i].id);
        cJSON_AddStringToObject(a, "result", st->acks[i].result);
        cJSON_AddItemToArray(acks, a);
    }
    bool ok = cJSON_PrintPreallocated(root, out, (int)cap, false);
    cJSON_Delete(root);
    return ok;
}

/*
 * The server's answer, from base (the poll's own address, for relative audio
 * addresses):
 *   {"notifications": [{"id": "...", "text": "...", "audio_url": "...",
 *                       "chime": true, "mode": "chirp"}], "next_poll_s": 60}
 * ("mode" is "chirp" or "speak"; absent or other: the speaker's own setting)
 * Up to max items into items (one without an "id" is skipped; an audio
 * address that isn't https is dropped, so the item plays the chime alone);
 * *next_s gets next_poll_s clamped, or 0 when absent. How many, or -1 when
 * the body isn't such an object.
 */
static inline int notify_parse(const char *body, const char *base, notify_item_t *items, int max, int *next_s)
{
    *next_s = 0;
    cJSON *root = cJSON_Parse(body);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return -1;
    }
    cJSON *next = cJSON_GetObjectItem(root, "next_poll_s");
    if (cJSON_IsNumber(next)) {
        double v = next->valuedouble;
        *next_s = v < NOTIFY_POLL_MIN_S ? NOTIFY_POLL_MIN_S : v > NOTIFY_POLL_MAX_S ? NOTIFY_POLL_MAX_S : (int)v;
    }
    cJSON *list = cJSON_GetObjectItem(root, "notifications");
    if (!cJSON_IsArray(list)) list = NULL;
    int n = 0;
    cJSON *it;
    cJSON_ArrayForEach(it, list)
    {
        if (n >= max) break;
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(it, "id"));
        if (!id || !id[0] || strlen(id) >= NOTIFY_ID_MAX) continue;
        notify_item_t *m = &items[n++];
        memset(m, 0, sizeof(*m));
        strcpy(m->id, id);
        const char *text = cJSON_GetStringValue(cJSON_GetObjectItem(it, "text"));
        if (text) snprintf(m->text, sizeof(m->text), "%s", text);
        const char *audio = cJSON_GetStringValue(cJSON_GetObjectItem(it, "audio_url"));
        if (audio && !update_resolve(base, audio, m->audio, sizeof(m->audio))) m->audio[0] = '\0';
        cJSON *chime = cJSON_GetObjectItem(it, "chime");
        m->chime = !cJSON_IsBool(chime) || cJSON_IsTrue(chime);
        const char *mode = cJSON_GetStringValue(cJSON_GetObjectItem(it, "mode"));
        m->mode = !mode ? NOTIFY_MODE_DEFAULT
                  : !strcmp(mode, "chirp") ? NOTIFY_MODE_CHIRP
                  : !strcmp(mode, "speak") ? NOTIFY_MODE_SPEAK
                                           : NOTIFY_MODE_DEFAULT;
    }
    cJSON_Delete(root);
    return n;
}

/* ---- audio ---- */

static inline uint32_t notify_le(const uint8_t *p, int n)
{
    uint32_t v = 0;
    for (int i = n - 1; i >= 0; i--) v = v << 8 | p[i];
    return v;
}

/*
 * A RIFF/WAVE file of 16-bit PCM (mono or stereo): where its samples start,
 * how many bytes of them, the rate and the channels. False for anything else.
 */
static inline bool notify_wav(const uint8_t *b, size_t len, size_t *data, size_t *data_len, int *rate, int *channels)
{
    if (len < 12 || memcmp(b, "RIFF", 4) || memcmp(b + 8, "WAVE", 4)) return false;
    bool fmt = false;
    size_t off = 12;
    while (off + 8 <= len) {
        uint32_t size = notify_le(b + off + 4, 4);
        const uint8_t *c = b + off + 8;
        if (!memcmp(b + off, "fmt ", 4) && size >= 16 && off + 8 + 16 <= len) {
            int format = (int)notify_le(c, 2), bits = (int)notify_le(c + 14, 2);
            *channels = (int)notify_le(c + 2, 2);
            *rate = (int)notify_le(c + 4, 4);
            if (format != 1 || bits != 16 || *channels < 1 || *channels > 2 || *rate < 8000 || *rate > 48000) {
                return false;
            }
            fmt = true;
        } else if (!memcmp(b + off, "data", 4)) {
            if (!fmt) return false;
            *data = off + 8;
            size_t avail = len - *data;
            *data_len = size > avail ? avail : size;   /* streamed WAVs carry 0xFFFFFFFF */
            *data_len -= *data_len % (2u * (unsigned)*channels);
            return true;
        }
        if (size > len) return false;
        off += 8 + size + (size & 1);
    }
    return false;
}

/* Linear resampler, fed in pieces. */
typedef struct {
    uint32_t step;   /* input samples per output sample, Q16 */
    uint32_t pos;    /* next output's position, Q16, from prev (0) */
    int16_t prev;
    bool started;
} notify_rs_t;

static inline void notify_rs_init(notify_rs_t *r, int in_rate, int out_rate)
{
    r->step = (uint32_t)(((uint64_t)in_rate << 16) / (uint64_t)out_rate);
    r->pos = 0;
    r->prev = 0;
    r->started = false;
}

/* Resamples n samples of in into out (room for cap); how many came out. */
static inline size_t notify_rs_run(notify_rs_t *r, const int16_t *in, size_t n, int16_t *out, size_t cap)
{
    if (!n) return 0;
    if (!r->started) {
        r->prev = in[0];
        r->pos = 1u << 16;   /* the first output is in[0] itself */
        r->started = true;
    }
    size_t k = 0;
    for (;;) {
        size_t idx = r->pos >> 16;   /* x[0] = prev, x[j] = in[j - 1] */
        int frac = (int)(r->pos & 0xFFFF);
        if (k >= cap || idx > n || (idx == n && frac)) break;
        int a = idx ? in[idx - 1] : r->prev, b = idx < n ? in[idx] : a;
        out[k++] = (int16_t)(a + (((b - a) * frac) >> 16));
        r->pos += r->step;
    }
    uint32_t used = (uint32_t)n << 16;
    r->pos = r->pos >= used ? r->pos - used : 0;
    r->prev = in[n - 1];
    return k;
}
