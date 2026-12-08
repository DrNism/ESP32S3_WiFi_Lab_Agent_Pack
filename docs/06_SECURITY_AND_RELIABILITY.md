# 06 — Security and Reliability

## 1. Credential handling

- Never log Wi-Fi passwords, admin passwords, PSKs, cookies or tokens.
- Never return secrets in GET endpoints.
- Store credentials in NVS; use NVS encryption when provisioning and flash encryption strategy support it.
- Do not commit personal Wi-Fi credentials.
- Use placeholder values in sample config.
- Clear temporary password buffers after use where practical.

## 2. Web authentication

- Require admin setup on first boot.
- Password must be sufficiently long; enforce a sensible minimum (12 characters recommended).
- Use salted password hashing with a vetted implementation available in ESP-IDF; do not store plaintext admin password.
- Use random session IDs from ESP-IDF cryptographic RNG.
- HttpOnly and SameSite cookies; Secure only when HTTPS is actually configured.
- CSRF protection for state-changing endpoints.
- Rate-limit login attempts and destructive actions.
- Session expiration and logout.
- Do not expose admin API on upstream STA by default; bind management server to AP/local interface or enforce interface/IP policy.

## 3. Local HTTP caveat

The first MVP may use HTTP on the isolated SoftAP. Clearly warn users that HTTP does not encrypt credentials against a malicious device already on the same Wi-Fi. Do not claim browser-to-device encryption unless HTTPS is implemented and validated.

## 4. Input validation

- Validate SSID byte length and password length.
- Validate IP/netmask/pool ranges and subnet consistency.
- Validate URLs and hostnames for diagnostics.
- Limit JSON body size, string length, number of clients, scan frequency and job queue depth.
- Escape all user-provided strings before rendering in HTML.
- Use parameterized/structured JSON generation, not manual string concatenation.

## 5. Reliability

- Watchdog-safe tasks.
- No long operations in event handlers or HTTP request handlers.
- Bounded queues and ring buffers.
- Handle NVS full/corrupt/version mismatch.
- Handle Wi-Fi driver errors and partial initialization cleanup.
- Keep management AP available through upstream outages.
- Recovery AP mode if config invalid or STA cannot connect.
- Factory reset with explicit confirmation.
- Use OTA only after integrity and rollback strategy are implemented.

## 6. Safe operational scope

Allowed:
- Scan nearby beacon metadata for ordinary network discovery.
- Manage user-owned upstream and downstream networks.
- Measure RSSI, channel occupancy estimates, connectivity, latency and throughput on controlled endpoints.
- Inspect connection state and own AP client list.

Out of scope:
- Deauthentication/disassociation attacks.
- Jamming or interference.
- Credential capture, password cracking or phishing portals.
- Evil twin impersonation of third-party networks.
- Unauthorized traffic interception or content decryption.
- Scanning or exploiting third-party devices without authorization.
