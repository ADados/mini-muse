// Firmware hosting.
// Public (the speaker and the USB installer; no login):
//   GET /device/firmware/<board>/latest.json      {"version", "url"} for Wi-Fi updates
//   GET /device/firmware/<board>/manifest.json    ESP Web Tools manifest for USB installs
//   GET /device/firmware/<board>/<part>.bin       the current release's files
//   GET /device/firmware/<board>/r/<id>/<part>.bin  a release's files by id (what latest.json points at)
// Owner:
//   POST /api/firmware  (multipart: app=muse-gadget.bin, optional bootloader, partition_table, ota_data, notes, publish)
//   GET /api/firmware, POST /api/firmware/:id/publish, DELETE /api/firmware/:id
import express from 'express';
import multer from 'multer';
import { config } from './config.js';
import { q, tx } from './db.js';
import { checkPart, inspectFirmware } from './firmware.js';
import { requireAdmin } from './util.js';

const PARTS = {
  'bootloader.bin': { col: 'bootloader_bin', offset: 0x0 },
  'partition-table.bin': { col: 'partition_table_bin', offset: 0x10000 },
  'ota_data_initial.bin': { col: 'ota_data_bin', offset: 0x1d000 },
  'muse-gadget.bin': { col: 'app_bin', offset: 0x20000 },
};

// ---------- public ----------
export const firmwarePublic = express.Router();

async function current(board) {
  const { rows } = await q(
    `SELECT id, version, app_sha256 FROM firmware_releases WHERE board = $1 AND is_current`, [board]);
  return rows[0] || null;
}

/** A part's bytes from release `id`, falling back to the newest earlier release that has it (USB parts rarely change). */
async function partBytes(board, id, file) {
  const p = PARTS[file];
  if (!p) return null;
  const { rows } = await q(
    `SELECT id, ${p.col} AS data FROM firmware_releases
     WHERE board = $1 AND ${p.col} IS NOT NULL AND id <= $2 ORDER BY id DESC LIMIT 1`, [board, id]);
  return rows[0] || null;
}

const noCache = (res) => res.set('Cache-Control', 'no-cache');

firmwarePublic.get('/:board/latest.json', async (req, res) => {
  const cur = await current(req.params.board);
  noCache(res);
  if (!cur) return res.status(404).json({ error: 'no firmware published' });
  // A per-release address: a half-finished publish can never pair a new version with an old .bin.
  res.json({ version: cur.version, url: `r/${cur.id}/muse-gadget.bin`, sha256: cur.app_sha256 });
});

firmwarePublic.get('/:board/manifest.json', async (req, res) => {
  const cur = await current(req.params.board);
  noCache(res);
  if (!cur) return res.status(404).json({ error: 'no firmware published' });
  const parts = [];
  for (const [file, p] of Object.entries(PARTS)) {
    const row = await partBytes(req.params.board, cur.id, file);
    if (!row) continue;
    parts.push({ path: `r/${row.id}/${file}`, offset: p.offset });
  }
  res.json({
    name: 'Mini Muse speaker',
    version: cur.version,
    new_install_prompt_erase: true,
    new_install_improv_wait_time: 0,
    min_flash_bytes: 16777216,
    builds: [{ chipFamily: 'ESP32-S3', parts }],
  });
});

async function sendPart(req, res, board, id, file, cache = 'public, max-age=86400, immutable') {
  const row = await partBytes(board, id, file);
  if (!row) return res.status(404).type('text/plain').send('not found');
  q('INSERT INTO firmware_downloads (release_id, file, user_agent) VALUES ($1, $2, $3)',
    [id, file, (req.get('user-agent') || '').slice(0, 200)]).catch(() => {});
  res.set({
    'Content-Type': 'application/octet-stream',
    'Content-Length': row.data.length,
    'Cache-Control': cache,
  });
  res.end(row.data);
}

firmwarePublic.get('/:board/r/:id/:file', async (req, res) => {
  const id = Number(req.params.id);
  if (!Number.isInteger(id) || !PARTS[req.params.file]) return res.status(404).type('text/plain').send('not found');
  // the release itself must exist (a fallback part may come from an earlier one)
  const { rows } = await q('SELECT 1 FROM firmware_releases WHERE id = $1 AND board = $2', [id, req.params.board]);
  if (!rows.length) return res.status(404).type('text/plain').send('not found');
  await sendPart(req, res, req.params.board, id, req.params.file);
});

firmwarePublic.get('/:board/:file', async (req, res) => {
  const cur = await current(req.params.board);
  if (!cur || !PARTS[req.params.file]) return res.status(404).type('text/plain').send('not found');
  // unversioned address: its bytes change with each release
  await sendPart(req, res, req.params.board, cur.id, req.params.file, 'no-cache');
});

