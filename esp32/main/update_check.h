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
 * Firmware updates from the owner's own website (CONFIG_MUSE_UPDATE_CHECK).
 *
 * The device fetches a small JSON file over https, e.g.
 *   {"version": "1.0.0+gabc1234", "url": "muse-gadget.bin"}
 * ("url" absolute https, or relative to the JSON's address), a while after
 * boot, every CONFIG_MUSE_UPDATE_CHECK_HOURS, and on >update.check. When the
 * version differs from the running one and Muse is idle, it installs the
 * image with ota_start (https only, this board's image only, signature
 * checked against the key the running firmware was signed with) and
 * restarts; a new image that doesn't come up is rolled back.
 *
 * Console: >update (status), >update.url=https://... (saved; empty clears),
 * >update.check (check now).
 */

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void update_check_start(void);
/* A console line without its '>': true when it was an update command. */
bool update_check_console(const char *line);
/* From Bluetooth (muse_ble.c checks the bond and the window): cmd
 * "update.url" (value: the latest.json address, empty clears) or
 * "update.check". "ok" or what was wrong; NULL for any other cmd. A new
 * address is checked at once. */
const char *update_check_ble(const char *cmd, const char *value);
/* Whether an update address is saved. False in a build without the check. */
bool update_check_status(bool *url_set);

#ifdef __cplusplus
}
#endif
