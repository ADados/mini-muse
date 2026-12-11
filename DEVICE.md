# Mini Muse speaker: how it works

A hand-off for another AI agent. Written 2026-12-09. Describes the device as it
runs today (firmware commit `e981fe9` on branch `speaker-board`; the board itself
still runs `d032bf7` until the next USB flash).

## What it is

A small voice assistant for the owner's Muse account (Meta's Muse assistant). You say
"Hey Muse" (or "Hi Muse"), ask a question, and Muse answers out loud through the
speaker. After the answer it keeps listening for a few seconds so you can
continue the conversation without the wake word. Every conversation goes into
one dedicated **side chat** in the Muse app, not the main chat.

## Hardware

**Waveshare ESP32-S3-AUDIO-Board** (sold as an "AI smart speaker"). No screen.
Note: `CLAUDE.md` in this folder still describes an older target (the
ESP32-S3-Touch-AMOLED-1.75C, helper `s3`). That is out of date: the real board is
this one. Never build or flash the `s3` profile on it.

| Part | Detail |
|---|---|
| MCU | ESP32-S3, 8 MB PSRAM, USB Serial/JTAG (shows as `/dev/cu.usbmodem2101` on the owner's Mac; check `ls /dev/cu.usb*`) |
| Speaker codec | ES8311 at I2C 0x18, I2S1 DOUT GPIO16 |
| Mics | ES7210 at I2C 0x40 (two mics), I2S1 DIN GPIO15 |
| I2S clocks | MCLK 12, BCLK 13, WS 14 |
| I2C | SDA 11, SCL 10 |
| I/O expander | TCA9555 at 0x20. P10 = speaker amp enable (active high, kept on all the time). P11-P13 = KEY1-KEY3 (active low) |
| LEDs | Ring of 7 WS2812 on GPIO38, colour order **RGB** (not GRB) |
| Buttons | BOOT (GPIO0) and KEY1 are both the talk button (push-to-talk). KEY2 is an auxiliary button. Holding the button 5 s resets pairing/setup |

LED ring: green = idle and connected; other colours/pulses show listening,
thinking, speaking, setup.

## Software

- Firmware: Meta's **Muse Gadget SDK** (`~/development/muse-gadget-sdk`, ESP32
  part in `esp32/`). Read `esp32/AGENTS.md` there before building; it is the
  authoritative guide.
- Toolchain: ESP-IDF v6.0.3 at `~/esp/esp-idf-v6`, Apple Silicon Mac.
- Board profile `waveshare-s3-audio`, helper name `s3audio`, board config in
  `esp32/devices/sdkconfig.muse-waveshare-s3-audio`, board driver
  `esp32/components/muse/boards/board_waveshare_s3_audio.c`.
- The running build includes the wake word, so its build directory is
  `esp32/build-muse-waveshare-s3-audio-wakeword`.

### Build and flash (from `~/development/muse-gadget-sdk/esp32`)

```sh
MUSE_WAKEWORD=1 IDF_EXPORT=~/esp/esp-idf-v6/export.sh tools/muse/board.sh build s3audio
MUSE_WAKEWORD=1 IDF_EXPORT=~/esp/esp-idf-v6/export.sh tools/muse/board.sh flash s3audio /dev/cu.usbmodem2101
```

Flashing needs real USB access (no sandbox). Always ask the owner before
flashing and say which firmware goes on.

### Branch history (`speaker-board`, on top of upstream `56592e3`)

| Commit | What it does |
|---|---|
| `b614548`, `211d835` | Upstream PR #262 (unmerged upstream): speaks Muse's replies through the speaker (fetches TTS audio by message id) |
| `8c26c39`, `a751a72` | Speaks voice replies even when they carry zero characters of text, plus test |
| `3895531` | Adds this board (driver, profile, sdkconfig) |
| `2d26a26` | `board.sh flash s3audio` can find the port |
| `5625aea` | Keeps the speaker amp on (it used to be toggled around playback and stayed silent) |
| `b8f69b7` | Lower speech threshold after the wake word (these mics are quiet): `CONFIG_MUSE_WAKEWORD_SPEECH_RMS=128`, 4 s to start talking |
| `8e9d511` | LED ring colour order RGB |
| `1a95d26` | Follow-up listening after each spoken reply |
| `9e7dfbc` | Stops the speaker's own echo from opening a follow-up turn (800 ms delay, needs 200 ms of continuous speech) |
| `f1b361f` | Logs how close each wake word try came (`score burst: ...`) for tuning |
| `73d5e51` | Side chat: all conversations go to the device's own Muse side chat |
| `d032bf7` | Fix: on the turn that creates the side chat, wait for Muse's real answer instead of stopping after a short "let me check" |
| `e981fe9` | Wi-Fi firmware updates from the owner's website (`main/update_check.c`), and builds signed with the owner's own key |

