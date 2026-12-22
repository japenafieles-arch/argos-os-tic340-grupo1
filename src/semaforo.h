#ifndef SEMAFORO_H
#define SEMAFORO_H
#include <stdint.h>

/* Mejora 9 (Clases 13 y 17): semáforos contadores con cola de espera.
 *
 *   wait(S):   S.valor--; si S.valor < 0 el proceso se BLOQUEA y entra a la
 *              cola de espera del semáforo (no gasta CPU).
 *   signal(S): S.valor++; si S.valor <= 0 había alguien esperando: se saca
 *              al primero de la cola y pasa de BLOQUEADO a LISTO.
 *
 * Si valor >= 0 es "cuántos pueden pasar sin esperar"; si es negativo,
 * -valor es cuántos procesos están dormidos en la cola. */

#define SEM_MAX_ESPERA 4

typedef struct {
    const char *nombre;
    int         valor;
    int         cola[SEM_MAX_ESPERA];   /* posición (slot) en la tabla de PCB */
    int         n_espera;
    uint32_t    total_wait;
    uint32_t    total_signal;
    uint32_t    total_bloqueos;
} semaforo_t;

void sem_iniciar(semaforo_t *s, const char *nombre, int valor);
int  sem_wait(semaforo_t *s, int slot);            /* 1 = pasó, 0 = quedó bloqueado */
int  sem_signal(semaforo_t *s, int quien);        /* slot despertado o -1 */
int  sem_esperando(const semaforo_t *s, int slot); /* 1 = sigue en la cola */
void sem_esperar(semaforo_t *s, int slot);        /* wait() que de verdad bloquea (Mejora 17) */
void sem_cancelar_espera(semaforo_t *s, int slot); /* sale de la cola sin pasar */

/* Bitácora de las últimas operaciones (para la pantalla "Ver por dentro") */
#define SEM_BITACORA 8
int  sem_bitacora_leer(char out[][64], int max);
void sem_bitacora_anotar(const char *quien, const char *texto);

#endif
