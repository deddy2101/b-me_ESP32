#include "console.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "api.h"
#include "audio_out.h"
#include "bme_emu.h"
#include "bme_ids.h"
#include "bt_audio.h"
#include "can_bus.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_rom_sys.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hfp.h"
#include "monitor.h"
#include "pbap.h"
#include "pins.h"
#include "settings.h"
#include "slcan.h"
#include "ui.h"
#include "wm8960.h"

#define CONSOLE_LINE_MAX 128

// ---------------------------------------------------------------- utilità

static void restart_can(void)
{
    settings_t *c = settings();
    can_bus_start(c->bus, c->bitrate, c->listen_only);
}

static bool parse_bitrate(const char *s, uint32_t *out)
{
    char *end;
    double v = strtod(s, &end);
    if (end == s || v <= 0) {
        return false;
    }
    if (*end == 'k' || *end == 'K') {
        v *= 1000;
    } else if (*end == 'm' || *end == 'M') {
        v *= 1000000;
    }
    uint32_t r = (uint32_t)(v + 0.5);
    if (r == 83300 || r == 83330) r = 83333;
    if (r == 33300 || r == 33330) r = 33333;
    *out = r;
    return can_bus_bitrate_supported(r);
}

static bool parse_hex_u32(const char *s, uint32_t *out)
{
    if (!s || !*s) {
        return false;
    }
    char *end;
    unsigned long v = strtoul(s, &end, 16);
    if (*end) {
        return false;
    }
    *out = v;
    return true;
}

static const char *state_name(twai_state_t st)
{
    switch (st) {
    case TWAI_STATE_RUNNING:    return "running";
    case TWAI_STATE_BUS_OFF:    return "BUS-OFF";
    case TWAI_STATE_RECOVERING: return "recovering";
    default:                    return "fermo";
    }
}

static const char *log_name(uint8_t m)
{
    return m == LOG_ALL ? "all" : m == LOG_CHANGES ? "changes" : "off";
}

// ---------------------------------------------------------------- comandi

static void cmd_help(void)
{
    ui_printf(
        "# --- comandi (le impostazioni si salvano da sole) ---\n"
        "#  status                 stato bus, contatori, impostazioni\n"
        "#  bus b|c                B-CAN carrozzeria (TJA1055) / C-CAN motore (SN65HVD230)\n"
        "#  bitrate 50k|125k|500k  33.3k 50k 83.3k 100k 125k 250k 500k 800k 1M\n"
        "#  auto [ms]              trova il bitrate (solo ascolto, default 700 ms per prova)\n"
        "#  start | stop           avvia/ferma il CAN\n"
        "#  sleep                  TJA1055 in sleep: INH si apre e il buck si spegne (start lo risveglia)\n"
        "#  sleep auto <sec>|off   auto-sleep dopo <sec> di bus fermo (0/off = spento, default off)\n"
        "#  listen                 solo ascolto (default, non trasmette niente)\n"
        "#  normal                 modo normale: manda ACK e permette 'send'\n"
        "#  log all|changes|off    tutti i frame / solo se i dati cambiano / nessuno\n"
        "#  filter <id> [mask]     log solo di questi ID (hex), 'filter off' per togliere\n"
        "#  ids [clear|json]       tabella degli ID visti (conteggio, periodo, byte che cambiano)\n"
        "#  mark [testo]           riga di riferimento nel log (\"premuto MEDIA\")\n"
        "#  send <id> <dati hex>   es. send 0A394021 0011223344 (solo modo normal)\n"
        "#  pins                   livelli di RXD/ERR_N campionati per 100 ms\n"
        "#  selftest [n]           prova del transceiver senza bus (TRASMETTE: solo al banco, cavo staccato)\n"
        "#  bt                     stato Bluetooth e brano\n"
        "#  bt play|pause|stop|next|prev|volup|voldown|ff|rew\n"
        "#  bt hold ff|rew | bt release ff|rew   avanti/indietro veloce tenendo premuto\n"
        "#  bt vol <0-127>         volume assoluto AVRCP (lo vede anche il telefono)\n"
        "#  bt disconnect|connect  stacca il telefono / richiama l'ultimo\n"
        "#  bt discover on|off     visibile per l'accoppiamento (3 minuti; all'accensione da solo)\n"
        "#  bt pin [auto|manual|ok|no]  codice sul quadro: conferma sul telefono o anche con OK\n"
        "#  bt pin off|on          accoppiamento senza codice (Just Works) / col codice\n"
        "#  bt pb [numero]         rubrica del telefono: stato / cerca il nome di un numero\n"
        "#  bt phones              telefoni salvati (max 5, al sesto si toglie il meno recente)\n"
        "#  bt swvol on|off        applica il volume ai campioni (di solito lo fa la radio)\n"
        "#  bt forget|quiet|verbose\n"
        "#  call                   vivavoce: stato della chiamata (HFP)\n"
        "#  call answer|hangup     risponde / rifiuta o chiude\n"
        "#  call dial <numero> | call redial | call siri on|off\n"
        "#  call audio car|phone   audio della chiamata sull'auto o sul telefono\n"
        "#  call mic <boost> <pga> | call vol <0-15>   microfono in chiamata / volume verso il telefono\n"
        "#  call aec on|off | call aec taps|delay|mu|thr <valore>   cancellazione dell'eco (dalla prossima chiamata)\n"
        "#  call es on|off | call es <att dB> [hang ms] [soglia] [dt]   soppressore del residuo: mic attenuato mentre parla chi chiama\n"
        "#  audio                  buffer, picchi, tono\n"
        "#  audio tone <Hz> [dBFS] [l|r|lr] | audio tone off   tono di prova al posto della musica\n"
        "#  audio mute on|off      silenzio verso il DAC\n"
        "#  codec                  stato del WM8960\n"
        "#  codec vol <dB>         uscita verso la radio, da -73 a +6 (0 = circa 1 Vrms)\n"
        "#  codec line on|off      accende/spegne l'uscita di linea\n"
        "#  codec spk on|off [dB]  cassa del banco\n"
        "#  codec boost <dc> <ac>  guadagno classe D, codici 0..5 (1,00..1,80x)\n"
        "#  codec dac <dB> | codec dacmute on|off   volume digitale del DAC (-127..0)\n"
        "#  codec mic on|off [boost] [pga]  microfono (boost 0/13/20/29, pga -17..30 dB)\n"
        "#  mic                    livello del microfono (ADCDAT) e registrazione\n"
        "#  mic rec [s] | mic play | mic stop   registra in RAM (~2,5 s a 8,8 kHz, oltre a 4,4 kHz) e riascolta (accende 'codec mic')\n"
        "#  codec reg <r> [val]    legge/scrive un registro (hex) | codec regs | codec reset\n"
        "#  api on [ms] | api off  righe @{json} per il cruscotto (host/) | api hello | api state\n"
        "#  slcan                  passa al protocollo slcan (per slcand); '!' + Invio per tornare\n"
        "#  slcan tx on|off        in slcan, permette di trasmettere (default off)\n"
        "#  emu                    stato dell'emulatore Blue&Me\n"
        "#  emu off|dry|on         spento / prova (stampa i frame, non trasmette) / trasmette (serve 'normal')\n"
        "#  emu log on|off         stampa i frame trasmessi\n"
        "#  emu text <testo>       testo sul quadro (max 16), 'emu menu <testo>' con le frecce, 'emu clear'\n"
        "#  emu title [art|]tit|off brano fisso al posto del Bluetooth; emu folder <testo>|album|blank|off\n"
        "#  emu ch <hex>|auto       canale audio forzato (81 telefono, 84 media)\n"
        "#  emu panel <sec>|once    brano sul quadro: ripetuto dopo <sec> s / una volta a brano\n"
        "#  autostart on|off       avvia il CAN all'accensione\n"
        "#  reboot\n");
}

