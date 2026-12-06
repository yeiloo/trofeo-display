#include "tdof_usb.h"

#include <stdio.h>
#include <string.h>

#include "esp_intr_alloc.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "soc/soc.h"
#include "soc/usb_wrap_struct.h"
#include "usb/usb_host.h"

static const char *TAG = "tdof_usb";

#define VID 0x0416u
#define PID 0x540Fu
#define EP_OUT 0x09u
#define EP_IN 0x81u
#define CMD_MAGIC 0x464F4454u   /* "TDOF" */
#define REPLY_MAGIC 0x524F4454u /* "TDOR" */
#define XFER_TIMEOUT_MS 3000

#define EV_ATTACHED BIT0

static usb_host_client_handle_t s_client;
static usb_device_handle_t s_dev;
static volatile uint8_t s_new_addr;
static volatile bool s_gone;
static EventGroupHandle_t s_events;
static SemaphoreHandle_t s_lock;

/* Two OUT transfers alternate so the controller always has the next chunk queued. */
static usb_transfer_t *s_out[2];
static usb_transfer_t *s_in;
static SemaphoreHandle_t s_out_done[2], s_in_done;
static uint32_t s_seq;
static tdof_usb_stats_t s_stats;
/* Behind a hub the display needs the hub to enumerate and power its port first,
 * so wait longer before power-cycling the root port again. */
static uint32_t s_retry_ms = 6000;

static void xfer_cb(usb_transfer_t *t) { xSemaphoreGive((SemaphoreHandle_t)t->context); }

static void client_cb(const usb_host_client_event_msg_t *msg, void *arg) {
    (void)arg;
    if (msg->event == USB_HOST_CLIENT_EVENT_NEW_DEV) {
        s_new_addr = msg->new_dev.address;
        xEventGroupSetBits(s_events, BIT1);
    } else if (msg->event == USB_HOST_CLIENT_EVENT_DEV_GONE) {
        if (s_dev && msg->dev_gone.dev_hdl == s_dev) {
            s_gone = true;
            ESP_LOGW(TAG, "display detached");
        }
    }
}

static void close_device(void) {
    if (!s_dev) return;
    usb_host_interface_release(s_client, s_dev, 0);
    usb_host_device_close(s_client, s_dev);
    s_dev = NULL;
    xEventGroupClearBits(s_events, EV_ATTACHED);
}

static void try_open(uint8_t addr) {
    usb_device_handle_t dev;
    if (usb_host_device_open(s_client, addr, &dev) != ESP_OK) return;
    const usb_device_desc_t *d;
    usb_device_info_t info;
    usb_host_get_device_descriptor(dev, &d);
    usb_host_device_info(dev, &info);
    ESP_LOGI(TAG, "device %04x:%04x speed=%s", d->idVendor, d->idProduct,
             info.speed == USB_SPEED_FULL ? "full" : info.speed == USB_SPEED_LOW ? "low" : "high");
    if (d->idVendor != VID || d->idProduct != PID) {
        if (d->bDeviceClass == USB_CLASS_HUB) {
            s_retry_ms = 20000;
            ESP_LOGI(TAG, "hub found; retry interval %lu ms", (unsigned long)s_retry_ms);
        }
        if (d->idVendor == VID && d->idProduct == 0x5408) {
            ESP_LOGW(TAG, "display runs the stock firmware (5408); flash TDOF first");
        }
        usb_host_device_close(s_client, dev);
        return;
    }
    esp_err_t err = usb_host_interface_claim(s_client, dev, 0, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "claim interface failed: %s", esp_err_to_name(err));
        usb_host_device_close(s_client, dev);
        return;
    }
    s_dev = dev;
    s_gone = false;
    xEventGroupSetBits(s_events, EV_ATTACHED);
    ESP_LOGI(TAG, "Trofeo display attached");
}

static void host_lib_task(void *arg) {
    (void)arg;
    while (1) {
        uint32_t flags;
        usb_host_lib_handle_events(portMAX_DELAY, &flags);
    }
}

