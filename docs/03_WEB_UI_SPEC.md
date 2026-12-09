# 03 — Web UI Specification

## 1. Mandatory principle

**Toàn bộ tính năng phải thao tác và quản lý trên website host trực tiếp trên ESP32-S3.**

Không yêu cầu:
- Màn hình TFT.
- Nút bấm vật lý để vận hành thường ngày.
- Ứng dụng Android/iOS riêng hoặc desktop companion app.
- Internet để tải frontend/CDN (toàn bộ CSS, JS, icon SVG, biểu đồ và bộ tạo mã QR đều nhúng/chạy offline 100%).

## 2. Access and onboarding

- Truy cập trực tiếp qua IP LAN SoftAP: **`http://192.168.50.1/`** (hoặc subnet thực tế nếu tự đổi tránh trùng).
- Truy cập qua tên miền cục bộ (mDNS / local DNS): **`http://wifilab.local/`**, **`http://wifilab.lan/`**, **`http://repeater.local/`**, **`http://esp32.local/`**.
- Hỗ trợ chuyển hướng captive portal (`/generate_204`, `/hotspot-detect.html`, `/connecttest.txt` → `http://<lan_ip>/`).
- First boot hiển thị màn hình thiết lập mật khẩu quản trị (`#setup-form`, 12–64 ký tự); các lần sau hiển thị màn hình đăng nhập (`#login-form`).
- Hiển thị cảnh báo rõ về việc HTTP cục bộ không mã hóa đầu cuối trên tầng HTTP.

## 3. Visual design (`web/app.css`, `web/index.html`)

- **Dark glass/slate dashboard**: nền `#080c14`, thẻ `#101726` / `#172133`, hiệu ứng glass `rgba(16,23,38,.86)`, màu trạng thái nhất quán (`ok: #22c55e`, `warn: #f59e0b`, `err: #ef4444`, `info: #38bdf8`, `primary: #3b82f6`), font số `tabular-nums`, biểu tượng SVG nhúng.
- **Responsive layout**:
  - Desktop (`>820px`): thanh bên cố định rộng `244px` với trạng thái WebSocket (`#ws-dot`, `#ws-pill`) và nút đăng xuất.
  - Mobile (`<=820px`): thanh điều hướng đáy cố định dạng kính mờ (`.mobile-nav`).
  - Topbar hiển thị tiêu đề trang động, pill trạng thái NAT/Repeater (`#top-nat-pill`) và nút làm mới.
- **Segmented Sub-tabs**: các trang nhiều chức năng (`Repeater`, `Clients`, `AdBlock`, `System`) được chia gọn thành các tab con dạng segmented control.
- Không hiển thị secrets trong input sau khi lưu; hiển thị nhãn trạng thái đã cấu hình và chỉ ghi đè khi người dùng nhập mới.
- Cache-busting hiện tại: `/app.css?v=9`, `/app.js?v=9`.

## 4. Pages (7 trang chính)

### 1. Dashboard (`dashboard` — Tổng quan)
- **Hero Topology Strip (`.topo-strip`)**: sơ đồ 4 nút trực quan (`Internet` → `Upstream` → `ESP32 NAT` → `SoftAP`) với chấm trạng thái và số liệu trực tiếp (độ trễ ms, RSSI/kênh, trạng thái NAPT, số client).
- **4 thẻ KPI**:
  - Upstream (WAN): trạng thái, SSID, RSSI, kênh, IP, gateway, DNS.
  - SoftAP (LAN): SSID, IP LAN, kênh hiện tại, DNS cấp cho client.
  - IPv4 NAT & Internet: trạng thái NAPT, trạng thái Internet & độ trễ kiểm tra gần nhất.
  - Thiết bị & Chip: số client đang kết nối, uptime, internal Heap free, PSRAM free, nhiệt độ chip (°C), công suất TX (dBm).
- Bảng thông số máy trạng thái (`app_state`, `last_transition`, `last_error`) và ghi chú các địa chỉ truy cập cục bộ.

### 2. Repeater Setup (`repeater` — Cấu hình Repeater)
- Thẻ bật/tắt nhanh chế độ Repeater/NAPT luôn hiển thị ở đầu trang (`#btn-rep-toggle`, `#rep-en-badge`).
- **4 tab con**:
  - **`rep-main` (Kết nối & Wi-Fi)**: nút Quét Wi-Fi 2.4 GHz + bảng kết quả chọn nhanh SSID; biểu mẫu cấu hình Upstream (SSID ẩn/hiện, mật khẩu), SoftAP (SSID, mật khẩu, max clients 1–8), LAN/DHCP (IP, mask, DHCP start/end), Auto-reconnect; nút Kiểm thử & Áp dụng (giao dịch + rollback), Kết nối lại và Khởi động lại Wi-Fi; lưu ý dùng chung kênh radio 2.4 GHz.
  - **`rep-backup` (Mạng dự phòng)**: quản lý tối đa 3 profile Wi-Fi dự phòng (thêm/sửa/xóa theo slot 0–2) cho cơ chế tự động failover.
  - **`rep-pro` (Chuyên sâu DNS/RF/NAT)**: chọn Upstream DNS preset (Tự động, `1.1.1.1`, `8.8.8.8`, `94.140.14.14`, Tùy chọn), công suất phát TX Power (`8/11/14/17/20 dBm`), bật/tắt Power Save, bảng & biểu mẫu quản lý **IPv4 NAPT Port Forwarding** (tối đa 8 luật TCP/UDP).
  - **`rep-qr` (Chia sẻ QR)**: tạo mã QR Wi-Fi SVG 100% offline trên trình duyệt (`WIFI:T:WPA|nopass;S:...;P:...;;`) chuẩn ISO 18004 Byte-Mode EC-L (Version 1–6).

