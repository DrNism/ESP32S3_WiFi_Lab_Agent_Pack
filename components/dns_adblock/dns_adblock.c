#include "dns_adblock.h"
#include "config_store.h"
#include "system_monitor.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "mbedtls/platform_util.h"

static const char *TAG = "dns_adblock";

#define DNS_MAX_PKT      512
#define DNS_CACHE_SIZE   64
#define DNS_CACHE_TTL_S  120
#define ADGUARD_DNS_IP   "94.140.14.14"

/* Curated high-impact global + Vietnamese ad/tracker/telemetry domains */
static const char *const k_builtin_blocklist[] = {
    /* Google / DoubleClick / YouTube ad endpoints */
    "doubleclick.net",
    "googlesyndication.com",
    "googleadservices.com",
    "adservice.google.com",
    "pagead2.googlesyndication.com",
    "ads.google.com",
    "google-analytics.com",
    "googletagmanager.com",
    "app-measurement.com",
    /* Major global ad & native ad networks */
    "taboola.com",
    "outbrain.com",
    "criteo.com",
    "criteo.net",
    "pubmatic.com",
    "rubiconproject.com",
    "openx.net",
    "adnxs.com",
    "casalemedia.com",
    "advertising.com",
    "adroll.com",
    "adsrvr.org",
    "amazon-adsystem.com",
    "scorecardresearch.com",
    "quantserve.com",
    "mgid.com",
    "revcontent.com",
    "popads.net",
    "popcash.net",
    "propellerads.com",
    "exoclick.com",
    "adskeeper.com",
    "media.net",
    "yieldmo.com",
    "sharethrough.com",
    /* Mobile app/game ad SDKs & telemetry */
    "unityads.unity3d.com",
    "applovin.com",
    "vungle.com",
    "ironsrc.com",
    "adcolony.com",
    "chartboost.com",
    "inmobi.com",
    "mopub.com",
    "appsflyer.com",
    "adjust.com",
    "branch.io",
    "flurry.com",
    "mixpanel.com",
    "amplitude.com",
    "segment.io",
    "hotjar.com",
    "bugsnag.com",
    /* Social ad/tracking subdomains */
    "an.facebook.com",
    "ads.tiktok.com",
    "analytics.tiktok.com",
    "ads.twitter.com",
    "ads-api.twitter.com",
    "ads.yahoo.com",
    "gemini.yahoo.com",
    /* Vietnamese ad networks */
    "admicro.vn",
    "adtima.vn",
    "eclick.vn",
    "ants.vn",
    "novanet.vn",
    "blueseed.tv",
    "ambientdigitalgroup.com",
    "polyad.net",
    "adbro.me"
};

#define BUILTIN_COUNT (sizeof(k_builtin_blocklist) / sizeof(k_builtin_blocklist[0]))

typedef struct {
    bool valid;
    char qname[128];
    uint16_t qtype;
    uint32_t expires_s;
    uint16_t resp_len;
    uint8_t resp[DNS_MAX_PKT];
} dns_cache_entry_t;

static SemaphoreHandle_t s_mutex = NULL;
static bool s_running = false;
static bool s_enabled = true;
static bool s_hybrid_adguard = true;
static char s_upstream_dns[16] = ADGUARD_DNS_IP;

static uint8_t s_custom_block_cnt = 0;
static char s_custom_block[CONFIG_MAX_ADBLOCK][CONFIG_DOMAIN_MAX_LEN];
static uint8_t s_custom_allow_cnt = 0;
static char s_custom_allow[CONFIG_MAX_ALLOWLIST][CONFIG_DOMAIN_MAX_LEN];

static uint32_t s_total_queries = 0;
static uint32_t s_blocked_queries = 0;
static uint32_t s_cache_hits = 0;
static adblock_recent_t s_recent[ADBLOCK_RECENT_MAX];
static size_t s_recent_head = 0;
static size_t s_recent_count = 0;

static dns_cache_entry_t *s_cache = NULL;
static size_t s_cache_next = 0;

static uint32_t now_s(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000000ULL);
}

static bool domain_matches_rule(const char *domain, const char *rule)
{
    if (!domain || !rule || !rule[0]) return false;
    size_t dlen = strlen(domain);
    size_t rlen = strlen(rule);
    if (dlen < rlen) return false;
    if (dlen == rlen) {
        return strcasecmp(domain, rule) == 0;
    }
    return (domain[dlen - rlen - 1] == '.') && (strcasecmp(domain + dlen - rlen, rule) == 0);
}

