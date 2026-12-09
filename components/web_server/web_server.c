#include "web_server.h"
#include "config_store.h"
#include "app_core.h"
#include "wifi_manager.h"
#include "auth_manager.h"
#include "diagnostics.h"
#include "dns_adblock.h"
#include "system_monitor.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_http_server.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_log.h"
#include "lwip/sockets.h"
#include "cJSON.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/sha256.h"

static const char *TAG = "web_srv";

#define MAX_REQ_BODY_LEN 4096
#define MAX_WS_CLIENTS   3

extern const char index_html_start[] asm("_binary_index_html_start");
extern const char index_html_end[]   asm("_binary_index_html_end");
extern const char app_css_start[]    asm("_binary_app_css_start");
extern const char app_css_end[]      asm("_binary_app_css_end");
extern const char app_js_start[]     asm("_binary_app_js_start");
extern const char app_js_end[]       asm("_binary_app_js_end");

static httpd_handle_t s_server = NULL;
static SemaphoreHandle_t s_ws_mutex = NULL;
static int s_ws_fds[MAX_WS_CLIENTS];

/* ---- Security & Helper Functions ---- */

static bool check_ap_subnet_access(httpd_req_t *req)
{
    int sockfd = httpd_req_to_sockfd(req);
    struct sockaddr_storage addr;
    socklen_t len = sizeof(addr);
    if (getpeername(sockfd, (struct sockaddr *)&addr, &len) != 0) {
        return false;
    }
    uint32_t peer_ip = 0;
    if (addr.ss_family == AF_INET) {
        peer_ip = ((struct sockaddr_in *)&addr)->sin_addr.s_addr;
    } else if (addr.ss_family == AF_INET6) {
        /* Handle IPv4-mapped IPv6 address (::ffff:a.b.c.d) */
        struct sockaddr_in6 *s6 = (struct sockaddr_in6 *)&addr;
        uint32_t *w = (uint32_t *)&s6->sin6_addr;
        if (w[0] == 0 && w[1] == 0 && w[2] == htonl(0x0000FFFF)) {
            peer_ip = w[3];
        } else {
            return false;
        }
    } else {
        return false;
    }
    return wifi_manager_is_ip_in_ap_subnet(peer_ip);
}

static esp_err_t send_json_str(httpd_req_t *req, const char *status, const char *json_str)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    return httpd_resp_sendstr(req, json_str);
}

static esp_err_t send_json_obj(httpd_req_t *req, const char *status, cJSON *obj)
{
    char *str = cJSON_PrintUnformatted(obj);
    cJSON_Delete(obj);
    if (!str) {
        return send_json_str(req, "500 Internal Server Error", "{\"error\":\"Out of memory\"}");
    }
    esp_err_t ret = send_json_str(req, status, str);
    free(str);
    return ret;
}

static esp_err_t send_err(httpd_req_t *req, const char *status, const char *msg)
{
    cJSON *obj = cJSON_CreateObject();
    cJSON_AddStringToObject(obj, "error", msg);
    return send_json_obj(req, status, obj);
}

static bool extract_cookie_sid(httpd_req_t *req, char *out_sid, size_t sid_len)
{
    size_t hlen = httpd_req_get_hdr_value_len(req, "Cookie");
    if (hlen == 0 || hlen > 512) return false;
    char *buf = malloc(hlen + 1);
    if (!buf) return false;
    bool found = false;
    if (httpd_req_get_hdr_value_str(req, "Cookie", buf, hlen + 1) == ESP_OK) {
        const char *p = strstr(buf, "sid=");
        if (p) {
            p += 4;
            size_t i = 0;
            while (p[i] && p[i] != ';' && p[i] != ' ' && i + 1 < sid_len) {
                out_sid[i] = p[i];
                i++;
            }
            out_sid[i] = '\0';
            found = (i == AUTH_TOKEN_HEX_LEN);
        }
    }
    mbedtls_platform_zeroize(buf, hlen + 1);
    free(buf);
    return found;
}

static bool require_auth(httpd_req_t *req, bool require_csrf)
{
    if (!check_ap_subnet_access(req)) {
        send_err(req, "403 Forbidden", "Quan tri chi cho phep tu mang SoftAP noi bo");
        return false;
    }
    char sid[AUTH_TOKEN_HEX_LEN + 1] = {0};
    if (!extract_cookie_sid(req, sid, sizeof(sid)) ||
        !auth_manager_validate_session(sid, NULL, 0)) {
        send_err(req, "401 Unauthorized", "Phien dang nhap khong hop le hoac da het han");
        return false;
    }
    if (require_csrf) {
        char csrf[AUTH_TOKEN_HEX_LEN + 2] = {0};
        if (httpd_req_get_hdr_value_str(req, "X-CSRF-Token", csrf, sizeof(csrf)) != ESP_OK ||
            !auth_manager_validate_csrf(sid, csrf)) {
            mbedtls_platform_zeroize(sid, sizeof(sid));
            send_err(req, "403 Forbidden", "CSRF token khong hop le");
            return false;
        }
    }
    mbedtls_platform_zeroize(sid, sizeof(sid));
    return true;
}

static cJSON *read_json_body(httpd_req_t *req, char *err_buf, size_t err_len)
{
    if (req->content_len == 0) {
        return cJSON_CreateObject();
    }
    if (req->content_len > MAX_REQ_BODY_LEN) {
        snprintf(err_buf, err_len, "Noi dung request qua lon (toi da %d bytes)", MAX_REQ_BODY_LEN);
        return NULL;
    }
    char *buf = malloc(req->content_len + 1);
    if (!buf) {
        snprintf(err_buf, err_len, "Thieu bo nho");
        return NULL;
    }
    size_t received = 0;
    while (received < req->content_len) {
        int r = httpd_req_recv(req, buf + received, req->content_len - received);
        if (r <= 0) {
            mbedtls_platform_zeroize(buf, req->content_len + 1);
            free(buf);
            snprintf(err_buf, err_len, "Loi doc du lieu request");
            return NULL;
        }
        received += r;
    }
    buf[received] = '\0';
    cJSON *root = cJSON_Parse(buf);
    mbedtls_platform_zeroize(buf, req->content_len + 1);
    free(buf);
    if (!root) {
        snprintf(err_buf, err_len, "JSON khong hop le");
    }
    return root;
}

/* ---- Static Asset Handlers ---- */

