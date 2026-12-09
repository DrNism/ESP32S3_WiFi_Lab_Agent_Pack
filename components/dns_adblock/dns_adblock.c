#include "dns_adblock.h"
#include "config_store.h"
#include "app_core.h"
#include "system_monitor.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_spiffs.h"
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
#define SYNC_MAX_DOMAINS 15000
#define SYNC_DOMAIN_LEN  48
#define ADBLOCK_SPIFFS_PATH "/storage/adblock.bin"
#define ADBLOCK_BIN_MAGIC   0x41444231U /* "ADB1" */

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
static char s_lan_ip[16] = "192.168.50.1";

/* PSRAM-backed sorted domain array for large synced blocklists (O(log N) lookup) */
static char (*s_synced_list)[SYNC_DOMAIN_LEN] = NULL;
static uint32_t s_synced_count = 0;
static bool s_sync_running = false;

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

static adblock_qlog_entry_t s_qlog[ADBLOCK_QLOG_MAX];
static size_t s_qlog_head = 0;
static size_t s_qlog_count = 0;

static adblock_top_domain_t s_top[ADBLOCK_TOP_MAX];
static size_t s_top_count = 0;
static bool s_spiffs_mounted = false;
static bool s_persisted_spiffs = false;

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

static int cmp_domain(const void *a, const void *b)
{
    return strcmp((const char *)a, (const char *)b);
}

static bool is_in_synced_list_locked(const char *domain)
{
    if (!s_synced_list || s_synced_count == 0 || !domain) return false;
    /* Check exact match and parent domain suffixes (e.g. a.b.c -> b.c) */
    const char *p = domain;
    while (p && *p) {
        size_t len = strlen(p);
        if (len > 3 && len < SYNC_DOMAIN_LEN) {
            if (bsearch(p, s_synced_list, s_synced_count, SYNC_DOMAIN_LEN, cmp_domain) != NULL) {
                return true;
            }
        }
        p = strchr(p, '.');
        if (p) p++;
    }
    return false;
}

static size_t build_a_response(const uint8_t *req, size_t req_len, size_t qend,
                               uint16_t qtype, uint32_t ipv4_net_order, uint8_t *out_resp)
{
    if (qend > DNS_MAX_PKT - 16 || qend > req_len) return 0;
    memcpy(out_resp, req, qend);
    out_resp[2] = 0x81;
    out_resp[4] = 0x00; out_resp[5] = 0x01;
    out_resp[8] = 0x00; out_resp[9] = 0x00;
    out_resp[10] = 0x00; out_resp[11] = 0x00;

    if (qtype == 1) {
        out_resp[3] = 0x80;
        out_resp[6] = 0x00; out_resp[7] = 0x01;
        uint8_t ans[16] = {
            0xC0, 0x0C,
            0x00, 0x01,
            0x00, 0x01,
            0x00, 0x00, 0x00, 0x3C,
            0x00, 0x04,
            0, 0, 0, 0
        };
        memcpy(ans + 12, &ipv4_net_order, 4);
        memcpy(out_resp + qend, ans, sizeof(ans));
        return qend + sizeof(ans);
    } else {
        out_resp[3] = 0x80; /* NOERROR empty answer for AAAA of local host */
        out_resp[6] = 0x00; out_resp[7] = 0x00;
        return qend;
    }
}

