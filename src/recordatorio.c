/*
 * Mejora 4 (Clases 13 y 14: procesos, estados, timer IRQ0).
 *
 * Recordatorios en segundo plano:
 *
 *     recordar 25 Terminar la tarea de inglés    (25 minutos)
 *     recordar 30s Sacar el agua del fuego       (30 segundos)
 *     recordatorios                              (lista los pendientes)
 *     recordar borrar 2                          (cancela el número 2)
 *
 * Cada recordatorio se registra como un proceso en la tabla de PCB y se ve
 * en "ps". Mientras espera está BLOQUEADO: no usa la CPU, espera un evento
 * (que pase el tiempo). No hace falta un bucle que pregunte la hora: la
 * interrupción del timer (IRQ0, 100 veces por segundo) es la que revisa,
 * una vez por segundo, si a alguno le llegó la hora. Cuando llega:
 *
 *   BLOQUEADO --(evento: timer)--> LISTO --(se muestra el aviso)--> TERMINADO
 *
 * El aviso se dibuja desde la propia interrupción en la barra superior
 * (memoria de video 0xB8000) y suena el altavoz del PC (puerto 0x61 y
 * canal 2 del PIT), así el usuario lo ve aunque esté en otra pantalla.
 * Además, la consola lo repite en texto antes del siguiente prompt.
 */
#include <stdint.h>
#include "recordatorio.h"
#include "reloj.h"
#include "proc.h"

extern void kprint(const char *s);
extern void kputc(char c);
extern void kprint_dec(uint32_t v);
extern void kset_color(uint8_t c);
extern int  kernel_pantalla_texto_ok(void);

#define REC_MAX       5          /* recordatorios a la vez */
#define REC_TXT       48         /* largo máximo del mensaje */
#define AVISO_SEG     15         /* segundos que dura el aviso en la barra */
#define BARRA_ANCHO   71         /* columnas 0..70 (la 71..78 es el reloj) */

typedef struct {
    int      activo;             /* 1 = esperando, 2 = ya sonó (falta mostrarlo en consola) */
    int      slot_pcb;           /* posición en la tabla de procesos */
    uint32_t vence_seg;          /* uptime (s) en que debe sonar */
    char     texto[REC_TXT];
} recordatorio_t;

static recordatorio_t recs[REC_MAX];
static volatile uint16_t * const vga = (volatile uint16_t *)0xB8000;

/* Estado del aviso que se está mostrando en la barra superior. */
static volatile int      aviso_restante = 0;            /* segundos que quedan */
static volatile int      aviso_idx = -1;
static uint16_t          barra_guardada[BARRA_ANCHO];   /* lo que había antes */

static inline void outb(uint16_t p, uint8_t v) { __asm__ volatile("outb %0, %1" :: "a"(v), "Nd"(p)); }
static inline uint8_t inb(uint16_t p) { uint8_t r; __asm__ volatile("inb %1, %0" : "=a"(r) : "Nd"(p)); return r; }

/* ---------- Altavoz del PC (Clase 11: E/S por puertos) ---------- */
static void altavoz_encender(uint32_t hz) {
    uint32_t div = 1193182u / hz;
    outb(0x43, 0xB6);                        /* PIT canal 2, onda cuadrada */
    outb(0x42, (uint8_t)(div & 0xFF));
    outb(0x42, (uint8_t)(div >> 8));
    outb(0x61, (uint8_t)(inb(0x61) | 0x03)); /* conectar el canal 2 al altavoz */
}

static void altavoz_apagar(void) {
    outb(0x61, (uint8_t)(inb(0x61) & 0xFC));
}

/* Mejora 9: avisos de otros procesos (la cola de descargas). Se muestran
 * con el mismo mecanismo, en verde y durante menos tiempo. */
#define AVISO_EXT_SEG 6
static char         aviso_ext[64];
static volatile int aviso_ext_pend = 0;      /* 1 = hay que mostrarlo */
static volatile int aviso_ext_consola = 0;   /* 1 = falta repetirlo en la consola */
static volatile int aviso_es_ext = 0;        /* el aviso en pantalla es externo */

static const char  *aviso_ext_de = "DESCARGAS";

void recordatorio_avisar(const char *texto) {
    recordatorio_avisar_de("DESCARGAS", texto);
}

/* Mejora 16: lo mismo, pero diciendo quién avisa (el servidor web). El texto
 * va en código VGA: se copia tal cual a la pantalla desde la IRQ0. */
void recordatorio_avisar_de(const char *quien, const char *texto) {
    int i = 0;
    aviso_ext_pend = 0;
    aviso_ext_de = quien;
    while (texto && texto[i] && i < (int)sizeof(aviso_ext) - 1) { aviso_ext[i] = texto[i]; i++; }
    aviso_ext[i] = '\0';
    aviso_ext_consola = 1;
    aviso_ext_pend = 1;              /* lo dibuja la IRQ0 en el siguiente segundo */
}

