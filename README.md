# Mini Muse

A voice assistant speaker built on the Waveshare ESP32-S3-AUDIO-Board and
Meta's Muse Gadget SDK. Say "Hey Muse", ask a question, and Muse answers out
loud; it keeps listening for a follow-up, and its conversations go to their
own side chat in the Muse app.

## What's in this repository

| Where | What |
|---|---|
| `DEVICE.md` | How the device works: hardware, firmware, conversation flow, side chat, console, account, updates. Start here. |
| `REPLIT-SPEC.md` | What the website must do to host the device page and the Wi-Fi updates. |
| `device-page/` | Web page to flash, update and configure the speaker over USB (Chrome/Edge), with the latest signed firmware in `device-page/firmware/muse-waveshare-s3-audio/`. |
| `publish-update.sh` | Copies a new signed build into `device-page/firmware/` for publishing. |
| `patches/` | Earlier edits for the Waveshare AMOLED 1.75C board (not used on this speaker). |
| `CLAUDE.md` | The original project brief for Claude Code (partly out of date: it names the 1.75C board). |
| branch `firmware-source` | The full firmware source: the Muse Gadget SDK with this project's commits (branch `speaker-board` locally). |

## Latest firmware

Version `1.0.0+gf49170e5` (source commit `f49170e` on `firmware-source`):
push-to-talk and "Hey Muse" wake word, spoken replies, follow-up listening,
side chat, Wi-Fi updates from the owner's website. Images are signed with the
owner's own key, which is not in this repository.

## Build from source

```sh
git clone -b firmware-source <this repo> muse-gadget-sdk
cd muse-gadget-sdk/esp32   # see esp32/AGENTS.md; ESP-IDF v6.0.3
MUSE_WAKEWORD=1 IDF_EXPORT=~/esp/esp-idf-v6/export.sh tools/muse/board.sh build s3audio
MUSE_WAKEWORD=1 IDF_EXPORT=~/esp/esp-idf-v6/export.sh tools/muse/board.sh flash s3audio /dev/cu.usbmodem2101
```

Secrets never go in this repository: the Muse SDK token (set on the device
over USB) and the firmware signing key (`~/.config/muse/signing_key.pem`).

The firmware is based on facebookincubator/muse-gadget-sdk (Apache-2.0).
