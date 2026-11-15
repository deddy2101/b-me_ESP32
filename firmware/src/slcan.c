#include "slcan.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "can_bus.h"
#include "settings.h"
#include "ui.h"

static uint32_t s_bitrate;
static bool s_timestamps;

static const uint32_t s_sn[] = {10000, 20000, 50000, 100000, 125000, 250000, 500000, 800000, 1000000};

static void reply(const char *s)
{
    ui_raw(s, strlen(s));
}

static void ok(void)
{
    reply("\r");
}

static void bell(void)
{
    reply("\a");
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static bool parse_hex(const char *p, int digits, uint32_t *out)
{
    uint32_t v = 0;
    for (int i = 0; i < digits; i++) {
        int h = hexval(p[i]);
        if (h < 0) {
            return false;
        }
        v = (v << 4) | h;
    }
    *out = v;
    return true;
}

void slcan_init(void)
{
    s_bitrate = settings()->bitrate;
    s_timestamps = false;
}

// tiiiLdd.. / Tiiiiiiii Ldd.. / riiiL / RiiiiiiiiL
static void transmit(const char *line)
{
    bool ext = line[0] == 'T' || line[0] == 'R';
    bool rtr = line[0] == 'r' || line[0] == 'R';
    int idlen = ext ? 8 : 3;
    twai_message_t m = {0};
    uint32_t id, len;
    const char *p = line + 1;
    if (strlen(p) < (size_t)idlen + 1 || !parse_hex(p, idlen, &id) || !parse_hex(p + idlen, 1, &len) || len > 8) {
        bell();
        return;
    }
    p += idlen + 1;
    if (!rtr) {
        if (strlen(p) < len * 2) {
            bell();
            return;
        }
        for (uint32_t i = 0; i < len; i++) {
            uint32_t b;
            if (!parse_hex(p + i * 2, 2, &b)) {
                bell();
                return;
            }
            m.data[i] = b;
        }
    }
    m.identifier = id & (ext ? 0x1FFFFFFF : 0x7FF);
    m.extd = ext;
    m.rtr = rtr;
    m.data_length_code = len;
    if (can_bus_send(&m) == ESP_OK) {
        reply(ext ? "Z\r" : "z\r");
    } else {
        bell();
    }
}

void slcan_handle_line(const char *line)
{
    switch (line[0]) {
    case 0:
        ok();
        break;
    case 'S': {
        int n = line[1] - '0';
        if (n < 0 || n > 8 || can_bus_running() || !can_bus_bitrate_supported(s_sn[n])) {
            bell();
        } else {
            s_bitrate = s_sn[n];
            ok();
        }
        break;
    }
    case 'O':
    case 'L': {
        bool listen = line[0] == 'L' || !settings()->slcan_tx;
        if (can_bus_running() || can_bus_start(settings()->bus, s_bitrate, listen) != ESP_OK) {
            bell();
        } else {
            ok();
        }
        break;
    }
    case 'C':
        can_bus_stop();
        ok();
        break;
    case 't':
    case 'T':
    case 'r':
    case 'R':
        transmit(line);
        break;
    case 'F':
        reply("F00\r");
        break;
    case 'V':
        reply("V0101\r");
        break;
    case 'v':
        reply("v0101\r");
        break;
    case 'N':
        reply("NBME1\r");
        break;
    case 'Z':
        s_timestamps = line[1] == '1';
        ok();
        break;
    case 'M':  // filtri hardware: non supportati, si accetta tutto
    case 'm':
    case 'X':
    case 'W':
    case 'U':
    case 'Q':
        ok();
        break;
    default:
        bell();
        break;
    }
}

void slcan_on_frame(const twai_message_t *m, int64_t ts_us)
{
    char buf[40];
    int n;
    int len = m->data_length_code > 8 ? 8 : m->data_length_code;
    if (m->extd) {
        n = snprintf(buf, sizeof(buf), "%c%08lX%d", m->rtr ? 'R' : 'T', (unsigned long)m->identifier, len);
    } else {
        n = snprintf(buf, sizeof(buf), "%c%03lX%d", m->rtr ? 'r' : 't', (unsigned long)m->identifier, len);
    }
    if (!m->rtr) {
        for (int i = 0; i < len; i++) {
            n += snprintf(buf + n, sizeof(buf) - n, "%02X", m->data[i]);
        }
    }
    if (s_timestamps) {
        n += snprintf(buf + n, sizeof(buf) - n, "%04X", (unsigned)((ts_us / 1000) % 60000));
    }
    buf[n++] = '\r';
    ui_raw(buf, n);
}
