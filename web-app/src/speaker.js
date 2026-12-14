// The speaker's own API (REPLIT-NOTIFY-SPEC.md): POST /api/speaker/poll and GET /api/speaker/audio/:id
// Auth: Authorization: Bearer <device key>. No cookies, CSRF or login here.
import express from 'express';
import { config } from './config.js';
import { q, tx } from './db.js';
import { bearer, sha256hex, quietHoursEnd } from './util.js';
import { createNotification } from './notifications.js';

export const speakerRouter = express.Router();

const lastPoll = new Map(); // device id -> ms

async function deviceFromKey(req, { createFromSecret = false } = {}) {
  const key = bearer(req);
  if (!key || key.length > 127) return null;
  const hash = sha256hex(key);
  // Indexed lookup by the key's hash: the hash, not the key, is what's compared.
  let { rows } = await q('SELECT * FROM devices WHERE key_hash = $1', [hash]);
  if (!rows.length && createFromSecret && config.speakerKey && hash === sha256hex(config.speakerKey)) {
    ({ rows } = await q(
      `INSERT INTO devices (key_hash) VALUES ($1) ON CONFLICT (key_hash) DO UPDATE SET key_hash = EXCLUDED.key_hash RETURNING *`,
      [hash],
    ));
  }
  return rows[0] || null;
}

const int = (v, lo, hi) => (Number.isInteger(v) && v >= lo && v <= hi ? v : null);
const str = (v, max) => (typeof v === 'string' ? v.slice(0, max) : null);

