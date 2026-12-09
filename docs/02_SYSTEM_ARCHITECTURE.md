# 02 — System Architecture

## 1. High-level architecture

```text
Browser (phone / laptop)
        |
        | HTTP + WebSocket (port 80)   &   DNS queries (UDP:53) / mDNS (UDP:5353)
        v
ESP32-S3 SoftAP management LAN (192.168.50.1/24)
        |
        +---- Web UI static assets (embedded HTML/CSS/JS)
        +---- HTTP REST API (51 routes) / WebSocket (/api/v1/ws) + Web OTA
        +---- Auth + Session + CSRF + SoftAP Subnet Policy
        +---- Local DNS AdBlocker Proxy (UDP:53) + mDNS (wifilab.local)
        |
        v
Application services
  |        |          |           |            |           |
Config   App Core   Wi-Fi/NAT   DNS AdBlock  Diagnostics  System
(NVS v6) (FSM/Jobs) (APSTA/ACL) (PSRAM/SPIFFS) (Worker)   (SNTP/Temp)
  |        |          |           |            |           |
  +--------+----------+-----------+------------+-----------+
                              |
                      ESP-NETIF / lwIP (IPv4 NAPT + Portmap)
                              |
                     Wi-Fi driver APSTA (2.4 GHz)
                        /                  \
                  SoftAP                    STA
                downstream                upstream
                                             |
                                     Router / Internet
```

## 2. Actual source tree

```text
ESP32S3_WiFi_Lab_Agent_Pack/
├── CMakeLists.txt
├── sdkconfig.defaults
├── partitions.csv
├── dependencies.lock
├── README.md
├── IMPLEMENTATION_STATUS.md
├── BUILD_REPORT.md
├── TEST_REPORT.md
├── main/
│   ├── CMakeLists.txt
│   ├── idf_component.yml          # espressif/mdns ^1.4.2
│   └── app_main.c                 # Boot sequence & OTA rollback validation
├── components/
│   ├── app_core/                  # State machine + async Job Manager (max 10 jobs)
│   ├── auth_manager/              # PBKDF2-HMAC-SHA256, sessions (max 4), CSRF, rate limit
│   ├── config_store/              # Versioned NVS config (schema v6, v3-v5 migration)
│   ├── diagnostics/               # Async worker: Ping, DNS, HTTP, SpeedTest, WoL, Latency probe
│   ├── dns_adblock/               # UDP:53 DNS proxy, PSRAM 15k list + cache, SPIFFS persistence
│   ├── system_monitor/            # Heap/PSRAM/Flash, chip temp sensor, SNTP UTC+7, ring logs
│   ├── web_server/                # esp_http_server (REST, WS, OTA, captive redirects, assets)
│   └── wifi_manager/              # APSTA, DHCP/DNS, subnet overlap, NAPT, Portmap, ACL, scheduler
├── managed_components/
│   └── espressif__mdns/           # Official Espressif mDNS component
├── web/
│   ├── index.html                 # 7-page responsive Vietnamese SPA
│   ├── app.css                    # Dark glass/slate theme, SVG styling
│   └── app.js                     # REST/WS client, SVG charts, offline ISO 18004 QR generator
├── agent/
│   └── ANTIGRAVITY_MASTER_PROMPT.md
└── docs/
    ├── 01_PRODUCT_REQUIREMENTS.md
    ├── 02_SYSTEM_ARCHITECTURE.md
    ├── 03_WEB_UI_SPEC.md
    ├── 04_API_CONTRACT.md
    ├── 05_WIFI_REPEATER_BEHAVIOR.md
    ├── 06_SECURITY_AND_RELIABILITY.md
    ├── 07_BUILD_TEST_DEPLOY.md
    └── 08_IMPLEMENTATION_ROADMAP.md
```

## 3. Runtime tasks

- **Wi-Fi / System Event Loop**: do ESP-IDF quản lý; event handler không gọi `vTaskDelay()` mà chỉ đẩy sự kiện vào queue của `wifi_mgr_task`.
- **`wifi_mgr_task`** (stack 8192, prio 5, queue 16): quản lý scan, áp dụng cấu hình giao dịch + rollback 18s, reconnect backoff + backup failover profiles, cập nhật RSSI mỗi 5s, kiểm tra lịch trình NTP mỗi 30s.
- **`dns_adblock`** (stack 6144, prio 5): vòng lặp socket UDP:53 xử lý phân giải tên miền cục bộ, kiểm tra allowlist/blocklist/PSRAM synced list/built-in list, tra cache PSRAM và forward upstream (timeout 1.5s).
- **`diag_worker`** (stack 8192, prio 4, queue 8): thực thi bất đồng bộ các job Ping, DNS, HTTP, SpeedTest và kiểm tra Internet định kỳ mỗi 30s (ghi lịch sử độ trễ 60 mẫu).
- **`esp_http_server`** (stack 10240, max 12 sockets, 58 handler slots / 51 registered): phục vụ static assets, REST JSON API, WebSocket broadcast (tối đa 3 client) và Web OTA streaming.
- **mDNS & SNTP**: chạy nền theo dịch vụ chuẩn của ESP-IDF.