Owner's older edits for the 1.75C board are kept in `git stash` ("my 175c
changes") and in `patches/my-175c-changes.patch`. Do not drop the stash.

## How a conversation works

1. **Wake word.** An on-device model (ExecuTorch, `hey_muse.pte`, the stock
   "Hey Muse" model) scores the mic audio continuously. A window mean over 0.22
   (default sensitivity; 0.13 on High, 0.26 on Low) is a wake. Wake detection
   is weaker in a noisy room; the log line `score burst: peak mean X` shows how
   close a miss came.
2. **Listening.** After the wake, an energy detector waits up to 4 s for speech,
   records while you talk, and stops after a short silence (about 700 ms). With
   no speech it cancels ("wake ignored (no speech followed)"). Pressing the
   talk button does the same thing as push-to-talk.
3. **Sending.** The recording goes to Muse as a WAV voice note over the Link
   connection (an encrypted Noise session to the owner's Muse VM), as
   `POST /chat/stream` with the device's `node_id` and `session_id` = the side
   chat id, asking for a voice reply.
4. **Waiting.** The device follows the chat through `POST /chat/subscribe`
   (NDJSON events). It tracks Muse's "working" status: while Muse works, it
   keeps the turn open; if Muse works past 20 s it frees the device and plays
   the answer when it comes ("Muse has an answer"), for up to 30 min.
5. **Speaking.** For each assistant message it fetches TTS audio
   (`/api/voice/tts-stream`, by message id) and plays it, with captions in the
   log. Expected latency is a few seconds from end of speech to first audio.
6. **Follow-up.** 800 ms after playback ends it listens for 5 s without the
   wake word (`follow-up: listening 5000 ms without the wake word`). Speech of
   at least 200 ms opens the next turn; silence closes the window.

## Side chat

- The device makes a UUID v4 once and keeps it in NVS (namespace `muse_side`).
  Every chat request carries it as `session_id`, and the subscription follows
  it, so the Muse app shows the speaker's conversations in their own side chat.
- Muse creates the side chat at the first message. Until then the subscription
  gets 404 and the device follows the main chat, then switches on that first
  message's acknowledgement.
- Kconfig `CONFIG_MUSE_SIDE_CHAT` (default on only for this board). Code:
  `components/muse/muse_side_chat.c/.h`, body helpers in `muse_chat_priv.h`,
  wiring in `muse_chat_session.cpp`.

Current side chat id: `3bfdd1d2-2a33-4b6c-b605-f0ab39e362d3` (read it with
`>side_chat`).

## Firmware updates

- **USB:** `board.sh flash`, or the device page's Install button
  (`device-page/`, see `REPLIT-SPEC.md`).
- **Wi-Fi:** the speaker reads `latest.json` from the address set with
  `>update.url=https://.../latest.json`, a couple of minutes after boot, every
  6 h and on `>update.check`. If the version differs and the speaker is idle,
  it installs the named `.bin` over https (this board's image only, signature
  checked) and restarts; a failed image rolls back. `>update` shows the
  address and the last result.
- **Signing:** `board.sh` signs with `~/.config/muse/signing_key.pem` (the
  owner's own RSA-3072 key, never in git) when it exists. A device accepts
  Wi-Fi updates only when they're signed with the same key as the firmware it
  runs, so moving from the SDK's dev key to the owner's key needs one USB flash.
- **Publishing:** build, run `publish-update.sh` (refuses builds not signed
  with the owner's key), upload `device-page/firmware/` to the website.

## Bluetooth settings

Firmware f49170e and later. The speaker has no screen, so it talks instead:
- Double-press KEY2: Bluetooth setup turns on and the speaker says "Bluetooth
  setup is on" (double-press again: "... off"). It advertises as
  `MuseGadget-XXXXXX` until the next restart.
- The first connection pairs with a six-digit passkey (LE Secure Connections).
  The speaker reads the code aloud twice; the computer or phone asks for it.
  The spoken prompts are recorded into the firmware
  (`components/muse/prompts/voice_prompts.pcm`, made with
  `tools/muse/make_voice_prompts.py` on a Mac), so they work offline.
- Settings service `4d757365-0001-4000-8000-6a6f6c6c7900`: write `key=value`
  lines to `...0002...`; read JSON status from `...0003...`, which also
  notifies `<cmd>: <result>` after each write.
- Wi-Fi (`wifi.ssid=`, `wifi.pass=`, `wifi.connect`, `wifi.forget`) is accepted
  only over the bonded link and, once the speaker is set up, only within 10
  minutes of the double-press. Otherwise the answer is
  `error: locked: turn on Phone setup, or reset pairing`. Volume and speaker
  on/off work any time over the bond.
- The Muse token is never accepted over Bluetooth: USB only.
- Kconfig: `CONFIG_MUSE_VOICE_PROMPTS`, `CONFIG_MUSE_BLE_WIFI_WRITES` (both on
  for this board).
- The device page's "Bluetooth settings" section does all of this from Chrome
  or Edge.

## Serial console

Lines starting with `>` sent to the USB serial port are commands; replies start
with `@`. Opening the port normally can reset the board: clear HUPCL (or use
`tools/muse/chat.py`) if you only want to read.

```sh
printf '>wake\n' > /dev/cu.usbmodem2101          # wake word status
printf '>wake.on\n' > /dev/cu.usbmodem2101       # turn wake word on (needed after a setup reset)
printf '>wake.off\n' > /dev/cu.usbmodem2101
printf '>side_chat\n' > /dev/cu.usbmodem2101     # show side chat id and on/off
printf '>side_chat=new\n' > /dev/cu.usbmodem2101 # start a fresh side chat
printf '>side_chat=off\n' > /dev/cu.usbmodem2101 # back to the main chat (=on to return)
printf '>setup.reset\n' > /dev/cu.usbmodem2101   # forget Wi-Fi/pairing, re-pair in the Muse app
printf '>update\n' > /dev/cu.usbmodem2101        # update address and last check (>update.check, >update.url=)
```

Status without resetting: `python3 tools/muse/chat.py --port /dev/cu.usbmodem2101 --status`.

## Account, token, Wi-Fi

- The device needs the owner's **SDK token** (`mgst_...`, from gadgets.muse.ai >
  Account > SDK tokens). It belongs to the owner: never print it, log it, put it
  in a tracked file or commit it. The owner sends it themselves:
  `read -s T; printf '>sdk_token=%s\n' "$T" > /dev/cu.usbmodem2101; set -e T`
  (the owner's shell is fish: `set -e`, not `unset`). The device answers
  `@sdk_token ok` and restarts.
- Muse records the token only when the device pairs. **Changing account** =
  new token, then hold the button 5 s and pair again in the Muse app on the new
  account, then `>wake.on`. The side chat id stays; the new account creates
  that side chat at the first question.
- **Changing Wi-Fi** = `>setup.reset`, add the gadget again in the Muse app and
  pick the network, press BOOT when asked, then `>wake.on`.

## Known issues and open items

- Wake word misses more in the current, noisier room (noise floor rose about
  10 dB). Options: High sensitivity (`CONFIG_MUSE_WAKEWORD_SENSITIVITY_HIGH`),
  or record what the mic hears to check gain.
- Custom wake word ("Hey Hudhud") is possible but needs training a new model;
  not started.
- End-of-speech silence could be raised from about 700 ms to 1.2 s if it cuts
  people off; not decided.
- How the Muse app lists a side chat the phone didn't create is only known
  from testing, not documented.

## Rules for agents working on this

- Read `esp32/AGENTS.md` in the SDK before building, flashing or monitoring.
- Ask the owner before flashing, pulling code from other forks/unmerged PRs,
  pushing, opening PRs or changing git remotes.
- Keep project notes in `~/development/mini-muse`, not in the SDK clone. Don't
  move the SDK clone (its build directories cache absolute paths).
