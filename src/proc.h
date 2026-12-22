#ifndef PROC_H
#define PROC_H
#include <stdint.h>

#define MAX_PROCS  20   /* Mejora 17: antes 16; 8..19 para procesos de fondo */

#define PROC_LIBRE 0
#define PROC_NUEVO 1
#define PROC_LISTO 2
#define PROC_EJEC  3
#define PROC_BLOQ  4
#define PROC_TERM  5

typedef struct {
    uint32_t pid;
    uint32_t ppid;
    uint8_t  estado;
    uint8_t  prioridad;
    uint32_t esp;
    uint32_t eip;
    uint32_t cr3;
    uint32_t tics_cpu;
    uint32_t cambios_ctx;
    char     nombre[16];
} pcb_t;

void proc_init(void);
void proc_cmd_ps(const char *args);
void proc_cmd_demo(void);
void proc_cmd_sched(const char *args);
uint32_t proc_activos(void);
int      proc_obtener_snapshot(pcb_t *out, int max_out);

/* Mejora 4: procesos de fondo (recordatorios) */
int  proc_fondo_crear(const char *nombre);
void proc_fondo_estado(int slot, uint8_t estado);
void proc_fondo_liberar(int slot);

/* Mejora 9: los semáforos bloquean y despiertan procesos (también la shell) */
#define PROC_SLOT_SHELL 3
#define PROC_SLOT_IDLE  0          /* Mejora 17: kernel/idle, corre si no hay nadie listo */
#define PROC_FONDO_PRIMERO 8
void proc_cambiar_estado(int slot, uint8_t estado);
const char *proc_nombre_slot(int slot);
uint32_t    proc_pid_slot(int slot);
uint8_t     proc_estado_slot(int slot);
pcb_t      *proc_pcb(int slot);            /* Mejora 17: para el planificador */

#endif
