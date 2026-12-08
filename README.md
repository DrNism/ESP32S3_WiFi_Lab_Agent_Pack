# ESP32-S3 WiFi Lab

Firmware cho **ESP32-S3 N16R8** (16 MB Flash, 8 MB Octal PSRAM) hoạt động như một **Wi-Fi NAT Repeater & Bộ công cụ phân tích/chẩn đoán mạng cục bộ**, trong đó **100% cấu hình, thao tác và giám sát đều thực hiện trực tiếp qua website được host trên ESP32-S3** — không cần màn hình, không cần app riêng, không phụ thuộc CDN/Internet để tải giao diện.

## 1. Kiến trúc & Tính năng chính

- **Chế độ Wi-Fi APSTA + IPv4 NAPT**:
  - STA kết nối router Wi-Fi upstream (DHCP client).
  - SoftAP phát mạng LAN riêng (mặc định `192.168.50.1/24`, DHCP pool `192.168.50.100–192.168.50.180`).
  - Tự động phát hiện và tránh trùng lặp subnet với router upstream (tự chuyển sang dải RFC1918 không trùng nếu cần).
  - Cấp DNS upstream thật qua DHCP server cho client (không quảng bá DNS giả).
  - Bật `esp_netif_napt_enable()` trên giao diện SoftAP khi STA có IPv4 hợp lệ; tự tắt sạch khi mất kết nối và tự reconnect theo exponential backoff + jitter.
  - Giữ SoftAP quản trị luôn truy cập được ngay cả khi mất Wi-Fi upstream.
  - **Lưu ý radio**: ESP32-S3 dùng 1 radio 2.4 GHz duy nhất; kênh SoftAP tự động bám theo kênh router upstream khi STA kết nối.
- **Website quản trị tiếng Việt nhúng trực tiếp** (`web/index.html`, `web/app.css`, `web/app.js`):
  - **Thiết lập lần đầu & Xác thực**: Tạo mật khẩu quản trị (tối thiểu 12 ký tự), băm PBKDF2-HMAC-SHA256 + salt, session cookie `HttpOnly; SameSite=Strict`, CSRF token (`X-CSRF-Token`), giới hạn tốc độ đăng nhập (khóa tạm 60s sau 5 lần sai), chỉ cho phép truy cập quản trị từ subnet SoftAP LAN.
  - **Tổng quan (Dashboard)**: Trạng thái STA/AP/NAT/Internet, số client, uptime, Heap/PSRAM, trạng thái máy trạng thái.
  - **Cấu hình Repeater**: Quét Wi-Fi 2.4 GHz, chọn mạng hoặc nhập SSID ẩn, cấu hình SoftAP & LAN/DHCP, áp dụng giao dịch (Test & Apply) và tự động rollback về cấu hình cũ nếu kết nối upstream thất bại.
  - **Thiết bị kết nối**: Hiển thị MAC, AID, IP thuê DHCP (nếu có) và thời gian kết nối thực tế từ driver.
  - **Phân tích Wi-Fi**: Biểu đồ phân bố kênh 1–13 (SVG), lịch sử RSSI upstream và bảng AP xung quanh.
  - **Chẩn đoán mạng**: ICMP Ping, DNS lookup, HTTP/HTTPS test chạy bất đồng bộ (async worker).
  - **Hệ thống**: Thông tin chip/Flash/PSRAM/Heap, nhật ký ring buffer, đổi mật khẩu, khởi động lại, khôi phục cài đặt gốc (`RESET-WIFILAB`).

## 2. Hướng dẫn sử dụng lần đầu (Onboarding)

1. Cấp nguồn cho ESP32-S3 N16R8 đã nạp firmware.
2. Trên điện thoại hoặc laptop, kết nối vào mạng Wi-Fi SoftAP mặc định:
   - **SSID**: `ESP32S3-WiFiLab-XXXX` (4 ký tự cuối theo MAC SoftAP, ví dụ `ESP32S3-WiFiLab-719D`).
   - **Mật khẩu onboarding mặc định**: `WiFiLab1234` *(hãy đổi mật khẩu SoftAP ngay sau khi đăng nhập)*.
3. Mở trình duyệt và truy cập trực tiếp: **`http://192.168.50.1/`**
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

- `main/` — Điểm khởi chạy `app_main.c`
- `components/config_store/` — Lưu cấu hình versioned NVS, kiểm tra hợp lệ & factory reset
- `components/system_monitor/` — Giám sát Heap/PSRAM/Flash và ring buffer log
- `components/app_core/` — Máy trạng thái (State Machine) và quản lý tác vụ bất đồng bộ (Job Manager)
- `components/wifi_manager/` — APSTA, DHCP/DNS passthrough, tránh trùng subnet, NAPT, reconnect backoff, rollback, scan & client tracker
- `components/auth_manager/` — PBKDF2-HMAC-SHA256, session, CSRF, rate limiting
- `components/diagnostics/` — Worker bất đồng bộ cho Ping, DNS, HTTP/HTTPS và kiểm tra Internet
- `components/web_server/` — `esp_http_server` (REST API + WebSocket + asset nhúng + chặn truy cập từ WAN)
- `web/` — Giao diện quản trị HTML/CSS/JS thuần (không CDN)
- `IMPLEMENTATION_STATUS.md`, `BUILD_REPORT.md`, `TEST_REPORT.md` — Báo cáo tiến độ, build và kiểm thử
