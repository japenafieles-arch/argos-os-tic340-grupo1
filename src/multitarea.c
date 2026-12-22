/*
 * Mejora 17: multitarea real (apropiativa) con Round Robin
 *            (Clase 13: PCB, estados y cambio de contexto; Clase 14: cola de
 *             listos, quantum y Round Robin; Clase 17: exclusión mutua).
 *
 * Antes: los procesos de fondo (servidor web y descargas) solo avanzaban
 * cuando el programa en pantalla esperaba algo. Si ese programa se ponía a
 * calcular, todo lo demás se quedaba parado (Clase 14: NO apropiativo).
 *
 * Ahora: cada proceso tiene su propia pila y su PCB, y el reloj (IRQ0, 100
 * veces por segundo) le quita la CPU al que ya gastó su quantum:
 *
 *   IRQ0 -> irq_comun guarda EAX..EDI en la pila del proceso (cpu.s)
 *        -> irq_manejador() avisa al PIC (EOI) y llama a multitarea_tic()
 *        -> ¿se acabó el quantum? Ejecución -> Listo, al final de la cola
 *        -> planificar() saca al primero de la cola de listos
 *        -> ctx_switch() guarda ESP en el PCB viejo y carga el del nuevo
 *        -> popa + iret: la CPU sigue en OTRO proceso
 *
 * Partes de este archivo:
 *   1. Cola de listos y despachador
 *   2. El reloj: quantum y despertar a los que duermen
 *   3. Dormir, bloquear y despertar
 *   4. Exclusión mutua para el disco, los archivos y la red
 *   5. Consola: multitarea estado, multitarea prueba, quantum
 *   6. Pantalla en vivo con la línea de tiempo (Gantt real)
 */
#include "multitarea.h"
#include "proc.h"
#include "reloj.h"
#include "teclado.h"

extern void kprint(const char *s);
extern void kputc(char c);
extern void kset_color(uint8_t c);
extern void kprint_dec(uint32_t v);
extern void kprint_pad(const char *s, int ancho);
extern void kclear(void);
extern void kvga_texto_en(int x, int y, uint8_t color, const char *s);
extern void kvga_put_cell(int x, int y, uint8_t ch, uint8_t color);
extern void kvga_barra_titulo(const char *t);
extern void kvga_limpiar_area(int y_ini, int y_fin, uint8_t color);
extern void kvga_cursor_visible(int vis);
extern uint8_t kcol_fondo(void);
extern uint8_t kcol_barra(void);
extern uint8_t kcol_acento(void);
extern uint8_t kcol_titulo(void);
extern uint8_t kcol_ok(void);
extern uint8_t kcol_aviso(void);
extern uint8_t kcol_tenue(void);
extern uint8_t kcol_dato(void);
extern void ctx_switch(uint32_t *old_esp, uint32_t new_esp);   /* cpu.s */

/* ======================================================================
 *  PARTE 1: cola de listos y despachador
 * ====================================================================== */

/* Por qué no está en la cola de listos */
enum { E_LIBRE = 0, E_ACTIVO, E_DURMIENDO, E_BLOQUEADO, E_ESPERA_NUCLEO };

/* Lo que el planificador necesita además del PCB (que está en proc.c) */
typedef struct {
    uint8_t   espera;           /* E_... */
    uint32_t  despertar;        /* E_DURMIENDO: en qué tic se despierta */
    void    (*funcion)(void);
    uint32_t *pila;             /* fondo de su pila (0 = la pila de boot.s) */
    uint32_t  pila_bytes;
    uint64_t  ciclos;           /* ciclos de CPU usados (contador TSC) */
    uint32_t  resto;            /* ciclos que aún no completan un tic */
} hilo_t;

#define MARCA_PILA 0xA5A5A5A5u  /* relleno: sirve para saber cuánta pila se usó */

static hilo_t   hilos[MAX_PROCS];
static volatile int activa = 0;
static volatile int actual = PROC_SLOT_SHELL;

static int      cola[MAX_PROCS];        /* cola de listos: circular, FIFO */
static int      cola_ini = 0, cola_n = 0;

static int      quantum = QUANTUM_INICIAL;
static int      quantum_resta = QUANTUM_INICIAL;
static uint32_t total_cambios = 0;      /* cambios de contexto */
static uint32_t total_expulsados = 0;   /* veces que el reloj quitó la CPU */
static uint32_t total_esperas_nucleo = 0;

