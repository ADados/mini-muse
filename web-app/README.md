# Mini Muse site

The owner's website for the Mini Muse speaker (Waveshare ESP32-S3-AUDIO, Muse Gadget SDK firmware).
Node 20 + Express + PostgreSQL. It does what `REPLIT-SPEC.md` and `REPLIT-NOTIFY-SPEC.md` ask for:

| What | Where |
|---|---|
| Device page (USB install, SDK token, settings, Bluetooth Wi-Fi), served unchanged from `../device-page` | `/device/` |
| Wi-Fi updates: what the speaker checks | `/device/firmware/muse-waveshare-s3-audio/latest.json` |
| USB installer manifest and `.bin` files, from the database | `/device/firmware/muse-waveshare-s3-audio/manifest.json`, `r/<release>/<file>.bin` |
| Speaker check-in every 60 s: status and battery in, notifications out | `POST /api/speaker/poll` (device key) |
| Notification speech (MP3) | `GET /api/speaker/audio/<id>.mp3` (device key) |
| Owner dashboard: speaker status and battery, notifications, firmware releases | `/` (sign in with `ADMIN_TOKEN`) |
| Owner API for scripts and automations | `/api/notifications`, `/api/firmware`, `/api/devices` (`Authorization: Bearer $ADMIN_TOKEN`) |

## Firmware: only your signed builds

Uploads are checked on the server before they are stored: an ESP32 app image, a valid Secure Boot V2
RSA signature (RSA-PSS over the image, as `espsecure sign-data --version 2` makes), signed with the key whose
public digest is `SIGNING_KEY_DIGEST`. The private key (`~/.config/muse/signing_key.pem`) never goes to the
site. The version shown and offered comes from the image's own app descriptor.

Each release is kept in Postgres and has its own address (`r/<id>/muse-gadget.bin`). `latest.json` points at
the published release's address, so publishing is one atomic switch and an old/new mix can't happen.
Publishing an older release is a rollback (the speaker installs whatever version differs from its own).

On first start, the signed build already in `device-page/firmware/` is imported and published.

Publish a new build from the Mac that signs it:

```sh
SITE=https://your-site ADMIN_TOKEN=... web-app/scripts/upload-firmware.sh \
  ~/development/muse-gadget-sdk/esp32/build-muse-waveshare-s3-audio-wakeword "what changed"
```

or use the Firmware section of the dashboard.

## Run it locally (macOS)

```sh
brew install postgresql@17 && brew services start postgresql@17
/opt/homebrew/opt/postgresql@17/bin/createdb minimuse
cd web-app && npm install
cp .env.example .env    # then set ADMIN_TOKEN: openssl rand -base64 24
npm run dev             # http://localhost:3000
```

The schema (`db/schema.sql`) is applied on every start. Text-to-speech uses OpenAI when `OPENAI_API_KEY`
is set, else macOS `say` + `ffmpeg` locally, else none (the speaker plays the ping and logs the text).

`npm test` checks the signature verification against the bundled build.

## Connecting the speaker

The speaker only talks to `https://` addresses with a valid certificate, so it can't reach
`http://localhost:3000`. Use the deployed site (Replit), or a tunnel to this Mac (for example
`cloudflared tunnel --url http://localhost:3000`, or Tailscale Funnel). Then, with the speaker plugged in by USB:

```sh
printf '>update.url=https://<site>/device/firmware/muse-waveshare-s3-audio/latest.json\n' > /dev/cu.usbmodem2101
printf '>notify.url=https://<site>/api/speaker/poll\n' > /dev/cu.usbmodem2101
printf '>notify.key=<key from "Add speaker">\n' > /dev/cu.usbmodem2101
```

`>notify.*` needs firmware from the `battery-notifications` branch; `>update.*` is in the current release.

## Replit

Import the repo, add a PostgreSQL database (sets `DATABASE_URL`), add the Secrets `ADMIN_TOKEN` and
`SIGNING_KEY_DIGEST` (and `OPENAI_API_KEY` for speech), then Deploy. `.replit` at the repo root runs this
folder. Open `/device/` on the deployed `https://` domain, not in the editor's preview iframe.

## Database

`db/schema.sql`: `devices` (speaker, key hash, last status), `notifications` (text, MP3, status, attempts,
schedule), `status_reports` (history, one row per 5 min), `firmware_releases` (signed images and USB parts,
one current per board), `firmware_downloads`.

## Security notes

- Device keys and the admin token are never stored or logged in clear; devices are looked up by SHA-256 of the key.
- `/api/speaker/*` and `/device/firmware/*` have no cookies, login or CSRF (the speaker can't do them);
  everything else needs the owner. Dashboard writes need the session cookie plus an `X-Requested-With` header.
- Polls are rate limited to one every 2 s per speaker (it re-checks 3 s after playing, so the spec's 5 s would refuse that).
- The Muse SDK token is never sent to the site: the device page passes it over USB only.
