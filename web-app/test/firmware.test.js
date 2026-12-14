import assert from 'node:assert/strict';
import fs from 'node:fs';
import { test } from 'node:test';
import { inspectFirmware, verifySignature } from '../src/firmware.js';

const BIN = new URL('../../device-page/firmware/muse-waveshare-s3-audio/muse-gadget.bin', import.meta.url);
const OWNER = '2757297b908f62d6653973b452b90a370b8125b282286f69afb01f8af2789d5c';
const bin = fs.readFileSync(BIN);

test('accepts the owner-signed build and reads its version', () => {
  const info = inspectFirmware(bin, OWNER);
  assert.equal(info.keyDigest, OWNER);
  assert.match(info.version, /^\d+\.\d+\.\d+/);
  assert.equal(info.project, 'muse-gadget');
});

test('refuses a build signed with another key', () => {
  assert.throws(() => inspectFirmware(bin, '0'.repeat(64)), /another key/);
});

test('refuses a changed image', () => {
  const b = Buffer.from(bin);
  b[10000] ^= 1;
  assert.throws(() => verifySignature(b), /digest doesn't match/);
});

test('refuses a forged digest (signature no longer verifies)', () => {
  const b = Buffer.from(bin);
  b[10000] ^= 1;
  // patch the block's digest and CRC to match the changed image: only the RSA check can catch it
  const crypto = nodeCrypto;
  const off = b.length - 4096;
  crypto.createHash('sha256').update(b.subarray(0, off)).digest().copy(b, off + 4);
  b.writeUInt32LE(crc32(b.subarray(off, off + 1196)), off + 1196);
  assert.throws(() => verifySignature(b), /signature doesn't verify/);
});

test('refuses an unsigned image', () => {
  assert.throws(() => verifySignature(bin.subarray(0, bin.length - 4096 + 100)), /multiple of 4096/);
});

import nodeCrypto from 'node:crypto';
function crc32(buf) {
  let c = 0xffffffff;
  for (const x of buf) { c ^= x; for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1; }
  return (c ^ 0xffffffff) >>> 0;
}
