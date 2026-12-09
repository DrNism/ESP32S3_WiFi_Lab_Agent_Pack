# 01 — Product Requirements

## 1. Product vision

Phát triển **ESP32-S3 WiFi Lab**: thiết bị Wi-Fi đa chức năng (Wi-Fi NAT Repeater, bộ lọc quảng cáo DNS cục bộ kiểu Mini Pi-hole và công cụ phân tích/chẩn đoán mạng), không cần màn hình hoặc module ngoại vi. Toàn bộ tính năng được thao tác và quản lý qua website do ESP32-S3 host trực tiếp.

Người dùng:
1. Kết nối điện thoại/laptop vào SoftAP quản trị của ESP32.
2. Mở trình duyệt và truy cập trang quản trị (`http://192.168.50.1/`, `http://wifilab.local/`, hoặc `http://wifilab.lan/`).
3. Cấu hình Wi-Fi upstream, mạng dự phòng, SSID/password phát lại, lọc quảng cáo DNS, chuyển tiếp cổng, kiểm soát MAC, lịch trình, xem trạng thái và thống kê.
4. Không cần cài ứng dụng riêng.

## 2. Hardware baseline

- MCU: ESP32-S3 N16R8.
- Flash: 16 MB (xác minh thực tế qua `esptool.py` và runtime: GD `c8/4018`, QIO 80 MHz).
- PSRAM: 8 MB Octal PSRAM (xác minh runtime `SPI SRAM memory test OK`).
- Wi-Fi: 2.4 GHz 802.11 b/g/n.
- Cảm biến nhiệt độ chip nội bộ ESP32-S3 (`driver/temperature_sensor.h`).
- Bluetooth LE có trên chip nhưng không thuộc phạm vi repeater hiện tại.
- Không có TFT, SD card, Ethernet, RF transceiver hoặc NFC module trong baseline.
- Không giả định có nút bấm hoặc LED ngoài; chỉ dùng GPIO onboard nếu board pinout xác minh được.

## 3. Product principles

- Website là control plane duy nhất.
- Firmware phải hoạt động headless sau khi boot.
- Cấu hình được lưu bền vững trong NVS (versioned schema); danh sách lọc quảng cáo đồng bộ lưu bền vững trong SPIFFS (`/storage/adblock.bin`).
- UI phản ánh trạng thái thực từ firmware; không dùng dữ liệu giả.
- Máy trạng thái rõ ràng từ `UNPROVISIONED` đến `REPEATER_ONLINE`, `UPSTREAM_DEGRADED`, `RECONNECTING`, `CONFIG_ROLLBACK`, `ERROR_RECOVERY`.
- Có thể khôi phục quyền truy cập quản trị nếu upstream Wi-Fi không khả dụng.
- Không để mất quyền quản trị khi người dùng thay đổi cấu hình Wi-Fi.

## 4. Functional requirements

### FR-01 — First boot / provisioning
- Khi chưa có cấu hình, ESP32 phát SoftAP cấu hình mặc định (`ESP32S3-WiFiLab-XXXX`, mật khẩu onboarding `WiFiLab1234` công bố trong `README.md`).
- Website có wizard thiết lập lần đầu.
- Người dùng đặt mật khẩu quản trị website (12–64 ký tự) và cấu hình SSID/password AP.
- Không có mật khẩu quản trị cứng trong mã nguồn.

### FR-02 — Wi-Fi upstream & failover
- Quét Wi-Fi 2.4 GHz theo yêu cầu từ website.
- Trả về SSID, BSSID, channel, RSSI, auth mode; không lưu password trong kết quả scan.
- Cho phép chọn mạng và nhập password; hỗ trợ SSID ẩn bằng cách nhập thủ công.
- Hỗ trợ tối đa **3 mạng Wi-Fi dự phòng (Backup Profiles)** tự động xoay vòng khi kết nối chính thất bại liên tiếp.
- Kết nối thử giao dịch (timeout 18s) trước khi commit cấu hình mới.
- Hiển thị trạng thái, RSSI, channel, IP, gateway, DNS.
- Tự reconnect theo exponential backoff (`2s–30s`) + jitter sau khi mất kết nối.
- Khi đổi upstream thất bại, rollback về cấu hình hoạt động trước đó và giữ AP quản trị.

