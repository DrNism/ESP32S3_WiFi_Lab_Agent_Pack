# 03 — Web UI Specification

## 1. Mandatory principle

**Toàn bộ tính năng phải thao tác và quản lý trên website host trực tiếp trên ESP32-S3.**

Không yêu cầu:
- Màn hình TFT.
- Nút bấm vật lý để vận hành thường ngày.
- Ứng dụng Android/iOS riêng.
- Desktop companion app.
- Internet để tải frontend/CDN.

Người dùng chỉ cần trình duyệt và kết nối Wi-Fi với ESP32.

## 2. Access and onboarding

- Khi SoftAP quản trị đang bật, website truy cập tại gateway LAN, ví dụ `http://192.168.50.1/`.
- Có thể triển khai captive portal DNS redirect như tiện ích, nhưng không được phụ thuộc vào captive portal; hướng dẫn truy cập IP trực tiếp luôn hiển thị.
- First boot hiển thị setup wizard.
- Người dùng tạo admin password.
- Session có timeout; logout và đổi password.
- Cảnh báo rõ HTTP trên mạng local không mã hóa end-to-end. Không dùng trên mạng không tin cậy.

## 3. Visual design

- Dark modern network appliance dashboard.
- Responsive mobile-first.
- Sidebar desktop; bottom navigation hoặc drawer trên mobile.
- Màu trạng thái nhất quán: online, warning, offline, error.
- Có loading, empty, error và success states.
- Không dùng biểu đồ giả hoặc hard-coded metrics.
- Không hiển thị secrets trong input sau khi lưu; hiển thị dạng “Configured” và nút Replace.

## 4. Pages

### Dashboard
Cards:
- Upstream status / SSID / RSSI / channel.
- Upstream IP / gateway.
- Repeater AP SSID / LAN IP.
- NAT state.
- Internet connectivity.
- Connected clients.
- Uptime / free heap.

### Repeater Setup
- Upstream scan button.
- Scan results: SSID, BSSID, RSSI, channel, security.
- Hidden SSID manual entry.
- Upstream password field.
- Test & Apply flow.
- AP SSID/password.
- LAN subnet and DHCP range.
- Auto reconnect toggle.
- Save/apply confirmation and progress.
- Warning that AP channel follows upstream channel.

### Connected Clients
- Client count.
- MAC address, AID, assigned IP if known, connected duration if known.
- Refresh and live update.
- No disconnect/deauth action in MVP.

### Wi-Fi Analyzer
- Scan list.
- Channel distribution chart.
- RSSI history for upstream.
- Scan timestamp and scan duration.
- Explain that scan interrupts/affects current radio traffic where applicable.
- No unsupported promise of full monitor mode.

### Network Diagnostics
- Gateway reachability.
- DNS lookup.
- HTTP/HTTPS test.
- Latency and last result.
- User-configurable test host with validation/rate limits.

### System
- Firmware version, ESP-IDF version, chip model/revision.
- Flash and PSRAM.
- Heap free/minimum.
- Uptime, reboot reason.
- Log viewer with bounded ring buffer.
- Restart and factory reset with confirmation.

## 5. Interaction requirements

- All long-running operations return a job ID and run asynchronously.
- UI polls or subscribes to WebSocket job progress.
- Disable duplicate submit while job is active.
- Show clear result and actionable error message.
- If upstream settings are changed, keep SoftAP management access available.
- Never reveal stored upstream password or admin password.
- Client-side validation is convenience only; firmware validates again.

## 6. Accessibility and usability

- Touch targets at least 40px.
- Labels always visible.
- Keyboard accessible.
- Contrast suitable for dark UI.
- No color-only status indicators.
- Provide Vietnamese UI as default; code and API naming in English.
