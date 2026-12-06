#include "bridge.h"
#include "tdof_usb.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

static const char *TAG = "bridge";

#define CMD_MAGIC 0x464F4454u   /* "TDOF" */
#define REPLY_MAGIC 0x524F4454u /* "TDOR" */
#define STATUS_BRIDGE 0x00FEu   /* reply status for "the display did not answer" */
#define RECV_TIMEOUT_S 5

static bridge_stats_t s_stats;
static volatile uint32_t s_epoch;
static volatile bool s_parked;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

bool bridge_active(void) { return s_stats.active; }
void bridge_set_parked(bool parked) { s_parked = parked; }
uint32_t bridge_epoch(void) { return s_epoch; }

void bridge_get_stats(bridge_stats_t *out) {
    portENTER_CRITICAL(&s_lock);
    *out = s_stats;
    portEXIT_CRITICAL(&s_lock);
}

static bool recv_all(int sock, void *dst, size_t len) {
    uint8_t *p = dst;
    while (len) {
        int n = recv(sock, p, len, 0);
        if (n <= 0) return false;
        p += n;
        len -= (size_t)n;
    }
    return true;
}

static bool send_all(int sock, const void *src, size_t len) {
    const uint8_t *p = src;
    while (len) {
        int n = send(sock, p, len, 0);
        if (n <= 0) return false;
        p += n;
        len -= (size_t)n;
    }
    return true;
}

typedef struct {
    int sock;
    bool ok;
} sock_fill_t;

/* USB payload producer: pulls the next chunk straight off the socket. */
static bool fill_from_socket(void *ctx, uint8_t *dst, size_t len) {
    sock_fill_t *f = ctx;
    f->ok = recv_all(f->sock, dst, len);
    return f->ok;
}

static void serve(int sock) {
    static uint8_t hdr[512];
    for (;;) {
        if (!recv_all(sock, hdr, sizeof(hdr))) return;
        uint32_t w[8];
        memcpy(w, hdr, sizeof(w));
        uint16_t cmd = (uint16_t)(w[1] & 0xFFFF), flags = (uint16_t)(w[1] >> 16);
        uint32_t seq = w[2], payload = w[3];
        tdof_reply_t rep = {0};
        esp_err_t err = ESP_ERR_INVALID_ARG;
        bool keep = true;

        if (w[0] != CMD_MAGIC || payload % 512) {
            ESP_LOGW(TAG, "bad header magic=0x%08lx len=%lu", (unsigned long)w[0], (unsigned long)payload);
            return; /* stream is out of step, drop the client */
        }
        /* Commands that answer with extra Bulk IN data would need those bytes relayed too. */
        bool unsupported = cmd == 0x0020u || cmd == 0x0021u || cmd == 0x0025u;
        if (unsupported) {
            for (uint32_t left = payload; left;) { /* swallow its payload to stay in step */
                static uint8_t sink[1024];
                uint32_t n = left > sizeof(sink) ? sizeof(sink) : left;
                if (!recv_all(sock, sink, n)) return;
                left -= n;
            }
        } else if (tdof_connected()) {
            sock_fill_t f = {sock, true};
            err = tdof_transact_extra(cmd, flags, &w[4], payload, fill_from_socket, &f,
                                      hdr + 32, 480, &rep, NULL, 0);
            if (!f.ok) {                     /* client vanished mid-payload */
                tdof_recover();
                return;
            }
            if (err != ESP_OK && rep.magic != REPLY_MAGIC) {
                tdof_recover();              /* the display may hold a half command */
                keep = false;
            }
        } else {
            for (uint32_t left = payload; left;) {
                static uint8_t sink[1024];
                uint32_t n = left > sizeof(sink) ? sizeof(sink) : left;
                if (!recv_all(sock, sink, n)) return;
                left -= n;
            }
        }
        if (rep.magic != REPLY_MAGIC) {      /* synthesise a reply the host can parse */
            rep.magic = REPLY_MAGIC;
            rep.cmd = cmd;
            rep.status = STATUS_BRIDGE;
            rep.val[0] = (uint32_t)err;
        }
        rep.seq = seq;                        /* the host matches on its own sequence number */
        portENTER_CRITICAL(&s_lock);
        s_stats.commands++;
        s_stats.bytes += 512 + payload;
        if (rep.status) s_stats.errors++;
        portEXIT_CRITICAL(&s_lock);
        if (!send_all(sock, &rep, sizeof(rep))) return;
        if (!keep) return;
    }
}

static void bridge_task(void *arg) {
    (void)arg;
    int srv = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    int yes = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(BRIDGE_PORT),
                               .sin_addr.s_addr = htonl(INADDR_ANY)};
    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(srv, 1) != 0) {
        ESP_LOGE(TAG, "listen on %d failed: %d", BRIDGE_PORT, errno);
        vTaskDelete(NULL);
    }
    ESP_LOGI(TAG, "listening on tcp/%d", BRIDGE_PORT);
    for (;;) {
        struct sockaddr_in peer;
        socklen_t plen = sizeof(peer);
        int sock = accept(srv, (struct sockaddr *)&peer, &plen);
        if (sock < 0) continue;
        setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));
        struct timeval tv = {.tv_sec = RECV_TIMEOUT_S};
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        portENTER_CRITICAL(&s_lock);
        s_stats.active = true;
        s_stats.sessions++;
        snprintf(s_stats.peer, sizeof(s_stats.peer), "%s", inet_ntoa(peer.sin_addr));
        portEXIT_CRITICAL(&s_lock);
        ESP_LOGI(TAG, "client %s connected", s_stats.peer);
        /* wait until local drawing (if any) has finished its frame and parked */
        for (int i = 0; i < 500 && !s_parked; ++i) vTaskDelay(pdMS_TO_TICKS(5));
        serve(sock);
        shutdown(sock, SHUT_RDWR);
        close(sock);
        portENTER_CRITICAL(&s_lock);
        s_stats.active = false;
        portEXIT_CRITICAL(&s_lock);
        s_epoch++;
        ESP_LOGI(TAG, "client disconnected");
    }
}

void bridge_start(void) {
    xTaskCreatePinnedToCore(bridge_task, "bridge", 6144, NULL, 6, NULL, 0);
}
