// Cancellazione dell'eco acustico: vedi aec.h.
#pragma GCC optimize("O2")

#include "aec.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define RING      4096u  // riferimento: potenza di 2, copre AEC_LEAD + ritardo + filtro
#define RING_MASK (RING - 1u)
#define DEC       4      // decimazione della correlazione
#define EVAL_S    0.25f  // ogni quanto si guarda il picco della correlazione
#define LOCK_RATIO 6.0f  // picco / media dei |correlazione| per fidarsi del ritardo
#define CC_DECAY  0.85f  // la correlazione dimentica (per valutazione: ~1,5 s)
#ifndef AEC_CLIP_LEVEL
#define AEC_CLIP_LEVEL 30000.0f  // casse oltre questo livello: niente adattamento
#endif

struct aec {
    aec_cfg_t cfg;
    int rate, taps, pre, lags;
    volatile uint32_t ref_wr;  // campioni scritti (solo il produttore lo fa crescere)
    uint32_t mic_n;            // campioni del microfono processati
    uint32_t base;             // fronte = mic_n + base (aritmetica modulo 2^32)
    bool synced;
    volatile bool want_resync;

    // correlazione decimata
    float *rd2;  // 2 * lags, riferimento decimato (finestra contigua da rd_p)
    float *cc;   // lags
    int rd_p;
    int16_t rprev, dprev;
    float rsum, dsum;
    int dec_n;
    uint32_t eval_n, eval_len;  // campioni decimati
    float far_lvl;              // livello medio del riferimento al fronte
    uint32_t far_n;             // campioni decimati con il telefono che parla, dall'ultima ricerca
    int cand, cand_hits;
    float peak_ratio;

    // NLMS
    bool locked;
    int delay, dlo;
    float *w;
    float *wb;         // copia dell'ultimo filtro buono (si torna qui se diverge)
    bool has_backup;
    float best_erle;   // ERLE della copia, cala piano così la copia si rinnova
    int clip_hold;     // casse vicine al fondo scala nella finestra: niente adattamento
    uint32_t restores, clip_n;
    float xpow;     // somma dei quadrati della finestra del filtro
    uint32_t xpow_n;
    float pd, pe, py, px, pn;  // potenze a breve (~20 ms): microfono, uscita, eco stimato, riferimento, rumore
    float a_fast;
    float en, ee;  // potenze lente per l'ERLE
    float erle_db;
    int hold;
    bool dt;
    uint32_t relocks, resets;

    int16_t ring[RING];
};

static int lags_for(int rate, const aec_cfg_t *cfg)
{
    int l = AEC_LAG_SLACK + cfg->max_delay_ms * rate / 1000;
    return (l + DEC - 1) / DEC;
}

static int taps_for(int rate, const aec_cfg_t *cfg)
{
    int t = cfg->taps_ms * rate / 1000;
    return t < 16 ? 16 : t;
}

size_t aec_mem_bytes(int rate, const aec_cfg_t *cfg)
{
    return sizeof(aec_t) + sizeof(float) * (3 * (size_t)lags_for(rate, cfg) + 2 * (size_t)taps_for(rate, cfg));
}

static void reset_filter(aec_t *a)
{
    memset(a->w, 0, sizeof(float) * a->taps);
    a->has_backup = false;
    a->best_erle = 0;
    a->clip_hold = 0;
    a->en = a->ee = 0;
    a->erle_db = 0;
    a->hold = 0;
    a->dt = false;
}

static void reset_search(aec_t *a)
{
    memset(a->rd2, 0, sizeof(float) * 2 * a->lags);
    memset(a->cc, 0, sizeof(float) * a->lags);
    a->rd_p = 0;
    a->rsum = a->dsum = 0;
    a->dec_n = 0;
    a->eval_n = 0;
    a->far_n = 0;
    a->cand = -1;
    a->cand_hits = 0;
}

aec_t *aec_create(int rate, const aec_cfg_t *cfg)
{
    aec_t *a = calloc(1, sizeof(aec_t));
    if (!a) {
        return NULL;
    }
    a->cfg = *cfg;
    a->rate = rate;
    a->lags = lags_for(rate, cfg);
    a->taps = taps_for(rate, cfg);
    a->pre = a->taps / 8;
    a->rd2 = calloc(2 * (size_t)a->lags, sizeof(float));
    a->cc = calloc((size_t)a->lags, sizeof(float));
    a->w = calloc((size_t)a->taps, sizeof(float));
    a->wb = calloc((size_t)a->taps, sizeof(float));
    if (!a->rd2 || !a->cc || !a->w || !a->wb) {
        aec_destroy(a);
        return NULL;
    }
    a->eval_len = (uint32_t)(EVAL_S * rate / DEC);
    a->a_fast = 1.0f / (0.02f * rate);
    reset_search(a);
    return a;
}

