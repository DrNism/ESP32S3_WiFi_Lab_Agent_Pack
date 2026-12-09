# 04 — REST and WebSocket API Contract

Base path: `/api/v1` (tổng cộng **51 route** đăng ký trong `components/web_server/web_server.c`: 7 static/captive routes + 43 REST endpoints + 1 WebSocket endpoint).

## Quy ước chung & Bảo mật
- **Chính sách mạng (AP Subnet Policy)**: Mọi route (trừ `/favicon.ico`) đều kiểm tra IP nguồn phải nằm trong subnet SoftAP LAN hiện hành; truy cập từ phía WAN trả `403 Forbidden`.
- **Xác thực**:
  - `Public (AP)`: chỉ cần nằm trong subnet SoftAP LAN.
  - `Session`: yêu cầu cookie `sid=<64-hex>; Path=/; HttpOnly; SameSite=Strict` hợp lệ (TTL trượt 30 phút, tối đa 4 phiên).
  - `Session + CSRF`: yêu cầu `Session` kèm header `X-CSRF-Token` khớp phiên hiện tại (áp dụng cho toàn bộ `POST` và `PUT` đã đăng nhập).
- **Định dạng**: JSON UTF-8, giới hạn body tối đa `4096 bytes` (ngoại trừ `POST /api/v1/system/ota` nhận binary `64 KB–3 MB`).
- **Bí mật**: Không bao giờ trả mật khẩu Wi-Fi, mật khẩu quản trị, salt/hash hoặc session token trong bất kỳ `GET` response nào.

---

## 1. Static Assets & Captive Portal Redirects (7 routes)

| Method | URI | Auth | Mô tả | Status |
|---|---|---|---|---|
| `GET` | `/` | Public (AP) | Trả `web/index.html` (`X-Frame-Options: DENY`, `X-Content-Type-Options: nosniff`, `Cache-Control: no-cache`) | `200`, `403` |
| `GET` | `/app.css` | Public (AP) | Trả `web/app.css` | `200`, `403` |
| `GET` | `/app.js` | Public (AP) | Trả `web/app.js` | `200`, `403` |
| `GET` | `/favicon.ico` | Public | Trả rỗng | `204` |
| `GET` | `/generate_204` | Public (AP) | Redirect `302` → `http://<lan_ip>/` | `302`, `403` |
| `GET` | `/hotspot-detect.html` | Public (AP) | Redirect `302` → `http://<lan_ip>/` | `302`, `403` |
| `GET` | `/connecttest.txt` | Public (AP) | Redirect `302` → `http://<lan_ip>/` | `302`, `403` |

---

## 2. Authentication (5 routes)

### `GET /api/v1/auth/status` *(Public AP)*
Trả về:
```json
{
  "provisioned": true,
  "authenticated": false,
  "setup_required": false,
  "csrf_token": "<only-when-authenticated>"
}
```

### `POST /api/v1/auth/setup` *(Public AP — chỉ khi chưa provisioned)*
Body: `{ "admin_password": "<12..64 chars>" }`
Response `200`: đặt cookie `sid`, trả `{ "ok": true, "csrf_token": "..." }`. Lỗi: `400`, `403`.

### `POST /api/v1/auth/login` *(Public AP)*
Body: `{ "password": "..." }`
Response `200`: đặt cookie `sid`, trả `{ "ok": true, "csrf_token": "..." }`.
Lỗi: `400`, `401` (sai mật khẩu), `403`, `429` (khóa tạm 60s sau 5 lần sai trong 60s).

### `POST /api/v1/auth/logout` *(Session + CSRF)*
Xóa phiên hiện tại và xóa cookie `sid`. Response `200`: `{ "ok": true }`.

### `POST /api/v1/auth/change-password` *(Session + CSRF)*
Body: `{ "old_password": "...", "new_password": "<12..64 chars>" }`
Đổi mật khẩu, hủy toàn bộ phiên đang hoạt động, xóa cookie `sid`. Response `200`: `{ "ok": true }`. Lỗi: `400`, `401`.

---

## 3. Status, Wi-Fi Scan & Async Jobs (5 routes)