static void emu_status(void);

static void cmd_status(void)
{
    can_stats_t st;
    can_bus_get_stats(&st);
    settings_t *c = settings();
    ui_printf("# bus impostato: %s %lu bit/s %s, log %s, autostart %s\n", can_bus_name(c->bus),
              (unsigned long)c->bitrate, c->listen_only ? "listen-only" : "NORMALE", log_name(c->log_mode),
              c->can_autostart ? "on" : "off");
    if (st.running) {
        ui_printf("# CAN %s: %s %lu bit/s, rx %lu, persi coda %lu fifo %lu, errori bus %lu, TEC %lu REC %lu, tx falliti %lu\n",
                  state_name(st.state), can_bus_name(st.bus), (unsigned long)st.bitrate, (unsigned long)st.rx_frames,
                  (unsigned long)st.rx_missed, (unsigned long)st.rx_overrun, (unsigned long)st.bus_errors,
                  (unsigned long)st.tec, (unsigned long)st.rec, (unsigned long)st.tx_failed);
    } else {
        ui_printf("# CAN fermo\n");
    }
    if (st.err_n >= 0) {
        ui_printf("# TJA1055 ERR_N = %d%s\n", st.err_n,
                  st.err_n == 0 && st.running && st.bus == BUS_B ? "  (guasto linea segnalato)" : "");
    }
    uint32_t fid, fmask;
    if (monitor_get_filter(&fid, &fmask)) {
        ui_printf("# filtro: id %08lX mask %08lX\n", (unsigned long)fid, (unsigned long)fmask);
    }
    ui_printf("# slcan tx %s, heap libero %lu\n", c->slcan_tx ? "on" : "off", (unsigned long)esp_get_free_heap_size());
    if (c->sleep_auto_s) {
        ui_printf("# auto-sleep: dopo %u s di bus fermo\n", c->sleep_auto_s);
    }
    emu_status();
}

static void cmd_auto(const char *arg)
{
    uint32_t ms = arg ? (uint32_t)atoi(arg) : 700;
    if (ms < 100) ms = 100;
    if (ms > 5000) ms = 5000;
    settings_t *c = settings();
    ui_printf("# autobaud su %s, %lu ms per bitrate, solo ascolto...\n", can_bus_name(c->bus), (unsigned long)ms);
    can_probe_t probes[16];
    size_t n = 0;
    uint32_t best = can_bus_autobaud(c->bus, ms, probes, 16, &n);
    for (size_t i = 0; i < n; i++) {
        ui_printf("#  %7lu bit/s: %5lu frame, %5lu errori\n", (unsigned long)probes[i].bitrate,
                  (unsigned long)probes[i].frames, (unsigned long)probes[i].errors);
    }
    if (best) {
        ui_printf("# bitrate trovato: %lu bit/s (salvato)\n", (unsigned long)best);
        c->bitrate = best;
        settings_save();
    } else {
        ui_printf("# nessun traffico valido: quadro acceso? fili H/L invertiti? transceiver giusto per il bus?\n");
    }
    restart_can();
}

// Campiona i pin di ingresso del transceiver per 100 ms: % di tempo a 1 e numero di fronti
static void cmd_pins(void)
{
    const int pins[] = {PIN_BCAN_RX, PIN_BCAN_ERR, PIN_CCAN_RX};
    const char *names[] = {"B-CAN RXD", "B-CAN ERR_N", "C-CAN RXD"};
    for (int i = 0; i < 3; i++) {
        if (pins[i] < 0) continue;
        gpio_input_enable(pins[i]);
        int high = 0, edges = 0, last = gpio_get_level(pins[i]);
        for (int k = 0; k < 2000; k++) {
            int v = gpio_get_level(pins[i]);
            high += v;
            edges += v != last;
            last = v;
            esp_rom_delay_us(50);
        }
        ui_printf("#  %-12s GPIO%-2d: a 1 per il %3d%% del tempo, %d fronti in 100 ms\n", names[i], pins[i],
                  high / 20, edges);
    }
    can_stats_t st;
    can_bus_get_stats(&st);
    ui_printf("#  TJA1055 %s (STB=GPIO%d EN=GPIO%d)\n", st.tja_active ? "comandato in modo normale" : "in standby",
              PIN_BCAN_STB, PIN_BCAN_EN);
}

// Livello di tutti i GPIO della DevKit (solo lettura: si abilita l'ingresso, le uscite restano tali)
static void cmd_pinscan(void)
{
    static const int gpios[] = {0, 2, 4, 5, 12, 13, 14, 15, 16, 17, 18, 19, 21, 22, 23, 25, 26, 27, 32, 33, 34, 35, 36, 39};
    ui_printf("#  GPIO: %% a 1 in 50 ms (fronti)\n#  ");
    for (size_t i = 0; i < sizeof(gpios) / sizeof(gpios[0]); i++) {
        gpio_input_enable(gpios[i]);
        int high = 0, edges = 0, last = gpio_get_level(gpios[i]);
        for (int k = 0; k < 500; k++) {
            int v = gpio_get_level(gpios[i]);
            high += v;
            edges += v != last;
            last = v;
            esp_rom_delay_us(100);
        }
        ui_printf("%d:%d%%(%d)  ", gpios[i], high / 5, edges);
        if (i % 8 == 7) {
            ui_printf("\n#  ");
        }
    }
    ui_printf("\n");
}

static void cmd_selftest(const char *arg)
{
    settings_t *c = settings();
    int n = arg ? atoi(arg) : 20;
    if (n < 1) n = 1;
    if (n > 200) n = 200;
    ui_printf("# self-test %s %lu bit/s, %d frame: il transceiver TRASMETTE (solo al banco, cavo staccato dall'auto)\n",
              can_bus_name(c->bus), (unsigned long)c->bitrate, n);
    can_selftest_t r;
    esp_err_t err = can_bus_selftest(c->bus, c->bitrate, n, &r);
    if (err != ESP_OK) {
        ui_printf("# self-test non avviato: %s\n", esp_err_to_name(err));
    } else {
        ui_printf("#  a riposo: RXD=%d (atteso 1), ERR_N=%d\n", r.rxd_idle, r.err_n_idle);
        ui_printf("#  inviati %d, trasmessi %d, tornati giusti %d, tornati diversi %d, errori di bus %lu, TEC %lu\n",
                  r.sent, r.tx_ok, r.rx_ok, r.rx_bad, (unsigned long)r.bus_errors, (unsigned long)r.tec);
        if (r.rx_ok == r.sent && r.bus_errors == 0) {
            ui_printf("# SELFTEST OK: TXD -> transceiver -> RXD funziona\n");
        } else if (r.rx_ok == 0 && r.bus_errors > 0) {
            ui_printf("# SELFTEST FALLITO: i frame non tornano (transceiver non alimentato? EN/STB? TXD/RXD scambiati?)\n");
        } else {
            ui_printf("# SELFTEST PARZIALE: controlla saldature e alimentazione (5 V su VCC, BAT)\n");
        }
    }
    restart_can();
}