// ---------- owner ----------
export const firmwareAdmin = express.Router();
const upload = multer({ storage: multer.memoryStorage(), limits: { fileSize: config.maxUploadBytes, files: 4 } });

/** Store a checked release. Used by the upload route and by the first-run import. */
export async function addRelease({ board = config.board, app, bootloader, partitionTable, otaData, notes, publish }) {
  const info = inspectFirmware(app, config.signingKeyDigest);
  checkPart('bootloader_bin', bootloader);
  checkPart('partition_table_bin', partitionTable);
  return tx(async (c) => {
    const dup = await c.query('SELECT id FROM firmware_releases WHERE board = $1 AND app_sha256 = $2', [board, info.imageSha256]);
    if (dup.rows.length) {
      const e = new Error(`this build is already uploaded (release ${dup.rows[0].id})`);
      e.status = 409;
      throw e;
    }
    const { rows } = await c.query(
      `INSERT INTO firmware_releases (board, version, project, idf_version, build_date, app_bin, app_sha256, key_digest,
         bootloader_bin, partition_table_bin, ota_data_bin, notes)
       VALUES ($1,$2,$3,$4,$5,$6,$7,$8,$9,$10,$11,$12) RETURNING id, version`,
      [board, info.version, info.project, info.idfVersion, `${info.date} ${info.time}`, app, info.imageSha256,
        info.keyDigest, bootloader || null, partitionTable || null, otaData || null, notes || null],
    );
    if (publish) await setCurrent(c, board, rows[0].id);
    return { id: rows[0].id, version: info.version, published: !!publish, size: info.size, sha256: info.imageSha256 };
  });
}

async function setCurrent(c, board, id) {
  await c.query('UPDATE firmware_releases SET is_current = false WHERE board = $1 AND is_current', [board]);
  const r = await c.query('UPDATE firmware_releases SET is_current = true, published_at = now() WHERE id = $1 AND board = $2', [id, board]);
  if (!r.rowCount) throw Object.assign(new Error('no such release'), { status: 404 });
}

firmwareAdmin.use(requireAdmin);

firmwareAdmin.post('/', upload.fields([
  { name: 'app', maxCount: 1 }, { name: 'bootloader', maxCount: 1 },
  { name: 'partition_table', maxCount: 1 }, { name: 'ota_data', maxCount: 1 },
]), async (req, res) => {
  const f = (n) => req.files?.[n]?.[0]?.buffer;
  if (!f('app')) return res.status(400).json({ error: 'attach the signed muse-gadget.bin as "app"' });
  try {
    const out = await addRelease({
      board: req.body.board || config.board,
      app: f('app'), bootloader: f('bootloader'), partitionTable: f('partition_table'), otaData: f('ota_data'),
      notes: req.body.notes, publish: ['1', 'true', 'on', 'yes'].includes(String(req.body.publish || '')),
    });
    res.status(201).json(out);
  } catch (e) {
    res.status(e.status || 400).json({ error: e.message });
  }
});

firmwareAdmin.get('/', async (req, res) => {
  const { rows } = await q(
    `SELECT r.id, r.board, r.version, r.project, r.idf_version, r.build_date, length(r.app_bin) AS size, r.app_sha256,
            r.key_digest, r.bootloader_bin IS NOT NULL AS has_bootloader, r.notes, r.is_current, r.created_at, r.published_at,
            (SELECT count(*) FROM firmware_downloads d WHERE d.release_id = r.id AND d.file = 'muse-gadget.bin') AS downloads
     FROM firmware_releases r ORDER BY r.id DESC`);
  res.json({ releases: rows, trusted_key_digest: config.signingKeyDigest, board: config.board });
});

firmwareAdmin.post('/:id/publish', express.json(), async (req, res) => {
  try {
    const { rows } = await q('SELECT board FROM firmware_releases WHERE id = $1', [Number(req.params.id)]);
    if (!rows.length) return res.status(404).json({ error: 'not found' });
    await tx((c) => setCurrent(c, rows[0].board, Number(req.params.id)));
    res.json({ ok: true });
  } catch (e) {
    res.status(e.status || 500).json({ error: e.message });
  }
});

firmwareAdmin.delete('/:id', async (req, res) => {
  const { rows } = await q('SELECT is_current FROM firmware_releases WHERE id = $1', [Number(req.params.id)]);
  if (!rows.length) return res.status(404).json({ error: 'not found' });
  if (rows[0].is_current) return res.status(409).json({ error: 'publish another release before deleting the current one' });
  await q('DELETE FROM firmware_releases WHERE id = $1', [Number(req.params.id)]);
  res.json({ ok: true });
});
