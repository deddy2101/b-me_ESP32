#include "ui.h"

#include <stdarg.h>
#include <stdio.h>

#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "esp_log.h"

#define UI_UART      UART_NUM_0
#define UI_RX_BUF    1024
#define UI_TX_BUF    16384  // un bus a 500 kbit/s produce raffiche: meglio un buffer grande
#define UI_BAUD      921600 // bootloader e primi log restano a 115200; da qui in poi 921600

static volatile bool s_quiet;

void ui_init(void)
{
    // Driver sulla UART della console: printf/ESP_LOG e ui_raw passano tutti dallo stesso buffer
    // e non si mescolano a metà riga.
    ESP_ERROR_CHECK(uart_driver_install(UI_UART, UI_RX_BUF, UI_TX_BUF, 0, NULL, 0));
    uart_wait_tx_done(UI_UART, pdMS_TO_TICKS(100));
    uart_set_baudrate(UI_UART, UI_BAUD);
    uart_vfs_dev_use_driver(UI_UART);
    setvbuf(stdout, NULL, _IONBF, 0);
}

void ui_printf(const char *fmt, ...)
{
    if (s_quiet) {
        return;
    }
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    if (n >= (int)sizeof(buf)) {
        n = sizeof(buf) - 1;
    }
    uart_write_bytes(UI_UART, buf, n);
}

void ui_raw(const char *buf, size_t len)
{
    uart_write_bytes(UI_UART, buf, len);
}

void ui_set_quiet(bool quiet)
{
    s_quiet = quiet;
    esp_log_level_set("*", quiet ? ESP_LOG_NONE : ESP_LOG_INFO);
}

bool ui_quiet(void)
{
    return s_quiet;
}
