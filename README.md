# ESP32-S3 WiFi Lab

Firmware cho **ESP32-S3 N16R8** (16 MB Flash, 8 MB Octal PSRAM) hoạt động như một **Wi-Fi NAT Repeater, Bộ lọc quảng cáo DNS cục bộ (Mini Pi-hole) & Bộ công cụ phân tích/chẩn đoán mạng**, trong đó **100% cấu hình, thao tác và giám sát đều thực hiện trực tiếp qua website được host trên ESP32-S3** — không cần màn hình, không cần app riêng, không phụ thuộc CDN/Internet để tải giao diện.

## 1. Kiến trúc & Tính năng chính

### Mạng & Wi-Fi Repeater (APSTA + IPv4 NAPT)
- **Wi-Fi APSTA + IPv4 NAPT**:
  - STA kết nối router Wi-Fi upstream (DHCP client), hỗ trợ tối đa **3 mạng Wi-Fi dự phòng (Backup Failover Profiles)** tự động xoay vòng sau mỗi 3 lần kết nối thất bại.
  - SoftAP phát mạng LAN riêng (mặc định `192.168.50.1/24`, DHCP pool `192.168.50.100–192.168.50.180`, hỗ trợ 1–8 client, mặc định 4).
  - Tự động phát hiện và tránh trùng lặp subnet với router upstream (tự chuyển sang dải RFC1918 không trùng: `192.168.50.1/24`, `192.168.60.1/24`, `10.77.50.1/24`, `172.24.50.1/24`).
  - Nút bật/tắt nhanh chế độ Repeater/NAPT mà vẫn giữ SoftAP quản trị hoạt động.
  - Tự reconnect theo exponential backoff (`2s → 30s`) + jitter; áp dụng cấu hình giao dịch (timeout 18 giây) và tự động rollback về cấu hình cũ nếu kết nối upstream thất bại.
  - **Lưu ý radio**: ESP32-S3 dùng 1 radio 2.4 GHz duy nhất; kênh SoftAP tự động bám theo kênh router upstream khi STA kết nối.
- **Chuyên sâu (Pro Networking)**:
  - **Custom Upstream DNS**: Tự động (ISP/AdGuard), Cloudflare (`1.1.1.1`), Google (`8.8.8.8`), AdGuard (`94.140.14.14`) hoặc IP tùy chọn.
  - **IPv4 NAPT Port Forwarding**: Chuyển tiếp cổng TCP/UDP vào thiết bị trong mạng SoftAP (tối đa **8 luật**).
  - **Điều chỉnh RF**: Công suất phát TX Power (`8–20 dBm`, mặc định `19 dBm`) và tùy chọn tắt Wi-Fi Power Save (`WIFI_PS_NONE`) để giảm độ trễ.
  - **mDNS & Tên miền cục bộ**: Hỗ trợ mDNS chính thức (`espressif/mdns`) và phân giải cục bộ cho `http://wifilab.local/`, `http://wifilab.lan/`, `http://repeater.local/`, `http://esp32.local/` (bên cạnh IP trực tiếp `http://192.168.50.1/`).

### Lọc quảng cáo DNS cục bộ (Hybrid Mini Pi-hole)
- **UDP:53 DNS Proxy** chạy trực tiếp trên ESP32-S3 (khi bật, DHCP SoftAP tự cấp LAN IP của ESP32 làm DNS cho client; khi tắt, cấp thẳng DNS upstream).
- **Lọc đa tầng**:
  1. Custom Whitelist (tối đa **12 tên miền**, ưu tiên cao nhất).
  2. Custom Blocklist (tối đa **16 tên miền**).
  3. **Danh sách đồng bộ mở rộng tối đa 15.000 tên miền** nạp trong **8 MB PSRAM** (tìm kiếm nhị phân $O(\log N)$) và **lưu bền vững vào phân vùng SPIFFS** (`/storage/adblock.bin`), tự động nạp lại sau khi khởi động lại. Hỗ trợ đồng bộ từ HaGeZi Light, StevenBlack Hosts, OISD Small hoặc URL HTTPS tùy chọn.
  4. **67 tên miền quảng cáo/tracker tích hợp sẵn** (quốc tế & mạng quảng cáo Việt Nam như `admicro.vn`, `adtima.vn`, `eclick.vn`...).
  5. Tùy chọn kết hợp **Hybrid AdGuard DNS** (`94.140.14.14`) ở tầng upstream.
