// Mach-Logic-Pro / Ficus-GW web pages - shared JavaScript.
// On the board the pages talk to the API below. Opened on the laptop
// (file:// or Live Server) they show SAMPLE data, so the design can be
// worked on without hardware.
//
//   GET  /api/status            live values                      (login)
//   POST /api/login             user, pass -> session cookie
//   POST /api/logout
//   GET  /api/settings          current settings, no passwords   (login)
//   POST /api/settings          save -> board restarts           (login)
//   GET  /api/wifi              scan nearby WiFi networks (~2 s) (login)
//   GET  /api/modbus            Modbus line + register groups    (login)
//   POST /api/modbus            save, used at once (no restart)  (login)
//   POST /api/modbus/test       read the form's groups once      (login)
//   GET  /api/ai                analog inputs: enable, min, max  (login)
//   POST /api/ai                save, used at once (no restart)  (login)

// Where the page runs:
//  - on the board (http://192.168.4.1)       -> real data from /api/... (login needed)
//  - on the laptop (file:// or Live Server)   -> SAMPLE data ("Design preview")
const LOCAL = location.protocol === 'file:' ||
              ['localhost', '127.0.0.1'].includes(location.hostname);
const DEMO  = LOCAL;
const API   = '';

const SAMPLE_STATUS = {
  link: 'gsm', mqtt: true, internet: 'ok', inet_age: 42, csq: 18, dbm: -77, ap: 'Ficus-GW-a1678c', fw: '0.2.0-dev', tz: 'IST', tz_s: 19800, faults: ['RTC fault or RTC coin cell empty'],
  // per channel: count 0..100 (= 4..20 mA), value = sensor reading between min and max (sent to MQTT)
  ai: [
    { en: 1, mA: 12.00, count: 50.00, value: 10.00, min: -50, max: 70, status: 'OK' },
    { en: 1, mA: 0.00,  count: 0,     value: 0,     min: 0,   max: 100, status: 'OPEN' },
    { en: 1, mA: 8.00,  count: 25.00, value: 2.50,  min: 0,   max: 10,  status: 'OK' },
    { en: 0, mA: 0, count: 0, value: 0, min: 0, max: 100, status: 'OFF' }, { en: 0, mA: 0, count: 0, value: 0, min: 0, max: 100, status: 'OFF' },
    { en: 0, mA: 0, count: 0, value: 0, min: 0, max: 100, status: 'OFF' }, { en: 0, mA: 0, count: 0, value: 0, min: 0, max: 100, status: 'OFF' },
    { en: 0, mA: 0, count: 0, value: 0, min: 0, max: 100, status: 'OFF' }
  ],
  // per DI / DO: enabled on the Digital tab + live state
  dio: {
    di: [{ en: 1, on: 1 }, { en: 1, on: 0 }, { en: 1, on: 0 }, { en: 1, on: 1 },
         { en: 0, on: 0 }, { en: 0, on: 0 }, { en: 0, on: 0 }, { en: 0, on: 0 }],
    do: [{ en: 1, on: 1 }, { en: 1, on: 0 }, { en: 1, on: 0 }, { en: 1, on: 0 },
         { en: 0, on: 0 }, { en: 0, on: 0 }, { en: 0, on: 0 }, { en: 0, on: 0 }]
  },
  payload: {
    location: 'Pune', name: 'sozo', deviceID: '98c377a1678c', type: 'Ficus-GW',
    timestamp: 1796730038, ip: '192.168.1.44', mac: '98:c3:77:a1:67:8c', imei: '', simnumber: '', sigQ: '',
    modbus: [{ id: 1, '40100': 240.98, '40102': 240.88, '40104': 240.66, '40136': null, '40138': 'COM-ERROR' }],
    AI1: 10.00, AI3: 2.50, DI1: 1, DI2: 0, DI3: 0, DI4: 1, DO1: 1, DO2: 0, DO3: 0, DO4: 0   // only enabled channels
  }
};
const SAMPLE_DIO = { di: [1, 1, 1, 1, 0, 0, 0, 0], do: [1, 1, 1, 1, 0, 0, 0, 0] };
const SAMPLE_SETTINGS = {
  link: 'eth', wifi_ssid: 'office-wifi', apn: 'airteliot.com', mqtt_uri: 'mqtt://broker:1883',
  mqtt_user: 'user', mqtt_prefix: 'Org_sozo', location: 'Pune', name: 'sozo',
  eth_mode: 'dhcp', eth_ip: '', eth_mask: '255.255.255.0', eth_gw: '', eth_dns: ''
};
const SAMPLE_MODBUS = {
  baud: 9600, data_bits: 8, parity: 'N', stop_bits: 1, poll_ms: 2000, timeout_ms: 300, max_groups: 8, max_addr: 32,
  groups: [
    { id: 1, type: 4, data_type: 4, word_order: 1, plc: 1, mf: 1, addr: '40100, 40102, 40104' },
    { id: 1, type: 1, data_type: 1, word_order: 0, plc: 1, mf: 1, addr: '10003-10005' }
  ]
};

const SAMPLE_AI = { ch: [
  { en: 1, min: -50, max: 70 }, { en: 1, min: 0, max: 100 }, { en: 1, min: 0, max: 10 }, { en: 0, min: 0, max: 100 },
  { en: 0, min: 0, max: 100 }, { en: 0, min: 0, max: 100 }, { en: 0, min: 0, max: 100 }, { en: 0, min: 0, max: 100 }
] };

