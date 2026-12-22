#ifndef MULTITAREA_H
#define MULTITAREA_H
#include <stdint.h>

/* Mejora 17 (Clases 13, 14 y 17): multitarea real con Round Robin.
 * La explicación completa está al inicio de multitarea.c */

#define QUANTUM_INICIAL 2      /* en tics de 10 ms: 20 ms por turno */
#define QUANTUM_MAX     50     /* 500 ms */

/* ---------- Planificador ---------- */
void multitarea_init(void);
int  multitarea_activa(void);
void multitarea_apagar(void);          /* solo al detener el sistema por un fallo */

/* Crea un proceso con su propia pila. Devuelve su lugar en la tabla de PCB o -1 */
int  multitarea_crear(const char *nombre, void (*funcion)(void), void *pila, uint32_t bytes);
int  multitarea_matar(int slot);       /* 0 = listo, -1 = no se puede */
int  multitarea_actual(void);          /* quién tiene la CPU ahora */
int  multitarea_ociosa(void);          /* 1 = la CPU la tiene kernel/idle */

/* ---------- Esperar y despertar ---------- */
void multitarea_dormir(uint32_t tics);     /* Ejecución -> Bloqueado, y vuelve en N tics */
void multitarea_esperar_irq(void);         /* hasta el siguiente tic o tecla (reloj_hlt) */
void multitarea_bloquear(void);            /* hasta que alguien llame a despertar */
void multitarea_despertar(int slot);       /* Bloqueado -> Listo */

/* ---------- Lo llaman las interrupciones (reloj.c) ---------- */
void multitarea_tic(void);                 /* IRQ0 */
void multitarea_tecla(void);               /* IRQ1 */

/* ---------- Exclusión mutua: disco, archivos y red ---------- */
int  nucleo_entrar(void);
void nucleo_salir(void);
void nucleo_salir_auto(int *x);

/* Se pone al inicio de una función que usa el disco, los archivos o la red.
 * Entra a la sección crítica y, al terminar la función (por cualquier
 * "return"), sale sola: el atributo cleanup de GCC llama a nucleo_salir_auto. */
#define SECCION_CRITICA \
    int _sc __attribute__((cleanup(nucleo_salir_auto), unused)) = nucleo_entrar()

/* Interrupciones apagadas por un momento (para tocar las colas sin que el
 * reloj se meta en medio). Se devuelve el estado anterior, no siempre "sti". */
static inline uint32_t irq_apagar(void) {
    uint32_t f;
    __asm__ volatile("pushf; pop %0; cli" : "=r"(f) : : "memory");
    return f;
}
static inline void irq_restaurar(uint32_t f) {
    __asm__ volatile("push %0; popf" : : "r"(f) : "memory", "cc");
}

/* ---------- Consola y pantalla ---------- */
void multitarea_cmd(const char *args);     /* multitarea [estado | prueba] */
void multitarea_cmd_quantum(const char *args);
void multitarea_pantalla(void);

#endif