/* ---------- Dibujo del aviso en la fila 0 ---------- */
static void dibujar_aviso(int parpadeo) {
    uint8_t color = parpadeo ? 0x4F : 0xE0;   /* blanco/rojo o negro/amarillo */
    const char *ini = " RECORDATORIO: ";
    const char *t = (aviso_idx >= 0) ? recs[aviso_idx].texto : "";
    if (aviso_es_ext) { color = parpadeo ? 0x2F : 0xA0; ini = aviso_ext_de; t = aviso_ext; }
    int x = 0;
    if (aviso_es_ext) vga[x++] = (uint16_t)((color << 8) | ' ');
    for (int i = 0; ini[i] && x < BARRA_ANCHO; i++) vga[x++] = (uint16_t)((color << 8) | (uint8_t)ini[i]);
    if (aviso_es_ext) { vga[x++] = (uint16_t)((color << 8) | ':'); vga[x++] = (uint16_t)((color << 8) | ' '); }
    for (int i = 0; t[i] && x < BARRA_ANCHO; i++) vga[x++] = (uint16_t)((color << 8) | (uint8_t)t[i]);
    while (x < BARRA_ANCHO) vga[x++] = (uint16_t)((color << 8) | ' ');
}

/* Lo llama irq_manejador() (reloj.c) una vez por segundo, dentro de la IRQ0. */
void recordatorio_tick_segundo(uint32_t ahora) {
    /* 1) ¿Hay un aviso en pantalla? Animarlo y, al terminar, restaurar la barra. */
    if (aviso_restante > 0) {
        aviso_restante--;
        if (aviso_restante == AVISO_SEG - 1) altavoz_apagar();   /* pitido de 1 s */
        if (kernel_pantalla_texto_ok()) {
            if (aviso_restante > 0) dibujar_aviso(aviso_restante & 1);
            else for (int i = 0; i < BARRA_ANCHO; i++) vga[i] = barra_guardada[i];
        }
        if (aviso_restante == 0 && aviso_idx >= 0) {
            proc_fondo_estado(recs[aviso_idx].slot_pcb, PROC_TERM);
            aviso_idx = -1;
        }
        if (aviso_restante == 0) aviso_es_ext = 0;
        return;   /* un aviso a la vez; los demás esperan al siguiente segundo */
    }

    /* 1b) Mejora 9: aviso de la cola de descargas */
    if (aviso_ext_pend) {
        aviso_ext_pend = 0;
        aviso_es_ext = 1;
        aviso_idx = -1;
        aviso_restante = AVISO_EXT_SEG;
        if (kernel_pantalla_texto_ok()) {
            for (int k = 0; k < BARRA_ANCHO; k++) barra_guardada[k] = vga[k];
            dibujar_aviso(1);
        }
        altavoz_encender(660);
        return;
    }

    /* 2) Revisar si a algún recordatorio bloqueado le llegó la hora. */
    for (int i = 0; i < REC_MAX; i++) {
        if (recs[i].activo != 1 || ahora < recs[i].vence_seg) continue;
        recs[i].activo = 2;                                  /* pendiente de consola */
        proc_fondo_estado(recs[i].slot_pcb, PROC_LISTO);     /* BLOQ -> LISTO */
        aviso_idx = i;
        aviso_restante = AVISO_SEG;
        if (kernel_pantalla_texto_ok()) {
            for (int k = 0; k < BARRA_ANCHO; k++) barra_guardada[k] = vga[k];
            dibujar_aviso(1);
        }
        altavoz_encender(880);
        return;
    }
}

/* Lo llama la consola antes de cada prompt: repite en texto los que sonaron. */
void recordatorio_mostrar_pendientes(void) {
    if (aviso_ext_consola) {                         /* Mejora 9 */
        aviso_ext_consola = 0;
        kset_color(0x0A); kprint("["); kprint(aviso_ext_de); kprint("] ");
        kset_color(0x0F); kprint(aviso_ext); kputc('\n');
        kset_color(0x07);
    }
    for (int i = 0; i < REC_MAX; i++) {
        if (recs[i].activo != 2) continue;
        kset_color(0x0E); kprint("[Recordatorio] ");
        kset_color(0x0F); kprint(recs[i].texto); kputc('\n');
        kset_color(0x07);
        recs[i].activo = 0;
    }
    /* Liberar de la tabla de procesos los que ya terminaron su aviso. */
    for (int i = 0; i < REC_MAX; i++) {
        if (recs[i].activo == 0 && recs[i].slot_pcb >= 0 && aviso_idx != i) {
            proc_fondo_liberar(recs[i].slot_pcb);
            recs[i].slot_pcb = -1;
        }
    }
}

/* ---------- Comandos ---------- */

