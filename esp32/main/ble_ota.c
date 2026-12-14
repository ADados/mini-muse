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

/*
 * Firmware over the speaker's Bluetooth settings link (CONFIG_MUSE_BLE_OTA).
 *
 * muse_ble.c checks the bond and the Phone setup window, then hands over:
 *   ota.begin=<bytes>   claims the other app slot (ota_claim: one update at a time)
 *   data characteristic each write is <u32 little-endian offset><bytes>, in order
 *   ota.end             verifies (SHA-256 and the owner's signature, in
 *                       esp_ota_end), switches the boot slot and restarts
 *   ota.abort           drops it (a disconnect does too)
 * The image's first bytes are checked before anything is written, as the
 * Wi-Fi update does: an app image, this chip and revision, and this board.
 * ota.end answers "ota.end: ok" or an error on the status characteristic
 * once the check is done; "ok" means the speaker restarts into it.
 *
 * muse_ble.c holds weak stand-ins for these hooks; muse_glue.c calls
 * ble_ota_link() so this object is linked and its definitions win.
 */

#include "sdkconfig.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if CONFIG_MUSE_BLE_OTA

#include "bootloader_common.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "muse_image_id.h"
#include "muse_restart.h"
#include "ota.h"

static const char *TAG = "ble_ota";

void muse_ble_notify_line(const char *line);   /* muse_ble.c */

#define HEAD_ELF_SHA (MUSE_IMAGE_APP_DESC_OFFSET + 144)
#define HEAD_VERSION (MUSE_IMAGE_APP_DESC_OFFSET + 16)

typedef enum { IDLE, RECEIVING, FINISHING } state_t;

static volatile state_t s_state = IDLE;
static uint32_t s_size, s_got;
static const esp_partition_t *s_target;
static esp_ota_handle_t s_handle;
static bool s_writing;            /* esp_ota_begin done */
static uint8_t *s_head;           /* the first MUSE_IMAGE_HEAD_BYTES, until checked */
static uint8_t s_sha[32];
static char s_version[33];
static int64_t s_last_log;

static void drop(const char *why)
{
    if (s_writing) esp_ota_abort(s_handle);
    s_writing = false;
    free(s_head);
    s_head = NULL;
    if (s_state != IDLE) {
        ESP_LOGW(TAG, "Bluetooth update dropped at %u of %u bytes: %s", (unsigned)s_got, (unsigned)s_size, why);
        ota_release(OTA_OWNER_BLE);
    }
    s_state = IDLE;
}

/* The image's head: refused before writing when it isn't this board's. */
static const char *check_head(void)
{
    muse_image_info_t info;
    muse_image_verdict_t v = muse_image_check(s_head, MUSE_IMAGE_HEAD_BYTES, true, &info);
    if (v != MUSE_IMAGE_OK) {
        char who[112];
        muse_image_describe(&info, who, sizeof(who));
        ESP_LOGW(TAG, "Bluetooth update refused: %s (%s)", muse_image_verdict_text(v), who);
        return muse_image_verdict_text(v);
    }
    if (!bootloader_common_check_chip_revision_validity((const esp_image_header_t *)s_head, true)) {
        return "built for another chip revision";
    }
    memcpy(s_sha, s_head + HEAD_ELF_SHA, sizeof(s_sha));
    memcpy(s_version, s_head + HEAD_VERSION, sizeof(s_version) - 1);
    s_version[sizeof(s_version) - 1] = '\0';
    for (char *p = s_version; *p; p++) {
        if (*p < 0x20 || *p > 0x7e || *p == '"') *p = '?';
    }
    s_target = esp_ota_get_next_update_partition(NULL);
    if (!s_target || s_size > s_target->size) return "the image is bigger than the update slot";
    if (esp_ota_begin(s_target, OTA_WITH_SEQUENTIAL_WRITES, &s_handle) != ESP_OK) return "could not start writing";
    s_writing = true;
    if (esp_ota_write(s_handle, s_head, MUSE_IMAGE_HEAD_BYTES) != ESP_OK) return "write failed";
    free(s_head);
    s_head = NULL;
    ESP_LOGI(TAG, "Bluetooth update: %s, %u bytes, into %s", s_version, (unsigned)s_size, s_target->label);
    return NULL;
}