### `GET /api/v1/status` *(Session)*
```json
{
  "app_state": "REPEATER_ONLINE",
  "last_transition": "NAPT enabled",
  "device": {
    "model": "ESP32-S3",
    "firmware": "0.1.0",
    "uptime_seconds": 1234,
    "heap_free": 160000,
    "psram_free": 7600000,
    "chip_temp_c": 42.5,
    "tx_power_dbm": 19
  },
  "upstream": {
    "state": "connected",
    "ssid": "HomeWiFi",
    "rssi": -53,
    "channel": 6,
    "ip": "192.168.1.20",
    "gateway": "192.168.1.1",
    "dns": "192.168.1.1",
    "last_error": ""
  },
  "access_point": {
    "enabled": true,
    "ssid": "ESP32S3-Repeater",
    "ip": "192.168.50.1",
    "channel": 6,
    "dns": "192.168.50.1",
    "clients": 2
  },
  "nat": {
    "repeater_enabled": true,
    "enabled": true,
    "state": "active"
  },
  "internet": {
    "state": "reachable",
    "last_check_ms": 85
  }
}
```

### `POST /api/v1/wifi/scan` *(Session + CSRF)*
Khởi chạy quét 2.4 GHz bất đồng bộ. Trả `202`: `{ "job_id": "scan-001", "state": "queued" }`. (Lỗi `409` nếu đang bận).

### `GET /api/v1/wifi/scan/latest` *(Session)*
Trả kết quả quét gần nhất (tối đa 32 mạng):
```json
{
  "timestamp_s": 120,
  "duration_ms": 2150,
  "networks": [
    { "ssid": "HomeWiFi", "bssid": "AA:BB:CC:DD:EE:FF", "rssi": -53, "channel": 6, "auth": "WPA2_PSK" }
  ]
}
```

### `GET /api/v1/wifi/rssi-history` *(Session)*
Trả tối đa 60 mẫu RSSI upstream (mỗi 5s): `{ "samples": [{ "uptime_s": 100, "rssi": -54 }] }`.

### `GET /api/v1/jobs/*` *(Session)*
Lấy tiến độ & kết quả tác vụ bất đồng bộ theo `job_id` ở cuối URI:
```json
{
  "job_id": "scan-001",
  "type": "scan",
  "state": "done",
  "progress": 100,
  "message": "Scan complete",
  "result": { "...": "..." }
}
```

---

## 4. Repeater, Backup Profiles & Pro Networking (9 routes)

### `GET /api/v1/repeater/config` *(Session)*
```json
{
  "upstream_ssid": "HomeWiFi",
  "upstream_password_configured": true,
  "ap_ssid": "ESP32S3-Repeater",
  "ap_password_configured": true,
  "ap_max_clients": 4,
  "lan_ip": "192.168.50.1",
  "lan_mask": "255.255.255.0",
  "dhcp_start": "192.168.50.100",
  "dhcp_end": "192.168.50.180",
  "auto_reconnect": true,
  "repeater_enabled": true
}
```

### `PUT /api/v1/repeater/config` *(Session + CSRF)*
Body (mọi trường đều tùy chọn; bỏ trống `password` để giữ nguyên):
```json
{
  "upstream": { "ssid": "HomeWiFi", "password": "..." },
  "access_point": { "ssid": "ESP32S3-Repeater", "password": "...", "max_clients": 4 },
  "lan": { "ip": "192.168.50.1", "mask": "255.255.255.0", "dhcp_start": "192.168.50.100", "dhcp_end": "192.168.50.180" },
  "auto_reconnect": true
}
```
Trả `202`: `{ "job_id": "apply-002", "state": "queued" }`. Áp dụng giao dịch (timeout 18s) và tự động rollback về cấu hình cũ nếu upstream thất bại.

### `POST /api/v1/repeater/connect` *(Session + CSRF)*
Yêu cầu kết nối lại upstream. Trả `202`: `{ "job_id": "...", "state": "queued" }`.

### `POST /api/v1/repeater/toggle` *(Session + CSRF)*
Body: `{ "enabled": true }`. Bật/tắt chế độ Repeater/NAPT mà vẫn giữ SoftAP quản trị. Trả `200`: `{ "ok": true, "repeater_enabled": true }`.

### `POST /api/v1/repeater/restart` *(Session + CSRF)*
Khởi động lại dịch vụ Wi-Fi không cần reboot MCU. Trả `200`: `{ "ok": true }`.

### `GET /api/v1/repeater/profiles` *(Session)*
Trả 3 slot Wi-Fi dự phòng: `{ "profiles": [{ "slot": 0, "ssid": "BackupNet", "password_configured": true }] }`.

