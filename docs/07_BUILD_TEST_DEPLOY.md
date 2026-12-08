# 07 — Build, Test and Deploy

## 1. Environment

- Windows 10/11.
- Espressif ESP-IDF 5.x installed using official Espressif installer or supported setup.
- CMake and Ninja supplied by ESP-IDF environment.
- USB data cable.
- ESP32-S3 N16R8 board.

Agent must record exact ESP-IDF version and target configuration.

## 2. Build workflow

```powershell
idf.py --version
idf.py set-target esp32s3
idf.py reconfigure
idf.py build
```

Do not assume COM port. Find it in Device Manager or `idf.py -p PORT flash`.

Flash:
```powershell
idf.py -p COMx flash monitor
```

If board uses native USB CDC, verify USB CDC console configuration. If it uses USB-UART bridge, install correct driver. Board pinout and USB routing vary; do not assume all N16R8 boards are identical.

## 3. Compile-time checks

- Target is `esp32s3`.
- Flash size configured to 16 MB only after verifying actual module.
- PSRAM enabled and detected at runtime.
- NAPT and IP forwarding options exist and are enabled in this ESP-IDF version.
- No unsupported APIs or implicit declarations.
- No secrets in repository.
- Web assets embedded and served locally.

## 4. Functional test matrix

| ID | Test | Expected result |
|---|---|---|
| T01 | Clean first boot | Setup AP and web UI available |
| T02 | Admin setup/login | Session works; password never returned |
| T03 | Wi-Fi scan | SSID/BSSID/RSSI/channel/security shown |
| T04 | Connect upstream | STA obtains IPv4 |
| T05 | Configure AP | Custom SSID/password accepted |
| T06 | AP client DHCP | Client gets LAN IP/gateway/DNS |
| T07 | NAT reachability | Client reaches upstream gateway |
| T08 | DNS | Client resolves domain |
| T09 | Internet | Client reaches HTTPS endpoint |
| T10 | Upstream outage | AP and web management remain available |
| T11 | Upstream recovery | STA reconnects; NAT restored |
| T12 | Subnet overlap | Firmware detects and prevents invalid NAT topology |
| T13 | Invalid password | Clear error; management AP remains available |
| T14 | Multiple clients | Client list reflects driver state |
| T15 | Resource soak | No uncontrolled heap loss or watchdog reset |
| T16 | Reboot persistence | Valid config restored after reboot |
| T17 | Factory reset | Device returns to setup mode |

## 5. Performance tests

Measure, do not invent:
- RSSI upstream.
- TCP throughput client-to-controlled-server.
- UDP throughput and loss on controlled test.
- Round-trip latency.
- Heap minimum/free during idle, scan, multiple clients and traffic.
- PSRAM free.
- CPU load if measurable.
- Reconnect duration.

Report limitations and test conditions (distance, channel, signal level, client device).

## 6. Deliverables

- Full source tree.
- `README.md` in Vietnamese.
- `BUILD_REPORT.md`.
- `TEST_REPORT.md`.
- Firmware binary only after successful build.
- `sdkconfig.defaults` and partition table.
- No user passwords in deliverables.