static uint32_t tsc_ultimo = 0;
static uint32_t ciclos_por_tic = 0;

/* Quién tuvo la CPU en cada uno de los últimos tics (para el Gantt) */
#define LINEA_N 74
static uint8_t  linea[LINEA_N];
static int      linea_pos = 0;

static inline uint32_t leer_tsc(void) {
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return lo;
}

static void cola_poner(int slot) {
    cola[(cola_ini + cola_n) % MAX_PROCS] = slot;
    cola_n++;
}

static int cola_sacar(void) {
    if (cola_n == 0) return -1;
    int s = cola[cola_ini];
    cola_ini = (cola_ini + 1) % MAX_PROCS;
    cola_n--;
    return s;
}

static void cola_quitar(int slot) {
    int n = cola_n;
    for (int i = 0; i < n; i++) {
        int s = cola_sacar();
        if (s != slot) cola_poner(s);
    }
}

/* Suma al proceso actual los ciclos que usó desde la última vez */
static void contabilizar(void) {
    uint32_t ahora = leer_tsc();
    uint32_t usados = ahora - tsc_ultimo;
    tsc_ultimo = ahora;
    hilo_t *h = &hilos[actual];
    h->ciclos += usados;
    if (!ciclos_por_tic) return;
    h->resto += usados;
    if (h->resto < usados) h->resto = usados;      /* la VM estuvo en pausa */
    while (h->resto >= ciclos_por_tic) {
        h->resto -= ciclos_por_tic;
        proc_pcb(actual)->tics_cpu++;
    }
}

/* Una pila desbordada pisa en silencio otras variables: mejor detenerse.
 * Se mira si ESP ya bajó del fondo de la pila y si alguien borró las marcas
 * del fondo (se desbordó un momento y volvió a subir). */
static void revisar_pila(int slot) {
    const hilo_t *h = &hilos[slot];
    if (!h->pila) return;
    uint32_t esp;
    __asm__ volatile("mov %%esp, %0" : "=r"(esp));
    int bien = esp > (uint32_t)h->pila;
    for (int i = 0; i < 16; i++) if (h->pila[i] != MARCA_PILA) bien = 0;
    if (bien) return;
    multitarea_apagar();
    kset_color(0x4F);
    kprint("\n La pila del proceso "); kprint(proc_nombre_slot(slot)); kprint(" se desbordó.");
    __asm__ volatile("ud2");                       /* mem.c: guarda y se detiene */
}

/* El planificador decide QUIÉN sigue; el despachador (ctx_switch) lo pone en
 * la CPU. Se llama con las interrupciones apagadas y con el proceso actual
 * ya anotado donde corresponda (cola de listos, durmiendo o bloqueado). */
static void planificar(void) {
    int viejo = actual;
    int nuevo = cola_sacar();
    if (nuevo < 0) nuevo = PROC_SLOT_IDLE;         /* nadie listo: descansar */

    contabilizar();
    quantum_resta = quantum;
    pcb_t *pn = proc_pcb(nuevo);
    pn->estado = PROC_EJEC;                        /* LISTO -> EJECUCIÓN */
    if (nuevo == viejo) return;

    revisar_pila(viejo);
    pn->cambios_ctx++;
    total_cambios++;
    actual = nuevo;
    ctx_switch(&proc_pcb(viejo)->esp, pn->esp);
    /* Aquí se sigue cuando a "viejo" le vuelva a tocar la CPU */
}

/* Primera vez que un proceso recibe la CPU */
static void hilo_inicio(void) {
    __asm__ volatile("sti");
    hilos[actual].funcion();
    irq_apagar();                                  /* la función terminó */
    hilos[actual].espera = E_LIBRE;
    proc_pcb(actual)->estado = PROC_TERM;
    planificar();                                  /* no vuelve nunca */
}

static void preparar_hilo(int slot, void (*funcion)(void), void *pila, uint32_t bytes) {
    hilo_t *h = &hilos[slot];
    uint32_t n = bytes / 4u;
    uint32_t *p = (uint32_t *)pila;
    for (uint32_t i = 0; i < n; i++) p[i] = MARCA_PILA;

    /* La pila queda como si el proceso ya hubiera pasado por ctx_switch():
     * al restaurarla se sacan EDI, ESI, EBX, EBP y se "vuelve" a hilo_inicio */
    uint32_t *sp = p + n;
    *--sp = 0;                                     /* hilo_inicio no regresa */
    *--sp = (uint32_t)hilo_inicio;
    *--sp = 0;                                     /* ebp */
    *--sp = 0;                                     /* ebx */
    *--sp = 0;                                     /* esi */
    *--sp = 0;                                     /* edi */

    h->funcion = funcion;
    h->pila = p;
    h->pila_bytes = n * 4u;
    h->ciclos = 0;
    h->resto = 0;
    h->espera = E_ACTIVO;
    pcb_t *pcb = proc_pcb(slot);
    pcb->esp = (uint32_t)sp;
    pcb->eip = (uint32_t)funcion;
}

