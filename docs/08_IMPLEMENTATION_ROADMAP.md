# 08 — Implementation Roadmap

Agent must execute in phases and keep a checklist in `IMPLEMENTATION_STATUS.md`.

## Phase 0 — Inspect and establish baseline

- [ ] Inspect existing repository and preserve useful working code.
- [ ] Detect ESP-IDF version and target board configuration.
- [ ] Verify N16R8 flash and PSRAM configuration.
- [ ] Verify NAPT APIs/Kconfig in the selected IDF version.
- [ ] Create clean build baseline.
- [ ] Record assumptions and unresolved hardware-specific details.

Exit criteria: clean minimal ESP32-S3 build, no unverified NAPT assumptions.

## Phase 1 — Network foundation

- [ ] Initialize NVS, netif, event loop.
- [ ] Create AP and STA netifs.
- [ ] Start APSTA and keep management AP available.
- [ ] Configure LAN IP and DHCP pool.
- [ ] Connect STA to upstream using test credentials stored only locally.
- [ ] Detect upstream subnet and avoid overlap.
- [ ] Configure NAPT and verify actual forwarding.
- [ ] Implement reconnect worker/state machine.

Exit criteria: connected client gets IP and reaches Internet through NAT.

## Phase 2 — Website foundation

- [ ] Embed static website assets.
- [ ] Start HTTP server on AP management interface.
- [ ] Implement first-boot wizard and admin authentication.
- [ ] Implement REST API and input validation.
- [ ] Implement WebSocket status events.
- [ ] Add responsive dashboard.
- [ ] Ensure website still loads during upstream outage.

Exit criteria: all essential network state visible and manageable from browser.

## Phase 3 — Repeater configuration

- [ ] Wi-Fi scan from website.
- [ ] Select upstream or enter hidden SSID.
- [ ] Enter/replace upstream password.
- [ ] Configure AP SSID/password.
- [ ] Test-connect then apply transactionally.
- [ ] Persist config to NVS.
- [ ] Roll back failed configuration.
- [ ] Display actual channel and explain APSTA shared-channel behavior.

Exit criteria: user can configure and change repeater settings entirely in website.

## Phase 4 — Monitoring and tools

- [ ] Client list with accurate fields only.
- [ ] Upstream RSSI and link state.
- [ ] Channel distribution chart.
- [ ] Internet connectivity check.
- [ ] DNS/HTTP diagnostics.
- [ ] System resource monitor.
- [ ] Bounded logs.

Exit criteria: website provides live operational monitoring and diagnostics.

## Phase 5 — Hardening

- [ ] Login rate limiting and session expiry.
- [ ] CSRF protection.
- [ ] NVS schema migration.
- [ ] Heap/resource soak test.
- [ ] Recovery mode.
- [ ] Factory reset.
- [ ] OTA only if secure update and rollback are implemented.
- [ ] Full test report.

Exit criteria: no critical defects in acceptance matrix.

## Agent execution rules

- Work autonomously through phases where environment permits.
- Do not stop after generating a plan; implement, build, test and fix.
- Do not fabricate physical test results.
- If hardware is unavailable, run compile/static tests and clearly mark hardware tests `NOT VERIFIED`.
- After each phase update `IMPLEMENTATION_STATUS.md`.
- Keep changes small and build frequently.
- Never remove a working feature without documenting why.
- Ask the user only when a real blocker requires physical information (e.g. exact board USB/flash/PSRAM variant), not for ordinary implementation decisions.