### `PUT /api/v1/repeater/profiles` *(Session + CSRF)*
Body thêm/sửa: `{ "slot": 0, "ssid": "BackupNet", "password": "..." }` hoặc xóa: `{ "slot": 0, "action": "delete" }`. Trả `200`: `{ "ok": true }`.

### `GET /api/v1/pro/settings` *(Session)*
```json
{
  "custom_dns": "1.1.1.1",
  "wifi_tx_power_dbm": 19,
  "wifi_ps_disabled": true,
  "portmaps": [
    { "proto": "tcp", "ext_port": 8080, "int_ip": "192.168.50.101", "int_port": 80, "desc": "WebCam" }
  ]
}
```

### `PUT /api/v1/pro/settings` *(Session + CSRF)*
Body: `{ "custom_dns"?: "", "wifi_tx_power_dbm"?: 8..20, "wifi_ps_disabled"?: true, "portmaps"?: [...] }` (tối đa 8 luật, `proto`: `"tcp"` hoặc `"udp"`). Trả `200`: `{ "ok": true }`.

---

## 5. Clients, MAC ACL & History (5 routes)

### `GET /api/v1/clients` *(Session)*
Trả danh sách thiết bị đang kết nối SoftAP:
`{ "clients": [{ "mac": "AA:BB:CC:DD:EE:FF", "aid": 1, "ip": "192.168.50.100", "connected_seconds": 300 }] }` (`ip` là `null` nếu chưa có DHCP lease).

### `GET /api/v1/clients/acl` *(Session)*
`{ "mode": "disabled" | "blocklist" | "allowlist", "macs": ["AA:BB:CC:DD:EE:FF"] }`

### `PUT /api/v1/clients/acl` *(Session + CSRF)*
Body: `{ "mode"?: "...", "macs"?: [...] }` (tối đa 8 MAC). Áp dụng ngay và deauth thiết bị vi phạm. Trả `200`: `{ "ok": true }`.

### `GET /api/v1/clients/history` *(Session)*
Trả lịch sử tối đa 16 MAC:
`{ "history": [{ "mac": "...", "first_seen_s": 40, "last_seen_s": 500, "join_count": 3, "is_new_alert": true }] }`

### `POST /api/v1/clients/ack-alerts` *(Session + CSRF)*
Đánh dấu đã xem toàn bộ cảnh báo thiết bị mới. Trả `200`: `{ "ok": true }`.

---

## 6. Hybrid Local DNS AdBlocker (4 routes)

### `GET /api/v1/adblock/status` *(Session)*
```json
{
  "running": true,
  "enabled": true,
  "hybrid_adguard": true,
  "persisted_spiffs": true,
  "upstream_dns": "94.140.14.14",
  "total_queries": 420,
  "blocked_queries": 95,
  "cache_hits": 110,
  "builtin_rules": 67,
  "synced_rules": 15000,
  "blocklist": ["ads.example.com"],
  "allowlist": ["safe.example.com"],
  "recent_blocked": [{ "domain": "doubleclick.net", "uptime_s": 310 }],
  "query_log": [{ "client_ip": "192.168.50.100", "domain": "example.com", "action": "allowed", "uptime_s": 312 }],
  "top_domains": [{ "domain": "doubleclick.net", "count": 18, "blocked": true }]
}
```

### `PUT /api/v1/adblock/config` *(Session + CSRF)*
Body: `{ "enabled"?: true, "hybrid_adguard"?: true, "blocklist"?: [/* max 16 */], "allowlist"?: [/* max 12 */] }`. Trả `200`: `{ "ok": true }`.

### `POST /api/v1/adblock/reset-stats` *(Session + CSRF)*
Đặt lại bộ đếm truy vấn/chặn/cache/log. Trả `200`: `{ "ok": true }`.

### `POST /api/v1/adblock/sync` *(Session + CSRF)*
Body: `{ "url"?: "https://..." }` (mặc định HaGeZi Light). Tải danh sách tối đa 15.000 tên miền vào PSRAM và lưu vào SPIFFS `/storage/adblock.bin`. Trả `202`: `{ "job_id": "adbsync-003", "state": "queued" }`.

---

## 7. Diagnostics (6 routes)