int multitarea_crear(const char *nombre, void (*funcion)(void), void *pila, uint32_t bytes) {
    uint32_t f = irq_apagar();
    int slot = activa ? proc_fondo_crear(nombre) : -1;     /* PCB en estado NUEVO */
    if (slot >= 0) {
        preparar_hilo(slot, funcion, pila, bytes);
        proc_pcb(slot)->estado = PROC_LISTO;               /* NUEVO -> LISTO */
        cola_poner(slot);
    }
    irq_restaurar(f);
    return slot;
}

/* El proceso ocioso: corre solo cuando no hay nadie más. Con hlt la CPU se
 * duerme hasta la siguiente interrupción y no gasta energía. */
static uint8_t pila_ocioso[2048] __attribute__((aligned(16)));
static void proceso_ocioso(void) {
    for (;;) __asm__ volatile("sti; hlt");
}

void multitarea_init(void) {
    /* Medir cuántos ciclos de CPU hay en un tic (promedio de 20 tics) */
    uint32_t t = reloj_ticks();
    while (reloj_ticks() == t) __asm__ volatile("hlt");
    t = reloj_ticks();
    uint32_t c0 = leer_tsc();
    while (reloj_ticks() - t < 20u) __asm__ volatile("hlt");
    ciclos_por_tic = (leer_tsc() - c0) / 20u;
    if (ciclos_por_tic < 1000u) ciclos_por_tic = 1000u;

    uint32_t f = irq_apagar();
    for (int i = 0; i < LINEA_N; i++) linea[i] = PROC_SLOT_IDLE;
    /* kernel/idle: no va a la cola, planificar() lo usa si está vacía */
    preparar_hilo(PROC_SLOT_IDLE, proceso_ocioso, pila_ocioso, sizeof(pila_ocioso));
    proc_pcb(PROC_SLOT_IDLE)->estado = PROC_LISTO;
    /* La shell es lo que está corriendo ahora, con la pila de boot.s */
    hilos[PROC_SLOT_SHELL].espera = E_ACTIVO;
    proc_pcb(PROC_SLOT_SHELL)->estado = PROC_EJEC;
    actual = PROC_SLOT_SHELL;
    tsc_ultimo = leer_tsc();
    activa = 1;
    irq_restaurar(f);
}

int  multitarea_activa(void) { return activa; }
int  multitarea_actual(void) { return actual; }
int  multitarea_ociosa(void) { return activa && actual == PROC_SLOT_IDLE; }

/* Al detener el sistema por un fallo: nadie más recibe la CPU y las
 * secciones críticas dejan de esperar (para el guardado de emergencia). */
void multitarea_apagar(void) { activa = 0; }

/* ======================================================================
 *  PARTE 2: el reloj (IRQ0) y el teclado (IRQ1)
 * ====================================================================== */

void multitarea_despertar(int slot) {
    uint32_t f = irq_apagar();
    if (slot >= 0 && slot < MAX_PROCS &&
        (hilos[slot].espera == E_DURMIENDO || hilos[slot].espera == E_BLOQUEADO)) {
        hilos[slot].espera = E_ACTIVO;
        proc_pcb(slot)->estado = PROC_LISTO;               /* BLOQUEADO -> LISTO */
        cola_poner(slot);
    }
    irq_restaurar(f);
}

/* Si la CPU estaba descansando y ya hay alguien listo, no se espera al tic */
static void salir_de_ocioso(void) {
    if (actual != PROC_SLOT_IDLE || cola_n == 0) return;
    proc_pcb(PROC_SLOT_IDLE)->estado = PROC_LISTO;
    planificar();
}

