# 05 — Wi-Fi NAT Repeater Behavior

## 1. Topology

```text
Internet
   |
Upstream Wi-Fi router (2.4 GHz)
   |
ESP32-S3 STA (WAN side, DHCP client)
   |
IPv4 NAPT / lwIP forwarding
   |
ESP32-S3 SoftAP (LAN side, DHCP server)
   |
Phone / laptop / tablet clients
```

This is a routed NAT topology, not a transparent bridge. Clients behind the ESP32 use a separate IPv4 subnet.

## 2. State machine

States:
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

Transitions must be event-driven. The UI displays current state and last transition/error.

## 3. Boot sequence

1. Initialize NVS; handle version/full-page recovery.
2. Initialize netif and default event loop.
3. Load versioned configuration.
4. If unprovisioned, start setup AP and web server.
5. Create AP and STA netifs.
6. Configure AP LAN IP/subnet and DHCP pool.
7. Start APSTA.
8. Start web server on management AP.
9. If upstream credentials exist, connect STA.
10. On STA got-IP: verify subnet, DNS, route; enable NAPT on downstream AP interface.
11. Run connectivity check.
12. Publish status to UI.

Keep AP management available if upstream connection fails.

## 4. Channel behavior

ESP32-S3 has one 2.4GHz Wi-Fi radio. In APSTA mode, SoftAP and STA share the radio/channel. When the STA joins an upstream router, the AP follows the upstream channel. UI must display actual channel and explain that independent AP channel selection is not possible in this topology.

## 5. NAT activation

Do not assume APSTA implies NAT. Explicitly:
- Confirm IP forwarding and NAPT support in selected ESP-IDF/lwIP build.
- Configure correct netif routing.
- Enable NAPT on the downstream AP interface using supported API.
- Avoid enabling NAPT on STA.
- Ensure upstream route exists.
- Confirm LAN and WAN subnets do not overlap.
- Confirm DHCP server gives clients correct gateway and DNS.
- Verify real client traffic crosses NAT.

If ESP-IDF NAPT support/API differs, document the exact version-specific adaptation and tests. Do not copy code from an unrelated ESP-IDF version without compiling.

## 6. DHCP and DNS

- STA gets WAN address from upstream DHCP.
- SoftAP runs DHCP server.
- DHCP option router/gateway must point to AP LAN IP.
- DNS handed to clients must be reachable and valid.
- Preferred initial approach: pass through a valid upstream DNS address to AP DHCP clients, if supported by ESP-IDF netif DHCP server API.
- Alternative: implement a small DNS forwarder/proxy with strict packet bounds and timeout.
- Never set DHCP DNS to ESP32 LAN IP unless DNS proxy is implemented and tested.
- Rebind/renew client DHCP leases after changing LAN subnet.

## 7. Reconnect and recovery

- STA disconnect must not stop management AP or HTTP server.
- Reconnect worker uses bounded exponential backoff with jitter.
- Reset retry backoff on successful got-IP.
- Detect repeated auth failure and show useful error.
- Do not block Wi-Fi event handler.
- On reconnect, re-check channel, IP, subnet overlap, DNS and NAPT state.
- Ensure NAPT is not double-enabled; track state and handle API return codes.
- On failed configuration update, restore previous known-good config.

## 8. Throughput and expectations

- ESP32-S3 is a single-radio 2.4GHz device, not a high-performance repeater.
- Throughput and latency depend on upstream signal, radio airtime, CPU, lwIP buffers, encryption and client count.
- Do not advertise theoretical PHY rate as real Internet throughput.
- Benchmark with a local test endpoint and report measured results.
- Keep initial client limit conservative (e.g. 3–4), configurable within driver-supported limits.

## 9. Acceptance test

A real client connected to the ESP32 SoftAP must:
1. Receive IP in configured LAN subnet.
2. Receive correct gateway and DNS.
3. Reach the upstream gateway.
4. Resolve a domain.
5. Reach an Internet HTTPS endpoint.
6. Continue management access when upstream is unplugged.
7. Recover Internet access after upstream returns.