static void cmd_send(char *id_s, char *data_s)
{
    uint32_t id;
    if (!parse_hex_u32(id_s, &id) || id > 0x1FFFFFFF) {
        ui_printf("# ID non valido\n");
        return;
    }
    twai_message_t m = {0};
    m.identifier = id;
    m.extd = strlen(id_s) > 3 || id > 0x7FF;
    size_t len = data_s ? strlen(data_s) : 0;
    if (len % 2 || len > 16) {
        ui_printf("# dati: da 0 a 8 byte in hex, senza spazi\n");
        return;
    }
    for (size_t i = 0; i < len / 2; i++) {
        char b[3] = {data_s[i * 2], data_s[i * 2 + 1], 0};
        uint32_t v;
        if (!parse_hex_u32(b, &v)) {
            ui_printf("# dati non validi\n");
            return;
        }
        m.data[i] = v;
    }
    m.data_length_code = len / 2;
    esp_err_t err = can_bus_send(&m);
    if (err == ESP_ERR_NOT_ALLOWED) {
        ui_printf("# in listen-only non si trasmette: prima 'normal'\n");
    } else if (err != ESP_OK) {
        ui_printf("# invio fallito: %s\n", esp_err_to_name(err));
    } else {
        ui_printf("# inviato\n");
    }
}

static bool on_arg(const char *a)
{
    return a && (!strcmp(a, "on") || !strcmp(a, "1"));
}

static bt_cmd_t seek_cmd(const char *a)
{
    return a && !strcmp(a, "rew") ? BT_CMD_REWIND : BT_CMD_FFWD;
}

static void cmd_bt(int argc, char **argv)
{
    const char *arg = argc > 1 ? argv[1] : NULL;
    if (!arg) {
        bt_track_t t;
        bt_audio_get(&t);
        if (!t.connected) {
            ui_printf("[bt] nessun telefono collegato%s, %d accoppiati\n", t.discoverable ? " (visibile)" : "", t.bonded);
            return;
        }
        ui_printf("[bt] %s, audio %s, %lu Hz, volume %u/127%s\n", t.peer_name[0] ? t.peer_name : "telefono",
                  t.streaming ? "in corso" : "fermo", (unsigned long)t.sample_rate, t.volume,
                  t.vol_sync ? " (sincronizzato)" : "");
        ui_printf("[bt] %s - %s (%s)\n", t.artist, t.title, t.album);
        if (t.pos_ms != BT_POS_UNKNOWN && t.duration_ms != BT_POS_UNKNOWN) {
            ui_printf("[bt] %lu:%02lu / %lu:%02lu\n", (unsigned long)(t.pos_ms / 60000), (unsigned long)(t.pos_ms / 1000 % 60),
                      (unsigned long)(t.duration_ms / 60000), (unsigned long)(t.duration_ms / 1000 % 60));
        }
        return;
    }
    esp_err_t err = ESP_OK;
    if (!strcmp(arg, "play")) err = bt_audio_cmd(BT_CMD_PLAY);
    else if (!strcmp(arg, "pause")) err = bt_audio_cmd(BT_CMD_PAUSE);
    else if (!strcmp(arg, "toggle")) err = bt_audio_cmd(BT_CMD_PLAY_PAUSE);
    else if (!strcmp(arg, "stop")) err = bt_audio_cmd(BT_CMD_STOP);
    else if (!strcmp(arg, "next")) err = bt_audio_cmd(BT_CMD_NEXT);
    else if (!strcmp(arg, "prev")) err = bt_audio_cmd(BT_CMD_PREV);
    else if (!strcmp(arg, "volup")) err = bt_audio_cmd(BT_CMD_VOL_UP);
    else if (!strcmp(arg, "voldown")) err = bt_audio_cmd(BT_CMD_VOL_DOWN);
    else if (!strcmp(arg, "ff")) err = bt_audio_cmd(BT_CMD_FFWD);
    else if (!strcmp(arg, "rew")) err = bt_audio_cmd(BT_CMD_REWIND);
    else if (!strcmp(arg, "hold") && argc >= 3) err = bt_audio_hold(seek_cmd(argv[2]), true);
    else if (!strcmp(arg, "release") && argc >= 3) err = bt_audio_hold(seek_cmd(argv[2]), false);
    else if (!strcmp(arg, "vol") && argc >= 3) bt_audio_set_volume((uint8_t)atoi(argv[2]));
    else if (!strcmp(arg, "disconnect")) err = bt_audio_disconnect();
    else if (!strcmp(arg, "connect")) {
        err = bt_audio_connect_last();
        if (err == ESP_ERR_NOT_FOUND) {
            ui_printf("[bt] nessun telefono salvato\n");
            return;
        }
    }
    else if (!strcmp(arg, "discover") && argc >= 3) bt_audio_set_discoverable(on_arg(argv[2]));
    else if (!strcmp(arg, "swvol") && argc >= 3) audio_out_set_apply_volume(on_arg(argv[2]));
    else if (!strcmp(arg, "pb")) {
        if (argc >= 3) {
            pbap_lookup(argv[2]);
        }
        ui_printf("[pbap] rubrica %s\n", pbap_connected() ? "collegata" : "non collegata");
        return;
    }
    else if (!strcmp(arg, "forget")) { bt_audio_forget_all(); ui_printf("[bt] accoppiamenti cancellati\n"); }
    else if (!strcmp(arg, "pin")) {
        const char *a = argc >= 3 ? argv[2] : "";
        if (!strcmp(a, "ok") || !strcmp(a, "no")) {
            err = bt_audio_pair_reply(!strcmp(a, "ok"));
            if (err == ESP_ERR_INVALID_STATE) {
                ui_printf("[bt] nessun codice da confermare\n");
                return;
            }
        } else if (!strcmp(a, "auto") || !strcmp(a, "manual")) {
            bt_audio_set_pair_manual(!strcmp(a, "manual"));
        } else if (!strcmp(a, "on") || !strcmp(a, "off")) {
            bt_audio_set_pin(!strcmp(a, "on"));
        }
        bt_track_t t;
        bt_audio_get(&t);
        if (!bt_audio_get_pin()) {
            ui_printf("[bt] accoppiamento senza codice (bt pin on per riattivarlo)\n");
            return;
        }
        ui_printf("[bt] conferma %s", bt_audio_get_pair_manual() ? "manuale (OK al volante o bt pin ok)" : "automatica (sul telefono)");
        if (t.pair_pin >= 0) {
            ui_printf(", codice %06ld%s", (long)t.pair_pin, t.pair_wait ? " in attesa" : "");
        }
        ui_printf("\n");
        return;
    }
    else if (!strcmp(arg, "phones")) {
        uint8_t ph[BT_MAX_PHONES][6];
        int n = bt_audio_phones(ph, BT_MAX_PHONES);
        bt_track_t t;
        bt_audio_get(&t);
        ui_printf("[bt] %d accoppiati (max %d), dal più recente:\n", t.bonded, BT_MAX_PHONES);
        for (int i = 0; i < n; i++) {
            ui_printf("[bt]  %d. %02X:%02X:%02X:%02X:%02X:%02X%s\n", i + 1, ph[i][0], ph[i][1], ph[i][2], ph[i][3],
                      ph[i][4], ph[i][5], t.connected && !memcmp(ph[i], t.peer_mac, 6) ? "  (collegato)" : "");
        }
        return;
    }
    else if (!strcmp(arg, "quiet")) bt_audio_set_verbose(false);
    else if (!strcmp(arg, "verbose")) bt_audio_set_verbose(true);
    else { ui_printf("# bt play|pause|stop|next|prev|volup|voldown|ff|rew|hold|release|vol|disconnect|connect|discover|pin|phones|swvol|forget\n"); return; }
    if (err != ESP_OK) {
        ui_printf("[bt] comando non inviato: %s\n", err == ESP_ERR_INVALID_STATE ? "telefono non collegato" : esp_err_to_name(err));
    }
}

