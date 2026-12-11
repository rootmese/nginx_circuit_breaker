#include <ngx_http.h>
#include "traction_config.h"
#include "traction_metrics.h"
#include "traction_score.h"
#include "traction_decision.h"
#include "traction_state.h"

extern ngx_module_t  ngx_http_traction_control_module;

ngx_int_t
traction_handler(ngx_http_request_t *r)
{
    ngx_http_traction_loc_conf_t  *conf;
    ngx_http_traction_ctx_t       *ctx;
    traction_stats_t               stats;

    conf = ngx_http_get_module_loc_conf(r, ngx_http_traction_control_module);

    if (!conf->enabled || conf->zone == NULL) {
        return NGX_DECLINED;
    }

    if (conf->zone->shm == NULL) {
        ngx_log_error(NGX_LOG_WARN, r->connection->log, 0,
                      "traction: zone \"%V\" shared memory unavailable, "
                      "allowing request", &conf->zone->name);
        return NGX_DECLINED;
    }

    stats = traction_calculate_stats(conf->zone->shm);

    /*
     * Guarda o resultado para o filtro de header nao recalcular a janela
     * inteira na resposta. Se a alocacao falhar, segue sem contexto: o
     * filtro recalcula e a requisicao nao se perde por causa disso.
     */
    ctx = ngx_pcalloc(r->pool, sizeof(ngx_http_traction_ctx_t));
    if (ctx != NULL) {
        ctx->score = stats.score;
        ctx->requests = stats.requests;
        ctx->state = (ngx_uint_t) traction_get_state(conf, &stats,
                                                     conf->zone->shm);
        ctx->evaluated = 1;
        ngx_http_set_ctx(r, ctx, ngx_http_traction_control_module);
    }

    return traction_decide(r, conf, &stats);
}

ngx_int_t
traction_log_handler(ngx_http_request_t *r)
{
    ngx_http_traction_loc_conf_t  *conf;
    ngx_uint_t                     status;
    ngx_time_t                    *tp;
    ngx_msec_int_t                 ms;

    conf = ngx_http_get_module_loc_conf(r, ngx_http_traction_control_module);

    if (!conf->enabled || conf->zone == NULL || conf->zone->shm == NULL) {
        return NGX_DECLINED;
    }

    status = r->headers_out.status;

    if (conf->log_enabled) {
        ngx_log_error(
        NGX_LOG_INFO,
        r->connection->log,
        0,
        "traction: status=%ui upstream=%p",
        status,
        r->upstream);
    }

    if (status == 0 || r->upstream == NULL) {
        return NGX_DECLINED;
    }

    traction_record_request(conf->zone->shm);

    if (status >= NGX_HTTP_INTERNAL_SERVER_ERROR) {
        traction_record_error(conf->zone->shm);
    }

    if (conf->latency_threshold != NGX_CONF_UNSET_MSEC
        && conf->latency_threshold > 0)
    {
        tp = ngx_timeofday();
        ms = (ngx_msec_int_t)
                 ((tp->sec - r->start_sec) * 1000 + (tp->msec - r->start_msec));
        ms = ngx_max(ms, 0);

        if (ms > (ngx_msec_int_t) conf->latency_threshold) {
            traction_record_latency_error(conf->zone->shm);
        }
    }

    return NGX_DECLINED;
}

ngx_int_t
traction_metrics_handler(ngx_http_request_t *r)
{
    ngx_http_traction_loc_conf_t  *conf;
    ngx_http_traction_zone_t      *zone;
    traction_stats_t               stats;
    traction_state_e               state;
    ngx_buf_t                     *b;
    ngx_chain_t                    out;
    ngx_int_t                      rc;
    u_char                        *start;
    u_char                        *end;
    size_t                         len;

    if (r->method != NGX_HTTP_GET && r->method != NGX_HTTP_HEAD) {
        return NGX_HTTP_NOT_ALLOWED;
    }

    rc = ngx_http_discard_request_body(r);
    if (rc != NGX_OK) {
        return rc;
    }

    conf = ngx_http_get_module_loc_conf(r, ngx_http_traction_control_module);

    if (!conf->status_enabled || conf->status_zone == NULL) {
        return NGX_HTTP_NOT_FOUND;
    }

    zone = conf->status_zone;

    if (zone->shm == NULL) {
        return NGX_HTTP_SERVICE_UNAVAILABLE;
    }

    stats = traction_calculate_stats(zone->shm);
    state = traction_get_state(conf, &stats, zone->shm);

    /*
     * 5 metricas. Cada bloco gasta no maximo ~130 bytes de texto fixo mais
     * o nome da zona e o valor; 6 * (nome + 160) cobre com folga, e o
     * ngx_snprintf trunca em vez de estourar se a conta estiver errada.
     */
    len = 6 * (zone->name.len + 160);

    start = ngx_pnalloc(r->pool, len);
    if (start == NULL) {
        return NGX_HTTP_INTERNAL_SERVER_ERROR;
    }

    end = ngx_snprintf(start, len,
        "# HELP traction_requests_total Requests in the current window.\n"
        "# TYPE traction_requests_total gauge\n"
        "traction_requests_total{zone=\"%V\"} %uL\n"
        "# HELP traction_errors_total Upstream 5xx in the current window.\n"
        "# TYPE traction_errors_total gauge\n"
        "traction_errors_total{zone=\"%V\"} %uL\n"
        "# HELP traction_latency_errors_total Requests over the latency threshold.\n"
        "# TYPE traction_latency_errors_total gauge\n"
        "traction_latency_errors_total{zone=\"%V\"} %uL\n"
        "# HELP traction_score Current health score (0-100).\n"
        "# TYPE traction_score gauge\n"
        "traction_score{zone=\"%V\"} %.2f\n"
        "# HELP traction_state Current state (0=normal,1=warning,2=critical,3=emergency,4=recovery).\n"
        "# TYPE traction_state gauge\n"
        "traction_state{zone=\"%V\"} %ui\n",
        &zone->name, stats.requests,
        &zone->name, stats.errors,
        &zone->name, stats.latency_errors,
        &zone->name, stats.score,
        &zone->name, (ngx_uint_t) state);

    len = (size_t) (end - start);

    r->headers_out.status = NGX_HTTP_OK;
    r->headers_out.content_length_n = (off_t) len;
    ngx_str_set(&r->headers_out.content_type, "text/plain; version=0.0.4");
    r->headers_out.content_type_len = r->headers_out.content_type.len;

    rc = ngx_http_send_header(r);
    if (rc == NGX_ERROR || rc > NGX_OK || r->header_only) {
        return rc;
    }

    b = ngx_calloc_buf(r->pool);
    if (b == NULL) {
        return NGX_HTTP_INTERNAL_SERVER_ERROR;
    }

    b->pos = start;
    b->last = start + len;
    b->memory = 1;
    b->last_buf = 1;
    b->last_in_chain = 1;

    out.buf = b;
    out.next = NULL;

    return ngx_http_output_filter(r, &out);
}
