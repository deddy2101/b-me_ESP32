// Driver WM8960. Registri e bit verificati sulla libreria SparkFun_WM8960_Arduino_Library (MIT),
// che segue il datasheet Cirrus/Wolfson WM8960.
#include "wm8960.h"

#include <string.h>

#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "pins.h"

static const char *TAG = "wm8960";

#define WM8960_ADDR 0x1A
#define I2C_HZ      100000

// Registri
#define R_LINVOL      0x00
#define R_RINVOL      0x01
#define R_LOUT1       0x02
#define R_ROUT1       0x03
#define R_CLOCK1      0x04
#define R_DACCTL1     0x05
#define R_LDAC        0x0A
#define R_RDAC        0x0B
#define R_IFACE1      0x07
#define R_CLOCK2      0x08
#define R_IFACE2      0x09
#define R_RESET       0x0F
#define R_ADDCTL1     0x17
#define R_PWR1        0x19
#define R_PWR2        0x1A
#define R_ADCL_PATH   0x20
#define R_LOUTMIX     0x22
#define R_ROUTMIX     0x25
#define R_LOUT2       0x28
#define R_ROUT2       0x29
#define R_PWR3        0x2F
#define R_ADDCTL4     0x30
#define R_CLASSD1     0x31
#define R_CLASSD3     0x33
#define R_PLLN        0x34
#define R_PLLK1       0x35
#define R_PLLK2       0x36
#define R_PLLK3       0x37
#define NREGS         WM8960_NREGS

// Valori dopo il reset (datasheet; stessa tabella della libreria SparkFun)
static const uint16_t s_defaults[NREGS] = {
    0x0097, 0x0097, 0x0000, 0x0000, 0x0000, 0x0008, 0x0000, 0x000A, 0x01C0, 0x0000, 0x00FF, 0x00FF,
    0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x007B, 0x0100, 0x0032, 0x0000, 0x00C3, 0x00C3, 0x01C0,
    0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0100, 0x0100, 0x0050, 0x0000,
    0x0000, 0x0050, 0x0000, 0x0000, 0x0000, 0x0000, 0x0040, 0x0000, 0x0000, 0x0050, 0x0050, 0x0000,
    0x0002, 0x0037, 0x0000, 0x0080, 0x0008, 0x0031, 0x0026, 0x00E9,
};

static uint16_t s_reg[NREGS];
static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_dev;
static SemaphoreHandle_t s_lock;
static wm8960_state_t s_st;

// ---------------------------------------------------------------- accesso ai registri

static esp_err_t reg_write(uint8_t reg, uint16_t val)
{
    // 7 bit di indirizzo + 9 bit di dato
    uint8_t buf[2] = {(uint8_t)((reg << 1) | ((val >> 8) & 1)), (uint8_t)(val & 0xFF)};
    esp_err_t err = i2c_master_transmit(s_dev, buf, sizeof(buf), 50);
    // Bus disturbato (fili lunghi al banco): reset del bus (9 clock su SCL) e altri due tentativi
    for (int i = 0; i < 2 && err != ESP_OK; i++) {
        s_st.i2c_errors++;
        i2c_master_bus_reset(s_bus);
        vTaskDelay(pdMS_TO_TICKS(2));
        err = i2c_master_transmit(s_dev, buf, sizeof(buf), 50);
    }
    if (err == ESP_OK && reg < NREGS) {
        s_reg[reg] = val & 0x1FF;
    } else if (err != ESP_OK) {
        s_st.i2c_errors++;
    }
    return err;
}

// Cambia i bit [hi:lo] del registro
static esp_err_t reg_bits(uint8_t reg, int hi, int lo, uint16_t val)
{
    uint16_t mask = (uint16_t)(((1u << (hi - lo + 1)) - 1) << lo);
    return reg_write(reg, (uint16_t)((s_reg[reg] & ~mask) | ((val << lo) & mask)));
}

