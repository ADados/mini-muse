#!/usr/bin/env bash
# Downloads everything training needs into ../data (about 17 GB). Public
# sources only, no accounts or API keys.
set -euo pipefail
D=$(cd "$(dirname "$0")/.." && pwd)/data
mkdir -p "$D/voices" "$D/neg" "$D/rir" "$D/bg"
HF=https://huggingface.co
# Piper voices (rhasspy/piper-voices, MIT; see HEY_HUDHUD.md for each voice's data).
for v in en/en_US/libritts_r/medium/en_US-libritts_r-medium en/en_GB/vctk/medium/en_GB-vctk-medium \
  en/en_US/arctic/medium/en_US-arctic-medium en/en_US/l2arctic/medium/en_US-l2arctic-medium \
  ar/ar_JO/kareem/medium/ar_JO-kareem-medium ar/ar_JO/kareem/low/ar_JO-kareem-low \
  en/en_US/ryan/high/en_US-ryan-high en/en_US/amy/medium/en_US-amy-medium \
  en/en_GB/alan/medium/en_GB-alan-medium en/en_US/hfc_female/medium/en_US-hfc_female-medium \
  en/en_US/hfc_male/medium/en_US-hfc_male-medium \
  en/en_GB/northern_english_male/medium/en_GB-northern_english_male-medium \
  fa/fa_IR/amir/medium/fa_IR-amir-medium fa/fa_IR/gyro/medium/fa_IR-gyro-medium \
  en/en_US/lessac/high/en_US-lessac-high en/en_GB/semaine/medium/en_GB-semaine-medium; do
  n=$(basename "$v")
  [ -f "$D/voices/$n.onnx" ] || curl -fsSL -o "$D/voices/$n.onnx" "$HF/rhasspy/piper-voices/resolve/main/$v.onnx"
  [ -f "$D/voices/$n.onnx.json" ] || curl -fsSL -o "$D/voices/$n.onnx.json" "$HF/rhasspy/piper-voices/resolve/main/$v.onnx.json"
done
# microWakeWord's negative feature sets (kahrendt/microwakeword).
for f in dinner_party_eval dinner_party no_speech speech; do
  [ -d "$D/neg/$f" ] || { curl -fsSL -o "$D/neg/$f.zip" "$HF/datasets/kahrendt/microwakeword/resolve/main/$f.zip" \
    && unzip -q -o "$D/neg/$f.zip" -d "$D/neg" && rm "$D/neg/$f.zip"; }
done
# Room impulse responses (MIT environmental IRs, 16 kHz) and ESC-50 noise.
curl -fsSL "$HF/api/datasets/davidscripka/MIT_environmental_impulse_responses/tree/main/16khz" |
  python3 -c "import json,sys; [print(f['path']) for f in json.load(sys.stdin)]" | while read -r p; do
  [ -f "$D/rir/$(basename "$p")" ] || curl -fsSL -o "$D/rir/$(basename "$p")" \
    "$HF/datasets/davidscripka/MIT_environmental_impulse_responses/resolve/main/$p"
done
[ -d "$D/bg/ESC-50-master" ] || { curl -fsSL -o "$D/bg/esc50.zip" https://github.com/karolpiczak/ESC-50/archive/master.zip \
  && unzip -q "$D/bg/esc50.zip" -d "$D/bg" && rm "$D/bg/esc50.zip"; }
echo "data ready in $D"