const SAMPLE_WIFI = [
  { ssid: 'office-wifi', rssi: -48, secure: true },
  { ssid: 'Plant-Floor-2', rssi: -63, secure: true },
  { ssid: 'Guest', rssi: -79, secure: false }
];

const $ = id => document.getElementById(id);

// File name of the current page, e.g. "settings.html" ("/" on the board = home page)
const page = () => location.pathname.split('/').pop() || 'index.html';

// Only our own pages are allowed as a return address after login
const PAGES = ['index.html', 'settings.html', 'analog.html', 'digital.html', 'modbus.html'];
function nextPage(fallback) {
  const n = new URLSearchParams(location.search).get('next');
  return PAGES.includes(n) ? n : fallback;
}
function go(url) { location.replace(url); }

function demoBanner() {
  if (!LOCAL) return;
  const d = document.createElement('div');
  d.className = 'demo';
  d.textContent = 'Design preview - sample data (not connected to a board)';
  document.body.prepend(d);
}

// fetch wrapper: returns JSON, sends to the login page on 401
async function api(path, opts = {}) {
  const r = await fetch(API + path, Object.assign({ credentials: 'same-origin' }, opts));
  if (r.status === 401 && path !== '/api/login') {        // login itself reports the error
    go('login.html?next=' + encodeURIComponent(page()));
    throw new Error('login required');
  }
  const j = await r.json();
  if (!r.ok) throw new Error(j.error || ('HTTP ' + r.status));
  return j;
}

