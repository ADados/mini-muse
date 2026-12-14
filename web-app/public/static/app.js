const $ = (s) => document.querySelector(s);
const esc = (s) => String(s ?? '').replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));

async function api(path, opts = {}) {
  const res = await fetch(path, {
    ...opts,
    headers: { 'X-Requested-With': 'mini-muse', ...(opts.json ? { 'Content-Type': 'application/json' } : {}), ...opts.headers },
    body: opts.json ? JSON.stringify(opts.json) : opts.body,
  });
  if (res.status === 401) { location.href = '/login'; throw new Error('signed out'); }
  const data = res.headers.get('content-type')?.includes('json') ? await res.json() : null;
  if (!res.ok) throw new Error(data?.error || `HTTP ${res.status}`);
  return data;
}

function ago(t) {
  if (!t) return 'never';
  const s = Math.round((Date.now() - new Date(t)) / 1000);
  if (s < 60) return `${s} s ago`;
  if (s < 3600) return `${Math.round(s / 60)} min ago`;
  if (s < 86400) return `${Math.round(s / 3600)} h ago`;
  return `${Math.round(s / 86400)} d ago`;
}
const when = (t) => (t ? new Date(t).toLocaleString([], { dateStyle: 'medium', timeStyle: 'short' }) : '');
function uptime(s) {
  if (s == null) return '–';
  const d = Math.floor(s / 86400), h = Math.floor((s % 86400) / 3600), m = Math.floor((s % 3600) / 60);
  return d ? `${d} d ${h} h` : h ? `${h} h ${m} min` : `${m} min`;
}
function signal(r) {
  if (r == null) return ['–', ''];
  return [`${r} dBm`, r >= -60 ? 'good' : r >= -72 ? 'fair' : 'poor'];
}

let info = { poll_seconds: 60 };

// ---------- speaker ----------
async function loadDevices() {
  const devices = await api('/api/devices');
  const el = $('#devices');
  if (!devices.length) {
    el.innerHTML = `<p class="muted">No speaker yet. Click <b>Add speaker</b> to make its key, then set it on the speaker over USB.</p>`;
    return;
  }
  el.innerHTML = devices.map((d) => {
    const online = d.last_seen_at && Date.now() - new Date(d.last_seen_at) < 3 * info.poll_seconds * 1000;
    const batt = d.battery_percent == null && d.battery_mv == null
      ? `<div class="value">–</div><div class="sub">No battery reading</div>`
      : `<div class="value">${d.battery_percent ?? '–'} %</div><div class="sub">${d.battery_mv != null ? (d.battery_mv / 1000).toFixed(2) + ' V' : ''}${d.usb ? ' · on computer USB' : ''}</div>`;
    const [sig, q] = signal(d.wifi_rssi);
    return `<div class="device">
      <div class="row between">
        <div><b>${esc(d.name)}</b> <span class="pill ${online ? 'ok' : 'muted'}">${online ? 'online' : d.last_seen_at ? 'last seen ' + ago(d.last_seen_at) : 'never connected'}</span>
          ${d.state === 'busy' ? '<span class="pill warn">in a conversation</span>' : ''}</div>
        <div><button class="small" data-rekey="${d.id}">New key</button><button class="small" data-deldev="${d.id}">Remove</button></div>
      </div>
      <div class="stats">
        <div class="stat"><div class="label">Battery</div>${batt}</div>
        <div class="stat"><div class="label">Wi-Fi signal</div><div class="value">${sig}</div><div class="sub">${q}</div></div>
        <div class="stat"><div class="label">Firmware</div><div class="value small">${esc(d.firmware || '–')}</div></div>
        <div class="stat"><div class="label">Uptime</div><div class="value">${uptime(d.uptime_s)}</div><div class="sub">last check ${ago(d.last_seen_at)}</div></div>
      </div>
      ${d.battery_percent == null && d.last_seen_at ? '<p class="muted small">The board reads its battery only once the 0-ohm link to GPIO1 is fitted; until then it reports none.</p>' : ''}
    </div>`;
  }).join('');
}

function showKey(key) {
  const site = location.origin;
  const box = $('#new-key');
  box.hidden = false;
  box.innerHTML = `<b>Speaker key (shown once; copy it now):</b>
    <pre>${esc(key)}</pre>
    <p class="small">With the speaker plugged into this computer by USB, run:</p>
    <pre>printf '&gt;notify.url=${esc(site)}/api/speaker/poll\\n' &gt; /dev/cu.usbmodem2101
printf '&gt;notify.key=${esc(key)}\\n' &gt; /dev/cu.usbmodem2101</pre>
    <p class="muted small">The speaker only accepts https:// addresses, so use your deployed or tunnelled https address in place of ${esc(site)} if this is http.</p>`;
}

$('#add-device').onclick = async () => {
  const name = prompt('Name for the speaker', 'Mini Muse speaker');
  if (name == null) return;
  const d = await api('/api/devices', { method: 'POST', json: { name } });
  showKey(d.key);
  loadDevices();
};
$('#devices').onclick = async (e) => {
  const re = e.target.dataset.rekey, del = e.target.dataset.deldev;
  if (re && confirm('Make a new key? The speaker stops checking in until you set the new key on it.')) {
    showKey((await api(`/api/devices/${re}/key`, { method: 'POST' })).key);
  }
  if (del && confirm('Remove this speaker and its notifications?')) {
    await api(`/api/devices/${del}`, { method: 'DELETE' });
    loadDevices(); loadNotifications();
  }
};

