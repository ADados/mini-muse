-- Mini Muse site schema (PostgreSQL 13+). Applied on every start; safe to re-run.

-- One row per speaker.
CREATE TABLE IF NOT EXISTS devices (
    id              serial PRIMARY KEY,
    name            text        NOT NULL DEFAULT 'Mini Muse speaker',
    key_hash        text        NOT NULL UNIQUE,      -- SHA-256 (hex) of the device key; the key itself is never stored
    firmware        text,
    battery_mv      integer,
    battery_percent integer,
    usb             boolean     NOT NULL DEFAULT false,
    wifi_rssi       integer,
    state           text,                             -- idle | busy
    uptime_s        integer,
    last_seen_at    timestamptz,
    low_battery_alerted boolean NOT NULL DEFAULT false,
    created_at      timestamptz NOT NULL DEFAULT now()
);

-- Spoken notifications queued for a speaker.
CREATE TABLE IF NOT EXISTS notifications (
    id             text PRIMARY KEY,                  -- n_ + ULID
    device_id      integer     NOT NULL REFERENCES devices(id) ON DELETE CASCADE,
    text           text        NOT NULL CHECK (char_length(text) BETWEEN 1 AND 240),
    audio          bytea,                             -- MP3 (or WAV); null = chime only
    audio_type     text,                              -- audio/mpeg | audio/wav
    chime          boolean     NOT NULL DEFAULT true,
    status         text        NOT NULL DEFAULT 'pending'
                   CHECK (status IN ('pending', 'delivered', 'muted', 'failed')),
    attempts       integer     NOT NULL DEFAULT 0,
    last_result    text,
    deliver_after  timestamptz,
    expires_at     timestamptz,
    created_at     timestamptz NOT NULL DEFAULT now(),
    delivered_at   timestamptz
);
CREATE INDEX IF NOT EXISTS notifications_pending
    ON notifications (device_id, created_at) WHERE status = 'pending';

-- Status history from the speaker's polls (at most one row every 5 minutes per speaker).
CREATE TABLE IF NOT EXISTS status_reports (
    id          bigserial PRIMARY KEY,
    device_id   integer     NOT NULL REFERENCES devices(id) ON DELETE CASCADE,
    at          timestamptz NOT NULL DEFAULT now(),
    firmware    text,
    battery_mv  integer,
    battery_percent integer,
    usb         boolean,
    wifi_rssi   integer,
    state       text,
    uptime_s    integer
);
CREATE INDEX IF NOT EXISTS status_reports_device_at ON status_reports (device_id, at DESC);

-- Signed firmware builds. Exactly one row per board is current (what latest.json offers).
CREATE TABLE IF NOT EXISTS firmware_releases (
    id                serial PRIMARY KEY,
    board             text        NOT NULL DEFAULT 'muse-waveshare-s3-audio',
    version           text        NOT NULL,           -- from the image's app descriptor
    project           text,
    idf_version       text,
    build_date        text,
    app_bin           bytea       NOT NULL,           -- muse-gadget.bin, signed (Secure Boot V2)
    app_sha256        text        NOT NULL,
    key_digest        text        NOT NULL,           -- SHA-256 of the signing public key, as burned in eFuse
    bootloader_bin    bytea,                          -- optional; for the USB installer
    partition_table_bin bytea,
    ota_data_bin      bytea,
    notes             text,
    is_current        boolean     NOT NULL DEFAULT false,
    created_at        timestamptz NOT NULL DEFAULT now(),
    published_at      timestamptz
);
CREATE UNIQUE INDEX IF NOT EXISTS firmware_one_current
    ON firmware_releases (board) WHERE is_current;
CREATE UNIQUE INDEX IF NOT EXISTS firmware_board_sha ON firmware_releases (board, app_sha256);

-- Firmware downloads seen (speaker Wi-Fi updates and USB installs).
CREATE TABLE IF NOT EXISTS firmware_downloads (
    id          bigserial PRIMARY KEY,
    release_id  integer     REFERENCES firmware_releases(id) ON DELETE SET NULL,
    file        text        NOT NULL,
    user_agent  text,
    at          timestamptz NOT NULL DEFAULT now()
);