const char *muse_ble_ota_data(const uint8_t *buf, size_t n)
{
    if (s_state != RECEIVING) return "error: send ota.begin first";
    if (n < 5) return "error: short write";
    uint32_t off = (uint32_t)buf[0] | (uint32_t)buf[1] << 8 | (uint32_t)buf[2] << 16 | (uint32_t)buf[3] << 24;
    buf += 4;
    n -= 4;
    if (off != s_got) {
        drop("out of order");
        return "error: out of order";
    }
    if (n > s_size - s_got) {
        drop("past the end");
        return "error: past the end";
    }
    if (s_head && s_got < MUSE_IMAGE_HEAD_BYTES) {
        size_t take = MUSE_IMAGE_HEAD_BYTES - s_got < n ? MUSE_IMAGE_HEAD_BYTES - s_got : n;
        memcpy(s_head + s_got, buf, take);
        s_got += take;
        buf += take;
        n -= take;
        if (s_got == MUSE_IMAGE_HEAD_BYTES) {
            const char *why = check_head();
            if (why) {
                drop(why);
                static char err[80];
                snprintf(err, sizeof(err), "error: refused: %s", why);
                return err;
            }
        }
    }
    if (n) {
        if (esp_ota_write(s_handle, buf, n) != ESP_OK) {
            drop("write failed");
            return "error: write failed";
        }
        s_got += n;
    }
    int64_t now = esp_timer_get_time();
    if (now - s_last_log > 5000000) {
        s_last_log = now;
        ESP_LOGI(TAG, "Bluetooth update: %u of %u bytes", (unsigned)s_got, (unsigned)s_size);
    }
    return NULL;
}

/* esp_ota_end reads the whole image back (SHA-256, then the signature): a
 * second or so, so not on the Bluetooth host's task. */
static void finish_task(void *arg)
{
    (void)arg;
    const char *answer = "ota.end: ok";
    bool ok = false;
    if (!ota_verify_record(s_target->address, s_sha)) {
        answer = "ota.end: error: could not record the update";
    } else {
        esp_err_t err = esp_ota_end(s_handle);   /* the handle is spent either way */
        s_writing = false;
        if (err == ESP_OK) err = esp_ota_set_boot_partition(s_target);
        if (err == ESP_OK) {
            ok = true;
        } else {
            ota_verify_forget();
            ESP_LOGE(TAG, "Bluetooth update failed its check: %s", esp_err_to_name(err));
            answer = err == ESP_ERR_OTA_VALIDATE_FAILED
                         ? "ota.end: error: not signed with this speaker's key, or damaged"
                         : "ota.end: error: could not finish";
        }
    }
    muse_ble_notify_line(answer);
    if (ok) {
        ESP_LOGI(TAG, "Bluetooth update installed %s, restarting", s_version);
        vTaskDelay(pdMS_TO_TICKS(1500));   /* the answer reaches the page first */
        muse_restart(MUSE_RESTART_OTA);
    }
    drop("check failed");
    vTaskDelete(NULL);
}

/* cmd: ota.begin, ota.end or ota.abort. NULL: the answer comes later (ota.end). */
const char *muse_ble_ota_command(const char *cmd, const char *v)
{
    if (!strcmp(cmd, "ota.abort")) {
        if (s_state == RECEIVING) drop("cancelled");
        return "ok";
    }
    if (!strcmp(cmd, "ota.begin")) {
        char *end;
        unsigned long size = strtoul(v, &end, 10);
        if (!*v || *end || size < MUSE_IMAGE_HEAD_BYTES || size > 16ul * 1024 * 1024) return "error: bad size";
        if (s_state == FINISHING) return "error: busy";
        if (s_state == RECEIVING) drop("restarted");
        if (!ota_claim(OTA_OWNER_BLE)) return "error: busy: another update is running";
        s_head = malloc(MUSE_IMAGE_HEAD_BYTES);
        if (!s_head) {
            ota_release(OTA_OWNER_BLE);
            return "error: no memory";
        }
        s_size = (uint32_t)size;
        s_got = 0;
        s_last_log = 0;
        s_state = RECEIVING;
        return "ok";
    }
    if (!strcmp(cmd, "ota.end")) {
        if (s_state != RECEIVING) return "error: send ota.begin first";
        if (s_got != s_size || !s_writing) {
            drop("incomplete");
            return "error: incomplete image";
        }
        s_state = FINISHING;
        if (xTaskCreate(finish_task, "ble_ota", 4096, NULL, 4, NULL) != pdPASS) {
            drop("no task");
            return "error: no memory";
        }
        return NULL;
    }
    return "error: unknown";
}

void muse_ble_ota_disconnected(void)
{
    if (s_state == RECEIVING) drop("Bluetooth disconnected");
}

void ble_ota_link(void)
{
}

#else

void ble_ota_link(void)
{
}

#endif  /* CONFIG_MUSE_BLE_OTA */
