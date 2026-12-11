#include "traction_metrics.h"

#define TRACTION_ROTATE_SPINS   512

/*
 * Rotacao do bucket com sentinela.
 *
 * Antes: quem PERDIA o cmp_set da epoch seguia direto para o fetch_add e
 * incrementava um bucket que o vencedor zerava um instante depois. A cada
 * virada de segundo, com N workers, perdia-se a contagem que caia nessa
 * janela -- e o que se perde sao requisicoes e erros do segundo novo, o que
 * empurra o score PARA CIMA. Disjuntor que erra para "saudavel" e pior do
 * que um que erra para "doente".
 *
 * Agora quem ganha marca a epoch com TRACTION_EPOCH_LOCK, zera, e so depois
 * publica o segundo novo. Quem chega no meio disso espera.
 */
static traction_bucket_t *
traction_current_bucket(traction_zone_shm_t *shm, time_t now)
{
    ngx_uint_t           idx;
    ngx_uint_t           sec;
    ngx_uint_t           spins;
    ngx_atomic_uint_t    old_epoch;
    traction_bucket_t   *b;

    sec = (ngx_uint_t) now;
    idx = sec % shm->window;
    b = &shm->buckets[idx];

    for (spins = 0; spins < TRACTION_ROTATE_SPINS; spins++) {

        old_epoch = (ngx_atomic_uint_t) b->epoch;

        if (old_epoch == (ngx_atomic_uint_t) sec) {
            return b;
        }

        if (old_epoch == TRACTION_EPOCH_LOCK) {
            ngx_cpu_pause();
            continue;
        }

        if (ngx_atomic_cmp_set(&b->epoch, old_epoch, TRACTION_EPOCH_LOCK)) {
            /*
             * Daqui ate publicar a epoch nova ninguem mais incrementa este
             * bucket: os outros veem a sentinela e esperam. O store simples
             * basta, e a barreira garante que o zero fica visivel antes do
             * segundo novo.
             */
            b->requests = 0;
            b->errors = 0;
            b->latency_errors = 0;

            ngx_memory_barrier();

            b->epoch = (ngx_atomic_t) sec;

            return b;
        }
    }

    /*
     * Nao deu para rotacionar dentro do orcamento de espera. Devolve o bucket
     * como esta: contar no bucket errado e menos grave do que travar o worker
     * no caminho de uma requisicao.
     */
    return b;
}

void
traction_record_request(traction_zone_shm_t *shm)
{
    traction_bucket_t  *b;

    if (shm == NULL || shm->window == 0) {
        return;
    }

    b = traction_current_bucket(shm, ngx_time());
    (void) ngx_atomic_fetch_add(&b->requests, 1);
}

void
traction_record_error(traction_zone_shm_t *shm)
{
    traction_bucket_t  *b;

    if (shm == NULL || shm->window == 0) {
        return;
    }

    b = traction_current_bucket(shm, ngx_time());
    (void) ngx_atomic_fetch_add(&b->errors, 1);
}

void
traction_record_latency_error(traction_zone_shm_t *shm)
{
    traction_bucket_t  *b;

    if (shm == NULL || shm->window == 0) {
        return;
    }

    b = traction_current_bucket(shm, ngx_time());
    (void) ngx_atomic_fetch_add(&b->latency_errors, 1);
}
