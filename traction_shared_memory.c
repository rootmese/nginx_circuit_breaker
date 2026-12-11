#include "traction_shared_memory.h"
#include "traction_config.h"
#include "traction_state.h"

extern ngx_module_t  ngx_http_traction_control_module;

/*
 * A struct da zona NAO pode morar em shm.addr.
 *
 * O nginx inicializa um ngx_slab_pool_t no inicio de todo segmento de
 * shared memory, ANTES de chamar este init. Escrever a struct do modulo em
 * shm.addr sobrescreve esse header -- inclusive o ngx_shmtx do slab. O
 * master, ao tratar a saida de um worker, percorre
 * ngx_cycle->shared_memory e chama ngx_shmtx_force_unlock(&sp->mutex, pid)
 * em cada zona (ngx_unlock_mutexes, src/os/unix/ngx_process.c). Com o
 * header sobrescrito, mtx->lock e um ponteiro vindo dos dados do modulo e o
 * force_unlock escreve nele: SEGV no MASTER.
 *
 * Reproduzido com AddressSanitizer: SEGV em ngx_shmtx_force_unlock
 * (ngx_shmtx.c:155) a partir de ngx_signal_handler, quando um worker sai --
 * isto e, em todo reload.
 *
 * Agora a struct vem do slab (ngx_slab_calloc) e o header fica intacto. O
 * ponteiro mora em shpool->data, que e o lugar que o nginx reserva para o
 * modulo exatamente para isto.
 */
static ngx_int_t
traction_zone_init(ngx_shm_zone_t *shm_zone, void *data)
{
    traction_zone_conf_t  *conf;
    traction_zone_shm_t   *shm;
    ngx_slab_pool_t       *shpool;
    size_t                 size;

    conf = shm_zone->data;

    if (conf == NULL || conf->window == 0) {
        return NGX_ERROR;
    }

    shpool = (ngx_slab_pool_t *) shm_zone->shm.addr;
    size = traction_zone_shm_size(conf->window);

    if (data) {
        /*
         * Reload: o ciclo anterior deixou o ponteiro da struct aqui.
         * Se o layout ou a janela mudou, pede area nova em vez de
         * reinterpretar a antiga -- os offsets nao seriam os mesmos.
         */
        shm = data;

        if (shm->version != TRACTION_SHM_VERSION
            || shm->window != conf->window)
        {
            shm = ngx_slab_calloc(shpool, size);
            if (shm == NULL) {
                ngx_log_error(NGX_LOG_EMERG, shm_zone->shm.log, 0,
                              "traction: not enough shared memory in the "
                              "zone, increase its size");
                return NGX_ERROR;
            }

            shm->version = TRACTION_SHM_VERSION;
            shm->window = conf->window;
            shm->last_state = TRACTION_STATE_NORMAL;

            ngx_log_error(NGX_LOG_NOTICE, shm_zone->shm.log, 0,
                          "traction: zone reinitialized, buckets reset "
                          "(%ui buckets)", conf->window);
        }

        shpool->data = shm;
        shm_zone->data = shm;
        return NGX_OK;
    }

    shm = ngx_slab_calloc(shpool, size);
    if (shm == NULL) {
        ngx_log_error(NGX_LOG_EMERG, shm_zone->shm.log, 0,
                      "traction: not enough shared memory in the zone for "
                      "%ui buckets (%uz bytes), increase its size",
                      conf->window, size);
        return NGX_ERROR;
    }

    shm->version = TRACTION_SHM_VERSION;
    shm->window = conf->window;
    shm->last_state = TRACTION_STATE_NORMAL;

    shpool->data = shm;
    shm_zone->data = shm;

    ngx_log_error(NGX_LOG_NOTICE, shm_zone->shm.log, 0,
                  "traction: zone shared memory ready (%uz bytes, %ui buckets)",
                  size, conf->window);

    return NGX_OK;
}

ngx_int_t
traction_zones_setup(ngx_cycle_t *cycle)
{
    ngx_http_traction_main_conf_t  *tmcf;
    ngx_http_traction_zone_t       *zones;
    ngx_uint_t                      i;

    if (cycle->conf_ctx == NULL) {
        return NGX_OK;
    }

    tmcf = ngx_http_cycle_get_module_main_conf(cycle,
                                               ngx_http_traction_control_module);
    if (tmcf == NULL || tmcf->zones.nelts == 0) {
        return NGX_OK;
    }

    zones = tmcf->zones.elts;

    for (i = 0; i < tmcf->zones.nelts; i++) {
        if (zones[i].shm_zone == NULL) {
            continue;
        }

        zones[i].shm = zones[i].shm_zone->data;

        if (zones[i].shm == NULL) {
            ngx_log_error(NGX_LOG_ALERT, cycle->log, 0,
                          "traction: zone \"%V\" shared memory not initialized",
                          &zones[i].name);
            return NGX_ERROR;
        }
    }

    return NGX_OK;
}

ngx_int_t
traction_zone_register(ngx_conf_t *cf, ngx_http_traction_zone_t *zone,
    size_t size)
{
    ngx_str_t             name;
    size_t                need;
    traction_zone_conf_t  *conf;
    ngx_shm_zone_t       *shm_zone;

    conf = ngx_pcalloc(cf->pool, sizeof(traction_zone_conf_t));
    if (conf == NULL) {
        return NGX_ERROR;
    }

    conf->window = zone->window;
    need = traction_zone_shm_size(zone->window);

    if (size < need) {
        size = need;
    }

    name.len = TRACTION_ZONE_LEN + zone->name.len;
    name.data = ngx_pnalloc(cf->pool, name.len + 1);
    if (name.data == NULL) {
        return NGX_ERROR;
    }

    ngx_snprintf(name.data, name.len + 1, "%s%V", TRACTION_ZONE, &zone->name);

    shm_zone = ngx_shared_memory_add(cf, &name, size,
                                     &ngx_http_traction_control_module);
    if (shm_zone == NULL) {
        return NGX_ERROR;
    }

    shm_zone->data = conf;
    shm_zone->init = traction_zone_init;
    zone->shm_zone = shm_zone;

    return NGX_OK;
}