speakerRouter.post('/poll', express.json({ limit: '4kb' }), async (req, res) => {
  const dev = await deviceFromKey(req, { createFromSecret: true });
  if (!dev) return res.status(401).json({ error: 'unknown device key' });

  const now = Date.now();
  const prev = lastPoll.get(dev.id) || 0;
  if (now - prev < config.pollMinGapS * 1000) {
    res.set('Retry-After', String(config.pollMinGapS));
    return res.status(429).json({ error: 'too many polls' });
  }
  lastPoll.set(dev.id, now);

  const b = req.body;
  if (!b || typeof b !== 'object' || Array.isArray(b)) return res.status(400).json({ error: 'expected a JSON object' });
  const battery = b.battery && typeof b.battery === 'object' ? b.battery : {};
  const s = {
    name: str(b.device, 64),
    firmware: str(b.firmware, 64),
    mv: int(battery.mv, 0, 10000),
    percent: int(battery.percent, 0, 100),
    usb: battery.usb === true,
    rssi: int(b.wifi_rssi, -127, 0),
    state: b.state === 'busy' ? 'busy' : b.state === 'idle' ? 'idle' : str(b.state, 16),
    uptime: int(b.uptime_s, 0, 2 ** 31 - 1),
  };
  const acks = Array.isArray(b.ack) ? b.ack.slice(0, 16) : [];

  const out = await tx(async (c) => {
    await c.query(
      `UPDATE devices SET name = COALESCE($2, name), firmware = COALESCE($3, firmware),
         battery_mv = $4, battery_percent = $5, usb = $6, wifi_rssi = $7, state = $8, uptime_s = $9,
         last_seen_at = now() WHERE id = $1`,
      [dev.id, s.name, s.firmware, s.mv, s.percent, s.usb, s.rssi, s.state, s.uptime],
    );
    await c.query(
      `INSERT INTO status_reports (device_id, firmware, battery_mv, battery_percent, usb, wifi_rssi, state, uptime_s)
       SELECT $1, $2, $3, $4, $5, $6, $7, $8
       WHERE NOT EXISTS (SELECT 1 FROM status_reports WHERE device_id = $1 AND at > now() - interval '5 minutes')`,
      [dev.id, s.firmware, s.mv, s.percent, s.usb, s.rssi, s.state, s.uptime],
    );

    // acks (only for this device's notifications)
    const acked = [];
    for (const a of acks) {
      const id = str(a?.id, 63);
      if (!id) continue;
      acked.push(id);
      switch (a.result) {
        case 'played':
        case 'chime':
          await c.query(`UPDATE notifications SET status = 'delivered', delivered_at = now(), last_result = $3
                         WHERE id = $1 AND device_id = $2 AND status IN ('pending', 'failed')`, [id, dev.id, a.result]);
          break;
        case 'muted':
          await c.query(`UPDATE notifications SET status = 'muted', delivered_at = now(), last_result = 'muted'
                         WHERE id = $1 AND device_id = $2 AND status = 'pending'`, [id, dev.id]);
          break;
        case 'failed':
          await c.query(`UPDATE notifications SET attempts = attempts + 1, last_result = 'failed',
                           status = CASE WHEN attempts + 1 >= 3 THEN 'failed' ELSE 'pending' END
                         WHERE id = $1 AND device_id = $2 AND status = 'pending'`, [id, dev.id]);
          break;
        default:
          break;
      }
    }

    await c.query(`UPDATE notifications SET status = 'failed', last_result = 'expired'
                   WHERE device_id = $1 AND status = 'pending' AND expires_at IS NOT NULL AND expires_at <= now()`, [dev.id]);

    const { rows } = await c.query(
      `SELECT id, text, chime, audio_type, audio IS NOT NULL AS has_audio FROM notifications
       WHERE device_id = $1 AND status = 'pending'
         AND (deliver_after IS NULL OR deliver_after <= now())
         AND NOT (id = ANY($2::text[]))
       ORDER BY created_at LIMIT 3`,
      [dev.id, acked],
    );
    const soon = await c.query(
      `SELECT EXTRACT(EPOCH FROM (min(deliver_after) - now()))::int AS s FROM notifications
       WHERE device_id = $1 AND status = 'pending' AND deliver_after > now()`, [dev.id]);
    return { rows, soonS: soon.rows[0]?.s };
  });

  // low battery: one notification below 15 % (not on USB), re-armed above 30 %
  if (s.percent != null) {
    if (s.percent < 15 && !s.usb && !dev.low_battery_alerted) {
      await q('UPDATE devices SET low_battery_alerted = true WHERE id = $1', [dev.id]);
      createNotification({ deviceId: dev.id, text: 'My battery is low. Please charge me.' }).catch((e) => console.warn(e.message));
    } else if (s.percent > 30 && dev.low_battery_alerted) {
      await q('UPDATE devices SET low_battery_alerted = false WHERE id = $1', [dev.id]);
    }
  }

  let next = config.pollSeconds;
  const quietEnd = quietHoursEnd();
  if (quietEnd) next = 600;
  if (out.soonS != null && out.soonS > 0) next = Math.min(next, Math.max(15, out.soonS + 1));
  next = Math.min(3600, Math.max(15, next));

  res.json({
    notifications: out.rows.map((n) => ({
      id: n.id,
      text: n.text,
      ...(n.has_audio ? { audio_url: `/api/speaker/audio/${n.id}.${n.audio_type === 'audio/wav' ? 'wav' : 'mp3'}` } : {}),
      chime: n.chime,
    })),
    next_poll_s: next,
  });
});

speakerRouter.get('/audio/:file', async (req, res) => {
  const dev = await deviceFromKey(req);
  if (!dev) return res.status(401).json({ error: 'unknown device key' });
  const id = req.params.file.replace(/\.(mp3|wav)$/, '');
  const { rows } = await q('SELECT audio, audio_type FROM notifications WHERE id = $1 AND device_id = $2', [id, dev.id]);
  if (!rows[0]?.audio) return res.status(404).json({ error: 'no audio' });
  res.set({ 'Content-Type': rows[0].audio_type || 'audio/mpeg', 'Content-Length': rows[0].audio.length, 'Cache-Control': 'no-store' });
  res.end(rows[0].audio);
});
