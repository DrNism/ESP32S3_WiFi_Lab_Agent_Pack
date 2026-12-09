# 07 — Build, Test and Deploy

## 1. Environment

- **OS**: Windows 10/11 x64.
- **ESP-IDF**: `v5.4.5` (`E:\esp\esp-idf`, tools tại `E:\esp\tools`), Python 3.12 (`idf5.4_py3.12_env`).
- **Build system**: CMake + Ninja đi kèm ESP-IDF; managed component `espressif/mdns ^1.4.2` (khai báo trong `main/idf_component.yml`).
- **Hardware**: Board ESP32-S3 N16R8 (16 MB QIO Flash, 8 MB Octal PSRAM, Native USB Serial/JTAG `COM5`).

## 2. Build & Flash workflow (PowerShell)

```powershell
# Kích hoạt ESP-IDF v5.4.5
$env:IDF_TOOLS_PATH = "E:\esp\tools"
$env:IDF_PATH = "E:\esp\esp-idf"
. E:\esp\esp-idf\export.ps1

idf.py --version
idf.py set-target esp32s3
idf.py build

# Nạp qua USB (thay COMx bằng cổng thực tế trong Device Manager)
idf.py -p COMx flash monitor
```

Ngoài nạp qua USB, sau lần nạp đầu tiên có thể cập nhật firmware `.bin` trực tiếp qua **Hệ thống → Cập nhật OTA** trên Web UI (`POST /api/v1/system/ota`).

## 3. Compile-time & Partition checks

- Target là `esp32s3`; Flash `16 MB` QIO 80 MHz; Octal PSRAM `8 MB` 80 MHz bật (`CONFIG_SPIRAM_MODE_OCT=y`).
- Partition table `partitions.csv`: `nvs` (24 KB), `otadata` (8 KB), `phy_init` (4 KB), `ota_0` (3 MB), `ota_1` (3 MB), `storage` SPIFFS (1 MB).
- Bật NAPT & Port Forwarding: `CONFIG_LWIP_L2_TO_L3_COPY=y`, `CONFIG_LWIP_IP_FORWARD=y`, `CONFIG_LWIP_IPV4_NAPT=y`, `CONFIG_LWIP_IPV4_NAPT_PORTMAP=y`.
- Bật WebSocket & OTA rollback: `CONFIG_HTTPD_WS_SUPPORT=y`, `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`.
- Không có secrets trong repository; web assets (`web/index.html`, `web/app.css`, `web/app.js`) được nhúng trực tiếp không CDN.

## 4. Functional test matrix

### Core Repeater & MVP (T01–T17)

| ID | Test | Expected result |
|---|---|---|
| T01 | Clean first boot | Setup AP (`ESP32S3-WiFiLab-XXXX`) and web UI available |
| T02 | Admin setup/login | Session + CSRF works; password never returned |
| T03 | Wi-Fi scan | SSID/BSSID/RSSI/channel/security shown |
| T04 | Connect upstream | STA obtains IPv4 |
| T05 | Configure AP | Custom SSID/password accepted |
| T06 | AP client DHCP | Client gets LAN IP/gateway/DNS |
| T07 | NAT reachability | Client reaches upstream gateway |
| T08 | DNS | Client resolves domain |
| T09 | Internet | Client reaches HTTPS endpoint |
| T10 | Upstream outage | AP and web management remain available |
| T11 | Upstream recovery | STA reconnects; NAT restored |
| T12 | Subnet overlap | Firmware detects and switches to non-overlapping RFC1918 subnet |
| T13 | Invalid password | Clear error + transactional rollback; management AP stays up |
| T14 | Multiple clients | Client list reflects driver state |
| T15 | Resource soak | No uncontrolled heap loss or watchdog reset |
| T16 | Reboot persistence | Valid config restored from NVS after reboot |
| T17 | Factory reset | `RESET-WIFILAB` returns device to setup mode |

### Post-MVP Features (T18–T25)

| ID | Test | Expected result |
|---|---|---|
| T18 | Local DNS AdBlocker & SPIFFS sync | Blocks ad domains (`0.0.0.0`/`NXDOMAIN`), syncs up to 15k domains to PSRAM & `/storage/adblock.bin`, reloads after reboot, logs queries & top domains |
| T19 | mDNS & Local Hostnames | Web UI reachable via `http://wifilab.local/` and `http://wifilab.lan/` |
| T20 | Repeater Toggle & Backup Profiles | Toggle disables/enables NAPT keeping AP alive; failover cycles through 3 backup profiles after 3 failures |
| T21 | MAC ACL & Client History Alerts | Blocklist/Allowlist deauths unauthorized MACs; new MAC triggers WS alert & history entry |
| T22 | Pro Networking (DNS / Portmap / TX) | Custom DNS, up to 8 TCP/UDP NAPT port forwards, TX power (8–20 dBm) persist and apply |
| T23 | Diagnostics (SpeedTest / WoL / Latency) | SpeedTest (2 MB cap), WoL Magic Packet UDP:9, 60-sample latency chart & JSON report export work |
| T24 | NTP Scheduler & Config Backup/Restore | Night sleep & daily reboot trigger on UTC+7 SNTP; JSON backup contains no secrets and restores cleanly |
| T25 | Web OTA & Offline Wi-Fi QR | `.bin` upload validates optional SHA-256, boots new OTA slot, cancels rollback; QR SVG scans cleanly offline |

## 5. Performance tests

Đo đạc thực tế, không tự suy diễn:
- RSSI upstream và lịch sử RSSI.
- Thông lượng TCP/HTTP (Speed Test) & độ trễ ping/Internet.
- Internal Heap free/minimum và PSRAM free khi tải đồng thời Web UI + AdBlocker 15k + nhiều client.
- Nhiệt độ chip nội bộ ESP32-S3 (`chip_temp_c`).
- Thời gian reconnect khi mất nguồn upstream.

## 6. Deliverables

- Toàn bộ mã nguồn ESP-IDF (`main/`, `components/`, `web/`).
- `README.md` tiếng Việt.
- `IMPLEMENTATION_STATUS.md`, `BUILD_REPORT.md`, `TEST_REPORT.md`.
- `sdkconfig.defaults`, `partitions.csv`, `main/idf_component.yml`, `dependencies.lock`.
- Firmware binary `build/esp32s3_wifi_lab.bin` sau khi build thành công (không chứa mật khẩu cá nhân).
