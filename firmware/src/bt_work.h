// Interno al Bluetooth: i callback dello stack copiano il parametro e lo elaborano nel task di
// lavoro di bt_audio.c (lì si possono chiamare le API senza bloccare Bluedroid).
#pragma once

#include <stddef.h>
#include <stdint.h>

typedef void (*bt_work_fn_t)(uint16_t event, void *param);

void bt_work_post(bt_work_fn_t fn, uint16_t event, const void *param, size_t size);
