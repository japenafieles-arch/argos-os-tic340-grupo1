/*
 * Mejora 9 (Clase 13: procesos y estados; Clase 17: comunicación entre
 * procesos y sincronización).
 *
 * Semáforos contadores de Dijkstra con cola de espera. Los usa la cola de
 * descargas (descargas.c), que es el problema del productor-consumidor:
 *
 *   vacios = N   cuántos huecos libres quedan en el búfer
 *   llenos = 0   cuántos pedidos esperan ser descargados
 *   mutex  = 1   solo uno a la vez toca los índices del búfer
 *
 * Un proceso que hace wait() y no puede pasar NO se queda dando vueltas
 * (espera activa): su PCB pasa a BLOQUEADO y queda anotado en la cola del
 * semáforo. El planificador ya no le da turno. Cuando otro hace signal(),
 * el primero de la cola pasa a LISTO y en su siguiente turno continúa.
 *
 * Mejora 17: con multitarea apropiativa el reloj podría quitar la CPU a la
 * mitad de un wait() (entre "valor--" y mirar si es negativo). Por eso cada
 * operación apaga las interrupciones mientras dura: así es indivisible.
 */
#include <stdint.h>
#include "semaforo.h"
#include "proc.h"
#include "reloj.h"
#include "multitarea.h"

/* ---------- Bitácora (anillo con las últimas 8 operaciones) ---------- */
static char bit_lineas[SEM_BITACORA][64];
static int  bit_pos = 0, bit_n = 0;

static int s_len(const char *s) { int n = 0; while (s && s[n]) n++; return n; }

static void s_cat(char *d, int *p, int max, const char *s) {
    for (int i = 0; s && s[i] && *p < max - 1; i++) d[(*p)++] = s[i];
    d[*p] = '\0';
}

static void s_num(char *d, int *p, int max, int v) {
    char t[12];
    int n = 0;
    if (v < 0) { if (*p < max - 1) d[(*p)++] = '-'; v = -v; }
    do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v && n < 11);
    while (n > 0 && *p < max - 1) d[(*p)++] = t[--n];
    d[*p] = '\0';
}

void sem_bitacora_anotar(const char *quien, const char *texto) {
    uint32_t f = irq_apagar();
    char *l = bit_lineas[bit_pos];
    int p = 0;
    l[0] = '\0';
    /* Segundos desde el arranque, para ver el orden de los hechos */
    uint32_t t = reloj_ticks() / PIT_HZ;
    s_cat(l, &p, 64, "[");
    s_num(l, &p, 64, (int)(t % 10000u));
    s_cat(l, &p, 64, "s] ");
    s_cat(l, &p, 64, quien);
    s_cat(l, &p, 64, ": ");
    s_cat(l, &p, 64, texto);
    bit_pos = (bit_pos + 1) % SEM_BITACORA;
    if (bit_n < SEM_BITACORA) bit_n++;
    irq_restaurar(f);
}

/* Copia la bitácora de la más vieja a la más nueva. Devuelve cuántas. */
int sem_bitacora_leer(char out[][64], int max) {
    uint32_t f = irq_apagar();
    int n = bit_n < max ? bit_n : max;
    int ini = (bit_pos - n + SEM_BITACORA) % SEM_BITACORA;
    for (int i = 0; i < n; i++) {
        const char *src = bit_lineas[(ini + i) % SEM_BITACORA];
        int k = 0;
        while (src[k] && k < 63) { out[i][k] = src[k]; k++; }
        out[i][k] = '\0';
    }
    irq_restaurar(f);
    return n;
}

