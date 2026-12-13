# Speaker notifications and battery: what the Replit app needs

A spec for whoever builds this part of the website (Replit Agent or a person).
Also as a shareable doc: https://claude.ai/artifact/38KyksbSCX5TigJvcHxH6k
The speaker firmware side is already built (branch `battery-notifications` in
https://github.com/ADados/mini-muse). The site needs one API endpoint for the
speaker, two tables, text-to-speech, and a page that shows the battery.

## How it works

1. You (or an automation) create a notification on the site: a short text
   such as "Your package was delivered". The site turns it into speech (an MP3)
   right away.
2. Every 60 seconds the speaker sends a status check to the site:
   `POST /api/speaker/poll`. The check carries the battery level, Wi-Fi signal,
   firmware version and which notifications it played since the last check.
3. The site answers with up to 3 notifications that haven't been played.
4. The speaker waits until it is idle (not in a conversation), plays a short
   "ping", downloads the MP3 and plays it.
5. Three seconds later it checks in again and confirms what it played. The
   site marks those notifications as delivered.

The speaker never stores the site's notification list. If it is off or offline,
notifications wait on the site and play when it is back.

## 1. Tables

`devices` (one row per speaker; there is one today):

| Column | Type | Notes |
|---|---|---|
| `id` | serial / uuid | |
| `name` | text | What the speaker calls itself, e.g. `MuseGadget-789814` (sent on every poll) |
| `key_hash` | text | SHA-256 of the device key, hex. Never store the key itself |
| `firmware` | text | Last reported |
| `battery_mv` | int, nullable | Battery voltage in millivolts; null = no reading |
| `battery_percent` | int, nullable | 0 to 100, estimated from voltage; null = no reading |
| `usb` | bool | True when a computer is on the speaker's USB port |
| `wifi_rssi` | int, nullable | Wi-Fi signal in dBm (-50 good, -80 poor) |
| `state` | text | `idle` or `busy` |
| `uptime_s` | int | Seconds since the speaker started |
| `last_seen_at` | timestamp | Time of the last poll |

`notifications`:

| Column | Type | Notes |
|---|---|---|
| `id` | text, primary key | Short and unique, e.g. `n_` + a ULID. At most 63 characters, no quotes or spaces |
| `device_id` | ref → devices | |
| `text` | text | What is said, at most 240 characters (keep it to one or two sentences) |
| `audio_path` | text, nullable | Where the MP3 is kept (Object Storage key or file path) |
| `chime` | bool, default true | Play the "ping" before the speech |
| `status` | text | `pending`, `delivered`, `muted`, `failed` |
| `attempts` | int, default 0 | How many times the speaker reported `failed` |
| `deliver_after` | timestamp, nullable | Hold until this time (scheduled or quiet hours) |
| `expires_at` | timestamp, nullable | Drop it if it hasn't played by then |
| `created_at`, `delivered_at` | timestamp | |

Optional `battery_readings` (`device_id`, `at`, `mv`, `percent`, `usb`) if you
want a battery history chart; insert at most one row every 5 minutes.

## 2. The speaker's endpoint: `POST /api/speaker/poll`

**Auth.** The speaker sends `Authorization: Bearer <device key>`. Hash the key
with SHA-256 and look the device up by `key_hash` (compare in constant time).
Answer `401` for a missing or unknown key. No cookies, login page, CSRF check
or bot challenge on `/api/speaker/*`: the speaker can't pass them.

**Request body** (JSON, under 1 KB):

```json
{
  "device": "MuseGadget-789814",
  "firmware": "1.0.0+gabc12345",
  "battery": { "mv": 3912, "percent": 71, "usb": false },
  "wifi_rssi": -58,
  "uptime_s": 86400,
  "state": "idle",
  "ack": [
    { "id": "n_01JF8Z6Q", "result": "played" },
    { "id": "n_01JF8Z7A", "result": "muted" }
  ]
}
```

- `battery.mv` and `battery.percent` are `null` when the speaker can't read its
  battery (see section 5). `usb` is only true when a computer is attached; a
  wall charger shows `false`.
- `wifi_rssi` may be `null`.
- `ack` lists what happened to notifications sent earlier. `result` is one of:

| `result` | Meaning | What the site does |
|---|---|---|
| `played` | The speech played | `status = delivered`, set `delivered_at` |
| `chime` | No audio was given, so only the ping played | `status = delivered` |
| `muted` | The speaker's sound is turned off, so nothing played | `status = muted` (show it as "not heard" in the UI) |
| `failed` | The audio couldn't be downloaded or decoded, or the speaker stayed busy for 10 minutes | `attempts += 1`; back to `pending` while `attempts < 3`, else `status = failed` |

Ignore any ack whose id doesn't belong to this device.

**What the handler does, in order:**

1. Authenticate; update the device row (`name`, `firmware`, battery fields,
   `wifi_rssi`, `state`, `uptime_s`, `last_seen_at = now`).
2. Apply the acks as in the table above.
3. Pick up to 3 notifications for this device with `status = pending`,
   `deliver_after` empty or past, `expires_at` empty or in the future, oldest
   first. Leave out the ones just acked. Mark expired ones `failed`.
4. Answer. Don't mark anything delivered here; only an ack does that.

**Response** `200`, `Content-Type: application/json`, under 4 KB:

```json
{
  "notifications": [
    {
      "id": "n_01JF8Z9K",
      "text": "Your package was delivered.",
      "audio_url": "/api/speaker/audio/n_01JF8Z9K.mp3",
      "chime": true
    }
  ],
  "next_poll_s": 60
}
```

- `notifications` may be empty (`[]`). `204 No Content` also means "nothing new".
- `audio_url`: an absolute `https://` address, or a path on this site
  (`/api/...`). Leave it out for a ping with no speech.
- `chime` is optional (default true).
- `next_poll_s` is optional, between 15 and 3600. Use it to slow the speaker
  down, e.g. 600 at night, or speed it up while a notification is scheduled
  soon. Without it the speaker uses its own setting (60 s).

Return JSON errors with the right status (`401`, `400`, `500`); the speaker logs
the status and tries again at the next interval.

## 3. The audio

**Format the speaker plays:**

- MP3 (best): mono, 16 to 24 kHz, 32 to 64 kbps is plenty; stereo and 44.1/48
  kHz also work.
- Or WAV: 16-bit PCM, mono or stereo, 8 to 48 kHz.
- At most 1.5 MB per file and 60 seconds (anything longer is cut).

**Serving it:** `GET /api/speaker/audio/:id.mp3` with
`Content-Type: audio/mpeg` (or `audio/wav`) and a `Content-Length`. When the
audio address is on the same site as the poll address, the speaker sends the
same `Authorization: Bearer` header, so protect this route with the same key
check. (If you host audio elsewhere, use an unguessable URL; the key is not
sent to other hosts.) No redirects to `http://`.

**Making it (text-to-speech):** generate the MP3 when the notification is
created and store it (Replit Object Storage or a `bytea` column). Any TTS service
works, for example:
- OpenAI's speech API (`POST /v1/audio/speech` with a TTS model, a voice and
  `response_format: "mp3"`); Replit's AI integrations can provide the key.