static esp_err_t reg_bit(uint8_t reg, int bit, bool on)
{
    return reg_bits(reg, bit, bit, on ? 1 : 0);
}

// ---------------------------------------------------------------- conversioni

// Uscite OUT1/OUT2: 0x7F = +6 dB, passi da 1 dB, 0x30 = -73 dB, sotto = muto
static uint16_t out_vol(int db)
{
    if (db < -73) {
        return 0;
    }
    if (db > 6) {
        db = 6;
    }
    return (uint16_t)(0x79 + db);
}

// PGA ingresso: 0x00 = -17,25 dB, passi da 0,75 dB, 0x3F = +30 dB
static uint16_t pga_vol(int db)
{
    int v = (int)((db + 17.25f) / 0.75f + 0.5f);
    return (uint16_t)(v < 0 ? 0 : v > 63 ? 63 : v);
}

static uint16_t boost_code(int db)
{
    return db >= 29 ? 3 : db >= 20 ? 2 : db >= 13 ? 1 : 0;
}

// ---------------------------------------------------------------- clock

typedef struct {
    uint32_t rate;
    bool fam48;     // famiglia 48 kHz (SYSCLK 12,288 MHz) o 44,1 kHz (11,2896 MHz)
    uint8_t div;    // codice DACDIV/ADCDIV: 0=/1 1=/1,5 2=/2 3=/3 4=/4 5=/5,5 6=/6
} rate_t;

static const rate_t s_rates[] = {
    {48000, true, 0}, {32000, true, 1}, {16000, true, 3}, {8000, true, 6},
    {44100, false, 0}, {22050, false, 2}, {11025, false, 4},
};

static esp_err_t set_pll(bool fam48)
{
    // MCLK 24 MHz /2 (PLLPRESCALE) = 12 MHz; f2 = 12 MHz * R; SYSCLK = f2 / 4 / 2 (SYSCLKDIV)
    //   44,1k: R = 7,5264 -> N=7, K=0x86C226 -> 11,2896 MHz
    //   48k:   R = 8,192  -> N=8, K=0x3126E9 -> 12,288 MHz
    uint8_t n = fam48 ? 8 : 7;
    uint32_t k = fam48 ? 0x3126E9 : 0x86C226;
    ESP_RETURN_ON_ERROR(reg_write(R_PLLN, (1 << 5) | (1 << 4) | n), TAG, "PLLN");  // frazionale, prescale /2
    ESP_RETURN_ON_ERROR(reg_write(R_PLLK1, (k >> 16) & 0x3F), TAG, "PLLK1");
    ESP_RETURN_ON_ERROR(reg_write(R_PLLK2, (k >> 8) & 0xFF), TAG, "PLLK2");
    return reg_write(R_PLLK3, k & 0xFF);
}

static esp_err_t apply_rate(uint32_t rate)
{
    const rate_t *r = NULL;
    for (size_t i = 0; i < sizeof(s_rates) / sizeof(s_rates[0]); i++) {
        if (s_rates[i].rate == rate) {
            r = &s_rates[i];
        }
    }
    if (!r) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    ESP_RETURN_ON_ERROR(set_pll(r->fam48), TAG, "pll");
    // CLOCK1: ADCDIV[8:6] DACDIV[5:3] SYSCLKDIV[2:1]=10 (/2) CLKSEL[0]=1 (PLL)
    ESP_RETURN_ON_ERROR(reg_write(R_CLOCK1, (r->div << 6) | (r->div << 3) | (2 << 1) | 1), TAG, "clock1");
    // CLOCK2: DCLKDIV[8:6]=111 (/16): clock della classe D a ~700 kHz
    ESP_RETURN_ON_ERROR(reg_bits(R_CLOCK2, 8, 6, 7), TAG, "clock2");
    s_st.rate = rate;
    return ESP_OK;
}

// ---------------------------------------------------------------- API

