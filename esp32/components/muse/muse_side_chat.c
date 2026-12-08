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

#include "muse_side_chat.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "nvs.h"
#include "sdkconfig.h"

static const char *TAG = "muse_side_chat";

#define NS "muse_side"
#define KEY_ID "id"
#define KEY_ON "on"

#if CONFIG_MUSE_SIDE_CHAT

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static bool s_loaded;
static bool s_on;
static char s_id[MUSE_SIDE_CHAT_ID_LEN + 1];
static uint32_t s_gen;

static bool valid(const char *id)
{
    if (strlen(id) != MUSE_SIDE_CHAT_ID_LEN) return false;
    for (int i = 0; i < MUSE_SIDE_CHAT_ID_LEN; i++) {
        char c = id[i];
        bool dash = i == 8 || i == 13 || i == 18 || i == 23;
        if (dash ? c != '-' : !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

static void make_id(char *out)
{
    uint8_t b[16];
    esp_fill_random(b, sizeof(b));
    b[6] = (b[6] & 0x0f) | 0x40;   /* version 4 */
    b[8] = (b[8] & 0x3f) | 0x80;   /* RFC 4122 variant */
    snprintf(out, MUSE_SIDE_CHAT_ID_LEN + 1,
             "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", b[0], b[1], b[2], b[3],
             b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
}

static void save(const char *id, bool on)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGW(TAG, "can't save the side chat");
        return;
    }
    nvs_set_str(h, KEY_ID, id);
    nvs_set_u8(h, KEY_ON, on);
    nvs_commit(h);
    nvs_close(h);
}

/* Session task or console: NVS outside the lock, state inside it. */
static void load(void)
{
    if (s_loaded) return;
    char id[MUSE_SIDE_CHAT_ID_LEN + 1] = "";
    uint8_t on = 1;
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        size_t n = sizeof(id);
        if (nvs_get_str(h, KEY_ID, id, &n) != ESP_OK) id[0] = '\0';
        nvs_get_u8(h, KEY_ON, &on);
        nvs_close(h);
    }
    bool made = !valid(id);
    if (made) {
        make_id(id);
        save(id, on);
    }
    taskENTER_CRITICAL(&s_lock);
    if (!s_loaded) {
        memcpy(s_id, id, sizeof(s_id));
        s_on = on;
        s_loaded = true;
    }
    taskEXIT_CRITICAL(&s_lock);
    ESP_LOGI(TAG, "%s side chat %s (%s)", made ? "new" : "saved", id, on ? "on" : "off");
}

bool muse_side_chat_current(char *out)
{
    load();
    taskENTER_CRITICAL(&s_lock);
    bool on = s_on;
    memcpy(out, on ? s_id : "", on ? sizeof(s_id) : 1);
    taskEXIT_CRITICAL(&s_lock);
    return on;
}

uint32_t muse_side_chat_generation(void)
{
    taskENTER_CRITICAL(&s_lock);
    uint32_t g = s_gen;
    taskEXIT_CRITICAL(&s_lock);
    return g;
}

void muse_side_chat_set_on(bool on)
{
    load();
    char id[MUSE_SIDE_CHAT_ID_LEN + 1];
    taskENTER_CRITICAL(&s_lock);
    bool changed = s_on != on;
    s_on = on;
    s_gen += changed;
    memcpy(id, s_id, sizeof(id));
    taskEXIT_CRITICAL(&s_lock);
    if (changed) save(id, on);
}

void muse_side_chat_new(void)
{
    load();
    char id[MUSE_SIDE_CHAT_ID_LEN + 1];
    make_id(id);
    taskENTER_CRITICAL(&s_lock);
    memcpy(s_id, id, sizeof(s_id));
    bool on = s_on;
    s_gen++;
    taskEXIT_CRITICAL(&s_lock);
    save(id, on);
    ESP_LOGI(TAG, "new side chat %s", id);
}

void muse_side_chat_status(char *out, size_t cap)
{
    load();
    taskENTER_CRITICAL(&s_lock);
    bool on = s_on;
    char id[MUSE_SIDE_CHAT_ID_LEN + 1];
    memcpy(id, s_id, sizeof(id));
    taskEXIT_CRITICAL(&s_lock);
    snprintf(out, cap, "@side_chat {\"built\":true,\"on\":%s,\"session_id\":\"%s\"}", on ? "true" : "false", id);
}

#else   /* the main chat only */

bool muse_side_chat_current(char *out)
{
    out[0] = '\0';
    return false;
}
uint32_t muse_side_chat_generation(void) { return 0; }
void muse_side_chat_set_on(bool on) { (void)on; }
void muse_side_chat_new(void) {}
void muse_side_chat_status(char *out, size_t cap)
{
    (void)TAG;
    snprintf(out, cap, "@side_chat {\"built\":false,\"on\":false,\"session_id\":\"\"}");
}

#endif
