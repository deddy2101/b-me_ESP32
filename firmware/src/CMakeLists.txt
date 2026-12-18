idf_component_register(SRCS "main.c" "ui.c" "settings.c" "can_bus.c" "monitor.c" "slcan.c"
                            "console.c" "audio_out.c" "bt_audio.c" "hfp.c" "pbap.c" "wm8960.c" "bme_text.c" "aec.c" "bme_emu.c" "api.c"
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES driver bt nvs_flash esp_driver_i2s esp_driver_i2c esp_driver_uart esp_driver_gpio
                                     esp_ringbuf esp_timer esp_system esp_app_format)
