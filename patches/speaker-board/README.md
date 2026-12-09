# Speaker board branch (2026-12-08)

Branch `speaker-board`, on upstream `main` at 56592e3:

1. Merge of PR #262 (spoken replies, by Peter Barry, unmerged upstream), with the 3 conflicts against current `main` resolved. Voice notes keep main's `node_id` and `device` fields and ask for `output_modality: "voice"` when the speaker is on.
2. `esp32: speak voice replies that carry no text`: pedroleal6's one-line fix from the PR comments, `(m.len || s_turn.voice)` in `message_done()`.
3. `tests: cover spoken replies in the chat session harness`: a test that fails without the fix and passes with it.
4. `esp32: add the Waveshare ESP32-S3-AUDIO-Board`: new board `s3audio` (profile `waveshare-s3-audio`).

Checked in the cloud: 113 chat and voice-note host tests pass; the board file compiles with no warnings for ESP32-S3 under ESP-IDF v6.0.3. Not checked: a full firmware build (Espressif's component registry is blocked from the cloud), anything on the hardware.

## Get it into the SDK clone on the Mac

Your earlier work is safe: `spoken-replies` and the "my 175c changes" stash are untouched by this.

```sh
cd ~/development/muse-gadget-sdk
git fetch origin main
git fetch /path/to/speaker-board.bundle speaker-board:speaker-board
git checkout speaker-board
```

(`all-in-one.diff` is the same change as one diff against 56592e3.)

## Build

Upstream now asks for ESP-IDF **v6.0.3** (`esp32/AGENTS.md`); CLAUDE.md says v6.0.1 is installed.

```sh
cd esp32
IDF_EXPORT=~/esp/esp-idf-v6/export.sh tools/muse/board.sh build s3audio
MUSE_WAKEWORD=1 IDF_EXPORT=~/esp/esp-idf-v6/export.sh tools/muse/board.sh build s3audio   # with "Hey Muse"
```

Do not flash the `s3` profile on this board: its GPIO15 is the speaker amp pin there but this board's mic data line.

## On the board

- Talk: hold BOOT or KEY1. KEY2 is the aux button.
- LED ring: dim green ready, blue listening, purple spinning thinking, green-cyan pulse speaking, red error, amber pulse offline, blue pulse pairing.
- Wake word: `>wake.on` over serial, then say "Hey Muse", then try "Hi Muse".
- To see the UI on the Mac, uncomment `CONFIG_MUSE_MIRROR=y` in `devices/sdkconfig.muse-waveshare-s3-audio` and run `tools/muse/mirror.py`.

## Unverified guesses to check first on hardware

- Which physical key is KEY1/KEY2/KEY3 (expander P11-P13).
- Mic channel: `mic_slot = 0` (MIC1). If voice notes are silent, try 1 or -1.
- The amp is switched on the TCA9555 only while audio is open; if replies are silent, check the `board` log lines.