### FR-03 — Repeater AP & RF tuning
- Cho phép cấu hình SSID, password (WPA2-PSK 8–63 ký tự), max clients (`1–8`, mặc định `4`).
- AP và STA dùng chung radio/channel. Khi STA liên kết upstream, AP tự bám theo channel thực tế của STA; UI giải thích rõ.
- Nút bật/tắt nhanh chế độ Repeater/NAPT từ website nhưng vẫn giữ SoftAP quản trị luôn truy cập được.
- Điều chỉnh công suất phát RF TX Power (`8–20 dBm`) và tùy chọn tắt Wi-Fi Power Save (`WIFI_PS_NONE`).
- Tạo mã QR Wi-Fi (chuẩn ISO 18004 SVG) 100% offline trên trình duyệt để chia sẻ kết nối SoftAP.

### FR-04 — NAT router & Pro Networking
- IPv4 NAT/NAPT từ SoftAP subnet ra upstream STA (`esp_netif_napt_enable`).
- DHCP server cấp IP cho client AP; DHCP client trên STA nhận IP từ router upstream.
- Tự động kiểm tra và tránh trùng lặp subnet giữa LAN và WAN bằng danh sách fallback RFC1918 (`192.168.50.1/24`, `192.168.60.1/24`, `10.77.50.1/24`, `172.24.50.1/24`).
- Hỗ trợ Custom Upstream DNS (Auto/ISP, Cloudflare, Google, AdGuard hoặc IP tùy chọn).
- Hỗ trợ chuyển tiếp cổng **IPv4 NAPT Port Forwarding** (tối đa 8 luật TCP/UDP).
- Hỗ trợ mDNS chính thức (`wifilab.local`) và phân giải tên miền cục bộ (`wifilab.lan`, `repeater.local`, `esp32.local`).

### FR-05 — Client management & MAC ACL
- Hiển thị số client đang kết nối, MAC, AID, IP DHCP (nếu có mapping thực tế) và thời gian kết nối.
- Kiểm soát truy cập theo địa chỉ MAC (**MAC ACL**): chế độ `disabled`, `blocklist`, `allowlist` (tối đa 8 MAC), cưỡng chế ngắt kết nối qua `esp_wifi_deauth_sta()`. Allowlist rỗng mặc định cho phép tất cả để tránh tự khóa.
- Lưu lịch sử thiết bị đã kết nối (tối đa 16 MAC: `first_seen_s`, `last_seen_s`, `join_count`) và gửi cảnh báo WebSocket khi xuất hiện thiết bị mới.

### FR-06 — Wi-Fi survey / analyzer
- Scan mạng 2.4 GHz theo yêu cầu (tối đa 32 AP).
- Hiển thị SSID, BSSID, RSSI, channel, auth mode, timestamp và thời lượng quét.
- Biểu đồ phân bố AP theo kênh 1–13 (SVG) kèm gợi ý kênh ít nhiễu nhất trong bộ kênh không chồng lấn (1 / 6 / 11).
- Biểu đồ lịch sử RSSI của mạng upstream (tối đa 60 mẫu, lấy mẫu mỗi 5 giây).
- Không cam kết monitor mode/raw frame capture.

