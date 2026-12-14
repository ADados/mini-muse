// Text-to-speech for notifications. Returns { audio: Buffer, type } or null (chime only).
//  1. OpenAI speech API when OPENAI_API_KEY is set (works on Replit).
//  2. macOS `say` + ffmpeg when running locally on a Mac.
import { execFile } from 'node:child_process';
import fs from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import { promisify } from 'node:util';
import { config } from './config.js';

const run = promisify(execFile);

async function openai(text) {
  const res = await fetch('https://api.openai.com/v1/audio/speech', {
    method: 'POST',
    headers: { Authorization: `Bearer ${config.openaiKey}`, 'Content-Type': 'application/json' },
    body: JSON.stringify({ model: config.ttsModel, voice: config.ttsVoice, input: text, response_format: 'mp3' }),
    signal: AbortSignal.timeout(30_000),
  });
  if (!res.ok) throw new Error(`OpenAI TTS ${res.status}`);
  return { audio: Buffer.from(await res.arrayBuffer()), type: 'audio/mpeg' };
}

async function macSay(text) {
  const dir = await fs.mkdtemp(path.join(os.tmpdir(), 'mm-tts-'));
  try {
    const aiff = path.join(dir, 'a.aiff');
    const mp3 = path.join(dir, 'a.mp3');
    const args = config.ttsLocalVoice ? ['-v', config.ttsLocalVoice, '-o', aiff, '--', text] : ['-o', aiff, '--', text];
    await run('say', args, { timeout: 30_000 });
    // mono 22.05 kHz 48 kbps: small and well inside what the speaker decodes
    await run('ffmpeg', ['-y', '-loglevel', 'error', '-i', aiff, '-ac', '1', '-ar', '22050', '-b:a', '48k', mp3], { timeout: 30_000 });
    return { audio: await fs.readFile(mp3), type: 'audio/mpeg' };
  } finally {
    await fs.rm(dir, { recursive: true, force: true });
  }
}

let localOk;
async function localAvailable() {
  if (localOk === undefined) {
    localOk = process.platform === 'darwin' &&
      (await run('which', ['ffmpeg']).then(() => true, () => false));
  }
  return localOk;
}

export async function ttsEngine() {
  if (config.openaiKey) return 'openai';
  if (await localAvailable()) return 'macos-say';
  return 'none';
}

export async function synthesize(text) {
  const engine = await ttsEngine();
  try {
    if (engine === 'openai') return await openai(text);
    if (engine === 'macos-say') return await macSay(text);
  } catch (e) {
    console.warn(`tts failed (${engine}): ${e.message}; sending chime only`);
  }
  return null;
}