static void cmd_audio(int argc, char **argv)
{
    if (argc >= 3 && !strcmp(argv[1], "tone")) {
        if (!strcmp(argv[2], "off") || atoi(argv[2]) <= 0) {
            audio_out_set_tone(0, -12, 3);
        } else {
            int db = argc >= 4 ? atoi(argv[3]) : -12;
            uint8_t ch = 3;
            if (argc >= 5) {
                ch = !strcmp(argv[4], "l") ? 1 : !strcmp(argv[4], "r") ? 2 : 3;
            }
            audio_out_set_tone((uint32_t)atoi(argv[2]), db, ch);
        }
    } else if (argc >= 3 && !strcmp(argv[1], "mute")) {
        audio_out_set_mute(on_arg(argv[2]));
    } else if (argc > 1) {
        ui_printf("# audio | audio tone <Hz> [dBFS] [l|r|lr] | audio tone off | audio mute on|off\n");
        return;
    }
    audio_out_stats_t st;
    audio_out_get_stats(&st);
    uint16_t pl, pr;
    audio_out_take_peaks(&pl, &pr);
    uint32_t hz;
    int db;
    uint8_t ch;
    audio_out_get_tone(&hz, &db, &ch);
    ui_printf("# audio: %lu Hz, %s, buffer %lu/%lu, ricevuti %lu byte, persi %lu, vuoti %lu, picchi L %u R %u%s\n",
              (unsigned long)audio_out_get_rate(), st.playing ? "musica" : hz ? "tono" : "silenzio",
              (unsigned long)st.buffered, (unsigned long)st.buffer_size, (unsigned long)st.pushed_bytes,
              (unsigned long)st.overruns, (unsigned long)st.underruns, pl, pr, audio_out_get_mute() ? ", MUTO" : "");
    if (hz) {
        ui_printf("# tono %lu Hz %d dBFS su %s\n", (unsigned long)hz, db, ch == 1 ? "sinistro" : ch == 2 ? "destro" : "entrambi");
    }
}

static void call_status(void)
{
    static const char *const calls[] = {"nessuna", "in arrivo", "composta", "squilla dall'altra parte", "in corso"};
    static const char *const scos[] = {"sul telefono", "sull'auto (CVSD 8 kHz)", "sull'auto (mSBC 16 kHz)"};
    hfp_state_t h;
    hfp_get(&h);
    if (!h.connected) {
        ui_printf("[call] vivavoce non collegato (il telefono deve accettare anche le chiamate)\n");
        return;
    }
    ui_printf("[call] chiamata %s%s%s%s%s, audio %s\n", calls[h.call < 5 ? h.call : 0], h.number[0] ? " " : "", h.number,
              h.held ? ", una in attesa" : "", h.waiting ? ", seconda in arrivo" : "", scos[h.sco < 3 ? h.sco : 0]);
    ui_printf("[call] segnale %d/5, batteria %d/5, volume %d/15, suoneria %s, assistente %s\n", h.signal, h.battery,
              h.spk_vol, h.inband ? "dal telefono" : "nostra", h.vr ? "attivo" : "spento");
    ui_printf("[call] microfono boost %d pga %d dB; ricevuti %lu byte, mandati %lu, mic vuoto %lu, scartati %lu\n",
              h.mic_boost, h.mic_pga, (unsigned long)h.rx_bytes, (unsigned long)h.tx_bytes, (unsigned long)h.mic_short,
              (unsigned long)h.mic_drop);
    hfp_es_t es;
    uint32_t act;
    hfp_es_get(&es, &act);
    ui_printf("[call] soppressore %s: -%d dB (-%d dB con l'antieco agganciato), hang %d ms, soglia %d, doppio parlato %d; "
              "pacchetti attenuati %lu\n",
              es.on ? "acceso" : "spento", es.att_db, es.att_aec_db, es.hang_ms, es.thr, es.dt, (unsigned long)act);
    audio_aec_state_t ae;
    audio_aec_get(&ae);
    ui_printf("[call] antieco %s%s: filtro %d ms, ritardo cercato fino a %d ms, mu %.2f, soglia %d; "
              "heap libero %lu (minimo %lu)\n",
              ae.on ? "acceso" : "spento", ae.nomem ? " (RAM insufficiente in questa chiamata)" : "", ae.cfg.taps_ms,
              ae.cfg.max_delay_ms, (double)ae.cfg.mu, ae.cfg.far_thr, (unsigned long)esp_get_free_heap_size(),
              (unsigned long)esp_get_minimum_free_heap_size());
    if (h.sco) {
        ui_printf("[call] livelli dall'ultima lettura: microfono picco %u, casse picco %u; microfono saturato %lu campioni\n",
                  ae.mic_peak, ae.ref_peak, (unsigned long)ae.mic_clip);
    }
    if (ae.active) {
        ui_printf("[call] antieco: %s, ritardo %d campioni, eco -%.1f dB, picco %.1f, %s, relock %lu, reset %lu, ripristini %lu, "
                  "fermo per saturazione %lu ms; "
                  "calcolo %lu us medi / %lu max su blocchi da %lu us\n",
                  !ae.stats.synced ? "allineamento" : ae.stats.locked ? "agganciato" : "cerca il ritardo", ae.stats.delay,
                  (double)ae.stats.erle_db, (double)ae.stats.peak_ratio, ae.stats.dt ? "parlano tutti e due" : "-",
                  (unsigned long)ae.stats.relocks, (unsigned long)ae.stats.resets, (unsigned long)ae.stats.restores,
                  (unsigned long)(ae.stats.clip_n / (ae.cfg_rate_khz ? ae.cfg_rate_khz : 1)), (unsigned long)ae.us_avg,
                  (unsigned long)ae.us_max, (unsigned long)ae.block_us);
    }
}

