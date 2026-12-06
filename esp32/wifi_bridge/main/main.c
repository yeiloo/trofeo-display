/* Trofeo Wi-Fi bridge for ESP32-S3.
 *
 * The display hangs off the ESP32-S3's native USB-OTG port (full speed). A
 * computer on the same network connects to tcp/5410 and speaks the normal TDOF
 * USB protocol; the bridge forwards every command to the display and returns
 * its 64-byte reply. On the computer, use trofeo.net_device.NetTrofeoDevice in
 * place of OpenTrofeoDevice.
 *
 * Set the Wi-Fi network with `idf.py menuconfig` -> "Trofeo Wi-Fi bridge".
 */

#include <string.h>

#include "bridge.h"
#include "tdof_usb.h"

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

static const char *TAG = "trofeo_bridge";
static char s_ip[16] = "-";

static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg;
    if (base == WIFI_EVENT && (id == WIFI_EVENT_STA_START || id == WIFI_EVENT_STA_DISCONNECTED)) {
        if (id == WIFI_EVENT_STA_DISCONNECTED) strcpy(s_ip, "-");
        esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        snprintf(s_ip, sizeof(s_ip), IPSTR, IP2STR(&e->ip_info.ip));
        ESP_LOGI(TAG, "got ip %s, bridge on tcp/%d", s_ip, BRIDGE_PORT);
    }
}

static void wifi_start(void) {
    if (strlen(CONFIG_TROFEO_WIFI_SSID) == 0) {
        ESP_LOGE(TAG, "No Wi-Fi network set: run `idf.py menuconfig` -> Trofeo Wi-Fi bridge");
        return;
    }
    esp_netif_t *netif = esp_netif_create_default_wifi_sta();
    esp_netif_set_hostname(netif, CONFIG_TROFEO_HOSTNAME);
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, NULL);
    wifi_config_t sta = {0};
    strlcpy((char *)sta.sta.ssid, CONFIG_TROFEO_WIFI_SSID, sizeof(sta.sta.ssid));
    strlcpy((char *)sta.sta.password, CONFIG_TROFEO_WIFI_PASSWORD, sizeof(sta.sta.password));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta));
    ESP_ERROR_CHECK(esp_wifi_start());
    esp_wifi_set_ps(WIFI_PS_NONE);  /* power save adds tens of ms of latency per command */
}

void app_main(void) {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    bridge_set_parked(true);  /* nothing else draws on the display */
    wifi_start();
    bridge_start();
    /* Wi-Fi first: the USB port switches to host mode from here on, so a
     * development board's USB serial console on that port disappears. */
    vTaskDelay(pdMS_TO_TICKS(1500));
    ESP_ERROR_CHECK(tdof_usb_start());

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(10000));
        tdof_usb_stats_t u;
        bridge_stats_t b;
        tdof_usb_get_stats(&u);
        bridge_get_stats(&b);
        ESP_LOGI(TAG, "ip %s | display %s %s | client %s | commands %lu errors %lu",
                 s_ip, tdof_connected() ? "attached" : "not connected", u.fw,
                 b.active ? b.peer : "-", (unsigned long)b.commands, (unsigned long)b.errors);
    }
}