- **DNS Cache trên PSRAM** (64 mục, TTL 120 giây) giúp tăng tốc phản hồi truy vấn lặp lại.
- **Thống kê thời gian thực**: Tổng truy vấn, số lượng & tỉ lệ chặn, cache hits, **Top 12 tên miền**, **40 nhật ký truy vấn gần nhất** (kèm IP client) và **20 tên miền bị chặn gần nhất**.

### Website quản trị tiếng Việt nhúng trực tiếp (`web/index.html`, `web/app.css`, `web/app.js`)
- Giao diện tối hiện đại (dark glass/slate), biểu tượng SVG nhúng, không CDN, responsive desktop sidebar (244px) & mobile bottom nav (`<=820px`), cập nhật realtime qua **WebSocket (`/api/v1/ws`)** + polling 5 giây.
- **7 phân hệ quản trị**:
  1. **Tổng quan (Dashboard)**: Dải Hero Topology (`Internet → Upstream → ESP32 NAT → SoftAP`), 4 thẻ KPI (WAN, SoftAP, NAT/Internet, Thiết bị/Heap/PSRAM/Nhiệt độ chip/TX Power), trạng thái máy trạng thái và địa chỉ truy cập cục bộ.
  2. **Cấu hình Repeater** *(4 tab con)*: Kết nối & Quét Wi-Fi 2.4 GHz; Mạng dự phòng (3 profile); Chuyên sâu DNS/RF/Port Forwarding; **Chia sẻ Wi-Fi bằng mã QR SVG tạo 100% offline** (chuẩn ISO 18004).
  3. **Thiết bị kết nối** *(3 tab con)*: Danh sách client đang nối (MAC, AID, IP DHCP, thời gian kết nối); **Kiểm soát MAC ACL** (`disabled`/`blocklist`/`allowlist`, tối đa 8 MAC); **Lịch sử thiết bị (tối đa 16 MAC) & cảnh báo thiết bị mới** qua WebSocket.
  4. **Lọc quảng cáo** *(3 tab con)*: Cấu hình & luật tùy chỉnh; Đồng bộ danh sách 15k lên PSRAM/SPIFFS; Nhật ký truy vấn & Top tên miền.
  5. **Phân tích Wi-Fi**: Biểu đồ phân bố kênh 1–13 (SVG) kèm gợi ý kênh sạch nhất (1/6/11), biểu đồ lịch sử RSSI upstream (60 mẫu) và bảng AP xung quanh.
  6. **Chẩn đoán mạng**: Biểu đồ lịch sử độ trễ Internet & tỉ lệ uptime (60 mẫu mỗi 30 giây), **ICMP Ping**, **DNS Lookup**, **HTTP/HTTPS Test**, **Speed Test** (tối đa 2 MB), **Wake-on-LAN (UDP:9)** và **Xuất báo cáo chẩn đoán JSON**.
  7. **Hệ thống** *(4 tab con)*: Thông số phần cứng (chip, Flash, PSRAM, Heap, nhiệt độ chip, phân vùng OTA đang chạy, giờ SNTP UTC+7) & Ring Buffer Log (100 dòng); **Lịch trình NTP** (tắt/bật repeater ban đêm & tự khởi động lại hằng ngày) + **Sao lưu/Khôi phục cấu hình JSON**; **Cập nhật Firmware Web OTA** (hỗ trợ kiểm tra `SHA-256` & auto-rollback); Đổi mật khẩu, khởi động lại và khôi phục cài đặt gốc (`RESET-WIFILAB`).

### Bảo mật
- Bắt buộc thiết lập mật khẩu quản trị lần đầu (12–64 ký tự), băm **PBKDF2-HMAC-SHA256** (10.000 vòng + 16-byte salt), so sánh constant-time.
- Session cookie `HttpOnly; SameSite=Strict` (tối đa 4 phiên, TTL trượt 30 phút), bảo vệ **CSRF** (`X-CSRF-Token`) trên toàn bộ API thay đổi trạng thái.
- Giới hạn tốc độ đăng nhập (khóa tạm 60 giây sau 5 lần sai).
- Chặn truy cập quản trị từ phía WAN — chỉ chấp nhận truy cập từ dải mạng SoftAP LAN.

## 2. Hướng dẫn sử dụng lần đầu (Onboarding)

1. Cấp nguồn cho ESP32-S3 N16R8 đã nạp firmware.
2. Trên điện thoại hoặc laptop, kết nối vào mạng Wi-Fi SoftAP mặc định:
   - **SSID**: `ESP32S3-WiFiLab-XXXX` (4 ký tự cuối theo MAC SoftAP, ví dụ `ESP32S3-WiFiLab-719D`).
   - **Mật khẩu onboarding mặc định**: `WiFiLab1234` *(hãy đổi mật khẩu SoftAP ngay sau khi đăng nhập)*.
