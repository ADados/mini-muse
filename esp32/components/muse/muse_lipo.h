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
 * A single Li-ion cell's rough state of charge from its voltage, for boards
 * that only measure the voltage (an ADC divider, no fuel gauge). Resting
 * voltage; under load or on charge it reads a little off. Pure (host tests).
 */

static inline int muse_lipo_pct(int mv)
{
    static const short curve[][2] = {
        { 4150, 100 }, { 4050, 90 }, { 3970, 80 }, { 3900, 70 }, { 3840, 60 }, { 3790, 50 },
        { 3750, 40 },  { 3710, 30 }, { 3670, 20 }, { 3610, 10 }, { 3500, 5 },  { 3300, 0 },
    };
    if (mv >= curve[0][0]) return 100;
    for (unsigned i = 1; i < sizeof(curve) / sizeof(curve[0]); i++) {
        if (mv >= curve[i][0]) {
            int hi = curve[i - 1][0], lo = curve[i][0];
            return curve[i][1] + (curve[i - 1][1] - curve[i][1]) * (mv - lo) / (hi - lo);
        }
    }
    return 0;
}