/* Parse QNAME from RFC 1035 DNS packet with strict bounds checking */
static int parse_dns_question(const uint8_t *pkt, size_t pkt_len, char *out_name, size_t out_len,
                              uint16_t *out_qtype, size_t *out_qend)
{
    if (pkt_len < 12) return -1;
    uint16_t qdcount = (uint16_t)((pkt[4] << 8) | pkt[5]);
    if (qdcount == 0) return -1;

    size_t pos = 12;
    size_t w = 0;
    while (pos < pkt_len) {
        uint8_t lab_len = pkt[pos++];
        if (lab_len == 0) break;
        if ((lab_len & 0xC0) != 0) return -1; /* Reject compression in query QNAME */
        if (pos + lab_len > pkt_len) return -1;
        if (w > 0) {
            if (w + 1 >= out_len) return -1;
            out_name[w++] = '.';
        }
        if (w + lab_len >= out_len) return -1;
        for (uint8_t i = 0; i < lab_len; i++) {
            out_name[w++] = (char)tolower((unsigned char)pkt[pos++]);
        }
    }
    if (pos + 4 > pkt_len) return -1;
    out_name[w] = '\0';
    *out_qtype = (uint16_t)((pkt[pos] << 8) | pkt[pos + 1]);
    *out_qend = pos + 4;
    return 0;
}

static size_t build_blocked_response(const uint8_t *req, size_t req_len, size_t qend,
                                     uint16_t qtype, uint8_t *out_resp)
{
    if (qend > DNS_MAX_PKT - 16 || qend > req_len) return 0;
    memcpy(out_resp, req, qend);
    out_resp[2] = 0x81; /* QR=1, RD=1 */
    out_resp[4] = 0x00; out_resp[5] = 0x01; /* QDCOUNT=1 */
    out_resp[8] = 0x00; out_resp[9] = 0x00; /* NSCOUNT=0 */
    out_resp[10] = 0x00; out_resp[11] = 0x00; /* ARCOUNT=0 */

    if (qtype == 1) {
        /* A record -> 0.0.0.0 (standard Pi-hole null-IP block) */
        out_resp[3] = 0x80; /* RA=1, RCODE=0 (NOERROR) */
        out_resp[6] = 0x00; out_resp[7] = 0x01; /* ANCOUNT=1 */
        uint8_t ans[16] = {
            0xC0, 0x0C,       /* Name pointer to offset 12 */
            0x00, 0x01,       /* TYPE A */
            0x00, 0x01,       /* CLASS IN */
            0x00, 0x00, 0x00, 0x3C, /* TTL 60s */
            0x00, 0x04,       /* RDLENGTH 4 */
            0x00, 0x00, 0x00, 0x00  /* 0.0.0.0 */
        };
        memcpy(out_resp + qend, ans, sizeof(ans));
        return qend + sizeof(ans);
    } else {
        /* Non-A (e.g. AAAA/HTTPS) -> NXDOMAIN */
        out_resp[3] = 0x83; /* RA=1, RCODE=3 (NXDOMAIN) */
        out_resp[6] = 0x00; out_resp[7] = 0x00; /* ANCOUNT=0 */
        return qend;
    }
}

static bool should_block_domain(const char *domain)
{
    if (!s_enabled || !domain || !domain[0]) return false;

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    /* 1. Whitelist always wins */
    for (uint8_t i = 0; i < s_custom_allow_cnt; i++) {
        if (domain_matches_rule(domain, s_custom_allow[i])) {
            xSemaphoreGive(s_mutex);
            return false;
        }
    }
    /* 2. Custom user blocklist */
    for (uint8_t i = 0; i < s_custom_block_cnt; i++) {
        if (domain_matches_rule(domain, s_custom_block[i])) {
            xSemaphoreGive(s_mutex);
            return true;
        }
    }
    xSemaphoreGive(s_mutex);

    /* 3. Built-in ad/tracker list */
    for (size_t i = 0; i < BUILTIN_COUNT; i++) {
        if (domain_matches_rule(domain, k_builtin_blocklist[i])) {
            return true;
        }
    }
    return false;
}

static bool cache_lookup(const char *qname, uint16_t qtype, const uint8_t *req_id,
                         uint8_t *out_resp, size_t *out_len)
{
    if (!s_cache) return false;
    uint32_t now = now_s();
    for (int i = 0; i < DNS_CACHE_SIZE; i++) {
        if (s_cache[i].valid && s_cache[i].expires_s > now &&
            s_cache[i].qtype == qtype && strcmp(s_cache[i].qname, qname) == 0) {
            memcpy(out_resp, s_cache[i].resp, s_cache[i].resp_len);
            out_resp[0] = req_id[0];
            out_resp[1] = req_id[1];
            *out_len = s_cache[i].resp_len;
            return true;
        }
    }
    return false;
}