void aec_destroy(aec_t *a)
{
    if (!a) {
        return;
    }
    free(a->rd2);
    free(a->cc);
    free(a->w);
    free(a->wb);
    free(a);
}

void aec_push_ref(aec_t *a, const int16_t *x, size_t n, size_t stride)
{
    uint32_t wr = a->ref_wr;
    for (size_t i = 0; i < n; i++) {
        a->ring[wr & RING_MASK] = x[i * stride];
        wr++;
    }
    a->ref_wr = wr;
}

void aec_resync(aec_t *a)
{
    a->want_resync = true;
}

static inline float ref_at(const aec_t *a, uint32_t idx)
{
    return (float)a->ring[idx & RING_MASK];
}

// Potenza della finestra del filtro per il fronte f (campioni f-dlo, f-dlo-1, ...)
static void fill_window(aec_t *a, uint32_t f)
{
    a->xpow = 0;
    for (int i = 0; i < a->taps; i++) {
        float v = ref_at(a, f - (uint32_t)a->dlo - (uint32_t)i);
        a->xpow += v * v;
    }
    a->xpow_n = 0;
}

static void evaluate(aec_t *a, uint32_t f_next)
{
    int best = 0;
    float bmax = 0, sum = 0;
    for (int l = 0; l < a->lags; l++) {
        float v = fabsf(a->cc[l]);
        sum += v;
        if (v > bmax) {
            bmax = v;
            best = l;
        }
        a->cc[l] *= CC_DECAY;
    }
    float mean = sum / (float)a->lags;
    a->peak_ratio = mean > 0 ? bmax / mean : 0;
    // ERLE e divergenza
    if (a->locked && a->en > 0 && a->ee > 0) {
        a->erle_db = 10.0f * log10f(a->en / a->ee);
        a->best_erle -= 0.5f;  // 2 dB/s: una copia vecchia lascia il posto a una più recente
        if (a->erle_db > 6.0f && a->erle_db >= a->best_erle) {
            memcpy(a->wb, a->w, sizeof(float) * a->taps);
            a->has_backup = true;
            a->best_erle = a->erle_db;
        } else if (a->erle_db < -3.0f || (a->has_backup && a->erle_db < a->best_erle - 12.0f)) {
            // Il filtro aggiunge eco o ha perso molto: si torna all'ultima copia buona (o a zero)
            if (a->has_backup) {
                memcpy(a->w, a->wb, sizeof(float) * a->taps);
                a->restores++;
            } else {
                memset(a->w, 0, sizeof(float) * a->taps);
                a->resets++;
            }
            a->en = a->ee = 0;
            a->erle_db = a->best_erle;
        }
    }
    if (a->far_n < a->eval_len * 2 || a->peak_ratio < LOCK_RATIO) {
        return;
    }
    if (a->cand >= 0 && abs(best - a->cand) <= 1) {
        a->cand_hits++;
    } else {
        a->cand = best;
        a->cand_hits = 1;
    }
    if (a->cand_hits < 2) {
        return;
    }
    int d = best * DEC;
    // Il picco oscilla di qualche campione da una valutazione all'altra: si riparte da zero solo
    // se il ritardo esce dalla parte di filtro messa prima del picco (pre)
    if (!a->locked || abs(d - a->delay) > a->pre) {
        a->locked = true;
        a->delay = d;
        a->dlo = d - a->pre > 0 ? d - a->pre : 0;
        reset_filter(a);
        fill_window(a, f_next - 1);
        a->relocks++;
    }
}

