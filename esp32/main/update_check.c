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

#include "update_check.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"

#if CONFIG_MUSE_UPDATE_CHECK

#include "app.h"
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "muse_state.h"
#include "nvs.h"
#include "ota.h"
#include "update_check_core.h"

static const char *TAG = "update_check";

#define NS "muse_upd"
#define KEY_URL "url"
#define BODY_MAX 1024
#define FIRST_CHECK_MS (2 * 60 * 1000)
#define BUSY_RETRY_MS (60 * 1000)

static TaskHandle_t s_task;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static char s_last[96] = "not checked yet";   /* what the last check found */

static void set_last(const char *fmt, const char *a, const char *b)
{
    char text[sizeof(s_last)];
    snprintf(text, sizeof(text), fmt, a ? a : "", b ? b : "");
    taskENTER_CRITICAL(&s_lock);
    memcpy(s_last, text, sizeof(s_last));
    taskEXIT_CRITICAL(&s_lock);
}

static void load_url(char *out, size_t cap)
{
    out[0] = '\0';
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        size_t n = cap;
        if (nvs_get_str(h, KEY_URL, out, &n) != ESP_OK) out[0] = '\0';
        nvs_close(h);
    }
    if (!out[0]) strlcpy(out, CONFIG_MUSE_UPDATE_URL, cap);
}

static bool save_url(const char *url)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t err = url[0] ? nvs_set_str(h, KEY_URL, url) : nvs_erase_key(h, KEY_URL);
    if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err == ESP_OK;
}

/* GET url into body (at most BODY_MAX - 1 bytes); the HTTP status, or -1. */
static int fetch(const char *url, char *body)
{
    esp_http_client_config_t cfg = {
        .url = url,
        .timeout_ms = 15000,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .max_redirection_count = 3,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return -1;
    int status = -1;
    if (esp_http_client_open(c, 0) == ESP_OK && esp_http_client_fetch_headers(c) >= 0) {
        status = esp_http_client_get_status_code(c);
        int len = 0, n;
        while (len < BODY_MAX - 1 && (n = esp_http_client_read(c, body + len, BODY_MAX - 1 - len)) > 0) {
            len += n;
        }
        body[len] = '\0';
    }
    esp_http_client_cleanup(c);
    return status;
}

static void ota_done(const ota_event_t *ev, void *user)
{
    (void)user;
    static const char *names[] = { "installed %s%s, restarting", "skipped: %s%s", "failed: %s%s",
                                   "refused by this build%s%s", "refused: %s%s", "restarting to install%s%s" };
    const char *fmt = (unsigned)ev->result < 6 ? names[ev->result] : "ended: %s%s";
    if (ev->result == OTA_RESULT_APPLIED) {
        set_last(fmt, ev->new_version, NULL);
    } else {
        set_last(fmt, ev->detail, NULL);
    }
    ESP_LOGI(TAG, "update: %s", s_last);
}

/* One check; how long until the next one, in ms (0: the usual interval). */
static uint32_t check_once(void)
{
    char url[UPDATE_URL_MAX];
    load_url(url, sizeof(url));
    if (!update_is_https(url)) {
        set_last("no update address set%s%s", NULL, NULL);
        return 0;
    }
    if (muse_state_mode(NULL) != MUSE_MODE_IDLE) {
        set_last("waiting: the speaker is busy%s%s", NULL, NULL);
        return BUSY_RETRY_MS;
    }
    char *body = malloc(BODY_MAX);
    if (!body) return BUSY_RETRY_MS;
    int status = fetch(url, body);
    if (status != 200) {
        char code[16];
        snprintf(code, sizeof(code), "%d", status);
        set_last("couldn't read the update file (HTTP %s)%s", code, NULL);
        ESP_LOGW(TAG, "%s", s_last);
        free(body);
        return 0;
    }
    const char *running = esp_app_get_description()->version;
    char version[UPDATE_VERSION_MAX], bin[UPDATE_URL_MAX];
    update_decision_t d = update_decide(body, url, running, version, bin);
    free(body);
    if (d == UPDATE_NONE) {
        set_last("up to date (%s)%s", running, NULL);
        ESP_LOGI(TAG, "%s", s_last);
        return 0;
    }
    if (d == UPDATE_BAD) {
        set_last("the update file isn't right: it needs \"version\" and an https \"url\"%s%s", NULL, NULL);
        ESP_LOGW(TAG, "%s", s_last);
        return 0;
    }
    ESP_LOGI(TAG, "update: %s offered (running %s), installing", version, running);
    set_last("installing %s%s", version, NULL);
    if (!app_start_remote_ota(bin, false, ota_done, NULL)) {
        set_last("waiting: another setup or update is running%s%s", NULL, NULL);
        return BUSY_RETRY_MS;
    }
    return 0;
}

static void check_task(void *arg)
{
    (void)arg;
    uint32_t wait = FIRST_CHECK_MS;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait));
        uint32_t next = check_once();
        wait = next ? next : (uint32_t)CONFIG_MUSE_UPDATE_CHECK_HOURS * 3600u * 1000u;
    }
}

