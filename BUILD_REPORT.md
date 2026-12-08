# Build Report — ESP32-S3 WiFi Lab

## 1. Environment & Toolchain
- **OS**: Windows 10/11 x64
- **ESP-IDF Version**: `v5.4.5` (`E:\esp\esp-idf`)
- **Compiler**: `xtensa-esp32s3-elf-gcc` 14.2.0
- **Python**: 3.12.6 (`idf5.4_py3.12_env`)
- **Target**: `esp32s3`
- **Serial Port**: `COM5` (`USB\VID_303A&PID_1001`, Native USB Serial/JTAG)

## 2. Verified Hardware (`COM5`)
- **Chip**: `ESP32-S3 (QFN56) (revision v0.2)`, 2 cores, 40 MHz crystal
- **Flash**: `16 MB` (GD `c8/4018`, Quad 3.3V, QIO 80 MHz)
- **PSRAM**: `8 MB` Embedded Octal PSRAM (`AP_3v3`, 80 MHz) — runtime `SPI SRAM memory test OK`

## 3. Verified ESP-IDF v5.4.5 APIs & Kconfig Symbols
- `CONFIG_LWIP_L2_TO_L3_COPY=y`, `CONFIG_LWIP_IP_FORWARD=y`, `CONFIG_LWIP_IPV4_NAPT=y`, `CONFIG_LWIP_IPV4_NAPT_PORTMAP=y`
- `esp_netif_napt_enable()` / `esp_netif_napt_disable()` / `esp_netif_set_default_netif()`
- `esp_netif_dhcps_option()` (`OFFER_DNS`) / `esp_netif_set_dns_info()` / `esp_netif_dhcps_get_clients_by_mac()`
- `CONFIG_HTTPD_WS_SUPPORT=y`, `mbedtls_pkcs5_pbkdf2_hmac_ext()`, `esp_ping_new_session()`, `esp_http_client` + `esp_crt_bundle_attach`

## 4. Build History
| Phase | Status | Binary Size | App Partition Free (`ota_0` 3 MB) | Project Warnings | Hardware Verification (`COM5`) |
|---|---|---|---|---|---|
| Phase 0 (Baseline) | PASS | `187,136 B` (`0x2db00`) | 94% | 0 | Flashed & booted: 16 MB Flash, 8 MB PSRAM, NAPT Kconfig OK |
| Phase 1 (Network) | PASS | `798,272 B` | 74% | 0 | Flashed & booted: APSTA (`ESP32S3-WiFiLab-719D`), DHCP (`192.168.50.1`) OK |
| Phases 2–5 (Full) | PASS | `1,042,592 B` (`0xfe8a0`) | 67% | 0 | Flashed & booted: APSTA + DHCP + HTTP/WS server on port 80 OK |

## 5. Final Memory Footprint (`idf.py size`)
- **Total Image Size**: `1,042,476 bytes` (`build/esp32s3_wifi_lab.bin`: `1,042,592 bytes`)
- **Flash Code (`.text`)**: `722,098 bytes`
- **Flash Data (`.rodata` + `.appdesc`, includes embedded web UI)**: `201,428 bytes`
- **DIRAM Used**: `145,467 / 341,760 bytes` (**42.56%**, `196,293 bytes` internal RAM free)
- **PSRAM Available**: `8,388,608 bytes` (8 MB Octal PSRAM)

## 6. Build Artifacts
- Firmware binary: `build/esp32s3_wifi_lab.bin`
- Bootloader: `build/bootloader/bootloader.bin`
- Partition table: `build/partition_table/partition-table.bin`
- Configuration: `sdkconfig.defaults`, `partitions.csv`
