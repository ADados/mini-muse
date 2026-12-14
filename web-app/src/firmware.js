// Checks an ESP32 app image (muse-gadget.bin) before the site will offer it:
//  - it's an ESP app image with an app descriptor (version, project, IDF version),
//  - it carries a valid Secure Boot V2 RSA-3072 signature block (as `espsecure sign-data --version 2` makes),
//  - the signing public key is the owner's (its digest matches SIGNING_KEY_DIGEST).
// Only the public key inside the image is used: the private key never comes near the site.
import crypto from 'node:crypto';

const SECTOR = 4096;
const SIG_BLOCK_SIZE = 1216;
const SIG_MAGIC = 0xe7;
const SIG_VERSION_RSA = 0x02;
const APP_DESC_MAGIC = 0xabcd5432;

// zlib-compatible CRC-32
const CRC_TABLE = (() => {
  const t = new Uint32Array(256);
  for (let n = 0; n < 256; n++) {
    let c = n;
    for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
    t[n] = c >>> 0;
  }
  return t;
})();
function crc32(buf) {
  let c = 0xffffffff;
  for (const b of buf) c = CRC_TABLE[(c ^ b) & 0xff] ^ (c >>> 8);
  return (c ^ 0xffffffff) >>> 0;
}

const cstr = (buf) => {
  const end = buf.indexOf(0);
  return buf.subarray(0, end < 0 ? buf.length : end).toString('latin1');
};
const b64url = (buf) => Buffer.from(buf).toString('base64url');

/** The app descriptor right after the image header and first segment header. */
export function readAppDescriptor(bin) {
  if (bin.length < 256 || bin[0] !== 0xe9) throw new Error('not an ESP32 app image (no 0xE9 header)');
  if (bin.readUInt32LE(32) !== APP_DESC_MAGIC) throw new Error('no app descriptor in the image');
  return {
    version: cstr(bin.subarray(48, 80)),
    project: cstr(bin.subarray(80, 112)),
    time: cstr(bin.subarray(112, 128)),
    date: cstr(bin.subarray(128, 144)),
    idfVersion: cstr(bin.subarray(144, 176)),
  };
}

/**
 * Verify the Secure Boot V2 signature. Returns { keyDigest, imageSha256 } for the first
 * valid RSA block; throws with a plain reason otherwise.
 */
export function verifySignature(bin) {
  if (bin.length < 2 * SECTOR || bin.length % SECTOR !== 0) {
    throw new Error('not a signed image: size must be a multiple of 4096 (unsigned builds are not)');
  }
  const image = bin.subarray(0, bin.length - SECTOR);
  const digest = crypto.createHash('sha256').update(image).digest();
  const reasons = [];
  for (let i = 0; i < 3; i++) {
    const off = bin.length - SECTOR + i * SIG_BLOCK_SIZE;
    const blk = bin.subarray(off, off + SIG_BLOCK_SIZE);
    if (blk[0] !== SIG_MAGIC) continue;
    if (blk.readUInt32LE(1196) !== crc32(blk.subarray(0, 1196))) { reasons.push(`block ${i}: bad CRC`); continue; }
    if (blk[1] !== SIG_VERSION_RSA) { reasons.push(`block ${i}: not an RSA signature (ECDSA isn't supported here)`); continue; }
    if (!blk.subarray(4, 36).equals(digest)) { reasons.push(`block ${i}: image digest doesn't match (the file was changed after signing)`); continue; }
    // <BBxx 32s | 384s n | I e | 384s rinv | I m'  | 384s sig | I crc | 16x>, bignums little-endian
    const n = Buffer.from(blk.subarray(36, 420)).reverse();
    const e = blk.readUInt32LE(420);
    const sig = Buffer.from(blk.subarray(812, 1196)).reverse();
    const eBuf = Buffer.alloc(4);
    eBuf.writeUInt32BE(e);
    const key = crypto.createPublicKey({
      key: { kty: 'RSA', n: b64url(n), e: b64url(eBuf.subarray(eBuf.findIndex((b) => b !== 0))) },
      format: 'jwk',
    });
    const ok = crypto.verify('sha256', image, {
      key,
      padding: crypto.constants.RSA_PKCS1_PSS_PADDING,
      saltLength: 32,
    }, sig);
    if (!ok) { reasons.push(`block ${i}: signature doesn't verify`); continue; }
    const keyDigest = crypto.createHash('sha256').update(blk.subarray(36, 812)).digest('hex');
    return { keyDigest, imageSha256: crypto.createHash('sha256').update(bin).digest('hex') };
  }
  throw new Error(reasons.length ? `not signed correctly: ${reasons.join('; ')}` : 'not signed: no signature block');
}

/** Everything the upload route needs, or throws. */
export function inspectFirmware(bin, trustedKeyDigest) {
  const desc = readAppDescriptor(bin);
  const sig = verifySignature(bin);
  if (sig.keyDigest !== trustedKeyDigest) {
    throw new Error(`signed with another key (digest ${sig.keyDigest}); the speaker only accepts ${trustedKeyDigest}`);
  }
  return { ...desc, ...sig, size: bin.length };
}

/** Light sanity checks for the USB installer's other images. */
export function checkPart(name, buf) {
  if (!buf) return;
  if (name === 'bootloader_bin' && buf[0] !== 0xe9) throw new Error('bootloader.bin is not an ESP image');
  if (name === 'partition_table_bin' && !(buf[0] === 0xaa && buf[1] === 0x50)) throw new Error('partition-table.bin is not a partition table');
  if (buf.length > 512 * 1024) throw new Error(`${name} is too large`);
}
