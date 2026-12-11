#include <ngx_http.h>
#include "traction_decision.h"
#include "traction_state.h"
#include "traction_warning.h"

static ngx_int_t
traction_set_retry_after(ngx_http_request_t *r, time_t delay)
{
    ngx_table_elt_t  *h;
    u_char            val[NGX_INT_T_LEN + 1];
    u_char           *last;

    last = ngx_snprintf(val, sizeof(val), "%ui", (ngx_uint_t) delay);

    h = ngx_list_push(&r->headers_out.headers);
    if (h == NULL) {
        return NGX_ERROR;
    }

    /*
     * ngx_list_push devolve memoria NAO inicializada. Sem o memzero o campo
     * h->next fica com lixo, e a partir do nginx 1.23 ele e usado nas listas
     * encadeadas de header que o HTTP/2 e o HTTP/3 percorrem.
     */
    ngx_memzero(h, sizeof(ngx_table_elt_t));

    h->key.len  = sizeof("Retry-After") - 1;
    h->key.data = (u_char *) "Retry-After";
    h->hash     = ngx_hash_key(h->key.data, h->key.len);

    h->value.len  = last - val;
    h->value.data = ngx_pnalloc(r->pool, h->value.len);
    if (h->value.data == NULL) {
        return NGX_ERROR;
    }

    ngx_memcpy(h->value.data, val, h->value.len);
    return NGX_OK;
}

static void
traction_log_state_transition(ngx_http_request_t *r,
    ngx_http_traction_loc_conf_t *conf, traction_state_e state, double score)
{
    traction_zone_shm_t  *shm;
    ngx_atomic_t          old_state;

    if (conf == NULL || conf->zone == NULL || conf->zone->shm == NULL) {
        return;
    }

    shm = conf->zone->shm;
    old_state = ngx_atomic_fetch_add(&shm->last_state, 0);

    if ((ngx_uint_t) old_state == (ngx_uint_t) state) {
        return;
    }

    if (ngx_atomic_cmp_set(&shm->last_state, old_state, (ngx_atomic_t) state)) {
        ngx_log_error(NGX_LOG_WARN, r->connection->log, 0,
                      "traction: zone \"%V\" state transition %s -> %s "
                      "(score=%.2f)",
                      &conf->zone->name,
                      traction_state_name((traction_state_e) old_state),
                      traction_state_name(state),
                      score);
    }
}

static ngx_uint_t
traction_recovery_allow_rate(ngx_http_traction_loc_conf_t *conf,
                             traction_stats_t *stats)
{
    ngx_uint_t  range;
    double      relative;

    /*
     * Sem amostra na janela o score vale 100, e usar esse 100 para escolher a
     * rampa soltaria 50% de cara. Quando nao se sabe nada, solta o piso: 10%,
     * que serve de sonda e enche a janela para a proxima avaliacao decidir.
     */
    if (stats->requests == 0) {
        return 10;
    }

    if (conf->critical_threshold <= conf->emergency_threshold) {
        return 50;
    }

    range = conf->critical_threshold - conf->emergency_threshold;
    relative = (stats->score - (double) conf->emergency_threshold) /
               (double) range;

    if (relative < 0.33) {
        return 10;
    }

    if (relative < 0.66) {
        return 20;
    }

    return 50;
}

static ngx_flag_t
traction_recovery_should_shed(ngx_http_traction_loc_conf_t *conf,
    traction_zone_shm_t *shm, traction_stats_t *stats)
{
    ngx_uint_t  n;
    ngx_uint_t  allow_rate;

    if (shm == NULL) {
        return 0;
    }

    allow_rate = traction_recovery_allow_rate(conf, stats);

    /*
     * Contador PROPRIO do recovery. Compartilhar um unico shed_counter com o
     * rate_limit do warning fazia as duas taxas se distorcerem quando duas
     * locations da mesma zona estavam em estados diferentes: os dois usos
     * consomem a mesma sequencia com semanticas opostas.
     */
    n = (ngx_uint_t) ngx_atomic_fetch_add(&shm->recovery_counter, 1);

    return (n % 100) >= allow_rate;
}

ngx_int_t
traction_decide(ngx_http_request_t *r, ngx_http_traction_loc_conf_t *conf,
                traction_stats_t *stats)
{
    traction_state_e  state;
    traction_zone_shm_t *shm;
    ngx_uint_t allow_rate;
    double score;

    score = stats->score;
    shm = conf->zone != NULL ? conf->zone->shm : NULL;
    state = traction_get_state(conf, stats, shm);
    traction_log_state_transition(r, conf, state, score);

    if (state == TRACTION_STATE_EMERGENCY) {
        if (conf->zone != NULL) {
            traction_set_retry_after(r, conf->zone->window);
        }
        return NGX_HTTP_SERVICE_UNAVAILABLE;
    }

    if (state == TRACTION_STATE_RECOVERY) {
        if (conf->zone != NULL
            && conf->zone->shm != NULL
            && traction_recovery_should_shed(conf, conf->zone->shm, stats))
        {
            allow_rate = traction_recovery_allow_rate(conf, stats);
            traction_set_retry_after(r, 1);

            ngx_log_error(NGX_LOG_WARN, r->connection->log, 0,
                          "traction: zone \"%V\" recovery shed "
                          "(score=%.2f, allow=%ui%%)",
                          &conf->zone->name, score, allow_rate);

            return NGX_HTTP_TOO_MANY_REQUESTS;
        }

        return NGX_DECLINED;
    }

    if (state == TRACTION_STATE_CRITICAL) {
        traction_set_retry_after(r, 1);
        return NGX_HTTP_TOO_MANY_REQUESTS;
    }

    if (state == TRACTION_STATE_WARNING
        && conf->zone != NULL
        && conf->zone->shm != NULL
        && traction_warning_should_shed(conf, conf->zone->shm))
    {
        traction_set_retry_after(r, 1);

        ngx_log_error(NGX_LOG_WARN, r->connection->log, 0,
                      "traction: zone \"%V\" warning rate_limit shed "
                      "(score=%.2f, reject=%ui%%)",
                      &conf->zone->name, score, conf->warning_reject_rate);

        return NGX_HTTP_TOO_MANY_REQUESTS;
    }

    return NGX_DECLINED;
}