esp_err_t wm8960_set_rate(uint32_t rate)
{
    if (!s_st.present) {
        return ESP_ERR_INVALID_STATE;
    }
    if (rate == s_st.rate) {
        return ESP_OK;
    }
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    esp_err_t err = apply_rate(rate);
    xSemaphoreGiveRecursive(s_lock);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "%lu Hz", (unsigned long)rate);
    }
    return err;
}

esp_err_t wm8960_set_line_volume(int db)
{
    if (!s_st.present) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    uint16_t v = out_vol(db);
    // bit 7 = cambio allo zero crossing, bit 8 = aggiorna entrambi i canali insieme
    esp_err_t err = reg_write(R_LOUT1, (1 << 7) | v);
    if (err == ESP_OK) {
        err = reg_write(R_ROUT1, (1 << 8) | (1 << 7) | v);
    }
    xSemaphoreGiveRecursive(s_lock);
    if (err == ESP_OK) {
        s_st.line_db = db;
    }
    return err;
}

esp_err_t wm8960_set_speaker(bool on, int db)
{
    if (!s_st.present) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    uint16_t v = out_vol(db);
    esp_err_t err = reg_write(R_LOUT2, (1 << 7) | v);
    if (err == ESP_OK) err = reg_write(R_ROUT2, (1 << 8) | (1 << 7) | v);
    if (err == ESP_OK) err = reg_bits(R_CLASSD1, 7, 6, on ? 3 : 0);  // SPK_OP_EN destra/sinistra
    if (err == ESP_OK) err = reg_bits(R_PWR2, 4, 3, on ? 3 : 0);     // SPKL, SPKR
    xSemaphoreGiveRecursive(s_lock);
    if (err == ESP_OK) {
        s_st.speaker = on;
        s_st.speaker_db = db;
    }
    return err;
}

esp_err_t wm8960_set_mic(bool on, int boost_db, int pga_db)
{
    if (!s_st.present) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    esp_err_t err = ESP_OK;
    if (on) {
        // MICBIAS a 0,9 x AVDD (circa 3 V)
        err = reg_bit(R_ADDCTL4, 0, 0);
        // LINPUT1 all'ingresso invertente del PGA, non invertente a VMID, PGA -> boost, guadagno boost
        if (err == ESP_OK) err = reg_write(R_ADCL_PATH, (1 << 8) | (boost_code(boost_db) << 4) | (1 << 3));
        // PGA: volume, niente mute, aggiornamento
        if (err == ESP_OK) err = reg_write(R_LINVOL, (1 << 8) | pga_vol(pga_db));
        // Dati ADC: canale sinistro su entrambi gli slot (DATSEL = 01, da verificare sul banco)
        if (err == ESP_OK) err = reg_bits(R_ADDCTL1, 3, 2, 1);
        // Alimentazioni: MICB, AINL, ADCL / LMIC
        if (err == ESP_OK) err = reg_bit(R_PWR1, 1, 1);
        if (err == ESP_OK) err = reg_bit(R_PWR1, 5, 1);
        if (err == ESP_OK) err = reg_bit(R_PWR1, 3, 1);
        if (err == ESP_OK) err = reg_bit(R_PWR3, 5, 1);
    } else {
        err = reg_bit(R_PWR3, 5, 0);
        if (err == ESP_OK) err = reg_bit(R_PWR1, 3, 0);
        if (err == ESP_OK) err = reg_bit(R_PWR1, 5, 0);
        if (err == ESP_OK) err = reg_bit(R_PWR1, 1, 0);
        if (err == ESP_OK) err = reg_write(R_LINVOL, (1 << 8) | (1 << 7) | pga_vol(0));  // muto
    }
    xSemaphoreGiveRecursive(s_lock);
    if (err == ESP_OK) {
        s_st.mic = on;
        s_st.mic_boost_db = boost_db;
        s_st.mic_pga_db = pga_db;
    }
    return err;
}

