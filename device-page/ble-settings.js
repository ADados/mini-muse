// Bluetooth settings for the Mini Muse speaker (Web Bluetooth: Chrome or Edge
// on a computer or Android; not Safari or iPhone).
//
// The speaker's settings service (components/muse/muse_ble.c in the firmware):
//   service 4d757365-0001-4000-8000-6a6f6c6c7900
//   command 4d757365-0002-...  write "key=value" lines
//   status  4d757365-0003-...  read: a JSON blob; notify: "<cmd>: <result>"
// Both need a bond made with a passkey. The speaker has no screen, so it reads
// the six-digit code aloud; the computer asks for it.
// Wi-Fi and SDK token writes are taken only within 10 minutes of turning
// Bluetooth setup on (double-press KEY2), or any time before the speaker is
// set up. The token is write-only: the status says only whether one is stored.

import { isSdkToken } from "./sdk-token.js";

const uuid = (n) => `4d757365-000${n}-4000-8000-6a6f6c6c7900`;
const SERVICE = uuid(1), COMMAND = uuid(2), STATUS = uuid(3), OTA = uuid(4);
// The firmware this site hosts for Wi-Fi updates (publish-update.sh).
const SITE_IMAGE = "firmware/muse-waveshare-s3-audio/muse-gadget.bin";
const $ = (id) => document.getElementById(id);

let device = null, command = null, status = null, otaChar = null;
let waiting = null;   // resolves with the next "<cmd>: <result>" notification

function say(text, kind = "") {
  const el = $("ble-status");
  el.textContent = text;
  el.className = "status" + (kind ? " " + kind : "");
}

function show(info) {
  $("ble-connected").hidden = !info;
  $("ble-connect").textContent = info ? "Disconnect" : "Connect over Bluetooth";
  if (!info) return;
  const w = info.wifi || {};
  $("ble-name").textContent = info.name || "";
  $("ble-fw").textContent = info.fw || "";
  $("ble-wifi").textContent = w.state === "connected"
    ? `Connected to ${w.ssid} (${w.ip}, signal ${w.rssi} dBm)`
    : `${(w.state || "unknown").replace("_", " ")}${w.ssid ? ` (${w.ssid})` : ""}`;
  $("ble-token").textContent = info.sdk_token === undefined ? "unknown (older firmware)"
    : info.sdk_token ? "Set" : "Not set: send it below";
  $("ble-volume").value = info.volume ?? 0;
  $("ble-volume-out").textContent = info.volume ?? "";
}

async function readStatus() {
  const value = await status.readValue();
  return JSON.parse(new TextDecoder().decode(value));
}

// Sends one line and waits for the speaker's answer for it.
async function send(line, timeoutMs = 5000) {
  const name = line.split("=")[0];
  const answer = new Promise((resolve) => { waiting = { name, resolve }; });
  await command.writeValueWithResponse(new TextEncoder().encode(line));
  const result = await Promise.race([answer, new Promise((r) => setTimeout(() => r(null), timeoutMs))]);
  waiting = null;
  if (result === null) return "ok";   // an older speaker that sends no answer
  if (result !== "ok") throw new Error(result);
  return result;
}

function onNotify(event) {
  const text = new TextDecoder().decode(event.target.value);
  const cut = text.indexOf(": ");
  if (!waiting || cut < 0 || text.slice(0, cut) !== waiting.name) return;
  waiting.resolve(text.slice(cut + 2));
}

function onGone() {
  device = command = status = otaChar = null;
  show(null);
  say("Disconnected.");
}

async function connect() {
  if (!navigator.bluetooth) {
    say("This browser has no Bluetooth. Use Chrome or Edge on a computer or Android phone.", "error");
    return;
  }
  say("Pick the speaker (MuseGadget-...) in the list.");
  device = await navigator.bluetooth.requestDevice({
    filters: [{ namePrefix: "MuseGadget" }, { services: [SERVICE] }],
    optionalServices: [SERVICE],
  });
  device.addEventListener("gattserverdisconnected", onGone);
  say("Connecting... If your computer asks for a code, the speaker reads it out loud.");
  const server = await device.gatt.connect();
  const service = await server.getPrimaryService(SERVICE);
  command = await service.getCharacteristic(COMMAND);
  status = await service.getCharacteristic(STATUS);
  otaChar = await service.getCharacteristic(OTA).catch(() => null);   // older firmware has none
  const info = await readStatus();   // the first secure read: this is where pairing happens
  await status.startNotifications();
  status.addEventListener("characteristicvaluechanged", onNotify);
  show(info);
  say("Connected.", "ok");
}

async function setWifi(event) {
  event.preventDefault();
  const ssid = $("ble-ssid").value.trim(), pass = $("ble-pass").value;
  if (!ssid) return say("Enter the network name.", "error");
  say("Sending the Wi-Fi network...");
  await send(`wifi.ssid=${ssid}`);
  await send(`wifi.pass=${pass}`);
  await send("wifi.connect");
  $("ble-pass").value = "";
  say("Sent. The speaker is joining the network...", "ok");
  for (let i = 0; i < 15; i++) {
    await new Promise((r) => setTimeout(r, 2000));
    const info = await readStatus();
    show(info);
    if (info.wifi?.state === "connected" && info.wifi.ssid === ssid) return say(`Joined ${ssid}.`, "ok");
    if (info.wifi?.state === "failed") return say("The speaker couldn't join. Check the password.", "error");
  }
  say("Still joining. Read the status again in a moment.");
}