// ---------------------------------------------------------------- status page
const kv  = (k, v) => `<div>${k}: <b>${v}</b></div>`;
const esc = v => String(v).replace(/[&<>"]/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c]));
const LINKS = { eth: 'Ethernet', wifi: 'WiFi', gsm: 'GSM' };

// Signal strength (GSM / WiFi) from CSQ 0..31 (99 = unknown): 4 bars + words.
// CSQ >= 20 excellent, 15-19 good, 10-14 fair, 2-9 weak, 0-1 no signal (usual GSM bands).
function signalHtml(link, csq, dbm) {
  if (link === 'eth' || csq === undefined) return '';
  if (csq === 99 || csq < 0) return '<span class="muted">no signal / unknown</span>';
  const [n, word, cls] = csq >= 20 ? [4, 'Excellent', 'ok'] : csq >= 15 ? [3, 'Good', 'ok'] :
                         csq >= 10 ? [2, 'Fair', 'warn'] : csq >= 2 ? [1, 'Weak', 'bad'] : [0, 'No signal', 'bad'];
  let bars = '';
  for (let i = 1; i <= 4; i++) bars += `<i class="${i <= n ? 'on ' + cls : ''}" style="height:${3 + i * 3}px"></i>`;
  return `<span class="sigbars">${bars}</span> <b>${word}</b> <span class="muted">${dbm} dBm · CSQ ${csq}</span>`;
}

function logoutButton() {
  const lo = $('logout');
  if (lo) lo.onclick = async ev => {
    ev.preventDefault();
    if (!LOCAL) await fetch('/api/logout', { method: 'POST' }).catch(() => {});
    go('login.html');
  };
}

async function initStatus() {
  demoBanner();
  logoutButton();
  const draw = d => {
    const p = d.payload;
    $('title').textContent = 'Ficus-GW · ' + p.deviceID;
    const conn = $('conn');
    conn.className = 'pill ' + (d.mqtt ? 'ok' : 'bad');
    conn.textContent = d.mqtt ? 'Connected' : 'Offline';

    $('dev').innerHTML =
      kv('Link', LINKS[d.link] || d.link) +
      kv('Location', esc(p.location) + ' / ' + esc(p.name)) +
      kv('IP', p.ip || '-') +
      kv('MAC', p.mac) +
      `<div>MQTT: ${d.mqtt ? '<span class="tag ok">connected</span>' : '<span class="tag bad">not connected</span>'}</div>` +
      // internet check (older firmware sends no "internet": row left out)
      (d.internet === undefined ? '' :
        `<div title="${d.inet_age ? 'checked ' + d.inet_age + ' s ago' : ''}">Internet: ` +
        (d.internet === 'ok'   ? '<span class="tag ok">established</span>' :
         d.internet === 'down' ? '<span class="tag bad">not present</span>' : '<span class="muted">checking…</span>') + '</div>') +
      (signalHtml(d.link, d.csq, d.dbm) ? `<div>Signal: ${signalHtml(d.link, d.csq, d.dbm)}</div>` : '') +
      kv('Firmware', esc(d.fw)) +
      // board faults (LED2) - older firmware sends no "faults": row left out
      (d.faults === undefined ? '' :
        '<div class="faults">Faults: ' + (d.faults.length
          ? d.faults.map(f => `<span class="tag bad">${esc(f)}</span>`).join(' ')
          : '<span class="tag ok">none</span>') + '</div>') +
      kv('Time (UTC)', p.timestamp ? new Date(p.timestamp * 1000).toISOString().replace('T', ' ').slice(0, 19) : 'not set');

    // Each channel: mA, a bar (0..100 % of 4..20 mA) and the sensor value between
    // min and max from the Analog tab (what MQTT sends). The % is in the tooltip.
    let ai = '';
    for (let i = 1; i <= 8; i++) {
      // older firmware sends no "en" / "count" / "mA": fall back to the payload value
      const raw = (d.ai && d.ai[i - 1]) || {};
      const a = { en: raw.en === undefined ? 1 : raw.en, status: raw.status || 'OPEN',
                  mA: Number(raw.mA) || 0, count: Number(raw.count !== undefined ? raw.count : p['AI' + i]) || 0,
                  value: Number(raw.value !== undefined ? raw.value : p['AI' + i]) || 0, min: raw.min, max: raw.max };
      let c = '', right;
      if (!a.en || a.status === 'OFF') { c = 'low'; right = '<span class="muted">off</span>'; }
      else if (a.status === 'OPEN') { c = 'low'; right = '<span class="tag bad">wire break</span>'; }
      else if (a.status === 'OVER') { c = 'high'; right = '<span class="tag bad">over range</span>'; }
      else right = `<b>${a.value.toFixed(2)}</b>`;
      const tip = a.en ? `title="${a.count.toFixed(2)} % of 4-20 mA (range ${a.min} to ${a.max})"` : '';
      ai += `<div class="r" ${tip}><span>AI${i}: <b>${a.en ? a.mA.toFixed(2) + ' mA' : '-'}</b></span>` +
            `<div class="bar"><i class="${c}" style="width:${a.en ? a.count : 0}%"></i></div><span class="sv">${right}</span></div>`;
    }
    $('ai').innerHTML = ai;

    // DI / DO: enabled ones show their state, switched-off ones (Digital tab) are greyed.
    // Older firmware sends no "dio": then every channel counts as enabled.
    let di = '', dout = '';
    for (let i = 1; i <= 8; i++) {
      const a = (d.dio && d.dio.di[i - 1]) || { en: 1, on: p['DI' + i] ? 1 : 0 };
      const b = (d.dio && d.dio.do[i - 1]) || { en: 1, on: p['DO' + i] ? 1 : 0 };
      di   += a.en ? `<span class="chip ${a.on ? 'on' : ''}">DI${i}</span>`
                   : `<span class="chip dis" title="switched off on the Digital tab">DI${i}</span>`;
      dout += b.en ? `<span class="sw ${b.on ? 'on' : ''}">DO${i}</span>`
                   : `<span class="sw dis" title="switched off on the Digital tab">DO${i}</span>`;
    }
    $('di').innerHTML = di;
    $('do').innerHTML = dout;

    let m = '';
    (p.modbus || []).forEach(dev => {
      m += `<div style="grid-column:1/-1">Slave ID: <b>${dev.id}</b></div>`;
      for (const k in dev) if (k !== 'id')
        m += dev[k] === null ? `<div>${k}: <span class="muted">no value</span></div>`
           : (dev[k] === 'COM-ERROR' || k === 'ERROR') ? `<div>${esc(k)}: <span class="bad">${esc(String(dev[k]))}</span></div>` : kv(k, dev[k]);
    });
    $('mb').innerHTML = m || '<div>No registers set - see the Modbus tab</div>';
  };
  const tick = async () => {
    try { draw(DEMO ? SAMPLE_STATUS : await api('/api/status')); }   // 401 -> login page
    catch (e) { $('upd').textContent = 'Board not reachable - retrying'; return; }
    document.body.classList.remove('loading');
    $('upd').textContent = 'Updated ' + new Date().toLocaleTimeString([], { hour: '2-digit', minute: '2-digit', second: '2-digit' });
  };
  tick();
  if (!DEMO) setInterval(tick, 3000);
}

// ---------------------------------------------------------------- analog tab
// Per input: enable switch, min (sensor value at 4 mA), max (at 20 mA) and the
// live count 0..100. Saved with POST /api/ai, used at once (no restart).
async function initAnalog() {
  demoBanner();
  logoutButton();
  let cfg;
  try { cfg = LOCAL ? SAMPLE_AI : await api('/api/ai'); }          // 401 -> login page
  catch (e) {
    document.body.classList.remove('loading');
    if (e.message === 'login required') return;
    $('rows').innerHTML = '<tr><td colspan="5" class="empty bad">Analog settings not available: ' + esc(e.message) +
      '.<br>The board runs older firmware - upload the new firmware (Upload), not only the web pages.</td></tr>';
    $('save').disabled = true;
    return;
  }
  if (!cfg || !Array.isArray(cfg.ch)) cfg = { ch: [] };
  document.body.classList.remove('loading');

  let rows = '';
  for (let i = 1; i <= 8; i++) {
    const c = cfg.ch[i - 1] || { en: 0, min: 0, max: 100 };
    rows += `<tr id="row${i}" class="${c.en ? '' : 'off'}"><td><b>AI${i}</b></td>` +
            `<td><label class="toggle"><input type="checkbox" name="en${i}" ${c.en ? 'checked' : ''}><span></span></label></td>` +
            `<td><input type="number" step="any" name="min${i}" value="${c.min}"></td>` +
            `<td><input type="number" step="any" name="max${i}" value="${c.max}"></td>` +
            `<td class="cnt" id="cnt${i}"><span class="muted">-</span></td></tr>`;
  }
  $('rows').innerHTML = rows;
  const f = $('form');
  for (let i = 1; i <= 8; i++)
    f.elements['en' + i].onchange = ev => $('row' + i).classList.toggle('off', !ev.target.checked);

  // live value and % (does not touch what is being typed)
  const tick = async () => {
    let d;
    try { d = LOCAL ? SAMPLE_STATUS : await api('/api/status'); }
    catch (e) { $('upd').textContent = 'Board not reachable - retrying'; return; }
    for (let i = 1; i <= 8; i++) {
      const a = d.ai && d.ai[i - 1], el = $('cnt' + i);
      if (!el) continue;
      if (!a || !a.en || a.status === 'OFF' || a.count === undefined) el.innerHTML = '<span class="muted">off</span>';
      else if (a.status === 'OPEN') el.innerHTML = '<span class="tag bad">wire break</span>';
      else el.innerHTML = `<b>${a.value.toFixed(2)}</b><small>${a.count.toFixed(2)} % · ${a.mA.toFixed(2)} mA` +
                          `${a.status === 'OVER' ? ' · over range' : ''}</small>`;
    }
    $('upd').textContent = 'Values updated ' + new Date().toLocaleTimeString([], { hour: '2-digit', minute: '2-digit', second: '2-digit' });
  };
  tick();
  if (!LOCAL) setInterval(tick, 3000);

  f.onsubmit = async ev => {
    ev.preventDefault();
    const body = new URLSearchParams();
    for (let i = 1; i <= 8; i++) {
      const en = f.elements['en' + i].checked, lo = f.elements['min' + i].value.trim(), hi = f.elements['max' + i].value.trim();
      if (en) {
        if (lo === '' || hi === '' || isNaN(Number(lo)) || isNaN(Number(hi))) {
          $('msg').innerHTML = `<span class="bad">AI${i}: enter a number for min and max</span>`; return;
        }
        if (Number(lo) === Number(hi)) { $('msg').innerHTML = `<span class="bad">AI${i}: min and max must be different</span>`; return; }
      }
      body.append('en' + i, en ? '1' : '0');
      body.append('min' + i, lo);
      body.append('max' + i, hi);
    }
    if (LOCAL) { $('msg').innerHTML = '<span class="ok">Preview only - nothing saved</span>'; return; }
    $('save').disabled = true;
    $('msg').textContent = 'Saving...';
    try {
      await api('/api/ai', { method: 'POST', body });
      $('msg').innerHTML = '<span class="ok">Saved. Used from the next reading on - no restart needed.</span>';
      tick();
    } catch (e) {
      $('msg').innerHTML = '<span class="bad">Not saved: ' + esc(e.message) + '</span>';
    }
    $('save').disabled = false;
  };
}

// ---------------------------------------------------------------- digital tab
// Per DI / DO: enable switch + live state. Saved with POST /api/dio (di1..8, do1..8),
// used at once (no restart).
async function initDigital() {
  demoBanner();
  logoutButton();
  let cfg;
  try { cfg = LOCAL ? SAMPLE_DIO : await api('/api/dio'); }         // 401 -> login page
  catch (e) {
    document.body.classList.remove('loading');
    if (e.message === 'login required') return;
    $('di_rows').innerHTML = '<tr><td colspan="3" class="empty bad">Digital settings not available: ' + esc(e.message) +
      '.<br>The board runs older firmware - upload the new firmware (Upload), not only the web pages.</td></tr>';
    $('save').disabled = true;
    return;
  }
  if (!cfg || !Array.isArray(cfg.di) || !Array.isArray(cfg.do)) cfg = { di: [], do: [] };
  document.body.classList.remove('loading');

  const rows = (kind, label, en) => {
    let h = '';
    for (let i = 1; i <= 8; i++) {
      const on = en[i - 1] === undefined ? 1 : en[i - 1];
      h += `<tr id="${kind}row${i}" class="${on ? '' : 'off'}"><td><b>${label}${i}</b></td>` +
           `<td><label class="toggle"><input type="checkbox" name="${kind}${i}" ${on ? 'checked' : ''}><span></span></label></td>` +
           `<td id="${kind}st${i}"><span class="muted">-</span></td></tr>`;
    }
    return h;
  };
  $('di_rows').innerHTML = rows('di', 'DI', cfg.di);
  $('do_rows').innerHTML = rows('do', 'DO', cfg.do);
  const f = $('form');
  for (const k of ['di', 'do'])
    for (let i = 1; i <= 8; i++)
      f.elements[k + i].onchange = ev => { $(k + 'row' + i).classList.toggle('off', !ev.target.checked); tick(); };

  // live state; shown as "not used" while the switch is off (what Status / MQTT will do)
  let last = null;
  const show = () => {
    if (!last || !last.dio) return;
    for (const k of ['di', 'do'])
      for (let i = 1; i <= 8; i++) {
        const c = last.dio[k][i - 1], el = $(k + 'st' + i);
        if (!el || !c) continue;
        el.innerHTML = !f.elements[k + i].checked ? '<span class="muted">not used</span>'
                     : c.on ? '<span class="tag ok">ON</span>' : '<span class="tag">OFF</span>';
      }
  };
  const tick = async () => {
    if (!last || !LOCAL) {
      try { last = LOCAL ? SAMPLE_STATUS : await api('/api/status'); }
      catch (e) { $('upd').textContent = 'Board not reachable - retrying'; return; }
    }
    show();
    $('upd').textContent = 'States updated ' + new Date().toLocaleTimeString([], { hour: '2-digit', minute: '2-digit', second: '2-digit' });
  };
  tick();
  if (!LOCAL) setInterval(tick, 3000);

  f.onsubmit = async ev => {
    ev.preventDefault();
    const body = new URLSearchParams();
    for (const k of ['di', 'do'])
      for (let i = 1; i <= 8; i++) body.append(k + i, f.elements[k + i].checked ? '1' : '0');
    if (LOCAL) { $('msg').innerHTML = '<span class="ok">Preview only - nothing saved</span>'; return; }
    $('save').disabled = true;
    $('msg').textContent = 'Saving...';
    try {
      await api('/api/dio', { method: 'POST', body });
      $('msg').innerHTML = '<span class="ok">Saved. Used from the next message on - no restart needed.</span>';
      tick();
    } catch (e) {
      $('msg').innerHTML = '<span class="bad">Not saved: ' + esc(e.message) + '</span>';
    }
    $('save').disabled = false;
  };
}

// ---------------------------------------------------------------- login page
async function initLogin() {
  demoBanner();
  const next = nextPage('index.html');       // after login: home (status) page
  const eye = document.querySelector('.eye');
  if (eye) eye.onclick = () => {             // show / hide the password
    const pw = $('form').elements['pass'];
    pw.type = pw.type === 'password' ? 'text' : 'password';
  };
  // Already logged in? Go straight on.
  if (!LOCAL) {
    try {
      const r = await fetch('/api/settings', { credentials: 'same-origin' });
      if (r.ok) { go(next); return; }
    } catch (e) { /* board not reachable: stay on the login form */ }
  }
  document.body.classList.remove('loading');
  $('form').onsubmit = async ev => {
    ev.preventDefault();
    if (LOCAL) { go(next); return; }
    $('msg').textContent = '';
    try {
      await api('/api/login', { method: 'POST', body: new URLSearchParams(new FormData($('form'))) });
      go(next);
    } catch (e) {
      $('msg').innerHTML = '<span class="bad">' + e.message + '</span>';
    }
  };
}

// ---------------------------------------------------------------- settings page
// dotted IPv4, each part 0-255 (form check; the board checks again)
const IPV4 = '((25[0-5]|2[0-4]\\d|1?\\d?\\d)\\.){3}(25[0-5]|2[0-4]\\d|1?\\d?\\d)';

// ---------------------------------------------------------------- firmware update (OTA)
// Sends the chosen .bin as the raw body of POST /api/ota (with upload progress),
// then waits for the board to come back after its restart and reloads the page.
async function initOta() {
  if (!$('ota')) return;
  try {
    const o = LOCAL ? { version: '0.4.0-dev', running: 'app0' } : await api('/api/ota');
    $('fw_ver').textContent = o.version;
    $('fw_slot').textContent = '(slot ' + o.running + ')';
  } catch (e) {
    $('fw_ver').textContent = '-';
    $('fw_msg').innerHTML = '<span class="bad">This firmware has no update function yet - update it once over USB.</span>';
    $('fw_file').disabled = true;
    return;
  }
  const file = $('fw_file'), btn = $('fw_btn'), msg = $('fw_msg');
  const bar = $('fw_bar'), box = $('fw_bar_box');
  file.onchange = () => {
    const fl = file.files[0];
    msg.textContent = '';
    btn.disabled = !fl;
    if (fl && !/\.bin$/i.test(fl.name)) { msg.innerHTML = '<span class="bad">Choose the firmware .bin file</span>'; btn.disabled = true; }
    else if (fl && fl.size < 100 * 1024) { msg.innerHTML = '<span class="bad">File too small to be a firmware</span>'; btn.disabled = true; }
  };
  btn.onclick = () => {
    const fl = file.files[0];
    if (!fl) return;
    if (!confirm('Update the firmware with "' + fl.name + '"?\nThe board restarts afterwards. Keep the power on.')) return;
    if (LOCAL) { msg.innerHTML = '<span class="ok">Preview only - nothing uploaded</span>'; return; }
    btn.disabled = file.disabled = true;
    if ($('save')) $('save').disabled = true;
    box.hidden = false; bar.style.width = '0%';
    msg.textContent = 'Uploading ...';
    const x = new XMLHttpRequest();
    x.open('POST', API + '/api/ota');
    x.withCredentials = true;
    x.setRequestHeader('Content-Type', 'application/octet-stream');
    x.upload.onprogress = ev => {
      if (!ev.lengthComputable) return;
      const p = Math.round(ev.loaded * 100 / ev.total);
      bar.style.width = p + '%';
      msg.textContent = p < 100 ? 'Uploading ... ' + p + ' %' : 'Checking the firmware ...';
    };
    const failed = text => {
      msg.innerHTML = '<span class="bad">Not updated: ' + esc(text) + '. The board keeps its current firmware.</span>';
      btn.disabled = file.disabled = false;
      if ($('save')) $('save').disabled = false;
      box.hidden = true;
    };
    x.onerror = () => failed('connection lost during the upload');
    x.onload = () => {
      if (x.status === 401) { go('login.html?next=' + encodeURIComponent(page())); return; }
      let j = {};
      try { j = JSON.parse(x.responseText); } catch (e) {}
      if (x.status !== 200 || !j.ok) { failed(j.error || ('HTTP ' + x.status)); return; }
      bar.style.width = '100%';
      msg.innerHTML = '<span class="ok">Firmware ' + esc(j.version) + ' installed - the board is restarting ...</span>';
      waitForBoard(j.version);
    };
    x.send(fl);
  };
  // after the restart: poll until the board answers again, then reload
  const waitForBoard = ver => {
    const t0 = Date.now();
    const poll = async () => {
      try {
        const r = await fetch(API + '/api/status', { credentials: 'same-origin', cache: 'no-store' });
        if (r.ok || r.status === 401) {
          msg.innerHTML = '<span class="ok">Board is back with firmware ' + esc(ver) + ' - reloading ...</span>';
          setTimeout(() => location.reload(), 1000);
          return;
        }
      } catch (e) {}
      if (Date.now() - t0 > 90000) {
        msg.innerHTML = '<span class="bad">The board has not answered for 90 s. Reconnect to its WiFi / network and open this page again.</span>';
        return;
      }
      setTimeout(poll, 3000);
    };
    setTimeout(poll, 8000);                                           // restart + boot takes a while
  };
}

async function initSettings() {
  demoBanner();
  const f = $('form');
  try {
    const s = LOCAL ? SAMPLE_SETTINGS : await api('/api/settings');   // 401 -> login page
    for (const k in s) if (f.elements[k]) f.elements[k].value = s[k];
  } catch (e) { return; }
  document.body.classList.remove('loading');                          // show only when allowed
  initOta();

  // Ethernet: the static fields only while "Static IP" is chosen (and required then)
  const ethSync = () => {
    const st = f.elements.eth_mode && f.elements.eth_mode.value === 'static';
    if ($('eth_static')) $('eth_static').style.display = st ? '' : 'none';
    for (const k of ['eth_ip', 'eth_mask', 'eth_gw'])
      if (f.elements[k]) { f.elements[k].required = st; f.elements[k].pattern = st ? IPV4 : '.*'; }
    if (f.elements.eth_dns) f.elements.eth_dns.pattern = st ? '(' + IPV4 + ')?' : '.*';
  };
  if (f.elements.eth_mode) { f.elements.eth_mode.onchange = ethSync; ethSync(); }

  // WiFi network dropdown. The scan runs only when asked for (first open of the
  // dropdown, or Scan): it holds the board for ~2 s and briefly takes it off the
  // AP channel, so it must not run just because Settings was opened.
  fillSsidList(null, s_wifi(f));
  $('scan_msg').textContent = 'Open the list or press Scan to see nearby networks';
  $('ssid_list').onchange = syncSsid;
  $('scan').onclick = scanWifi;
  let scanned = false;
  const firstScan = () => { if (!scanned) { scanned = true; scanWifi(); } };
  $('ssid_list').addEventListener('mousedown', firstScan);
  $('ssid_list').addEventListener('focus', firstScan);

  f.onsubmit = async ev => {
    ev.preventDefault();
    if (LOCAL) { $('msg').innerHTML = '<span class="ok">Preview only - nothing saved</span>'; return; }
    $('save').disabled = true;
    $('msg').textContent = '';
    try {
      await api('/api/settings', { method: 'POST', body: new URLSearchParams(new FormData(f)) });
    } catch (e) {
      $('msg').innerHTML = '<span class="bad">Not saved: ' + e.message + '</span>';
      $('save').disabled = false;
      return;
    }
    waitForRestart();
  };

  logoutButton();
}

// ---------------------------------------------------------------- Modbus page
const BAUDS = ['1200', '2400', '4800', '9600', '19200', '38400', '57600', '115200'];
let mbMax = { groups: 8, addr: 32 };

async function initModbus() {
  demoBanner();
  logoutButton();
  const f = $('form');
  let cfg;
  try { cfg = LOCAL ? SAMPLE_MODBUS : await api('/api/modbus'); }   // 401 -> login page
  catch (e) { return; }
  document.body.classList.remove('loading');
  mbMax = { groups: cfg.max_groups || 8, addr: cfg.max_addr || 32 };

  // line settings
  const bs = $('baud_sel'), bi = $('baud');
  const syncBaud = () => { bi.style.display = bs.value === 'other' ? '' : 'none'; if (bs.value !== 'other') bi.value = bs.value; };
  if (BAUDS.includes(String(cfg.baud))) bs.value = String(cfg.baud); else bs.value = 'other';
  bi.value = cfg.baud;
  bs.onchange = syncBaud; syncBaud();
  f.elements['data_bits'].value = cfg.data_bits;
  f.elements['parity'].value = cfg.parity;
  f.elements['stop_bits'].value = cfg.stop_bits;
  f.elements['poll_s'].value = cfg.poll_ms / 1000;
  f.elements['timeout_ms'].value = cfg.timeout_ms;

  (cfg.groups || []).forEach(g => addGroup(g));
  if (!cfg.groups || !cfg.groups.length) renumberGroups();
  $('add').onclick = () => {
    if (document.querySelectorAll('#groups .group').length >= mbMax.groups) {
      $('msg').innerHTML = '<span class="bad">At most ' + mbMax.groups + ' register groups</span>'; return;
    }
    const last = [...document.querySelectorAll('#groups .group')].pop();
    addGroup({ id: last ? last.querySelector('[data-f=id]').value : 1 }).querySelector('[data-f=addr]').focus();
  };
  $('test').onclick = testRead;

  f.onsubmit = async ev => {
    ev.preventDefault();
    const body = modbusForm();
    if (!body) return;
    if (LOCAL) { $('msg').innerHTML = '<span class="ok">Preview only - nothing saved</span>'; return; }
    $('save').disabled = true;
    $('msg').textContent = 'Saving...';
    try {
      await api('/api/modbus', { method: 'POST', body });
      $('msg').innerHTML = '<span class="ok">Saved. The board reads these registers from now on.</span>';
    } catch (e) {
      $('msg').innerHTML = '<span class="bad">Not saved: ' + esc(e.message) + '</span>';
    }
    $('save').disabled = false;
  };
}

// Add one register group card, filled from g (missing fields keep the template defaults)
function addGroup(g) {
  const node = $('group_tpl').content.firstElementChild.cloneNode(true);
  node.querySelectorAll('[name]').forEach(el => {                 // g__id -> data-f="id"
    el.dataset.f = el.getAttribute('name').slice(3);
    el.removeAttribute('name');
  });
  const set = (k, v) => { if (v !== undefined && v !== null) node.querySelector(`[data-f=${k}]`).value = v; };
  set('id', g.id); set('type', g.type); set('plc', g.plc); set('dtype', g.data_type);
  set('order', g.word_order); set('mf', g.mf); set('addr', g.addr);
  node.querySelector('.maxaddr').textContent = mbMax.addr;
  node.querySelector('[data-f=type]').onchange = () => groupFields(node);
  node.querySelector('[data-f=dtype]').onchange = () => groupFields(node);
  node.querySelector('.remove').onclick = () => { node.remove(); renumberGroups(); };
  $('groups').appendChild(node);
  groupFields(node);
  renumberGroups();
  return node;
}

// Show only the fields that matter for this register / data type
function groupFields(node) {
  const bits = ['0', '1'].includes(node.querySelector('[data-f=type]').value);
  const dt = node.querySelector('[data-f=dtype]').value;
  const wide = ['2', '3', '4'].includes(dt);
  node.querySelectorAll('.field.num').forEach(el => { el.style.display = bits ? 'none' : ''; });
  node.querySelector('.field.order').style.display = (!bits && wide) ? '' : 'none';
  node.querySelector('.mfhint').style.display = bits ? 'none' : '';
}

function renumberGroups() {
  const gs = document.querySelectorAll('#groups .group');
  gs.forEach((n, i) => { n.querySelector('.gno').textContent = i + 1; });
  if (!gs.length) $('groups').innerHTML = '<section class="card empty">No register groups. Press "Add register group" to read a device.</section>';
  else { const e = document.querySelector('#groups .empty'); if (e) e.remove(); }
}

// Form -> URLSearchParams for /api/modbus. null (and a message) when something is missing.
function modbusForm() {
  const f = $('form'), p = new URLSearchParams();
  const bad = t => { $('msg').innerHTML = '<span class="bad">' + t + '</span>'; return null; };
  const baud = $('baud_sel').value === 'other' ? $('baud').value : $('baud_sel').value;
  if (!(baud >= 1200 && baud <= 115200)) return bad('Baud rate must be 1200 to 115200');
  p.set('baud', baud);
  p.set('data_bits', f.elements['data_bits'].value);
  p.set('parity', f.elements['parity'].value);
  p.set('stop_bits', f.elements['stop_bits'].value);
  p.set('poll_ms', Math.round(Number(f.elements['poll_s'].value) * 1000));
  p.set('timeout_ms', f.elements['timeout_ms'].value);
  const gs = [...document.querySelectorAll('#groups .group')];
  p.set('groups', gs.length);
  for (let i = 0; i < gs.length; i++) {
    const v = k => gs[i].querySelector(`[data-f=${k}]`).value.trim();
    if (!v('addr')) return bad('Group ' + (i + 1) + ': enter at least one address');
    ['id', 'type', 'plc', 'dtype', 'order', 'mf', 'addr'].forEach(k => p.set('g' + i + '_' + k, v(k)));
  }
  $('msg').textContent = '';
  return p;
}

async function testRead() {
  const body = modbusForm();
  if (!body) return;
  const n = [...document.querySelectorAll('#groups .group [data-f=addr]')].length;
  $('result_card').style.display = '';
  $('result').innerHTML = '<div class="empty"><div class="spinner" style="margin-bottom:10px"></div>Reading the device...</div>';
  $('test').disabled = true;
  let res;
  try {
    if (LOCAL) {
      await new Promise(r => setTimeout(r, 700));
      res = { results: [
        { group: 1, id: 1, addr: 40100, raw: '1EB84366', value: 230.12, error: '' },
        { group: 1, id: 1, addr: 40102, raw: '', value: null, error: 'timeout' },
        { group: 2, id: 1, addr: 10003, raw: '01', value: 1, error: '' }] };
    } else {
      res = await api('/api/modbus/test', { method: 'POST', body });
    }
  } catch (e) {
    $('result').innerHTML = '<div class="empty bad">' + esc(e.message) + '</div>';
    $('test').disabled = false;
    return;
  }
  const rows = res.results.map(r => `<tr><td>${r.group}</td><td>${r.id}</td><td>${r.addr}</td>
      <td class="mono">${esc(r.raw || '-')}</td><td><b>${r.value === null ? '-' : r.value}</b></td>
      <td>${r.error ? '<span class="tag bad">' + esc(r.error) + '</span>' : '<span class="tag ok">ok</span>'}</td></tr>`).join('');
  const good = res.results.filter(r => !r.error).length;
  $('result').innerHTML = `<table class="rt"><tr><th>Group</th><th>Slave</th><th>Address</th><th>Raw bytes</th><th>Value</th><th>Status</th></tr>${rows}</table>
    ${res.stopped ? '<small class="hint bad">Stopped early (15 s or 32-address limit for a test) - the remaining addresses were not tried. Saved settings still read all of them.</small>' : ''}
    <small class="hint">${good} of ${res.results.length} replied. Not saved yet - press Save to use these settings.
    A value that looks wrong (e.g. 4.7e-41 instead of 230): try another word order or data type.</small>`;
  $('test').disabled = false;
}

// ---------------------------------------------------------------- WiFi network dropdown
const s_wifi = f => f.elements['wifi_ssid'].value;   // currently saved SSID

function bars(rssi) {                                // signal strength as text bars
  return rssi >= -55 ? '\u2582\u2584\u2586\u2588' : rssi >= -67 ? '\u2582\u2584\u2586' :
         rssi >= -75 ? '\u2582\u2584' : '\u2582';
}

// Rebuild the dropdown. nets = scan result (or null before a scan), current = saved SSID.
function fillSsidList(nets, current) {
  const sel = $('ssid_list');
  sel.innerHTML = '';
  const add = (value, text) => {
    const o = document.createElement('option');
    o.value = value; o.textContent = text;
    sel.appendChild(o);
  };
  add('', nets ? '- select a network -' : (current ? '- keep current -' : '- press Scan -'));
  let found = false;
  (nets || []).forEach(n => {
    add(n.ssid, n.ssid + '   ' + bars(n.rssi) + (n.secure ? '  \uD83D\uDD12' : '  (open)'));
    if (n.ssid === current) found = true;
  });
  if (current && !found) add(current, current + '   (saved, not in range)');
  add('__other__', 'Other / hidden network...');
  sel.value = current || '';
  syncSsid();
}

// The hidden-network text box is the field that is actually saved (name="wifi_ssid").
function syncSsid() {
  const sel = $('ssid_list'), inp = $('wifi_ssid');
  if (sel.value === '__other__') {
    inp.style.display = '';
    inp.value = '';
    inp.focus();
  } else {
    inp.style.display = 'none';
    inp.value = sel.value;
  }
}

let scanBusy = false;
async function scanWifi() {
  if (scanBusy) return;
  scanBusy = true;
  const btn = $('scan'), msg = $('scan_msg');
  const current = $('wifi_ssid').value;
  btn.disabled = true;
  msg.textContent = 'Scanning for WiFi networks...';
  try {
    let nets;
    if (LOCAL) {
      await new Promise(r => setTimeout(r, 800));
      nets = SAMPLE_WIFI;
    } else {
      // One request; the board answers after its ~2 s scan. The phone can drop
      // packets while the board's radio scans, so a failed attempt is retried once.
      let r;
      for (let attempt = 1; ; attempt++) {
        try {
          const ctl = new AbortController();
          const t = setTimeout(() => ctl.abort(), 20000);
          r = await api('/api/wifi', { signal: ctl.signal, cache: 'no-store' });
          clearTimeout(t);
          break;
        } catch (e) {
          if (e.message === 'login required' || attempt >= 2) throw e;
          msg.textContent = 'Scanning again...';
          await new Promise(res => setTimeout(res, 1500));
        }
      }
      nets = r.networks || [];
    }
    fillSsidList(nets, current);
    msg.textContent = nets.length ? nets.length + ' networks found' : 'No networks found - press Scan to try again';
  } catch (e) {
    fillSsidList([], current);
    const why = e.name === 'AbortError' ? 'no answer' :
                e.message === 'Failed to fetch' || e.name === 'TypeError' ? 'connection to the board dropped' : e.message;
    msg.innerHTML = '<span class="bad">Scan failed (' + why + ') - press Scan</span>';
  }
  btn.disabled = false;
  scanBusy = false;
}

// After saving: the board restarts (~3 s + boot). Show a full-screen spinner,
// poll quietly until the board answers, then return to the home (status) page.
// The login survives the restart.
function showOverlay(title, text) {
  let o = $('overlay');
  if (!o) {
    o = document.createElement('div');
    o.id = 'overlay';
    o.className = 'overlay';
    o.innerHTML = '<div class="overlay-box"><div class="spinner"></div><h3></h3><p></p></div>';
    document.body.appendChild(o);
  }
  o.querySelector('h3').textContent = title;
  o.querySelector('p').innerHTML = text;
  return o;
}

function waitForRestart() {
  const t0 = Date.now();
  let gaveUp = false, closed = false;
  showOverlay('Saving settings', 'The board is restarting. This takes a few seconds...');
  const poll = async () => {
    if (closed) return;
    if (Date.now() - t0 > 4000) {
      try {
        const r = await fetch('/api/status', { cache: 'no-store', credentials: 'same-origin' });
        if (r.ok || r.status === 401) { go('index.html'); return; }   // board is back
      } catch (e) { /* still restarting */ }
    }
    if (!gaveUp && Date.now() - t0 > 60000) {
      gaveUp = true;                         // keep trying in the background, but let the person out
      const o = showOverlay('The board did not come back',
        'Check that this device is still connected to the board\'s WiFi (Ficus-GW-...). ' +
        'This page moves on by itself once the board answers.' +
        '<div class="overlay-actions"><a class="btn" href="index.html">Open home page</a>' +
        '<button type="button" class="btn btn-sm" id="ov_close">Close</button></div>');
      o.querySelector('.spinner').style.display = 'none';
      o.querySelector('#ov_close').onclick = () => {
        closed = true;
        o.remove();
        const sv = $('save'); if (sv) sv.disabled = false;
      };
    }
    setTimeout(poll, gaveUp ? 3000 : 2000);
  };
  setTimeout(poll, 2000);
}