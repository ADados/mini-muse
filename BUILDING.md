# Building the speaker firmware on your own machine

This builds the firmware for the Waveshare ESP32-S3 AI Smart Speaker
(board profile `s3audio`) with the "Hey Hudhud" wake word, from the
`firmware-source` branch. It works on macOS and Linux; on Windows, use WSL
(Ubuntu), because the build script is a bash script.

## 1. One-time setup

On macOS, install the prerequisites:

```sh
brew install cmake ninja dfu-util python@3.12
```

On Linux, install Espressif's
[prerequisites](https://docs.espressif.com/projects/esp-idf/en/v6.0.3/esp32s3/get-started/linux-macos-setup.html).

Install ESP-IDF **v6.0.3** (other versions aren't supported):

```sh
git clone -b v6.0.3 --recursive https://github.com/espressif/esp-idf.git ~/esp/esp-idf-v6
~/esp/esp-idf-v6/install.sh esp32s3
```

Get the source:

```sh
git clone -b firmware-source https://github.com/ADados/mini-muse.git
cd mini-muse/esp32
```

## 2. Your signing key

The speaker only installs Wi-Fi updates signed with your own key. Copy the
key from the machine that has it (Dado-MB-Pro) to the same path on this one,
and keep it private:

```sh
mkdir -p ~/.config/muse && chmod 700 ~/.config/muse
# copy signing_key.pem here, then:
chmod 600 ~/.config/muse/signing_key.pem
```

Or point to it from anywhere with `export MUSE_SIGNING_KEY=/path/to/signing_key.pem`.

Never commit this file or upload it anywhere public. Without it the build
still works, but it is signed with the shared development key
(`dev_signing_key.pem`), so the speaker can be flashed over USB with it but
won't accept it as an over-the-air update.

## 3. Build

From `mini-muse/esp32`:

```sh
MUSE_WAKEWORD=1 IDF_EXPORT=~/esp/esp-idf-v6/export.sh tools/muse/board.sh build s3audio
```

The first build downloads the remaining components (ExecuTorch, ESP-NN, the
audio front end) and takes 10 to 20 minutes; later builds are quicker. The
build prints `signing with ~/.config/muse/signing_key.pem` when your key is
used. The log is in `build-muse-waveshare-s3-audio-wakeword/muse_build.log`.

The output, in `build-muse-waveshare-s3-audio-wakeword/`:

- `muse-gadget.bin`: the signed firmware. This is the file to host for
  over-the-air updates (for example in the Replit app, next to its
  `latest.json`).
- `muse-gadget-unsigned.bin`: the same image without the signature.

## 4. Flash over USB (optional)

Plug the speaker in by USB, then:

```sh
MUSE_WAKEWORD=1 IDF_EXPORT=~/esp/esp-idf-v6/export.sh tools/muse/board.sh flash s3audio
```

It finds the speaker's port by itself (pass the port as a third argument if
several boards are plugged in). Flashing keeps your pairing and Wi-Fi
settings. The boot log should show `Hey Hudhud runner ready`.

## Wake word

The wake word model is `esp32/components/muse_wakeword/models/hey_hudhud.pte`;
its accuracy and data sources are in `models/HEY_HUDHUD.md` there. To retrain
it, see `training/hey_hudhud/README.md`. To go back to "Hey Muse", remove
`CONFIG_MUSE_WAKEWORD_MODEL_HEY_HUDHUD=y` from
`esp32/devices/sdkconfig.muse-waveshare-s3-audio`, delete the build directory's
`sdkconfig` and build again.