/* 100 veces por segundo, dentro de la IRQ0 y después del EOI */
void multitarea_tic(void) {
    if (!activa) return;
    contabilizar();
    linea[linea_pos] = (uint8_t)actual;
    linea_pos = (linea_pos + 1) % LINEA_N;

    /* 1) Despertar a los que ya cumplieron su tiempo. Entran a la cola ANTES
     *    que el expulsado, como en el ejemplo de la Clase 14. */
    uint32_t ahora = reloj_ticks();
    for (int i = 0; i < MAX_PROCS; i++)
        if (hilos[i].espera == E_DURMIENDO && (int32_t)(ahora - hilos[i].despertar) >= 0)
            multitarea_despertar(i);

    if (actual == PROC_SLOT_IDLE) { salir_de_ocioso(); return; }

    /* 2) ¿Se acabó el quantum? */
    if (--quantum_resta > 0) return;
    quantum_resta = quantum;
    if (cola_n == 0) return;                       /* está solo: sigue él */
    proc_pcb(actual)->estado = PROC_LISTO;         /* EJECUCIÓN -> LISTO */
    cola_poner(actual);                            /* al final de la cola */
    total_expulsados++;
    planificar();
}

/* Llegó una tecla: la shell deja de dormir sin esperar al siguiente tic */
void multitarea_tecla(void) {
    if (!activa) return;
    if (hilos[PROC_SLOT_SHELL].espera == E_DURMIENDO) multitarea_despertar(PROC_SLOT_SHELL);
    salir_de_ocioso();
}

/* ======================================================================
 *  PARTE 3: dormir y bloquear
 * ====================================================================== */

/* El proceso actual deja la CPU por la razón "por_que" */
static void soltar_cpu(uint8_t por_que) {
    hilos[actual].espera = por_que;
    proc_pcb(actual)->estado = PROC_BLOQ;          /* EJECUCIÓN -> BLOQUEADO */
    planificar();
}

void multitarea_dormir(uint32_t tics) {
    if (!activa) { __asm__ volatile("hlt"); return; }
    uint32_t f = irq_apagar();
    hilos[actual].despertar = reloj_ticks() + (tics ? tics : 1u);
    soltar_cpu(E_DURMIENDO);
    irq_restaurar(f);
}

/* Quien llama apagó las interrupciones ANTES de comprobar que debe esperar;
 * si no, el aviso podría llegar justo entre la comprobación y el bloqueo. */
void multitarea_bloquear(void) {
    if (!activa) return;
    uint32_t f = irq_apagar();
    soltar_cpu(E_BLOQUEADO);
    irq_restaurar(f);
}

/* ======================================================================
 *  PARTE 4: exclusión mutua para el disco, los archivos y la red
 *
 *  El reloj puede quitar la CPU en cualquier instrucción. Si la shell está a
 *  la mitad de escribir la FAT y entra el proceso de descargas a guardar un
 *  archivo, el disco queda dañado: eso es una condición de carrera. Por eso
 *  esas partes son secciones críticas protegidas por UN mutex, "núcleo":
 *
 *    - Si está libre, el proceso entra y queda como dueño.
 *    - Si lo tiene otro, el proceso se BLOQUEA en una cola (sin gastar CPU).
 *    - Al salir, el dueño se lo entrega al primero de la cola.
 *    - El dueño puede volver a entrar (una función de archivos llama a otra):
 *      se cuenta la profundidad y se libera al salir de la primera.
 *
 *  Se usa un solo mutex, y no uno para el disco y otro para la red, para que
 *  no pueda haber interbloqueo (dos procesos esperándose el uno al otro).
 *
 *  Calcular, dibujar la pantalla, jugar o escribir en el editor queda FUERA
 *  del mutex: ahí el Round Robin reparte la CPU con libertad.
 * ====================================================================== */
static volatile int nuc_dueno = -1;
static int nuc_prof = 0;
static int nuc_cola[MAX_PROCS];
static int nuc_n = 0;

static void nucleo_tomar(void) {                   /* con interrupciones apagadas */
    if (nuc_dueno < 0) { nuc_dueno = actual; return; }
    nuc_cola[nuc_n++] = actual;
    total_esperas_nucleo++;
    soltar_cpu(E_ESPERA_NUCLEO);
    /* Al volver, nucleo_soltar() ya lo puso como dueño */
}

static void nucleo_soltar(void) {                  /* con interrupciones apagadas */
    nuc_dueno = -1;
    if (nuc_n == 0) return;
    int sig = nuc_cola[0];
    for (int i = 1; i < nuc_n; i++) nuc_cola[i - 1] = nuc_cola[i];
    nuc_n--;
    nuc_dueno = sig;
    hilos[sig].espera = E_ACTIVO;
    proc_pcb(sig)->estado = PROC_LISTO;
    cola_poner(sig);
}

