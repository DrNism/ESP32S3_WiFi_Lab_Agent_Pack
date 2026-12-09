#include "diagnostics.h"
#include "app_core.h"
#include "wifi_manager.h"
#include "system_monitor.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "ping/ping_sock.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_timer.h"
#include "cJSON.h"

typedef enum {
    DIAG_PING = 1,
    DIAG_DNS,
    DIAG_HTTP,
    DIAG_SPEEDTEST
} diag_type_t;

typedef struct {
    diag_type_t type;
    char job_id[JOB_ID_MAX_LEN];
    char target[160];
    uint32_t param;
} diag_msg_t;

typedef struct {
    SemaphoreHandle_t done_sem;
    uint32_t sent;
    uint32_t recv;
    uint32_t total_ms;
    uint32_t min_ms;
    uint32_t max_ms;
} ping_ctx_t;

static QueueHandle_t s_queue = NULL;
static SemaphoreHandle_t s_mutex = NULL;
static internet_status_t s_inet = { .state = "unknown", .last_check_ms = -1, .last_check_uptime_s = 0 };
static diag_latency_sample_t s_lat_hist[DIAG_LATENCY_HIST_LEN];
static size_t s_lat_head = 0;
static size_t s_lat_count = 0;

bool diagnostics_validate_host(const char *host)
{
    if (!host) return false;
    size_t len = strlen(host);
    if (len == 0 || len > 128) return false;
    for (size_t i = 0; i < len; i++) {
        char c = host[i];
        if (!(isalnum((unsigned char)c) || c == '.' || c == '-')) {
            return false;
        }
    }
    return true;
}

bool diagnostics_validate_url(const char *url)
{
    if (!url) return false;
    size_t len = strlen(url);
    if (len < 10 || len > 150) return false;
    if (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)url[i];
        if (c <= 0x20 || c >= 0x7F) return false;
    }
    return true;
}

static void on_ping_success(esp_ping_handle_t hdl, void *args)
{
    ping_ctx_t *ctx = (ping_ctx_t *)args;
    uint32_t elapsed = 0;
    esp_ping_get_profile(hdl, ESP_PING_PROF_TIMEGAP, &elapsed, sizeof(elapsed));
    ctx->recv++;
    ctx->total_ms += elapsed;
    if (ctx->min_ms == 0 || elapsed < ctx->min_ms) ctx->min_ms = elapsed;
    if (elapsed > ctx->max_ms) ctx->max_ms = elapsed;
}

static void on_ping_timeout(esp_ping_handle_t hdl, void *args)
{
    (void)hdl;
    (void)args;
}

static void on_ping_end(esp_ping_handle_t hdl, void *args)
{
    ping_ctx_t *ctx = (ping_ctx_t *)args;
    esp_ping_get_profile(hdl, ESP_PING_PROF_REQUEST, &ctx->sent, sizeof(ctx->sent));
    esp_ping_get_profile(hdl, ESP_PING_PROF_REPLY, &ctx->recv, sizeof(ctx->recv));
    xSemaphoreGive(ctx->done_sem);
}

