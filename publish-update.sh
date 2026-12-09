#!/bin/bash
# Puts the latest speaker build into device-page/ for your website:
#   - firmware/muse-waveshare-s3-audio/  the USB installer's files (manifest.json, *.bin)
#   - firmware/muse-waveshare-s3-audio/latest.json  what the speaker checks for Wi-Fi updates
# Refuses a build that isn't signed with your own key (~/.config/muse/signing_key.pem):
# the speaker would refuse it over Wi-Fi anyway.
#
# Build first (from ~/development/muse-gadget-sdk/esp32):
#   MUSE_WAKEWORD=1 IDF_EXPORT=~/esp/esp-idf-v6/export.sh tools/muse/board.sh build s3audio
# Then run this, and upload device-page/firmware/ to your Replit site.
set -euo pipefail

SDK=~/development/muse-gadget-sdk
BUILD=$SDK/esp32/build-muse-waveshare-s3-audio-wakeword
KEY=${MUSE_SIGNING_KEY:-$HOME/.config/muse/signing_key.pem}
OUT=$(cd "$(dirname "$0")" && pwd)/device-page/firmware/muse-waveshare-s3-audio

[ -f "$BUILD/muse-gadget.bin" ] || { echo "no build at $BUILD: build it first" >&2; exit 1; }
[ -r "$KEY" ] || { echo "no signing key at $KEY" >&2; exit 1; }

. ~/esp/esp-idf-v6/export.sh >/dev/null 2>&1
if ! python -m espsecure verify-signature --version 2 --keyfile "$KEY" "$BUILD/muse-gadget.bin" >/dev/null 2>&1; then
    echo "refusing: $BUILD/muse-gadget.bin isn't signed with $KEY" >&2
    exit 1
fi

rm -rf "$OUT"
python3 "$SDK/web-flasher/make_manifest.py" "$BUILD" "$OUT" "Mini Muse speaker" >/dev/null
version=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["version"])' "$OUT/manifest.json")
printf '{"version": "%s", "url": "muse-gadget.bin"}\n' "$version" > "$OUT/latest.json"
echo "published $version to $OUT"
echo "upload device-page/firmware/ to your site; the speaker installs it at its next check (or >update.check)"