static void client_task(void *arg) {
    (void)arg;
    usb_host_client_config_t cfg = {
        .is_synchronous = false,
        .max_num_event_msg = 8,
        .async = {.client_event_callback = client_cb, .callback_arg = NULL},
    };
    ESP_ERROR_CHECK(usb_host_client_register(&cfg, &s_client));
    TickType_t last_try = xTaskGetTickCount();
    while (1) {
        usb_host_client_handle_events(s_client, pdMS_TO_TICKS(50));
        /* The host library gives up after one failed enumeration. If nothing
         * usable appeared, power-cycle the root port so the display is reset
         * and enumerated again. */
        if (!s_dev && xTaskGetTickCount() - last_try > pdMS_TO_TICKS(s_retry_ms)) {
            last_try = xTaskGetTickCount();
            s_stats.enum_retries++;
            uint32_t hprt = REG_READ(0x60080440u);
            uint32_t hcfg = REG_READ(0x60080400u);
            uint32_t hcchar0 = REG_READ(0x60080500u);
            uint32_t hctsiz0 = REG_READ(0x60080510u);
            uint32_t wrap = USB_WRAP.otg_conf.val;
            ESP_LOGI(TAG, "no display yet, re-enumerating (try %lu) HPRT=0x%08lx(conn=%lu ena=%lu ln=%lu spd=%lu) HCFG=0x%08lx HC0=0x%08lx/0x%08lx WRAP=0x%08lx",
                     (unsigned long)s_stats.enum_retries, (unsigned long)hprt,
                     (unsigned long)(hprt & 1u), (unsigned long)((hprt >> 2) & 1u),
                     (unsigned long)((hprt >> 10) & 3u), (unsigned long)((hprt >> 17) & 3u),
                     (unsigned long)hcfg, (unsigned long)hcchar0, (unsigned long)hctsiz0,
                     (unsigned long)wrap);
            usb_host_lib_set_root_port_power(false);
            vTaskDelay(pdMS_TO_TICKS(300));
            usb_host_lib_set_root_port_power(true);
        }
        if (xEventGroupGetBits(s_events) & BIT1) {
            xEventGroupClearBits(s_events, BIT1);
            xSemaphoreTake(s_lock, portMAX_DELAY);
            if (!s_dev) try_open(s_new_addr);
            xSemaphoreGive(s_lock);
        }
        if (s_gone && xSemaphoreTake(s_lock, 0) == pdTRUE) {
            close_device();
            s_gone = false;
            xSemaphoreGive(s_lock);
        }
    }
}

esp_err_t tdof_usb_start(void) {
    esp_log_level_set("ENUM", ESP_LOG_VERBOSE);
    esp_log_level_set("HUB", ESP_LOG_VERBOSE);
    esp_log_level_set("USBH", ESP_LOG_VERBOSE);
    esp_log_level_set("HCD DWC", ESP_LOG_VERBOSE);
    s_events = xEventGroupCreate();
    s_lock = xSemaphoreCreateMutex();
    s_in_done = xSemaphoreCreateBinary();
    usb_host_config_t host_cfg = {.skip_phy_setup = false, .intr_flags = ESP_INTR_FLAG_LEVEL1};
    ESP_ERROR_CHECK(usb_host_install(&host_cfg));
    for (int i = 0; i < 2; ++i) {
        s_out_done[i] = xSemaphoreCreateBinary();
        ESP_ERROR_CHECK(usb_host_transfer_alloc(TDOF_CHUNK, 0, &s_out[i]));
        s_out[i]->callback = xfer_cb;
        s_out[i]->context = s_out_done[i];
        s_out[i]->bEndpointAddress = EP_OUT;
    }
    ESP_ERROR_CHECK(usb_host_transfer_alloc(64, 0, &s_in));
    s_in->callback = xfer_cb;
    s_in->context = s_in_done;
    s_in->bEndpointAddress = EP_IN;
    xTaskCreatePinnedToCore(host_lib_task, "usb_lib", 4096, NULL, 10, NULL, 0);
    xTaskCreatePinnedToCore(client_task, "usb_client", 4096, NULL, 9, NULL, 0);
    return ESP_OK;
}

bool tdof_connected(void) { return s_dev != NULL && !s_gone; }

bool tdof_wait_device(uint32_t timeout_ms) {
    return xEventGroupWaitBits(s_events, EV_ATTACHED, pdFALSE, pdTRUE, pdMS_TO_TICKS(timeout_ms)) &
           EV_ATTACHED;
}

static void set_error(const char *what, int code) {
    s_stats.errors++;
    snprintf(s_stats.last_error, sizeof(s_stats.last_error), "%s (%d)", what, code);
    ESP_LOGW(TAG, "%s", s_stats.last_error);
}

static void flush_ep(uint8_t ep) {
    usb_host_endpoint_halt(s_dev, ep);
    usb_host_endpoint_flush(s_dev, ep);
    usb_host_endpoint_clear(s_dev, ep);
}

void tdof_recover(void) {
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_dev && !s_gone) {
        flush_ep(EP_OUT);
        flush_ep(EP_IN);
        /* drain completions of flushed transfers */
        for (int i = 0; i < 2; ++i) xSemaphoreTake(s_out_done[i], pdMS_TO_TICKS(100));
        xSemaphoreTake(s_in_done, pdMS_TO_TICKS(100));
    }
    xSemaphoreGive(s_lock);
}