static void cache_store(const char *qname, uint16_t qtype, const uint8_t *resp, size_t resp_len)
{
    if (!s_cache || resp_len < 12 || resp_len > DNS_MAX_PKT) return;
    /* Only cache NOERROR responses */
    if ((resp[3] & 0x0F) != 0) return;

    dns_cache_entry_t *e = &s_cache[s_cache_next];
    s_cache_next = (s_cache_next + 1) % DNS_CACHE_SIZE;
    e->valid = true;
    strlcpy(e->qname, qname, sizeof(e->qname));
    e->qtype = qtype;
    e->expires_s = now_s() + DNS_CACHE_TTL_S;
    e->resp_len = (uint16_t)resp_len;
    memcpy(e->resp, resp, resp_len);
}

static void record_blocked(const char *domain)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_blocked_queries++;
    strlcpy(s_recent[s_recent_head].domain, domain, sizeof(s_recent[s_recent_head].domain));
    s_recent[s_recent_head].uptime_s = now_s();
    s_recent_head = (s_recent_head + 1) % ADBLOCK_RECENT_MAX;
    if (s_recent_count < ADBLOCK_RECENT_MAX) s_recent_count++;
    xSemaphoreGive(s_mutex);
}

static int forward_to_upstream(const uint8_t *req, size_t req_len, uint8_t *resp_buf)
{
    char up_ip[16];
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    strlcpy(up_ip, s_upstream_dns[0] ? s_upstream_dns : ADGUARD_DNS_IP, sizeof(up_ip));
    xSemaphoreGive(s_mutex);

    int usock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (usock < 0) return -1;

    struct timeval tv = { .tv_sec = 1, .tv_usec = 500000 };
    setsockopt(usock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(53);
    dst.sin_addr.s_addr = ipaddr_addr(up_ip);

    int sent = sendto(usock, req, req_len, 0, (struct sockaddr *)&dst, sizeof(dst));
    int rlen = -1;
    if (sent > 0) {
        rlen = recv(usock, resp_buf, DNS_MAX_PKT, 0);
    }
    close(usock);
    return rlen;
}

static void dns_proxy_task(void *arg)
{
    (void)arg;
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        ESP_LOGE(TAG, "Failed to create UDP 53 socket");
        vTaskDelete(NULL);
        return;
    }

    int opt = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in bind_addr;
    memset(&bind_addr, 0, sizeof(bind_addr));
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_port = htons(53);
    bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(sock, (struct sockaddr *)&bind_addr, sizeof(bind_addr)) < 0) {
        ESP_LOGE(TAG, "Failed to bind UDP port 53");
        close(sock);
        vTaskDelete(NULL);
        return;
    }

    s_running = true;
    system_monitor_log("info", "Hybrid DNS AdBlocker proxy listening on UDP:53 (%u built-in rules)",
                       (unsigned)BUILTIN_COUNT);

    uint8_t *req_buf = malloc(DNS_MAX_PKT);
    uint8_t *resp_buf = malloc(DNS_MAX_PKT);
    if (!req_buf || !resp_buf) {
        free(req_buf);
        free(resp_buf);
        close(sock);
        s_running = false;
        vTaskDelete(NULL);
        return;
    }

    while (1) {
        struct sockaddr_in cli;
        socklen_t clilen = sizeof(cli);
        int len = recvfrom(sock, req_buf, DNS_MAX_PKT, 0, (struct sockaddr *)&cli, &clilen);
        if (len < 12) continue;

        char qname[128] = {0};
        uint16_t qtype = 0;
        size_t qend = 0;
        if (parse_dns_question(req_buf, (size_t)len, qname, sizeof(qname), &qtype, &qend) != 0) {
            continue;
        }

        xSemaphoreTake(s_mutex, portMAX_DELAY);
        s_total_queries++;
        xSemaphoreGive(s_mutex);

        /* 1. Check AdBlock filter */
        if (should_block_domain(qname)) {
            size_t rlen = build_blocked_response(req_buf, (size_t)len, qend, qtype, resp_buf);
            if (rlen > 0) {
                sendto(sock, resp_buf, rlen, 0, (struct sockaddr *)&cli, clilen);
                record_blocked(qname);
            }
            continue;
        }

        /* 2. Check local DNS cache */
        size_t clen = 0;
        if (cache_lookup(qname, qtype, req_buf, resp_buf, &clen)) {
            xSemaphoreTake(s_mutex, portMAX_DELAY);
            s_cache_hits++;
            xSemaphoreGive(s_mutex);
            sendto(sock, resp_buf, clen, 0, (struct sockaddr *)&cli, clilen);
            continue;
        }

        /* 3. Forward to upstream DNS (AdGuard DNS in Hybrid mode or ISP/Custom) */
        int flen = forward_to_upstream(req_buf, (size_t)len, resp_buf);
        if (flen >= 12) {
            cache_store(qname, qtype, resp_buf, (size_t)flen);
            sendto(sock, resp_buf, (size_t)flen, 0, (struct sockaddr *)&cli, clilen);
        }
    }
}

