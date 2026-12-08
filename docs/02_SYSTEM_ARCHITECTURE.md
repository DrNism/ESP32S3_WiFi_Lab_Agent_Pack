# 02 — System Architecture

## 1. High-level architecture

```text
Browser (phone / laptop)
        |
        | HTTP + WebSocket
        v
ESP32-S3 SoftAP management LAN
        |
        +---- Web UI static assets
        |
        +---- HTTP REST API / WebSocket
        |
        +---- Auth + Session + CSRF protection
        |
        v
Application services
  |        |         |          |
Config   Wi-Fi     NAT       Diagnostics
NVS      Manager   Manager   Manager
  |        |         |          |
  +--------+---------+----------+
                    |
            ESP-NETIF / lwIP
                    |
           Wi-Fi driver APSTA
              /          \
        SoftAP            STA
      downstream        upstream
                           |
                       Router / Internet
```

## 2. Suggested source tree

```text
ESP32S3_WiFi_Lab/
├── CMakeLists.txt
├── sdkconfig.defaults
├── partitions.csv
├── main/
│   ├── CMakeLists.txt
│   └── app_main.cpp
├── components/
│   ├── app_core/
│   ├── config_store/
│   ├── wifi_manager/
│   ├── repeater/
│   ├── nat_manager/
│   ├── dhcp_manager/
│   ├── client_manager/
│   ├── wifi_survey/
│   ├── diagnostics/
│   ├── web_server/
│   ├── auth_manager/
│   └── system_monitor/
├── web/
│   ├── index.html
│   ├── assets/
│   ├── css/
│   └── js/
├── test/
└── docs/
```

Agent có thể điều chỉnh cấu trúc nếu có lý do kỹ thuật, nhưng phải giữ module boundary và cập nhật tài liệu.

## 3. Runtime tasks

Thiết kế task dựa trên đo đạc thực tế, không tạo task riêng cho mọi hàm.

- Wi-Fi driver/event loop: do ESP-IDF quản lý.
- Application state manager: xử lý event queue và state transitions.
- HTTP server: phục vụ REST, static assets và WebSocket.
- Diagnostics worker: ping/DNS/HTTP test bất đồng bộ.
- System monitor: cập nhật metrics định kỳ.
- Optional telemetry publisher: gửi WebSocket event có rate limit.

Không gọi `vTaskDelay()` trong Wi-Fi event handler. Event handler chỉ cập nhật state/gửi event vào queue; worker xử lý reconnect/backoff.

## 4. Wi-Fi mode and interfaces

- Sử dụng `WIFI_MODE_APSTA`.
- Tạo default STA netif và AP netif.
- STA là upstream WAN interface, dùng DHCP client.
- AP là downstream LAN interface, dùng DHCP server.
- STA/AP chia sẻ một radio; channel AP phụ thuộc channel upstream.
- Khi STA disconnect, AP quản trị vẫn phải tiếp tục hoạt động.
- Không restart toàn bộ Wi-Fi driver chỉ để cập nhật UI.

## 5. NAT / forwarding

- Kiểm tra `esp_netif` NAPT API của ESP-IDF version đang dùng.
- Kiểm tra Kconfig symbols trong build system hiện tại; không hardcode tên symbol nếu phiên bản khác.
- Bật IPv4 forwarding và NAPT theo cấu hình ESP-IDF/lwIP được hỗ trợ.
- Enable NAPT trên downstream AP netif sau khi interface và địa chỉ LAN đã được cấu hình.
- Kiểm tra subnet upstream và downstream không overlap.
- Đảm bảo route/default gateway hướng upstream đúng.
- Không bật NAT trước khi STA có IPv4 address và route upstream hợp lệ.
- Xử lý mất IP: cập nhật trạng thái Internet/NAT; không phá AP management.
- Xác minh NAPT có hoạt động thực tế bằng client AP truy cập một endpoint Internet IPv4.
- DNS: hoặc quảng bá DNS upstream đã nhận qua DHCP, hoặc triển khai DNS forwarder thực sự. Không quảng bá IP ESP32 làm DNS nếu không có DNS proxy.

## 6. IP plan

Mặc định đề xuất:
- LAN AP: `192.168.50.1/24`
- DHCP pool: `192.168.50.100` đến `192.168.50.180`
- Gateway: `192.168.50.1`

Trước khi áp dụng:
1. Đọc IPv4 address/netmask/gateway của STA.
2. Kiểm tra overlap với LAN subnet.
3. Nếu overlap, chọn subnet khác từ dải private (10/8, 172.16/12, 192.168/16), kiểm tra lại.
4. Cấu hình AP netif IP và DHCP pool tương ứng.
5. Cập nhật UI/API với subnet thực tế.

Không giữ cố định `192.168.4.1` nếu có nguy cơ trùng mạng upstream.

## 7. Config and state

Tách:
- Persistent config: NVS.
- Runtime state: RAM/state machine.
- Secrets: NVS encrypted nếu thiết bị/secure boot configuration hỗ trợ; tối thiểu không log và không trả qua API.
- Firmware metadata: build version, git revision, ESP-IDF version.

Dùng versioned config schema và migration. Nếu config invalid, khởi động provisioning mode an toàn.

## 8. Web hosting

- Dùng `esp_http_server`.
- Serve HTML/CSS/JS local từ embedded binary/partition; không CDN.
- REST JSON API.
- WebSocket cho status/events.
- Gzip chỉ khi phù hợp và tiết kiệm flash/RAM tổng thể.
- Cache static assets bằng version/hash.
- Giới hạn request body, URI length, WebSocket clients và upload size.
- Không chạy tác vụ dài trong HTTP handler; enqueue job và trả `202 Accepted`.

## 9. Memory strategy

- Đo heap internal và PSRAM runtime.
- Dùng PSRAM cho asset/buffer lớn khi API và cấu hình cho phép.
- Giữ network packet buffers và các cấu trúc nhạy latency ở internal RAM khi cần.
- Không cấp phát String/JSON lớn liên tục trong vòng lặp.
- Giới hạn scan result count và log ring buffer.
- Thực hiện heap watermark test khi AP client + web UI + scan + diagnostics hoạt động đồng thời.

## 10. Version compatibility

Agent phải:
1. Phát hiện ESP-IDF version thực tế.
2. Xác minh API NAPT, Kconfig, event IDs, DHCP APIs và HTTP server APIs.
3. Ghi phiên bản đã build/test vào `BUILD_REPORT.md`.
4. Nếu API không tồn tại, chọn giải pháp tương thích được hỗ trợ; không tạo hàm giả hoặc khai báo prototype tự chế.