static void cmd_call(int argc, char **argv)
{
    const char *a = argc > 1 ? argv[1] : "";
    esp_err_t err = ESP_OK;
    if (!a[0]) {
        call_status();
        return;
    }
    if (!strcmp(a, "answer")) err = hfp_answer();
    else if (!strcmp(a, "hangup")) err = hfp_hangup();
    else if (!strcmp(a, "dial") && argc >= 3) err = hfp_dial(argv[2]);
    else if (!strcmp(a, "redial")) err = hfp_dial(NULL);
    else if (!strcmp(a, "siri") && argc >= 3) err = hfp_voice(on_arg(argv[2]));
    else if (!strcmp(a, "audio") && argc >= 3) err = hfp_audio(!strcmp(argv[2], "car") || on_arg(argv[2]));
    else if (!strcmp(a, "mic") && argc >= 4) hfp_set_mic_gain(atoi(argv[2]), atoi(argv[3]));
    else if (!strcmp(a, "vol") && argc >= 3) err = hfp_set_volume(atoi(argv[2]));
    else if (!strcmp(a, "aec") && argc >= 3) {
        audio_aec_state_t ae;
        audio_aec_get(&ae);
        aec_cfg_t cfg = ae.cfg;
        const char *k = argv[2];
        if (!strcmp(k, "on") || !strcmp(k, "off")) {
            audio_aec_set(!strcmp(k, "on"));
        } else if (argc >= 4 && !strcmp(k, "taps")) {
            cfg.taps_ms = atoi(argv[3]);
        } else if (argc >= 4 && !strcmp(k, "delay")) {
            cfg.max_delay_ms = atoi(argv[3]);
        } else if (argc >= 4 && !strcmp(k, "mu")) {
            cfg.mu = strtof(argv[3], NULL);
        } else if (argc >= 4 && !strcmp(k, "thr")) {
            cfg.far_thr = atoi(argv[3]);
        } else {
            ui_printf("# call aec on|off | call aec taps <ms> | delay <ms> | mu <0-1> | thr <livello>  (dalla prossima chiamata)\n");
            return;
        }
        if (cfg.taps_ms < 2) cfg.taps_ms = 2;
        if (cfg.taps_ms > 64) cfg.taps_ms = 64;
        if (cfg.max_delay_ms < 0) cfg.max_delay_ms = 0;
        if (cfg.max_delay_ms > 200) cfg.max_delay_ms = 200;
        if (!(cfg.mu > 0.0f && cfg.mu <= 1.0f)) cfg.mu = 0.3f;
        audio_aec_config(&cfg);
        call_status();
        return;
    }
    else if (!strcmp(a, "es") && argc >= 3) {
        hfp_es_t es;
        hfp_es_get(&es, NULL);
        if (!strcmp(argv[2], "off")) {
            es.on = false;
        } else {
            es.on = true;
            if (strcmp(argv[2], "on")) {
                es.att_db = atoi(argv[2]);
                if (argc >= 4) es.hang_ms = atoi(argv[3]);
                if (argc >= 5) es.thr = atoi(argv[4]);
                if (argc >= 6) es.dt = atoi(argv[5]);
            }
        }
        hfp_es_set(&es);
        call_status();
        return;
    }
    else {
        ui_printf("# call | call answer|hangup|redial | call dial <n> | call siri on|off | call audio car|phone | "
                  "call mic <boost> <pga> | call vol <0-15> | call es on|off | call es <att dB> [hang ms] [soglia] [dt]\n");
        return;
    }
    if (err != ESP_OK) {
        ui_printf("[call] comando non inviato: %s\n", err == ESP_ERR_INVALID_STATE ? "vivavoce non collegato" : esp_err_to_name(err));
        return;
    }
    if (!strcmp(a, "mic")) {
        call_status();
    }
}

static void cmd_mic(int argc, char **argv)
{
    esp_err_t err = ESP_OK;
    if (argc >= 2 && !strcmp(argv[1], "rec")) {
        wm8960_state_t cd;
        wm8960_get_state(&cd);
        if (cd.present && !cd.mic) {
            wm8960_set_mic(true, 20, 0);
            ui_printf("# microfono acceso (boost 20, pga 0 dB)\n");
        }
        float s = argc >= 3 ? strtof(argv[2], NULL) : 3.0f;
        err = audio_in_record((uint32_t)(s * 1000));
        if (err == ESP_OK) {
            audio_in_state_t st;
            audio_in_get(&st);
            ui_printf("# registro %.1f s a %lu Hz: parla adesso\n", (double)st.cap / st.rate, (unsigned long)st.rate);
            return;
        }
    } else if (argc >= 2 && !strcmp(argv[1], "play")) {
        err = audio_in_play();
    } else if (argc >= 2 && !strcmp(argv[1], "stop")) {
        audio_in_stop();
    } else if (argc > 1) {
        ui_printf("# mic | mic rec [s] | mic play | mic stop\n");
        return;
    }
    if (err != ESP_OK) {
        ui_printf("# mic: %s\n", err == ESP_ERR_NO_MEM        ? "RAM insufficiente"
                                  : strcmp(argv[1], "rec") == 0 ? "c'è una chiamata"
                                                                : "niente di registrato (dopo il riascolto il buffer si libera)");
        return;
    }
    audio_in_state_t st;
    audio_in_get(&st);
    uint16_t pk = audio_in_take_peak();
    ui_printf("# mic: picco %u (%.1f dBFS)%s%s, registrati %.2f/%.2f s, picco registrazione %u, guadagno x%.2f\n", pk,
              pk ? 20.0 * log10(pk / 32767.0) : -99.0, st.recording ? ", REGISTRA" : "",
              st.playing ? ", RIPRODUCE" : "", st.rate ? (double)st.len / st.rate : 0.0,
              st.rate ? (double)st.cap / st.rate : 0.0, st.rec_peak, st.gain_x100 / 100.0);
}

void codec_apply_settings(void)
{
    settings_t *c = settings();
    wm8960_set_line_volume(c->line_db);
    wm8960_set_line_enable(c->line_on);
    wm8960_set_speaker_boost(c->spk_dc, c->spk_ac);
    wm8960_set_speaker(c->spk_on, c->spk_db);
    wm8960_set_dac(c->dac_db, false);
}

