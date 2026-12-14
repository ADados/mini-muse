import crypto from 'node:crypto';
import { config } from './config.js';

export const sha256hex = (s) => crypto.createHash('sha256').update(s).digest('hex');

export function safeEqual(a, b) {
  const x = Buffer.from(String(a));
  const y = Buffer.from(String(b));
  return x.length === y.length && crypto.timingSafeEqual(x, y);
}

// ULID (Crockford base32, time-sortable)
const B32 = '0123456789ABCDEFGHJKMNPQRSTVWXYZ';
export function ulid() {
  let t = Date.now();
  let time = '';
  for (let i = 0; i < 10; i++) { time = B32[t % 32] + time; t = Math.floor(t / 32); }
  const rnd = crypto.randomBytes(16);
  let r = '';
  for (let i = 0; i < 16; i++) r += B32[rnd[i] % 32];
  return time + r;
}

export const newDeviceKey = () => crypto.randomBytes(32).toString('base64url');

export function bearer(req) {
  const h = req.get('authorization') || '';
  const m = /^Bearer\s+(\S+)$/i.exec(h);
  return m ? m[1] : null;
}

// ---- admin session cookie (HMAC of a timestamp with the admin token) ----
const COOKIE = 'mm_admin';
const MAX_AGE_S = 30 * 24 * 3600;

function sign(v) {
  return crypto.createHmac('sha256', config.adminToken).update(v).digest('base64url');
}
export function sessionCookie() {
  const v = String(Math.floor(Date.now() / 1000));
  return `${COOKIE}=${v}.${sign(v)}; Path=/; HttpOnly; SameSite=Lax; Max-Age=${MAX_AGE_S}` +
    (process.env.NODE_ENV === 'production' ? '; Secure' : '');
}
export const clearCookie = () => `${COOKIE}=; Path=/; HttpOnly; SameSite=Lax; Max-Age=0`;

function cookieOk(req) {
  const raw = (req.get('cookie') || '').split(/;\s*/).find((c) => c.startsWith(COOKIE + '='));
  if (!raw) return false;
  const [v, s] = raw.slice(COOKIE.length + 1).split('.');
  if (!v || !s || !safeEqual(sign(v), s)) return false;
  return Date.now() / 1000 - Number(v) < MAX_AGE_S;
}

/** Owner only: the admin token as a Bearer header (scripts), or the login cookie (browser). */
export function requireAdmin(req, res, next) {
  const tok = bearer(req);
  if (tok ? safeEqual(tok, config.adminToken) : cookieOk(req)) {
    // Cookie-authenticated writes must come from this site's own pages.
    if (!tok && req.method !== 'GET' && req.get('x-requested-with') !== 'mini-muse') {
      return res.status(403).json({ error: 'missing X-Requested-With header' });
    }
    return next();
  }
  res.status(401).json({ error: 'admin login required' });
}

export const isAdmin = (req) => {
  const tok = bearer(req);
  return tok ? safeEqual(tok, config.adminToken) : cookieOk(req);
};

/** Is `d` inside quiet hours (e.g. "22-7")? If so, when do they end? */
export function quietHoursEnd(d = new Date()) {
  const m = /^(\d{1,2})-(\d{1,2})$/.exec(config.quietHours.trim());
  if (!m) return null;
  const [from, to] = [Number(m[1]), Number(m[2])];
  const hour = Number(new Intl.DateTimeFormat('en-GB', { hour: 'numeric', hourCycle: 'h23', timeZone: config.timeZone }).format(d));
  const inside = from > to ? hour >= from || hour < to : hour >= from && hour < to;
  if (!inside) return null;
  // walk forward in 5-minute steps to the first moment outside (DST-safe, simple)
  const t = new Date(d);
  for (let i = 0; i < 24 * 12; i++) {
    t.setTime(t.getTime() + 5 * 60_000);
    const h = Number(new Intl.DateTimeFormat('en-GB', { hour: 'numeric', hourCycle: 'h23', timeZone: config.timeZone }).format(t));
    if (h === to) { t.setUTCMinutes(0, 0, 0); return t; }
  }
  return null;
}
