# Changelog

All notable changes to this project will be documented in this file.
Mais recente primeiro.

## [0.4.3-beta] - 2026-12-11

Correcoes de defeito, todas com reproducao sob nginx 1.31.9 compilado do
fonte. Nenhuma mudanca de diretiva: configuracao existente continua valendo.

### Corrigido

- **O master do nginx morria no `reload`.** A struct da zona era escrita em
  `shm.addr`, por cima do `ngx_slab_pool_t` que o nginx monta no inicio de
  todo segmento de shared memory. Ao tratar a saida de um worker, o master
  percorre as zonas e chama `ngx_shmtx_force_unlock(&sp->mutex, pid)`
  (`ngx_unlock_mutexes`): com o header sobrescrito, `mtx->lock` vinha dos
  dados do modulo e o master escrevia num ponteiro invalido. Medido: SEGV no
  primeiro `nginx -s reload`, deixando workers orfaos servindo sem master.
  A struct agora vem do slab (`ngx_slab_calloc`) e o ponteiro mora em
  `shpool->data`.
- **503 em todo o trafego com a configuracao do proprio README.** O merge de
  `traction_latency_threshold` usava default `0` em vez de
  `NGX_CONF_UNSET_MSEC`, e o teste do handler comparava com `UNSET`. Quem nao
  configurava latencia tinha qualquer requisicao de 1 ms contada como erro de
  latencia: `latency_score` ia a zero, o score final tambem, e o modulo
  entrava em EMERGENCY. Medido: UMA requisicao bem-sucedida bastava para
  `score: 0.00 / state: emergency`.
- **A saida da EMERGENCY reabria 100% do trafego e o estado RECOVERY era
  inalcancavel.** Em emergencia nada chega no upstream, nada e registrado, a
  janela esvazia e `requests == 0` era tratado como score 100, isto e, saude.
  O score pulava de `<emergency` para 100 sem passar pela faixa intermediaria
  que o RECOVERY ocupa. Agora janela vazia nao declara saude: se o estado
  anterior bloqueava, a reabertura e por RECOVERY, com o piso de 10%, e as
  requisicoes soltas servem de amostra. Medido: a transicao registrada passou
  de `emergency -> normal` para `emergency -> recovery`.
- **Rotacao de bucket perdia contagem.** Quem perdia o `cmp_set` da epoch
  incrementava um bucket que o vencedor zerava em seguida, e o zeramento era
  store simples, nao atomico. O que se perde sao requisicoes e erros do
  segundo novo, o que empurra o score para cima. Agora ha sentinela
  (`TRACTION_EPOCH_LOCK`): quem rotaciona marca, zera, publica; quem chega no
  meio espera.
- **Nao compilava.** `traction_metrics_handler` estava commitado como esboco,
  com `stats`, `zone`, `conf`, `len` e `out` sem declaracao, e
  `ngx_http_traction_metrics_cmd` / `traction_metrics_handler` sem declaracao
  no modulo principal. 10 erros de compilacao. O endpoint foi terminado:
  exposicao Prometheus com `requests`, `errors`, `latency_errors`, `score` e
  `state`, `Content-Type: text/plain; version=0.0.4`.
- **`Retry-After` com `h->next` indefinido.** `ngx_list_push` devolve memoria
  nao inicializada e o campo `next` e usado nas listas encadeadas de header
  que o HTTP/2 e o HTTP/3 percorrem. Agora a struct e zerada, como o filtro
  de header ja fazia.
- **Zona pequena demais era aceita.** `traction_zone z 1k window=1` passava e
  o slab do nginx nao se comporta num segmento menor que uma pagina. Minimo
  agora e a struct mais 8 paginas, com erro de configuracao claro.
- **Endpoint de status**: faltava `ngx_http_discard_request_body`, e
  `NGX_DECLINED` (retorno invalido de content handler) era devolvido quando a
  zona nao estava configurada -- agora `404`.
- **`shed_counter` compartilhado** entre o `rate_limit` do warning e a rampa
  do recovery, com semanticas opostas na mesma sequencia. O recovery ganhou
  contador proprio.
- **Custo por requisicao**: a janela era percorrida duas vezes por
  requisicao (PREACCESS e filtro de header) e cada bucket custava 3
  `ngx_atomic_fetch_add(&x, 0)` -- read-modify-write com lock no barramento
  para somar zero. Agora a leitura e direta e o filtro reaproveita o que o
  PREACCESS calculou, via contexto da requisicao. Efeito colateral: o header
  passa a dizer o mesmo estado que decidiu a requisicao.
- Versao da shared memory (`TRACTION_SHM_VERSION`): mudanca de layout agora
  reinicializa o segmento em vez de reler os campos no offset errado.
- `TRACTION_VERSION` dizia `0.1.0-beta` enquanto o README dizia v0.4.2.
  Agora e `0.4.3-beta` e aparece no `/traction/status`.

### Ainda em aberto

- A rampa do recovery nao caminha 10 -> 20 -> 50 por tempo; a fracao sai da
  posicao do score dentro da faixa. Com janela vazia usa o piso de 10%.
- A rotacao do bucket ficou correta no caso dominante, mas zerar em
  lugar nao e livre de corrida por construcao. O conserto definitivo e
  empacotar epoch e contador na mesma palavra atomica.
- A decisao ve apenas requisicao CONCLUIDA (metrica na fase LOG): um upstream
  que comeca a travar fica invisivel ate os timeouts dispararem. Isso limita
  justamente o Latency Score, que existe para pegar servico lento mas vivo.
- O `/traction/status` imprime os limiares da location DELE, nao da location
  protegida. O exemplo do README repete os tres limiares na location do
  status; isso nao e redundancia, e o que evita a leitura errada.

---

## [0.1.0-beta] - 2026-06-02
- Project marked as Beta for wider staging tests.
- Added `TRACTION_VERSION` macro in `traction_config.h`.
- Minor documentation updates in `README.md`.
- Code reviewed: no breaking issues found; recommended further testing under load and review of edge cases (shared memory race conditions and bucket reset logic).

---

## v0.4.2-beta

- Added latency-aware scoring system.
- Health evaluation now combines upstream error rate and response latency.
- Early degradation detection before HTTP 5xx generation.
- Improved protection for overloaded but still responsive services.
- Enhanced recovery decision quality under partial saturation.
- Validated under 92k+ req/sec emergency protection scenario.
- Maintained near-zero overhead during local rejection path.