int nucleo_entrar(void) {
    if (!activa) return 1;
    uint32_t f = irq_apagar();
    if (nuc_dueno == actual) nuc_prof++;
    else { nucleo_tomar(); nuc_prof = 1; }
    irq_restaurar(f);
    return 1;
}

void nucleo_salir(void) {
    if (!activa) return;
    uint32_t f = irq_apagar();
    if (nuc_dueno == actual && --nuc_prof == 0) nucleo_soltar();
    irq_restaurar(f);
}

void nucleo_salir_auto(int *x) { (void)x; nucleo_salir(); }

/* reloj_hlt() llega aquí: esperar el siguiente tic o una tecla.
 *
 * Si la shell espera dentro de una sección crítica (por ejemplo, el editor
 * esperando una tecla), la suelta mientras duerme y la retoma al despertar;
 * si no, nadie más podría usar el disco. Un proceso de fondo NO la suelta:
 * así termina su paso completo sin que la shell cambie nada a la mitad. */
void multitarea_esperar_irq(void) {
    uint32_t f = irq_apagar();
    int prof = 0;
    if (actual == PROC_SLOT_SHELL && nuc_dueno == actual) {
        prof = nuc_prof;
        nucleo_soltar();
    }
    hilos[actual].despertar = reloj_ticks() + 1u;
    soltar_cpu(E_DURMIENDO);
    if (prof) { nucleo_tomar(); nuc_prof = prof; }
    irq_restaurar(f);
}

int multitarea_matar(int slot) {
    uint32_t f = irq_apagar();
    int r = -1;
    if (slot >= PROC_FONDO_PRIMERO && slot < MAX_PROCS && slot != actual &&
        slot != nuc_dueno && hilos[slot].espera != E_ESPERA_NUCLEO) {
        cola_quitar(slot);
        hilos[slot].espera = E_LIBRE;
        proc_pcb(slot)->estado = PROC_TERM;
        r = 0;
    }
    irq_restaurar(f);
    return r;
}

/* ======================================================================
 *  PARTE 5: procesos de cálculo y consola
 * ====================================================================== */

/* Procesos de demostración: calculan números primos sin parar y NUNCA
 * sueltan la CPU por su cuenta. Solo el reloj puede quitársela. */
#define CALC_MAX 4
static uint8_t  calc_pila[CALC_MAX][4096] __attribute__((aligned(16)));
static int      calc_slot[CALC_MAX] = { -1, -1, -1, -1 };
static volatile uint32_t calc_primos[CALC_MAX];

static int es_primo(uint32_t n) {
    for (uint32_t d = 2; d * d <= n; d++) if (n % d == 0) return 0;
    return n >= 2;
}

static void proceso_calculo(void) {
    int yo = 0;
    for (int i = 0; i < CALC_MAX; i++) if (calc_slot[i] == actual) yo = i;
    for (uint32_t n = 2; ; n++) {
        if (es_primo(n)) calc_primos[yo]++;
        if (n > 200000u) n = 1;
    }
}

static int calc_agregar(void) {
    static const char * const nombres[CALC_MAX] = { "calculo_A", "calculo_B", "calculo_C", "calculo_D" };
    for (int i = 0; i < CALC_MAX; i++) {
        if (calc_slot[i] >= 0) continue;
        calc_primos[i] = 0;
        uint32_t f = irq_apagar();                 /* que no corra antes de anotar su slot */
        calc_slot[i] = multitarea_crear(nombres[i], proceso_calculo, calc_pila[i], sizeof(calc_pila[i]));
        irq_restaurar(f);
        return calc_slot[i] >= 0;
    }
    return 0;
}

static int calc_quitar(void) {
    for (int i = CALC_MAX - 1; i >= 0; i--) {
        if (calc_slot[i] < 0) continue;
        if (multitarea_matar(calc_slot[i]) != 0) return 0;
        proc_fondo_liberar(calc_slot[i]);
        calc_slot[i] = -1;
        return 1;
    }
    return 0;
}

static int calc_cuantos(void) {
    int n = 0;
    for (int i = 0; i < CALC_MAX; i++) if (calc_slot[i] >= 0) n++;
    return n;
}

