(function(){
'use strict';
let csrfToken = '';
let ws = null;
let currentPage = 'dashboard';
let statusTimer = null;
let repeaterEnabled = true;
let aclMacs = [];
let portmaps = [];
let abBlocklist = [];
let abAllowlist = [];

const $ = (id) => document.getElementById(id);
const esc = (s) => String(s === undefined || s === null ? '' : s).replace(/[&<>"']/g, c => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));

function toast(msg) {
  const el = $('toast');
  el.textContent = msg;
  el.classList.remove('hidden');
  clearTimeout(el._t);
  el._t = setTimeout(() => el.classList.add('hidden'), 4000);
}

async function api(path, opts = {}) {
  const headers = Object.assign({'Content-Type': 'application/json'}, opts.headers || {});
  if (csrfToken && opts.method && opts.method !== 'GET') {
    headers['X-CSRF-Token'] = csrfToken;
  }
  const res = await fetch('/api/v1' + path, Object.assign({credentials: 'same-origin'}, opts, {headers}));
  let data = {};
  try { data = await res.json(); } catch (_) {}
  if (!res.ok) {
    if (res.status === 401 && path !== '/auth/login' && path !== '/auth/status') {
      showAuth(true);
    }
    throw new Error(data.error || ('HTTP ' + res.status));
  }
  return data;
}

function fmtDur(s) {
  s = Number(s || 0);
  const d = Math.floor(s / 86400), h = Math.floor((s % 86400) / 3600), m = Math.floor((s % 3600) / 60), sec = s % 60;
  return (d ? d + 'd ' : '') + h + 'h ' + m + 'm ' + sec + 's';
}

function fmtBytes(b) {
  b = Number(b || 0);
  if (b >= 1048576) return (b / 1048576).toFixed(2) + ' MB';
  return (b / 1024).toFixed(1) + ' KB';
}

function showAuth(provisioned) {
  const bl = $('boot-loading'); if (bl) bl.classList.add('hidden');
  $('app-shell').classList.add('hidden');
  $('auth-screen').classList.remove('hidden');
  $('setup-form').classList.toggle('hidden', provisioned);
  $('login-form').classList.toggle('hidden', !provisioned);
  if (ws) { try { ws.close(); } catch (_) {} ws = null; }
  clearInterval(statusTimer);
}

function showApp() {
  const bl = $('boot-loading'); if (bl) bl.classList.add('hidden');
  $('auth-screen').classList.add('hidden');
  $('app-shell').classList.remove('hidden');
  connectWS();
  refreshAll();
  clearInterval(statusTimer);
  statusTimer = setInterval(refreshStatus, 5000);
}

async function checkAuth() {
  try {
    const st = await api('/auth/status');
    if (st.authenticated) {
      csrfToken = st.csrf_token || '';
      showApp();
    } else {
      showAuth(!!st.provisioned);
    }
  } catch (e) {
    showAuth(false);
  }
}

function connectWS() {
  if (ws && (ws.readyState === 0 || ws.readyState === 1)) return;
  const proto = location.protocol === 'https:' ? 'wss://' : 'ws://';
  ws = new WebSocket(proto + location.host + '/api/v1/ws');
  ws.onopen = () => { $('ws-pill').textContent = 'WS: Đã kết nối'; const d = $('ws-dot'); if (d) d.className = 'dot ok'; };
  ws.onclose = () => {
    $('ws-pill').textContent = 'WS: Mất kết nối';
    const d = $('ws-dot'); if (d) d.className = 'dot err';
    setTimeout(() => { if (!$('app-shell').classList.contains('hidden')) connectWS(); }, 4000);
  };
  ws.onmessage = (ev) => {
    try {
      const m = JSON.parse(ev.data);
      if (m.type === 'status' || m.type === 'client') refreshStatus();
      if (m.type === 'alert' && m.data && m.data.message) { toast('Cảnh báo: ' + m.data.message); if (currentPage === 'clients') loadClientHistory(); }
      if (m.type === 'log' && currentPage === 'system') loadLogs();
    } catch (_) {}
  };
}

async function pollJob(jobId, onProgress) {
  for (let i = 0; i < 60; i++) {
    await new Promise(r => setTimeout(r, 700));
    const j = await api('/jobs/' + encodeURIComponent(jobId));
    if (onProgress) onProgress(j);
    if (j.state === 'done' || j.state === 'failed') return j;
  }
  throw new Error('Hết thời gian chờ tác vụ');
}

async function refreshStatus() {
  try {
    const s = await api('/status');
    $('sb-state').textContent = s.app_state || '--';
    $('d-app-state').textContent = s.app_state || '--';
    $('d-app-reason').textContent = s.last_transition || '--';

    const up = s.upstream || {};
    $('d-up-state').textContent = up.state === 'connected' ? 'Đã kết nối' : (up.state === 'connecting' ? 'Đang kết nối...' : 'Chưa kết nối');
    $('d-up-meta').textContent = 'SSID: ' + (up.ssid || '--') + ' | RSSI: ' + (up.rssi ? up.rssi + ' dBm' : '--') + ' | Kênh: ' + (up.channel || '--');
    $('d-up-ip').textContent = 'IP: ' + (up.ip || '--') + ' | GW: ' + (up.gateway || '--');
    $('d-up-err').textContent = up.last_error || 'Không có';

    const ap = s.access_point || {};
    $('d-ap-ssid').textContent = ap.ssid || '--';
    $('d-ap-ip').textContent = 'Gateway LAN: ' + (ap.ip || '--') + ' | Kênh: ' + (ap.channel || '--');
    $('d-ap-dns').textContent = 'DNS cấp cho client: ' + (ap.dns || 'Chưa có upstream');
    $('d-clients').textContent = (ap.clients !== undefined && ap.clients !== null) ? ap.clients : 0;

    const nat = s.nat || {};
    repeaterEnabled = nat.repeater_enabled !== false;
    updateRepeaterToggleUI();
    const natActive = nat.state === 'active';
    $('d-nat-state').textContent = !repeaterEnabled ? 'Đã tắt Repeater' : (natActive ? 'Đang hoạt động (NAPT)' : (nat.state || 'Tắt'));
    const pill = $('top-nat-pill');
    pill.textContent = !repeaterEnabled ? 'Repeater: Tắt' : (natActive ? 'NAT: Hoạt động' : 'NAT: Chưa bật');
    pill.className = 'pill ' + (!repeaterEnabled ? 'err' : (natActive ? 'ok' : 'warn'));

    const inet = s.internet || {};
    $('d-inet-state').textContent = 'Internet: ' + (inet.state === 'reachable' ? ('Truy cập được (' + inet.last_check_ms + ' ms)') : (inet.state || 'Chưa xác định'));

    const dev = s.device || {};
    $('d-uptime').textContent = 'Uptime: ' + fmtDur(dev.uptime_seconds);
    $('d-mem').textContent = 'Heap: ' + fmtBytes(dev.heap_free) + ' | PSRAM: ' + fmtBytes(dev.psram_free);
    $('d-temp').textContent = 'Nhiệt độ: ' + (dev.chip_temp_c ? dev.chip_temp_c + ' °C' : '--') + ' | TX: ' + (dev.tx_power_dbm || 20) + ' dBm';

    /* Update Hero Topology Strip */
    const setDot = (id, cls) => { const el = $(id); if (el) el.className = 'dot ' + cls; };
    const inetOk = inet.state === 'reachable';
    const staOk = up.state === 'connected';
    setDot('topo-inet-dot', inetOk ? 'ok' : (staOk ? 'warn' : 'err'));
    if ($('topo-inet-val')) $('topo-inet-val').textContent = inetOk ? (inet.last_check_ms + ' ms') : (staOk ? 'Đã nối' : 'Offline');
    setDot('topo-sta-dot', staOk ? 'ok' : 'warn');
    if ($('topo-sta-val')) $('topo-sta-val').textContent = staOk ? (up.rssi + ' dBm · C' + up.channel) : 'Chưa nối';
    setDot('topo-nat-dot', natActive ? 'ok' : (!repeaterEnabled ? 'err' : 'warn'));
    if ($('topo-nat-val')) $('topo-nat-val').textContent = natActive ? 'NAPT Bật' : (!repeaterEnabled ? 'Đã tắt' : 'Chờ');
    if ($('topo-cl-val')) $('topo-cl-val').textContent = ((ap.clients !== undefined && ap.clients !== null) ? ap.clients : 0) + ' thiết bị';
  } catch (_) {}
}

function updateRepeaterToggleUI() {
  const b = $('rep-en-badge'), btn = $('btn-rep-toggle');
  if (!b || !btn) return;
  if (repeaterEnabled) {
    b.textContent = 'Đang bật';
    b.className = 'pill ok';
    btn.textContent = 'Tắt Repeater (Ngắt phát Internet)';
    btn.className = 'btn warn-btn';
  } else {
    b.textContent = 'Đã tắt';
    b.className = 'pill err';
    btn.textContent = 'Bật lại Repeater';
    btn.className = 'btn primary';
  }
}

async function loadRepeaterConfig() {
  try {
    const c = await api('/repeater/config');
    repeaterEnabled = c.repeater_enabled !== false;
    updateRepeaterToggleUI();
    $('f-up-ssid').value = c.upstream_ssid || '';
    $('f-up-pass').value = '';
    $('f-up-pass-badge').textContent = c.upstream_password_configured ? 'Đã cấu hình' : 'Chưa đặt';
    $('f-ap-ssid').value = c.ap_ssid || '';
    if ($('qr-ssid')) $('qr-ssid').value = c.ap_ssid || '';
    $('f-ap-pass').value = '';
    $('f-ap-pass-badge').textContent = c.ap_password_configured ? 'Đã cấu hình' : 'Chưa đặt';
    $('f-ap-max').value = c.ap_max_clients || 4;
    $('f-lan-ip').value = c.lan_ip || '192.168.50.1';
    $('f-lan-mask').value = c.lan_mask || '255.255.255.0';
    $('f-dhcp-start').value = c.dhcp_start || '192.168.50.100';
    $('f-dhcp-end').value = c.dhcp_end || '192.168.50.180';
    $('f-auto-rec').checked = !!c.auto_reconnect;
  } catch (e) { toast('Lỗi tải cấu hình: ' + e.message); }
}

function renderScanTables(nets) {
  const rBody = $('rep-scan-body');
  const aBody = $('an-body');
  if (!nets || !nets.length) {
    rBody.innerHTML = '<tr><td colspan="5" class="muted">Không tìm thấy mạng Wi-Fi 2.4 GHz nào.</td></tr>';
    aBody.innerHTML = '<tr><td colspan="5" class="muted">Không có dữ liệu.</td></tr>';
    return;
  }
  rBody.innerHTML = nets.map(n =>
    '<tr><td>' + esc(n.ssid || '(SSID ẩn)') + '</td><td>' + esc(n.channel) + '</td><td>' + esc(n.rssi) + ' dBm</td><td>' + esc(n.auth) +
    '</td><td><button type="button" class="btn ghost pick-ssid" data-ssid="' + esc(n.ssid) + '">Chọn</button></td></tr>'
  ).join('');
  aBody.innerHTML = nets.map(n =>
    '<tr><td>' + esc(n.ssid || '(SSID ẩn)') + '</td><td>' + esc(n.bssid) + '</td><td>' + esc(n.channel) + '</td><td>' + esc(n.rssi) + '</td><td>' + esc(n.auth) + '</td></tr>'
  ).join('');
  document.querySelectorAll('.pick-ssid').forEach(btn => {
    btn.onclick = () => {
      $('f-up-ssid').value = btn.getAttribute('data-ssid') || '';
      $('f-up-pass').focus();
      toast('Đã chọn SSID: ' + $('f-up-ssid').value);
    };
  });
  renderChannelChart(nets);
}

function renderChannelChart(nets) {
  const counts = new Array(14).fill(0);
  nets.forEach(n => { if (n.channel >= 1 && n.channel <= 13) counts[n.channel]++; });
  const maxC = Math.max(1, ...counts);
  const w = 560, h = 150, pad = 26;
  let bars = '';
  for (let ch = 1; ch <= 13; ch++) {
    const bh = Math.round((counts[ch] / maxC) * (h - pad - 20));
    const x = 16 + (ch - 1) * 41;
    const y = h - pad - bh;
    bars += '<rect x="' + x + '" y="' + y + '" width="26" height="' + bh + '" rx="4" fill="#3b82f6"/>' +
            '<text x="' + (x + 13) + '" y="' + (y - 4) + '" fill="#e8eef7" font-size="11" text-anchor="middle">' + (counts[ch] || '') + '</text>' +
            '<text x="' + (x + 13) + '" y="' + (h - 8) + '" fill="#94a3b8" font-size="11" text-anchor="middle">C' + ch + '</text>';
  }
  $('ch-chart').innerHTML = '<svg viewBox="0 0 ' + w + ' ' + h + '" width="100%" height="150">' + bars + '</svg>';

  /* Recommend cleanest non-overlapping channel among 1, 6, 11 */
  const score = {1: 0, 6: 0, 11: 0};
  nets.forEach(n => {
    const wgt = Math.max(1, 100 + Number(n.rssi || -90));
    [1, 6, 11].forEach(c => {
      const d = Math.abs(Number(n.channel || 0) - c);
      if (d <= 2) score[c] += wgt * (3 - d);
    });
  });
  const best = [1, 6, 11].sort((a, b) => score[a] - score[b])[0];
  const rec = $('an-rec');
  if (rec) {
    rec.classList.remove('hidden');
    rec.textContent = 'Gợi ý kênh 2.4 GHz ít nhiễu nhất: Kênh ' + best + ' (điểm nhiễu — K1: ' + score[1] + ', K6: ' + score[6] + ', K11: ' + score[11] + ')';
  }
}

async function loadRssiHistory() {
  try {
    const d = await api('/wifi/rssi-history');
    const arr = d.samples || [];
    if (!arr.length) {
      $('rssi-chart').innerHTML = '<div class="muted small">Chưa có mẫu RSSI upstream (chỉ ghi khi STA đã kết nối).</div>';
      return;
    }
    const w = 560, h = 140;
    const pts = arr.map((p, i) => {
      const x = arr.length === 1 ? 280 : Math.round(20 + (i / (arr.length - 1)) * (w - 40));
      const norm = Math.max(0, Math.min(1, (p.rssi + 100) / 70));
      const y = Math.round(h - 20 - norm * (h - 40));
      return x + ',' + y;
    }).join(' ');
    const last = arr[arr.length - 1].rssi;
    $('rssi-chart').innerHTML = '<svg viewBox="0 0 ' + w + ' ' + h + '" width="100%" height="140">' +
      '<polyline fill="none" stroke="#22c55e" stroke-width="2.5" points="' + pts + '"/>' +
      '<text x="16" y="16" fill="#94a3b8" font-size="12">RSSI mới nhất: ' + last + ' dBm (' + arr.length + ' mẫu)</text></svg>';
  } catch (_) {}
}

async function runScan(btn) {
  btn.disabled = true;
  $('rep-scan-status').textContent = 'Đang quét Wi-Fi 2.4 GHz...';
  try {
    const job = await api('/wifi/scan', {method: 'POST', body: '{}'});
    const res = await pollJob(job.job_id);
    if (res.state === 'done' && res.result) {
      const nets = res.result.networks || [];
      renderScanTables(nets);
      const txt = 'Tìm thấy ' + nets.length + ' mạng trong ' + (res.result.duration_ms || 0) + ' ms.';
      $('rep-scan-status').textContent = txt;
      $('an-meta').textContent = txt;
    } else {
      throw new Error(res.message || 'Quét thất bại');
    }
  } catch (e) {
    $('rep-scan-status').textContent = 'Lỗi: ' + e.message;
    toast('Lỗi quét Wi-Fi: ' + e.message);
  } finally {
    btn.disabled = false;
  }
}

async function loadClients() {
  try {
    const d = await api('/clients');
    const list = d.clients || [];
    $('cl-count').textContent = list.length;
    $('cl-body').innerHTML = list.length ? list.map(c =>
      '<tr><td>' + esc(c.mac) + '</td><td>' + esc(c.aid) + '</td><td>' + esc(c.ip || 'Chưa cấp') + '</td><td>' + fmtDur(c.connected_seconds) +
      '</td><td><button type="button" class="btn ghost add-acl-mac" data-mac="' + esc(c.mac) + '">+ ACL</button></td></tr>'
    ).join('') : '<tr><td colspan="5" class="muted">Chưa có thiết bị nào kết nối.</td></tr>';
    document.querySelectorAll('.add-acl-mac').forEach(b => {
      b.onclick = () => {
        const m = b.getAttribute('data-mac');
        if (m && aclMacs.indexOf(m) === -1 && aclMacs.length < 8) {
          aclMacs.push(m);
          renderAclList();
          toast('Đã thêm ' + m + ' vào danh sách ACL (nhấn Lưu & Áp dụng)');
        }
      };
    });
  } catch (_) {}
}

function renderAclList() {
  const el = $('acl-list');
  if (!el) return;
  if (!aclMacs.length) {
    el.innerHTML = '<div class="muted small">Danh sách MAC trống.</div>';
    return;
  }
  el.innerHTML = aclMacs.map((m, idx) =>
    '<span class="pill" style="display:inline-flex;align-items:center;gap:6px;margin:4px">' + esc(m) +
    ' <button type="button" class="btn ghost rm-acl" data-idx="' + idx + '" style="min-height:24px;padding:2px 6px">x</button></span>'
  ).join('');
  document.querySelectorAll('.rm-acl').forEach(b => {
    b.onclick = () => { aclMacs.splice(Number(b.getAttribute('data-idx')), 1); renderAclList(); };
  });
}

async function loadAcl() {
  try {
    const d = await api('/clients/acl');
    $('acl-mode').value = d.mode || 'disabled';
    aclMacs = Array.isArray(d.macs) ? d.macs.slice() : [];
    renderAclList();
  } catch (_) {}
}

async function loadProfiles() {
  try {
    const d = await api('/repeater/profiles');
    const list = d.profiles || [];
    $('prof-body').innerHTML = list.length ? list.map(p =>
      '<tr><td>Slot ' + (p.slot + 1) + '</td><td>' + esc(p.ssid) + '</td><td>' + (p.password_configured ? 'Đã lưu' : 'Mở') +
      '</td><td><button type="button" class="btn ghost del-prof" data-slot="' + p.slot + '">Xóa</button></td></tr>'
    ).join('') : '<tr><td colspan="4" class="muted">Chưa có mạng dự phòng nào.</td></tr>';
    document.querySelectorAll('.del-prof').forEach(b => {
      b.onclick = async () => {
        try {
          await api('/repeater/profiles', {method: 'PUT', body: JSON.stringify({slot: Number(b.getAttribute('data-slot')), action: 'delete'})});
          toast('Đã xóa mạng dự phòng');
          loadProfiles();
        } catch (e) { toast('Lỗi: ' + e.message); }
      };
    });
  } catch (_) {}
}

async function loadSystemInfo() {
  try {
    const i = await api('/system/info');
    const rows = [
      ['Model chip', esc(i.model) + ' (Rev ' + esc(i.chip_rev) + ', ' + esc(i.cores) + ' lõi)'],
      ['Firmware', esc(i.firmware) + ' (' + esc(i.running_partition || '--') + ')'],
      ['ESP-IDF', esc(i.idf_version)],
      ['Giờ hệ thống (UTC+7)', esc(i.local_time || '--')],
      ['Nhiệt độ chip ESP32-S3', (i.chip_temp_c ? esc(i.chip_temp_c) + ' °C' : '--')],
      ['Flash', esc(i.flash_mb) + ' MB'],
      ['PSRAM', fmtBytes(i.psram_free) + ' trống / ' + fmtBytes(i.psram_total)],
      ['Internal Heap', fmtBytes(i.heap_free) + ' trống (min ' + fmtBytes(i.heap_min) + ')'],
      ['Uptime', fmtDur(i.uptime_seconds)],
      ['Lý do khởi động', esc(i.reset_reason)]
    ];
    $('sys-info-box').innerHTML = rows.map(r => '<div class="kv-row"><span>' + r[0] + '</span><strong>' + r[1] + '</strong></div>').join('');
  } catch (_) {}
}

async function loadLogs() {
  try {
    const d = await api('/system/logs?limit=100');
    const lines = (d.logs || []).map(l => '[' + (l.time_str ? l.time_str : (l.uptime_s + 's')) + '][' + l.level.toUpperCase() + '] ' + l.message);
    $('sys-logs').textContent = lines.join('\n') || '(Chưa có log)';
  } catch (_) {}
}

async function loadLatestScan() {
  try {
    const d = await api('/wifi/scan/latest');
    if (d.networks && d.networks.length) {
      renderScanTables(d.networks);
      $('an-meta').textContent = 'Lần quét gần nhất: ' + d.networks.length + ' AP (' + d.duration_ms + ' ms)';
    }
  } catch (_) {}
}

function switchPage(page) {
  currentPage = page;
  document.querySelectorAll('.page').forEach(p => p.classList.toggle('active', p.id === 'page-' + page));
  document.querySelectorAll('.nav-item,.mnav-item').forEach(b => b.classList.toggle('active', b.getAttribute('data-page') === page));
  const titles = {dashboard:'Tổng quan',repeater:'Cấu hình Repeater',clients:'Thiết bị kết nối',adblock:'Lọc quảng cáo (AdBlock)',analyzer:'Phân tích Wi-Fi',diagnostics:'Chẩn đoán mạng',system:'Hệ thống'};
  $('page-title').textContent = titles[page] || page;
  if (page === 'repeater') { loadRepeaterConfig(); loadProfiles(); loadProSettings(); }
  if (page === 'clients') { loadClients(); loadAcl(); loadClientHistory(); }
  if (page === 'adblock') { loadAdblock(); }
  if (page === 'analyzer') { loadLatestScan(); loadRssiHistory(); }
  if (page === 'diagnostics') { loadLatencyHistory(); }
  if (page === 'system') { loadSystemInfo(); loadLogs(); loadSchedule(); }
}

function refreshAll() {
  refreshStatus();
  if (currentPage === 'repeater') { loadRepeaterConfig(); loadProfiles(); loadProSettings(); }
  if (currentPage === 'clients') { loadClients(); loadAcl(); loadClientHistory(); }
  if (currentPage === 'adblock') { loadAdblock(); }
  if (currentPage === 'analyzer') { loadLatestScan(); loadRssiHistory(); }
  if (currentPage === 'diagnostics') { loadLatencyHistory(); }
  if (currentPage === 'system') { loadSystemInfo(); loadLogs(); loadSchedule(); }
}

/* Event bindings */
document.querySelectorAll('.nav-item,.mnav-item').forEach(b => {
  b.onclick = () => switchPage(b.getAttribute('data-page'));
});
document.querySelectorAll('.subtabs').forEach(bar => {
  bar.querySelectorAll('.subtab').forEach(btn => {
    btn.onclick = () => {
      const target = btn.getAttribute('data-sub');
      bar.querySelectorAll('.subtab').forEach(x => x.classList.toggle('active', x === btn));
      const parent = bar.parentElement;
      parent.querySelectorAll('.subpane').forEach(p => p.classList.toggle('active', p.id === 'sub-' + target));
    };
  });
});
$('btn-refresh').onclick = refreshAll;
$('btn-cl-refresh').onclick = loadClients;
$('btn-logs-refresh').onclick = loadLogs;
$('btn-rep-scan').onclick = (e) => runScan(e.target);
$('btn-an-scan').onclick = (e) => runScan(e.target);

$('setup-form').onsubmit = async (e) => {
  e.preventDefault();
  const p1 = $('setup-pass').value, p2 = $('setup-pass2').value;
  const err = $('setup-err');
  err.classList.add('hidden');
  if (p1 !== p2) { err.textContent = 'Hai mật khẩu không khớp'; err.classList.remove('hidden'); return; }
  try {
    const r = await api('/auth/setup', {method: 'POST', body: JSON.stringify({admin_password: p1})});
    csrfToken = r.csrf_token || '';
    $('setup-pass').value = ''; $('setup-pass2').value = '';
    showApp();
    toast('Thiết lập quản trị thành công');
  } catch (ex) { err.textContent = ex.message; err.classList.remove('hidden'); }
};

$('login-form').onsubmit = async (e) => {
  e.preventDefault();
  const err = $('login-err');
  err.classList.add('hidden');
  try {
    const r = await api('/auth/login', {method: 'POST', body: JSON.stringify({password: $('login-pass').value})});
    csrfToken = r.csrf_token || '';
    $('login-pass').value = '';
    showApp();
  } catch (ex) { err.textContent = ex.message; err.classList.remove('hidden'); }
};

$('btn-logout').onclick = async () => {
  try { await api('/auth/logout', {method: 'POST', body: '{}'}); } catch (_) {}
  csrfToken = '';
  showAuth(true);
};

$('repeater-form').onsubmit = async (e) => {
  e.preventDefault();
  const btn = $('btn-rep-save'), box = $('rep-job-box');
  btn.disabled = true;
  box.className = 'msg info';
  box.textContent = 'Đang gửi cấu hình...';
  const payload = {
    upstream: { ssid: $('f-up-ssid').value.trim(), password: $('f-up-pass').value },
    access_point: { ssid: $('f-ap-ssid').value.trim(), password: $('f-ap-pass').value, max_clients: Number($('f-ap-max').value) },
    lan: { ip: $('f-lan-ip').value.trim(), mask: $('f-lan-mask').value.trim(), dhcp_start: $('f-dhcp-start').value.trim(), dhcp_end: $('f-dhcp-end').value.trim() },
    auto_reconnect: $('f-auto-rec').checked
  };
  try {
    const j = await api('/repeater/config', {method: 'PUT', body: JSON.stringify(payload)});
    const res = await pollJob(j.job_id, (st) => { box.textContent = st.message + ' (' + st.progress + '%)'; });
    if (res.state === 'done') {
      box.className = 'msg info';
      box.textContent = res.message;
      $('f-up-pass').value = ''; $('f-ap-pass').value = '';
      toast('Đã áp dụng cấu hình thành công');
      loadRepeaterConfig();
      refreshStatus();
    } else {
      box.className = 'msg error';
      box.textContent = 'Thất bại: ' + res.message;
    }
  } catch (ex) {
    box.className = 'msg info';
    box.textContent = 'Mất kết nối tạm thời (' + ex.message + '). Nếu bạn vừa đổi tên/mật khẩu SoftAP hoặc kênh Wi-Fi upstream, thiết bị có thể đã áp dụng xong — hãy kết nối vào SoftAP mới và tải lại trang.';
  } finally {
    btn.disabled = false;
  }
};

$('btn-rep-toggle').onclick = async () => {
  const next = !repeaterEnabled;
  const btn = $('btn-rep-toggle');
  btn.disabled = true;
  try {
    await api('/repeater/toggle', {method: 'POST', body: JSON.stringify({enabled: next})});
    repeaterEnabled = next;
    updateRepeaterToggleUI();
    toast(next ? 'Đã bật lại Repeater' : 'Đã tắt Repeater (ngắt upstream & NAT, giữ SoftAP quản trị)');
    setTimeout(refreshStatus, 1000);
  } catch (e) { toast('Lỗi: ' + e.message); }
  finally { btn.disabled = false; }
};
$('btn-rep-connect').onclick = async () => {
  try { await api('/repeater/connect', {method: 'POST', body: '{}'}); toast('Đã gửi lệnh kết nối upstream'); }
  catch (e) { toast('Lỗi: ' + e.message); }
};
$('btn-rep-restart').onclick = async () => {
  try { await api('/repeater/restart', {method: 'POST', body: '{}'}); toast('Đang khởi động lại dịch vụ Wi-Fi...'); }
  catch (e) { toast('Lỗi: ' + e.message); }
};

async function runDiag(path, body, outEl, btn) {
  btn.disabled = true;
  outEl.textContent = 'Đang thực thi...';
  try {
    const j = await api(path, {method: 'POST', body: JSON.stringify(body)});
    const res = await pollJob(j.job_id, (st) => { outEl.textContent = st.message + ' (' + st.progress + '%)'; });
    outEl.textContent = (res.message || '') + '\n' + JSON.stringify(res.result || {}, null, 2);
  } catch (e) { outEl.textContent = 'Lỗi: ' + e.message; }
  finally { btn.disabled = false; }
}

$('form-ping').onsubmit = (e) => {
  e.preventDefault();
  runDiag('/diagnostics/ping', {host: $('dg-ping-host').value.trim(), count: Number($('dg-ping-cnt').value)}, $('out-ping'), e.target.querySelector('button'));
};
$('form-dns').onsubmit = (e) => {
  e.preventDefault();
  runDiag('/diagnostics/dns', {hostname: $('dg-dns-host').value.trim()}, $('out-dns'), e.target.querySelector('button'));
};
$('form-http').onsubmit = (e) => {
  e.preventDefault();
  runDiag('/diagnostics/http', {url: $('dg-http-url').value.trim(), timeout_ms: Number($('dg-http-to').value)}, $('out-http'), e.target.querySelector('button'));
};

$('form-speed').onsubmit = (e) => {
  e.preventDefault();
  runDiag('/diagnostics/speedtest', {url: $('dg-spd-url').value.trim(), timeout_ms: Number($('dg-spd-to').value)}, $('out-speed'), e.target.querySelector('button'));
};

$('form-wol').onsubmit = async (e) => {
  e.preventDefault();
  const out = $('out-wol');
  out.textContent = 'Đang gửi Magic Packet...';
  try {
    await api('/diagnostics/wol', {method: 'POST', body: JSON.stringify({mac: $('dg-wol-mac').value.trim()})});
    out.textContent = 'Đã gửi Wake-on-LAN Magic Packet thành công!';
    toast('Đã gửi gói Wake-on-LAN');
  } catch (ex) { out.textContent = 'Lỗi: ' + ex.message; }
};

async function loadLatencyHistory() {
  try {
    const d = await api('/diagnostics/latency-history');
    const arr = d.samples || [];
    const pill = $('lat-uptime-pill');
    if (pill) {
      pill.textContent = 'Uptime: ' + (d.uptime_pct || 0) + '% (' + arr.length + ' mẫu)';
      pill.className = 'pill ' + ((d.uptime_pct || 0) >= 90 ? 'ok' : 'warn');
    }
    if (!arr.length) {
      $('lat-chart').innerHTML = '<div class="muted small">Chưa có mẫu độ trễ (tự ghi mỗi 30 giây khi có Internet).</div>';
      return;
    }
    const w = 560, h = 135;
    const maxMs = Math.max(50, ...arr.map(p => Number(p.latency_ms || 0)));
    const pts = arr.map((p, i) => {
      const x = arr.length === 1 ? 280 : Math.round(18 + (i / (arr.length - 1)) * (w - 36));
      const y = p.ok ? Math.round(h - 20 - (Number(p.latency_ms || 0) / maxMs) * (h - 42)) : (h - 14);
      return x + ',' + y;
    }).join(' ');
    const last = arr[arr.length - 1];
    $('lat-chart').innerHTML = '<svg viewBox="0 0 ' + w + ' ' + h + '" width="100%" height="135">' +
      '<polyline fill="none" stroke="#38bdf8" stroke-width="2.4" points="' + pts + '"/>' +
      '<text x="14" y="16" fill="#94a3b8" font-size="11.5">Gần nhất: ' + (last.ok ? (last.latency_ms + ' ms') : 'Timeout') + ' | Đỉnh: ' + maxMs + ' ms</text></svg>';
  } catch (_) {}
}

/* Compact offline QR Code (ISO 18004 Byte Mode, EC-L, Ver 1-6) SVG generator */
function makeQrSvg(text) {
  const bytes = Array.from(new TextEncoder().encode(text));
  const caps = [0, 17, 32, 53, 78, 106, 134];
  const ecLens = [0, 7, 10, 15, 20, 26, 36];
  let ver = 1;
  while (ver < caps.length && bytes.length > caps[ver]) ver++;
  if (ver >= caps.length) return '<div class="msg error">Chuỗi Wi-Fi quá dài cho QR</div>';
  const size = ver * 4 + 17;
  const totalData = caps[ver] + 2;
  const ecLen = ecLens[ver];
  /* Build bit stream: 0100 (Byte), 8-bit len, data bytes, terminator, pad */
  const bits = [];
  const pushBits = (val, len) => { for (let i = len - 1; i >= 0; i--) bits.push((val >> i) & 1); };
  pushBits(4, 4); pushBits(bytes.length, 8);
  bytes.forEach(b => pushBits(b, 8));
  pushBits(0, Math.min(4, totalData * 8 - bits.length));
  while (bits.length % 8) bits.push(0);
  const dc = [];
  for (let i = 0; i < bits.length; i += 8) {
    let v = 0; for (let j = 0; j < 8; j++) v = (v << 1) | bits[i + j]; dc.push(v);
  }
  const pads = [0xEC, 0x11];
  for (let i = 0; dc.length < totalData; i++) dc.push(pads[i & 1]);
  /* GF(256) Reed-Solomon */
  const gfMul = (a, b) => { let r = 0; for (let i = 0; i < 8; i++) { if (b & 1) r ^= a; const hi = a & 0x80; a = (a << 1) & 0xFF; if (hi) a ^= 0x11D; b >>= 1; } return r; };
  let gen = [1];
  for (let i = 0; i < ecLen; i++) {
    let alpha = 1; for (let k = 0; k < i; k++) alpha = gfMul(alpha, 2);
    const next = new Array(gen.length + 1).fill(0);
    for (let j = 0; j < gen.length; j++) { next[j] ^= gen[j]; next[j + 1] ^= gfMul(gen[j], alpha); }
    gen = next;
  }
  const ecc = new Array(ecLen).fill(0);
  for (let i = 0; i < dc.length; i++) {
    const f = dc[i] ^ ecc[0];
    ecc.shift(); ecc.push(0);
    if (f) for (let j = 0; j < ecLen; j++) ecc[j] ^= gfMul(gen[j + 1], f);
  }
  const codewords = dc.concat(ecc);
  const m = Array.from({length: size}, () => new Array(size).fill(-1));
  const setMod = (r, c, v) => { if (r >= 0 && r < size && c >= 0 && c < size) m[r][c] = v; };
  const finder = (r, c) => {
    for (let dy = -1; dy <= 7; dy++) for (let dx = -1; dx <= 7; dx++) {
      const inB = dx >= 0 && dx <= 6 && dy >= 0 && dy <= 6;
      const dark = inB && (dx === 0 || dx === 6 || dy === 0 || dy === 6 || (dx >= 2 && dx <= 4 && dy >= 2 && dy <= 4));
      setMod(r + dy, c + dx, dark ? 1 : 0);
    }
  };
  finder(0, 0); finder(0, size - 7); finder(size - 7, 0);
  for (let i = 8; i < size - 8; i++) { setMod(6, i, (i & 1) ^ 1); setMod(i, 6, (i & 1) ^ 1); }
  if (ver >= 2) {
    const ap = size - 7;
    for (let dy = -2; dy <= 2; dy++) for (let dx = -2; dx <= 2; dx++) {
      const d = Math.max(Math.abs(dx), Math.abs(dy));
      setMod(ap + dy, ap + dx, d !== 1 ? 1 : 0);
    }
  }
  /* Reserve format info */
  for (let i = 0; i <= 8; i++) { if (m[8][i] < 0) m[8][i] = 0; if (m[i][8] < 0) m[i][8] = 0; }
  for (let i = size - 8; i < size; i++) { if (m[8][i] < 0) m[8][i] = 0; if (m[i][8] < 0) m[i][8] = 0; }
  setMod(size - 8, 8, 1);
  /* Place data bits with mask 0 ((r + c) % 2 === 0) */
  let bi = 0;
  for (let col = size - 1; col >= 1; col -= 2) {
    if (col === 6) col--;
    const up = ((col + 1) & 2) === 0;
    for (let row = 0; row < size; row++) {
      const r = up ? (size - 1 - row) : row;
      for (let d = 0; d < 2; d++) {
        const c = col - d;
        if (m[r][c] < 0) {
          const bit = bi < codewords.length * 8 ? ((codewords[bi >> 3] >> (7 - (bi & 7))) & 1) : 0;
          bi++;
          m[r][c] = bit ^ (((r + c) & 1) === 0 ? 1 : 0);
        }
      }
    }
  }
  /* Format bits for EC-L (01) + Mask 0 (000) -> 111011111000100 */
  const fmt = 0x77C4;
  for (let i = 0; i <= 5; i++) setMod(8, i, (fmt >> (14 - i)) & 1);
  setMod(8, 7, (fmt >> 8) & 1); setMod(8, 8, (fmt >> 7) & 1); setMod(7, 8, (fmt >> 6) & 1);
  for (let i = 0; i <= 5; i++) setMod(5 - i, 8, (fmt >> (5 - i)) & 1);
  for (let i = 0; i < 8; i++) setMod(8, size - 1 - i, (fmt >> i) & 1);
  for (let i = 0; i < 7; i++) setMod(size - 7 + i, 8, (fmt >> (14 - i)) & 1);
  const pad = 4, dim = size + pad * 2;
  let rects = '';
  for (let r = 0; r < size; r++) for (let c = 0; c < size; c++) {
    if (m[r][c] === 1) rects += '<rect x="' + (c + pad) + '" y="' + (r + pad) + '" width="1" height="1"/>';
  }
  return '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 ' + dim + ' ' + dim + '" width="220" height="220" style="background:#fff;border-radius:12px;padding:6px"><g fill="#000">' + rects + '</g></svg>';
}

$('btn-qr-gen').onclick = () => {
  const ssid = $('qr-ssid').value.trim(), pass = $('qr-pass').value;
  if (!ssid) { toast('Thiếu SSID SoftAP'); return; }
  const escQr = (s) => s.replace(/([\\;,:"])/g, '\\$1');
  const payload = 'WIFI:T:' + (pass ? 'WPA' : 'nopass') + ';S:' + escQr(ssid) + ';P:' + escQr(pass) + ';;';
  $('qr-box').innerHTML = makeQrSvg(payload);
  toast('Đã tạo mã QR Wi-Fi (quét bằng camera điện thoại)');
};

$('btn-export-report').onclick = async () => {
  try {
    const [st, info, cl, logs] = await Promise.all([api('/status'), api('/system/info'), api('/clients'), api('/system/logs?limit=100')]);
    const blob = new Blob([JSON.stringify({exported_at: new Date().toISOString(), status: st, system: info, clients: cl, logs: logs}, null, 2)], {type: 'application/json'});
    const a = document.createElement('a');
    a.href = URL.createObjectURL(blob);
    a.download = 'esp32s3-wifilab-report.json';
    a.click();
    toast('Đã tải xuống báo cáo JSON');
  } catch (e) { toast('Lỗi xuất báo cáo: ' + e.message); }
};

$('form-profile').onsubmit = async (e) => {
  e.preventDefault();
  try {
    await api('/repeater/profiles', {method: 'PUT', body: JSON.stringify({
      slot: Number($('pf-slot').value), ssid: $('pf-ssid').value.trim(), password: $('pf-pass').value
    })});
    $('pf-ssid').value = ''; $('pf-pass').value = '';
    toast('Đã lưu mạng Wi-Fi dự phòng');
    loadProfiles();
  } catch (ex) { toast('Lỗi: ' + ex.message); }
};

$('btn-acl-add').onclick = () => {
  const m = $('acl-new-mac').value.trim().toUpperCase();
  if (!/^([0-9A-F]{2}:){5}[0-9A-F]{2}$/.test(m)) { toast('Định dạng MAC phải là AA:BB:CC:DD:EE:FF'); return; }
  if (aclMacs.length >= 8) { toast('Tối đa 8 địa chỉ MAC'); return; }
  if (aclMacs.indexOf(m) === -1) aclMacs.push(m);
  $('acl-new-mac').value = '';
  renderAclList();
};

$('btn-acl-save').onclick = async () => {
  try {
    await api('/clients/acl', {method: 'PUT', body: JSON.stringify({mode: $('acl-mode').value, macs: aclMacs})});
    toast('Đã lưu & áp dụng MAC ACL');
    setTimeout(loadClients, 800);
  } catch (e) { toast('Lỗi: ' + e.message); }
};

$('form-ota').onsubmit = (e) => {
  e.preventDefault();
  const f = $('ota-file').files[0];
  if (!f) { toast('Chưa chọn file .bin'); return; }
  const btn = $('btn-ota-upload'), st = $('ota-status');
  btn.disabled = true;
  st.className = 'msg info';
  st.textContent = 'Đang tải firmware lên ESP32-S3 (0%)...';
  const xhr = new XMLHttpRequest();
  xhr.open('POST', '/api/v1/system/ota', true);
  xhr.withCredentials = true;
  if (csrfToken) xhr.setRequestHeader('X-CSRF-Token', csrfToken);
  const sha = $('ota-sha').value.trim();
  if (sha) xhr.setRequestHeader('X-Expected-SHA256', sha);
  xhr.upload.onprogress = (ev) => {
    if (ev.lengthComputable) st.textContent = 'Đang tải lên: ' + Math.round((ev.loaded / ev.total) * 100) + '%';
  };
  xhr.onload = () => {
    btn.disabled = false;
    try {
      const r = JSON.parse(xhr.responseText || '{}');
      if (xhr.status === 200 && r.ok) {
        st.className = 'msg info';
        st.textContent = 'Cập nhật OTA thành công vào ' + r.partition + ' (SHA256: ' + (r.sha256 || '').slice(0, 16) + '...). Thiết bị đang khởi động lại!';
      } else {
        st.className = 'msg error';
        st.textContent = 'Lỗi OTA: ' + (r.error || ('HTTP ' + xhr.status));
      }
    } catch (_) { st.className = 'msg error'; st.textContent = 'Lỗi phản hồi OTA'; }
  };
  xhr.onerror = () => { btn.disabled = false; st.className = 'msg error'; st.textContent = 'Mất kết nối trong quá trình OTA'; };
  xhr.send(f);
};

function renderPortmaps() {
  const b = $('pm-body');
  if (!b) return;
  b.innerHTML = portmaps.length ? portmaps.map((r, i) =>
    '<tr><td>' + esc(r.proto) + '</td><td>' + esc(r.ext_port) + '</td><td>' + esc(r.int_ip) + '</td><td>' + esc(r.int_port) +
    '</td><td>' + esc(r.desc || '') + '</td><td><button type="button" class="btn ghost rm-pm" data-idx="' + i + '">Xóa</button></td></tr>'
  ).join('') : '<tr><td colspan="6" class="muted">Chưa có luật Port Forwarding nào.</td></tr>';
  document.querySelectorAll('.rm-pm').forEach(btn => {
    btn.onclick = () => { portmaps.splice(Number(btn.getAttribute('data-idx')), 1); renderPortmaps(); };
  });
}

async function loadProSettings() {
  try {
    const d = await api('/pro/settings');
    const dns = d.custom_dns || '';
    const presets = ['', '1.1.1.1', '8.8.8.8', '94.140.14.14'];
    if (presets.indexOf(dns) >= 0) {
      $('pro-dns-preset').value = dns;
      $('pro-dns-custom').value = dns;
    } else {
      $('pro-dns-preset').value = 'custom';
      $('pro-dns-custom').value = dns;
    }
    $('pro-tx-power').value = String(d.wifi_tx_power_dbm || 20);
    $('pro-ps-off').checked = !!d.wifi_ps_disabled;
    portmaps = Array.isArray(d.portmaps) ? d.portmaps.slice() : [];
    renderPortmaps();
  } catch (_) {}
}

$('pro-dns-preset').onchange = () => {
  const v = $('pro-dns-preset').value;
  if (v !== 'custom') $('pro-dns-custom').value = v;
};

$('btn-pm-add').onclick = () => {
  if (portmaps.length >= 8) { toast('Tối đa 8 luật Port Forwarding'); return; }
  const ep = Number($('pm-ext').value), dp = Number($('pm-int').value), ip = $('pm-ip').value.trim();
  if (!ep || !dp || !ip) { toast('Vui lòng nhập đầy đủ Cổng WAN, IP LAN và Cổng LAN'); return; }
  portmaps.push({proto: $('pm-proto').value, ext_port: ep, int_ip: ip, int_port: dp, desc: $('pm-desc').value.trim()});
  $('pm-ext').value = ''; $('pm-int').value = ''; $('pm-desc').value = '';
  renderPortmaps();
};

$('btn-pro-save').onclick = async () => {
  const preset = $('pro-dns-preset').value;
  const dns = preset === 'custom' ? $('pro-dns-custom').value.trim() : preset;
  try {
    await api('/pro/settings', {method: 'PUT', body: JSON.stringify({
      custom_dns: dns,
      wifi_tx_power_dbm: Number($('pro-tx-power').value),
      wifi_ps_disabled: $('pro-ps-off').checked,
      portmaps: portmaps
    })});
    toast('Đã lưu & áp dụng cấu hình chuyên sâu');
    setTimeout(refreshStatus, 1000);
  } catch (e) { toast('Lỗi: ' + e.message); }
};

$('btn-cfg-backup').onclick = async () => {
  try {
    const d = await api('/system/backup');
    const blob = new Blob([JSON.stringify(d, null, 2)], {type: 'application/json'});
    const a = document.createElement('a');
    a.href = URL.createObjectURL(blob);
    a.download = 'esp32s3-wifilab-config-backup.json';
    a.click();
    toast('Đã tải xuống file sao lưu cấu hình');
  } catch (e) { toast('Lỗi: ' + e.message); }
};

$('btn-cfg-restore').onclick = async () => {
  const f = $('cfg-restore-file').files[0];
  if (!f) { toast('Vui lòng chọn file .json'); return; }
  try {
    const txt = await f.text();
    const obj = JSON.parse(txt);
    await api('/system/restore', {method: 'POST', body: JSON.stringify(obj)});
    toast('Đã khôi phục cấu hình thành công');
    refreshAll();
  } catch (e) { toast('Lỗi khôi phục: ' + e.message); }
};

function renderAbLists() {
  const render = (elId, arr, cls) => {
    const el = $(elId);
    if (!el) return;
    el.innerHTML = arr.length ? arr.map((d, i) =>
      '<span class="pill" style="display:inline-flex;align-items:center;gap:6px;margin:3px">' + esc(d) +
      ' <button type="button" class="btn ghost ' + cls + '" data-idx="' + i + '" style="min-height:22px;padding:1px 6px">x</button></span>'
    ).join('') : '<div class="muted small">Trống</div>';
  };
  render('ab-bl-list', abBlocklist, 'rm-ab-bl');
  render('ab-al-list', abAllowlist, 'rm-ab-al');
  document.querySelectorAll('.rm-ab-bl').forEach(b => { b.onclick = () => { abBlocklist.splice(Number(b.getAttribute('data-idx')), 1); renderAbLists(); }; });
  document.querySelectorAll('.rm-ab-al').forEach(b => { b.onclick = () => { abAllowlist.splice(Number(b.getAttribute('data-idx')), 1); renderAbLists(); }; });
}

async function loadAdblock() {
  try {
    const d = await api('/adblock/status');
    $('ab-state').textContent = d.enabled ? (d.hybrid_adguard ? 'Đang bật (Hybrid)' : 'Đang bật (Local)') : 'Đang tắt';
    $('ab-upstream').textContent = 'Upstream DNS: ' + (d.upstream_dns || '--');
    const tot = Number(d.total_queries || 0), blk = Number(d.blocked_queries || 0);
    const pct = tot > 0 ? Math.round((blk / tot) * 100) : 0;
    $('ab-total').textContent = String(tot);
    $('ab-blocked').textContent = blk + ' (' + pct + '%)';
    const bar = $('ab-bar'); if (bar) bar.style.width = Math.min(100, pct) + '%';
    $('ab-cache').textContent = String(d.cache_hits || 0);
    $('ab-rules').textContent = 'Luật: ' + (d.builtin_rules || 0) + ' + ' + (d.synced_rules || 0) + ' synced';
    const sb = $('ab-spiffs-badge');
    if (sb) {
      sb.textContent = d.persisted_spiffs ? 'Đã lưu bền vững Flash SPIFFS' : 'Chưa lưu Flash';
      sb.className = 'pill ' + (d.persisted_spiffs ? 'ok' : 'warn');
    }
    $('ab-enable').checked = !!d.enabled;
    $('ab-hybrid').checked = !!d.hybrid_adguard;
    abBlocklist = Array.isArray(d.blocklist) ? d.blocklist.slice() : [];
    abAllowlist = Array.isArray(d.allowlist) ? d.allowlist.slice() : [];
    renderAbLists();
    const mkLink = (dom) => '<a href="https://' + encodeURIComponent(dom) + '" target="_blank" rel="noopener noreferrer" style="color:#93c5fd;text-decoration:none">' + esc(dom) + '</a>';
    const top = (d.top_domains || []).slice().sort((a, b) => (b.count || 0) - (a.count || 0));
    $('ab-top-body').innerHTML = top.length ? top.map(t =>
      '<tr><td>' + mkLink(t.domain) + '</td><td><strong>' + esc(t.count) + '</strong></td><td>' +
      (t.blocked ? '<span class="pill err">Đã chặn</span>' : '<span class="pill ok">Cho phép</span>') + '</td></tr>'
    ).join('') : '<tr><td colspan="3" class="muted">Chưa có dữ liệu truy vấn.</td></tr>';
    const ql = d.query_log || [];
    $('ab-qlog-body').innerHTML = ql.length ? ql.map(q => {
      const cls = q.action === 'blocked' ? 'err' : (q.action === 'cached' ? 'warn' : 'ok');
      return '<tr><td>' + esc(q.client_ip) + '</td><td>' + mkLink(q.domain) + '</td><td><span class="pill ' + cls + '">' + esc(q.action) + '</span></td><td>' + fmtDur(q.uptime_s) + '</td></tr>';
    }).join('') : '<tr><td colspan="4" class="muted">Chưa có truy vấn nào.</td></tr>';
    const rec = d.recent_blocked || [];
    $('ab-rec-body').innerHTML = rec.length ? rec.map(r =>
      '<tr><td>' + esc(r.domain) + '</td><td>' + fmtDur(r.uptime_s) + '</td></tr>'
    ).join('') : '<tr><td colspan="2" class="muted">Chưa có tên miền nào bị chặn.</td></tr>';
  } catch (_) {}
}

$('btn-ab-refresh').onclick = loadAdblock;
$('btn-ab-add-bl').onclick = () => {
  const v = $('ab-add-bl').value.trim().toLowerCase();
  if (!v || v.length > 47 || !/^[a-z0-9.-]+$/.test(v)) { toast('Tên miền không hợp lệ'); return; }
  if (abBlocklist.length >= 16) { toast('Tối đa 16 tên miền chặn thêm'); return; }
  if (abBlocklist.indexOf(v) === -1) abBlocklist.push(v);
  $('ab-add-bl').value = '';
  renderAbLists();
};
$('btn-ab-add-al').onclick = () => {
  const v = $('ab-add-al').value.trim().toLowerCase();
  if (!v || v.length > 47 || !/^[a-z0-9.-]+$/.test(v)) { toast('Tên miền không hợp lệ'); return; }
  if (abAllowlist.length >= 12) { toast('Tối đa 12 tên miền ngoại lệ'); return; }
  if (abAllowlist.indexOf(v) === -1) abAllowlist.push(v);
  $('ab-add-al').value = '';
  renderAbLists();
};
$('btn-ab-save').onclick = async () => {
  try {
    await api('/adblock/config', {method: 'PUT', body: JSON.stringify({
      enabled: $('ab-enable').checked,
      hybrid_adguard: $('ab-hybrid').checked,
      blocklist: abBlocklist,
      allowlist: abAllowlist
    })});
    toast('Đã lưu & áp dụng Lọc quảng cáo (ngắt/nối lại Wi-Fi điện thoại nếu đổi bật/tắt)');
    setTimeout(loadAdblock, 800);
  } catch (e) { toast('Lỗi: ' + e.message); }
};
$('btn-ab-reset').onclick = async () => {
  try { await api('/adblock/reset-stats', {method: 'POST', body: '{}'}); toast('Đã xóa thống kê AdBlock'); loadAdblock(); }
  catch (e) { toast('Lỗi: ' + e.message); }
};

$('ab-sync-preset').onchange = () => {
  const v = $('ab-sync-preset').value;
  if (v !== 'custom') $('ab-sync-url').value = v;
};

$('btn-ab-sync').onclick = async () => {
  const btn = $('btn-ab-sync'), msg = $('ab-sync-msg');
  btn.disabled = true;
  msg.className = 'msg info';
  msg.textContent = 'Đang bắt đầu đồng bộ danh sách vào PSRAM...';
  try {
    const j = await api('/adblock/sync', {method: 'POST', body: JSON.stringify({url: $('ab-sync-url').value.trim()})});
    const res = await pollJob(j.job_id, (st) => { msg.textContent = st.message + ' (' + st.progress + '%)'; });
    if (res.state === 'done') {
      msg.className = 'msg info';
      msg.textContent = res.message;
      toast(res.message);
      loadAdblock();
    } else {
      msg.className = 'msg error';
      msg.textContent = 'Thất bại: ' + res.message;
    }
  } catch (e) { msg.className = 'msg error'; msg.textContent = 'Lỗi: ' + e.message; }
  finally { btn.disabled = false; }
};

async function loadClientHistory() {
  try {
    const d = await api('/clients/history');
    const arr = d.history || [];
    $('cl-hist-body').innerHTML = arr.length ? arr.map(h =>
      '<tr><td>' + esc(h.mac) + '</td><td>' + esc(h.join_count) + '</td><td>' + fmtDur(h.last_seen_s) +
      '</td><td>' + (h.is_new_alert ? '<span class="pill warn">Thiết bị mới</span>' : '<span class="muted">Đã biết</span>') + '</td></tr>'
    ).join('') : '<tr><td colspan="4" class="muted">Chưa có lịch sử thiết bị.</td></tr>';
  } catch (_) {}
}

$('btn-cl-ack').onclick = async () => {
  try { await api('/clients/ack-alerts', {method: 'POST', body: '{}'}); toast('Đã đánh dấu tất cả cảnh báo là đã xem'); loadClientHistory(); }
  catch (e) { toast('Lỗi: ' + e.message); }
};

async function loadSchedule() {
  try {
    const d = await api('/system/schedule');
    $('sc-enable').checked = !!d.sched_enabled;
    $('sc-off').value = (d.sched_off_hour !== undefined ? d.sched_off_hour : 23);
    $('sc-on').value = (d.sched_on_hour !== undefined ? d.sched_on_hour : 6);
    $('sc-rb-en').checked = !!d.auto_reboot_enabled;
    $('sc-rb-hr').value = (d.auto_reboot_hour !== undefined ? d.auto_reboot_hour : 4);
  } catch (_) {}
}

$('btn-sc-save').onclick = async () => {
  try {
    await api('/system/schedule', {method: 'PUT', body: JSON.stringify({
      sched_enabled: $('sc-enable').checked,
      sched_off_hour: Number($('sc-off').value),
      sched_on_hour: Number($('sc-on').value),
      auto_reboot_enabled: $('sc-rb-en').checked,
      auto_reboot_hour: Number($('sc-rb-hr').value)
    })});
    toast('Đã lưu lịch trình NTP');
  } catch (e) { toast('Lỗi: ' + e.message); }
};

$('form-chg-pass').onsubmit = async (e) => {
  e.preventDefault();
  try {
    await api('/auth/change-password', {method: 'POST', body: JSON.stringify({old_password: $('cp-old').value, new_password: $('cp-new').value})});
    $('cp-old').value = ''; $('cp-new').value = '';
    toast('Đổi mật khẩu thành công. Vui lòng đăng nhập lại.');
    showAuth(true);
  } catch (ex) { toast('Lỗi: ' + ex.message); }
};

$('btn-sys-reboot').onclick = async () => {
  if (!confirm('Khởi động lại ESP32-S3 ngay bây giờ?')) return;
  try { await api('/system/restart', {method: 'POST', body: '{}'}); toast('Thiết bị đang khởi động lại...'); }
  catch (e) { toast('Lỗi: ' + e.message); }
};

$('btn-sys-reset').onclick = async () => {
  const phrase = $('f-reset-confirm').value.trim();
  if (phrase !== 'RESET-WIFILAB') { toast('Vui lòng nhập chính xác RESET-WIFILAB'); return; }
  try {
    await api('/system/factory-reset', {method: 'POST', body: JSON.stringify({confirm: phrase})});
    toast('Đã xóa cấu hình gốc, thiết bị đang khởi động lại...');
  } catch (e) { toast('Lỗi: ' + e.message); }
};

checkAuth();
})();
