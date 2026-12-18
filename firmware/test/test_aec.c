// Prova sul PC della cancellazione dell'eco (aec.c) con un eco simulato.
// gcc -O2 -Wall -Ifirmware/src -o /tmp/test_aec firmware/test/test_aec.c firmware/src/aec.c -lm && /tmp/test_aec
//
// Come sulla scheda: il "task di uscita" scrive il riferimento a blocchi di 240 campioni con 8
// blocchi di anticipo (coda DMA), il "task di ingresso" processa il microfono a blocchi. Il
// microfono = eco (ritardo + risposta che decade, guadagno > 1 come con la radio alta) + rumore,
// con un tratto in cui parla anche chi guida (doppio parlato).
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "aec.h"

#define BLK 240

static unsigned s_seed = 12345;
static float frand(void)  // -1..1
{
    s_seed = s_seed * 1103515245u + 12345u;
    return ((s_seed >> 8) & 0xFFFF) / 32768.0f - 1.0f;
}

// "Voce": rumore filtrato da due risonanze, a raffiche con inviluppo
static void make_voice(float *out, int n, int rate, float on_s, float off_s, float amp, float f1, float f2)
{
    float y1 = 0, y2 = 0, z1 = 0, z2 = 0;
    float r = 0.97f;
    float c1 = 2 * r * cosf(2 * (float)M_PI * f1 / rate), c2 = 2 * r * cosf(2 * (float)M_PI * f2 / rate);
    for (int i = 0; i < n; i++) {
        float t = (float)i / rate;
        float ph = fmodf(t, on_s + off_s);
        float env = ph < on_s ? sinf((float)M_PI * ph / on_s) : 0;
        env *= 0.6f + 0.4f * sinf(2 * (float)M_PI * 4.0f * t);  // sillabe
        float e = frand();
        float a = e + c1 * y1 - r * r * y2;
        y2 = y1;
        y1 = a;
        float b = e + c2 * z1 - r * r * z2;
        z2 = z1;
        z1 = b;
        out[i] = amp * env * (0.05f * a + 0.05f * b);
    }
}

static int run(int rate, int echo_ms, float gain, int check_dt, int loud)
{
    const int secs = 14;
    const int n = rate * secs;
    float *far = calloc(n, sizeof(float)), *near = calloc(n, sizeof(float));
    int16_t *ref = calloc(n + 20 * BLK, sizeof(int16_t)), *mic = calloc(n, sizeof(int16_t));
    float *echo = calloc(n, sizeof(float));
    int clip = 0;
    make_voice(far, n, rate, 1.6f, 0.4f, loud ? 20000 : 9000, 500, 1500);
    if (check_dt) {
        make_voice(near, n, rate, 1.3f, 0.7f, 4000, 300, 2200);
        for (int i = 0; i < n; i++) {
            float t = (float)i / rate;
            if (t < 9.0f || t > 11.0f) near[i] = 0;
        }
    }
    for (int i = 0; i < n; i++) {
        float v = far[i];
        ref[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }
    // Risposta casse -> microfono: ritardo + 12 ms di coda che decade, segni misti
    int D = echo_ms * rate / 1000;
    int hl = 12 * rate / 1000;
    float *h = calloc(hl, sizeof(float));
    for (int j = 0; j < hl; j++) {
        h[j] = gain * frand() * expf(-(float)j / (hl / 4.0f));
    }
    h[0] = gain;
    for (int m = 0; m < n; m++) {
        float s = 0;
        for (int j = 0; j < hl; j++) {
            int k = m - D - j;
            if (k >= 0) s += h[j] * ref[k];
        }
        if (loud) s = 20000.0f * tanhf(s / 20000.0f);  // radio e casse che saturano piano
        echo[m] = s;
        if (fabsf(s) > 32767) clip++;
        float v = s + near[m] + 30.0f * frand();
        mic[m] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }

    aec_cfg_t cfg = AEC_CFG_DEFAULT;
    aec_t *a = aec_create(rate, &cfg);
    if (!a) {
        printf("aec_create fallita\n");
        return 1;
    }
    int16_t *out = calloc(n, sizeof(int16_t));
    memcpy(out, mic, n * sizeof(int16_t));
    // L'uscita scrive sempre 8 blocchi avanti rispetto a quello che suona (coda DMA)
    int written = 0;
    for (int b = 0; b < 8; b++) {
        aec_push_ref(a, &ref[written], BLK, 1);
        written += BLK;
    }
    double e_in = 0, e_out = 0, n_err = 0, n_pow = 0, e_in2 = 0, e_out2 = 0;
    for (int b = 0; b * BLK < n; b++) {
        int len = (b + 1) * BLK <= n ? BLK : n - b * BLK;
        aec_push_ref(a, &ref[written], BLK, 1);  // ref ha 20 blocchi di zeri in fondo
        written += BLK;
        aec_process(a, &out[b * BLK], len);
        for (int i = b * BLK; i < b * BLK + len; i++) {
            float t = (float)i / rate;
            if (t > 5.0f && (t < 9.0f || t > 11.5f)) {
                e_in += (double)echo[i] * echo[i];
                e_out += (double)out[i] * out[i];
            }
            if (t > 9.0f && t < 11.0f && near[i] != 0) {  // eco rimasto mentre parlano tutti e due
                double err = out[i] - near[i];
                n_err += err * err;
                n_pow += (double)echo[i] * echo[i];
            }
            if (t > 11.5f) {
                e_in2 += (double)echo[i] * echo[i];
                e_out2 += (double)out[i] * out[i];
            }
        }
    }
    // Il ritardo che deve trovare: fronte = ultimo scritto (9 blocchi avanti) - AEC_LEAD, più l'eco
    aec_stats_t st;
    aec_get_stats(a, &st);
    float erle = 10 * log10f((float)(e_in / (e_out + 1)));
    float nsr = n_pow > 0 ? 10 * log10f((float)(n_pow / (n_err + 1))) : 99;
    if (clip) printf("  (microfono saturato in %d campioni)\n", clip);
    float erle2 = 10 * log10f((float)(e_in2 / (e_out2 + 1)));
    printf("%5d Hz eco %3d ms x%.1f: ritardo %d (atteso ~%d), taps %d, ERLE misurato %.1f dB (stima %.1f), "
           "in doppio parlato %.1f dB, dopo %.1f dB, relock %u reset %u ripristini %u, fermo %u%s\n",
           rate, echo_ms, gain, st.delay, 9 * BLK - AEC_LEAD + D, st.taps, erle, st.erle_db, nsr, erle2, st.relocks, st.resets, st.restores, st.clip_n, loud ? " (casse sature)" : "");
    float need = loud ? 10.0f : 20.0f;  // con la saturazione un filtro lineare toglie meno
    int ok = st.locked && erle > need && erle2 > need && (!check_dt || nsr > 8.0f) && st.resets == 0;
    aec_destroy(a);
    free(far); free(near); free(ref); free(mic); free(echo); free(h); free(out);
    return ok ? 0 : 1;
}

int main(void)
{
    int fail = 0;
    fail |= run(16000, 40, 1.2f, 1, 0);
    fail |= run(16000, 70, 0.5f, 1, 0);
    fail |= run(8000, 40, 2.0f, 1, 0);
    fail |= run(8000, 10, 1.0f, 0, 0);
    fail |= run(16000, 45, 1.0f, 1, 1);
    printf(fail ? "FALLITO\n" : "ok\n");
    return fail;
}
