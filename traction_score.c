#include "traction_score.h"

traction_stats_t
traction_calculate_stats(traction_zone_shm_t *shm)
{
    traction_stats_t  stats;
    ngx_uint_t        i;
    time_t            now;

    stats.score = 100.0;
    stats.requests = 0;
    stats.errors = 0;
    stats.latency_errors = 0;

    if (shm == NULL || shm->window == 0) {
        return stats;
    }

    now = ngx_time();

    for (i = 0; i < shm->window; i++) {
        traction_bucket_t  *b;
        ngx_atomic_uint_t   epoch;

        b = &shm->buckets[i];

        epoch = (ngx_atomic_uint_t) b->epoch;

        /*
         * Bucket em rotacao: os contadores estao sendo zerados neste instante
         * e a epoch nao e um segundo. Sem este desvio, epoch = (ngx_uint_t) -1
         * entrava na conta de validade e estourava a soma.
         */
        if (epoch == TRACTION_EPOCH_LOCK) {
            continue;
        }

        if (epoch + shm->window <= (ngx_atomic_uint_t) now) {
            continue;
        }

        /*
         * Leitura direta, nao fetch_add(,0). O fetch_add e um
         * read-modify-write com lock no barramento: somar zero suja a linha
         * de cache do mesmo jeito. Eram 3 por bucket, duas vezes por
         * requisicao (PREACCESS e filtro de header) -- com window=3600 dava
         * 21.600 operacoes lock-ed por requisicao, em linha compartilhada
         * entre todos os workers.
         */
        stats.requests += (uint64_t) b->requests;
        stats.errors += (uint64_t) b->errors;
        stats.latency_errors += (uint64_t) b->latency_errors;
    }

    if (stats.requests == 0) {
        stats.score = 100.0;
        return stats;
    }

    {
        double error_score = 100.0 - (((double) stats.errors / (double) stats.requests) * 100.0);
        double latency_score = 100.0 - (((double) stats.latency_errors / (double) stats.requests) * 100.0);
        stats.score = error_score < latency_score ? error_score : latency_score;
    }

    return stats;
}
