# What the website needs for the Mini Muse speaker

A spec for whoever builds the website (Replit Agent or a person). The site
hosts a ready-made device page and the speaker's firmware files. The speaker
and the page do all the device work; the site only has to serve the files
correctly. No backend, database or login is needed for this part.

## The device page: what it is and what it does

`/device/` is a finished, self-contained page (`device-page/` in the repo
https://github.com/ADados/mini-muse, also `device-page.zip`). Upload it
as it is: don't rebuild, restyle or rewrite it, and don't move its logic into
the site's own framework. The site only links to it. It has four sections:

| Section | Connection | What the owner can do |
|---|---|---|
| Install | USB cable (Web Serial) | Flash the latest signed firmware to the speaker, without erasing its settings. |
| SDK token | USB cable | Send the Muse SDK token to the speaker. The token stays in the browser and the speaker; never on the site's server. |
| Device settings | USB cable | See the speaker's status and version; change volume, speaker on/off and microphone gain; turn the "Hey Muse" wake word on or off; see or restart the side chat. |
| Bluetooth settings (no cable) | Bluetooth (Web Bluetooth) | Pair with the code the speaker reads aloud, then set the Wi-Fi network and password, see the Wi-Fi status, and set the volume. |

How Bluetooth works for the visitor:
1. Double-press KEY2 on the speaker. It says "Bluetooth setup is on".
2. Click "Connect over Bluetooth" and pick `MuseGadget-...`.
3. The first time, the computer asks for a 6-digit code; the speaker reads it
   out loud twice.
4. Wi-Fi changes are accepted for 10 minutes after the double-press. The Muse
   token is never sent over Bluetooth.

Browsers: Chrome or Edge on a computer for everything. Chrome on Android for
the Bluetooth section only. Safari, Firefox and iPhone can't use this page.

The page's files:

| File | Purpose |
|---|---|
| `index.html` | The page and its styles |
| `flasher-core.js`, `flasher-hooks.js`, `paced-serial.js`, `version-read.js` | USB install and talking to the speaker over USB |
| `sdk-token.js`, `token-memory.js` | The SDK token step |
| `device-settings.js` | The USB settings section |
| `ble-settings.js` | The Bluetooth section |
| `i18n.js` | Page text |
| `boards.json`, `build.json` | Which board and build the page offers |
| `firmware/muse-waveshare-s3-audio/` | The firmware files and `latest.json` |

## 1. Files to host

Upload the folder `device-page/` (from `device-page.zip`) unchanged so it is
served at `/device/`:

```
/device/index.html                 the device page
/device/*.js                       its scripts (ES modules)
/device/boards.json, build.json    page data
/device/README.md                  notes (may be served or not)
/device/firmware/muse-waveshare-s3-audio/
    manifest.json                  USB installer's list of files
    latest.json                    what the speaker checks for Wi-Fi updates
    bootloader.bin  partition-table.bin  ota_data_initial.bin  muse-gadget.bin
```

Total about 2.5 MB. `muse-gadget.bin` is about 2 MB.

Where to put it depends on the stack:
- Vite / React / plain static: `public/device/` (copied as is to the build output).
- Next.js: `public/device/`.
- Express: `app.use('/device', express.static('device-page'))`.
- Flask: a `static` route or `send_from_directory` for `/device/<path>`.

`/device` (no slash) should redirect to `/device/`, because the page loads
its scripts with relative paths.

## 2. How the files must be served

The page and the speaker both depend on these rules:

| Rule | Why |
|---|---|
| HTTPS only, on the published (deployed) domain | Web Serial needs a secure page, and the speaker only accepts `https://` addresses. Any redirect must stay on https. |
| Files served byte for byte, never rewritten | A single-page-app fallback that answers unknown paths with `index.html` breaks the firmware: `/device/firmware/...bin` must return the real file, or 404 if it's missing. Exclude `/device/` from any SPA catch-all route. |
| `.js` as `text/javascript` (or `application/javascript`) | They're ES modules; browsers refuse modules with other types. |
| `.json` as `application/json`, `.bin` as `application/octet-stream` | Plain and safe. The speaker doesn't check the type, but it must get the raw bytes. |
| No compression changes to `.bin` content | gzip on the fly is fine only if the server sends `Content-Encoding` correctly; simplest is to not compress `.bin`. |
| `latest.json` and `manifest.json` not cached long: `Cache-Control: no-cache` (or max-age of a few minutes) | Otherwise a new release isn't seen. `.bin` files can be cached normally because the version changes with each release. |
| Publicly readable without login | The speaker fetches `latest.json` and `muse-gadget.bin` with no cookies or tokens. |
| No HTTP Basic auth, bot challenge or "are you human" page in front of `/device/firmware/` | The speaker can't pass them. |

CORS headers are not needed: the page fetches from its own origin, and the
speaker isn't a browser.

## 3. Content Security Policy and embedding

- If the site sets a Content-Security-Policy, the device page needs:
  `script-src 'self' 'unsafe-inline' https://unpkg.com` (it loads ESP Web
  Tools from unpkg and has an inline module script), and `connect-src 'self'
  https://unpkg.com`.
- Don't put the page inside an iframe. Replit's in-editor preview is an
  iframe, so Web Serial is blocked there: open the deployed URL in its own
  Chrome or Edge tab. If you must embed it, the iframe needs
  `allow="serial; bluetooth"`.
- The page's Bluetooth section (`ble-settings.js`) uses Web Bluetooth. It needs
  nothing from the server beyond HTTPS: no extra headers or CSP entries. It
  works in Chrome and Edge on a computer or Android, not on iPhone or Safari.
- No `Permissions-Policy` that turns off `serial`.

## 4. Linking from the site

Add a menu link to `/device/` (for example "My speaker"). Tell visitors:
use Chrome or Edge on a computer; plug the speaker in by USB to install
firmware or change settings, or use the Bluetooth section with no cable to
change Wi-Fi. Safari, Firefox and iPhone can't use this page.

## 5. Telling the speaker where to check for updates

Once the site is deployed, the update file's address is:

```
https://<your-domain>/device/firmware/muse-waveshare-s3-audio/latest.json
```

Check it in a browser first: it must show JSON like
`{"version": "1.0.0+ge981fe9e", "url": "muse-gadget.bin"}`, and
`.../muse-gadget.bin` must download a file of about 2 MB (not an HTML page).

Then set it on the speaker once, with it plugged into the Mac:

```sh
printf '>update.url=https://<your-domain>/device/firmware/muse-waveshare-s3-audio/latest.json\n' > /dev/cu.usbmodem2101
```

Use a stable domain (Replit's custom domain, or the `*.replit.app` deployment
URL), not a temporary dev URL, because the speaker keeps this address.

## 6. Publishing a new firmware (owner, on the Mac)

1. Build: from `~/development/muse-gadget-sdk/esp32`,
   `MUSE_WAKEWORD=1 IDF_EXPORT=~/esp/esp-idf-v6/export.sh tools/muse/board.sh build s3audio`
2. `~/development/mini-muse/publish-update.sh`: checks the build is signed
   with the owner's key and refreshes `device-page/firmware/`.
3. Upload `device-page/firmware/muse-waveshare-s3-audio/` to the same place
   on the site (replace all files in it) and redeploy.
4. The speaker installs it at its next check (within 6 hours, or a couple of
   minutes after a restart). `>update.check` over USB checks immediately.

Upload all files of a release together. `latest.json` names
`muse-gadget.bin` in the same folder, so a half-finished upload could pair
a new `latest.json` with an old `.bin`: the speaker would reinstall the old
image at every check until the folder is complete.

## 7. Security rules for the site

- Never upload `~/.config/muse/signing_key.pem` or any `.pem` key. The site
  only ever gets the signed `.bin` files. Whoever has the key can make
  firmware the speaker will install.
- Never put the Muse SDK token (`mgst_...`) on the site, in code, in
  environment variables or in a database. The device page asks for it in the
  browser and sends it over USB only.
- Only the owner should be able to change files under
  `/device/firmware/`: keep them in the Repl, not behind an upload form.
- Even if the site were changed by someone else, the speaker refuses images
  not signed with the owner's key, and images for another board.

## 8. Checklist to confirm it works

1. `https://<domain>/device/` opens in Chrome and shows "Mini Muse speaker".
2. Browser dev tools show no 404s and no blocked scripts (CSP) on that page.
3. `https://<domain>/device/firmware/muse-waveshare-s3-audio/latest.json`
   returns the JSON, with `Cache-Control: no-cache`.
4. `.../muse-gadget.bin` downloads about 2 MB of binary, not HTML.
5. On the device page, Device settings > Connect (speaker plugged in) shows
   the speaker's status.
6. Bluetooth settings: double-press KEY2, click "Connect over Bluetooth",
   pick `MuseGadget-...`, enter the code the speaker reads out, and the
   speaker's Wi-Fi status shows.
7. After setting `>update.url=...`, `>update` over USB shows the address;
   `>update.check` and, a few seconds later, `>update` show "up to date
   (...)" or "installing ...".

## 9. Later (not needed now)

These would need a small backend on Replit; not part of this spec:
- Seeing the speaker from anywhere (online, version, Wi-Fi) and an
  "Update now" button: the speaker would check in to an API every minute or
  so.
