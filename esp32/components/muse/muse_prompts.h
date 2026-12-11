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
 * Short spoken prompts for a board without a screen (CONFIG_MUSE_VOICE_PROMPTS),
 * played without a network: the Bluetooth pairing code read aloud, and
 * Phone setup on/off. prompts/voice_prompts.pcm, made by
 * tools/muse/make_voice_prompts.py (16 kHz mono 16-bit).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    MUSE_PROMPT_DIGIT_0 = 0,   /* ... 9 */
    MUSE_PROMPT_CODE_IS = 10,
    MUSE_PROMPT_SETUP_ON = 11,
    MUSE_PROMPT_SETUP_OFF = 12,
    MUSE_PROMPT_COUNT = 13,
    MUSE_PROMPT_PAUSE = -1,    /* a short gap in a sequence */
};

/* One prompt's samples (n of them), or NULL without prompts in this build. */
const int16_t *muse_prompt(int id, size_t *n);
/* The prompt ids that read code aloud (twice, after "Your Bluetooth code is"),
 * into ids (room for 40); how many. Pure. */
int muse_prompts_code_sequence(uint32_t code, int8_t *ids);
/* Plays a sequence on the voice task (muse_voice.c); false without prompts. */
bool muse_prompts_say(const int8_t *ids, int n);

#ifdef __cplusplus
}
#endif
