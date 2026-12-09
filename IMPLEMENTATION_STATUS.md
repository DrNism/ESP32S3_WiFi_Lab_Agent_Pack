# Implementation Status

Update this file after each phase or feature milestone.

## Environment
- ESP-IDF version: `v5.4.5` (`E:\esp\esp-idf`, tools at `E:\esp\tools`)
- Target: `esp32s3`
- Board variant: `ESP32-S3 (QFN56) rev v0.2`, Native USB Serial/JTAG (`COM5`, `VID_303A&PID_1001`), MAC `1c:29:04:3a:71:9c`
- Flash detected: `16 MB` (GD `c8/4018`, QIO 80 MHz, 3.3V) — verified via `esptool.py` and runtime
- PSRAM detected: `8 MB` (Embedded Octal PSRAM `AP_3v3`, 80 MHz) — verified at runtime (`SPI SRAM memory test OK`)
- Partition layout: `nvs` (24 KB), `otadata` (8 KB), `phy_init` (4 KB), `ota_0` (3 MB), `ota_1` (3 MB), `storage` SPIFFS (1 MB)
- Build status: PASS (`build/esp32s3_wifi_lab.bin` = `1,235,632 B`, ~61% of 3 MB `ota_0` free)

## Phase checklist
- [x] Phase 0 — baseline and compatibility
- [x] Phase 1 — NAT repeater foundation *(VERIFIED END-TO-END: real phone connected to SoftAP `ESP32S3-Repeater` received DHCP + upstream DNS `116.97.90.124` and accessed Internet `tinhte.vn` via IPv4 NAPT)*
- [x] Phase 2 — hosted website *(VERIFIED on physical phone browser at `http://192.168.50.1/`)*
- [x] Phase 3 — web configuration and NVS *(VERIFIED: scanned 18 APs, configured upstream `QUANG CAO VAN QUAN` + custom SoftAP `ESP32S3-Repeater`, committed to NVS)*
- [x] Phase 4 — monitoring and diagnostics *(Dashboard live telemetry verified: RSSI, channel 10, WAN/LAN IP, DNS, client count, Heap 161.6 KB, PSRAM 8.00 MB, state `REPEATER_ONLINE`)*
- [x] Phase 5 — hardening *(PBKDF2-HMAC-SHA256, HttpOnly/SameSite cookie, CSRF, rate limit, AP-only access, factory reset confirmation, static security audit PASS)*
- [x] Phase 6 — post-MVP enhancements (v6–v9):
  - [x] Repeater enable/disable toggle, 3 backup Wi-Fi failover profiles, SoftAP MAC ACL (`disabled`/`blocklist`/`allowlist`)
  - [x] Custom upstream DNS, IPv4 NAPT port forwarding (up to 8 TCP/UDP rules), RF TX power (8–20 dBm) & power save toggle
  - [x] Internal chip temperature sensor, SNTP (UTC+7), NTP night sleep schedule & daily auto-reboot
  - [x] Diagnostics upgrades: Speed Test (2 MB cap), Wake-on-LAN (UDP:9), Internet latency history chart (60 samples), JSON report export
  - [x] Config JSON backup/restore (non-secret) & Web OTA upload with optional SHA-256 verification and bootloader auto-rollback
  - [x] Official `espressif/mdns` (`wifilab.local`) & local DNS hostnames (`wifilab.lan`, `repeater.local`, `esp32.local`)
  - [x] Hybrid Local DNS AdBlocker (UDP:53 proxy, 67 built-in rules, 15,000-domain PSRAM synced list with SPIFFS `/storage/adblock.bin` persistence, 64-entry PSRAM DNS cache, 40-entry query log, top 12 domains, 20 recent blocked)
  - [x] SoftAP client history (up to 16 MACs) & new-device WebSocket alerts
  - [x] Modern dark Web UI redesign (7 pages, Hero Topology Strip, segmented sub-tabs, inline SVG icons, 100% offline SVG Wi-Fi QR generator)

## Verified on physical hardware (`COM5` + real smartphone)
- [x] AP visible (`ESP32S3-WiFiLab-719D` on first boot, then `ESP32S3-Repeater` after web config)
- [x] Web UI reachable (`http://192.168.50.1/` on phone browser)
- [x] STA connects upstream (`QUANG CAO VAN QUAN`, Ch 10, IP `192.168.1.223`, GW `192.168.1.1`)
- [x] AP client receives DHCP lease (`192.168.50.100`, GW `192.168.50.1`, DNS `116.97.90.124`)
- [x] NAT reaches upstream gateway (`NAPT active`, state `REPEATER_ONLINE`)
- [x] DNS works (resolved external domain `tinhte.vn` from phone via SoftAP)
- [x] HTTPS Internet access works (`tinhte.vn` loaded successfully on phone connected to `ESP32S3-Repeater`)
- [ ] Upstream recovery works *(implemented with bounded exponential backoff + jitter + 3 backup failover profiles; physical router-unplug test not yet logged)*
- [ ] Post-MVP v6–v9 features full hardware sign-off *(compiled cleanly in `build/esp32s3_wifi_lab.bin`; see `TEST_REPORT.md` for per-feature verification status)*

## Known issues / blockers
- None blocking. Remaining optional stress/fault-injection tests (T10–T13, T15, T17) and full hardware sign-off for post-MVP features (T18–T25) are tracked in `TEST_REPORT.md`.
