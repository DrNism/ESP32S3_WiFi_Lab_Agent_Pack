# 01 — Product Requirements

## 1. Product vision

Phát triển **ESP32-S3 WiFi Lab**: thiết bị Wi-Fi đa chức năng, không cần màn hình hoặc module ngoại vi. Toàn bộ tính năng được thao tác và quản lý qua website do ESP32-S3 host trực tiếp.

Người dùng:
1. Kết nối điện thoại/laptop vào SoftAP quản trị của ESP32.
2. Mở trình duyệt và truy cập trang quản trị.
3. Cấu hình Wi-Fi upstream, SSID/password phát lại, bật/tắt module, xem trạng thái và thống kê.
4. Không cần cài ứng dụng riêng.

## 2. Hardware baseline

- MCU: ESP32-S3 N16R8.
- Flash: 16 MB (xác minh thực tế qua eFuse/flash ID và cấu hình board).
- PSRAM: 8 MB (xác minh runtime).
- Wi-Fi: 2.4 GHz 802.11 b/g/n.
- Bluetooth LE có trên chip nhưng không thuộc phạm vi repeater MVP.
- Không có TFT, SD card, Ethernet, RF transceiver hoặc NFC module trong baseline.
- Không giả định có nút bấm hoặc LED ngoài; chỉ dùng GPIO onboard nếu board pinout xác minh được.

## 3. Product principles

- Website là control plane duy nhất.
- Firmware phải hoạt động headless sau khi boot.
- Cấu hình được lưu bền vững trong NVS.
- UI phản ánh trạng thái thực từ firmware; không dùng dữ liệu giả.
- Mỗi module có trạng thái `disabled`, `starting`, `running`, `degraded`, `error`.
- Có thể khôi phục quyền truy cập quản trị nếu upstream Wi-Fi không khả dụng.
- Không để mất quyền quản trị khi người dùng thay đổi cấu hình Wi-Fi.

## 4. Functional requirements

### FR-01 — First boot / provisioning
- Khi chưa có cấu hình, ESP32 phát SoftAP cấu hình mặc định với thông tin onboarding được công bố an toàn trong README của thiết bị/dự án.
- Website có wizard thiết lập lần đầu.
- Người dùng đặt mật khẩu quản trị website và cấu hình SSID/password AP.
- Không dùng mật khẩu mặc định yếu trong bản phát hành.

### FR-02 — Wi-Fi upstream
- Quét Wi-Fi 2.4 GHz theo yêu cầu từ website.
- Trả về SSID, BSSID, channel, RSSI, auth mode; không lưu password trong kết quả scan.
- Cho phép chọn mạng và nhập password.
- Hỗ trợ SSID ẩn bằng cách nhập SSID thủ công.
- Kết nối thử trước khi commit cấu hình mới.
- Hiển thị trạng thái, RSSI, channel, IP, gateway, DNS.
- Tự reconnect sau khi mất kết nối.
- Khi đổi upstream thất bại, rollback về cấu hình hoạt động trước đó hoặc giữ AP quản trị để người dùng sửa lại.

### FR-03 — Repeater AP
- Cho phép cấu hình SSID, password, auth mode phù hợp, max clients.
- Password WPA2-PSK từ 8 đến 63 ký tự; không hỗ trợ password rỗng trong chế độ bảo mật.
- AP và STA dùng chung radio/channel. Khi STA liên kết upstream, AP phải theo channel thực tế của STA.
- Không cung cấp lựa chọn channel AP độc lập khi STA đang kết nối; UI giải thích rõ.
- Có thể bật/tắt phát Wi-Fi từ website, nhưng không được tắt AP quản trị cuối cùng nếu không có phương án recovery.

### FR-04 — NAT router
- IPv4 NAT/NAPT từ SoftAP subnet ra upstream STA.
- DHCP server cấp IP cho client AP.
- DHCP client trên STA nhận IP từ router upstream.
- DNS client nhận được DNS hợp lệ; không quảng bá DNS server giả trên ESP32 nếu không triển khai DNS proxy/forwarder.
- Không yêu cầu Layer-2 bridge.
- Tránh subnet overlap; kiểm tra subnet upstream trước khi bật NAT.
- Nếu upstream subnet trùng LAN subnet, tự chọn subnet LAN khác từ danh sách RFC1918 đã kiểm tra không trùng, hoặc yêu cầu người dùng chọn subnet.

### FR-05 — Client management
- Hiển thị số client đang kết nối.
- Hiển thị MAC và AID do Wi-Fi driver cung cấp; IP chỉ hiển thị nếu có mapping DHCP/ARP đáng tin cậy.
- Không tuyên bố có hostname nếu không thu thập được.
- Cho phép xem trạng thái client và thời gian kết nối nếu firmware lưu được event timestamp.
- Không triển khai kick/deauth client trong MVP.

### FR-06 — Wi-Fi survey / analyzer
- Scan mạng xung quanh theo yêu cầu người dùng.
- Hiển thị SSID, BSSID, RSSI, channel, auth mode.
- Biểu đồ phân bố AP theo channel.
- Lịch sử RSSI của mạng upstream đang kết nối.
- Không cam kết monitor mode/raw frame capture nếu driver/ESP-IDF build không hỗ trợ chính thức trên ESP32-S3.
- Không giải mã nội dung liên lạc hoặc thu thập dữ liệu riêng tư của bên thứ ba.

### FR-07 — Network diagnostics
- Kiểm tra IP/gateway/DNS.
- Ping gateway/upstream endpoint do người dùng cấu hình.
- DNS lookup.
- HTTP/HTTPS connectivity test tới endpoint kiểm tra cấu hình.
- Đo latency và kết quả thành công/thất bại.
- Không thực hiện port scan hoặc kiểm tra thiết bị không được ủy quyền.

### FR-08 — System
- Hiển thị uptime, heap free/minimum, PSRAM, flash size, firmware version, ESP-IDF version, Wi-Fi mode.
- Log có mức độ và giới hạn dung lượng.
- Firmware OTA là tính năng phase sau, phải có xác thực và kiểm tra chữ ký/hash.
- Factory reset chỉ thực hiện qua thao tác xác nhận rõ ràng trên website.

## 5. Non-functional requirements

- Responsive từ màn hình điện thoại 360px trở lên.
- Website phục vụ từ ESP32; không phụ thuộc CDN hoặc Internet.
- API phản hồi nhanh; scan và reconnect là tác vụ bất đồng bộ.
- Không block event loop hoặc HTTP server task bằng scan, ping hay connect dài.
- Cấu hình nhạy cảm không xuất hiện trong GET response.
- Mặc định không bật log chứa thông tin xác thực.
- Firmware phải có watchdog/recovery phù hợp.
- Giới hạn heap và số client để tránh cạn tài nguyên.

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