## 4. Wi-Fi mode and interfaces

- Sử dụng `WIFI_MODE_APSTA`, `WIFI_STORAGE_RAM`, SoftAP bảo mật `WIFI_AUTH_WPA2_PSK`.
- Tạo default STA netif (WAN, DHCP client) và AP netif (LAN, DHCP server).
- STA và AP chia sẻ một radio 2.4 GHz; channel AP tự bám theo channel của router upstream khi STA kết nối.
- Khi STA mất kết nối hoặc người dùng tắt Repeater, SoftAP quản trị vẫn luôn duy trì hoạt động.
- Hỗ trợ điều chỉnh công suất phát (`8–20 dBm`, mặc định `19 dBm`) và tắt chế độ tiết kiệm pin Wi-Fi (`WIFI_PS_NONE`).

## 5. NAT, Port Forwarding & DNS

- Kconfig đã xác minh trên ESP-IDF v5.4.5: `CONFIG_LWIP_L2_TO_L3_COPY=y`, `CONFIG_LWIP_IP_FORWARD=y`, `CONFIG_LWIP_IPV4_NAPT=y`, `CONFIG_LWIP_IPV4_NAPT_PORTMAP=y`.
- Khi `IP_EVENT_STA_GOT_IP`:
  1. Kiểm tra trùng lặp subnet WAN/LAN; nếu trùng, tự chuyển LAN sang dải không trùng trong danh sách fallback (`192.168.50.1/24`, `192.168.60.1/24`, `10.77.50.1/24`, `172.24.50.1/24`).
  2. Đặt STA làm default netif (`esp_netif_set_default_netif`).
  3. Bật NAPT trên AP netif (`esp_netif_napt_enable`) nếu `repeater_enabled == true`.
  4. Áp dụng tối đa 8 luật chuyển tiếp cổng TCP/UDP qua `ip_portmap_add()` dưới `LOCK_TCPIP_CORE()`.
- **Chính sách DNS**:
  - Thứ tự ưu tiên DNS upstream: `custom_dns` → AdGuard `94.140.14.14` (nếu bật `adblock_enabled && adblock_hybrid_adguard`) → DNS từ DHCP STA → `8.8.8.8`.
  - Khi Local DNS AdBlocker đang chạy (`adblock_enabled && dns_adblock_is_running()`), DHCP SoftAP cấp **LAN IP của ESP32** làm DNS cho client để toàn bộ truy vấn đi qua UDP:53 proxy (chặn quảng cáo + phân giải `wifilab.local`/`wifilab.lan`).
  - Khi AdBlocker tắt, DHCP SoftAP cấp trực tiếp DNS upstream thật cho client.

## 6. Storage & Memory strategy

- **Flash 16 MB (`partitions.csv`)**:
  - `nvs` (24 KB): cấu hình `app_config_t` trong namespace `"wifi_lab_cfg"`, key `"app_cfg_v1"`, **schema v6** (tự động migrate từ v3, v4, v5).
  - `otadata` (8 KB) + `ota_0` (3 MB) + `ota_1` (3 MB): hỗ trợ cập nhật Web OTA hai phân vùng kèm rollback bootloader (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`).
  - `storage` (1 MB SPIFFS, mount tại `/storage`): lưu bền vững danh sách tên miền AdBlock đã đồng bộ tại `/storage/adblock.bin` (magic `"ADB1"`).
- **Internal RAM vs 8 MB Octal PSRAM**:
  - `CONFIG_SPIRAM_USE_MALLOC=y`, `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=16384`, `CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL=32768`, `CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP=n` (giữ Wi-Fi/lwIP ở internal RAM cho độ trễ thấp).
  - Danh sách đồng bộ AdBlock (tối đa 15.000 tên miền × 48 byte ≈ 720 KB) và DNS cache (64 mục) được cấp phát trong PSRAM.
  - Các giới hạn cứng: 32 scan results, 8 active clients, 16 client history entries, 60 RSSI samples, 60 latency samples, 100 system logs, 40 DNS query logs, 20 recent blocked, 12 top domains, 10 async jobs.

## 7. Web hosting

- Dùng `esp_http_server` cổng 80 (`max_open_sockets = 12`, `lru_purge_enable = true`, `CONFIG_HTTPD_MAX_REQ_HDR_LEN = 4096`).
- Serve `web/index.html`, `web/app.css`, `web/app.js` nhúng trực tiếp qua `EMBED_TXTFILES` (dùng `HTTPD_RESP_USE_STRLEN`), không CDN, cache-busting `?v=9`.
- Hỗ trợ redirect captive portal (`/generate_204`, `/hotspot-detect.html`, `/connecttest.txt` → `http://<lan_ip>/`).
- Mọi tác vụ nặng (scan, apply config, ping, dns, http, speedtest, sync adblock) chạy bất đồng bộ và trả `202 Accepted` kèm `job_id`.
