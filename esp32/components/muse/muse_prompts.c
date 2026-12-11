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

#include "muse_prompts.h"

#include <string.h>

#include "sdkconfig.h"

int muse_prompts_code_sequence(uint32_t code, int8_t *ids)
{
    char digits[12];
    int nd = 0;
    do {
        digits[nd++] = (char)(code % 10);
        code /= 10;
    } while (code && nd < 10);
    while (nd < 6) {
        digits[nd++] = 0;   /* a passkey is six digits, leading zeros read too */
    }
    int n = 0;
    ids[n++] = MUSE_PROMPT_CODE_IS;
    ids[n++] = MUSE_PROMPT_PAUSE;
    for (int rep = 0; rep < 2; rep++) {
        for (int i = nd - 1; i >= 0; i--) {
            ids[n++] = (int8_t)digits[i];
            if (i == 3) ids[n++] = MUSE_PROMPT_PAUSE;   /* 123 456 */
        }
        ids[n++] = MUSE_PROMPT_PAUSE;
        ids[n++] = MUSE_PROMPT_PAUSE;
    }
    return n;
}

#if CONFIG_MUSE_VOICE_PROMPTS

extern const uint8_t s_pack_start[] asm("_binary_voice_prompts_pcm_start");
extern const uint8_t s_pack_end[] asm("_binary_voice_prompts_pcm_end");

static uint32_t u32_at(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

const int16_t *muse_prompt(int id, size_t *n)
{
    size_t len = (size_t)(s_pack_end - s_pack_start);
    *n = 0;
    if (len < 8 || memcmp(s_pack_start, "MVP1", 4)) return NULL;
    uint32_t count = u32_at(s_pack_start + 4);
    if (id < 0 || (uint32_t)id >= count || 8 + (size_t)count * 8 > len) return NULL;
    const uint8_t *entry = s_pack_start + 8 + (size_t)id * 8;
    uint32_t off = u32_at(entry), samples = u32_at(entry + 4);
    size_t body = 8 + (size_t)count * 8;
    if (body + ((size_t)off + samples) * 2 > len) return NULL;
    *n = samples;
    return (const int16_t *)(s_pack_start + body) + off;
}

#else

const int16_t *muse_prompt(int id, size_t *n)
{
    (void)id;
    *n = 0;
    return NULL;
}

#endif