async function setToken(event) {
  event.preventDefault();
  const token = $("ble-token-input").value.trim();
  if (!isSdkToken(token)) return say("That isn't an SDK token. It starts with mgst_ and is 48 characters long.", "error");
  say("Sending the token...");
  await send(`sdk_token=${token}`);
  $("ble-token-input").value = "";
  say("Token stored. The speaker restarts now; add it in the Muse app once it's back.", "ok");
}

// Sends a firmware image over the data characteristic: each write is a
// little-endian u32 offset, then up to 240 bytes. Bursts without a response,
// with every 8th write acknowledged so the queue never runs away; falls back
// to acknowledged writes where a burst write fails.
async function sendImage(bytes) {
  if (!otaChar) throw new Error("This speaker's firmware can't update over Bluetooth yet. Update it over Wi-Fi or USB once.");
  const CHUNK = 240;
  await send(`ota.begin=${bytes.length}`);
  let burst = typeof otaChar.writeValueWithoutResponse === "function";
  const started = Date.now();
  for (let off = 0, i = 0; off < bytes.length; off += CHUNK, i++) {
    const part = bytes.subarray(off, Math.min(off + CHUNK, bytes.length));
    const pkt = new Uint8Array(4 + part.length);
    new DataView(pkt.buffer).setUint32(0, off, true);
    pkt.set(part, 4);
    if (burst && i % 8 !== 7) {
      try { await otaChar.writeValueWithoutResponse(pkt); continue; } catch { burst = false; }
    }
    await otaChar.writeValueWithResponse(pkt);
    if (i % 40 === 0) {
      const done = Math.min(off + CHUNK, bytes.length), secs = (Date.now() - started) / 1000;
      const left = secs > 2 ? Math.round((bytes.length - done) / (done / secs)) : null;
      $("ble-ota-progress").value = done / bytes.length;
      say(`Sending firmware: ${Math.floor((100 * done) / bytes.length)}%${left !== null ? `, about ${left} s left` : ""}. Keep this page open.`);
    }
  }
  $("ble-ota-progress").value = 1;
  say("Checking the firmware on the speaker...");
  await send("ota.end", 60000);
  say("Installed. The speaker restarts into the new firmware now.", "ok");
}

async function updateFromSite() {
  say("Downloading the latest firmware from this site...");
  const res = await fetch(SITE_IMAGE, { cache: "no-store" });
  if (!res.ok) throw new Error(`No firmware on this site yet (HTTP ${res.status}).`);
  await sendImage(new Uint8Array(await res.arrayBuffer()));
}

async function updateFromFile() {
  const file = $("ble-ota-file").files?.[0];
  if (!file) return say("Pick a muse-gadget.bin file first.", "error");
  await sendImage(new Uint8Array(await file.arrayBuffer()));
}

function guard(fn) {
  return async (event) => {
    try {
      await fn(event);
    } catch (err) {
      const text = String(err?.message || err);
      if (/locked/.test(text)) {
        say("The speaker is locked. Double-press KEY2 (it says \"Bluetooth setup is on\"), then try again within 10 minutes.", "error");
      } else if (/^ota\.|refused|signed|busy|out of order|incomplete/.test(text)) {
        $("ble-ota-progress").value = 0;
        say(`Firmware update failed: ${text}`, "error");
      } else if (/not in this build/.test(text)) {
        say("This speaker's firmware can't take settings like this over Bluetooth. Update it first.", "error");
      } else if (/cancel/i.test(text) || err?.name === "NotFoundError") {
        say("");
      } else if (/authentic|security|pair/i.test(text)) {
        say("Pairing failed. Remove the speaker from your computer's Bluetooth devices, then connect again.", "error");
      } else {
        say(text, "error");
      }
    }
  };
}

export function initBleSettings() {
  if (!$("ble-card")) return;
  if (!navigator.bluetooth) {
    $("ble-unsupported").hidden = false;
    $("ble-connect").disabled = true;
  }
  $("ble-connect").addEventListener("click", guard(async () => {
    if (device?.gatt?.connected) return device.gatt.disconnect();
    await connect();
  }));
  $("ble-wifi-form").addEventListener("submit", guard(setWifi));
  $("ble-token-form").addEventListener("submit", guard(setToken));
  $("ble-ota-site").addEventListener("click", guard(updateFromSite));
  $("ble-ota-file").addEventListener("change", guard(updateFromFile));
  $("ble-refresh").addEventListener("click", guard(async () => { show(await readStatus()); say("Updated.", "ok"); }));
  $("ble-volume").addEventListener("input", () => { $("ble-volume-out").textContent = $("ble-volume").value; });
  $("ble-volume").addEventListener("change", guard(async () => {
    await send(`volume=${$("ble-volume").value}`);
    say("Volume set.", "ok");
  }));
  $("ble-forget").addEventListener("click", guard(async () => {
    if (!confirm("Forget every saved Wi-Fi network on the speaker? It goes offline until you send a new one.")) return;
    await send("wifi.forget");
    show(await readStatus());
    say("Saved networks forgotten.", "ok");
  }));
}
