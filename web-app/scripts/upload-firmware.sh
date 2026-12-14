#!/bin/bash
# Uploads a signed speaker build to the Mini Muse site and (by default) publishes it.
# Run on the Mac that builds and signs the firmware. The private key never leaves it:
# the site checks the signature with the public key inside the image.
#
#   SITE=https://your-site.example ADMIN_TOKEN=... scripts/upload-firmware.sh [build-dir] [notes]
#
# Env: SITE (default http://localhost:3000), ADMIN_TOKEN (required), PUBLISH=0 to upload only,
#      WITH_USB_PARTS=1 to also send bootloader / partition table / ota data (when they changed).
set -euo pipefail

BUILD=${1:-$HOME/development/muse-gadget-sdk/esp32/build-muse-waveshare-s3-audio-wakeword}
NOTES=${2:-}
SITE=${SITE:-http://localhost:3000}
: "${ADMIN_TOKEN:?set ADMIN_TOKEN (the owner token of the site)}"

APP=$BUILD/muse-gadget.bin
[ -f "$APP" ] || { echo "no build at $APP" >&2; exit 1; }

args=(-F "app=@$APP" --form-string "notes=$NOTES" --form-string "publish=${PUBLISH:-1}")
if [ "${WITH_USB_PARTS:-0}" = 1 ]; then
    args+=(-F "bootloader=@$BUILD/bootloader/bootloader.bin"
           -F "partition_table=@$BUILD/partition_table/partition-table.bin"
           -F "ota_data=@$BUILD/ota_data_initial.bin")
fi

# The token goes in a header read from stdin, so it isn't visible in `ps`.
printf 'Authorization: Bearer %s\n' "$ADMIN_TOKEN" |
    curl -sS --fail-with-body -H @- "${args[@]}" "$SITE/api/firmware"
echo
