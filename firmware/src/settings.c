#include "settings.h"

#include <string.h>

#include "esp_log.h"
#include "nvs.h"

static const char *TAG = "cfg";

#define SETTINGS_VERSION 4

typedef struct {
    uint8_t version;
    settings_t s;
} stored_t;

static settings_t s_cfg;

static void defaults(settings_t *c)
{
    *c = (settings_t){
        .bus = BUS_B,
        .bitrate = 50000,  // B-CAN Fiat low-speed: da confermare con "auto"
        .listen_only = true,
        .log_mode = LOG_ALL,
        .console_mode = CONSOLE_MONITOR,
        .slcan_tx = false,
        .can_autostart = true,
        .emu_mode = EMU_OFF,
        .emu_log = false,
        .sleep_auto_s = 0,  // auto-sleep disattivato: si abilita con "sleep auto <sec>"
        .line_db = 0,
        .line_on = true,
        .spk_on = false,
        .spk_db = -10,
        .spk_dc = 0,
        .spk_ac = 0,
        .dac_db = 0,
    };
}

void settings_load(void)
{
    defaults(&s_cfg);
    nvs_handle_t h;
    if (nvs_open("bme", NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    stored_t st;
    size_t len = sizeof(st);
    if (nvs_get_blob(h, "cfg", &st, &len) == ESP_OK && len == sizeof(st) && st.version == SETTINGS_VERSION) {
        s_cfg = st.s;
    } else {
        ESP_LOGW(TAG, "impostazioni assenti o di un'altra versione: uso i valori predefiniti");
    }
    nvs_close(h);
}

void settings_save(void)
{
    nvs_handle_t h;
    if (nvs_open("bme", NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGE(TAG, "NVS non disponibile");
        return;
    }
    stored_t st = {.version = SETTINGS_VERSION, .s = s_cfg};
    if (nvs_set_blob(h, "cfg", &st, sizeof(st)) != ESP_OK || nvs_commit(h) != ESP_OK) {
        ESP_LOGE(TAG, "salvataggio fallito");
    }
    nvs_close(h);
}

settings_t *settings(void)
{
    return &s_cfg;
}