| Method | URI | Auth | Request Body | Response |
|---|---|---|---|---|
| `POST` | `/api/v1/diagnostics/ping` | Session+CSRF | `{ "host": "192.168.1.1", "count"?: 1..10 }` | `202` `{ job_id, state }` → job result: `{ host, resolved_ip, sent, received, loss_pct, avg_ms, min_ms, max_ms }` |
| `POST` | `/api/v1/diagnostics/dns` | Session+CSRF | `{ "hostname": "example.com" }` | `202` `{ job_id, state }` → job result: `{ hostname, latency_ms, success, ip }` |
| `POST` | `/api/v1/diagnostics/http` | Session+CSRF | `{ "url": "https://...", "timeout_ms"?: 1000..10000 }` | `202` `{ job_id, state }` → job result: `{ url, success, status_code, latency_ms }` |
| `POST` | `/api/v1/diagnostics/speedtest` | Session+CSRF | `{ "url": "https://...", "timeout_ms"?: 2000..15000 }` | `202` `{ job_id, state }` → job result: `{ url, status_code, bytes, duration_ms, kbps, mbps }` (tối đa 2 MB) |
| `POST` | `/api/v1/diagnostics/wol` | Session+CSRF | `{ "mac": "AA:BB:CC:DD:EE:FF" }` | `200` `{ "ok": true }` (gửi Magic Packet 102B UDP:9) |
| `GET` | `/api/v1/diagnostics/latency-history` | Session | — | `200` `{ "samples": [{ "uptime_s", "latency_ms", "ok" }], "uptime_pct": 98.3 }` |

---

## 8. System, Scheduler, Backup & OTA (9 routes)

| Method | URI | Auth | Request / Behavior | Response |
|---|---|---|---|---|
| `GET` | `/api/v1/system/info` | Session | — | `{ model, chip_rev, cores, firmware, idf_version, running_partition, time_synced, local_time, flash_mb, psram_total, psram_free, heap_free, heap_min, uptime_seconds, chip_temp_c, reset_reason }` |
| `GET` | `/api/v1/system/schedule` | Session | — | `{ sched_enabled, sched_off_hour, sched_on_hour, auto_reboot_enabled, auto_reboot_hour }` |
| `PUT` | `/api/v1/system/schedule` | Session+CSRF | `{ sched_enabled?, sched_off_hour? (0..23), sched_on_hour? (0..23), auto_reboot_enabled?, auto_reboot_hour? (0..23) }` | `200` `{ "ok": true }` |
| `GET` | `/api/v1/system/logs` | Session | — | `{ logs: [{ seq, uptime_s, time_str, level, message }] }` (tối đa 100 dòng) |
| `POST` | `/api/v1/system/ota` | Session+CSRF | Raw `.bin` body (`64 KB–3 MB`), header tùy chọn `X-Expected-SHA256` | `200` `{ ok, partition, sha256 }` rồi reboot sau 800ms |
| `GET` | `/api/v1/system/backup` | Session | Xuất cấu hình JSON không chứa mật khẩu | `{ schema_version, ap_ssid, ap_max_clients, lan_ip, lan_mask, dhcp_start, dhcp_end, auto_reconnect, repeater_enabled, custom_dns, wifi_tx_power_dbm, wifi_ps_disabled, mac_filter_mode, macs, portmaps }` |
| `POST` | `/api/v1/system/restore` | Session+CSRF | `{ ap_ssid?, ap_max_clients?, custom_dns?, wifi_tx_power_dbm?, wifi_ps_disabled?, auto_reconnect? }` | `200` `{ "ok": true }` |
| `POST` | `/api/v1/system/restart` | Session+CSRF | `{}` | `200` `{ "ok": true }` rồi reboot sau 800ms |
| `POST` | `/api/v1/system/factory-reset` | Session+CSRF | `{ "confirm": "RESET-WIFILAB" }` | Xóa toàn bộ phiên & NVS, `200` `{ "ok": true }` rồi reboot sau 800ms |

---

## 9. WebSocket (1 route)

Endpoint: `GET /api/v1/ws` *(Session — yêu cầu AP subnet + cookie `sid`, tối đa 3 client đồng thời)*.

Định dạng bản tin broadcast:
```json
{ "type": "status", "data": { "app_state": "REPEATER_ONLINE", "last_transition": "..." } }
{ "type": "job", "data": { "job_id": "scan-001", "progress": 100, "state": "done" } }
{ "type": "client", "data": { "count": 2 } }
{ "type": "alert", "data": { "mac": "AA:BB:CC:DD:EE:FF", "event": "new_client" } }
{ "type": "log", "data": { "level": "warn", "message": "Upstream disconnected" } }
```
