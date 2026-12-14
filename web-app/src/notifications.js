// Owner's API for notifications and speakers. Auth: admin token (Bearer) or the login cookie.
import express from 'express';
import { q } from './db.js';
import { newDeviceKey, quietHoursEnd, requireAdmin, sha256hex, ulid } from './util.js';
import { synthesize } from './tts.js';

export const adminRouter = express.Router();
adminRouter.use(requireAdmin, express.json({ limit: '16kb' }));

async function defaultDeviceId() {
  const { rows } = await q('SELECT id FROM devices ORDER BY last_seen_at DESC NULLS LAST, id LIMIT 1');
  return rows[0]?.id ?? null;
}

export async function createNotification({ deviceId, text, chime = true, deliverAfter = null, expiresAt = null }) {
  const id = 'n_' + ulid();
  const speech = await synthesize(text);
  if (!deliverAfter) deliverAfter = quietHoursEnd();
  await q(
    `INSERT INTO notifications (id, device_id, text, audio, audio_type, chime, deliver_after, expires_at)
     VALUES ($1, $2, $3, $4, $5, $6, $7, $8)`,
    [id, deviceId, text, speech?.audio ?? null, speech?.type ?? null, chime, deliverAfter, expiresAt],
  );
  return { id, status: 'pending', audio: !!speech, deliver_after: deliverAfter };
}

const parseTime = (v) => {
  if (v == null || v === '') return null;
  const d = new Date(v);
  if (Number.isNaN(d.getTime())) throw new Error('bad time: ' + v);
  return d;
};

adminRouter.post('/notifications', async (req, res) => {
  const text = typeof req.body?.text === 'string' ? req.body.text.trim() : '';
  if (!text || text.length > 240) return res.status(400).json({ error: 'text must be 1 to 240 characters' });
  let deliverAfter, expiresAt;
  try {
    deliverAfter = parseTime(req.body.deliver_after);
    expiresAt = parseTime(req.body.expires_at);
  } catch (e) {
    return res.status(400).json({ error: e.message });
  }
  const deviceId = req.body.device_id ? Number(req.body.device_id) : await defaultDeviceId();
  if (!deviceId) return res.status(409).json({ error: 'no speaker yet: add one first' });
  const out = await createNotification({ deviceId, text, chime: req.body.chime !== false, deliverAfter, expiresAt });
  res.status(201).json(out);
});

adminRouter.get('/notifications', async (req, res) => {
  const { rows } = await q(
    `SELECT n.id, n.device_id, d.name AS device, n.text, n.chime, n.status, n.attempts, n.last_result,
            n.deliver_after, n.expires_at, n.created_at, n.delivered_at, n.audio IS NOT NULL AS has_audio
     FROM notifications n JOIN devices d ON d.id = n.device_id
     ORDER BY n.created_at DESC LIMIT 100`);
  res.json(rows);
});

adminRouter.get('/notifications/:id/audio', async (req, res) => {
  const { rows } = await q('SELECT audio, audio_type FROM notifications WHERE id = $1', [req.params.id]);
  if (!rows[0]?.audio) return res.status(404).json({ error: 'no audio' });
  res.set('Content-Type', rows[0].audio_type || 'audio/mpeg').end(rows[0].audio);
});

adminRouter.post('/notifications/:id/resend', async (req, res) => {
  const { rowCount } = await q(
    `UPDATE notifications SET status = 'pending', attempts = 0, delivered_at = NULL, last_result = NULL,
       deliver_after = NULL, expires_at = NULL WHERE id = $1`, [req.params.id]);
  res.status(rowCount ? 200 : 404).json(rowCount ? { ok: true } : { error: 'not found' });
});

adminRouter.delete('/notifications/:id', async (req, res) => {
  const { rowCount } = await q('DELETE FROM notifications WHERE id = $1', [req.params.id]);
  res.status(rowCount ? 200 : 404).json(rowCount ? { ok: true } : { error: 'not found' });
});

// ---- speakers ----

adminRouter.get('/devices', async (req, res) => {
  const { rows } = await q(
    `SELECT id, name, firmware, battery_mv, battery_percent, usb, wifi_rssi, state, uptime_s, last_seen_at, created_at
     FROM devices ORDER BY id`);
  res.json(rows);
});

adminRouter.get('/devices/:id/history', async (req, res) => {
  const { rows } = await q(
    `SELECT at, battery_mv, battery_percent, usb, wifi_rssi, state FROM status_reports
     WHERE device_id = $1 AND at > now() - interval '7 days' ORDER BY at`, [Number(req.params.id)]);
  res.json(rows);
});

/** Make a speaker and its key. The key is shown once; only its hash is kept. */
adminRouter.post('/devices', async (req, res) => {
  const key = newDeviceKey();
  const name = typeof req.body?.name === 'string' && req.body.name.trim() ? req.body.name.trim().slice(0, 64) : 'Mini Muse speaker';
  const { rows } = await q('INSERT INTO devices (name, key_hash) VALUES ($1, $2) RETURNING id, name', [name, sha256hex(key)]);
  res.status(201).json({ ...rows[0], key });
});

/** New key for an existing speaker (the old one stops working). */
adminRouter.post('/devices/:id/key', async (req, res) => {
  const key = newDeviceKey();
  const { rowCount } = await q('UPDATE devices SET key_hash = $2 WHERE id = $1', [Number(req.params.id), sha256hex(key)]);
  res.status(rowCount ? 200 : 404).json(rowCount ? { key } : { error: 'not found' });
});

adminRouter.delete('/devices/:id', async (req, res) => {
  const { rowCount } = await q('DELETE FROM devices WHERE id = $1', [Number(req.params.id)]);
  res.status(rowCount ? 200 : 404).json(rowCount ? { ok: true } : { error: 'not found' });
});