- ElevenLabs or Google Cloud Text-to-Speech.

Keep the API key in Replit Secrets, never in the code or the speaker. If TTS
fails, still create the notification without `audio_path`: the speaker plays
the ping, and the text is in its log.

## 4. Creating notifications

**From the site:** a "Notifications" page with a text box (240 characters
max), an optional "send at" time, and a "ping first" switch. Below it, a list
of recent notifications with their status (`pending`, `delivered` with time,
`muted` = not heard, `failed`), and buttons to resend or delete.

**From other tools (automations, Home Assistant, scripts):**
`POST /api/notifications` with the owner's admin token
(`Authorization: Bearer <ADMIN_TOKEN>`, a Replit Secret; not the device key):

```json
{ "text": "Laundry is done.", "deliver_after": null, "chime": true }
```

It answers `201 {"id": "n_...", "status": "pending"}`. With one speaker, no
device field is needed.

**Timing:** a new notification plays within one poll interval (60 s by
default), plus however long the speaker is busy in a conversation (it waits up
to 10 minutes). Lower the interval with `next_poll_s` when faster delivery
matters.

**Quiet hours** (optional): set `deliver_after` to the end of quiet hours for
anything created during them, and answer `next_poll_s: 600` overnight.

## 5. Battery on the site

On the "My speaker" page, show:

- **Battery:** `71 %` and `3.91 V`; "on computer USB" when `usb` is true.
  When both battery values are null: "No battery reading".
- **Online:** "online" if `last_seen_at` is less than 3 poll intervals ago,
  else "last seen 2 h ago".
- Wi-Fi signal (from `wifi_rssi`), firmware version, uptime.

Notes for the wording:
- The percent is estimated from the voltage, so it jumps a little while the
  speaker is talking or charging. The speaker can't tell if it is charging.
- **Out of the box the board can't read its battery.** Waveshare's board joins
  the battery to the chip's measuring pin (GPIO1) through a tiny 0-ohm link that
  isn't fitted at the factory. Until it is fitted, the speaker sends `null`.
  The firmware picks the reading up by itself once the link is there.
- Optional low-battery alert: when `percent` drops below 15 and `usb` is false,
  create one notification "My battery is low" (once until it goes back above
  30), or send an email.

## 6. Setting up the device key

Add an "Add speaker" button (or a one-time setup page) that:

1. Generates a random key: 32 random bytes as base64url (43 characters).
2. Stores its SHA-256 in `devices.key_hash` and shows the key once.

Simpler for one speaker: put the key in a Replit Secret `SPEAKER_KEY` and create
the device row on the first poll that carries it.

Then set it on the speaker once, plugged into the Mac by USB:

```sh
printf '>notify.url=https://<your-domain>/api/speaker/poll\n' > /dev/cu.usbmodem2101
printf '>notify.key=<the key>\n' > /dev/cu.usbmodem2101
```

The key must be under 128 characters with no spaces or quotes. `>notify` shows
the status (address, whether a key is set, the last result); it never prints
the key. Use the stable deployed domain (`*.replit.app` or a custom domain),
not the editor's preview URL.

## 7. Rules

- HTTPS only, on the deployed domain. Exclude `/api/` from any single-page-app
  catch-all, so errors come back as JSON, not `index.html`.
- Never log the device key, the admin token or the `Authorization` header.
- Rate limit `/api/speaker/poll` per device (for example at most 1 request
  every 5 seconds); answer `429` above it.
- An ack or audio request may only touch notifications of the device whose key
  was sent.
- CORS headers are not needed (the speaker isn't a browser).

## 8. Trying it without the speaker

```sh
KEY=...; SITE=https://<your-domain>
curl -s -X POST "$SITE/api/notifications" -H "Authorization: Bearer $ADMIN_TOKEN" \
  -H 'Content-Type: application/json' -d '{"text":"Hello from the website."}'
curl -s -X POST "$SITE/api/speaker/poll" -H "Authorization: Bearer $KEY" \
  -H 'Content-Type: application/json' \
  -d '{"device":"test","firmware":"x","battery":{"mv":3900,"percent":70,"usb":false},"wifi_rssi":-60,"uptime_s":10,"state":"idle","ack":[]}'
curl -s -o /tmp/a.mp3 -H "Authorization: Bearer $KEY" "$SITE/api/speaker/audio/<id>.mp3" && file /tmp/a.mp3
```

The second call should list the notification; send it again with
`"ack":[{"id":"<id>","result":"played"}]` and it should be gone and show as
delivered on the page.

## 9. What the speaker does (for reference)

| | |
|---|---|
| First check | 30 s after it starts, then every 60 s (`>notify.every=SECS`, or the site's `next_poll_s`) |
| After playing | Checks again 3 s later, to confirm |
| When it plays | Only when idle; waits up to 10 min if a conversation is going on |
| Sound off | Reports `muted`, plays nothing |
| Same id again | Not replayed if it played one of the last 8; confirmed again |
| Restart | Confirmations not yet sent are lost; the site resends those notifications, so one may play twice |
| Console (USB) | `>notify`, `>notify.url=`, `>notify.key=`, `>notify.every=`, `>notify.check`, `>battery` |
