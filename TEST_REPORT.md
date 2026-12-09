# Test Report — ESP32-S3 WiFi Lab

## 1. Build, Static & Hardware Verification Summary

| Check | Result | Evidence |
|---|---|---|
| ESP-IDF v5.4.5 build (`esp32s3`, v9 full feature set) | **PASS** | `build/esp32s3_wifi_lab.bin` (`1,235,632 B`, ~61% of 3 MB `ota_0` free) |
| Physical flash & PSRAM detection (`COM5`) | **PASS** | `16 MB` QIO Flash, `8 MB` Octal PSRAM (`SPI SRAM memory test OK`) |
| Runtime APSTA + DHCP + HTTP/WS boot (`COM5`) | **PASS** | SoftAP, DHCP server (`192.168.50.1/24`), HTTP+WS port 80 started cleanly |
| Static security & frontend checks | **PASS** | 0 external CDN links, 0 password logging, CSRF & AP-subnet enforcement on all protected routes |
| Real-device SoftAP → NAT → Internet test | **PASS** | Phone connected to `ESP32S3-Repeater`, received DHCP + DNS `116.97.90.124`, opened `tinhte.vn` via IPv4 NAPT |

## 2. Bugs Found & Fixed During Testing
1. **Blank screen on phone browser**:
   - Root cause 1: `EMBED_TXTFILES` appends a trailing NUL (`\0`) byte; passing `end - start` to `httpd_resp_send()` sent `\0` at the end of `app.js`, causing a JS SyntaxError. Fixed using `HTTPD_RESP_USE_STRLEN`.
   - Root cause 2: `CONFIG_HTTPD_MAX_REQ_HDR_LEN=1024` was too small for modern mobile browser headers. Increased to `4096` and `CONFIG_LWIP_MAX_SOCKETS=24`, `max_open_sockets=12`.
   - Root cause 3: ES2020 `??` operator in `app.js` replaced with universal ES6 null checks + cache-busting query string (now `?v=9`).
2. **Login bounced back to login screen**:
   - Root cause: `mbedtls_platform_zeroize(cookie)` was called *before* `send_json_obj()`, clearing the pointer held by `httpd_resp_set_hdr("Set-Cookie", cookie)` before transmission. Fixed by zeroizing `cookie` *after* `send_json_obj()`.
3. **Dashboard Internet indicator showed `unreachable` while client NAT worked**:
   - Root cause: `run_internet_probe()` used HTTPS `HEAD` on `clients3.google.com` without SNTP clock sync. Updated to `GET http://connectivitycheck.gstatic.com/generate_204`.
4. **`sys_evt` task stack overflow during Pro Networking / NAPT updates**:
   - Fixed in commit `14e29d0` by avoiding heavy work in the system event loop and keeping network reconfiguration offloaded to `wifi_mgr_task`.

## 3. Core Functional Acceptance Matrix (`docs/07_BUILD_TEST_DEPLOY.md`)

| ID | Test | Status | Evidence / Notes |
|---|---|---|---|
| T01 | Clean first boot (Setup AP + Web UI) | **PASS** | Phone joined `ESP32S3-WiFiLab-719D` and loaded `http://192.168.50.1/` |
| T02 | Admin setup/login & session/CSRF | **PASS** | First-boot password saved to NVS; login session cookie + CSRF verified |
| T03 | Wi-Fi scan from Web UI | **PASS** | Scanned 18 APs in 2853 ms on phone browser |
| T04 | Connect upstream (STA IPv4) | **PASS** | Connected to `QUANG CAO VAN QUAN` (Ch 10, RSSI -44 dBm, IP `192.168.1.223`, GW `192.168.1.1`) |
| T05 | Configure custom AP SSID/password | **PASS** | Switched SoftAP to `ESP32S3-Repeater` with custom password |
| T06 | AP client DHCP (IP/gateway/DNS) | **PASS** | Phone leased IP in `192.168.50.x`, GW `192.168.50.1`, DNS `116.97.90.124` |
| T07 | NAT reachability to upstream gateway | **PASS** | `NAT: Hoạt động (NAPT)`, state `REPEATER_ONLINE` |
| T08 | DNS resolution from AP client | **PASS** | Resolved `tinhte.vn` from phone connected to SoftAP |
| T09 | Internet HTTPS access from AP client | **PASS** | Loaded `tinhte.vn` successfully over ESP32-S3 NAT |
| T10 | Upstream outage keeps AP & Web UI alive | **NOT VERIFIED** | Implemented; requires unplugging upstream router |
| T11 | Upstream recovery restores STA & NAT | **NOT VERIFIED** | Exponential backoff + NAPT re-enable implemented; requires outage/restore test |
| T12 | Subnet overlap detection & avoidance | **NOT VERIFIED** | Auto-fallback RFC1918 implemented; requires `192.168.50.0/24` upstream test |
| T13 | Invalid upstream password rollback | **NOT VERIFIED** | Transactional 18s timeout + auth-fail rollback implemented |
| T14 | Multiple clients accuracy | **PARTIAL PASS** | 1 client accurately tracked on Dashboard (`1 thiết bị`); multi-client test pending |
| T15 | Resource soak (heap/WDT stability) | **PARTIAL PASS** | Observed stable at 9m37s uptime (`Heap 161.6 KB`, `PSRAM 8.00 MB`); long soak pending |
| T16 | Reboot persistence from NVS | **PASS** | Admin password & config persisted across flash/reboot cycles |
| T17 | Factory reset (`RESET-WIFILAB`) | **NOT VERIFIED** | Implemented with confirmation phrase; not executed to preserve working setup |

## 4. Post-MVP Feature Verification Matrix (v6–v9)

| ID | Feature / Test | Status | Evidence / Notes |
|---|---|---|---|
| T18 | Hybrid Local DNS AdBlocker + 15k PSRAM/SPIFFS sync | **NOT VERIFIED** | Implemented & compiled (`dns_adblock`, `/storage/adblock.bin`, 67 built-in + 15k synced, query log & top domains); hardware E2E test pending |
| T19 | Official mDNS (`wifilab.local`) & local DNS (`wifilab.lan`) | **NOT VERIFIED** | Implemented & compiled (`espressif/mdns` + UDP:53 local resolver); cross-OS client test pending |
| T20 | Repeater toggle & 3 Backup Wi-Fi failover profiles | **NOT VERIFIED** | Implemented & compiled in `wifi_manager`; failover test pending |
| T21 | SoftAP MAC ACL, Client History & New-Device WS Alerts | **NOT VERIFIED** | Implemented & compiled (`esp_wifi_deauth_sta`, 16-entry history); multi-device test pending |
| T22 | Pro Networking (Custom DNS, NAPT Port Forwarding, TX Power) | **NOT VERIFIED** | Implemented & compiled (`ip_portmap_add`/`remove`, max 8 rules); external port-forward test pending |
| T23 | Diagnostics (Speed Test, Wake-on-LAN, Latency Chart, JSON Export) | **NOT VERIFIED** | Implemented & compiled (`diagnostics` + Web UI); LAN WoL target test pending |
| T24 | NTP Scheduler (Night Sleep / Daily Reboot) & Config Backup/Restore | **NOT VERIFIED** | Implemented & compiled (`TZ=ICT-7`, non-secret JSON backup/restore); overnight schedule test pending |
| T25 | Web OTA Upload with SHA-256 verification & Rollback + Offline QR | **NOT VERIFIED** | Implemented & compiled (`esp_ota_*`, `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`, ISO 18004 SVG QR); OTA flash cycle test pending |
