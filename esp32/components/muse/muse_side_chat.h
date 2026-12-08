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
 * The gadget's own Muse side chat (CONFIG_MUSE_SIDE_CHAT): every chat request
 * the voice session sends names it ("session_id"), so the gadget's
 * conversations stay out of the main chat. The id is a UUID made on the
 * gadget and kept in NVS; Muse creates the side chat at its first message.
 * Console: >side_chat, >side_chat=new, >side_chat=on, >side_chat=off.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MUSE_SIDE_CHAT_ID_LEN 36   /* 8-4-4-4-12 hex */

/* The side chat to use now into out (MUSE_SIDE_CHAT_ID_LEN + 1 bytes):
 * true with its id, false (and "") when the gadget uses the main chat. */
bool muse_side_chat_current(char *out);
/* Bumped whenever the chat to use changes (on, off, a new id). */
uint32_t muse_side_chat_generation(void);
void muse_side_chat_set_on(bool on);
void muse_side_chat_new(void);   /* a fresh id: the next message starts a new side chat */
/* @side_chat {...} for the console. */
void muse_side_chat_status(char *out, size_t cap);

#ifdef __cplusplus
}
#endif
