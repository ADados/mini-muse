# Mini Muse speaker: device page

A static web page (HTML + JS + firmware files) for the Mini Muse speaker
(Waveshare ESP32-S3-AUDIO-Board). Made from the Muse Gadget SDK's web flasher.

What it does, in Chrome or Edge on a computer with the speaker plugged in by USB:

- **Install**: flashes the speaker firmware in `firmware/muse-waveshare-s3-audio/`
  (version `1.0.0+ge981fe9e`), then reads the version back to confirm. It never
  erases the device, so Wi-Fi, pairing and the token are kept.
- **SDK token**: sends your Muse SDK token to the speaker over USB. The token
  stays in this browser (only saved if you tick "Remember").
- **Device settings**: shows the speaker's status (Wi-Fi, Muse connection,
  version) and changes volume, speaker on/off, mic gain, the "Hey Muse" wake
  word, and the side chat (new side chat, or back to the main chat).

## Add it to a Replit website

1. Upload this whole folder into your Replit project where static files are
   served, e.g. `public/device/` (Vite/React, Next.js) or `static/device/`
   (Flask). Keep the folder structure as it is.
2. Open `https://<your-site>/device/` (with the trailing slash). Link to it from
   your site's menu.
3. A plain static Repl also works: put the files at the top level and run a
   static server.

Requirements: HTTPS (Replit provides it), Chrome or Edge on desktop (Web Serial).
Safari, Firefox and phones can't talk to USB devices. The page loads ESP Web
Tools from unpkg.com.

## Wi-Fi updates

The speaker checks `firmware/muse-waveshare-s3-audio/latest.json` on your
site a couple of minutes after it starts and every 6 hours. When the version
there differs from what it runs, and it's idle, it downloads `muse-gadget.bin`
over https, checks it's for this board and signed with your key, installs it
and restarts (going back to the old firmware if the new one doesn't start).

Tell the speaker where to look, once (over USB):

```sh
printf '>update.url=https://<your-site>/device/firmware/muse-waveshare-s3-audio/latest.json\n' > /dev/cu.usbmodem2101
```

`>update` shows the address and what the last check found; `>update.check`
checks now.

## Publishing a new firmware

1. Build (from `~/development/muse-gadget-sdk/esp32`):
   `MUSE_WAKEWORD=1 IDF_EXPORT=~/esp/esp-idf-v6/export.sh tools/muse/board.sh build s3audio`
   It signs with your key at `~/.config/muse/signing_key.pem`.
2. Run `~/development/mini-muse/publish-update.sh`. It refuses a build not
   signed with your key, then refreshes `firmware/` here.
3. Upload the `firmware/` folder to your site. The USB installer and the
   speaker's Wi-Fi updates both use it.

Keep `~/.config/muse/signing_key.pem` private and backed up: without it you
can't publish Wi-Fi updates (USB still works).

## Not here yet

- Bluetooth settings (needs a firmware change: the speaker has no screen to
  show the pairing code).
- Seeing the device from anywhere and an "Update now" button (needs the speaker to report to a server).
