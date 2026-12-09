# 05 — Wi-Fi NAT Repeater Behavior

## 1. Topology

```text
Internet
   |
Upstream Wi-Fi router (2.4 GHz)
   |
ESP32-S3 STA (WAN side, DHCP client, failover up to 3 backup profiles)
   |
IPv4 NAPT + Port Forwarding (max 8 TCP/UDP rules) / lwIP forwarding
   |
Local DNS AdBlocker Proxy (UDP:53, optional) + mDNS (wifilab.local)
   |
ESP32-S3 SoftAP (LAN side, DHCP server, MAC ACL, 1–8 clients)
   |
Phone / laptop / tablet clients
```

Đây là topo routed NAT, không phải Layer-2 transparent bridge. Client phía sau ESP32 sử dụng một subnet IPv4 riêng (mặc định `192.168.50.1/24`).

## 2. State machine (`components/app_core`)

Các trạng thái:
- `UNPROVISIONED`
- `AP_MANAGEMENT_READY`
- `SCANNING`
- `CONNECTING_UPSTREAM`
- `UPSTREAM_CONNECTED`
- `NAT_STARTING`
- `REPEATER_ONLINE`
- `UPSTREAM_DEGRADED`
- `RECONNECTING`
- `CONFIG_ROLLBACK`
- `ERROR_RECOVERY`

Mọi chuyển trạng thái đều event-driven và phát bản tin WebSocket `status` tới UI kèm chuỗi `last_transition`.

## 3. Boot sequence (`main/app_main.c`)

1. `system_monitor_init()` — khởi tạo cảm biến nhiệt độ chip nội bộ và ring buffer log (100 dòng).
2. `config_store_init()` — khởi tạo NVS, nạp cấu hình `app_cfg_v1` (schema v6, tự migrate từ v3–v5; nếu hỏng/chưa có thì tạo cấu hình mặc định an toàn).
3. `app_core_init()` — khởi tạo state machine và async job registry (tối đa 10 job).
4. `auth_manager_init()` — nạp trạng thái provisioning và khởi tạo session store.
5. `wifi_manager_init()` — khởi tạo netif, default event loop, tạo AP/STA netif, cấu hình LAN IP/DHCP, áp dụng RF TX Power & Power Save, khởi động `WIFI_MODE_APSTA`, tự kết nối STA nếu đã có credentials và `repeater_enabled == true`.
6. `mdns_init()` — đăng ký hostname `wifilab` (`http://wifilab.local/`) và dịch vụ `_http._tcp` cổng 80.
7. `dns_adblock_init()` — mount phân vùng SPIFFS `storage` (`/storage`), nạp danh sách AdBlock từ `/storage/adblock.bin` vào PSRAM (nếu có) và khởi chạy task UDP:53 DNS proxy.
8. `diagnostics_init()` — khởi chạy `diag_worker` và timer kiểm tra Internet định kỳ mỗi 30 giây.
9. `web_server_start()` — khởi động `esp_http_server` cổng 80 (51 routes + WebSocket).
10. `esp_ota_mark_app_valid_cancel_rollback()` — xác nhận firmware hiện tại boot thành công để hủy cờ rollback OTA.

SoftAP quản trị luôn được duy trì ngay cả khi kết nối upstream thất bại hoặc Repeater đang tắt.

## 4. Channel & RF behavior

- ESP32-S3 chỉ có một radio Wi-Fi 2.4 GHz. Ở chế độ APSTA, SoftAP và STA dùng chung radio/channel; khi STA kết nối router upstream, SoftAP tự bám theo kênh của router upstream.
- UI hiển thị kênh thực tế và giải thích không thể chọn kênh AP độc lập khi STA đang hoạt động.
- Hỗ trợ cấu hình công suất phát RF TX Power (`8–20 dBm`, mặc định `19 dBm`, gọi `esp_wifi_set_max_tx_power(dbm * 4)`) và tùy chọn tắt chế độ tiết kiệm năng lượng (`WIFI_PS_NONE`) để giảm jitter/latency.

## 5. NAT activation & Port Forwarding