static bool is_local_appliance_host(const char *qname)
{
    return (strcmp(qname, "wifilab.local") == 0 ||
            strcmp(qname, "repeater.local") == 0 ||
            strcmp(qname, "esp32.local") == 0 ||
            strcmp(qname, "wifilab.lan") == 0 ||
            strcmp(qname, "repeater.lan") == 0 ||
            strcmp(qname, "wifilab.home") == 0);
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
    /* 2. Custom user blocklist + PSRAM synced blocklist */
    for (uint8_t i = 0; i < s_custom_block_cnt; i++) {
        if (domain_matches_rule(domain, s_custom_block[i])) {
            xSemaphoreGive(s_mutex);
            return true;
        }
    }
    if (is_in_synced_list_locked(domain)) {
        xSemaphoreGive(s_mutex);
        return true;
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

static void record_query_log(const char *client_ip, const char *domain, const char *action, bool blocked)
{
    if (!domain || !domain[0]) return;
    uint32_t ts = now_s();
    xSemaphoreTake(s_mutex, portMAX_DELAY);

    strlcpy(s_qlog[s_qlog_head].client_ip, client_ip ? client_ip : "", sizeof(s_qlog[s_qlog_head].client_ip));
    strlcpy(s_qlog[s_qlog_head].domain, domain, sizeof(s_qlog[s_qlog_head].domain));
    strlcpy(s_qlog[s_qlog_head].action, action, sizeof(s_qlog[s_qlog_head].action));
    s_qlog[s_qlog_head].uptime_s = ts;
    s_qlog_head = (s_qlog_head + 1) % ADBLOCK_QLOG_MAX;
    if (s_qlog_count < ADBLOCK_QLOG_MAX) s_qlog_count++;

    /* Update Top Queried Domains table (bounded to ADBLOCK_TOP_MAX) */
    int found = -1;
    int min_idx = 0;
    for (size_t i = 0; i < s_top_count; i++) {
        if (strcasecmp(s_top[i].domain, domain) == 0) {
            found = (int)i;
            break;
        }
        if (s_top[i].count < s_top[min_idx].count) min_idx = (int)i;
    }
    if (found >= 0) {
        s_top[found].count++;
        s_top[found].blocked = blocked;
    } else if (s_top_count < ADBLOCK_TOP_MAX) {
        strlcpy(s_top[s_top_count].domain, domain, sizeof(s_top[s_top_count].domain));
        s_top[s_top_count].count = 1;
        s_top[s_top_count].blocked = blocked;
        s_top_count++;
    } else if (s_top[min_idx].count <= 1) {
        strlcpy(s_top[min_idx].domain, domain, sizeof(s_top[min_idx].domain));
        s_top[min_idx].count = 1;
        s_top[min_idx].blocked = blocked;
    }

    xSemaphoreGive(s_mutex);
}

static bool save_synced_list_to_spiffs(const char (*list)[SYNC_DOMAIN_LEN], uint32_t count)
{
    if (!s_spiffs_mounted || !list || count == 0) return false;
    FILE *f = fopen(ADBLOCK_SPIFFS_PATH, "wb");
    if (!f) {
        ESP_LOGW(TAG, "Cannot open %s for writing", ADBLOCK_SPIFFS_PATH);
        return false;
    }
    uint32_t hdr[2] = { ADBLOCK_BIN_MAGIC, count };
    bool ok = (fwrite(hdr, sizeof(uint32_t), 2, f) == 2) &&
              (fwrite(list, SYNC_DOMAIN_LEN, count, f) == count);
    fclose(f);
    if (ok) {
        s_persisted_spiffs = true;
        system_monitor_log("info", "Saved %lu AdBlock domains to SPIFFS (%s)", (unsigned long)count, ADBLOCK_SPIFFS_PATH);
    }
    return ok;
}

static void load_synced_list_from_spiffs(void)
{
    if (!s_spiffs_mounted) return;
    FILE *f = fopen(ADBLOCK_SPIFFS_PATH, "rb");
    if (!f) return;
    uint32_t hdr[2] = {0, 0};
    if (fread(hdr, sizeof(uint32_t), 2, f) == 2 &&
        hdr[0] == ADBLOCK_BIN_MAGIC && hdr[1] > 0 && hdr[1] <= SYNC_MAX_DOMAINS) {
        uint32_t count = hdr[1];
        char (*buf)[SYNC_DOMAIN_LEN] = heap_caps_calloc(count, SYNC_DOMAIN_LEN, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (buf) {
            if (fread(buf, SYNC_DOMAIN_LEN, count, f) == count) {
                xSemaphoreTake(s_mutex, portMAX_DELAY);
                s_synced_list = buf;
                s_synced_count = count;
                s_persisted_spiffs = true;
                xSemaphoreGive(s_mutex);
                system_monitor_log("info", "Loaded %lu persistent AdBlock domains from SPIFFS into PSRAM", (unsigned long)count);
            } else {
                free(buf);
            }
        }
    }
    fclose(f);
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

        /* 0. Local appliance hostnames (wifilab.local / repeater.local / esp32.local) */
        if (is_local_appliance_host(qname)) {
            char lip[16];
            xSemaphoreTake(s_mutex, portMAX_DELAY);
            strlcpy(lip, s_lan_ip, sizeof(lip));
            xSemaphoreGive(s_mutex);
            size_t rlen = build_a_response(req_buf, (size_t)len, qend, qtype, ipaddr_addr(lip), resp_buf);
            if (rlen > 0) {
                sendto(sock, resp_buf, rlen, 0, (struct sockaddr *)&cli, clilen);
            }
            continue;
        }

        char cli_ip[16] = {0};
        inet_ntop(AF_INET, &cli.sin_addr, cli_ip, sizeof(cli_ip));

        /* 1. Check AdBlock filter */
        if (should_block_domain(qname)) {
            size_t rlen = build_blocked_response(req_buf, (size_t)len, qend, qtype, resp_buf);
            if (rlen > 0) {
                sendto(sock, resp_buf, rlen, 0, (struct sockaddr *)&cli, clilen);
                record_blocked(qname);
                record_query_log(cli_ip, qname, "blocked", true);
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
            record_query_log(cli_ip, qname, "cached", false);
            continue;
        }

        /* 3. Forward to upstream DNS (AdGuard DNS in Hybrid mode or ISP/Custom) */
        int flen = forward_to_upstream(req_buf, (size_t)len, resp_buf);
        if (flen >= 12) {
            cache_store(qname, qtype, resp_buf, (size_t)flen);
            sendto(sock, resp_buf, (size_t)flen, 0, (struct sockaddr *)&cli, clilen);
            record_query_log(cli_ip, qname, "allowed", false);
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

    /* Mount SPIFFS /storage partition (1 MB) for persistent AdBlock list */
    esp_vfs_spiffs_conf_t spiffs_cfg = {
        .base_path = "/storage",
        .partition_label = "storage",
        .max_files = 4,
        .format_if_mount_failed = true
    };
    if (esp_vfs_spiffs_register(&spiffs_cfg) == ESP_OK) {
        s_spiffs_mounted = true;
        load_synced_list_from_spiffs();
    } else {
        ESP_LOGW(TAG, "SPIFFS /storage mount failed; synced list will remain PSRAM-only");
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

void dns_adblock_set_lan_ip(const char *ip_str)
{
    if (!s_mutex || !ip_str || !ip_str[0]) return;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    strlcpy(s_lan_ip, ip_str, sizeof(s_lan_ip));
    xSemaphoreGive(s_mutex);
}

typedef struct {
    char job_id[JOB_ID_MAX_LEN];
    char url[160];
} sync_task_arg_t;

static bool extract_domain_from_line(char *line, char *out, size_t out_len)
{
    /* Strip comments & whitespace */
    char *hash = strchr(line, '#');
    if (hash) *hash = '\0';
    while (*line && isspace((unsigned char)*line)) line++;
    size_t len = strlen(line);
    while (len > 0 && isspace((unsigned char)line[len - 1])) line[--len] = '\0';
    if (len < 4 || line[0] == '!' || line[0] == '|') return false;

    /* Handle hosts format: "0.0.0.0 domain.com" or "127.0.0.1 domain.com" */
    if (strncmp(line, "0.0.0.0", 7) == 0 || strncmp(line, "127.0.0.1", 9) == 0) {
        char *sp = strpbrk(line, " \t");
        if (!sp) return false;
        while (*sp && isspace((unsigned char)*sp)) sp++;
        line = sp;
    }
    /* Strip leading wildcard "*." if present */
    if (line[0] == '*' && line[1] == '.') line += 2;
    /* Cut at first space if trailing comment/alias */
    char *sp = strpbrk(line, " \t");
    if (sp) *sp = '\0';

    len = strlen(line);
    if (len < 4 || len >= out_len || !strchr(line, '.')) return false;
    if (strcmp(line, "localhost") == 0 || strcmp(line, "local") == 0) return false;

    for (size_t i = 0; i < len; i++) {
        char c = (char)tolower((unsigned char)line[i]);
        if (!(isalnum((unsigned char)c) || c == '.' || c == '-')) return false;
        out[i] = c;
    }
    out[len] = '\0';
    return true;
}

static void adblock_sync_task(void *arg)
{
    sync_task_arg_t *a = (sync_task_arg_t *)arg;
    app_job_update(a->job_id, JOB_STATE_RUNNING, 15, "Dang tai danh sach chan quang cao vao PSRAM...", NULL);

    char (*new_list)[SYNC_DOMAIN_LEN] = heap_caps_calloc(SYNC_MAX_DOMAINS, SYNC_DOMAIN_LEN, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!new_list) {
        app_job_update(a->job_id, JOB_STATE_FAILED, 100, "Khong du PSRAM cho danh sach AdBlock", NULL);
        s_sync_running = false;
        free(a);
        vTaskDelete(NULL);
        return;
    }

    esp_http_client_config_t cfg = {
        .url = a->url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = 12000,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .buffer_size = 4096
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client || esp_http_client_open(client, 0) != ESP_OK) {
        if (client) esp_http_client_cleanup(client);
        free(new_list);
        app_job_update(a->job_id, JOB_STATE_FAILED, 100, "Khong the ket noi may chu tai danh sach", NULL);
        s_sync_running = false;
        free(a);
        vTaskDelete(NULL);
        return;
    }

    esp_http_client_fetch_headers(client);
    char *chunk = malloc(2048);
    char line[160];
    size_t line_len = 0;
    uint32_t count = 0;

    if (chunk) {
        while (count < SYNC_MAX_DOMAINS) {
            int r = esp_http_client_read(client, chunk, 2048);
            if (r <= 0) break;
            for (int i = 0; i < r && count < SYNC_MAX_DOMAINS; i++) {
                char c = chunk[i];
                if (c == '\n' || c == '\r') {
                    if (line_len > 0) {
                        line[line_len] = '\0';
                        if (extract_domain_from_line(line, new_list[count], SYNC_DOMAIN_LEN)) {
                            count++;
                        }
                        line_len = 0;
                    }
                } else if (line_len + 1 < sizeof(line)) {
                    line[line_len++] = c;
                }
            }
        }
        free(chunk);
    }

    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    if (count == 0) {
        free(new_list);
        app_job_update(a->job_id, JOB_STATE_FAILED, 100, "Khong doc duoc ten mien nao tu URL nay", NULL);
        s_sync_running = false;
        free(a);
        vTaskDelete(NULL);
        return;
    }

    app_job_update(a->job_id, JOB_STATE_RUNNING, 85, "Dang sap xep va luu xuong Flash SPIFFS...", NULL);
    qsort(new_list, count, SYNC_DOMAIN_LEN, cmp_domain);
    bool saved = save_synced_list_to_spiffs((const char (*)[SYNC_DOMAIN_LEN])new_list, count);

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    char (*old_list)[SYNC_DOMAIN_LEN] = s_synced_list;
    s_synced_list = new_list;
    s_synced_count = count;
    if (s_cache) memset(s_cache, 0, sizeof(dns_cache_entry_t) * DNS_CACHE_SIZE);
    xSemaphoreGive(s_mutex);
    if (old_list) free(old_list);

    char msg[112];
    snprintf(msg, sizeof(msg), "Da dong bo %lu ten mien vao PSRAM%s",
             (unsigned long)count, saved ? " & luu ben vung Flash SPIFFS" : "");
    char res[96];
    snprintf(res, sizeof(res), "{\"synced_rules\":%lu}", (unsigned long)count);
    app_job_update(a->job_id, JOB_STATE_DONE, 100, msg, res);
    system_monitor_log("info", "AdBlock PSRAM sync complete: %lu domains", (unsigned long)count);

    s_sync_running = false;
    free(a);
    vTaskDelete(NULL);
}

esp_err_t dns_adblock_start_sync(const char *job_id, const char *url)
{
    if (!job_id || !url || s_sync_running) return ESP_ERR_INVALID_STATE;
    sync_task_arg_t *a = calloc(1, sizeof(sync_task_arg_t));
    if (!a) return ESP_ERR_NO_MEM;
    strlcpy(a->job_id, job_id, sizeof(a->job_id));
    strlcpy(a->url, url, sizeof(a->url));
    s_sync_running = true;
    if (xTaskCreate(adblock_sync_task, "adblock_sync", 8192, a, 4, NULL) != pdPASS) {
        s_sync_running = false;
        free(a);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void dns_adblock_get_stats(adblock_stats_t *out_stats)
{
    if (!out_stats || !s_mutex) return;
    memset(out_stats, 0, sizeof(*out_stats));
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    out_stats->running = s_running;
    out_stats->enabled = s_enabled;
    out_stats->hybrid_adguard = s_hybrid_adguard;
    out_stats->persisted_spiffs = s_persisted_spiffs;
    strlcpy(out_stats->upstream_dns, s_upstream_dns, sizeof(out_stats->upstream_dns));
    out_stats->total_queries = s_total_queries;
    out_stats->blocked_queries = s_blocked_queries;
    out_stats->cache_hits = s_cache_hits;
    out_stats->builtin_rules = BUILTIN_COUNT;
    out_stats->synced_rules = s_synced_count;
    out_stats->recent_count = s_recent_count;
    size_t start = (s_recent_head + ADBLOCK_RECENT_MAX - s_recent_count) % ADBLOCK_RECENT_MAX;
    for (size_t i = 0; i < s_recent_count; i++) {
        size_t idx = (start + s_recent_count - 1 - i) % ADBLOCK_RECENT_MAX;
        out_stats->recent[i] = s_recent[idx];
    }
    out_stats->qlog_count = s_qlog_count;
    size_t qstart = (s_qlog_head + ADBLOCK_QLOG_MAX - s_qlog_count) % ADBLOCK_QLOG_MAX;
    for (size_t i = 0; i < s_qlog_count; i++) {
        size_t idx = (qstart + s_qlog_count - 1 - i) % ADBLOCK_QLOG_MAX;
        out_stats->qlog[i] = s_qlog[idx];
    }
    out_stats->top_count = s_top_count;
    for (size_t i = 0; i < s_top_count; i++) {
        out_stats->top[i] = s_top[i];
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
    s_qlog_head = 0;
    s_qlog_count = 0;
    s_top_count = 0;
    xSemaphoreGive(s_mutex);
}