/* Anota "wait(vacios) 6 -> 5" o "signal(llenos) 0 -> 1, despierta a ..." */
static void anotar_op(const char *quien, const char *op, const semaforo_t *s, int antes, const char *extra) {
    char t[64];
    int p = 0;
    t[0] = '\0';
    s_cat(t, &p, 64, op);
    s_cat(t, &p, 64, "(");
    s_cat(t, &p, 64, s->nombre);
    s_cat(t, &p, 64, ") ");
    s_num(t, &p, 64, antes);
    s_cat(t, &p, 64, "->");
    s_num(t, &p, 64, s->valor);
    if (extra && s_len(extra) > 0) { s_cat(t, &p, 64, " "); s_cat(t, &p, 64, extra); }
    sem_bitacora_anotar(quien, t);
}

static const char *nombre_slot(int slot) { return proc_nombre_slot(slot); }

/* ---------- Operaciones ---------- */
void sem_iniciar(semaforo_t *s, const char *nombre, int valor) {
    s->nombre = nombre;
    s->valor = valor;
    s->n_espera = 0;
    s->total_wait = 0;
    s->total_signal = 0;
    s->total_bloqueos = 0;
}

int sem_wait(semaforo_t *s, int slot) {
    uint32_t f = irq_apagar();
    int antes = s->valor;
    s->valor--;
    s->total_wait++;
    if (s->valor >= 0) {
        anotar_op(nombre_slot(slot), "wait", s, antes, "pasa");
        irq_restaurar(f);
        return 1;                                   /* había lugar: sigue */
    }
    /* No hay lugar: el proceso se bloquea y entra a la cola (FIFO) */
    if (s->n_espera < SEM_MAX_ESPERA) s->cola[s->n_espera++] = slot;
    s->total_bloqueos++;
    proc_cambiar_estado(slot, PROC_BLOQ);           /* EJECUCIÓN -> BLOQUEADO */
    anotar_op(nombre_slot(slot), "wait", s, antes, "se BLOQUEA");
    irq_restaurar(f);
    return 0;
}

/* Mejora 17: wait() completo. Si no hay lugar, el proceso deja la CPU y no
 * vuelve hasta que otro haga signal(): no pregunta a cada rato. */
void sem_esperar(semaforo_t *s, int slot) {
    uint32_t f = irq_apagar();
    if (!sem_wait(s, slot))
        while (sem_esperando(s, slot)) multitarea_bloquear();
    irq_restaurar(f);
}

int sem_signal(semaforo_t *s, int quien) {
    uint32_t f = irq_apagar();
    int antes = s->valor;
    s->valor++;
    s->total_signal++;
    int despertado = -1;
    if (s->valor <= 0 && s->n_espera > 0) {
        despertado = s->cola[0];                    /* el primero que llegó */
        for (int i = 1; i < s->n_espera; i++) s->cola[i - 1] = s->cola[i];
        s->n_espera--;
        multitarea_despertar(despertado);           /* BLOQUEADO -> LISTO */
    }
    char extra[40];
    int p = 0;
    extra[0] = '\0';
    if (despertado >= 0) { s_cat(extra, &p, 40, "despierta a "); s_cat(extra, &p, 40, nombre_slot(despertado)); }
    anotar_op(nombre_slot(quien), "signal", s, antes, extra);
    irq_restaurar(f);
    return despertado;
}

int sem_esperando(const semaforo_t *s, int slot) {
    for (int i = 0; i < s->n_espera; i++) if (s->cola[i] == slot) return 1;
    return 0;
}

/* El usuario se cansó de esperar (Esc): sale de la cola y se deshace su wait */
void sem_cancelar_espera(semaforo_t *s, int slot) {
    uint32_t f = irq_apagar();
    for (int i = 0; i < s->n_espera; i++) {
        if (s->cola[i] != slot) continue;
        for (int k = i + 1; k < s->n_espera; k++) s->cola[k - 1] = s->cola[k];
        s->n_espera--;
        s->valor++;
        proc_cambiar_estado(slot, PROC_EJEC);
        sem_bitacora_anotar(nombre_slot(slot), "cancela su espera (Esc)");
        break;
    }
    irq_restaurar(f);
}