static void listar(void) {
    uint32_t ahora = reloj_uptime_seg();
    int hay = 0;
    kset_color(0x0D); kprint("=== Recordatorios en segundo plano ===\n"); kset_color(0x07);
    for (int i = 0; i < REC_MAX; i++) {
        if (recs[i].activo != 1) continue;
        hay = 1;
        uint32_t falta = recs[i].vence_seg > ahora ? recs[i].vence_seg - ahora : 0;
        kset_color(0x0B); kprint("  "); kprint_dec((uint32_t)(i + 1)); kprint(". ");
        kset_color(0x0F); kprint(recs[i].texto);
        kset_color(0x08); kprint("  (faltan ");
        if (falta >= 60) { kprint_dec(falta / 60); kprint(" min "); }
        kprint_dec(falta % 60); kprint(" s)\n");
    }
    if (!hay) kprint("  No hay recordatorios pendientes.\n");
    kset_color(0x08);
    kprint("  Crear: recordar <min> <texto> | recordar 30s <texto> | recordar borrar <n>\n");
    kset_color(0x07);
}

void recordatorio_cmd(const char *args) {
    while (*args == ' ') args++;
    if (!*args) { listar(); return; }

    /* recordar borrar <n> */
    if (args[0] == 'b' && args[1] == 'o' && args[2] == 'r' && args[3] == 'r' &&
        args[4] == 'a' && args[5] == 'r') {
        const char *p = args + 6;
        while (*p == ' ') p++;
        int n = 0;
        while (*p >= '0' && *p <= '9') { n = n * 10 + (*p - '0'); p++; }
        if (n < 1 || n > REC_MAX || recs[n - 1].activo != 1) {
            kprint("Error: no hay un recordatorio con ese número (mira 'recordatorios').\n");
            return;
        }
        recs[n - 1].activo = 0;
        proc_fondo_liberar(recs[n - 1].slot_pcb);
        recs[n - 1].slot_pcb = -1;
        kprint("Recordatorio "); kprint_dec((uint32_t)n); kprint(" cancelado.\n");
        return;
    }

    /* recordar <número>[s] <texto> */
    const char *p = args;
    uint32_t v = 0;
    if (*p < '0' || *p > '9') {
        kprint("Uso: recordar <minutos> <texto>   (ej: recordar 25 Descansar)\n");
        kprint("     recordar 30s <texto>        (en segundos)\n");
        return;
    }
    while (*p >= '0' && *p <= '9') { v = v * 10u + (uint32_t)(*p - '0'); p++; }
    uint32_t seg;
    if (*p == 's' || *p == 'S') { seg = v; p++; }
    else seg = v * 60u;
    if (*p == 'm' || *p == 'M') p++;
    while (*p == ' ') p++;
    if (seg < 5u || seg > 24u * 3600u) {
        kprint("Error: el tiempo debe estar entre 5 segundos y 24 horas.\n");
        return;
    }
    if (!*p) p = "Tiempo cumplido";

    int libre = -1;
    for (int i = 0; i < REC_MAX; i++) if (recs[i].activo == 0 && aviso_idx != i) { libre = i; break; }
    if (libre < 0) { kprint("Error: ya hay 5 recordatorios activos.\n"); return; }
    if (recs[libre].slot_pcb >= 0) {             /* PCB de uno anterior ya terminado */
        proc_fondo_liberar(recs[libre].slot_pcb);
        recs[libre].slot_pcb = -1;
    }

    int slot = proc_fondo_crear("recordatorio");
    if (slot < 0) { kprint("Error: la tabla de procesos está llena.\n"); return; }

    recordatorio_t *r = &recs[libre];
    int k = 0;
    while (p[k] && k < REC_TXT - 1) { r->texto[k] = p[k]; k++; }
    r->texto[k] = '\0';
    r->slot_pcb = slot;
    r->vence_seg = reloj_uptime_seg() + seg;
    r->activo = 1;                               /* lo último: la IRQ0 ya puede verlo */
    proc_fondo_estado(slot, PROC_BLOQ);          /* espera el evento del timer */

    kset_color(0x0A); kprint("Recordatorio "); kprint_dec((uint32_t)(libre + 1));
    kprint(" creado: sonará en ");
    if (seg >= 60) { kprint_dec(seg / 60); kprint(" min"); }
    if (seg >= 60 && seg % 60) kprint(" ");
    if (seg % 60) { kprint_dec(seg % 60); kprint(" s"); }
    kprint(".\n");
    kset_color(0x08); kprint("Puedes seguir usando ARGOS. Míralo con 'ps' o 'recordatorios'.\n");
    kset_color(0x07);
}

void recordatorio_init(void) {
    for (int i = 0; i < REC_MAX; i++) { recs[i].activo = 0; recs[i].slot_pcb = -1; }
}
