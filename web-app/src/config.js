import path from 'node:path';
import { fileURLToPath } from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const env = process.env;

function isLocalDb(url) {
  try {
    const u = new URL(url);
    return !u.hostname || ['localhost', '127.0.0.1', '::1', '[::1]'].includes(u.hostname) || u.searchParams.has('host');
  } catch {
    return true;
  }
}

function required(name) {
  const v = env[name];
  if (!v) {
    console.error(`missing ${name}: set it in .env (local) or in Secrets (Replit). See .env.example.`);
    process.exit(1);
  }
  return v;
}

export const config = {
  root,
  port: Number(env.PORT || 3000),
  databaseUrl: required('DATABASE_URL'),
  // Replit/Neon/most hosted Postgres need TLS; a local Postgres doesn't.
  databaseSsl: env.DATABASE_SSL ? env.DATABASE_SSL === '1' : !isLocalDb(env.DATABASE_URL),
  adminToken: required('ADMIN_TOKEN'),
  // SHA-256 of the owner's Secure Boot V2 public key (what `espsecure signature-info-v2`
  // prints as "Public key digest"). Only builds signed with this key are accepted.
  // Public information, not a secret.
  signingKeyDigest: (env.SIGNING_KEY_DIGEST || '').replace(/[\s:]/g, '').toLowerCase(),
  // Optional: one speaker key from a secret; its device row is made on first poll.
  speakerKey: env.SPEAKER_KEY || '',
  board: env.BOARD || 'muse-waveshare-s3-audio',
  devicePageDir: path.resolve(root, env.DEVICE_PAGE_DIR || '../device-page'),
  // Text-to-speech: OpenAI if a key is set, else macOS `say` + ffmpeg (local), else none (chime only).
  openaiKey: env.OPENAI_API_KEY || '',
  ttsModel: env.TTS_MODEL || 'gpt-4o-mini-tts',
  ttsVoice: env.TTS_VOICE || 'alloy',
  ttsLocalVoice: env.TTS_LOCAL_VOICE || '',
  pollSeconds: Number(env.POLL_SECONDS || 60),
  // Quiet hours in the site's time zone, e.g. "22-7". Empty = none.
  quietHours: env.QUIET_HOURS || '',
  timeZone: env.TZ || Intl.DateTimeFormat().resolvedOptions().timeZone,
  // Minimum seconds between two polls of one speaker (it re-checks 3 s after playing).
  pollMinGapS: Number(env.POLL_MIN_GAP_S || 2),
  maxUploadBytes: 8 * 1024 * 1024,
};

if (!/^[0-9a-f]{64}$/.test(config.signingKeyDigest)) {
  console.error('SIGNING_KEY_DIGEST must be the 64-hex-digit public key digest of your signing key (see .env.example)');
  process.exit(1);
}
if (config.adminToken.length < 16) {
  console.error('ADMIN_TOKEN must be at least 16 characters');
  process.exit(1);
}
