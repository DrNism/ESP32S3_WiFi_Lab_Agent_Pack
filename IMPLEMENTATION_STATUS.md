# Implementation Status

Update this file after each phase.

## Environment
- ESP-IDF version: `v5.4.5` (`E:\esp\esp-idf`, tools at `E:\esp\tools`)
- Target: `esp32s3`
- Board variant: `ESP32-S3 (QFN56) rev v0.2`, Native USB Serial/JTAG (`COM5`, `VID_303A&PID_1001`), MAC `1c:29:04:3a:71:9c`
- Flash detected: `16 MB` (GD `c8/4018`, QIO 80 MHz, 3.3V) — verified via `esptool.py` and runtime
- PSRAM detected: `8 MB` (Embedded Octal PSRAM `AP_3v3`, 80 MHz) — verified at runtime (`SPI SRAM memory test OK`)
- Build status: PASS (`esp32s3_wifi_lab.bin`, 67% of 3 MB `ota_0` free, 0 project warnings, flashed & verified on `COM5`)

## Phase checklist
- [x] Phase 0 — baseline and compatibility
- [x] Phase 1 — NAT repeater foundation *(VERIFIED END-TO-END: real phone connected to SoftAP `ESP32S3-Repeater` received DHCP + upstream DNS `116.97.90.124` and accessed Internet `tinhte.vn` via IPv4 NAPT)*
- [x] Phase 2 — hosted website *(VERIFIED on physical phone browser at `http://192.168.50.1/`)*
- [x] Phase 3 — web configuration and NVS *(VERIFIED: scanned 18 APs, configured upstream `QUANG CAO VAN QUAN` + custom SoftAP `ESP32S3-Repeater`, committed to NVS)*
- [x] Phase 4 — monitoring and diagnostics *(Dashboard live telemetry verified: RSSI, channel 10, WAN/LAN IP, DNS, client count, Heap 161.6 KB, PSRAM 8.00 MB, state `REPEATER_ONLINE`)*
- [x] Phase 5 — hardening *(PBKDF2-HMAC-SHA256, HttpOnly/SameSite cookie, CSRF, rate limit, AP-only access, factory reset confirmation, static security audit PASS)*

## Verified on physical hardware (`COM5` + real smartphone)
- [x] AP visible (`ESP32S3-WiFiLab-719D` on first boot, then `ESP32S3-Repeater` after web config)
- [x] Web UI reachable (`http://192.168.50.1/` on phone browser)
- [x] STA connects upstream (`QUANG CAO VAN QUAN`, Ch 10, IP `192.168.1.223`, GW `192.168.1.1`)
- [x] AP client receives DHCP lease (`192.168.50.100`, GW `192.168.50.1`, DNS `116.97.90.124`)
- [x] NAT reaches upstream gateway (`NAPT active`, state `REPEATER_ONLINE`)
- [x] DNS works (resolved external domain `tinhte.vn` from phone via SoftAP)
- [x] HTTPS Internet access works (`tinhte.vn` loaded successfully on phone connected to `ESP32S3-Repeater`)
- [ ] Upstream recovery works *(implemented with bounded exponential backoff + jitter; physical router-unplug test not yet run)*

## Known issues / blockers
- None blocking MVP. Remaining optional stress/fault-injection tests (upstream unplug recovery T10–T11, subnet overlap T12, soak test T15, factory reset T17) are documented in `TEST_REPORT.md`.
