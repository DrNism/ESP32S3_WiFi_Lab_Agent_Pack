# Build Report — ESP32-S3 WiFi Lab

## 1. Environment & Toolchain
- **OS**: Windows 10/11 x64
- **ESP-IDF Version**: `v5.4.5` (`E:\esp\esp-idf`)
- **Compiler**: `xtensa-esp32s3-elf-gcc` 14.2.0
- **Python**: 3.12.6 (`idf5.4_py3.12_env`)
- **Target**: `esp32s3`
- **Serial Port**: `COM5` (`USB\VID_303A&PID_1001`, Native USB Serial/JTAG)
- **Managed Components**: `espressif/mdns` (`^1.4.2` in `main/idf_component.yml`)

## 2. Verified Hardware (`COM5`)
- **Chip**: `ESP32-S3 (QFN56) (revision v0.2)`, 2 cores, 40 MHz crystal
- **Flash**: `16 MB` (GD `c8/4018`, Quad 3.3V, QIO 80 MHz)
- **PSRAM**: `8 MB` Embedded Octal PSRAM (`AP_3v3`, 80 MHz) — runtime `SPI SRAM memory test OK`

## 3. Verified ESP-IDF v5.4.5 APIs & Kconfig Symbols
- **Networking / NAPT / Port Forwarding**:
  - `CONFIG_LWIP_L2_TO_L3_COPY=y`, `CONFIG_LWIP_IP_FORWARD=y`, `CONFIG_LWIP_IPV4_NAPT=y`, `CONFIG_LWIP_IPV4_NAPT_PORTMAP=y`, `CONFIG_LWIP_MAX_SOCKETS=24`
  - `esp_netif_napt_enable()` / `esp_netif_napt_disable()` / `esp_netif_set_default_netif()`
  - `esp_netif_dhcps_option()` (`OFFER_DNS`) / `esp_netif_set_dns_info()` / `esp_netif_dhcps_get_clients_by_mac()`
  - `ip_portmap_add()` / `ip_portmap_remove()` (lwIP NAPT port mapping under `LOCK_TCPIP_CORE()`)
- **HTTP / WebSocket / Security / Diagnostics**:
  - `CONFIG_HTTPD_WS_SUPPORT=y`, `CONFIG_HTTPD_MAX_REQ_HDR_LEN=4096`, `CONFIG_HTTPD_MAX_URI_LEN=512`
  - `mbedtls_pkcs5_pbkdf2_hmac_ext()`, `mbedtls_sha256_*()`
  - `esp_ping_new_session()`, `esp_http_client` + `esp_crt_bundle_attach`, `esp_sntp`
- **OTA, Storage, mDNS & Hardware**:
  - `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`, `esp_ota_begin()` / `esp_ota_write()` / `esp_ota_end()` / `esp_ota_set_boot_partition()` / `esp_ota_mark_app_valid_cancel_rollback()`
  - `esp_vfs_spiffs_register()` (partition `storage` at `/storage` for `/storage/adblock.bin`)
  - `mdns_init()`, `mdns_hostname_set("wifilab")`, `mdns_service_add(..., "_http", "_tcp", 80, ...)`
  - `driver/temperature_sensor.h` (internal ESP32-S3 chip temperature sensor, 10–80°C)

## 4. Partition Table (`partitions.csv`, 16 MB Flash)
| Name | Type | SubType | Offset | Size | Purpose |
|---|---|---|---|---|---|
| `nvs` | `data` | `nvs` | `0x9000` | `24 KB` | Versioned app config (`app_cfg_v1`, schema v6) |
| `otadata` | `data` | `ota` | `0xf000` | `8 KB` | OTA boot selection & rollback state |
| `phy_init` | `data` | `phy` | `0x11000` | `4 KB` | RF PHY calibration data |
| `ota_0` | `app` | `ota_0` | `0x20000` | `3 MB` | Firmware slot A |
| `ota_1` | `app` | `ota_1` | `0x320000` | `3 MB` | Firmware slot B |
| `storage` | `data` | `spiffs` | `0x620000` | `1 MB` | Persistent AdBlock blocklist (`/storage/adblock.bin`) |

## 5. Build History
| Milestone | Status | Binary Size | App Partition Free (`ota_0` 3 MB) | Project Warnings | Hardware Verification (`COM5`) |
|---|---|---|---|---|---|
| Phase 0 (Baseline) | PASS | `187,136 B` (`0x2db00`) | 94% | 0 | Flashed & booted: 16 MB Flash, 8 MB PSRAM, NAPT Kconfig OK |
| Phase 1 (Network) | PASS | `798,272 B` | 74% | 0 | Flashed & booted: APSTA (`ESP32S3-WiFiLab-719D`), DHCP (`192.168.50.1`) OK |
| Phases 2–5 (MVP) | PASS | `1,042,592 B` (`0xfe8a0`) | 67% | 0 | Flashed & booted: APSTA + DHCP + HTTP/WS server + NAT Internet OK |
| Phase 6 (v9 Full) | PASS | `1,235,632 B` (`0x12da90`) | ~61% (`1,910,096 B` free) | 0 | Built cleanly with AdBlock PSRAM/SPIFFS, mDNS, OTA, Port Forwarding, UI v9 |

## 6. Memory Footprint Notes
- **Latest Firmware Binary (`build/esp32s3_wifi_lab.bin`)**: `1,235,632 bytes` (`39.28%` of 3 MB `ota_0` partition).
- **MVP Baseline (`idf.py size` at Phases 2–5)**: Flash Code `722,098 B`, Flash Data `201,428 B`, DIRAM Used `145,467 / 341,760 B` (42.56%).
- **PSRAM Available**: `8,388,608 bytes` (8 MB Octal PSRAM — used for up to 15,000 synced AdBlock domains and 64-entry DNS cache).
- **SPIFFS Storage**: `1,048,576 bytes` (1 MB `storage` partition — persists `/storage/adblock.bin`).

## 7. Build Artifacts
- Firmware binary: `build/esp32s3_wifi_lab.bin`
- Bootloader: `build/bootloader/bootloader.bin`
- Partition table: `build/partition_table/partition-table.bin`
- Configuration: `sdkconfig.defaults`, `partitions.csv`, `main/idf_component.yml`, `dependencies.lock`