void aec_process(aec_t *a, int16_t *mic, size_t n)
{
    if (a->want_resync) {
        a->want_resync = false;
        a->synced = false;
        a->locked = false;
    }
    uint32_t wr = a->ref_wr;
    if (!a->synced) {
        if (wr < (uint32_t)(2 * AEC_LEAD)) {
            a->mic_n += (uint32_t)n;
            return;  // il riferimento non c'è ancora
        }
        a->base = wr - a->mic_n - AEC_LEAD;
        a->synced = true;
        a->locked = false;
        reset_search(a);
        a->rprev = (int16_t)ref_at(a, a->mic_n + a->base - 1);
        a->dprev = 0;
        a->pd = a->pe = a->py = a->px = 0;
        a->pn = 1e4f;
    }
    // Il fronte deve restare tra l'ultimo scritto e quanto l'anello ricorda ancora
    uint32_t f0 = a->mic_n + a->base;
    int32_t ahead = (int32_t)(wr - f0);
    int32_t need = a->lags * DEC + a->taps + 256;
    if (ahead < (int32_t)n || ahead > (int32_t)RING - need) {
        a->synced = false;  // buco nel flusso: si riallinea al prossimo blocco
        a->mic_n += (uint32_t)n;
        return;
    }

    const int taps = a->taps;
    const float af = a->a_fast;
    const float thr2 = (float)a->cfg.far_thr * (float)a->cfg.far_thr;
    for (size_t k = 0; k < n; k++) {
        uint32_t f = a->mic_n + a->base;
        float d = (float)mic[k];

        // --- correlazione decimata (segnali derivati) ---
        int16_t rx = a->ring[f & RING_MASK];
        a->rsum += (float)(rx - a->rprev);
        a->dsum += d - (float)a->dprev;
        a->rprev = rx;
        a->dprev = mic[k];
        a->far_lvl += ((float)abs(rx) - a->far_lvl) / (0.1f * (float)a->rate);  // ~100 ms
        if (++a->dec_n == DEC) {
            a->dec_n = 0;
            int p = a->rd_p = (a->rd_p == 0 ? a->lags : a->rd_p) - 1;
            a->rd2[p] = a->rd2[p + a->lags] = a->rsum;
            float md = a->dsum;
            const float *r = &a->rd2[p];
            float *cc = a->cc;
            for (int l = 0; l < a->lags; l++) {
                cc[l] += md * r[l];
            }
            a->rsum = a->dsum = 0;
            if (a->far_lvl > a->cfg.far_thr) {
                a->far_n++;
            }
            if (++a->eval_n >= a->eval_len) {
                a->eval_n = 0;
                evaluate(a, f + 1);
            }
        }

        float out = d;
        if (a->locked) {
            // --- NLMS ---
            // Finestra: x[i] = riferimento a f - dlo - i, letto direttamente dall'anello
            uint32_t j0 = f - (uint32_t)a->dlo;
            float xn = ref_at(a, j0);
            // Casse vicine al fondo scala: radio e altoparlanti non sono più lineari, quello che
            // si imparerebbe è sbagliato. Si aspetta che il campione esca dalla finestra.
            if (xn >= AEC_CLIP_LEVEL || xn <= -AEC_CLIP_LEVEL) {
                a->clip_hold = taps + a->rate / 50;
            }
            float xo = ref_at(a, j0 - (uint32_t)taps);
            a->xpow += xn * xn - xo * xo;
            if (++a->xpow_n >= (uint32_t)taps * 16u) {  // niente deriva della somma
                fill_window(a, f);
            }
            // L'anello va all'indietro da j0: al più un salto da 0 a RING-1
            const int16_t *ring = a->ring;
            int s0 = (int)(j0 & RING_MASK);
            int n1 = s0 + 1 < taps ? s0 + 1 : taps;  // campioni prima del salto
            float *w = a->w;
            float y = 0;
            for (int i = 0; i < n1; i++) {
                y += w[i] * (float)ring[s0 - i];
            }
            for (int i = n1; i < taps; i++) {
                y += w[i] * (float)ring[s0 - i + (int)RING];
            }
            if (!isfinite(y)) {
                reset_filter(a);
                fill_window(a, f);
                a->resets++;
                y = 0;
            }
            float e = d - y;
            a->pd += (d * d - a->pd) * af;
            a->pe += (e * e - a->pe) * af;
            a->py += (y * y - a->py) * af;
            a->px += (xn * xn - a->px) * af;
            bool far = a->px > thr2;
            if (!far) {
                a->pn += (a->pd - a->pn) * 0.001f;
            }
            // Doppio parlato: il microfono è molto più forte dell'eco previsto
            bool converged = a->erle_db > 6.0f;
            if (converged && a->pd > 4.0f * (a->py + a->pn)) {
                a->hold = a->rate / 5;
            }
            a->dt = a->hold > 0;
            if (a->clip_hold > 0) {
                a->clip_hold--;
                a->clip_n++;
                if (a->hold > 0) a->hold--;
            } else if (a->hold > 0) {
                a->hold--;
            } else if (far) {
                float g = a->cfg.mu * e / (a->xpow + (float)taps * 100.0f);
                for (int i = 0; i < n1; i++) {
                    w[i] += g * (float)ring[s0 - i];
                }
                for (int i = n1; i < taps; i++) {
                    w[i] += g * (float)ring[s0 - i + (int)RING];
                }
                a->en += (a->pd - a->en) * 0.002f;
                a->ee += (a->pe - a->ee) * 0.002f;
            }
            out = e;
        }
        if (out > 32767.0f) out = 32767.0f;
        if (out < -32768.0f) out = -32768.0f;
        mic[k] = (int16_t)lrintf(out);
        a->mic_n++;
    }
}

void aec_get_stats(const aec_t *a, aec_stats_t *st)
{
    st->synced = a->synced;
    st->locked = a->locked;
    st->delay = a->delay;
    st->taps = a->taps;
    st->erle_db = a->erle_db;
    st->peak_ratio = a->peak_ratio;
    st->dt = a->dt;
    st->relocks = a->relocks;
    st->resets = a->resets;
    st->restores = a->restores;
    st->clip_n = a->clip_n;
}
