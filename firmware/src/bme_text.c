#include "bme_text.h"

#include <string.h>

#include "bme_ids.h"

#define CODE_END 0x00
#define CODE_SEP 0x3F

// Codice a 6 bit di un carattere già normalizzato, -1 se non è nell'alfabeto
static int char_code(unsigned char c)
{
    if (c >= '0' && c <= '9') return 0x01 + (c - '0');
    if (c >= 'A' && c <= 'Z') return 0x0C + (c - 'A');
    switch (c) {
    case '.':  return 0x0B;
    case ' ':  return 0x28;
    case 0xA7: return 0x2C;  // §
    case '_':  return 0x32;
    case '?':  return 0x35;
    case 0xB0: return 0x36;  // °
    case '!':  return 0x37;
    case '+':  return 0x38;
    case '-':  return 0x39;
    case ':':  return 0x3A;
    case '/':  return 0x3B;
    case '#':  return 0x3C;
    case '*':  return 0x3D;
    default:   return -1;
    }
}

// Lettera base dei caratteri latini U+00C0..U+00FF (già in maiuscolo), 0 = nessuna
static char latin1_base(uint32_t cp)
{
    static const char map[] =
        "AAAAAAACEEEEIIII"   // C0-CF  ÀÁÂÃÄÅÆÇÈÉÊËÌÍÎÏ
        "DNOOOOOXOUUUUY\0\0" // D0-DF  ÐÑÒÓÔÕÖ×ØÙÚÛÜÝÞß
        "AAAAAAACEEEEIIII"   // E0-EF
        "DNOOOOO\0OUUUUY\0Y";// F0-FF
    if (cp < 0xC0 || cp > 0xFF) return 0;
    return map[cp - 0xC0];
}

static uint32_t utf8_next(const char **ps)
{
    const unsigned char *s = (const unsigned char *)*ps;
    uint32_t cp;
    int extra;
    if (s[0] < 0x80) { cp = s[0]; extra = 0; }
    else if ((s[0] & 0xE0) == 0xC0) { cp = s[0] & 0x1F; extra = 1; }
    else if ((s[0] & 0xF0) == 0xE0) { cp = s[0] & 0x0F; extra = 2; }
    else if ((s[0] & 0xF8) == 0xF0) { cp = s[0] & 0x07; extra = 3; }
    else { *ps += 1; return 0xFFFD; }
    for (int i = 1; i <= extra; i++) {
        if ((s[i] & 0xC0) != 0x80) { *ps += i; return 0xFFFD; }
        cp = (cp << 6) | (s[i] & 0x3F);
    }
    *ps += 1 + extra;
    return cp;
}

size_t bme_text_normalize(const char *in, size_t maxlen, char *out, size_t outsize)
{
    if (!outsize) return 0;
    size_t n = 0;
    const char *p = in ? in : "";
    while (*p && n < maxlen && n + 1 < outsize) {
        uint32_t cp = utf8_next(&p);
        unsigned char c;
        if (cp >= 'a' && cp <= 'z') c = (unsigned char)(cp - 'a' + 'A');
        else if (cp < 0x80 && char_code((unsigned char)cp) >= 0) c = (unsigned char)cp;
        else if (cp == 0xB0 || cp == 0xA7) c = (unsigned char)cp;
        else if (latin1_base(cp)) c = (unsigned char)latin1_base(cp);
        else c = ' ';
        if (c == ' ' && (!n || out[n - 1] == ' ')) continue;  // spazi iniziali e doppi
        out[n++] = (char)c;
    }
    while (n && out[n - 1] == ' ') n--;  // spazi finali
    out[n] = 0;
    return n;
}

// ---------------------------------------------------------------- flusso di bit

typedef struct {
    uint8_t buf[BME_TEXT_MAX_FRAMES * 6];
    size_t bits;
    int overflow;
} bits_t;

static void put6(bits_t *b, unsigned code)
{
    if (b->bits + 6 > sizeof(b->buf) * 8) {
        b->overflow = 1;
        return;
    }
    for (int i = 5; i >= 0; i--) {
        if (code & (1u << i)) b->buf[b->bits / 8] |= (uint8_t)(0x80 >> (b->bits % 8));
        b->bits++;
    }
}

static void put_string(bits_t *b, const char *s, size_t maxlen)
{
    char norm[64];
    size_t n = bme_text_normalize(s, maxlen, norm, sizeof(norm));
    for (size_t i = 0; i < n; i++) {
        put6(b, (unsigned)char_code((unsigned char)norm[i]));
    }
}

size_t bme_text_music(const char *folder, const char *artist, const char *title, bme_frame8_t *out, size_t max)
{
    bits_t b = {0};
    if (folder && *folder) put_string(&b, folder, 14);
    else put6(&b, CODE_END);
    put6(&b, CODE_SEP);
    put_string(&b, artist, 14);
    put6(&b, CODE_SEP);
    put_string(&b, title, 18);
    size_t frames = (b.bits + 47) / 48;
    if (b.overflow || frames == 0 || frames > max || frames > 16) return 0;
    for (size_t i = 0; i < frames; i++) {
        out[i].data[0] = (uint8_t)(((frames - 1) << 4) | i);
        out[i].data[1] = BME_TEXT_TYPE_MUSIC;
        memcpy(&out[i].data[2], &b.buf[i * 6], 6);
    }
    return frames;
}

size_t bme_text_panel(const char *text, int menu, bme_frame8_t *out, size_t max)
{
    if (max < 2) return 0;
    bits_t b = {0};
    put_string(&b, text, 16);
    uint16_t p1 = menu ? BME_PANEL_MENU_PREFIX_1 : BME_PANEL_PREFIX_1;
    uint16_t p2 = menu ? BME_PANEL_MENU_PREFIX_2 : BME_PANEL_PREFIX_2;
    out[0].data[0] = p1 >> 8;
    out[0].data[1] = p1 & 0xFF;
    out[1].data[0] = p2 >> 8;
    out[1].data[1] = p2 & 0xFF;
    memcpy(&out[0].data[2], &b.buf[0], 6);
    memcpy(&out[1].data[2], &b.buf[6], 6);
    return 2;
}