### FR-07 — Network diagnostics
- Kiểm tra kết nối Internet định kỳ (mỗi 30 giây) và lưu **lịch sử độ trễ Internet** (60 mẫu) + tỉ lệ uptime.
- **ICMP Ping** (1–10 gói), **DNS Lookup**, **HTTP/HTTPS HEAD test** (timeout 1–10s).
- **Speed Test** tải HTTP/HTTPS (giới hạn tối đa 2 MB, báo tốc độ kbps/Mbps).
- **Wake-on-LAN (WoL)**: gửi Magic Packet 102 byte qua UDP cổng 9 tới broadcast và SoftAP subnet broadcast.
- **Xuất báo cáo chẩn đoán JSON** tổng hợp trạng thái, thông tin hệ thống, client và log.

### FR-08 — System, Scheduler, Backup & OTA
- Hiển thị uptime, heap free/minimum, PSRAM total/free, flash size, nhiệt độ chip nội bộ, firmware version, ESP-IDF version, phân vùng OTA đang chạy, lý do reboot và thời gian thực SNTP (UTC+7).
- Ring buffer log giới hạn 100 dòng.
- **Lịch trình tự động theo NTP (UTC+7)**: tắt/bật Repeater theo khung giờ ban đêm và tự khởi động lại hằng ngày.
- **Sao lưu & Khôi phục cấu hình JSON** (không bao gồm mật khẩu/bí mật).
- **Web OTA**: cập nhật firmware `.bin` qua trình duyệt với thanh tiến trình, tùy chọn xác thực `X-Expected-SHA256` và tự động rollback bootloader (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`).
- Factory reset yêu cầu xác thực và cụm xác nhận `RESET-WIFILAB`.

### FR-09 — Hybrid Local DNS AdBlocker (Mini Pi-hole)
- Chạy DNS Proxy cục bộ trên UDP:53; khi bật, DHCP SoftAP cấp LAN IP của ESP32 làm DNS server cho client.
- Lọc đa tầng theo thứ tự ưu tiên: Custom Whitelist (12) → Custom Blocklist (16) → Danh sách đồng bộ PSRAM/SPIFFS (tối đa 15.000 tên miền, tìm kiếm nhị phân $O(\log N)$) → 67 tên miền tích hợp sẵn (quốc tế + Việt Nam) → Upstream DNS (mặc định Hybrid AdGuard `94.140.14.14` hoặc Custom/ISP DNS).
- Cache DNS 64 mục trong PSRAM (TTL 120s).
- Lưu danh sách đồng bộ bền vững trong SPIFFS (`/storage/adblock.bin`) và tự nạp vào PSRAM khi khởi động.
- Cung cấp thống kê thời gian thực: tổng truy vấn, số bị chặn, cache hits, Top 12 tên miền, 40 nhật ký truy vấn gần nhất và 20 tên miền bị chặn gần nhất.

## 5. Non-functional requirements

- Responsive từ màn hình điện thoại 360px trở lên.
- Website phục vụ 100% từ ESP32; không phụ thuộc CDN hoặc Internet.
- API phản hồi nhanh; scan, áp dụng cấu hình, ping/DNS/HTTP/speedtest và đồng bộ danh sách AdBlock đều chạy bất đồng bộ (trả `202 Accepted` + `job_id`).
- Không block event loop hoặc HTTP server task bằng tác vụ mạng dài.
- Cấu hình nhạy cảm không xuất hiện trong GET response hoặc log.
- Watchdog (Task WDT 10s) và cơ chế rollback cấu hình/OTA đầy đủ.
- Giới hạn chặt kích thước request body (`4096 B` cho JSON API), số client WebSocket (`3`), số client SoftAP (`1–8`) và các ring buffer để tránh cạn RAM.

## 6. MVP definition

MVP được xem là đạt khi:
1. Người dùng mở website trên ESP32.
2. Quét và chọn Wi-Fi upstream.
3. Nhập password và kết nối thành công.
4. Đặt SSID/password SoftAP riêng.
5. Một client kết nối SoftAP và nhận IP/gateway/DNS.
6. Client truy cập Internet qua IPv4 NAT.
7. Website hiển thị STA/AP/NAT/client status.
8. Mất upstream rồi có lại thì tự reconnect và client có thể truy cập Internet trở lại.