void update_check_start(void)
{
    if (s_task) return;
    if (xTaskCreate(check_task, "update_check", 6144, NULL, 3, &s_task) != pdPASS) {
        ESP_LOGE(TAG, "couldn't start the update check");
        s_task = NULL;
    }
}

const char *update_check_ble(const char *cmd, const char *value)
{
    if (!strcmp(cmd, "update.url")) {
        if (value[0] && (!update_is_https(value) || strlen(value) >= UPDATE_URL_MAX || strchr(value, '"'))) {
            return "error: the address must start with https://";
        }
        if (!save_url(value)) return "error: couldn't save it";
        if (s_task) xTaskNotifyGive(s_task);   /* check the new address now */
        return "ok";
    }
    if (!strcmp(cmd, "update.check")) {
        if (s_task) xTaskNotifyGive(s_task);
        return "ok";
    }
    return NULL;
}

bool update_check_status(bool *url_set)
{
    char url[UPDATE_URL_MAX];
    load_url(url, sizeof(url));
    *url_set = url[0] != '\0';
    return true;
}

bool update_check_console(const char *line)
{
    if (strcmp(line, "update") && strcmp(line, "update.check") && strncmp(line, "update.url=", 11)) {
        return false;
    }
    const char *answer = NULL;
    if (!strncmp(line, "update.url=", 11)) {
        const char *url = line + 11;
        if (url[0] && (!update_is_https(url) || strlen(url) >= UPDATE_URL_MAX || strchr(url, '"'))) {
            answer = "error: the address must start with https://";
        } else if (!save_url(url)) {
            answer = "error: couldn't save it";
        }
    } else if (!strcmp(line, "update.check")) {
        if (s_task) xTaskNotifyGive(s_task);
        answer = "checking";
    }
    char url[UPDATE_URL_MAX], last[sizeof(s_last)];
    load_url(url, sizeof(url));
    taskENTER_CRITICAL(&s_lock);
    memcpy(last, s_last, sizeof(last));
    taskEXIT_CRITICAL(&s_lock);
    for (char *p = last; *p; p++) {
        if (*p == '"' || *p == '\\') *p = '\'';
    }
    printf("@update {\"url\":\"%s\",\"running\":\"%s\",\"last\":\"%s\"%s%s%s}\n", url,
           esp_app_get_description()->version, last, answer ? ",\"answer\":\"" : "", answer ? answer : "",
           answer ? "\"" : "");
    fflush(stdout);
    return true;
}

#else   /* no update check in this build */

void update_check_start(void) {}
const char *update_check_ble(const char *cmd, const char *value)
{
    (void)cmd;
    (void)value;
    return NULL;
}
bool update_check_status(bool *url_set)
{
    *url_set = false;
    return false;
}
bool update_check_console(const char *line)
{
    (void)line;
    return false;
}

#endif