esp_err_t wm8960_set_line_enable(bool on)
{
    if (!s_st.present) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    esp_err_t err = reg_bits(R_PWR2, 6, 5, on ? 3 : 0);  // LOUT1, ROUT1
    xSemaphoreGiveRecursive(s_lock);
    if (err == ESP_OK) {
        s_st.line_on = on;
    }
    return err;
}

esp_err_t wm8960_set_speaker_boost(int dc, int ac)
{
    if (!s_st.present) {
        return ESP_ERR_INVALID_STATE;
    }
    dc = dc < 0 ? 0 : dc > 5 ? 5 : dc;
    ac = ac < 0 ? 0 : ac > 5 ? 5 : ac;
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    esp_err_t err = reg_bits(R_CLASSD3, 5, 0, (uint16_t)((dc << 3) | ac));  // DCGAIN[5:3] ACGAIN[2:0]
    xSemaphoreGiveRecursive(s_lock);
    if (err == ESP_OK) {
        s_st.spk_dc = dc;
        s_st.spk_ac = ac;
    }
    return err;
}

esp_err_t wm8960_set_dac(int db, bool mute)
{
    if (!s_st.present) {
        return ESP_ERR_INVALID_STATE;
    }
    if (db > 0) db = 0;
    if (db < -127) db = -127;
    uint16_t v = (uint16_t)(0xFF + 2 * db);  // 0xFF = 0 dB, passi da 0,5 dB
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    esp_err_t err = reg_write(R_LDAC, v);
    if (err == ESP_OK) err = reg_write(R_RDAC, (1 << 8) | v);  // DACVU: aggiorna entrambi
    if (err == ESP_OK) err = reg_bit(R_DACCTL1, 3, mute);    // DACMU
    xSemaphoreGiveRecursive(s_lock);
    if (err == ESP_OK) {
        s_st.dac_db = db;
        s_st.dac_mute = mute;
    }
    return err;
}

esp_err_t wm8960_reg_write(uint8_t reg, uint16_t val)
{
    if (!s_st.present) {
        return ESP_ERR_INVALID_STATE;
    }
    if (reg >= NREGS) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    esp_err_t err = reg_write(reg, val);
    xSemaphoreGiveRecursive(s_lock);
    return err;
}

uint16_t wm8960_reg_get(uint8_t reg)
{
    return reg < NREGS ? s_reg[reg] : 0;
}

bool wm8960_present(void)
{
    return s_st.present;
}

void wm8960_get_state(wm8960_state_t *st)
{
    *st = s_st;
}

static esp_err_t attach(void);