### 3. Connected Clients (`clients` — Thiết bị kết nối)
- **3 tab con**:
  - **`cl-now` (Đang kết nối)**: bảng thiết bị đang nối SoftAP (MAC, AID, IP DHCP nếu có, thời gian kết nối) kèm nút `+ ACL` thêm nhanh vào danh sách kiểm soát.
  - **`cl-acl` (Kiểm soát MAC)**: chọn chế độ (`disabled` / `blocklist` / `allowlist`), danh sách thẻ MAC (tối đa 8), nút Lưu & Áp dụng.
  - **`cl-hist` (Lịch sử & Cảnh báo)**: bảng lịch sử tối đa 16 MAC (`first_seen`, `last_seen`, số lần kết nối, huy hiệu thiết bị mới) và nút Xác nhận đã xem cảnh báo.

### 4. AdBlocker (`adblock` — Lọc quảng cáo)
- **4 thẻ KPI**: trạng thái proxy & Upstream DNS; tổng truy vấn & số luật (built-in + synced); số truy vấn bị chặn kèm thanh tiến trình tỉ lệ (`#ab-bar`); số lượt trúng PSRAM Cache.
- **3 tab con**:
  - **`ab-cfg` (Cấu hình & Luật)**: bật/tắt Local AdBlocker, bật/tắt Hybrid AdGuard DNS, chỉnh sửa Custom Blocklist (tối đa 16) và Custom Whitelist (tối đa 12), Lưu cấu hình & Đặt lại thống kê.
  - **`ab-sync` (Đồng bộ Flash/PSRAM)**: trạng thái lưu bền vững SPIFFS (`/storage/adblock.bin`), danh sách nguồn preset (HaGeZi Light, StevenBlack Hosts, OISD Small) hoặc URL HTTPS tùy chọn, nút đồng bộ tối đa 15.000 tên miền vào PSRAM & Flash.
  - **`ab-log` (Nhật ký & Top tên miền)**: bảng Top 12 tên miền được truy vấn nhiều nhất, bảng 40 truy vấn DNS gần nhất (IP client, tên miền bấm để thêm nhanh vào block/allow, trạng thái, uptime) và bảng 20 tên miền bị chặn gần nhất.

### 5. Wi-Fi Analyzer (`analyzer` — Phân tích Wi-Fi)
- Biểu đồ cột SVG phân bố AP trên các kênh 1–13 (`#ch-chart`) kèm tính toán gợi ý kênh sạch nhất trong bộ 1 / 6 / 11 (tính trọng số theo RSSI và chồng lấn kênh).
- Biểu đồ đường SVG lịch sử RSSI của mạng upstream (`#rssi-chart`, 60 mẫu).
- Bảng danh sách đầy đủ AP xung quanh (SSID, BSSID, kênh, RSSI, chuẩn bảo mật, thời gian & thời lượng quét).

### 6. Network Diagnostics (`diagnostics` — Chẩn đoán mạng)
- Biểu đồ đường SVG **lịch sử độ trễ Internet** (`#lat-chart`, 60 mẫu mỗi 30 giây) kèm pill tỉ lệ uptime (`#lat-uptime-pill`).
- **5 công cụ chẩn đoán**:
  1. ICMP Ping (`host`, `count` 1–10).
  2. DNS Lookup (`hostname`).
  3. HTTP/HTTPS HEAD check (`url`, `timeout_ms`).
  4. Speed Test (`url`, giới hạn 2 MB, hiển thị kbps/Mbps).
  5. Wake-on-LAN (`mac`, gửi Magic Packet UDP:9).
- Nút **Xuất báo cáo chẩn đoán JSON** (`esp32s3-wifilab-report.json`).

### 7. System (`system` — Hệ thống)
- **4 tab con**:
  - **`sys-info` (Thông số & Log)**: thông tin chip, revision, số nhân, firmware, ESP-IDF, phân vùng OTA đang chạy, giờ hệ thống SNTP (UTC+7), Flash, PSRAM, Heap free/min, nhiệt độ chip, uptime, lý do reset; khung xem Ring Buffer Log (100 dòng).
  - **`sys-sched` (Lịch trình & Backup)**: cấu hình lịch tắt/bật Repeater ban đêm & tự khởi động lại hằng ngày (NTP UTC+7); nút tải xuống bản sao lưu cấu hình JSON và tải lên để khôi phục.
  - **`sys-ota` (Cập nhật OTA)**: chọn tệp firmware `.bin` (64 KB–3 MB), nhập tùy chọn mã băm `SHA-256`, tải lên qua `XMLHttpRequest` với thanh phần trăm trực tiếp.
  - **`sys-sec` (Bảo mật & Nguồn)**: đổi mật khẩu quản trị, nút khởi động lại ESP32 và khung Khôi phục cài đặt gốc yêu cầu nhập `RESET-WIFILAB`.

## 5. Interaction & Realtime behavior (`web/app.js`)

- Polling trạng thái mỗi **5 giây** (`refreshStatus`) khi đã đăng nhập.
- Kết nối **WebSocket `/api/v1/ws`** (tự kết nối lại sau 4 giây khi ngắt) nhận realtime events: `status`, `job`, `client`, `alert` (hiện toast & tải lại lịch sử client), `log` (tải lại log khi đang ở trang System).
- Các tác vụ bất đồng bộ poll `GET /api/v1/jobs/<job_id>` mỗi `700ms` (tối đa 60 lần = 42s).
- Toàn bộ request thay đổi trạng thái gửi kèm `credentials: 'same-origin'` và header `X-CSRF-Token`.
- Ngôn ngữ giao diện mặc định: **Tiếng Việt (`lang="vi"`)**; tên mã nguồn và API dùng tiếng Anh.