void dns_adblock_reload_config(void)
{
    if (!s_mutex) return;
    app_config_t *cfg = calloc(1, sizeof(app_config_t));
    if (!cfg) return;
    if (config_store_get(cfg) != ESP_OK) {
        free(cfg);
        return;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_enabled = cfg->adblock_enabled;
    s_hybrid_adguard = cfg->adblock_hybrid_adguard;
    s_custom_block_cnt = cfg->adblock_block_count <= CONFIG_MAX_ADBLOCK ? cfg->adblock_block_count : CONFIG_MAX_ADBLOCK;
    memcpy(s_custom_block, cfg->adblock_blocklist, sizeof(s_custom_block));
    s_custom_allow_cnt = cfg->adblock_allow_count <= CONFIG_MAX_ALLOWLIST ? cfg->adblock_allow_count : CONFIG_MAX_ALLOWLIST;
    memcpy(s_custom_allow, cfg->adblock_allowlist, sizeof(s_custom_allow));
    if (s_cache) {
        memset(s_cache, 0, sizeof(dns_cache_entry_t) * DNS_CACHE_SIZE);
    }
    xSemaphoreGive(s_mutex);

    mbedtls_platform_zeroize(cfg, sizeof(app_config_t));
    free(cfg);
}

esp_err_t dns_adblock_init(void)
{
    if (s_mutex) return ESP_OK;
    s_mutex = xSemaphoreCreateMutex();
    if (!s_mutex) return ESP_ERR_NO_MEM;

    /* Allocate 64-entry DNS cache in PSRAM if available, fallback to internal heap */
    s_cache = heap_caps_calloc(DNS_CACHE_SIZE, sizeof(dns_cache_entry_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_cache) {
        s_cache = calloc(DNS_CACHE_SIZE, sizeof(dns_cache_entry_t));
    }

    dns_adblock_reload_config();
    xTaskCreate(dns_proxy_task, "dns_adblock", 6144, NULL, 5, NULL);
    return ESP_OK;
}

bool dns_adblock_is_running(void)
{
    return s_running;
}

void dns_adblock_set_upstream_dns(const char *ip_str)
{
    if (!s_mutex || !ip_str || !ip_str[0]) return;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    strlcpy(s_upstream_dns, ip_str, sizeof(s_upstream_dns));
    xSemaphoreGive(s_mutex);
}

void dns_adblock_get_stats(adblock_stats_t *out_stats)
{
    if (!out_stats || !s_mutex) return;
    memset(out_stats, 0, sizeof(*out_stats));
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    out_stats->running = s_running;
    out_stats->enabled = s_enabled;
    out_stats->hybrid_adguard = s_hybrid_adguard;
    strlcpy(out_stats->upstream_dns, s_upstream_dns, sizeof(out_stats->upstream_dns));
    out_stats->total_queries = s_total_queries;
    out_stats->blocked_queries = s_blocked_queries;
    out_stats->cache_hits = s_cache_hits;
    out_stats->builtin_rules = BUILTIN_COUNT;
    out_stats->recent_count = s_recent_count;
    size_t start = (s_recent_head + ADBLOCK_RECENT_MAX - s_recent_count) % ADBLOCK_RECENT_MAX;
    for (size_t i = 0; i < s_recent_count; i++) {
        /* Copy newest first */
        size_t idx = (start + s_recent_count - 1 - i) % ADBLOCK_RECENT_MAX;
        out_stats->recent[i] = s_recent[idx];
    }
    xSemaphoreGive(s_mutex);
}

void dns_adblock_reset_stats(void)
{
    if (!s_mutex) return;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_total_queries = 0;
    s_blocked_queries = 0;
    s_cache_hits = 0;
    s_recent_head = 0;
    s_recent_count = 0;
    xSemaphoreGive(s_mutex);
}