static esp_err_t out_wait(int i) {
    if (xSemaphoreTake(s_out_done[i], pdMS_TO_TICKS(XFER_TIMEOUT_MS)) != pdTRUE) {
        set_error("OUT timeout", i);
        return ESP_ERR_TIMEOUT;
    }
    if (s_out[i]->status != USB_TRANSFER_STATUS_COMPLETED) {
        set_error("OUT status", s_out[i]->status);
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t out_submit(int i, size_t len) {
    s_out[i]->device_handle = s_dev;
    s_out[i]->num_bytes = (int)len;
    esp_err_t err = usb_host_transfer_submit(s_out[i]);
    if (err != ESP_OK) set_error("OUT submit", err);
    else s_stats.out_bytes += len;
    return err;
}

esp_err_t tdof_transact(uint16_t cmd, uint16_t flags, const uint32_t args[4],
                        uint32_t payload_len, tdof_fill_fn fill, void *ctx,
                        tdof_reply_t *reply) {
    return tdof_transact_extra(cmd, flags, args, payload_len, fill, ctx, NULL, 0, reply, NULL, 0);
}

esp_err_t tdof_transact_extra(uint16_t cmd, uint16_t flags, const uint32_t args[4],
                             uint32_t payload_len, tdof_fill_fn fill, void *ctx,
                             const void *inline_data, size_t inline_len,
                             tdof_reply_t *reply, uint8_t *extra, size_t extra_capacity) {
    if (inline_len > 480 || (inline_len && !inline_data)) return ESP_ERR_INVALID_ARG;
    if (!tdof_connected()) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (!tdof_connected()) {
        xSemaphoreGive(s_lock);
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = ESP_OK;
    bool pending[2] = {false, false};
    int cur = 0;
    uint32_t seq = ++s_seq;

    /* header: 512 bytes */
    uint8_t *h = s_out[cur]->data_buffer;
    memset(h, 0, 512);
    uint32_t w[8] = {CMD_MAGIC, (uint32_t)cmd | ((uint32_t)flags << 16), seq, payload_len,
                     args ? args[0] : 0, args ? args[1] : 0, args ? args[2] : 0, args ? args[3] : 0};
    memcpy(h, w, sizeof(w));
    if (inline_len) memcpy(h + sizeof(w), inline_data, inline_len);
    err = out_submit(cur, 512);
    if (err != ESP_OK) goto done;
    pending[cur] = true;
    cur ^= 1;

    for (uint32_t off = 0; off < payload_len;) {
        uint32_t n = payload_len - off > TDOF_CHUNK ? TDOF_CHUNK : payload_len - off;
        if (pending[cur]) {
            pending[cur] = false;
            if ((err = out_wait(cur)) != ESP_OK) goto done;
        }
        if (!fill(ctx, s_out[cur]->data_buffer, n)) {
            err = ESP_ERR_INVALID_RESPONSE;
            set_error("payload producer", 0);
            goto done;
        }
        if ((err = out_submit(cur, n)) != ESP_OK) goto done;
        pending[cur] = true;
        cur ^= 1;
        off += n;
    }
    for (int i = 0; i < 2; ++i) {
        if (pending[i]) {
            pending[i] = false;
            if ((err = out_wait(i)) != ESP_OK) goto done;
        }
    }

    s_in->device_handle = s_dev;
    s_in->num_bytes = 64;
    if ((err = usb_host_transfer_submit(s_in)) != ESP_OK) {
        set_error("IN submit", err);
        goto done;
    }
    if (xSemaphoreTake(s_in_done, pdMS_TO_TICKS(XFER_TIMEOUT_MS)) != pdTRUE) {
        set_error("IN timeout", cmd);
        err = ESP_ERR_TIMEOUT;
        goto done;
    }
    if (s_in->status != USB_TRANSFER_STATUS_COMPLETED || s_in->actual_num_bytes < 48) {
        set_error("IN status", s_in->status);
        err = ESP_FAIL;
        goto done;
    }
    tdof_reply_t rep;
    memcpy(&rep, s_in->data_buffer, sizeof(rep));
    if (rep.magic != REPLY_MAGIC || rep.cmd != cmd || rep.seq != seq) {
        set_error("bad reply", rep.cmd);
        err = ESP_ERR_INVALID_RESPONSE;
        goto done;
    }
    if (reply) *reply = rep;
    if (rep.status != 0) {
        char what[40];
        snprintf(what, sizeof(what), "cmd 0x%04x status", cmd);
        set_error(what, rep.status);
        err = ESP_ERR_INVALID_ARG;
        goto done;
    }
    if (extra) {
        size_t length = rep.val[0];
        if (length > extra_capacity || length % 64) {
            set_error("extra length", (int)length);
            err = ESP_ERR_INVALID_RESPONSE;
            goto done;
        }
        for (size_t off = 0; off < length; off += 64) {
            s_in->num_bytes = 64;
            err = usb_host_transfer_submit(s_in);
            if (err != ESP_OK || xSemaphoreTake(s_in_done, pdMS_TO_TICKS(XFER_TIMEOUT_MS)) != pdTRUE ||
                s_in->status != USB_TRANSFER_STATUS_COMPLETED || s_in->actual_num_bytes != 64) {
                set_error("extra IN", (int)off);
                err = ESP_ERR_INVALID_RESPONSE;
                goto done;
            }
            memcpy(extra + off, s_in->data_buffer, 64);
        }
    }
    s_stats.transactions++;
    if (cmd == TDOF_CMD_INFO) {
        memcpy(s_stats.fw, rep.fw_ver, 16);
        s_stats.fw[16] = 0;
        s_stats.caps = rep.capabilities;
    }

done:
    /* never leave a transfer in flight that still points at our buffers */
    for (int i = 0; i < 2; ++i) {
        if (pending[i]) (void)out_wait(i);
    }
    xSemaphoreGive(s_lock);
    return err;
}

void tdof_usb_get_stats(tdof_usb_stats_t *out) { *out = s_stats; }
