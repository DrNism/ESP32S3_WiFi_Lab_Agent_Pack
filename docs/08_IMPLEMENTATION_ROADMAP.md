# 08 — Implementation Roadmap

Tiến độ thực tế và kết quả kiểm thử phần cứng được ghi nhận chi tiết tại `IMPLEMENTATION_STATUS.md`, `BUILD_REPORT.md` và `TEST_REPORT.md`.

## Phase 0 — Inspect and establish baseline
- [x] Inspect existing repository and preserve useful working code.
- [x] Detect ESP-IDF version (`v5.4.5`) and target board configuration (`esp32s3`).
- [x] Verify N16R8 16 MB Flash and 8 MB Octal PSRAM configuration.
- [x] Verify NAPT APIs/Kconfig in ESP-IDF v5.4.5.
- [x] Create clean build baseline (`187,136 B`).
- [x] Record hardware-specific details in `BUILD_REPORT.md`.

## Phase 1 — Network foundation
- [x] Initialize NVS, netif, event loop.
- [x] Create AP and STA netifs.
- [x] Start APSTA and keep management AP available.
- [x] Configure LAN IP (`192.168.50.1/24`) and DHCP pool (`100–180`).
- [x] Connect STA to upstream and verify end-to-end NAT on physical phone.
- [x] Detect upstream subnet and auto-switch on overlap.
- [x] Configure NAPT and verify actual forwarding.
- [x] Implement reconnect worker/state machine with exponential backoff + jitter.

## Phase 2 — Website foundation
- [x] Embed static website assets (`web/index.html`, `web/app.css`, `web/app.js`).
- [x] Start HTTP server on AP management interface (AP subnet policy).
- [x] Implement first-boot wizard and admin authentication.
- [x] Implement REST API and server-side input validation.
- [x] Implement WebSocket status/job/client/log events (`/api/v1/ws`).
- [x] Add responsive dashboard.
- [x] Ensure website still loads during upstream outage.

## Phase 3 — Repeater configuration
- [x] Wi-Fi scan from website (async job).
- [x] Select upstream or enter hidden SSID.
- [x] Enter/replace upstream password without exposing stored secrets.
- [x] Configure AP SSID/password and max clients.
- [x] Test-connect then apply transactionally (18s timeout).
- [x] Persist versioned config to NVS.
- [x] Roll back failed configuration automatically.
- [x] Display actual channel and explain APSTA shared-channel behavior.

## Phase 4 — Monitoring and tools
- [x] Client list with accurate driver/DHCP fields only.
- [x] Upstream RSSI and link state + RSSI history chart (60 samples).
- [x] Channel distribution SVG chart (1–13) + cleanest channel recommendation.
- [x] Periodic Internet connectivity check (30s).
- [x] Async Ping / DNS / HTTP diagnostics.
- [x] System resource monitor (Heap, PSRAM, Flash, uptime, reset reason).
- [x] Bounded ring buffer logs (100 entries).

## Phase 5 — Hardening
- [x] Login rate limiting (5 fails / 60s lockout) and 30-min sliding session expiry.
- [x] CSRF protection (`X-CSRF-Token`) on all state-changing endpoints.
- [x] NVS schema migration (v3/v4/v5 → v6).
- [x] Recovery AP mode & Factory reset (`RESET-WIFILAB`).
- [x] Web OTA with SHA-256 verification and bootloader auto-rollback.
- [ ] Extended physical soak & fault-injection test sign-off (T10–T13, T15, T17).

## Phase 6 — Post-MVP Enhancements (v6–v9)
- [x] Repeater enable/disable toggle & 3 Backup Wi-Fi failover profiles.
- [x] SoftAP MAC ACL (`disabled`/`blocklist`/`allowlist`, max 8 MACs), client history (16 MACs) & new-device WS alerts.
- [x] Pro Networking: Custom Upstream DNS, IPv4 NAPT Port Forwarding (max 8 TCP/UDP rules), RF TX Power (8–20 dBm) & Power Save toggle.
- [x] Hybrid Local DNS AdBlocker (`components/dns_adblock`): UDP:53 proxy, 67 built-in rules, custom blocklist/allowlist, 64-entry PSRAM DNS cache, 15,000-domain PSRAM sync with SPIFFS persistence (`/storage/adblock.bin`), 40-entry query log & top 12 domains.
- [x] Official `espressif/mdns` (`http://wifilab.local/`) & local DNS resolution (`wifilab.lan`, `repeater.local`, `esp32.local`).
- [x] Internal chip temperature sensor, SNTP (UTC+7), NTP night sleep schedule & daily auto-reboot.
- [x] Diagnostics upgrades: Speed Test (2 MB cap), Wake-on-LAN (UDP:9), Internet latency history SVG chart (60 samples), JSON diagnostic report export.
- [x] Non-secret JSON config backup & restore.
- [x] Web UI v9 redesign: dark glass/slate theme, inline SVG icons, Hero Topology Strip, segmented sub-tabs, 100% offline ISO 18004 SVG Wi-Fi QR generator.
- [ ] Full physical hardware test sign-off for post-MVP matrix (T18–T25 in `TEST_REPORT.md`).
