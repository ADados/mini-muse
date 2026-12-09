# mini-muse

A small voice assistant on the Waveshare ESP32-S3-Touch-AMOLED-1.75C that
answers out loud in Muse's own voice. Project brief for Claude Code.

## Layout

- `~/development/mini-muse` (this folder): the project home. Notes, patches
  and anything written for this project live here.
- `~/development/muse-gadget-sdk`: the firmware source, a clone of Meta's
  Muse Gadget SDK. All building and flashing happens there. It is listed as
  an additional working directory in `.claude/settings.json`; if it is not
  reachable, ask the owner to run `/add-dir ../muse-gadget-sdk`.
- `patches/my-175c-changes.patch`: a copy of the owner's earlier local edits
  to the SDK (see "Current state").

Paths below that start with `esp32/` are inside the SDK clone.

Read `esp32/AGENTS.md` in the SDK before building, flashing or monitoring.
It is the SDK's own guide for coding agents and is authoritative on
commands. This file only adds what is specific to this project.

Keep project files out of the SDK clone so it stays a clean checkout of
upstream plus the branch being tested. Do not move or rename the SDK clone:
its build directory caches absolute paths.

## Goal

1. Now: push-to-talk, with Muse's reply spoken through the board's speaker.
2. Next: hands-free "Hey Muse" wake word.
3. Later (not started, do not build unasked): a morning news briefing on a
   schedule, conversation history visible on a phone, and a way to reach the
   owner's own tools (MCP servers).

## Hardware and environment

- Board: Waveshare ESP32-S3-Touch-AMOLED-1.75C. Helper name `s3`, profile
  `waveshare-s3-175c`, build directory `esp32/build-muse-waveshare-s3-175c`.
- Serial port when last connected: `/dev/cu.usbmodem101`. Confirm with
  `ls /dev/cu.usb*` before flashing; it can change.
- Host: Apple Silicon Mac. ESP-IDF is at `~/esp/esp-idf-v6`. The SDK expects
  v6.0.1; check `idf.py --version` and say so if it differs.
- Flashing and the serial monitor need real USB access, so they cannot run
  inside a sandbox.

## Current state (as of 2026-12-07)

- In the SDK clone, branch `spoken-replies` is checked out. It is upstream pull request #262
  ("esp32: speak Muse's replies through the speaker"), fetched with
  `git fetch origin pull/262/head:spoken-replies`. The PR is unmerged and
  unreviewed by the maintainers, and it is several weeks behind `main`.
- A build of this branch was started on 2026-12-07. Whether it finished and
  whether it was flashed is unknown: check `/tmp/muse_build_s3.log` and ask
  the owner before assuming either.
- The owner's earlier local edits are saved in `git stash` as
  "my 175c changes" (made on `main`). They conflicted with this branch and
  were NOT reapplied. Do not drop that stash. The same changes are saved in
  `patches/my-175c-changes.patch` in this folder. They are:
  - `esp32/devices/sdkconfig.muse-waveshare-s3-175c`: appended
    `CONFIG_MUSE_REALTIME_VOICE=y` (experimental live voice calls) and
    `CONFIG_MUSE_AVATAR_SYNC=y`.
  - `esp32/tools/muse/avatar.py`: in `build_candidate`, symlinks the
    `protocols`, `portable` and `xplat` siblings into the work directory so
    the avatar build finds them.

## Build and flash

Run from `~/development/muse-gadget-sdk/esp32`:

```sh
IDF_EXPORT=~/esp/esp-idf-v6/export.sh tools/muse/board.sh build s3
IDF_EXPORT=~/esp/esp-idf-v6/export.sh tools/muse/board.sh flash s3 /dev/cu.usbmodem101
```

The build log is `/tmp/muse_build_s3.log`.

## What to do next, in order

1. Run `git status` in the SDK clone and read the end of the build log to see where things
   stand. Finish the build and flash if they are not done.
2. Test one push-to-talk turn with the speaker turned on in the device's
   sound settings. Success is hearing the reply, with captions.
3. If the reply shows no speech: a commenter on PR #262 reported that
   voice-mode turns can return zero characters of text, and `message_done()`
   in `esp32/components/muse/muse_chat_session.cpp` only queues speech when
   the text length is non-zero. His fix was to queue it when
   `(m.len || s_turn.voice)`. Check whether the branch already has this
   before changing anything, then rebuild and retest.
4. Ask the owner whether to restore the two stashed config lines. Add them
   by hand at the end of the board's sdkconfig file; do not `git stash pop`
   (it conflicts). Restore the `avatar.py` fix only if the avatar build
   fails without it.
5. Only after speech works: the wake word. Build with `MUSE_WAKEWORD=1`
   in front of the same helper commands, then turn listening on at the
   device (Sound > Wake word, or `>wake.on` over serial). Upstream has only
   run it on the SenseCAP Watcher and ESP32-S3-BOX-3, so treat this board as
   untested. The community repo `guyverckw/Hey-Muse-esp32-s3` adds it to
   this exact board and is the reference if the stock path fails.

## Rules for this project

- The SDK token (from gadgets.muse.ai, Account > SDK tokens) belongs to the
  owner. Never print it, log it, write it to a tracked file or commit it. If
  the device needs it, ask the owner to set it (`idf.py menuconfig`, or
  `>sdk_token=` over serial).
- Ask before flashing, and say which firmware is about to go on the board.
- Ask before pulling in code from other forks or unmerged pull requests;
  name the source and what it changes.
- Do not push, open pull requests or change git remotes unless asked.
- If the branch will not build against the installed ESP-IDF, stop and
  report the error. The fallbacks are (a) live voice calls on `main` with
  `CONFIG_MUSE_REALTIME_VOICE=y`, or (b) a local text-to-speech server via
  `rafath11/muse-gadget-voice`, which was developed on this board. The owner
  chooses.

## Reference

- Upstream SDK: https://github.com/facebookincubator/muse-gadget-sdk
- Spoken replies PR: https://github.com/facebookincubator/muse-gadget-sdk/pull/262
- Live voice call issue on this board: https://github.com/facebookincubator/muse-gadget-sdk/issues/542
- Expected speech latency from the PR author's test on this board: about
  4.7 s from button release to first audio.