static void run_ping(const diag_msg_t *m)
{
    app_job_update(m->job_id, JOB_STATE_RUNNING, 20, "Dang phan giai va ping...", NULL);

    struct addrinfo hints = { .ai_family = AF_INET };
    struct addrinfo *res = NULL;
    if (getaddrinfo(m->target, NULL, &hints, &res) != 0 || !res) {
        app_job_update(m->job_id, JOB_STATE_FAILED, 100, "Khong phan giai duoc dia chi host", NULL);
        return;
    }

    struct sockaddr_in *sa = (struct sockaddr_in *)res->ai_addr;
    ip_addr_t target_ip;
    target_ip.type = IPADDR_TYPE_V4;
    target_ip.u_addr.ip4.addr = sa->sin_addr.s_addr;
    char resolved_str[16];
    inet_ntop(AF_INET, &sa->sin_addr, resolved_str, sizeof(resolved_str));
    freeaddrinfo(res);

    ping_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.done_sem = xSemaphoreCreateBinary();
    if (!ctx.done_sem) {
        app_job_update(m->job_id, JOB_STATE_FAILED, 100, "Out of memory", NULL);
        return;
    }

    esp_ping_config_t cfg = ESP_PING_DEFAULT_CONFIG();
    cfg.target_addr = target_ip;
    cfg.count = (m->param >= 1 && m->param <= 10) ? m->param : 4;
    cfg.interval_ms = 500;
    cfg.timeout_ms = 1500;

    esp_ping_callbacks_t cbs = {
        .cb_args = &ctx,
        .on_ping_success = on_ping_success,
        .on_ping_timeout = on_ping_timeout,
        .on_ping_end = on_ping_end
    };

    esp_ping_handle_t hdl = NULL;
    if (esp_ping_new_session(&cfg, &cbs, &hdl) != ESP_OK) {
        vSemaphoreDelete(ctx.done_sem);
        app_job_update(m->job_id, JOB_STATE_FAILED, 100, "Khong tao duoc phien ICMP ping", NULL);
        return;
    }

    esp_ping_start(hdl);
    xSemaphoreTake(ctx.done_sem, pdMS_TO_TICKS(cfg.count * 2500 + 3000));
    esp_ping_stop(hdl);
    esp_ping_delete_session(hdl);
    vSemaphoreDelete(ctx.done_sem);

    uint32_t avg_ms = ctx.recv ? (ctx.total_ms / ctx.recv) : 0;
    uint32_t loss_pct = ctx.sent ? ((ctx.sent - ctx.recv) * 100 / ctx.sent) : 100;

    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "host", m->target);
    cJSON_AddStringToObject(root, "resolved_ip", resolved_str);
    cJSON_AddNumberToObject(root, "sent", ctx.sent);
    cJSON_AddNumberToObject(root, "received", ctx.recv);
    cJSON_AddNumberToObject(root, "loss_pct", loss_pct);
    cJSON_AddNumberToObject(root, "avg_ms", avg_ms);
    cJSON_AddNumberToObject(root, "min_ms", ctx.min_ms);
    cJSON_AddNumberToObject(root, "max_ms", ctx.max_ms);
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);

    app_job_update(m->job_id, JOB_STATE_DONE, 100,
                   ctx.recv > 0 ? "Ping thanh cong" : "Ping timeout 100%", json);
    free(json);
}

static void run_dns(const diag_msg_t *m)
{
    app_job_update(m->job_id, JOB_STATE_RUNNING, 30, "Dang truy van DNS...", NULL);

    int64_t t0 = esp_timer_get_time();
    struct addrinfo hints = { .ai_family = AF_INET };
    struct addrinfo *res = NULL;
    int err = getaddrinfo(m->target, NULL, &hints, &res);
    uint32_t ms = (uint32_t)((esp_timer_get_time() - t0) / 1000LL);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "hostname", m->target);
    cJSON_AddNumberToObject(root, "latency_ms", ms);

    if (err == 0 && res) {
        struct sockaddr_in *sa = (struct sockaddr_in *)res->ai_addr;
        char ip_str[16];
        inet_ntop(AF_INET, &sa->sin_addr, ip_str, sizeof(ip_str));
        freeaddrinfo(res);
        cJSON_AddBoolToObject(root, "success", true);
        cJSON_AddStringToObject(root, "ip", ip_str);
        char *json = cJSON_PrintUnformatted(root);
        cJSON_Delete(root);
        app_job_update(m->job_id, JOB_STATE_DONE, 100, "Phan giai DNS thanh cong", json);
        free(json);
    } else {
        cJSON_AddBoolToObject(root, "success", false);
        cJSON_AddNullToObject(root, "ip");
        char *json = cJSON_PrintUnformatted(root);
        cJSON_Delete(root);
        app_job_update(m->job_id, JOB_STATE_FAILED, 100, "Khong phan giai duoc ten mien", json);
        free(json);
    }
}

