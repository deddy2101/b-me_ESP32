// Test della codifica del testo sul PC:  gcc -I../src -o /tmp/t test_bme_text.c ../src/bme_text.c && /tmp/t
// I valori attesi vengono dall'algoritmo di Montefoschi (TextMessage.py) applicato alle stesse stringhe.
#include <stdio.h>
#include <string.h>

#include "bme_text.h"

static int fails;

static void check(const char *name, const bme_frame8_t *f, size_t n, const char *expected)
{
    char got[256] = "";
    for (size_t i = 0; i < n; i++) {
        char b[20];
        snprintf(b, sizeof(b), "%s%02X%02X%02X%02X%02X%02X%02X%02X", i ? " " : "", f[i].data[0], f[i].data[1],
                 f[i].data[2], f[i].data[3], f[i].data[4], f[i].data[5], f[i].data[6], f[i].data[7]);
        strcat(got, b);
    }
    int ok = !strcmp(got, expected);
    fails += !ok;
    printf("%s %s\n", ok ? "ok  " : "FAIL", name);
    if (!ok) printf("     atteso %s\n     ottenuto %s\n", expected, got);
}

static void music(const char *title, const char *artist, const char *folder, const char *expected)
{
    bme_frame8_t f[BME_TEXT_MAX_FRAMES];
    size_t n = bme_text_music(folder, artist, title, f, BME_TEXT_MAX_FRAMES);
    check(title, f, n, expected);
}

static void panel(const char *text, int menu, const char *expected)
{
    bme_frame8_t f[2] = {0};
    size_t n = bme_text_panel(text, menu, f, 2);
    check(text, f, n, expected);
}

static void norm(const char *in, size_t maxlen, const char *expected)
{
    char out[64];
    bme_text_normalize(in, maxlen, out, sizeof(out));
    int ok = !strcmp(out, expected);
    fails += !ok;
    printf("%s normalize \"%s\" -> \"%s\"\n", ok ? "ok  " : "FAIL", in, out);
}

static void scroll(const char *norm, size_t pos, const char *expected)
{
    char out[20];
    bme_text_scroll(norm, pos, 12, out, sizeof(out));
    if (strcmp(out, expected)) {
        printf("FAIL scroll %zu: '%s' invece di '%s'\n", pos, out, expected);
        fails++;
    }
}

int main(void)
{
    music("BOHEMIAN RHAPSODY", "Queen", NULL, "302A03F72041067F 312A35A4D0614319 322AA1D4CC6DE68F 332A900000000000");
    music("Albachiara", "Vasco Rossi", "Rock", "302A75A396FE131E 312A39AA1D69E794 322AFCC5CD30E4D4 332A31D300000000");
    music("Song 2: the return!", "Blur", NULL, "302A03F35781DFDE 312A6994A80FAA1F 322A4D0A1D41F81D 332A640000000000");
    // Montefoschi tronca a 18 caratteri dopo aver tolto gli spazi finali e manda "A VERY LONG TITLE "
    // con lo spazio in fondo (ultimo byte 28); noi lo togliamo (00).
    music("A very long title that is cut", "An artist name too long", "folder",
          "402A45A5CF41DFCC 412A66831D7D479F 422AA1931843F328 432A850764A17699 442A4A87D47D7400");
    panel("HELLO PANDA", 0, "10164D05D76A86CC 111664F300000000");
    panel("MENU 1/2", 1, "101A610660A02EC3 111A000000000000");

    norm("perché città", 14, "PERCHE CITTA");
    norm("Ñandú  ×  Ça va", 20, "NANDU X CA VA");
    norm("Don't stop   ", 14, "DON T STOP");
    norm("25°C §3", 14, "25\xB0" "C \xA7" "3");
    norm("\xF0\x9F\x8E\xB5 emoji", 14, "EMOJI");

    scroll("CORTO", 3, "CORTO");
    scroll("POCKETFUL OF SUNSHINE", 0, "POCKETFUL OF");
    scroll("POCKETFUL OF SUNSHINE", 10, "OF SUNSHINE ");
    scroll("POCKETFUL OF SUNSHINE", 20, "E   POCKETFU");
    scroll("POCKETFUL OF SUNSHINE", 24, "POCKETFUL OF");
    {
        // la finestra con gli spazi in testa resta larga 12: la radio centra il testo
        bme_frame8_t f[BME_TEXT_MAX_FRAMES];
        size_t a = bme_text_music_window(NULL, "X", "  ABC       ", f, BME_TEXT_MAX_FRAMES);
        size_t b = bme_text_music_window(NULL, "X", "ABCDEFGHIJKL", f, BME_TEXT_MAX_FRAMES);
        if (!a || a != b) {
            printf("FAIL window: %zu frame invece di %zu\n", a, b);
            fails++;
        }
    }

    printf(fails ? "\n%d test falliti\n" : "\ntutti i test ok\n", fails);
    return fails != 0;
}