static esp_err_t configure(void)
{
    // Reset: qualunque scrittura su R15
    ESP_RETURN_ON_ERROR(reg_write(R_RESET, 0), TAG, "reset");
    memcpy(s_reg, s_defaults, sizeof(s_reg));
    vTaskDelay(pdMS_TO_TICKS(10));

    // Riferimenti: VMID con partitore 2x50k e VREF. VMID carica i condensatori della scheda:
    // si aspetta prima di accendere le uscite per evitare il "toc".
    ESP_RETURN_ON_ERROR(reg_write(R_PWR1, (1 << 7) | (1 << 6)), TAG, "pwr1");
    vTaskDelay(pdMS_TO_TICKS(300));

    // Clock: PLL acceso, 44,1 kHz
    ESP_RETURN_ON_ERROR(reg_bit(R_PWR2, 0, 1), TAG, "pll on");
    ESP_RETURN_ON_ERROR(apply_rate(44100), TAG, "rate");

    // Interfaccia: I2S (FORMAT=10), 16 bit (WL=00), periferica (MS=0). L'ADC usa DACLRC (ALRCGPIO).
    ESP_RETURN_ON_ERROR(reg_write(R_IFACE1, 0x0002), TAG, "iface1");
    ESP_RETURN_ON_ERROR(reg_bit(R_IFACE2, 6, 1), TAG, "iface2");

    // DAC accesi e senza mute (dopo il reset il soft mute è attivo)
    ESP_RETURN_ON_ERROR(reg_bits(R_PWR2, 8, 7, 3), TAG, "dac on");
    ESP_RETURN_ON_ERROR(reg_bit(R_DACCTL1, 3, 0), TAG, "dac unmute");

    // DAC -> mixer di uscita, mixer accesi
    ESP_RETURN_ON_ERROR(reg_bit(R_LOUTMIX, 8, 1), TAG, "LD2LO");
    ESP_RETURN_ON_ERROR(reg_bit(R_ROUTMIX, 8, 1), TAG, "RD2RO");
    ESP_RETURN_ON_ERROR(reg_bits(R_PWR3, 3, 2, 3), TAG, "mixer");

    // Uscita di linea (OUT1 = HPL/HPR) a 0 dB. OUT3 resta spento: niente modo "capless", il
    // riferimento verso la radio è la massa (condensatori C3/C4 sullo schema).
    ESP_RETURN_ON_ERROR(reg_bits(R_PWR2, 6, 5, 3), TAG, "out1 on");
    s_st.present = true;
    s_st.line_on = true;
    ESP_RETURN_ON_ERROR(wm8960_set_line_volume(0), TAG, "volume");
    ESP_RETURN_ON_ERROR(wm8960_set_speaker(false, 0), TAG, "speaker");
    ESP_RETURN_ON_ERROR(wm8960_set_speaker_boost(0, 0), TAG, "boost");
    ESP_RETURN_ON_ERROR(wm8960_set_dac(0, false), TAG, "dac");
    return ESP_OK;
}

esp_err_t wm8960_reinit(void)
{
    if (!s_bus) {
        return ESP_ERR_INVALID_STATE;
    }
    if (attach() != ESP_OK) {  // non trovato all'avvio (filo lento?): si riprova qui
        return ESP_ERR_NOT_FOUND;
    }
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    uint32_t rate = s_st.rate ? s_st.rate : 44100;
    uint32_t errors = s_st.i2c_errors;
    memset(&s_st, 0, sizeof(s_st));
    s_st.i2c_errors = errors;
    esp_err_t err = configure();
    if (err == ESP_OK && rate != 44100) {
        err = apply_rate(rate);
    }
    xSemaphoreGiveRecursive(s_lock);
    if (err != ESP_OK) {
        s_st.present = false;
    }
    return err;
}

// Cerca il codec sul bus (qualche tentativo: dopo un reset può non essere ancora pronto) e lo aggiunge
static esp_err_t attach(void)
{
    if (s_dev) {
        return ESP_OK;
    }
    esp_err_t err = ESP_ERR_NOT_FOUND;
    for (int i = 0; i < 5 && err != ESP_OK; i++) {
        if (i) {
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        err = i2c_master_probe(s_bus, WM8960_ADDR, 50);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "non risponde su I2C (SDA=%d SCL=%d, 0x%02X): uscita I2S senza codec", PIN_I2C_SDA, PIN_I2C_SCL,
                 WM8960_ADDR);
        return ESP_ERR_NOT_FOUND;
    }
    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = WM8960_ADDR,
        .scl_speed_hz = I2C_HZ,
    };
    return i2c_master_bus_add_device(s_bus, &dev_cfg, &s_dev);
}

esp_err_t wm8960_init(void)
{
    s_lock = xSemaphoreCreateRecursiveMutex();  // configure() richiama le API pubbliche
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = PIN_I2C_SDA,
        .scl_io_num = PIN_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,  // la breakout ha già 2k2: questi sono di riserva
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_cfg, &s_bus), TAG, "bus I2C");
    ESP_RETURN_ON_ERROR(attach(), TAG, "codec");

    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    esp_err_t err = configure();
    xSemaphoreGiveRecursive(s_lock);
    if (err != ESP_OK) {
        s_st.present = false;
        return err;
    }
    ESP_LOGI(TAG, "pronto: 44100 Hz, uscita di linea 0 dB");
    return ESP_OK;
}