3. Mở trình duyệt và truy cập trực tiếp: **`http://192.168.50.1/`** (hoặc **`http://wifilab.local/`**, **`http://wifilab.lan/`**).
4. Tạo **mật khẩu quản trị website** (tối thiểu 12 ký tự).
5. Vào mục **Cấu hình Repeater** → nhấn **Quét Wi-Fi 2.4 GHz** → chọn mạng Wi-Fi nguồn → nhập mật khẩu → đặt tên/mật khẩu SoftAP mong muốn → nhấn **Kiểm thử & Áp dụng**.
6. Kiểm tra trạng thái **NAT: Hoạt động** trên Dashboard và truy cập một trang HTTPS bất kỳ từ điện thoại/laptop đang nối vào SoftAP để xác nhận Internet qua NAT.

> **Cảnh báo bảo mật**: Giao diện chạy trên HTTP cục bộ qua SoftAP (không mã hóa đầu cuối trên tầng HTTP). Chỉ truy cập từ thiết bị tin cậy trên SoftAP riêng của bạn.

## 3. Hướng dẫn Build & Flash (Windows PowerShell + ESP-IDF v5.4.5)

```powershell
# Kích hoạt môi trường ESP-IDF v5.4.5 (Python 3.12)
$env:IDF_TOOLS_PATH = "E:\esp\tools"
$env:IDF_PATH = "E:\esp\esp-idf"
$env:PATH = "C:\Users\nguye\AppData\Local\Programs\Python\Python312;C:\Users\nguye\AppData\Local\Programs\Python\Python312\Scripts;" + $env:PATH
. E:\esp\esp-idf\export.ps1

# Thiết lập target (chỉ cần chạy lần đầu)
idf.py set-target esp32s3

# Build firmware
idf.py build

# Nạp firmware (thay COM5 bằng cổng thực tế của board)
idf.py -p COM5 flash monitor
```

## 4. Cấu trúc dự án

- `main/` — Điểm khởi chạy `app_main.c` và `idf_component.yml` (`espressif/mdns`)
- `components/config_store/` — Lưu cấu hình versioned NVS (schema v6, tự động migrate từ v3–v5), kiểm tra hợp lệ & factory reset
- `components/system_monitor/` — Giám sát Heap/PSRAM/Flash, cảm biến nhiệt độ chip, SNTP (UTC+7) và ring buffer log (100 dòng)
- `components/app_core/` — Máy trạng thái (State Machine) và quản lý tác vụ bất đồng bộ (Job Manager, tối đa 10 job)
- `components/wifi_manager/` — APSTA, DHCP/DNS, tránh trùng subnet, NAPT, Port Forwarding, reconnect backoff & 3 backup profiles, rollback, scan, client tracker/history & MAC ACL, NTP scheduler, RF TX power
- `components/dns_adblock/` — UDP:53 DNS Proxy/AdBlocker, local hostnames, 67 luật tích hợp + đồng bộ 15k tên miền PSRAM/SPIFFS, DNS cache 64 mục, query log & top domains
- `components/auth_manager/` — PBKDF2-HMAC-SHA256, session, CSRF, rate limiting
- `components/diagnostics/` — Worker bất đồng bộ cho Ping, DNS, HTTP/HTTPS, Speed Test, Wake-on-LAN, kiểm tra Internet định kỳ & lịch sử latency
- `components/web_server/` — `esp_http_server` (51 route: REST API + WebSocket + Web OTA + asset nhúng + captive portal redirect + chặn truy cập từ WAN)
- `managed_components/espressif__mdns/` — Component mDNS chính thức của Espressif
- `web/` — Giao diện quản trị HTML/CSS/JS thuần (`index.html`, `app.css`, `app.js` — không CDN)
- `partitions.csv` — Bảng phân vùng 16 MB Flash (`nvs`, `otadata`, `phy_init`, `ota_0` 3 MB, `ota_1` 3 MB, `storage` SPIFFS 1 MB)
- `docs/` — Tài liệu đặc tả kiến trúc, UI, API, hành vi repeater, bảo mật, kiểm thử và lộ trình
- `IMPLEMENTATION_STATUS.md`, `BUILD_REPORT.md`, `TEST_REPORT.md` — Báo cáo tiến độ, build và kiểm thử
