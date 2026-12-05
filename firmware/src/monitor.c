#include "monitor.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "settings.h"
#include "ui.h"

#define MAX_IDS 256

typedef monitor_id_t id_entry_t;

static id_entry_t s_ids[MAX_IDS];
static size_t s_nids;
static uint32_t s_table_full;
static SemaphoreHandle_t s_lock;

static bool s_filter_on;
static uint32_t s_filter_id, s_filter_mask;
static uint32_t s_mark;

void monitor_init(void)
{
    s_lock = xSemaphoreCreateMutex();
}

// Ritorna true se il contenuto è cambiato rispetto al frame precedente con lo stesso ID (o è nuovo)
static bool track(const twai_message_t *m, int64_t ts)
{
    bool changed = true;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    id_entry_t *e = NULL;
    for (size_t i = 0; i < s_nids; i++) {
        if (s_ids[i].id == m->identifier && s_ids[i].ext == m->extd) {
            e = &s_ids[i];
            break;
        }
    }
    if (!e) {
        if (s_nids < MAX_IDS) {
            e = &s_ids[s_nids++];
            memset(e, 0, sizeof(*e));
            e->id = m->identifier;
            e->ext = m->extd;
            e->first_us = ts;
        } else {
            s_table_full++;
        }
    } else {
        changed = e->len != m->data_length_code || e->rtr != m->rtr ||
                  memcmp(e->data, m->data, m->data_length_code > 8 ? 8 : m->data_length_code) != 0;
        if (changed) {
            e->changes++;
            for (int i = 0; i < 8; i++) {
                if (e->data[i] != m->data[i]) {
                    e->changed |= 1u << i;
                }
            }
        }
    }
    if (e) {
        e->count++;
        e->last_us = ts;
        e->rtr = m->rtr;
        e->len = m->data_length_code > 8 ? 8 : m->data_length_code;
        memcpy(e->data, m->data, 8);
    }
    xSemaphoreGive(s_lock);
    return changed;
}

static int format_candump(char *buf, size_t size, const twai_message_t *m, int64_t ts)
{
    int n = snprintf(buf, size, "(%lld.%06lld) can0 ", (long long)(ts / 1000000), (long long)(ts % 1000000));
    n += snprintf(buf + n, size - n, m->extd ? "%08lX#" : "%03lX#", (unsigned long)m->identifier);
    if (m->rtr) {
        n += snprintf(buf + n, size - n, "R");
    } else {
        int len = m->data_length_code > 8 ? 8 : m->data_length_code;
        for (int i = 0; i < len; i++) {
            n += snprintf(buf + n, size - n, "%02X", m->data[i]);
        }
    }
    n += snprintf(buf + n, size - n, "\n");
    return n;
}

void monitor_on_frame(const twai_message_t *m, int64_t ts_us)
{
    bool changed = track(m, ts_us);
    uint8_t mode = settings()->log_mode;
    if (mode == LOG_OFF || (mode == LOG_CHANGES && !changed)) {
        return;
    }
    if (s_filter_on && (m->identifier & s_filter_mask) != (s_filter_id & s_filter_mask)) {
        return;
    }
    char line[64];
    int n = format_candump(line, sizeof(line), m, ts_us);
    if (!ui_quiet()) {
        ui_raw(line, n);
    }
}

void monitor_set_filter(uint32_t id, uint32_t mask)
{
    s_filter_id = id;
    s_filter_mask = mask;
    s_filter_on = true;
}

void monitor_clear_filter(void)
{
    s_filter_on = false;
}

bool monitor_get_filter(uint32_t *id, uint32_t *mask)
{
    *id = s_filter_id;
    *mask = s_filter_mask;
    return s_filter_on;
}

void monitor_print_ids(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    size_t n = s_nids;
    // Copia su misura, solo per la durata della stampa (la RAM serve al Bluetooth)
    id_entry_t *copy = malloc((n ? n : 1) * sizeof(id_entry_t));
    if (!copy) {
        xSemaphoreGive(s_lock);
        ui_printf("# tabella degli ID: RAM insufficiente per la copia (%u voci)\n", (unsigned)n);
        return;
    }
    memcpy(copy, s_ids, n * sizeof(id_entry_t));
    uint32_t full = s_table_full;
    xSemaphoreGive(s_lock);

    // Ordinati per ID (insertion sort: poche centinaia di voci)
    for (size_t i = 1; i < n; i++) {
        id_entry_t t = copy[i];
        size_t j = i;
        while (j > 0 && copy[j - 1].id > t.id) {
            copy[j] = copy[j - 1];
            j--;
        }
        copy[j] = t;
    }

    int64_t now = esp_timer_get_time();
    ui_printf("# %u ID   (periodo = media; * = byte che è cambiato almeno una volta)\n", (unsigned)n);
    ui_printf("#  ID        cont.  per.ms  camb.  età s  dati\n");
    for (size_t i = 0; i < n; i++) {
        id_entry_t *e = &copy[i];
        uint32_t period = e->count > 1 ? (uint32_t)((e->last_us - e->first_us) / 1000 / (e->count - 1)) : 0;
        char data[8 * 4 + 1] = "";
        int p = 0;
        if (e->rtr) {
            p = snprintf(data, sizeof(data), "RTR");
        }
        for (int b = 0; b < e->len && !e->rtr; b++) {
            p += snprintf(data + p, sizeof(data) - p, "%02X%c ", e->data[b], (e->changed >> b) & 1 ? '*' : ' ');
        }
        ui_printf(e->ext ? "#  %08lX %6lu %7lu %6lu %6lu  [%u] %s\n" : "#  %03lX      %6lu %7lu %6lu %6lu  [%u] %s\n",
                  (unsigned long)e->id, (unsigned long)e->count, (unsigned long)period, (unsigned long)e->changes,
                  (unsigned long)((now - e->last_us) / 1000000), e->len, data);
        if (i % 16 == 15) {
            vTaskDelay(1);  // lascia respirare la UART
        }
    }
    if (full) {
        ui_printf("# tabella piena: %lu frame di ID nuovi non registrati\n", (unsigned long)full);
    }
    free(copy);
}

size_t monitor_copy_ids(monitor_id_t *out, size_t start, size_t max, size_t *total, uint32_t *full)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    size_t n = start < s_nids ? s_nids - start : 0;
    if (n > max) {
        n = max;
    }
    memcpy(out, s_ids + start, n * sizeof(id_entry_t));
    if (total) {
        *total = s_nids;
    }
    if (full) {
        *full = s_table_full;
    }
    xSemaphoreGive(s_lock);
    return n;
}

void monitor_clear_ids(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_nids = 0;
    s_table_full = 0;
    xSemaphoreGive(s_lock);
}

void monitor_mark(const char *text)
{
    int64_t ts = esp_timer_get_time();
    ui_printf("# MARK %lu (%lld.%06lld) %s\n", (unsigned long)++s_mark, (long long)(ts / 1000000),
              (long long)(ts % 1000000), text ? text : "");
}
