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
 * Spoken notifications from the owner's website (CONFIG_MUSE_NOTIFY_CHECK).
 *
 * Every CONFIG_MUSE_NOTIFY_CHECK_SECS (or what the server asks for with
 * "next_poll_s") the speaker POSTs its status (battery, Wi-Fi, firmware,
 * and which notifications it played since the last poll) as JSON to the
 * poll address, with "Authorization: Bearer <key>". The answer lists new
 * notifications; each one's audio (MP3, or 16-bit PCM WAV) is fetched and
 * played once the speaker is idle, after a short "ping". The next poll
 * acknowledges it. Format: notify_check_core.h and REPLIT-NOTIFY-SPEC.md.
 *
 * Console:
 *   >notify               status (@notify {...}); the key is never shown
 *   >notify.url=https://  the poll address (saved; empty clears)
 *   >notify.key=SECRET    the device key the site gave (saved; empty clears)
 *   >notify.every=SECS    poll interval, 15..3600 (saved)
 *   >notify.check         poll now
 *   >battery              the battery reading (@battery {...})
 */

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void notify_check_start(void);
/* A console line without its '>': true when it was one of the commands above. */
bool notify_check_console(const char *line);
/* The same settings from Bluetooth (muse_ble.c checks the bond and the
 * window): cmd is "notify.url", "notify.key", "notify.every" or
 * "notify.check", value what followed '='. "ok" or what was wrong; NULL when
 * cmd isn't one of them. */
const char *notify_check_ble(const char *cmd, const char *value);
/* Whether an address and a key are saved (never the key). False in a build
 * without the check. */
bool notify_check_status(bool *url_set, bool *key_set);

#ifdef __cplusplus
}
#endif