static void cmd_codec(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "reset")) {
        esp_err_t err = wm8960_reinit();
        if (err == ESP_OK) {
            codec_apply_settings();
        }
        ui_printf("# WM8960 reinizializzato: %s\n", esp_err_to_name(err));
        return;
    }
    if (!wm8960_present()) {
        ui_printf("# WM8960 non trovato su I2C (SDA=%d SCL=%d)\n", PIN_I2C_SDA, PIN_I2C_SCL);
        return;
    }
    settings_t *c = settings();
    esp_err_t err = ESP_OK;
    bool save = false;
    if (argc >= 3 && !strcmp(argv[1], "vol")) {
        c->line_db = (int8_t)atoi(argv[2]);
        err = wm8960_set_line_volume(c->line_db);
        save = true;
    } else if (argc >= 3 && !strcmp(argv[1], "line")) {
        c->line_on = on_arg(argv[2]);
        err = wm8960_set_line_enable(c->line_on);
        save = true;
    } else if (argc >= 3 && !strcmp(argv[1], "spk")) {
        c->spk_on = on_arg(argv[2]);
        if (argc >= 4) {
            c->spk_db = (int8_t)atoi(argv[3]);
        }
        err = wm8960_set_speaker(c->spk_on, c->spk_db);
        save = true;
    } else if (argc >= 4 && !strcmp(argv[1], "boost")) {
        c->spk_dc = (uint8_t)atoi(argv[2]);
        c->spk_ac = (uint8_t)atoi(argv[3]);
        err = wm8960_set_speaker_boost(c->spk_dc, c->spk_ac);
        save = true;
    } else if (argc >= 3 && !strcmp(argv[1], "dac")) {
        wm8960_state_t st;
        wm8960_get_state(&st);
        c->dac_db = (int8_t)atoi(argv[2]);
        err = wm8960_set_dac(c->dac_db, st.dac_mute);
        save = true;
    } else if (argc >= 3 && !strcmp(argv[1], "dacmute")) {
        wm8960_state_t st;
        wm8960_get_state(&st);
        err = wm8960_set_dac(st.dac_db, on_arg(argv[2]));
    } else if (argc >= 3 && !strcmp(argv[1], "mic")) {
        err = wm8960_set_mic(on_arg(argv[2]), argc >= 4 ? atoi(argv[3]) : 20, argc >= 5 ? atoi(argv[4]) : 0);
    } else if (argc >= 3 && !strcmp(argv[1], "reg")) {
        uint32_t r, v;
        if (!parse_hex_u32(argv[2], &r) || r >= WM8960_NREGS) {
            ui_printf("# registro da 00 a %02X\n", WM8960_NREGS - 1);
            return;
        }
        if (argc >= 4) {
            if (!parse_hex_u32(argv[3], &v) || v > 0x1FF) {
                ui_printf("# valore a 9 bit, da 000 a 1FF\n");
                return;
            }
            err = wm8960_reg_write((uint8_t)r, (uint16_t)v);
        }
        ui_printf("# R%u (0x%02lX) = 0x%03X%s\n", (unsigned)r, (unsigned long)r, wm8960_reg_get((uint8_t)r),
                  err == ESP_OK ? "" : "  (scrittura fallita)");
        if (api_active()) {
            api_send_regs();
        }
        return;
    } else if (argc >= 2 && !strcmp(argv[1], "regs")) {
        if (api_active()) {
            api_send_regs();
            return;
        }
        for (int r = 0; r < WM8960_NREGS; r += 8) {
            ui_printf("# %02X:", r);
            for (int i = r; i < r + 8 && i < WM8960_NREGS; i++) {
                ui_printf(" %03X", wm8960_reg_get((uint8_t)i));
            }
            ui_printf("\n");
        }
        return;
    } else if (argc > 1) {
        ui_printf("# codec | vol <dB> | line on|off | spk on|off [dB] | boost <dc> <ac> | dac <dB> | dacmute on|off |"
                  " mic on|off [boost] [pga] | reg <r> [val] | regs | reset\n");
        return;
    }
    if (save) {
        settings_save();
    }
    if (err != ESP_OK) {
        ui_printf("# errore I2C: %s\n", esp_err_to_name(err));
    }
    wm8960_state_t st;
    wm8960_get_state(&st);
    ui_printf("# WM8960: %lu Hz, linea %s %d dB, cassa %s (%d dB, boost dc %d ac %d), DAC %d dB%s, microfono %s (boost %d, pga %d dB)\n",
              (unsigned long)st.rate, st.line_on ? "on" : "off", st.line_db, st.speaker ? "on" : "off", st.speaker_db,
              st.spk_dc, st.spk_ac, st.dac_db, st.dac_mute ? " MUTO" : "", st.mic ? "on" : "off", st.mic_boost_db,
              st.mic_pga_db);
}

static void cmd_api(int argc, char **argv)
{
    const char *a = argc > 1 ? argv[1] : "";
    if (!strcmp(a, "on")) {
        api_set(true, argc > 2 ? (uint32_t)atoi(argv[2]) : 0);
        api_send_hello();
        api_send_state();
    } else if (!strcmp(a, "off")) {
        api_set(false, 0);
    } else if (!strcmp(a, "hello")) {
        api_send_hello();
    } else if (!strcmp(a, "state")) {
        api_send_state();
    } else {
        ui_printf("# api on [ms] | api off | api hello | api state  (cruscotto: %s)\n", api_active() ? "on" : "off");
    }
}

static const char *emu_name(emu_mode_t m)
{
    return m == EMU_ON ? "on" : m == EMU_DRY ? "prova" : "off";
}

static void emu_status(void)
{
    bme_emu_stats_t st;
    bme_emu_get_stats(&st);
    ui_printf("# emulatore Blue&Me: %s%s, bus %s, log tx %s\n", emu_name(st.mode),
              st.mode == EMU_ON && !st.transmitting ? " (CAN in listen-only o fermo: NON trasmette)" : "",
              st.bus_awake ? "sveglio" : "addormentato", settings()->emu_log ? "on" : "off");
    if (st.mode == EMU_OFF) {
        return;
    }
    ui_printf("#  stato: richieste %lu, risposte %lu | PROXI: richieste %lu, risposte %lu, ", (unsigned long)st.status_req,
              (unsigned long)st.status_replies, (unsigned long)st.proxi_req, (unsigned long)st.proxi_replies);
    if (st.proxi_known) {
        ui_printf("dati %02X%02X%02X%02X%02X%02X\n", st.proxi[0], st.proxi[1], st.proxi[2], st.proxi[3], st.proxi[4],
                  st.proxi[5]);
    } else {
        ui_printf("dati non ancora visti\n");
    }
    ui_printf("#  tx ok %lu, falliti %lu | radio: %s | tasti %04X\n", (unsigned long)st.tx_ok, (unsigned long)st.tx_fail,
              st.radio_bm < 0 ? "sorgente mai vista" : st.radio_bm ? "sorgente Blue&Me" : "altra sorgente",
              st.last_buttons);
}