// ---------- notifications ----------
const STATUS = { pending: ['waiting', 'warn'], delivered: ['played', 'ok'], muted: ['not heard (muted)', 'muted'], failed: ['failed', 'bad'] };

async function loadNotifications() {
  const list = await api('/api/notifications');
  $('#notify-list').innerHTML = list.length ? list.map((n) => {
    const [label, cls] = STATUS[n.status] || [n.status, 'muted'];
    const extra = n.status === 'delivered' ? ` ${when(n.delivered_at)}`
      : n.status === 'pending' && n.deliver_after && new Date(n.deliver_after) > Date.now() ? ` until ${when(n.deliver_after)}`
      : n.attempts ? ` (${n.attempts} tries)` : '';
    return `<tr>
      <td>${esc(n.text)} ${n.has_audio ? `<button class="small" data-play="${n.id}" title="Listen">▶</button>` : '<span class="muted small">(ping only)</span>'}</td>
      <td><span class="pill ${cls}">${label}</span><span class="muted small">${esc(extra)}</span></td>
      <td class="muted small">${when(n.created_at)}</td>
      <td><button class="small" data-resend="${n.id}">Resend</button><button class="small" data-del="${n.id}">Delete</button></td>
    </tr>`;
  }).join('') : `<tr><td colspan="4" class="muted">No notifications yet.</td></tr>`;
}

$('#notify-form').text.oninput = (e) => { $('#count').textContent = e.target.value.length; };
$('#notify-form').onsubmit = async (e) => {
  e.preventDefault();
  const f = e.target;
  const btn = f.querySelector('button');
  btn.disabled = true;
  $('#notify-msg').textContent = 'Making the speech…';
  try {
    const out = await api('/api/notifications', { method: 'POST', json: {
      text: f.text.value, chime: f.chime.checked,
      deliver_after: f.deliver_after.value ? new Date(f.deliver_after.value).toISOString() : null,
    } });
    $('#notify-msg').textContent = out.audio ? 'Queued. The speaker plays it at its next check.' : 'Queued without speech (no text-to-speech available): the speaker plays the ping only.';
    f.text.value = ''; $('#count').textContent = '0';
    loadNotifications();
  } catch (err) {
    $('#notify-msg').textContent = err.message;
  } finally {
    btn.disabled = false;
  }
};
let audioEl;
$('#notify-list').onclick = async (e) => {
  const { play, resend, del } = e.target.dataset;
  if (play) { audioEl?.pause(); audioEl = new Audio(`/api/notifications/${play}/audio`); audioEl.play(); }
  if (resend) { await api(`/api/notifications/${resend}/resend`, { method: 'POST' }); loadNotifications(); }
  if (del) { await api(`/api/notifications/${del}`, { method: 'DELETE' }); loadNotifications(); }
};

// ---------- firmware ----------
async function loadFirmware() {
  const { releases, trusted_key_digest, board } = await api('/api/firmware');
  $('#latest-url').textContent = `${location.origin}/device/firmware/${board}/latest.json`;
  $('#key-digest').textContent = trusted_key_digest.slice(0, 16) + '…';
  $('#key-digest').title = trusted_key_digest;
  $('#fw-list').innerHTML = releases.length ? releases.map((r) => `<tr>
    <td>${r.id}</td>
    <td><code>${esc(r.version)}</code> ${r.is_current ? '<span class="pill ok">live</span>' : ''}</td>
    <td class="muted small">${esc(r.build_date)}<br>IDF ${esc(r.idf_version)}</td>
    <td class="muted small">${(r.size / 1048576).toFixed(2)} MB</td>
    <td class="muted small">${r.downloads}</td>
    <td class="small">${esc(r.notes || '')}</td>
    <td>${r.is_current ? '' : `<button class="small" data-pub="${r.id}">Publish</button><button class="small" data-delfw="${r.id}">Delete</button>`}</td>
  </tr>`).join('') : `<tr><td colspan="7" class="muted">No firmware yet.</td></tr>`;
}

$('#fw-form').onsubmit = async (e) => {
  e.preventDefault();
  const f = e.target;
  const fd = new FormData(f);
  fd.set('publish', f.publish.checked ? '1' : '0');
  for (const n of ['bootloader', 'partition_table', 'ota_data']) if (!f[n].files.length) fd.delete(n);
  const msg = $('#fw-msg');
  msg.className = 'small muted';
  msg.textContent = 'Checking the signature…';
  try {
    const out = await api('/api/firmware', { method: 'POST', body: fd });
    msg.className = 'small';
    msg.textContent = `Release ${out.id}: ${out.version}${out.published ? ' is live. The speaker installs it at its next check (within 6 h, or >update.check over USB).' : ' uploaded (not published).'}`;
    f.reset();
    loadFirmware();
  } catch (err) {
    msg.className = 'small error';
    msg.textContent = err.message;
  }
};
$('#fw-list').onclick = async (e) => {
  const { pub, delfw } = e.target.dataset;
  if (pub && confirm('Publish this release? Speakers install it at their next check.')) { await api(`/api/firmware/${pub}/publish`, { method: 'POST' }); loadFirmware(); }
  if (delfw && confirm('Delete this release?')) { await api(`/api/firmware/${delfw}`, { method: 'DELETE' }); loadFirmware(); }
};

// ---------- start ----------
info = await api('/api/info');
await Promise.all([loadDevices(), loadNotifications(), loadFirmware()]);
setInterval(() => { loadDevices(); loadNotifications(); }, 15000);
