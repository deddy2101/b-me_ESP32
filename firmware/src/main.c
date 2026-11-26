// b&me ESP32 — firmware di test per la Panda 319:
//   - sniffer CAN (B-CAN con TJA1055, C-CAN con SN65HVD230), log candump, tabella ID, autobaud
//   - gateway slcan per SocketCAN (slcand) su Linux
//   - Bluetooth A2DP sink -> I2S -> codec WM8960 (uscita di linea verso la radio) e AVRCP
//   - emulatore del Blue&Me verso body computer, radio e quadro (bme_emu.c, ID in bme_ids.h)
// Nessuna trasmissione sul CAN finché non si dà il comando "normal".
#include "audio_out.h"
#include "bme_emu.h"
#include "bt_audio.h"
#include "can_bus.h"
#include "console.h"
#include "api.h"
#include "esp_log.h"
#include "monitor.h"
#include "nvs_flash.h"
#include "settings.h"
#include "ui.h"
#include "wm8960.h"

#ifndef BT_DEVICE_NAME
#define BT_DEVICE_NAME "deddas Panda"
#endif

static const char *TAG = "main";

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    settings_load();
    ui_init();
    if (settings()->console_mode == CONSOLE_SLCAN) {
        ui_set_quiet(true);  // subito: in slcan sulla seriale non deve uscire testo
    }
    ESP_ERROR_CHECK(can_bus_init());
    monitor_init();
    ESP_ERROR_CHECK(audio_out_init());
    if (wm8960_init() == ESP_OK) {  // dopo l'I2S: il codec è periferica e prende i clock dall'ESP32. Facoltativo.
        codec_apply_settings();
    }
    err = bt_audio_init(BT_DEVICE_NAME);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Bluetooth non avviato: %s (il CAN funziona lo stesso)", esp_err_to_name(err));
    }
    bme_emu_init();  // spento di default; trasmette solo con "emu on" + "normal"
    api_init();      // righe "@{...}" per il cruscotto (host/): partono solo col comando "api on"
    console_start();
}