static void cmd_emu(int argc, char **argv)
{
    if (argc == 1) {
        emu_status();
        return;
    }
    const char *a = argv[1];
    if (!strcmp(a, "off")) {
        bme_emu_set_mode(EMU_OFF);
    } else if (!strcmp(a, "dry") || !strcmp(a, "prova")) {
        bme_emu_set_mode(EMU_DRY);
    } else if (!strcmp(a, "on")) {
        ui_printf("# ATTENZIONE: l'emulatore trasmette sul B-CAN come nodo %04X (ID in bme_ids.h)\n", BME_NODE_SELF);
        if (settings()->listen_only) {
            ui_printf("# il CAN è in listen-only: finché non dai 'normal' i frame vengono solo stampati\n");
        }
        bme_emu_set_mode(EMU_ON);
    } else if (!strcmp(a, "log") && argc == 3) {
        bme_emu_set_log(!strcmp(argv[2], "on"));
    } else if ((!strcmp(a, "text") || !strcmp(a, "menu")) && argc >= 3) {
        char text[64] = "";
        for (int i = 2; i < argc; i++) {
            if (i > 2) strlcat(text, " ", sizeof(text));
            strlcat(text, argv[i], sizeof(text));
        }
        if (settings()->emu_mode == EMU_OFF) {
            ui_printf("# emulatore spento: prima 'emu dry' o 'emu on'\n");
            return;
        }
        bme_emu_panel_text(text, a[0] == 'm');
        return;
    } else if (!strcmp(a, "ch") && argc == 3) {
        uint32_t v;
        if (!strcmp(argv[2], "auto")) {
            bme_emu_set_channel(-1);
            ui_printf("# canale audio: automatico\n");
        } else if (parse_hex_u32(argv[2], &v) && v <= 0xFF) {
            bme_emu_set_channel((int)v);
            ui_printf("# canale audio forzato: %02X (80 muto, 81 telefono, 82 voce, 83 navigatore, 84 media)\n", (unsigned)v);
        } else {
            ui_printf("# emu ch <hex>|auto\n");
        }
        return;
    } else if ((!strcmp(a, "title") || !strcmp(a, "folder")) && argc >= 3) {
        char text[96] = "";
        for (int i = 2; i < argc; i++) {
            if (i > 2) strlcat(text, " ", sizeof(text));
            strlcat(text, argv[i], sizeof(text));
        }
        if (a[0] == 'f') {
            bme_emu_set_folder(strcmp(text, "off") ? text : "");
            ui_printf("# cartella: %s\n", strcmp(text, "off") ? text : "(nessuna)");
        } else if (!strcmp(text, "off")) {
            bme_emu_set_title(NULL, NULL);
            ui_printf("# brano: dal Bluetooth\n");
        } else {
            char *sep = strchr(text, '|');  // "artista|titolo", altrimenti solo il titolo
            if (sep) *sep = 0;
            bme_emu_set_title(sep ? text : "", sep ? sep + 1 : text);
            ui_printf("# brano fisso: %s / %s\n", sep ? text : "", sep ? sep + 1 : text);
        }
        return;
    } else if (!strcmp(a, "clear")) {
        bme_emu_panel_clear();
        return;
    } else if (!strcmp(a, "raw") && argc >= 4) {
        // emu raw 2A CARTELLA|ARTISTA|TITOLO  (spazi nei campi: usare '_' -> ' ')
        char spec[128];
        strlcpy(spec, argv[3], sizeof(spec));
        for (char *c = spec; *c; c++) {
            if (*c == '_') {
                *c = ' ';
            }
        }
        if (!bme_emu_raw_text((uint8_t)strtoul(argv[2], NULL, 16), spec)) {
            ui_printf("# emu raw: testo troppo lungo\n");
        }
        return;
    } else if (!strcmp(a, "panel")) {
        if (argc >= 3) {
            bme_emu_set_panel_repeat(!strcmp(argv[2], "once") ? 0 : atoi(argv[2]));
        }
        int r = bme_emu_get_panel_repeat();
        if (r) {
            ui_printf("# brano sul quadro: un giro, poi di nuovo dopo %d s\n", r);
        } else {
            ui_printf("# brano sul quadro: un giro a ogni cambio di brano\n");
        }
        return;
    } else {
        ui_printf("# emu | emu off|dry|on | emu log on|off | emu text|menu <testo> | emu title [art|]tit|off | emu folder <testo>|off | emu clear\n");
        return;
    }
    emu_status();
}

static void enter_slcan(void);