static void run_http(const diag_msg_t *m)
{
    app_job_update(m->job_id, JOB_STATE_RUNNING, 30, "Dang kiem tra ket noi HTTP/HTTPS...", NULL);

    int timeout_ms = (m->param >= 1000 && m->param <= 10000) ? (int)m->param : 5000;
    esp_http_client_config_t cfg = {
        .url = m->target,
        .method = HTTP_METHOD_HEAD,
        .timeout_ms = timeout_ms,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .disable_auto_redirect = false,
        .max_redirection_count = 2
    };

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        app_job_update(m->job_id, JOB_STATE_FAILED, 100, "Khong khoi tao duoc HTTP client", NULL);
        return;
    }

    int64_t t0 = esp_timer_get_time();
    esp_err_t ret = esp_http_client_perform(client);
    uint32_t ms = (uint32_t)((esp_timer_get_time() - t0) / 1000LL);
    int status = (ret == ESP_OK) ? esp_http_client_get_status_code(client) : 0;
    esp_http_client_cleanup(client);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "url", m->target);
    cJSON_AddBoolToObject(root, "success", ret == ESP_OK);
    cJSON_AddNumberToObject(root, "status_code", status);
    cJSON_AddNumberToObject(root, "latency_ms", ms);
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);

    if (ret == ESP_OK) {
        app_job_update(m->job_id, JOB_STATE_DONE, 100, "Ket noi HTTP/HTTPS thanh cong", json);
    } else {
        app_job_update(m->job_id, JOB_STATE_FAILED, 100, esp_err_to_name(ret), json);
    }
    free(json);
}

static void run_speedtest(const diag_msg_t *m)
{
    app_job_update(m->job_id, JOB_STATE_RUNNING, 15, "Dang do toc do tai xuong...", NULL);

    int timeout_ms = (m->param >= 2000 && m->param <= 15000) ? (int)m->param : 8000;
    esp_http_client_config_t cfg = {
        .url = m->target,
        .method = HTTP_METHOD_GET,
        .timeout_ms = timeout_ms,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .buffer_size = 4096
    };

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        app_job_update(m->job_id, JOB_STATE_FAILED, 100, "Khong khoi tao duoc HTTP client", NULL);
        return;
    }

    esp_err_t ret = esp_http_client_open(client, 0);
    if (ret != ESP_OK) {
        esp_http_client_cleanup(client);
        app_job_update(m->job_id, JOB_STATE_FAILED, 100, esp_err_to_name(ret), NULL);
        return;
    }

    esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);

    char *buf = malloc(4096);
    if (!buf) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        app_job_update(m->job_id, JOB_STATE_FAILED, 100, "Out of memory", NULL);
        return;
    }

    int64_t t0 = esp_timer_get_time();
    int64_t deadline = t0 + ((int64_t)timeout_ms * 1000LL);
    uint32_t total_bytes = 0;
    const uint32_t max_bytes = 2 * 1024 * 1024; /* Cap at 2 MB */

    while (total_bytes < max_bytes && esp_timer_get_time() < deadline) {
        int r = esp_http_client_read(client, buf, 4096);
        if (r <= 0) break;
        total_bytes += (uint32_t)r;
    }

    int64_t dur_us = esp_timer_get_time() - t0;
    if (dur_us < 1000) dur_us = 1000;
    double dur_ms = (double)dur_us / 1000.0;
    double kbps = ((double)total_bytes / 1024.0) / ((double)dur_us / 1000000.0);
    double mbps = ((double)total_bytes * 8.0) / (double)dur_us;

    free(buf);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "url", m->target);
    cJSON_AddNumberToObject(root, "status_code", status);
    cJSON_AddNumberToObject(root, "bytes", total_bytes);
    cJSON_AddNumberToObject(root, "duration_ms", (int)dur_ms);
    cJSON_AddNumberToObject(root, "kbps", (int)kbps);
    cJSON_AddNumberToObject(root, "mbps", ((int)(mbps * 100.0)) / 100.0);
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);

    if (total_bytes > 0) {
        app_job_update(m->job_id, JOB_STATE_DONE, 100, "Do toc do hoan tat", json);
    } else {
        app_job_update(m->job_id, JOB_STATE_FAILED, 100, "Khong nhan duoc du lieu tu may chu", json);
    }
    free(json);
}