static esp_err_t handle_static_index(httpd_req_t *req)
{
    if (!check_ap_subnet_access(req)) {
        ESP_LOGW(TAG, "Blocked GET / from non-AP subnet");
        return send_err(req, "403 Forbidden", "Access restricted to SoftAP LAN");
    }
    ESP_LOGI(TAG, "HTTP GET /");
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    return httpd_resp_send(req, index_html_start, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t handle_static_css(httpd_req_t *req)
{
    if (!check_ap_subnet_access(req)) return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Forbidden");
    httpd_resp_set_type(req, "text/css; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    return httpd_resp_send(req, app_css_start, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t handle_static_js(httpd_req_t *req)
{
    if (!check_ap_subnet_access(req)) return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Forbidden");
    ESP_LOGI(TAG, "HTTP GET /app.js");
    httpd_resp_set_type(req, "application/javascript; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    return httpd_resp_send(req, app_js_start, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t handle_favicon(httpd_req_t *req)
{
    httpd_resp_set_status(req, "204 No Content");
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t handle_captive_redirect(httpd_req_t *req)
{
    if (!check_ap_subnet_access(req)) return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Forbidden");
    wifi_runtime_status_t ws;
    wifi_manager_get_status(&ws);
    char loc[48];
    snprintf(loc, sizeof(loc), "http://%s/", ws.lan_ip[0] ? ws.lan_ip : "192.168.50.1");
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", loc);
    return httpd_resp_send(req, NULL, 0);
}

/* ---- Auth Handlers ---- */

static esp_err_t handle_auth_status(httpd_req_t *req)
{
    if (!check_ap_subnet_access(req)) return send_err(req, "403 Forbidden", "Forbidden");
    ESP_LOGI(TAG, "HTTP GET /api/v1/auth/status");
    bool prov = auth_manager_is_provisioned();
    char sid[AUTH_TOKEN_HEX_LEN + 1] = {0};
    char csrf[AUTH_TOKEN_HEX_LEN + 1] = {0};
    bool authed = extract_cookie_sid(req, sid, sizeof(sid)) &&
                  auth_manager_validate_session(sid, csrf, sizeof(csrf));
    mbedtls_platform_zeroize(sid, sizeof(sid));

    cJSON *obj = cJSON_CreateObject();
    cJSON_AddBoolToObject(obj, "provisioned", prov);
    cJSON_AddBoolToObject(obj, "authenticated", authed);
    cJSON_AddBoolToObject(obj, "setup_required", !prov);
    if (authed) {
        cJSON_AddStringToObject(obj, "csrf_token", csrf);
    }
    mbedtls_platform_zeroize(csrf, sizeof(csrf));
    return send_json_obj(req, "200 OK", obj);
}

static esp_err_t handle_auth_setup(httpd_req_t *req)
{
    if (!check_ap_subnet_access(req)) return send_err(req, "403 Forbidden", "Forbidden");
    char err[96] = {0};
    cJSON *body = read_json_body(req, err, sizeof(err));
    if (!body) return send_err(req, "400 Bad Request", err);

    cJSON *pw = cJSON_GetObjectItem(body, "admin_password");
    auth_session_tokens_t tokens;
    memset(&tokens, 0, sizeof(tokens));
    esp_err_t ret = auth_manager_setup_admin(cJSON_IsString(pw) ? pw->valuestring : NULL, &tokens, err, sizeof(err));
    cJSON_Delete(body);
    if (ret != ESP_OK) {
        return send_err(req, "400 Bad Request", err);
    }

    app_core_set_state(APP_STATE_AP_MANAGEMENT_READY, "Admin provisioned");
    char cookie[160];
    snprintf(cookie, sizeof(cookie), "sid=%s; Path=/; HttpOnly; SameSite=Strict", tokens.session_id);
    httpd_resp_set_hdr(req, "Set-Cookie", cookie);

    cJSON *res = cJSON_CreateObject();
    cJSON_AddBoolToObject(res, "ok", true);
    cJSON_AddStringToObject(res, "csrf_token", tokens.csrf_token);
    mbedtls_platform_zeroize(&tokens, sizeof(tokens));
    esp_err_t send_ret = send_json_obj(req, "200 OK", res);
    mbedtls_platform_zeroize(cookie, sizeof(cookie));
    return send_ret;
}

static esp_err_t handle_auth_login(httpd_req_t *req)
{
    if (!check_ap_subnet_access(req)) return send_err(req, "403 Forbidden", "Forbidden");
    char err[96] = {0};
    cJSON *body = read_json_body(req, err, sizeof(err));
    if (!body) return send_err(req, "400 Bad Request", err);

    cJSON *pw = cJSON_GetObjectItem(body, "password");
    auth_session_tokens_t tokens;
    memset(&tokens, 0, sizeof(tokens));
    bool rate_limited = false;
    esp_err_t ret = auth_manager_login(cJSON_IsString(pw) ? pw->valuestring : NULL,
                                       &tokens, &rate_limited, err, sizeof(err));
    cJSON_Delete(body);
    if (ret != ESP_OK) {
        return send_err(req, rate_limited ? "429 Too Many Requests" : "401 Unauthorized", err);
    }

    char cookie[160];
    snprintf(cookie, sizeof(cookie), "sid=%s; Path=/; HttpOnly; SameSite=Strict", tokens.session_id);
    httpd_resp_set_hdr(req, "Set-Cookie", cookie);

    cJSON *res = cJSON_CreateObject();
    cJSON_AddBoolToObject(res, "ok", true);
    cJSON_AddStringToObject(res, "csrf_token", tokens.csrf_token);
    mbedtls_platform_zeroize(&tokens, sizeof(tokens));
    esp_err_t send_ret = send_json_obj(req, "200 OK", res);
    mbedtls_platform_zeroize(cookie, sizeof(cookie));
    return send_ret;
}

static esp_err_t handle_auth_logout(httpd_req_t *req)
{
    if (!require_auth(req, true)) return ESP_OK;
    char sid[AUTH_TOKEN_HEX_LEN + 1] = {0};
    if (extract_cookie_sid(req, sid, sizeof(sid))) {
        auth_manager_logout(sid);
        mbedtls_platform_zeroize(sid, sizeof(sid));
    }
    httpd_resp_set_hdr(req, "Set-Cookie", "sid=; Path=/; Max-Age=0; HttpOnly; SameSite=Strict");
    return send_json_str(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t handle_auth_change_password(httpd_req_t *req)
{
    if (!require_auth(req, true)) return ESP_OK;
    char err[96] = {0};
    cJSON *body = read_json_body(req, err, sizeof(err));
    if (!body) return send_err(req, "400 Bad Request", err);

    cJSON *old_p = cJSON_GetObjectItem(body, "old_password");
    cJSON *new_p = cJSON_GetObjectItem(body, "new_password");
    esp_err_t ret = auth_manager_change_password(
        cJSON_IsString(old_p) ? old_p->valuestring : NULL,
        cJSON_IsString(new_p) ? new_p->valuestring : NULL,
        err, sizeof(err));
    cJSON_Delete(body);
    if (ret != ESP_OK) return send_err(req, "400 Bad Request", err);
    httpd_resp_set_hdr(req, "Set-Cookie", "sid=; Path=/; Max-Age=0; HttpOnly; SameSite=Strict");
    return send_json_str(req, "200 OK", "{\"ok\":true}");
}

/* ---- Status, Jobs, Wi-Fi, Repeater, Clients, Diagnostics, System ---- */

static esp_err_t handle_status(httpd_req_t *req)
{
    if (!require_auth(req, false)) return ESP_OK;

    sysmon_info_t si;
    system_monitor_get_info(&si);
    wifi_runtime_status_t ws;
    wifi_manager_get_status(&ws);
    internet_status_t inet;
    diagnostics_get_internet_status(&inet);
    char last_tr[128] = {0};
    app_core_get_last_transition(last_tr, sizeof(last_tr));

    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "app_state", app_core_state_str(app_core_get_state()));
    cJSON_AddStringToObject(root, "last_transition", last_tr);

    cJSON *dev = cJSON_AddObjectToObject(root, "device");
    cJSON_AddStringToObject(dev, "model", si.model);
    cJSON_AddStringToObject(dev, "firmware", si.firmware);
    cJSON_AddNumberToObject(dev, "uptime_seconds", si.uptime_seconds);
    cJSON_AddNumberToObject(dev, "heap_free", si.heap_free);
    cJSON_AddNumberToObject(dev, "psram_free", si.psram_free);
    cJSON_AddNumberToObject(dev, "chip_temp_c", ((int)(si.chip_temp_c * 10.0f)) / 10.0);
    cJSON_AddNumberToObject(dev, "tx_power_dbm", ws.wifi_tx_power_dbm);

    cJSON *up = cJSON_AddObjectToObject(root, "upstream");
    cJSON_AddStringToObject(up, "state", ws.sta_state);
    cJSON_AddStringToObject(up, "ssid", ws.sta_ssid);
    cJSON_AddNumberToObject(up, "rssi", ws.sta_rssi);
    cJSON_AddNumberToObject(up, "channel", ws.sta_channel);
    cJSON_AddStringToObject(up, "ip", ws.sta_ip);
    cJSON_AddStringToObject(up, "gateway", ws.sta_gateway);
    cJSON_AddStringToObject(up, "dns", ws.sta_dns);
    cJSON_AddStringToObject(up, "last_error", ws.sta_last_error);

    cJSON *ap = cJSON_AddObjectToObject(root, "access_point");
    cJSON_AddBoolToObject(ap, "enabled", ws.ap_enabled);
    cJSON_AddStringToObject(ap, "ssid", ws.ap_ssid);
    cJSON_AddStringToObject(ap, "ip", ws.lan_ip);
    cJSON_AddNumberToObject(ap, "channel", ws.ap_channel);
    cJSON_AddStringToObject(ap, "dns", ws.ap_dns);
    cJSON_AddNumberToObject(ap, "clients", ws.client_count);

    cJSON *nat = cJSON_AddObjectToObject(root, "nat");
    cJSON_AddBoolToObject(nat, "repeater_enabled", ws.repeater_enabled);
    cJSON_AddBoolToObject(nat, "enabled", ws.nat_enabled);
    cJSON_AddStringToObject(nat, "state", ws.nat_state);

    cJSON *in = cJSON_AddObjectToObject(root, "internet");
    cJSON_AddStringToObject(in, "state", inet.state);
    cJSON_AddNumberToObject(in, "last_check_ms", inet.last_check_ms);

    return send_json_obj(req, "200 OK", root);
}

static esp_err_t handle_wifi_scan(httpd_req_t *req)
{
    if (!require_auth(req, true)) return ESP_OK;
    if (app_job_has_active_of_type("scan")) {
        return send_err(req, "409 Conflict", "Dang co tac vu quet Wi-Fi dang chay");
    }
    char job_id[JOB_ID_MAX_LEN];
    if (app_job_create("scan", job_id, sizeof(job_id)) != ESP_OK) {
        return send_err(req, "503 Service Unavailable", "Hang doi tac vu da day");
    }
    if (wifi_manager_start_scan(job_id) != ESP_OK) {
        app_job_update(job_id, JOB_STATE_FAILED, 100, "Khong the khoi chay quet", NULL);
        return send_err(req, "500 Internal Server Error", "Khong the bat dau quet Wi-Fi");
    }
    cJSON *obj = cJSON_CreateObject();
    cJSON_AddStringToObject(obj, "job_id", job_id);
    cJSON_AddStringToObject(obj, "state", "queued");
    return send_json_obj(req, "202 Accepted", obj);
}

static esp_err_t handle_wifi_scan_latest(httpd_req_t *req)
{
    if (!require_auth(req, false)) return ESP_OK;
    wifi_scan_item_t *items = calloc(WIFI_MGR_MAX_SCAN_RESULTS, sizeof(wifi_scan_item_t));
    if (!items) return send_err(req, "500 Internal Server Error", "Out of memory");
    uint32_t ts = 0, dur = 0;
    size_t n = wifi_manager_get_last_scan(items, WIFI_MGR_MAX_SCAN_RESULTS, &ts, &dur);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "timestamp_s", ts);
    cJSON_AddNumberToObject(root, "duration_ms", dur);
    cJSON *arr = cJSON_AddArrayToObject(root, "networks");
    for (size_t i = 0; i < n; i++) {
        cJSON *it = cJSON_CreateObject();
        cJSON_AddStringToObject(it, "ssid", items[i].ssid);
        cJSON_AddStringToObject(it, "bssid", items[i].bssid);
        cJSON_AddNumberToObject(it, "rssi", items[i].rssi);
        cJSON_AddNumberToObject(it, "channel", items[i].channel);
        cJSON_AddStringToObject(it, "auth", items[i].auth);
        cJSON_AddItemToArray(arr, it);
    }
    free(items);
    return send_json_obj(req, "200 OK", root);
}

static esp_err_t handle_wifi_rssi_history(httpd_req_t *req)
{
    if (!require_auth(req, false)) return ESP_OK;
    rssi_sample_t samples[WIFI_MGR_RSSI_HISTORY_LEN];
    size_t n = wifi_manager_get_rssi_history(samples, WIFI_MGR_RSSI_HISTORY_LEN);
    cJSON *root = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(root, "samples");
    for (size_t i = 0; i < n; i++) {
        cJSON *it = cJSON_CreateObject();
        cJSON_AddNumberToObject(it, "uptime_s", samples[i].uptime_s);
        cJSON_AddNumberToObject(it, "rssi", samples[i].rssi);
        cJSON_AddItemToArray(arr, it);
    }
    return send_json_obj(req, "200 OK", root);
}

static esp_err_t handle_job_get(httpd_req_t *req)
{
    if (!require_auth(req, false)) return ESP_OK;
    const char *prefix = "/api/v1/jobs/";
    const char *job_id = req->uri + strlen(prefix);
    if (!job_id[0]) return send_err(req, "400 Bad Request", "Thieu job_id");

    app_job_t job;
    char *res_json = NULL;
    if (!app_job_get(job_id, &job, &res_json)) {
        return send_err(req, "404 Not Found", "Khong tim thay job_id");
    }

    cJSON *obj = cJSON_CreateObject();
    cJSON_AddStringToObject(obj, "job_id", job.job_id);
    cJSON_AddStringToObject(obj, "type", job.type);
    cJSON_AddStringToObject(obj, "state", app_job_state_str(job.state));
    cJSON_AddNumberToObject(obj, "progress", job.progress);
    cJSON_AddStringToObject(obj, "message", job.message);
    if (res_json) {
        cJSON *parsed = cJSON_Parse(res_json);
        if (parsed) {
            cJSON_AddItemToObject(obj, "result", parsed);
        }
        free(res_json);
    }
    return send_json_obj(req, "200 OK", obj);
}

static esp_err_t handle_repeater_config_get(httpd_req_t *req)
{
    if (!require_auth(req, false)) return ESP_OK;
    app_config_t cfg;
    config_store_get(&cfg);

    cJSON *obj = cJSON_CreateObject();
    cJSON_AddStringToObject(obj, "upstream_ssid", cfg.upstream_ssid);
    cJSON_AddBoolToObject(obj, "upstream_password_configured", cfg.upstream_pass[0] != '\0');
    cJSON_AddStringToObject(obj, "ap_ssid", cfg.ap_ssid);
    cJSON_AddBoolToObject(obj, "ap_password_configured", cfg.ap_pass[0] != '\0');
    cJSON_AddNumberToObject(obj, "ap_max_clients", cfg.ap_max_clients);
    cJSON_AddStringToObject(obj, "lan_ip", cfg.lan_ip);
    cJSON_AddStringToObject(obj, "lan_mask", cfg.lan_mask);
    cJSON_AddStringToObject(obj, "dhcp_start", cfg.dhcp_start);
    cJSON_AddStringToObject(obj, "dhcp_end", cfg.dhcp_end);
    cJSON_AddBoolToObject(obj, "auto_reconnect", cfg.auto_reconnect);
    cJSON_AddBoolToObject(obj, "repeater_enabled", cfg.repeater_enabled);
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
    return send_json_obj(req, "200 OK", obj);
}

static esp_err_t handle_repeater_config_put(httpd_req_t *req)
{
    if (!require_auth(req, true)) return ESP_OK;
    if (app_job_has_active_of_type("apply")) {
        return send_err(req, "409 Conflict", "Dang ap dung cau hinh khac");
    }

    char err[128] = {0};
    cJSON *body = read_json_body(req, err, sizeof(err));
    if (!body) return send_err(req, "400 Bad Request", err);

    app_config_t next_cfg;
    config_store_get(&next_cfg);
    bool test_upstream = false;

    cJSON *up = cJSON_GetObjectItem(body, "upstream");
    if (cJSON_IsObject(up)) {
        cJSON *ssid = cJSON_GetObjectItem(up, "ssid");
        cJSON *pass = cJSON_GetObjectItem(up, "password");
        if (cJSON_IsString(ssid)) {
            if (!config_validate_ssid(ssid->valuestring, true)) {
                cJSON_Delete(body);
                mbedtls_platform_zeroize(&next_cfg, sizeof(next_cfg));
                return send_err(req, "400 Bad Request", "Upstream SSID khong hop le (toi da 32 bytes)");
            }
            if (ssid->valuestring[0] != '\0') {
                if (strcmp(next_cfg.upstream_ssid, ssid->valuestring) != 0) {
                    test_upstream = true;
                }
                strlcpy(next_cfg.upstream_ssid, ssid->valuestring, sizeof(next_cfg.upstream_ssid));
                next_cfg.upstream_configured = true;
            }
        }
        if (cJSON_IsString(pass) && pass->valuestring[0] != '\0') {
            if (!config_validate_wifi_password(pass->valuestring, false)) {
                cJSON_Delete(body);
                mbedtls_platform_zeroize(&next_cfg, sizeof(next_cfg));
                return send_err(req, "400 Bad Request", "Mat khau upstream phai tu 8 den 63 ky tu");
            }
            strlcpy(next_cfg.upstream_pass, pass->valuestring, sizeof(next_cfg.upstream_pass));
            test_upstream = true;
        }
    }

    cJSON *ap = cJSON_GetObjectItem(body, "access_point");
    if (cJSON_IsObject(ap)) {
        cJSON *ssid = cJSON_GetObjectItem(ap, "ssid");
        cJSON *pass = cJSON_GetObjectItem(ap, "password");
        cJSON *maxc = cJSON_GetObjectItem(ap, "max_clients");
        if (cJSON_IsString(ssid)) {
            if (!config_validate_ssid(ssid->valuestring, false)) {
                cJSON_Delete(body);
                mbedtls_platform_zeroize(&next_cfg, sizeof(next_cfg));
                return send_err(req, "400 Bad Request", "SoftAP SSID khong hop le (1-32 bytes)");
            }
            strlcpy(next_cfg.ap_ssid, ssid->valuestring, sizeof(next_cfg.ap_ssid));
        }
        if (cJSON_IsString(pass) && pass->valuestring[0] != '\0') {
            if (!config_validate_wifi_password(pass->valuestring, false)) {
                cJSON_Delete(body);
                mbedtls_platform_zeroize(&next_cfg, sizeof(next_cfg));
                return send_err(req, "400 Bad Request", "Mat khau SoftAP phai tu 8 den 63 ky tu");
            }
            strlcpy(next_cfg.ap_pass, pass->valuestring, sizeof(next_cfg.ap_pass));
        }
        if (cJSON_IsNumber(maxc)) {
            int mc = maxc->valueint;
            if (mc < 1 || mc > 8) {
                cJSON_Delete(body);
                mbedtls_platform_zeroize(&next_cfg, sizeof(next_cfg));
                return send_err(req, "400 Bad Request", "So client toi da phai tu 1 den 8");
            }
            next_cfg.ap_max_clients = (uint8_t)mc;
        }
    }

    cJSON *lan = cJSON_GetObjectItem(body, "lan");
    if (cJSON_IsObject(lan)) {
        cJSON *ip = cJSON_GetObjectItem(lan, "ip");
        cJSON *mk = cJSON_GetObjectItem(lan, "mask");
        cJSON *ds = cJSON_GetObjectItem(lan, "dhcp_start");
        cJSON *de = cJSON_GetObjectItem(lan, "dhcp_end");
        const char *ip_s = cJSON_IsString(ip) ? ip->valuestring : next_cfg.lan_ip;
        const char *mk_s = cJSON_IsString(mk) ? mk->valuestring : next_cfg.lan_mask;
        const char *ds_s = cJSON_IsString(ds) ? ds->valuestring : next_cfg.dhcp_start;
        const char *de_s = cJSON_IsString(de) ? de->valuestring : next_cfg.dhcp_end;
        if (!config_validate_lan_settings(ip_s, mk_s, ds_s, de_s, err, sizeof(err))) {
            cJSON_Delete(body);
            mbedtls_platform_zeroize(&next_cfg, sizeof(next_cfg));
            return send_err(req, "400 Bad Request", err);
        }
        strlcpy(next_cfg.lan_ip, ip_s, sizeof(next_cfg.lan_ip));
        strlcpy(next_cfg.lan_mask, mk_s, sizeof(next_cfg.lan_mask));
        strlcpy(next_cfg.dhcp_start, ds_s, sizeof(next_cfg.dhcp_start));
        strlcpy(next_cfg.dhcp_end, de_s, sizeof(next_cfg.dhcp_end));
    }

    cJSON *ar = cJSON_GetObjectItem(body, "auto_reconnect");
    if (cJSON_IsBool(ar)) {
        next_cfg.auto_reconnect = cJSON_IsTrue(ar);
    }
    cJSON_Delete(body);

    char job_id[JOB_ID_MAX_LEN];
    if (app_job_create("apply", job_id, sizeof(job_id)) != ESP_OK) {
        mbedtls_platform_zeroize(&next_cfg, sizeof(next_cfg));
        return send_err(req, "503 Service Unavailable", "Hang doi tac vu da day");
    }

    esp_err_t ret = wifi_manager_start_apply_config(job_id, &next_cfg, test_upstream);
    mbedtls_platform_zeroize(&next_cfg, sizeof(next_cfg));
    if (ret != ESP_OK) {
        app_job_update(job_id, JOB_STATE_FAILED, 100, "Khong the dua cau hinh vao hang doi", NULL);
        return send_err(req, "500 Internal Server Error", "Loi ap dung cau hinh");
    }

    cJSON *obj = cJSON_CreateObject();
    cJSON_AddStringToObject(obj, "job_id", job_id);
    cJSON_AddStringToObject(obj, "state", "queued");
    return send_json_obj(req, "202 Accepted", obj);
}

static esp_err_t handle_repeater_connect(httpd_req_t *req)
{
    if (!require_auth(req, true)) return ESP_OK;
    char job_id[JOB_ID_MAX_LEN];
    if (app_job_create("conn", job_id, sizeof(job_id)) != ESP_OK) {
        return send_err(req, "503 Service Unavailable", "Hang doi tac vu da day");
    }
    wifi_manager_start_connect(job_id);
    cJSON *obj = cJSON_CreateObject();
    cJSON_AddStringToObject(obj, "job_id", job_id);
    cJSON_AddStringToObject(obj, "state", "queued");
    return send_json_obj(req, "202 Accepted", obj);
}

static esp_err_t handle_repeater_toggle(httpd_req_t *req)
{
    if (!require_auth(req, true)) return ESP_OK;
    char err[96] = {0};
    cJSON *body = read_json_body(req, err, sizeof(err));
    if (!body) return send_err(req, "400 Bad Request", err);
    cJSON *en = cJSON_GetObjectItem(body, "enabled");
    if (!cJSON_IsBool(en)) {
        cJSON_Delete(body);
        return send_err(req, "400 Bad Request", "Thieu tham so enabled (true/false)");
    }
    bool enable = cJSON_IsTrue(en);
    cJSON_Delete(body);
    if (wifi_manager_set_repeater_enabled(enable) != ESP_OK) {
        return send_err(req, "500 Internal Server Error", "Khong the thay doi trang thai Repeater");
    }
    cJSON *res = cJSON_CreateObject();
    cJSON_AddBoolToObject(res, "ok", true);
    cJSON_AddBoolToObject(res, "repeater_enabled", enable);
    return send_json_obj(req, "200 OK", res);
}

static esp_err_t handle_repeater_restart(httpd_req_t *req)
{
    if (!require_auth(req, true)) return ESP_OK;
    wifi_manager_restart_service();
    return send_json_str(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t handle_clients(httpd_req_t *req)
{
    if (!require_auth(req, false)) return ESP_OK;
    wifi_client_info_t list[WIFI_MGR_MAX_CLIENTS];
    size_t n = wifi_manager_get_clients(list, WIFI_MGR_MAX_CLIENTS);

    cJSON *root = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(root, "clients");
    for (size_t i = 0; i < n; i++) {
        cJSON *it = cJSON_CreateObject();
        cJSON_AddStringToObject(it, "mac", list[i].mac);
        cJSON_AddNumberToObject(it, "aid", list[i].aid);
        if (list[i].has_ip) {
            cJSON_AddStringToObject(it, "ip", list[i].ip);
        } else {
            cJSON_AddNullToObject(it, "ip");
        }
        cJSON_AddNumberToObject(it, "connected_seconds", list[i].connected_seconds);
        cJSON_AddItemToArray(arr, it);
    }
    return send_json_obj(req, "200 OK", root);
}

static esp_err_t handle_diag_ping(httpd_req_t *req)
{
    if (!require_auth(req, true)) return ESP_OK;
    char err[96] = {0};
    cJSON *body = read_json_body(req, err, sizeof(err));
    if (!body) return send_err(req, "400 Bad Request", err);
    cJSON *host = cJSON_GetObjectItem(body, "host");
    cJSON *cnt = cJSON_GetObjectItem(body, "count");
    const char *h = cJSON_IsString(host) ? host->valuestring : "";
    int c = cJSON_IsNumber(cnt) ? cnt->valueint : 4;
    if (!diagnostics_validate_host(h) || c < 1 || c > 10) {
        cJSON_Delete(body);
        return send_err(req, "400 Bad Request", "Host hoac so goi ping (1-10) khong hop le");
    }
    char job_id[JOB_ID_MAX_LEN];
    if (app_job_create("ping", job_id, sizeof(job_id)) != ESP_OK) {
        cJSON_Delete(body);
        return send_err(req, "503 Service Unavailable", "Hang doi day");
    }
    diagnostics_start_ping(job_id, h, (uint8_t)c);
    cJSON_Delete(body);
    cJSON *obj = cJSON_CreateObject();
    cJSON_AddStringToObject(obj, "job_id", job_id);
    cJSON_AddStringToObject(obj, "state", "queued");
    return send_json_obj(req, "202 Accepted", obj);
}

static esp_err_t handle_diag_dns(httpd_req_t *req)
{
    if (!require_auth(req, true)) return ESP_OK;
    char err[96] = {0};
    cJSON *body = read_json_body(req, err, sizeof(err));
    if (!body) return send_err(req, "400 Bad Request", err);
    cJSON *host = cJSON_GetObjectItem(body, "hostname");
    const char *h = cJSON_IsString(host) ? host->valuestring : "";
    if (!diagnostics_validate_host(h)) {
        cJSON_Delete(body);
        return send_err(req, "400 Bad Request", "Hostname khong hop le");
    }
    char job_id[JOB_ID_MAX_LEN];
    if (app_job_create("dns", job_id, sizeof(job_id)) != ESP_OK) {
        cJSON_Delete(body);
        return send_err(req, "503 Service Unavailable", "Hang doi day");
    }
    diagnostics_start_dns(job_id, h);
    cJSON_Delete(body);
    cJSON *obj = cJSON_CreateObject();
    cJSON_AddStringToObject(obj, "job_id", job_id);
    cJSON_AddStringToObject(obj, "state", "queued");
    return send_json_obj(req, "202 Accepted", obj);
}

static esp_err_t handle_diag_http(httpd_req_t *req)
{
    if (!require_auth(req, true)) return ESP_OK;
    char err[96] = {0};
    cJSON *body = read_json_body(req, err, sizeof(err));
    if (!body) return send_err(req, "400 Bad Request", err);
    cJSON *url = cJSON_GetObjectItem(body, "url");
    cJSON *to = cJSON_GetObjectItem(body, "timeout_ms");
    const char *u = cJSON_IsString(url) ? url->valuestring : "";
    int timeout_ms = cJSON_IsNumber(to) ? to->valueint : 5000;
    if (!diagnostics_validate_url(u) || timeout_ms < 1000 || timeout_ms > 10000) {
        cJSON_Delete(body);
        return send_err(req, "400 Bad Request", "URL (http/https) hoac timeout (1000-10000ms) khong hop le");
    }
    char job_id[JOB_ID_MAX_LEN];
    if (app_job_create("http", job_id, sizeof(job_id)) != ESP_OK) {
        cJSON_Delete(body);
        return send_err(req, "503 Service Unavailable", "Hang doi day");
    }
    diagnostics_start_http(job_id, u, (uint32_t)timeout_ms);
    cJSON_Delete(body);
    cJSON *obj = cJSON_CreateObject();
    cJSON_AddStringToObject(obj, "job_id", job_id);
    cJSON_AddStringToObject(obj, "state", "queued");
    return send_json_obj(req, "202 Accepted", obj);
}

static esp_err_t handle_repeater_profiles_get(httpd_req_t *req)
{
    if (!require_auth(req, false)) return ESP_OK;
    app_config_t cfg;
    config_store_get(&cfg);
    cJSON *root = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(root, "profiles");
    for (int i = 0; i < CONFIG_MAX_PROFILES; i++) {
        if (cfg.backup_profiles[i].in_use) {
            cJSON *it = cJSON_CreateObject();
            cJSON_AddNumberToObject(it, "slot", i);
            cJSON_AddStringToObject(it, "ssid", cfg.backup_profiles[i].ssid);
            cJSON_AddBoolToObject(it, "password_configured", cfg.backup_profiles[i].pass[0] != '\0');
            cJSON_AddItemToArray(arr, it);
        }
    }
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
    return send_json_obj(req, "200 OK", root);
}

static esp_err_t handle_repeater_profiles_put(httpd_req_t *req)
{
    if (!require_auth(req, true)) return ESP_OK;
    char err[96] = {0};
    cJSON *body = read_json_body(req, err, sizeof(err));
    if (!body) return send_err(req, "400 Bad Request", err);

    cJSON *slot_j = cJSON_GetObjectItem(body, "slot");
    cJSON *action_j = cJSON_GetObjectItem(body, "action");
    int slot = cJSON_IsNumber(slot_j) ? slot_j->valueint : -1;
    if (slot < 0 || slot >= CONFIG_MAX_PROFILES) {
        cJSON_Delete(body);
        return send_err(req, "400 Bad Request", "Slot profile khong hop le (0-2)");
    }

    app_config_t cfg;
    config_store_get(&cfg);
    if (cJSON_IsString(action_j) && strcmp(action_j->valuestring, "delete") == 0) {
        mbedtls_platform_zeroize(&cfg.backup_profiles[slot], sizeof(cfg.backup_profiles[slot]));
    } else {
        cJSON *ssid_j = cJSON_GetObjectItem(body, "ssid");
        cJSON *pass_j = cJSON_GetObjectItem(body, "password");
        if (!cJSON_IsString(ssid_j) || !config_validate_ssid(ssid_j->valuestring, false)) {
            cJSON_Delete(body);
            mbedtls_platform_zeroize(&cfg, sizeof(cfg));
            return send_err(req, "400 Bad Request", "SSID du phong khong hop le");
        }
        const char *pw = cJSON_IsString(pass_j) ? pass_j->valuestring : "";
        if (pw[0] != '\0' && !config_validate_wifi_password(pw, false)) {
            cJSON_Delete(body);
            mbedtls_platform_zeroize(&cfg, sizeof(cfg));
            return send_err(req, "400 Bad Request", "Mat khau Wi-Fi du phong phai tu 8-63 ky tu");
        }
        cfg.backup_profiles[slot].in_use = true;
        strlcpy(cfg.backup_profiles[slot].ssid, ssid_j->valuestring, sizeof(cfg.backup_profiles[slot].ssid));
        if (pw[0] != '\0') {
            strlcpy(cfg.backup_profiles[slot].pass, pw, sizeof(cfg.backup_profiles[slot].pass));
        }
    }
    cJSON_Delete(body);
    esp_err_t ret = config_store_save(&cfg);
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
    if (ret != ESP_OK) return send_err(req, "500 Internal Server Error", "Loi luu NVS");
    system_monitor_log("info", "Updated backup Wi-Fi profile slot %d", slot);
    return send_json_str(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t handle_clients_acl_get(httpd_req_t *req)
{
    if (!require_auth(req, false)) return ESP_OK;
    app_config_t cfg;
    config_store_get(&cfg);
    cJSON *root = cJSON_CreateObject();
    const char *mstr = cfg.mac_filter_mode == MAC_FILTER_BLOCKLIST ? "blocklist" :
                       (cfg.mac_filter_mode == MAC_FILTER_ALLOWLIST ? "allowlist" : "disabled");
    cJSON_AddStringToObject(root, "mode", mstr);
    cJSON *arr = cJSON_AddArrayToObject(root, "macs");
    for (uint8_t i = 0; i < cfg.mac_rule_count && i < CONFIG_MAX_MAC_RULES; i++) {
        char m[18];
        snprintf(m, sizeof(m), "%02X:%02X:%02X:%02X:%02X:%02X",
                 cfg.mac_rules[i][0], cfg.mac_rules[i][1], cfg.mac_rules[i][2],
                 cfg.mac_rules[i][3], cfg.mac_rules[i][4], cfg.mac_rules[i][5]);
        cJSON_AddItemToArray(arr, cJSON_CreateString(m));
    }
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
    return send_json_obj(req, "200 OK", root);
}

static esp_err_t handle_clients_acl_put(httpd_req_t *req)
{
    if (!require_auth(req, true)) return ESP_OK;
    char err[96] = {0};
    cJSON *body = read_json_body(req, err, sizeof(err));
    if (!body) return send_err(req, "400 Bad Request", err);

    app_config_t cfg;
    config_store_get(&cfg);

    cJSON *mode_j = cJSON_GetObjectItem(body, "mode");
    if (cJSON_IsString(mode_j)) {
        if (strcmp(mode_j->valuestring, "blocklist") == 0) cfg.mac_filter_mode = MAC_FILTER_BLOCKLIST;
        else if (strcmp(mode_j->valuestring, "allowlist") == 0) cfg.mac_filter_mode = MAC_FILTER_ALLOWLIST;
        else cfg.mac_filter_mode = MAC_FILTER_DISABLED;
    }

    cJSON *macs_j = cJSON_GetObjectItem(body, "macs");
    if (cJSON_IsArray(macs_j)) {
        cfg.mac_rule_count = 0;
        cJSON *it = NULL;
        cJSON_ArrayForEach(it, macs_j) {
            if (cfg.mac_rule_count >= CONFIG_MAX_MAC_RULES) break;
            uint8_t parsed[6];
            if (cJSON_IsString(it) && config_parse_mac(it->valuestring, parsed)) {
                memcpy(cfg.mac_rules[cfg.mac_rule_count], parsed, 6);
                cfg.mac_rule_count++;
            } else {
                cJSON_Delete(body);
                mbedtls_platform_zeroize(&cfg, sizeof(cfg));
                return send_err(req, "400 Bad Request", "Dia chi MAC khong hop le (dinh dang AA:BB:CC:DD:EE:FF)");
            }
        }
    }
    cJSON_Delete(body);
    esp_err_t ret = config_store_save(&cfg);
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
    if (ret != ESP_OK) return send_err(req, "500 Internal Server Error", "Loi luu ACL vao NVS");
    wifi_manager_enforce_mac_acl();
    system_monitor_log("info", "SoftAP MAC ACL updated");
    return send_json_str(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t handle_diag_wol(httpd_req_t *req)
{
    if (!require_auth(req, true)) return ESP_OK;
    char err[96] = {0};
    cJSON *body = read_json_body(req, err, sizeof(err));
    if (!body) return send_err(req, "400 Bad Request", err);
    cJSON *mac_j = cJSON_GetObjectItem(body, "mac");
    uint8_t mac[6];
    if (!cJSON_IsString(mac_j) || !config_parse_mac(mac_j->valuestring, mac)) {
        cJSON_Delete(body);
        return send_err(req, "400 Bad Request", "Dia chi MAC khong hop le (AA:BB:CC:DD:EE:FF)");
    }
    cJSON_Delete(body);
    if (diagnostics_send_wol(mac) != ESP_OK) {
        return send_err(req, "500 Internal Server Error", "Gui goi Wake-on-LAN that bai");
    }
    return send_json_str(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t handle_diag_latency_history(httpd_req_t *req)
{
    if (!require_auth(req, false)) return ESP_OK;
    diag_latency_sample_t samples[DIAG_LATENCY_HIST_LEN];
    size_t n = diagnostics_get_latency_history(samples, DIAG_LATENCY_HIST_LEN);
    cJSON *root = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(root, "samples");
    uint32_t ok_cnt = 0;
    for (size_t i = 0; i < n; i++) {
        cJSON *it = cJSON_CreateObject();
        cJSON_AddNumberToObject(it, "uptime_s", samples[i].uptime_s);
        cJSON_AddNumberToObject(it, "latency_ms", samples[i].latency_ms);
        cJSON_AddBoolToObject(it, "ok", samples[i].ok);
        if (samples[i].ok) ok_cnt++;
        cJSON_AddItemToArray(arr, it);
    }
    cJSON_AddNumberToObject(root, "uptime_pct", n > 0 ? (int)((ok_cnt * 100) / n) : 0);
    return send_json_obj(req, "200 OK", root);
}

static esp_err_t handle_diag_speedtest(httpd_req_t *req)
{
    if (!require_auth(req, true)) return ESP_OK;
    char err[96] = {0};
    cJSON *body = read_json_body(req, err, sizeof(err));
    if (!body) return send_err(req, "400 Bad Request", err);
    cJSON *url = cJSON_GetObjectItem(body, "url");
    cJSON *to = cJSON_GetObjectItem(body, "timeout_ms");
    const char *u = cJSON_IsString(url) ? url->valuestring : "";
    int timeout_ms = cJSON_IsNumber(to) ? to->valueint : 8000;
    if (!diagnostics_validate_url(u) || timeout_ms < 2000 || timeout_ms > 15000) {
        cJSON_Delete(body);
        return send_err(req, "400 Bad Request", "URL hoac timeout (2000-15000ms) khong hop le");
    }
    char job_id[JOB_ID_MAX_LEN];
    if (app_job_create("spd", job_id, sizeof(job_id)) != ESP_OK) {
        cJSON_Delete(body);
        return send_err(req, "503 Service Unavailable", "Hang doi day");
    }
    diagnostics_start_speedtest(job_id, u, (uint32_t)timeout_ms);
    cJSON_Delete(body);
    cJSON *obj = cJSON_CreateObject();
    cJSON_AddStringToObject(obj, "job_id", job_id);
    cJSON_AddStringToObject(obj, "state", "queued");
    return send_json_obj(req, "202 Accepted", obj);
}

static void delayed_reboot_task(void *arg);

static esp_err_t handle_sys_ota(httpd_req_t *req)
{
    if (!require_auth(req, true)) return ESP_OK;
    if (req->content_len < 65536 || req->content_len > 3 * 1024 * 1024) {
        return send_err(req, "400 Bad Request", "Kich thuoc file firmware khong hop le (64KB - 3MB)");
    }

    char expected_sha[66] = {0};
    httpd_req_get_hdr_value_str(req, "X-Expected-SHA256", expected_sha, sizeof(expected_sha));

    const esp_partition_t *update_part = esp_ota_get_next_update_partition(NULL);
    if (!update_part) {
        return send_err(req, "500 Internal Server Error", "Khong tim thay phan vung OTA");
    }

    esp_ota_handle_t ota_hdl = 0;
    esp_err_t ret = esp_ota_begin(update_part, OTA_WITH_SEQUENTIAL_WRITES, &ota_hdl);
    if (ret != ESP_OK) {
        return send_err(req, "500 Internal Server Error", "esp_ota_begin that bai");
    }

    char *buf = malloc(4096);
    if (!buf) {
        esp_ota_abort(ota_hdl);
        return send_err(req, "500 Internal Server Error", "Out of memory");
    }

    mbedtls_sha256_context sha_ctx;
    mbedtls_sha256_init(&sha_ctx);
    mbedtls_sha256_starts(&sha_ctx, 0);

    size_t remaining = req->content_len;
    bool ok = true;
    while (remaining > 0) {
        size_t to_read = remaining > 4096 ? 4096 : remaining;
        int r = httpd_req_recv(req, buf, to_read);
        if (r <= 0) {
            if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
            ok = false;
            break;
        }
        mbedtls_sha256_update(&sha_ctx, (const unsigned char *)buf, (size_t)r);
        if (esp_ota_write(ota_hdl, buf, (size_t)r) != ESP_OK) {
            ok = false;
            break;
        }
        remaining -= (size_t)r;
    }
    free(buf);

    uint8_t digest[32];
    mbedtls_sha256_finish(&sha_ctx, digest);
    mbedtls_sha256_free(&sha_ctx);

    char actual_sha[65];
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        actual_sha[i * 2] = hex[(digest[i] >> 4) & 0x0F];
        actual_sha[i * 2 + 1] = hex[digest[i] & 0x0F];
    }
    actual_sha[64] = '\0';

    if (!ok) {
        esp_ota_abort(ota_hdl);
        return send_err(req, "500 Internal Server Error", "Loi nhan/ghi du lieu OTA");
    }
    if (expected_sha[0] != '\0' && strcasecmp(expected_sha, actual_sha) != 0) {
        esp_ota_abort(ota_hdl);
        system_monitor_log("error", "OTA aborted: SHA-256 mismatch");
        return send_err(req, "400 Bad Request", "SHA-256 khong khop; da huy cap nhat OTA");
    }

    if (esp_ota_end(ota_hdl) != ESP_OK || esp_ota_set_boot_partition(update_part) != ESP_OK) {
        return send_err(req, "400 Bad Request", "File firmware khong hop le hoac loi xac thuc image");
    }

    system_monitor_log("warn", "Web OTA succeeded -> %s (SHA256=%.16s...), rebooting", update_part->label, actual_sha);
    cJSON *res = cJSON_CreateObject();
    cJSON_AddBoolToObject(res, "ok", true);
    cJSON_AddStringToObject(res, "partition", update_part->label);
    cJSON_AddStringToObject(res, "sha256", actual_sha);
    esp_err_t sret = send_json_obj(req, "200 OK", res);
    xTaskCreate(delayed_reboot_task, "ota_reboot", 2048, NULL, 5, NULL);
    return sret;
}

static esp_err_t handle_pro_settings_get(httpd_req_t *req)
{
    if (!require_auth(req, false)) return ESP_OK;
    app_config_t cfg;
    config_store_get(&cfg);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "custom_dns", cfg.custom_dns);
    cJSON_AddNumberToObject(root, "wifi_tx_power_dbm", cfg.wifi_tx_power_dbm);
    cJSON_AddBoolToObject(root, "wifi_ps_disabled", cfg.wifi_ps_disabled);
    cJSON *arr = cJSON_AddArrayToObject(root, "portmaps");
    for (uint8_t i = 0; i < cfg.portmap_count && i < CONFIG_MAX_PORTMAPS; i++) {
        cJSON *it = cJSON_CreateObject();
        cJSON_AddStringToObject(it, "proto", cfg.portmaps[i].proto == 17 ? "UDP" : "TCP");
        cJSON_AddNumberToObject(it, "ext_port", cfg.portmaps[i].ext_port);
        cJSON_AddStringToObject(it, "int_ip", cfg.portmaps[i].int_ip);
        cJSON_AddNumberToObject(it, "int_port", cfg.portmaps[i].int_port);
        cJSON_AddStringToObject(it, "desc", cfg.portmaps[i].desc);
        cJSON_AddItemToArray(arr, it);
    }
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
    return send_json_obj(req, "200 OK", root);
}

static esp_err_t handle_pro_settings_put(httpd_req_t *req)
{
    if (!require_auth(req, true)) return ESP_OK;
    char err[96] = {0};
    cJSON *body = read_json_body(req, err, sizeof(err));
    if (!body) return send_err(req, "400 Bad Request", err);

    app_config_t cfg;
    config_store_get(&cfg);

    cJSON *dns_j = cJSON_GetObjectItem(body, "custom_dns");
    if (cJSON_IsString(dns_j)) {
        if (dns_j->valuestring[0] != '\0' && !config_validate_ipv4(dns_j->valuestring, NULL)) {
            cJSON_Delete(body);
            mbedtls_platform_zeroize(&cfg, sizeof(cfg));
            return send_err(req, "400 Bad Request", "Dia chi Custom DNS IPv4 khong hop le");
        }
        strlcpy(cfg.custom_dns, dns_j->valuestring, sizeof(cfg.custom_dns));
    }

    cJSON *tx_j = cJSON_GetObjectItem(body, "wifi_tx_power_dbm");
    if (cJSON_IsNumber(tx_j)) {
        int p = tx_j->valueint;
        if (p < 8 || p > 20) {
            cJSON_Delete(body);
            mbedtls_platform_zeroize(&cfg, sizeof(cfg));
            return send_err(req, "400 Bad Request", "TX Power phai tu 8 den 20 dBm");
        }
        cfg.wifi_tx_power_dbm = (uint8_t)p;
    }

    cJSON *ps_j = cJSON_GetObjectItem(body, "wifi_ps_disabled");
    if (cJSON_IsBool(ps_j)) {
        cfg.wifi_ps_disabled = cJSON_IsTrue(ps_j);
    }

    cJSON *pms_j = cJSON_GetObjectItem(body, "portmaps");
    if (cJSON_IsArray(pms_j)) {
        cfg.portmap_count = 0;
        cJSON *it = NULL;
        cJSON_ArrayForEach(it, pms_j) {
            if (cfg.portmap_count >= CONFIG_MAX_PORTMAPS) break;
            cJSON *pr = cJSON_GetObjectItem(it, "proto");
            cJSON *ep = cJSON_GetObjectItem(it, "ext_port");
            cJSON *ip = cJSON_GetObjectItem(it, "int_ip");
            cJSON *dp = cJSON_GetObjectItem(it, "int_port");
            cJSON *ds = cJSON_GetObjectItem(it, "desc");
            if (!cJSON_IsNumber(ep) || !cJSON_IsNumber(dp) || !cJSON_IsString(ip) ||
                ep->valueint < 1 || ep->valueint > 65535 ||
                dp->valueint < 1 || dp->valueint > 65535 ||
                !config_validate_ipv4(ip->valuestring, NULL)) {
                cJSON_Delete(body);
                mbedtls_platform_zeroize(&cfg, sizeof(cfg));
                return send_err(req, "400 Bad Request", "Luat Port Forwarding khong hop le");
            }
            portmap_rule_t *r = &cfg.portmaps[cfg.portmap_count++];
            memset(r, 0, sizeof(*r));
            r->proto = (cJSON_IsString(pr) && strcasecmp(pr->valuestring, "UDP") == 0) ? 17 : 6;
            r->ext_port = (uint16_t)ep->valueint;
            strlcpy(r->int_ip, ip->valuestring, sizeof(r->int_ip));
            r->int_port = (uint16_t)dp->valueint;
            if (cJSON_IsString(ds)) strlcpy(r->desc, ds->valuestring, sizeof(r->desc));
        }
    }
    cJSON_Delete(body);

    esp_err_t ret = config_store_save(&cfg);
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
    if (ret != ESP_OK) return send_err(req, "500 Internal Server Error", "Loi luu cau hinh NVS");

    wifi_manager_apply_pro_settings();
    return send_json_str(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t handle_sys_backup(httpd_req_t *req)
{
    if (!require_auth(req, false)) return ESP_OK;
    app_config_t cfg;
    config_store_get(&cfg);

    /* Non-secret configuration export ONLY (never exports passwords or hashes) */
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "schema_version", cfg.schema_version);
    cJSON_AddStringToObject(root, "ap_ssid", cfg.ap_ssid);
    cJSON_AddNumberToObject(root, "ap_max_clients", cfg.ap_max_clients);
    cJSON_AddStringToObject(root, "lan_ip", cfg.lan_ip);
    cJSON_AddStringToObject(root, "lan_mask", cfg.lan_mask);
    cJSON_AddStringToObject(root, "dhcp_start", cfg.dhcp_start);
    cJSON_AddStringToObject(root, "dhcp_end", cfg.dhcp_end);
    cJSON_AddBoolToObject(root, "auto_reconnect", cfg.auto_reconnect);
    cJSON_AddBoolToObject(root, "repeater_enabled", cfg.repeater_enabled);
    cJSON_AddStringToObject(root, "custom_dns", cfg.custom_dns);
    cJSON_AddNumberToObject(root, "wifi_tx_power_dbm", cfg.wifi_tx_power_dbm);
    cJSON_AddBoolToObject(root, "wifi_ps_disabled", cfg.wifi_ps_disabled);
    cJSON_AddNumberToObject(root, "mac_filter_mode", cfg.mac_filter_mode);
    cJSON *macs = cJSON_AddArrayToObject(root, "macs");
    for (uint8_t i = 0; i < cfg.mac_rule_count && i < CONFIG_MAX_MAC_RULES; i++) {
        char m[18];
        snprintf(m, sizeof(m), "%02X:%02X:%02X:%02X:%02X:%02X",
                 cfg.mac_rules[i][0], cfg.mac_rules[i][1], cfg.mac_rules[i][2],
                 cfg.mac_rules[i][3], cfg.mac_rules[i][4], cfg.mac_rules[i][5]);
        cJSON_AddItemToArray(macs, cJSON_CreateString(m));
    }
    cJSON *pms = cJSON_AddArrayToObject(root, "portmaps");
    for (uint8_t i = 0; i < cfg.portmap_count && i < CONFIG_MAX_PORTMAPS; i++) {
        cJSON *it = cJSON_CreateObject();
        cJSON_AddStringToObject(it, "proto", cfg.portmaps[i].proto == 17 ? "UDP" : "TCP");
        cJSON_AddNumberToObject(it, "ext_port", cfg.portmaps[i].ext_port);
        cJSON_AddStringToObject(it, "int_ip", cfg.portmaps[i].int_ip);
        cJSON_AddNumberToObject(it, "int_port", cfg.portmaps[i].int_port);
        cJSON_AddStringToObject(it, "desc", cfg.portmaps[i].desc);
        cJSON_AddItemToArray(pms, it);
    }
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
    return send_json_obj(req, "200 OK", root);
}

static esp_err_t handle_sys_restore(httpd_req_t *req)
{
    if (!require_auth(req, true)) return ESP_OK;
    char err[128] = {0};
    cJSON *body = read_json_body(req, err, sizeof(err));
    if (!body) return send_err(req, "400 Bad Request", err);

    app_config_t cfg;
    config_store_get(&cfg);

    cJSON *v;
    if ((v = cJSON_GetObjectItem(body, "ap_ssid")) && cJSON_IsString(v) && config_validate_ssid(v->valuestring, false)) {
        strlcpy(cfg.ap_ssid, v->valuestring, sizeof(cfg.ap_ssid));
    }
    if ((v = cJSON_GetObjectItem(body, "ap_max_clients")) && cJSON_IsNumber(v) && v->valueint >= 1 && v->valueint <= 8) {
        cfg.ap_max_clients = (uint8_t)v->valueint;
    }
    if ((v = cJSON_GetObjectItem(body, "custom_dns")) && cJSON_IsString(v) &&
        (v->valuestring[0] == '\0' || config_validate_ipv4(v->valuestring, NULL))) {
        strlcpy(cfg.custom_dns, v->valuestring, sizeof(cfg.custom_dns));
    }
    if ((v = cJSON_GetObjectItem(body, "wifi_tx_power_dbm")) && cJSON_IsNumber(v) && v->valueint >= 8 && v->valueint <= 20) {
        cfg.wifi_tx_power_dbm = (uint8_t)v->valueint;
    }
    if ((v = cJSON_GetObjectItem(body, "wifi_ps_disabled")) && cJSON_IsBool(v)) {
        cfg.wifi_ps_disabled = cJSON_IsTrue(v);
    }
    if ((v = cJSON_GetObjectItem(body, "auto_reconnect")) && cJSON_IsBool(v)) {
        cfg.auto_reconnect = cJSON_IsTrue(v);
    }
    cJSON_Delete(body);

    esp_err_t ret = config_store_save(&cfg);
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
    if (ret != ESP_OK) return send_err(req, "500 Internal Server Error", "Loi khoi phuc cau hinh");
    wifi_manager_apply_pro_settings();
    system_monitor_log("info", "Restored non-secret config from JSON backup");
    return send_json_str(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t handle_adblock_status(httpd_req_t *req)
{
    if (!require_auth(req, false)) return ESP_OK;
    adblock_stats_t *st = calloc(1, sizeof(adblock_stats_t));
    app_config_t *cfg = calloc(1, sizeof(app_config_t));
    if (!st || !cfg) {
        free(st); free(cfg);
        return send_err(req, "500 Internal Server Error", "Out of memory");
    }
    dns_adblock_get_stats(st);
    config_store_get(cfg);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "running", st->running);
    cJSON_AddBoolToObject(root, "enabled", st->enabled);
    cJSON_AddBoolToObject(root, "hybrid_adguard", st->hybrid_adguard);
    cJSON_AddBoolToObject(root, "persisted_spiffs", st->persisted_spiffs);
    cJSON_AddStringToObject(root, "upstream_dns", st->upstream_dns);
    cJSON_AddNumberToObject(root, "total_queries", st->total_queries);
    cJSON_AddNumberToObject(root, "blocked_queries", st->blocked_queries);
    cJSON_AddNumberToObject(root, "cache_hits", st->cache_hits);
    cJSON_AddNumberToObject(root, "builtin_rules", st->builtin_rules);
    cJSON_AddNumberToObject(root, "synced_rules", st->synced_rules);

    cJSON *bl = cJSON_AddArrayToObject(root, "blocklist");
    for (uint8_t i = 0; i < cfg->adblock_block_count && i < CONFIG_MAX_ADBLOCK; i++) {
        cJSON_AddItemToArray(bl, cJSON_CreateString(cfg->adblock_blocklist[i]));
    }
    cJSON *al = cJSON_AddArrayToObject(root, "allowlist");
    for (uint8_t i = 0; i < cfg->adblock_allow_count && i < CONFIG_MAX_ALLOWLIST; i++) {
        cJSON_AddItemToArray(al, cJSON_CreateString(cfg->adblock_allowlist[i]));
    }
    cJSON *rec = cJSON_AddArrayToObject(root, "recent_blocked");
    for (size_t i = 0; i < st->recent_count; i++) {
        cJSON *it = cJSON_CreateObject();
        cJSON_AddStringToObject(it, "domain", st->recent[i].domain);
        cJSON_AddNumberToObject(it, "uptime_s", st->recent[i].uptime_s);
        cJSON_AddItemToArray(rec, it);
    }
    cJSON *ql = cJSON_AddArrayToObject(root, "query_log");
    for (size_t i = 0; i < st->qlog_count; i++) {
        cJSON *it = cJSON_CreateObject();
        cJSON_AddStringToObject(it, "client_ip", st->qlog[i].client_ip);
        cJSON_AddStringToObject(it, "domain", st->qlog[i].domain);
        cJSON_AddStringToObject(it, "action", st->qlog[i].action);
        cJSON_AddNumberToObject(it, "uptime_s", st->qlog[i].uptime_s);
        cJSON_AddItemToArray(ql, it);
    }
    cJSON *top = cJSON_AddArrayToObject(root, "top_domains");
    for (size_t i = 0; i < st->top_count; i++) {
        cJSON *it = cJSON_CreateObject();
        cJSON_AddStringToObject(it, "domain", st->top[i].domain);
        cJSON_AddNumberToObject(it, "count", st->top[i].count);
        cJSON_AddBoolToObject(it, "blocked", st->top[i].blocked);
        cJSON_AddItemToArray(top, it);
    }
    mbedtls_platform_zeroize(cfg, sizeof(app_config_t));
    free(cfg);
    free(st);
    return send_json_obj(req, "200 OK", root);
}

static esp_err_t handle_adblock_config(httpd_req_t *req)
{
    if (!require_auth(req, true)) return ESP_OK;
    char err[96] = {0};
    cJSON *body = read_json_body(req, err, sizeof(err));
    if (!body) return send_err(req, "400 Bad Request", err);

    app_config_t cfg;
    config_store_get(&cfg);

    cJSON *v;
    if ((v = cJSON_GetObjectItem(body, "enabled")) && cJSON_IsBool(v)) {
        cfg.adblock_enabled = cJSON_IsTrue(v);
    }
    if ((v = cJSON_GetObjectItem(body, "hybrid_adguard")) && cJSON_IsBool(v)) {
        cfg.adblock_hybrid_adguard = cJSON_IsTrue(v);
    }
    if ((v = cJSON_GetObjectItem(body, "blocklist")) && cJSON_IsArray(v)) {
        cfg.adblock_block_count = 0;
        cJSON *it = NULL;
        cJSON_ArrayForEach(it, v) {
            if (cfg.adblock_block_count >= CONFIG_MAX_ADBLOCK) break;
            if (cJSON_IsString(it) && diagnostics_validate_host(it->valuestring) &&
                strlen(it->valuestring) < CONFIG_DOMAIN_MAX_LEN) {
                strlcpy(cfg.adblock_blocklist[cfg.adblock_block_count++], it->valuestring, CONFIG_DOMAIN_MAX_LEN);
            }
        }
    }
    if ((v = cJSON_GetObjectItem(body, "allowlist")) && cJSON_IsArray(v)) {
        cfg.adblock_allow_count = 0;
        cJSON *it = NULL;
        cJSON_ArrayForEach(it, v) {
            if (cfg.adblock_allow_count >= CONFIG_MAX_ALLOWLIST) break;
            if (cJSON_IsString(it) && diagnostics_validate_host(it->valuestring) &&
                strlen(it->valuestring) < CONFIG_DOMAIN_MAX_LEN) {
                strlcpy(cfg.adblock_allowlist[cfg.adblock_allow_count++], it->valuestring, CONFIG_DOMAIN_MAX_LEN);
            }
        }
    }
    cJSON_Delete(body);

    esp_err_t ret = config_store_save(&cfg);
    mbedtls_platform_zeroize(&cfg, sizeof(cfg));
    if (ret != ESP_OK) return send_err(req, "500 Internal Server Error", "Loi luu cau hinh AdBlock");

    dns_adblock_reload_config();
    wifi_manager_apply_pro_settings();
    system_monitor_log("info", "Hybrid AdBlock config updated");
    return send_json_str(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t handle_adblock_reset(httpd_req_t *req)
{
    if (!require_auth(req, true)) return ESP_OK;
    dns_adblock_reset_stats();
    return send_json_str(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t handle_adblock_sync(httpd_req_t *req)
{
    if (!require_auth(req, true)) return ESP_OK;
    char err[96] = {0};
    cJSON *body = read_json_body(req, err, sizeof(err));
    if (!body) return send_err(req, "400 Bad Request", err);
    cJSON *url_j = cJSON_GetObjectItem(body, "url");
    const char *url = (cJSON_IsString(url_j) && url_j->valuestring[0])
        ? url_j->valuestring
        : "https://raw.githubusercontent.com/hagezi/dns-blocklists/main/domains/light.txt";
    if (!diagnostics_validate_url(url)) {
        cJSON_Delete(body);
        return send_err(req, "400 Bad Request", "URL danh sach AdBlock khong hop le");
    }
    char job_id[JOB_ID_MAX_LEN];
    if (app_job_create("sync", job_id, sizeof(job_id)) != ESP_OK) {
        cJSON_Delete(body);
        return send_err(req, "503 Service Unavailable", "Hang doi tac vu day");
    }
    esp_err_t ret = dns_adblock_start_sync(job_id, url);
    cJSON_Delete(body);
    if (ret != ESP_OK) {
        app_job_update(job_id, JOB_STATE_FAILED, 100, "Dang co tac vu dong bo khac dang chay", NULL);
        return send_err(req, "409 Conflict", "Dang dong bo danh sach khac");
    }
    cJSON *res = cJSON_CreateObject();
    cJSON_AddStringToObject(res, "job_id", job_id);
    cJSON_AddStringToObject(res, "state", "queued");
    return send_json_obj(req, "202 Accepted", res);
}

static esp_err_t handle_clients_history(httpd_req_t *req)
{
    if (!require_auth(req, false)) return ESP_OK;
    wifi_client_history_t hist[WIFI_MGR_MAX_HISTORY];
    size_t n = wifi_manager_get_client_history(hist, WIFI_MGR_MAX_HISTORY);
    cJSON *root = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(root, "history");
    for (size_t i = 0; i < n; i++) {
        cJSON *it = cJSON_CreateObject();
        cJSON_AddStringToObject(it, "mac", hist[i].mac);
        cJSON_AddNumberToObject(it, "first_seen_s", hist[i].first_seen_s);
        cJSON_AddNumberToObject(it, "last_seen_s", hist[i].last_seen_s);
        cJSON_AddNumberToObject(it, "join_count", hist[i].join_count);
        cJSON_AddBoolToObject(it, "is_new_alert", hist[i].is_new_alert);
        cJSON_AddItemToArray(arr, it);
    }
    return send_json_obj(req, "200 OK", root);
}

static esp_err_t handle_clients_ack_alerts(httpd_req_t *req)
{
    if (!require_auth(req, true)) return ESP_OK;
    wifi_manager_ack_client_alerts();
    return send_json_str(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t handle_sys_schedule_get(httpd_req_t *req)
{
    if (!require_auth(req, false)) return ESP_OK;
    app_config_t *cfg = calloc(1, sizeof(app_config_t));
    if (!cfg) return send_err(req, "500 Internal Server Error", "Out of memory");
    config_store_get(cfg);
    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "sched_enabled", cfg->sched_enabled);
    cJSON_AddNumberToObject(root, "sched_off_hour", cfg->sched_off_hour);
    cJSON_AddNumberToObject(root, "sched_on_hour", cfg->sched_on_hour);
    cJSON_AddBoolToObject(root, "auto_reboot_enabled", cfg->auto_reboot_enabled);
    cJSON_AddNumberToObject(root, "auto_reboot_hour", cfg->auto_reboot_hour);
    mbedtls_platform_zeroize(cfg, sizeof(app_config_t));
    free(cfg);
    return send_json_obj(req, "200 OK", root);
}

static esp_err_t handle_sys_schedule_put(httpd_req_t *req)
{
    if (!require_auth(req, true)) return ESP_OK;
    char err[96] = {0};
    cJSON *body = read_json_body(req, err, sizeof(err));
    if (!body) return send_err(req, "400 Bad Request", err);

    app_config_t *cfg = calloc(1, sizeof(app_config_t));
    if (!cfg) { cJSON_Delete(body); return send_err(req, "500 Internal Server Error", "Out of memory"); }
    config_store_get(cfg);

    cJSON *v;
    if ((v = cJSON_GetObjectItem(body, "sched_enabled")) && cJSON_IsBool(v)) cfg->sched_enabled = cJSON_IsTrue(v);
    if ((v = cJSON_GetObjectItem(body, "sched_off_hour")) && cJSON_IsNumber(v) && v->valueint >= 0 && v->valueint <= 23) cfg->sched_off_hour = (uint8_t)v->valueint;
    if ((v = cJSON_GetObjectItem(body, "sched_on_hour")) && cJSON_IsNumber(v) && v->valueint >= 0 && v->valueint <= 23) cfg->sched_on_hour = (uint8_t)v->valueint;
    if ((v = cJSON_GetObjectItem(body, "auto_reboot_enabled")) && cJSON_IsBool(v)) cfg->auto_reboot_enabled = cJSON_IsTrue(v);
    if ((v = cJSON_GetObjectItem(body, "auto_reboot_hour")) && cJSON_IsNumber(v) && v->valueint >= 0 && v->valueint <= 23) cfg->auto_reboot_hour = (uint8_t)v->valueint;
    cJSON_Delete(body);

    esp_err_t ret = config_store_save(cfg);
    mbedtls_platform_zeroize(cfg, sizeof(app_config_t));
    free(cfg);
    if (ret != ESP_OK) return send_err(req, "500 Internal Server Error", "Loi luu lich trinh vao NVS");
    system_monitor_log("info", "NTP schedule settings updated");
    return send_json_str(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t handle_sys_info(httpd_req_t *req)
{
    if (!require_auth(req, false)) return ESP_OK;
    sysmon_info_t si;
    system_monitor_get_info(&si);
    cJSON *obj = cJSON_CreateObject();
    cJSON_AddStringToObject(obj, "model", si.model);
    cJSON_AddNumberToObject(obj, "chip_rev", si.chip_rev);
    cJSON_AddNumberToObject(obj, "cores", si.cores);
    cJSON_AddStringToObject(obj, "firmware", si.firmware);
    cJSON_AddStringToObject(obj, "idf_version", si.idf_version);
    cJSON_AddStringToObject(obj, "running_partition", si.running_partition);
    cJSON_AddBoolToObject(obj, "time_synced", si.time_synced);
    cJSON_AddStringToObject(obj, "local_time", si.local_time);
    cJSON_AddNumberToObject(obj, "flash_mb", si.flash_mb);
    cJSON_AddNumberToObject(obj, "psram_total", si.psram_total);
    cJSON_AddNumberToObject(obj, "psram_free", si.psram_free);
    cJSON_AddNumberToObject(obj, "heap_free", si.heap_free);
    cJSON_AddNumberToObject(obj, "heap_min", si.heap_min);
    cJSON_AddNumberToObject(obj, "uptime_seconds", si.uptime_seconds);
    cJSON_AddNumberToObject(obj, "chip_temp_c", ((int)(si.chip_temp_c * 10.0f)) / 10.0);
    cJSON_AddStringToObject(obj, "reset_reason", si.reset_reason);
    return send_json_obj(req, "200 OK", obj);
}

static esp_err_t handle_sys_logs(httpd_req_t *req)
{
    if (!require_auth(req, false)) return ESP_OK;
    sysmon_log_entry_t *entries = calloc(SYSMON_MAX_LOGS, sizeof(sysmon_log_entry_t));
    if (!entries) return send_err(req, "500 Internal Server Error", "Out of memory");
    size_t n = system_monitor_get_logs(entries, SYSMON_MAX_LOGS);
    cJSON *root = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(root, "logs");
    for (size_t i = 0; i < n; i++) {
        cJSON *it = cJSON_CreateObject();
        cJSON_AddNumberToObject(it, "seq", entries[i].seq);
        cJSON_AddNumberToObject(it, "uptime_s", entries[i].uptime_s);
        cJSON_AddStringToObject(it, "time_str", entries[i].time_str);
        cJSON_AddStringToObject(it, "level", entries[i].level);
        cJSON_AddStringToObject(it, "message", entries[i].message);
        cJSON_AddItemToArray(arr, it);
    }
    free(entries);
    return send_json_obj(req, "200 OK", root);
}

static void delayed_reboot_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(800));
    esp_restart();
}

static esp_err_t handle_sys_restart(httpd_req_t *req)
{
    if (!require_auth(req, true)) return ESP_OK;
    system_monitor_log("warn", "System restart requested via Web UI");
    send_json_str(req, "200 OK", "{\"ok\":true}");
    xTaskCreate(delayed_reboot_task, "reboot_task", 2048, NULL, 5, NULL);
    return ESP_OK;
}

static esp_err_t handle_sys_factory_reset(httpd_req_t *req)
{
    if (!require_auth(req, true)) return ESP_OK;
    char err[96] = {0};
    cJSON *body = read_json_body(req, err, sizeof(err));
    if (!body) return send_err(req, "400 Bad Request", err);
    cJSON *conf = cJSON_GetObjectItem(body, "confirm");
    bool ok = cJSON_IsString(conf) && strcmp(conf->valuestring, "RESET-WIFILAB") == 0;
    cJSON_Delete(body);
    if (!ok) {
        return send_err(req, "400 Bad Request", "Vui long xac nhan dung chuoi RESET-WIFILAB");
    }
    auth_manager_invalidate_all_sessions();
    config_store_factory_reset();
    send_json_str(req, "200 OK", "{\"ok\":true}");
    xTaskCreate(delayed_reboot_task, "reboot_task", 2048, NULL, 5, NULL);
    return ESP_OK;
}

/* ---- WebSocket ---- */

static esp_err_t handle_ws(httpd_req_t *req)
{
    if (req->method == HTTP_GET) {
        if (!check_ap_subnet_access(req)) {
            return ESP_FAIL;
        }
        char sid[AUTH_TOKEN_HEX_LEN + 1] = {0};
        if (!extract_cookie_sid(req, sid, sizeof(sid)) ||
            !auth_manager_validate_session(sid, NULL, 0)) {
            return ESP_FAIL;
        }
        mbedtls_platform_zeroize(sid, sizeof(sid));

        int fd = httpd_req_to_sockfd(req);
        xSemaphoreTake(s_ws_mutex, portMAX_DELAY);
        bool added = false;
        for (int i = 0; i < MAX_WS_CLIENTS; i++) {
            if (s_ws_fds[i] < 0 || s_ws_fds[i] == fd) {
                s_ws_fds[i] = fd;
                added = true;
                break;
            }
        }
        xSemaphoreGive(s_ws_mutex);
        return added ? ESP_OK : ESP_FAIL;
    }

    httpd_ws_frame_t ws_pkt;
    memset(&ws_pkt, 0, sizeof(ws_pkt));
    ws_pkt.type = HTTPD_WS_TYPE_TEXT;
    esp_err_t ret = httpd_ws_recv_frame(req, &ws_pkt, 0);
    if (ret != ESP_OK || ws_pkt.len > 256) {
        return ret;
    }
    if (ws_pkt.len > 0) {
        uint8_t *buf = calloc(1, ws_pkt.len + 1);
        if (buf) {
            ws_pkt.payload = buf;
            httpd_ws_recv_frame(req, &ws_pkt, ws_pkt.len);
            free(buf);
        }
    }
    return ESP_OK;
}

typedef struct {
    int fd;
    char *msg;
} ws_async_arg_t;

static void ws_async_send_cb(void *arg)
{
    ws_async_arg_t *a = (ws_async_arg_t *)arg;
    if (s_server && a && a->msg) {
        httpd_ws_frame_t pkt = {
            .type = HTTPD_WS_TYPE_TEXT,
            .payload = (uint8_t *)a->msg,
            .len = strlen(a->msg)
        };
        if (httpd_ws_send_frame_async(s_server, a->fd, &pkt) != ESP_OK) {
            xSemaphoreTake(s_ws_mutex, portMAX_DELAY);
            for (int i = 0; i < MAX_WS_CLIENTS; i++) {
                if (s_ws_fds[i] == a->fd) s_ws_fds[i] = -1;
            }
            xSemaphoreGive(s_ws_mutex);
        }
    }
    if (a) {
        free(a->msg);
        free(a);
    }
}

void web_server_broadcast_ws(const char *type, const char *json_data)
{
    if (!s_server || !s_ws_mutex || !type || !json_data) return;

    size_t len = strlen(type) + strlen(json_data) + 32;
    char *frame = malloc(len);
    if (!frame) return;
    snprintf(frame, len, "{\"type\":\"%s\",\"data\":%s}", type, json_data);

    xSemaphoreTake(s_ws_mutex, portMAX_DELAY);
    for (int i = 0; i < MAX_WS_CLIENTS; i++) {
        if (s_ws_fds[i] >= 0) {
            ws_async_arg_t *a = malloc(sizeof(ws_async_arg_t));
            if (a) {
                a->fd = s_ws_fds[i];
                a->msg = strdup(frame);
                if (!a->msg || httpd_queue_work(s_server, ws_async_send_cb, a) != ESP_OK) {
                    free(a->msg);
                    free(a);
                }
            }
        }
    }
    xSemaphoreGive(s_ws_mutex);
    free(frame);
}

static void on_sysmon_log(const char *level, const char *message)
{
    cJSON *obj = cJSON_CreateObject();
    cJSON_AddStringToObject(obj, "level", level);
    cJSON_AddStringToObject(obj, "message", message);
    char *s = cJSON_PrintUnformatted(obj);
    cJSON_Delete(obj);
    if (s) {
        web_server_broadcast_ws("log", s);
        free(s);
    }
}

esp_err_t web_server_start(void)
{
    s_ws_mutex = xSemaphoreCreateMutex();
    if (!s_ws_mutex) return ESP_ERR_NO_MEM;
    for (int i = 0; i < MAX_WS_CLIENTS; i++) s_ws_fds[i] = -1;

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.max_uri_handlers = 58;
    cfg.max_open_sockets = 12;
    cfg.stack_size = 10240;
    cfg.uri_match_fn = httpd_uri_match_wildcard;
    cfg.lru_purge_enable = true;

    esp_err_t ret = httpd_start(&s_server, &cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed: %s", esp_err_to_name(ret));
        return ret;
    }

    const httpd_uri_t uris[] = {
        { .uri = "/",                         .method = HTTP_GET,  .handler = handle_static_index },
        { .uri = "/app.css",                  .method = HTTP_GET,  .handler = handle_static_css },
        { .uri = "/app.js",                   .method = HTTP_GET,  .handler = handle_static_js },
        { .uri = "/favicon.ico",              .method = HTTP_GET,  .handler = handle_favicon },
        { .uri = "/generate_204",             .method = HTTP_GET,  .handler = handle_captive_redirect },
        { .uri = "/hotspot-detect.html",      .method = HTTP_GET,  .handler = handle_captive_redirect },
        { .uri = "/connecttest.txt",          .method = HTTP_GET,  .handler = handle_captive_redirect },

        { .uri = "/api/v1/auth/status",       .method = HTTP_GET,  .handler = handle_auth_status },
        { .uri = "/api/v1/auth/setup",        .method = HTTP_POST, .handler = handle_auth_setup },
        { .uri = "/api/v1/auth/login",        .method = HTTP_POST, .handler = handle_auth_login },
        { .uri = "/api/v1/auth/logout",       .method = HTTP_POST, .handler = handle_auth_logout },
        { .uri = "/api/v1/auth/change-password", .method = HTTP_POST, .handler = handle_auth_change_password },

        { .uri = "/api/v1/status",            .method = HTTP_GET,  .handler = handle_status },
        { .uri = "/api/v1/wifi/scan",         .method = HTTP_POST, .handler = handle_wifi_scan },
        { .uri = "/api/v1/wifi/scan/latest",  .method = HTTP_GET,  .handler = handle_wifi_scan_latest },
        { .uri = "/api/v1/wifi/rssi-history", .method = HTTP_GET,  .handler = handle_wifi_rssi_history },
        { .uri = "/api/v1/jobs/*",            .method = HTTP_GET,  .handler = handle_job_get },

        { .uri = "/api/v1/repeater/config",   .method = HTTP_GET,  .handler = handle_repeater_config_get },
        { .uri = "/api/v1/repeater/config",   .method = HTTP_PUT,  .handler = handle_repeater_config_put },
        { .uri = "/api/v1/repeater/connect",  .method = HTTP_POST, .handler = handle_repeater_connect },
        { .uri = "/api/v1/repeater/toggle",   .method = HTTP_POST, .handler = handle_repeater_toggle },
        { .uri = "/api/v1/repeater/profiles", .method = HTTP_GET,  .handler = handle_repeater_profiles_get },
        { .uri = "/api/v1/repeater/profiles", .method = HTTP_PUT,  .handler = handle_repeater_profiles_put },
        { .uri = "/api/v1/pro/settings",      .method = HTTP_GET,  .handler = handle_pro_settings_get },
        { .uri = "/api/v1/pro/settings",      .method = HTTP_PUT,  .handler = handle_pro_settings_put },
        { .uri = "/api/v1/repeater/restart",  .method = HTTP_POST, .handler = handle_repeater_restart },

        { .uri = "/api/v1/clients",           .method = HTTP_GET,  .handler = handle_clients },
        { .uri = "/api/v1/clients/acl",       .method = HTTP_GET,  .handler = handle_clients_acl_get },
        { .uri = "/api/v1/clients/acl",       .method = HTTP_PUT,  .handler = handle_clients_acl_put },
        { .uri = "/api/v1/clients/history",   .method = HTTP_GET,  .handler = handle_clients_history },
        { .uri = "/api/v1/clients/ack-alerts", .method = HTTP_POST, .handler = handle_clients_ack_alerts },

        { .uri = "/api/v1/diagnostics/ping",  .method = HTTP_POST, .handler = handle_diag_ping },
        { .uri = "/api/v1/diagnostics/dns",   .method = HTTP_POST, .handler = handle_diag_dns },
        { .uri = "/api/v1/diagnostics/http",  .method = HTTP_POST, .handler = handle_diag_http },
        { .uri = "/api/v1/diagnostics/speedtest", .method = HTTP_POST, .handler = handle_diag_speedtest },
        { .uri = "/api/v1/diagnostics/wol",   .method = HTTP_POST, .handler = handle_diag_wol },
        { .uri = "/api/v1/diagnostics/latency-history", .method = HTTP_GET, .handler = handle_diag_latency_history },

        { .uri = "/api/v1/adblock/status",    .method = HTTP_GET,  .handler = handle_adblock_status },
        { .uri = "/api/v1/adblock/config",    .method = HTTP_PUT,  .handler = handle_adblock_config },
        { .uri = "/api/v1/adblock/reset-stats", .method = HTTP_POST, .handler = handle_adblock_reset },
        { .uri = "/api/v1/adblock/sync",      .method = HTTP_POST, .handler = handle_adblock_sync },

        { .uri = "/api/v1/system/info",       .method = HTTP_GET,  .handler = handle_sys_info },
        { .uri = "/api/v1/system/schedule",   .method = HTTP_GET,  .handler = handle_sys_schedule_get },
        { .uri = "/api/v1/system/schedule",   .method = HTTP_PUT,  .handler = handle_sys_schedule_put },
        { .uri = "/api/v1/system/logs",       .method = HTTP_GET,  .handler = handle_sys_logs },
        { .uri = "/api/v1/system/ota",        .method = HTTP_POST, .handler = handle_sys_ota },
        { .uri = "/api/v1/system/backup",     .method = HTTP_GET,  .handler = handle_sys_backup },
        { .uri = "/api/v1/system/restore",    .method = HTTP_POST, .handler = handle_sys_restore },
        { .uri = "/api/v1/system/restart",    .method = HTTP_POST, .handler = handle_sys_restart },
        { .uri = "/api/v1/system/factory-reset", .method = HTTP_POST, .handler = handle_sys_factory_reset },

        { .uri = "/api/v1/ws",                .method = HTTP_GET,  .handler = handle_ws, .is_websocket = true }
    };

    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        ESP_ERROR_CHECK(httpd_register_uri_handler(s_server, &uris[i]));
    }

    app_core_set_event_cb(web_server_broadcast_ws);
    system_monitor_set_log_cb(on_sysmon_log);
    system_monitor_log("info", "Embedded HTTP + WebSocket server started on port %u (AP LAN only)", cfg.server_port);
    return ESP_OK;
}
