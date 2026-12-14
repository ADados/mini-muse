import fs from 'node:fs';
import path from 'node:path';
import express from 'express';
import { config } from './config.js';
import { migrate, q } from './db.js';
import { addRelease, firmwareAdmin, firmwarePublic } from './firmwareRoutes.js';
import { adminRouter } from './notifications.js';
import { speakerRouter } from './speaker.js';
import { ttsEngine } from './tts.js';
import { clearCookie, isAdmin, requireAdmin, safeEqual, sessionCookie } from './util.js';

const app = express();
app.disable('x-powered-by');
app.set('trust proxy', true);

// Never log Authorization headers or keys: only method, path and status.
app.use((req, res, next) => {
  const t = Date.now();
  res.on('finish', () => {
    if (req.path.startsWith('/api/speaker/') || req.path.includes('/firmware/') || res.statusCode >= 400) {
      console.log(`${req.method} ${req.path} ${res.statusCode} ${Date.now() - t}ms`);
    }
  });
  next();
});

app.get('/healthz', async (req, res) => {
  await q('SELECT 1');
  res.json({ ok: true });
});

// ---- the speaker ----
app.use('/api/speaker', speakerRouter);

// ---- firmware files (public) ----
app.use('/device/firmware', firmwarePublic);
app.use('/device/firmware', (req, res) => res.status(404).type('text/plain').send('not found'));

// ---- the device page (USB installer, SDK token, settings, Bluetooth Wi-Fi), served as is ----
app.get('/device', (req, res, next) => {
  // Express 5 matches '/device/' here too; only the bare path needs the slash added.
  if (req.path === '/device' && !req.originalUrl.split('?')[0].endsWith('/')) return res.redirect(301, '/device/');
  next();
});
app.use('/device', express.static(config.devicePageDir, {
  index: 'index.html',
  setHeaders(res, file) {
    if (file.endsWith('.json')) res.set('Cache-Control', 'no-cache');
  },
}));
app.use('/device', (req, res) => res.status(404).type('text/plain').send('not found'));

// ---- owner login ----
const loginTries = new Map();
app.post('/login', express.urlencoded({ extended: false, limit: '2kb' }), (req, res) => {
  const ip = req.ip;
  const t = loginTries.get(ip) || { n: 0, at: Date.now() };
  if (Date.now() - t.at > 15 * 60_000) Object.assign(t, { n: 0, at: Date.now() });
  if (t.n >= 10) return res.status(429).send('Too many tries; wait 15 minutes.');
  if (!safeEqual(req.body?.token || '', config.adminToken)) {
    t.n++;
    loginTries.set(ip, t);
    return res.redirect(303, '/login?bad=1');
  }
  loginTries.delete(ip);
  res.set('Set-Cookie', sessionCookie()).redirect(303, '/');
});
app.post('/logout', (req, res) => res.set('Set-Cookie', clearCookie()).redirect(303, '/login'));
app.get('/login', (req, res) => res.sendFile(path.join(config.root, 'public', 'login.html')));

// ---- owner API ----
app.use('/api/firmware', firmwareAdmin);
app.use('/api', adminRouter);
app.get('/api/info', requireAdmin, async (req, res) => {
  res.json({ board: config.board, tts: await ttsEngine(), poll_seconds: config.pollSeconds, quiet_hours: config.quietHours || null });
});
app.use('/api', (req, res) => res.status(404).json({ error: 'not found' }));

// ---- dashboard ----
app.get('/', (req, res) => {
  if (!isAdmin(req)) return res.redirect(303, '/login');
  res.sendFile(path.join(config.root, 'public', 'index.html'));
});
app.use('/static', express.static(path.join(config.root, 'public', 'static')));

app.use((err, req, res, next) => {
  console.error(`${req.method} ${req.path}: ${err.message}`);
  if (res.headersSent) return next(err);
  res.status(err.status || 500).json({ error: err.expose ? err.message : 'server error' });
});

/** First run: import the signed build that's already in device-page/firmware/ so the site works at once. */
async function importBundledFirmware() {
  const { rows } = await q('SELECT count(*)::int AS n FROM firmware_releases');
  if (rows[0].n) return;
  const dir = path.join(config.devicePageDir, 'firmware', config.board);
  const read = (f) => (fs.existsSync(path.join(dir, f)) ? fs.readFileSync(path.join(dir, f)) : undefined);
  const appBin = read('muse-gadget.bin');
  if (!appBin) return;
  try {
    const r = await addRelease({
      app: appBin, bootloader: read('bootloader.bin'), partitionTable: read('partition-table.bin'),
      otaData: read('ota_data_initial.bin'), notes: 'Imported from device-page/firmware on first start', publish: true,
    });
    console.log(`imported bundled firmware ${r.version} as release ${r.id}`);
  } catch (e) {
    console.warn(`bundled firmware not imported: ${e.message}`);
  }
}

await migrate();
await importBundledFirmware();
app.listen(config.port, '0.0.0.0', async () => {
  console.log(`Mini Muse site on http://localhost:${config.port}  (tts: ${await ttsEngine()})`);
});
