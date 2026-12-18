// Cancellazione dell'eco acustico per il vivavoce (C puro, provato sul PC: test/test_aec.c).
//
// Il riferimento sono i campioni scritti sull'I2S verso le casse (aec_push_ref, dal task di
// uscita); il microfono passa da aec_process (task di ingresso). Uscita e ingresso stanno sulla
// stessa porta I2S e sullo stesso clock: tra l'indice del campione scritto e quello del campione
// letto c'è uno scarto fisso, che contiene buffer DMA, radio e abitacolo. Lo si cerca da solo con
// una correlazione a 1/4 della frequenza (segnali derivati, così il picco è stretto), poi un filtro
// NLMS impara la risposta casse -> microfono attorno a quel ritardo e la sottrae.
// Un solo produttore (aec_push_ref) e un solo consumatore (aec_process): niente lock.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct aec aec_t;

typedef struct {
    int taps_ms;       // lunghezza del filtro: coda dell'eco dopo il ritardo trovato
    int max_delay_ms;  // ritardo casse -> microfono cercato oltre ai buffer DMA
    float mu;          // passo NLMS (0..1)
    int far_thr;       // livello medio del riferimento (0..32767) oltre il quale "parla il telefono"
} aec_cfg_t;

#define AEC_CFG_DEFAULT {.taps_ms = 16, .max_delay_ms = 80, .mu = 0.3f, .far_thr = 120}

// Il task di uscita sta sempre 7-8 blocchi DMA da 240 campioni avanti rispetto a quello che suona:
// il fronte usato sta AEC_LEAD indietro rispetto all'ultimo scritto, così il ritardo da cercare è
// solo quello di casse e radio più la variazione della coda (AEC_LAG_SLACK).
#define AEC_LEAD      1600
#define AEC_LAG_SLACK 560

typedef struct {
    bool synced;       // riferimento e microfono allineati (indici)
    bool locked;       // ritardo trovato, il filtro lavora
    int delay;         // ritardo trovato, in campioni dal fronte di scrittura
    int taps;
    float erle_db;     // attenuazione dell'eco ottenuta (stima)
    float peak_ratio;  // nettezza dell'ultimo picco di correlazione
    bool dt;           // doppio parlato in corso (adattamento fermo)
    uint32_t relocks;  // volte che il ritardo è cambiato
    uint32_t resets;   // filtro azzerato perché divergeva (senza copia buona)
    uint32_t restores; // filtro riportato all'ultima copia buona
    uint32_t clip_n;   // campioni senza adattamento per casse al fondo scala
} aec_stats_t;

aec_t *aec_create(int rate, const aec_cfg_t *cfg);  // NULL se manca la RAM
void aec_destroy(aec_t *a);
size_t aec_mem_bytes(int rate, const aec_cfg_t *cfg);

// Campioni verso le casse, nell'ordine in cui vanno all'I2S (stride 2 = solo il sinistro)
void aec_push_ref(aec_t *a, const int16_t *x, size_t n, size_t stride);
// Riallinea (dopo un cambio di frequenza o un buco nel DMA): ricomincia la ricerca del ritardo
void aec_resync(aec_t *a);
// Microfono mono, sul posto: toglie l'eco stimato
void aec_process(aec_t *a, int16_t *mic, size_t n);
void aec_get_stats(const aec_t *a, aec_stats_t *st);
