# 06 — Security and Reliability

## 1. Credential handling

- Không bao giờ ghi log mật khẩu Wi-Fi, mật khẩu quản trị, PSK, session cookie hoặc CSRF token.
- Không bao giờ trả secrets trong bất kỳ `GET` endpoint nào (kể cả `GET /api/v1/repeater/config`, `GET /api/v1/repeater/profiles`, `GET /api/v1/system/backup`).
- Lưu cấu hình trong NVS; hỗ trợ NVS encryption khi kích hoạt flash encryption/secure boot.
- Không commit thông tin Wi-Fi cá nhân vào repository.
- Xóa vùng nhớ tạm chứa mật khẩu/cookie bằng `mbedtls_platform_zeroize()` sau khi sử dụng (sau khi đã gửi response).

## 2. Web authentication & access control (`components/auth_manager`, `components/web_server`)

- **First-boot setup**: bắt buộc tạo mật khẩu quản trị lần đầu (`12–64` ký tự); không có mật khẩu quản trị mặc định.
- **Password hashing**: `mbedtls_pkcs5_pbkdf2_hmac_ext()` với **PBKDF2-HMAC-SHA256**, `10,000` vòng lặp, `16-byte` random salt, `32-byte` hash và so sánh constant-time (`ct_memcmp`).
- **Session management**: tối đa `4` phiên đồng thời, `session_id` và `csrf_token` sinh từ cryptographic RNG (`esp_fill_random`, 64 ký tự hex), TTL trượt `1800s` (30 phút). Đổi mật khẩu hoặc factory reset hủy toàn bộ phiên.
- **Cookie & Headers**: `sid=<hex>; Path=/; HttpOnly; SameSite=Strict` (không gắn cờ `Secure` vì chạy HTTP cục bộ); static HTML gửi kèm `X-Frame-Options: DENY` và `X-Content-Type-Options: nosniff`.
- **CSRF protection**: bắt buộc header `X-CSRF-Token` khớp phiên trên mọi endpoint thay đổi trạng thái (`POST` / `PUT`) đã xác thực.
- **Rate limiting**: tối đa `5` lần đăng nhập sai trong cửa sổ `60s` → khóa tạm `60s` (`HTTP 429`).
- **SoftAP Subnet-only policy**: mọi route (trừ `/favicon.ico`) gọi `check_ap_subnet_access()` kiểm tra IP nguồn (IPv4 hoặc IPv4-mapped IPv6) nằm trong subnet SoftAP LAN; truy cập từ WAN bị từ chối với `HTTP 403`.
- **MAC ACL anti-lockout**: khi `mac_filter_mode == ALLOWLIST` nhưng danh sách MAC rỗng, firmware tạm cho phép kết nối để tránh tự khóa quản trị viên.

## 3. Local HTTP caveat

Giao diện quản trị hiện chạy trên HTTP cục bộ qua SoftAP (không mã hóa đầu cuối trên tầng HTTP). Website hiển thị cảnh báo rõ ràng ngay tại màn hình đăng nhập/thiết lập: chỉ sử dụng trên mạng SoftAP tin cậy của bạn và đổi mật khẩu SoftAP mặc định (`WiFiLab1234`) ngay sau lần đăng nhập đầu tiên.

## 4. Input validation

- Kiểm tra độ dài SSID (`1–32` byte), mật khẩu Wi-Fi (`8–63` ký tự), mật khẩu quản trị (`12–64` ký tự).
- Kiểm tra IP LAN thuộc dải RFC1918 (`10/8`, `172.16/12`, `192.168/16`), netmask liền mạch (`/16`–`/28`), dải DHCP nằm trong subnet và không chứa IP LAN.
- Kiểm tra định dạng MAC (`AA:BB:CC:DD:EE:FF`), số lượng luật Port Forwarding (tối đa 8), MAC ACL (tối đa 8), Custom AdBlock (16) / Allowlist (12), URL và timeout cho Diagnostics / AdBlock sync.
- Giới hạn kích thước JSON body (`4096 B`), kích thước firmware OTA (`64 KB–3 MB`), số WebSocket client (`3`), hàng đợi job (`10`).
- Escape chuỗi người dùng trước khi render HTML; sinh JSON bằng `cJSON`, không ghép chuỗi thủ công.

## 5. Reliability & Recovery

- **Task Watchdog**: bật `CONFIG_ESP_TASK_WDT_EN=y` với timeout `10s`.
- **Non-blocking handlers**: không thực hiện tác vụ mạng dài trong Wi-Fi event handler hoặc HTTP handler; đẩy sang `wifi_mgr_task` / `diag_worker` và trả `202 Accepted`.
- **Bounded memory**: mọi danh sách và log đều có kích thước tối đa cố định; danh sách AdBlock 15k tên miền và DNS cache 64 mục đặt trên 8 MB Octal PSRAM, giữ bộ đệm Wi-Fi/lwIP trong internal RAM.
- **NVS resilience**: cấu hình versioned (`CONFIG_SCHEMA_VERSION = 6`) có tự động migrate từ v3, v4, v5; xử lý tự xóa/khôi phục mặc định khi NVS đầy hoặc hỏng.
- **Config rollback**: áp dụng cấu hình upstream giao dịch với timeout `18s`, tự động rollback về cấu hình hoạt động trước đó nếu kết nối thất bại.
- **Web OTA integrity & rollback**: bật `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`; endpoint `POST /api/v1/system/ota` tính SHA-256 trong quá trình stream và đối chiếu với header `X-Expected-SHA256` (nếu có) trước khi gọi `esp_ota_set_boot_partition()`; firmware mới chỉ hủy trạng thái pending rollback sau khi hoàn tất chuỗi khởi động trong `app_main.c` (`esp_ota_mark_app_valid_cancel_rollback()`).
- **Factory reset**: yêu cầu phiên đăng nhập + CSRF + chuỗi xác nhận chính xác `"RESET-WIFILAB"`.
