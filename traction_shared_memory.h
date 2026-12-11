#ifndef TRACTION_SHARED_MEMORY_H
#define TRACTION_SHARED_MEMORY_H

#include <ngx_config.h>
#include <ngx_core.h>
#include <ngx_http.h>

#define TRACTION_WINDOW_MAX      3600
#define TRACTION_WINDOW_DEFAULT  60

#define TRACTION_ZONE            "traction_zone_"
#define TRACTION_ZONE_LEN        (sizeof(TRACTION_ZONE) - 1)

/*
 * Sentinela de rotacao do bucket: epoch com este valor significa "alguem
 * esta zerando este bucket agora". Quem le tem de PULAR o bucket; quem
 * escreve tem de esperar. Nao e um segundo valido.
 */
#define TRACTION_EPOCH_LOCK      ((ngx_atomic_uint_t) -1)

typedef struct {
    ngx_atomic_t  requests;
    ngx_atomic_t  errors;
    ngx_atomic_t  latency_errors;
    ngx_atomic_t  epoch;
} traction_bucket_t;

/*
 * Versao do layout da shared memory. Mudou campo ou ordem? Sobe o numero.
 * O init compara e, se nao casar, zera e reinicializa o segmento em vez de
 * ler os campos no offset errado -- o que aconteceria num reload que
 * reaproveita o segmento do ciclo anterior.
 */
#define TRACTION_SHM_VERSION     2

typedef struct {
    ngx_uint_t         version;
    ngx_uint_t         window;
    ngx_atomic_t       shed_counter;      /* rate_limit do warning */
    ngx_atomic_t       recovery_counter;  /* rampa do recovery */
    ngx_atomic_t       last_state;
    traction_bucket_t  buckets[1];
} traction_zone_shm_t;

typedef struct {
    ngx_uint_t  window;
} traction_zone_conf_t;

/*
 * Forward declaration para evitar dependência circular
 * com traction_config.h
 */
struct ngx_http_traction_zone_s;
typedef struct ngx_http_traction_zone_s ngx_http_traction_zone_t;

/*
 * Tamanho necessário da shared memory para uma janela
 * de N buckets.
 */
#define traction_zone_shm_size(window) \
    (offsetof(traction_zone_shm_t, buckets) + \
     ((window) * sizeof(traction_bucket_t)))

ngx_int_t traction_zone_register(
    ngx_conf_t *cf,
    ngx_http_traction_zone_t *zone,
    size_t size);

ngx_int_t traction_zones_setup(ngx_cycle_t *cycle);

#endif /* TRACTION_SHARED_MEMORY_H */