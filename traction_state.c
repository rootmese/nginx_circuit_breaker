#include "traction_state.h"

traction_state_e
traction_get_state(ngx_http_traction_loc_conf_t *conf, traction_stats_t *stats,
                   traction_zone_shm_t *shm)
{
    traction_state_e  prev_state = TRACTION_STATE_NORMAL;
    ngx_atomic_t      raw_state;
    double            score;

    if (shm != NULL) {
        raw_state = (ngx_atomic_t) shm->last_state;
        prev_state = (traction_state_e) raw_state;
    }

    score = stats->score;

    /*
     * Janela vazia. Duas causas possiveis e opostas: nao houve trafego, ou
     * o modulo bloqueou tudo e por isso nao ha o que medir. Tratar as duas
     * como score 100 reabria 100% do trafego de uma vez na saida da
     * emergencia -- a oscilacao que o estado RECOVERY existe para evitar e
     * que nunca era alcancado, porque o score pulava de <emergency para 100
     * sem passar pela faixa intermediaria.
     *
     * Sem amostra nao se declara saude: se o estado anterior bloqueava,
     * reabre por RECOVERY, que solta uma fracao e mede o que soltou.
     */
    if (stats->requests == 0) {
        if (prev_state == TRACTION_STATE_EMERGENCY
            || prev_state == TRACTION_STATE_CRITICAL
            || prev_state == TRACTION_STATE_RECOVERY)
        {
            return TRACTION_STATE_RECOVERY;
        }

        return TRACTION_STATE_NORMAL;
    }

    if (score < (double) conf->emergency_threshold) {
        return TRACTION_STATE_EMERGENCY;
    }

    if (score < (double) conf->critical_threshold) {
        if (prev_state == TRACTION_STATE_EMERGENCY
            || prev_state == TRACTION_STATE_RECOVERY)
        {
            return TRACTION_STATE_RECOVERY;
        }

        return TRACTION_STATE_CRITICAL;
    }

    if (score < (double) conf->warning_threshold) {
        return TRACTION_STATE_WARNING;
    }

    return TRACTION_STATE_NORMAL;
}

const char *
traction_state_name(traction_state_e state)
{
    switch (state) {
    case TRACTION_STATE_WARNING:
        return "warning";
    case TRACTION_STATE_CRITICAL:
        return "critical";
    case TRACTION_STATE_EMERGENCY:
        return "emergency";
    case TRACTION_STATE_RECOVERY:
        return "recovery";
    default:
        return "normal";
    }
}