static void run_internet_probe(void)
{
    wifi_runtime_status_t wst;
    wifi_manager_get_status(&wst);
    if (strcmp(wst.sta_state, "connected") != 0) {
        xSemaphoreTake(s_mutex, portMAX_DELAY);
        strlcpy(s_inet.state, "unreachable", sizeof(s_inet.state));
        s_inet.last_check_ms = -1;
        xSemaphoreGive(s_mutex);
        return;
    }

    /* Quick lightweight connectivity check (no RTC/TLS clock dependency on fresh boot) */
    esp_http_client_config_t cfg = {
        .url = "http://connectivitycheck.gstatic.com/generate_204",
        .method = HTTP_METHOD_GET,
        .timeout_ms = 4000
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return;

    int64_t t0 = esp_timer_get_time();
    esp_err_t ret = esp_http_client_perform(client);
    int32_t ms = (int32_t)((esp_timer_get_time() - t0) / 1000LL);
    int code = (ret == ESP_OK) ? esp_http_client_get_status_code(client) : 0;
    esp_http_client_cleanup(client);

    bool ok = (ret == ESP_OK && code >= 200 && code < 400);
    uint32_t now_s = (uint32_t)(esp_timer_get_time() / 1000000ULL);
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    strlcpy(s_inet.state, ok ? "reachable" : "unreachable", sizeof(s_inet.state));
    s_inet.last_check_ms = ok ? ms : -1;
    s_inet.last_check_uptime_s = now_s;
    s_lat_hist[s_lat_head].uptime_s = now_s;
    s_lat_hist[s_lat_head].latency_ms = ok ? ms : 0;
    s_lat_hist[s_lat_head].ok = ok;
    s_lat_head = (s_lat_head + 1) % DIAG_LATENCY_HIST_LEN;
    if (s_lat_count < DIAG_LATENCY_HIST_LEN) s_lat_count++;
    xSemaphoreGive(s_mutex);
}

static void diag_worker_task(void *arg)
{
    diag_msg_t msg;
    int64_t last_probe_us = 0;

    while (1) {
        if (xQueueReceive(s_queue, &msg, pdMS_TO_TICKS(1000)) == pdTRUE) {
            if (msg.type == DIAG_PING) run_ping(&msg);
            else if (msg.type == DIAG_DNS) run_dns(&msg);
            else if (msg.type == DIAG_HTTP) run_http(&msg);
            else if (msg.type == DIAG_SPEEDTEST) run_speedtest(&msg);
        }

        int64_t now = esp_timer_get_time();
        if ((now - last_probe_us) >= 30000000LL) {
            last_probe_us = now;
            run_internet_probe();
        }
    }
}

esp_err_t diagnostics_init(void)
{
    s_mutex = xSemaphoreCreateMutex();
    s_queue = xQueueCreate(8, sizeof(diag_msg_t));
    if (!s_mutex || !s_queue) return ESP_ERR_NO_MEM;
    xTaskCreate(diag_worker_task, "diag_worker", 8192, NULL, 4, NULL);
    return ESP_OK;
}

void diagnostics_get_internet_status(internet_status_t *out_status)
{
    if (!out_status || !s_mutex) return;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    *out_status = s_inet;
    xSemaphoreGive(s_mutex);
}

size_t diagnostics_get_latency_history(diag_latency_sample_t *out_samples, size_t max_samples)
{
    if (!out_samples || max_samples == 0 || !s_mutex) return 0;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    size_t n = s_lat_count < max_samples ? s_lat_count : max_samples;
    size_t start = (s_lat_head + DIAG_LATENCY_HIST_LEN - n) % DIAG_LATENCY_HIST_LEN;
    for (size_t i = 0; i < n; i++) {
        out_samples[i] = s_lat_hist[(start + i) % DIAG_LATENCY_HIST_LEN];
    }
    xSemaphoreGive(s_mutex);
    return n;
}

esp_err_t diagnostics_send_wol(const uint8_t mac[6])
{
    if (!mac) return ESP_ERR_INVALID_ARG;
    uint8_t pkt[102];
    memset(pkt, 0xFF, 6);
    for (int i = 0; i < 16; i++) {
        memcpy(pkt + 6 + i * 6, mac, 6);
    }

    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) return ESP_FAIL;
    int bcast = 1;
    setsockopt(sock, SOL_SOCKET, SO_BROADCAST, &bcast, sizeof(bcast));

    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(9);
    dst.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    int r1 = sendto(sock, pkt, sizeof(pkt), 0, (struct sockaddr *)&dst, sizeof(dst));

    /* Also send directed broadcast to SoftAP subnet */
    wifi_runtime_status_t wst;
    wifi_manager_get_status(&wst);
    if (wst.lan_ip[0]) {
        uint32_t ip = ntohl(ipaddr_addr(wst.lan_ip));
        uint32_t mask = ntohl(ipaddr_addr(wst.lan_mask[0] ? wst.lan_mask : "255.255.255.0"));
        dst.sin_addr.s_addr = htonl((ip & mask) | (~mask));
        sendto(sock, pkt, sizeof(pkt), 0, (struct sockaddr *)&dst, sizeof(dst));
    }

    close(sock);
    system_monitor_log("info", "Sent Wake-on-LAN Magic Packet to %02X:%02X:%02X:%02X:%02X:%02X",
                       mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return (r1 == sizeof(pkt)) ? ESP_OK : ESP_FAIL;
}

esp_err_t diagnostics_start_ping(const char *job_id, const char *host, uint8_t count)
{
    if (!s_queue || !job_id || !diagnostics_validate_host(host)) return ESP_ERR_INVALID_ARG;
    diag_msg_t m = { .type = DIAG_PING, .param = count };
    strlcpy(m.job_id, job_id, sizeof(m.job_id));
    strlcpy(m.target, host, sizeof(m.target));
    return (xQueueSend(s_queue, &m, pdMS_TO_TICKS(100)) == pdTRUE) ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t diagnostics_start_dns(const char *job_id, const char *hostname)
{
    if (!s_queue || !job_id || !diagnostics_validate_host(hostname)) return ESP_ERR_INVALID_ARG;
    diag_msg_t m = { .type = DIAG_DNS };
    strlcpy(m.job_id, job_id, sizeof(m.job_id));
    strlcpy(m.target, hostname, sizeof(m.target));
    return (xQueueSend(s_queue, &m, pdMS_TO_TICKS(100)) == pdTRUE) ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t diagnostics_start_http(const char *job_id, const char *url, uint32_t timeout_ms)
{
    if (!s_queue || !job_id || !diagnostics_validate_url(url)) return ESP_ERR_INVALID_ARG;
    diag_msg_t m = { .type = DIAG_HTTP, .param = timeout_ms };
    strlcpy(m.job_id, job_id, sizeof(m.job_id));
    strlcpy(m.target, url, sizeof(m.target));
    return (xQueueSend(s_queue, &m, pdMS_TO_TICKS(100)) == pdTRUE) ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t diagnostics_start_speedtest(const char *job_id, const char *url, uint32_t timeout_ms)
{
    if (!s_queue || !job_id || !diagnostics_validate_url(url)) return ESP_ERR_INVALID_ARG;
    diag_msg_t m = { .type = DIAG_SPEEDTEST, .param = timeout_ms };
    strlcpy(m.job_id, job_id, sizeof(m.job_id));
    strlcpy(m.target, url, sizeof(m.target));
    return (xQueueSend(s_queue, &m, pdMS_TO_TICKS(100)) == pdTRUE) ? ESP_OK : ESP_ERR_TIMEOUT;
}