- Đã xác minh trên ESP-IDF v5.4.5: `CONFIG_LWIP_L2_TO_L3_COPY=y`, `CONFIG_LWIP_IP_FORWARD=y`, `CONFIG_LWIP_IPV4_NAPT=y`, `CONFIG_LWIP_IPV4_NAPT_PORTMAP=y`.
- Khi `IP_EVENT_STA_GOT_IP`:
  - Kiểm tra trùng lặp subnet WAN/LAN; nếu trùng, tự chuyển LAN sang subnet không trùng đầu tiên trong danh sách RFC1918 fallback (`192.168.50.1/24`, `192.168.60.1/24`, `10.77.50.1/24`, `172.24.50.1/24`).
  - Đặt STA là default netif (`esp_netif_set_default_netif`).
  - Bật NAPT trên AP netif (`esp_netif_napt_enable`) nếu `repeater_enabled == true`; theo dõi trạng thái để không double-enable.
  - Nạp tối đa 8 luật **IPv4 NAPT Port Forwarding** (TCP/UDP) qua `ip_portmap_add()` dưới `LOCK_TCPIP_CORE()`.
  - Khởi động đồng bộ thời gian **SNTP** (`TZ=ICT-7`, `pool.ntp.org`, `time.google.com`).

## 6. DHCP and DNS

- STA nhận IP WAN và DNS từ router upstream qua DHCP client.
- SoftAP chạy DHCP server cấp IP trong dải cấu hình (mặc định `192.168.50.100–192.168.50.180`), gateway là `lan_ip`.
- Thứ tự ưu tiên DNS upstream: `custom_dns` → AdGuard `94.140.14.14` (khi `adblock_enabled && adblock_hybrid_adguard`) → DNS nhận từ STA DHCP → `8.8.8.8`.
- **Khi Local DNS AdBlocker đang bật & chạy**: DHCP server cấp `lan_ip` làm DNS cho client; mọi truy vấn đi qua UDP:53 proxy trên ESP32 (phân giải `wifilab.local`/`wifilab.lan`, lọc quảng cáo, tra PSRAM cache, forward upstream).
- **Khi AdBlocker tắt**: DHCP server cấp trực tiếp địa chỉ DNS upstream hợp lệ cho client.

## 7. Reconnect, Failover, Rollback & Scheduler

- Mất kết nối STA không dừng SoftAP quản trị hay HTTP server.
- Reconnect dùng exponential backoff có giới hạn (`2s → max 30s`) + jitter ngẫu nhiên (`0–999ms`), reset khi nhận lại IP.
- **Backup Wi-Fi Failover**: sau mỗi **3 lần** kết nối thất bại liên tiếp, `wifi_mgr_task` tự xoay vòng sang các profile dự phòng đã cấu hình (`backup_profiles[0..2]`) rồi quay lại mạng chính.
- **Transactional Config Apply**: khi người dùng cập nhật cấu hình upstream qua Web UI, firmware thử kết nối trong **18 giây**; nếu sai mật khẩu, không tìm thấy AP hoặc hết thời gian, tự động chuyển trạng thái `CONFIG_ROLLBACK` và khôi phục cấu hình cũ.
- **MAC ACL**: kiểm tra khi client kết nối hoặc khi cập nhật luật; cưỡng chế ngắt kết nối bằng `esp_wifi_deauth_sta(aid)`.
- **NTP Scheduler** (kiểm tra mỗi 30s khi đồng hồ đã đồng bộ `epoch > 1700000000`):
  - Tự động tắt/bật Repeater theo khung giờ ngủ (`sched_off_hour` → `sched_on_hour`) trong khi vẫn giữ SoftAP quản trị.
  - Tự động khởi động lại hằng ngày tại `auto_reboot_hour:00` (khi `uptime > 120s`).

## 8. Throughput and expectations

- ESP32-S3 là thiết bị 1 radio 2.4 GHz, không phải router chuyên dụng tốc độ cao.
- Thông lượng và độ trễ phụ thuộc vào tín hiệu upstream, nhiễu kênh, CPU, bộ đệm lwIP, mã hóa WPA2 và số client.
- Giới hạn mặc định `4` client (có thể cấu hình `1–8`).

## 9. Acceptance test

Một client thật kết nối vào SoftAP của ESP32 phải:
1. Nhận IP trong subnet LAN đã cấu hình.
2. Nhận đúng gateway và DNS (LAN IP khi bật AdBlocker, hoặc upstream DNS khi tắt).
3. Truy cập được gateway upstream và trang quản trị (`http://192.168.50.1/` hoặc `http://wifilab.local/`).
4. Phân giải được tên miền và truy cập trang HTTPS Internet qua IPv4 NAT.
5. Vẫn mở được website quản trị khi mất kết nối router upstream.
6. Tự khôi phục truy cập Internet khi router upstream hoạt động trở lại.