static void exec_monitor(char *line)
{
    char *argv[8] = {0};
    int argc = 0;
    for (char *tok = strtok(line, " \t"); tok && argc < 8; tok = strtok(NULL, " \t")) {
        argv[argc++] = tok;
    }
    if (argc == 0) {
        return;
    }
    const char *cmd = argv[0];
    settings_t *c = settings();

    if (!strcmp(cmd, "help") || !strcmp(cmd, "h") || !strcmp(cmd, "?")) {
        cmd_help();
    } else if (!strcmp(cmd, "status") || !strcmp(cmd, "s")) {
        cmd_status();
    } else if (!strcmp(cmd, "bus") && argc == 2 && (argv[1][0] == 'b' || argv[1][0] == 'c')) {
        c->bus = argv[1][0] == 'b' ? BUS_B : BUS_C;
        if (c->bus == BUS_C && c->bitrate == 50000) {
            c->bitrate = 500000;
            ui_printf("# C-CAN: bitrate portato a 500k (cambialo con 'bitrate' se serve)\n");
        } else if (c->bus == BUS_B && c->bitrate == 500000) {
            c->bitrate = 50000;
            ui_printf("# B-CAN: bitrate portato a 50k (verificalo con 'auto')\n");
        }
        settings_save();
        monitor_clear_ids();
        restart_can();
    } else if (!strcmp(cmd, "bitrate") && argc == 2) {
        uint32_t r;
        if (!parse_bitrate(argv[1], &r)) {
            ui_printf("# bitrate non supportato\n");
            return;
        }
        c->bitrate = r;
        settings_save();
        restart_can();
    } else if (!strcmp(cmd, "auto")) {
        cmd_auto(argv[1]);
    } else if (!strcmp(cmd, "start")) {
        restart_can();
    } else if (!strcmp(cmd, "sleep")) {
        if (argc >= 2 && !strcmp(argv[1], "auto")) {
            if (argc >= 3 && !strcmp(argv[2], "off")) {
                c->sleep_auto_s = 0;
            } else if (argc >= 3) {
                int s = atoi(argv[2]);
                c->sleep_auto_s = (uint16_t)(s < 0 ? 0 : (s > 3600 ? 3600 : s));
            }
            settings_save();
            if (c->sleep_auto_s) {
                ui_printf("# auto-sleep: dopo %u s di bus fermo (mai in chiamata)\n", c->sleep_auto_s);
            } else {
                ui_printf("# auto-sleep disattivato\n");
            }
        } else {
            ui_printf("# TJA1055 in go-to-sleep: INH si apre, il buck si spegne\n");
            can_bus_sleep();
        }
    } else if (!strcmp(cmd, "stop")) {
        can_bus_stop();
        ui_printf("# CAN fermo\n");
    } else if (!strcmp(cmd, "listen")) {
        c->listen_only = true;
        settings_save();
        restart_can();
    } else if (!strcmp(cmd, "normal")) {
        ui_printf("# ATTENZIONE: in modo normale l'ESP32 partecipa al bus (ACK, error frame)\n");
        c->listen_only = false;
        settings_save();
        restart_can();
    } else if (!strcmp(cmd, "log") && argc == 2) {
        if (!strcmp(argv[1], "all")) c->log_mode = LOG_ALL;
        else if (!strcmp(argv[1], "changes")) c->log_mode = LOG_CHANGES;
        else if (!strcmp(argv[1], "off")) c->log_mode = LOG_OFF;
        else { ui_printf("# log all|changes|off\n"); return; }
        settings_save();
    } else if (!strcmp(cmd, "filter") && argc >= 2) {
        uint32_t id, mask = 0x1FFFFFFF;
        if (!strcmp(argv[1], "off")) {
            monitor_clear_filter();
        } else if (parse_hex_u32(argv[1], &id) && (argc < 3 || parse_hex_u32(argv[2], &mask))) {
            monitor_set_filter(id, mask);
        } else {
            ui_printf("# filter <id hex> [mask hex] | filter off   es. filter 0A390000 1FFF0000\n");
        }
    } else if (!strcmp(cmd, "ids")) {
        if (argc == 2 && !strcmp(argv[1], "json")) {
            api_send_ids();
        } else if (argc == 2 && !strcmp(argv[1], "clear")) {
            monitor_clear_ids();
        } else {
            monitor_print_ids();
        }
    } else if (!strcmp(cmd, "mark")) {
        // il testo è tutto quello che segue "mark"
        char text[96] = "";
        for (int i = 1; i < argc; i++) {
            strlcat(text, argv[i], sizeof(text));
            strlcat(text, " ", sizeof(text));
        }
        monitor_mark(text);
    } else if (!strcmp(cmd, "pinscan")) {
        cmd_pinscan();
    } else if (!strcmp(cmd, "pins")) {
        cmd_pins();
    } else if (!strcmp(cmd, "selftest")) {
        cmd_selftest(argv[1]);
    } else if (!strcmp(cmd, "send") && argc >= 2) {
        cmd_send(argv[1], argv[2]);
    } else if (!strcmp(cmd, "bt")) {
        cmd_bt(argc, argv);
    } else if (!strcmp(cmd, "audio")) {
        cmd_audio(argc, argv);
    } else if (!strcmp(argv[0], "call")) {
        cmd_call(argc, argv);
    } else if (!strcmp(argv[0], "mic")) {
        cmd_mic(argc, argv);
    } else if (!strcmp(cmd, "codec")) {
        cmd_codec(argc, argv);
    } else if (!strcmp(cmd, "api")) {
        cmd_api(argc, argv);
    } else if (!strcmp(cmd, "slcan")) {
        if (argc == 3 && !strcmp(argv[1], "tx")) {
            c->slcan_tx = !strcmp(argv[2], "on");
            settings_save();
            ui_printf("# slcan tx %s\n", c->slcan_tx ? "on" : "off");
        } else {
            enter_slcan();
        }
    } else if (!strcmp(cmd, "emu")) {
        cmd_emu(argc, argv);
    } else if (!strcmp(cmd, "autostart") && argc == 2) {
        c->can_autostart = !strcmp(argv[1], "on");
        settings_save();
    } else if (!strcmp(cmd, "reboot")) {
        esp_restart();
    } else {
        ui_printf("# comando sconosciuto, 'help' per l'elenco\n");
    }
}

// ---------------------------------------------------------------- modalità

static void enter_monitor(bool boot)
{
    settings()->console_mode = CONSOLE_MONITOR;
    if (!boot) {
        settings_save();
    }
    can_bus_stop();
    can_bus_set_rx_cb(monitor_on_frame);
    ui_set_quiet(false);
    ui_printf("\n# b&me ESP32 — sniffer CAN Panda 319. 'help' per i comandi.\n");
    ui_printf("# B-CAN TX=%d RX=%d EN=%d STB=%d ERR=%d | C-CAN TX=%d RX=%d\n", PIN_BCAN_TX, PIN_BCAN_RX, PIN_BCAN_EN,
              PIN_BCAN_STB, PIN_BCAN_ERR, PIN_CCAN_TX, PIN_CCAN_RX);
    ui_printf("# I2S BCK=%d WS=%d DOUT=%d DIN=%d | I2C SDA=%d SCL=%d | WM8960 %s\n", PIN_I2S_BCK, PIN_I2S_WS,
              PIN_I2S_DOUT, PIN_I2S_DIN, PIN_I2C_SDA, PIN_I2C_SCL, wm8960_present() ? "ok" : "assente");
    if (!boot || settings()->can_autostart) {
        restart_can();
    }
    cmd_status();
}

static void enter_slcan(void)
{
    ui_printf("# slcan: da ora la seriale parla slcan. Per tornare: '!' + Invio\n");
    vTaskDelay(pdMS_TO_TICKS(50));
    settings()->console_mode = CONSOLE_SLCAN;
    settings_save();
    can_bus_stop();
    slcan_init();
    can_bus_set_rx_cb(slcan_on_frame);
    ui_set_quiet(true);
    bt_audio_set_verbose(false);
}

// ---------------------------------------------------------------- task

static void console_task(void *arg)
{
    char line[CONSOLE_LINE_MAX];
    size_t len = 0;
    char last = 0;
    for (;;) {
        uint8_t buf[64];
        int n = uart_read_bytes(UART_NUM_0, buf, sizeof(buf), pdMS_TO_TICKS(20));
        for (int i = 0; i < n; i++) {
            char ch = (char)buf[i];
            bool slcan = settings()->console_mode == CONSOLE_SLCAN;
            if (ch == '\r' || ch == '\n') {
                bool crlf = last == '\r' && ch == '\n';
                last = ch;
                if (slcan) {
                    if (ch == '\n') {
                        continue;  // slcan usa solo \r
                    }
                    line[len] = 0;
                    len = 0;
                    if (!strcmp(line, "!")) {
                        enter_monitor(false);
                    } else {
                        slcan_handle_line(line);
                    }
                    continue;
                }
                if (crlf) {
                    continue;
                }
                line[len] = 0;
                len = 0;
                if (!api_active()) {
                    ui_printf("\n");
                }
                exec_monitor(line);
                continue;
            }
            last = ch;
            if (!slcan && (ch == 0x08 || ch == 0x7F)) {  // backspace
                if (len) {
                    len--;
                    if (!api_active()) {
                        ui_printf("\b \b");
                    }
                }
                continue;
            }
            if (len < CONSOLE_LINE_MAX - 1 && (slcan || isprint((unsigned char)ch))) {
                line[len++] = ch;
                if (!slcan && !api_active()) {
                    ui_raw(&ch, 1);  // eco (non col cruscotto: i comandi li mostra lui)
                }
            }
        }
    }
}

void console_start(void)
{
    if (settings()->console_mode == CONSOLE_SLCAN) {
        slcan_init();
        can_bus_set_rx_cb(slcan_on_frame);
        ui_set_quiet(true);
        bt_audio_set_verbose(false);
    } else {
        enter_monitor(true);
    }
    xTaskCreatePinnedToCore(console_task, "console", 6144, NULL, 5, NULL, 1);
}