static int t_igual(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static uint32_t pila_usada(int slot) {
    const hilo_t *h = &hilos[slot];
    if (!h->pila) return 0;
    uint32_t libre = 0;
    while (libre < h->pila_bytes / 4u && h->pila[libre] == MARCA_PILA) libre++;
    return h->pila_bytes - libre * 4u;
}

void multitarea_cmd_quantum(const char *args) {
    while (*args == ' ') args++;
    if (*args) {
        uint32_t ms = 0;
        while (*args >= '0' && *args <= '9' && ms < 100000u) ms = ms * 10u + (uint32_t)(*args++ - '0');
        while (*args == ' ') args++;
        if ((*args && !t_igual(args, "ms")) || ms < 10u || ms > QUANTUM_MAX * 10u) {
            kprint("Uso: quantum <ms>   (de 10 a 500, en pasos de 10; ej: quantum 50)\n");
            return;
        }
        quantum = (int)(ms / 10u);
    }
    kprint("Quantum: "); kset_color(0x0F); kprint_dec((uint32_t)quantum * 10u); kprint(" ms");
    kset_color(0x07); kprint(" ("); kprint_dec((uint32_t)quantum);
    kprint(quantum == 1 ? " tic de la IRQ0)\n" : " tics de la IRQ0)\n");
}

static void cmd_estado(void) {
    kset_color(0x0D); kprint("=== Multitarea apropiativa (Round Robin) ===\n");
    kset_color(0x07);
    kprint("  "); multitarea_cmd_quantum("");
    kprint("  Cambios de contexto     : "); kprint_dec(total_cambios); kprint("\n");
    kprint("  Expulsados por el reloj : "); kprint_dec(total_expulsados); kprint("\n");
    kprint("  Esperas por el mutex    : "); kprint_dec(total_esperas_nucleo); kprint("\n");
    kset_color(0x0B); kprint("  PID  PROCESO        TICS CPU  TURNOS    PILA USADA\n");
    for (int i = 0; i < MAX_PROCS; i++) {
        if (hilos[i].espera == E_LIBRE) continue;
        const pcb_t *p = proc_pcb(i);
        kset_color(0x07);
        kprint("  ");
        if (p->pid < 100) kputc(' ');
        if (p->pid < 10) kputc(' ');
        kprint_dec(p->pid); kprint("  "); kprint_pad(p->nombre, 15);
        kprint_dec(p->tics_cpu);
        for (uint32_t v = p->tics_cpu, a = 1; a < 10; a++) { if (v < 10) kputc(' '); else v /= 10; }
        kprint_dec(p->cambios_ctx);
        for (uint32_t v = p->cambios_ctx, a = 1; a < 10; a++) { if (v < 10) kputc(' '); else v /= 10; }
        if (hilos[i].pila) {
            kprint_dec(pila_usada(i)); kprint(" de "); kprint_dec(hilos[i].pila_bytes); kprint(" B");
        } else kprint("la de arranque (32 KB)");
        kprint("\n");
    }
    kset_color(0x08); kprint("  En vivo: multitarea   |   Cambiar el turno: quantum <ms>\n");
    kset_color(0x07);
}

/* La shell calcula 10 segundos SIN descansar (nunca llama a reloj_hlt).
 * Antes eso congelaba el servidor web y las descargas; ahora siguen. */
static void cmd_prueba(void) {
    kprint("Calculando primos 10 segundos sin soltar la CPU (Esc para cortar)...\n");
    kprint("Mientras tanto abre http://localhost:47880/ en Windows si el servidor está encendido.\n");
    uint32_t cambios = total_cambios, expulsados = total_expulsados;
    uint32_t t0 = reloj_ticks(), primos = 0;
    teclado_senal_armar();
    for (uint32_t n = 2; reloj_ticks() - t0 < 1000u && !teclado_senal_recibida(); n++)
        if (es_primo(n)) primos++;
    teclado_senal_desarmar();
    kset_color(0x0A); kprint("Listo: "); kset_color(0x07);
    kprint_dec(primos); kprint(" primos en "); kprint_dec((reloj_ticks() - t0) / 100u); kprint(" s. En ese tiempo hubo ");
    kprint_dec(total_cambios - cambios); kprint(" cambios de contexto\ny el reloj le quitó la CPU a alguien ");
    kprint_dec(total_expulsados - expulsados); kprint(" veces.\n");
}

void multitarea_cmd(const char *args) {
    while (*args == ' ') args++;
    if (!*args) { multitarea_pantalla(); kclear(); return; }
    if (t_igual(args, "estado")) { cmd_estado(); return; }
    if (t_igual(args, "prueba")) { cmd_prueba(); return; }
    kprint("Uso: multitarea           pantalla en vivo con procesos de cálculo\n");
    kprint("     multitarea estado    turnos, cambios de contexto y pila de cada proceso\n");
    kprint("     multitarea prueba    10 s de cálculo sin soltar la CPU\n");
    kprint("     quantum [ms]         ver o cambiar el turno del Round Robin\n");
}

/* ======================================================================
 *  PARTE 6: pantalla en vivo
 * ====================================================================== */
static void t_num(uint32_t v, char *out) {
    char t[12]; int n = 0;
    do { t[n++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    for (int i = 0; i < n; i++) out[i] = t[n - 1 - i];
    out[n] = '\0';
}

static int poner_num(int x, int y, uint8_t color, uint32_t v) {
    char t[12];
    t_num(v, t);
    kvga_texto_en(x, y, color, t);
    int n = 0;
    while (t[n]) n++;
    return x + n;
}

/* Letra y color de cada proceso en la línea de tiempo */
static char letra_de(int slot, uint8_t *color) {
    static const uint8_t col_calc[CALC_MAX] = { 0x1F, 0x4F, 0x2F, 0x5F };
    for (int i = 0; i < CALC_MAX; i++)
        if (calc_slot[i] == slot) { *color = col_calc[i]; return (char)('A' + i); }
    if (slot == PROC_SLOT_IDLE)  { *color = 0x08; return '.'; }
    if (slot == PROC_SLOT_SHELL) { *color = 0x30; return 'S'; }
    *color = 0x60;
    return proc_nombre_slot(slot)[0] == 's' ? 'W' : 'd';     /* servidor web / descargas */
}

static const char *estado_txt(uint8_t e) {
    switch (e) {
        case PROC_LISTO: return "Listo";
        case PROC_EJEC:  return "Ejecución";
        case PROC_BLOQ:  return "Bloqueado";
        default:         return "Terminado";
    }
}

static uint32_t antes_k[MAX_PROCS];      /* ciclos/1024 en el dibujo anterior */
static uint8_t  pct[MAX_PROCS];

static void medir_porcentajes(void) {
    uint32_t dif[MAX_PROCS], total = 0;
    uint32_t f = irq_apagar();
    contabilizar();
    for (int i = 0; i < MAX_PROCS; i++) {
        uint32_t k = (uint32_t)(hilos[i].ciclos >> 10);
        dif[i] = hilos[i].espera == E_LIBRE ? 0 : k - antes_k[i];
        antes_k[i] = k;
        total += dif[i];
    }
    irq_restaurar(f);
    for (int i = 0; i < MAX_PROCS; i++)
        pct[i] = total >= 100u ? (uint8_t)(dif[i] / (total / 100u) > 100u ? 100u : dif[i] / (total / 100u)) : 0;
}

static void dibujar(void) {
    static int      orden[MAX_PROCS];
    static uint8_t  tl[LINEA_N];
    static pcb_t    pc[MAX_PROCS];
    static uint8_t  vivo[MAX_PROCS];

    /* Copiar todo de una vez para que la foto sea coherente */
    uint32_t f = irq_apagar();
    int nc = cola_n;
    for (int i = 0; i < nc; i++) orden[i] = cola[(cola_ini + i) % MAX_PROCS];
    for (int i = 0; i < LINEA_N; i++) tl[i] = linea[(linea_pos + i) % LINEA_N];
    for (int i = 0; i < MAX_PROCS; i++) { pc[i] = *proc_pcb(i); vivo[i] = hilos[i].espera != E_LIBRE; }
    irq_restaurar(f);

    kvga_barra_titulo("ARGOS - MULTITAREA EN VIVO (ROUND ROBIN)");
    kvga_limpiar_area(1, 23, kcol_fondo());

    kvga_texto_en(2, 2, kcol_titulo(), "Quantum:");
    int x = poner_num(11, 2, kcol_dato(), (uint32_t)quantum * 10u);
    kvga_texto_en(x, 2, kcol_dato(), " ms");
    kvga_texto_en(20, 2, kcol_titulo(), "Cambios de contexto:");
    poner_num(41, 2, kcol_dato(), total_cambios);
    kvga_texto_en(51, 2, kcol_titulo(), "Expulsados:");
    poner_num(63, 2, kcol_dato(), total_expulsados);

    kvga_texto_en(2, 4, kcol_acento(), "   PID  PROCESO        ESTADO      USO DE CPU                TURNOS   PRIMOS");
    int y = 5;
    for (int i = 0; i < MAX_PROCS && y < 13; i++) {
        if (!vivo[i]) continue;
        uint8_t col;
        char l[2] = { letra_de(i, &col), '\0' };
        kvga_texto_en(2, y, col, l);
        poner_num(5, y, kcol_dato(), pc[i].pid);
        kvga_texto_en(10, y, kcol_dato(), pc[i].nombre);
        kvga_texto_en(25, y, pc[i].estado == PROC_EJEC ? kcol_ok() : (pc[i].estado == PROC_LISTO ? kcol_acento() : kcol_aviso()),
                      estado_txt(pc[i].estado));
        for (int b = 0; b < 20; b++)
            kvga_put_cell(37 + b, y, b < (pct[i] + 2) / 5 ? 0xDB : 0xB0, i == PROC_SLOT_IDLE ? kcol_tenue() : kcol_ok());
        int xp = poner_num(58, y, kcol_dato(), pct[i]);
        kvga_texto_en(xp, y, kcol_dato(), "%");
        poner_num(63, y, kcol_fondo(), pc[i].cambios_ctx);
        for (int c = 0; c < CALC_MAX; c++)
            if (calc_slot[c] == i) poner_num(72, y, kcol_fondo(), calc_primos[c]);
        y++;
    }

    kvga_texto_en(2, 14, kcol_titulo(), "Línea de tiempo: quién tuvo la CPU en cada tic de 10 ms (nuevo: derecha)");
    for (int i = 0; i < LINEA_N; i++) {
        uint8_t col;
        char l = letra_de(tl[i], &col);
        kvga_put_cell(3 + i, 15, (uint8_t)l, col);
        kvga_put_cell(3 + i, 16, ' ', tl[i] == PROC_SLOT_IDLE ? kcol_fondo() : col);
    }

    kvga_texto_en(2, 18, kcol_titulo(), "Cola de listos:");
    x = 18;
    if (nc == 0) kvga_texto_en(x, 18, kcol_tenue(), "vacía (nadie más quiere la CPU)");
    for (int i = 0; i < nc && x < 64; i++) {
        uint8_t col;
        char l[2] = { letra_de(orden[i], &col), '\0' };
        kvga_texto_en(x, 18, col, l);
        kvga_texto_en(x + 2, 18, kcol_fondo(), i + 1 < nc ? "->" : "");
        x += 5;
    }

    if (calc_cuantos() == 0)
        kvga_texto_en(2, 20, kcol_fondo(), "Pulsa N para crear procesos que calculan sin parar y mira cómo se turnan.");
    else {
        kvga_texto_en(2, 20, kcol_fondo(), "Los procesos de cálculo nunca sueltan la CPU: el reloj (IRQ0) se la quita");
        kvga_texto_en(2, 21, kcol_fondo(), "al acabar su quantum y van al final de la cola. S es la shell (esta pantalla).");
    }

    char v[81];
    for (int i = 0; i < 80; i++) v[i] = ' ';
    v[80] = '\0';
    kvga_texto_en(0, 24, kcol_barra(), v);
    kvga_texto_en(1, 24, kcol_barra(), "N: Nuevo proceso | X: Terminar uno | + / -: Cambiar el quantum | ESC: Volver");
}

void multitarea_pantalla(void) {
    kvga_cursor_visible(0);
    medir_porcentajes();
    dibujar();
    uint32_t ult = reloj_ticks();
    while (1) {
        int k = teclado_poll_key();
        if (k == KEY_ESC || k == 'q' || k == 'Q') break;
        if (k == 'n' || k == 'N') calc_agregar();
        else if (k == 'x' || k == 'X') calc_quitar();
        else if (k == '+' && quantum < QUANTUM_MAX) quantum = quantum < 5 ? quantum + 1 : (quantum + 5 > QUANTUM_MAX ? QUANTUM_MAX : quantum + 5);
        else if (k == '-' && quantum > 1) quantum = quantum <= 5 ? quantum - 1 : quantum - 5;
        if (reloj_ticks() - ult >= 50u) { medir_porcentajes(); dibujar(); ult = reloj_ticks(); }
        else if (k) dibujar();
        reloj_hlt();
    }
    while (calc_quitar()) {}
    kvga_cursor_visible(1);
}
