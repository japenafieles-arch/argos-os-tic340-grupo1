#!/bin/bash
# ARGOS - Sistema Operativo (Tecnológico Universitario Argos)
# Versión: Módulo 4 (sysinfo + auditoría log + editor con bytes/* + reboot/shutdown ACPI)
# Requisitos: sudo apt install -y build-essential gcc-multilib grub-pc-bin grub-common xorriso mtools
set -e
mkdir -p ~/argos_os && cd ~/argos_os

cat << 'EOF' > boot.s
.set ALIGN,    1<<0
.set MEMINFO,  1<<1
.set FLAGS,    ALIGN | MEMINFO
.set MAGIC,    0x1BADB002
.set CHECKSUM, -(MAGIC + FLAGS)

.section .multiboot
.align 4
.long MAGIC
.long FLAGS
.long CHECKSUM

.section .bss
.align 16
stack_bottom:
.skip 16384
stack_top:

.section .text
.global _start
.type _start, @function
_start:
    mov $stack_top, %esp
    push %ebx                 # direccion de la estructura multiboot (RAM detectada)
    push %eax                 # numero magico de GRUB
    call kernel_main
    cli
1:  hlt
    jmp 1b

.section .note.GNU-stack,"",@progbits
EOF

cat << 'EOF' > cpu.s
# Rutinas de bajo nivel: GDT, IDT, excepciones (0-31), IRQ (32-47) y cambio de contexto
.section .text

.global gdt_flush
gdt_flush:
    mov 4(%esp), %eax
    lgdt (%eax)
    mov $0x10, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %fs
    mov %ax, %gs
    mov %ax, %ss
    ljmp $0x08, $1f
1:  ret

.global idt_load
idt_load:
    mov 4(%esp), %eax
    lidt (%eax)
    ret

# void ctx_switch(uint32_t *old_esp, uint32_t new_esp)
# Guarda registros preservados en la pila actual, cambia ESP y restaura el nuevo contexto
.global ctx_switch
ctx_switch:
    push %ebp
    push %ebx
    push %esi
    push %edi
    mov 20(%esp), %eax
    mov %esp, (%eax)
    mov 24(%esp), %esp
    pop %edi
    pop %esi
    pop %ebx
    pop %ebp
    ret

.macro ISR_SIN_ERR n
isr\n:
    push $0
    push $\n
    jmp isr_comun
.endm

.macro ISR_CON_ERR n
isr\n:
    push $\n
    jmp isr_comun
.endm

.macro IRQ_STUB n, v
irq\n:
    push $0
    push $\v
    jmp irq_comun
.endm

ISR_SIN_ERR 0
ISR_SIN_ERR 1
ISR_SIN_ERR 2
ISR_SIN_ERR 3
ISR_SIN_ERR 4
ISR_SIN_ERR 5
ISR_SIN_ERR 6
ISR_SIN_ERR 7
ISR_CON_ERR 8
ISR_SIN_ERR 9
ISR_CON_ERR 10
ISR_CON_ERR 11
ISR_CON_ERR 12
ISR_CON_ERR 13
ISR_CON_ERR 14
ISR_SIN_ERR 15
ISR_SIN_ERR 16
ISR_CON_ERR 17
ISR_SIN_ERR 18
ISR_SIN_ERR 19
ISR_SIN_ERR 20
ISR_CON_ERR 21
ISR_SIN_ERR 22
ISR_SIN_ERR 23
ISR_SIN_ERR 24
ISR_SIN_ERR 25
ISR_SIN_ERR 26
ISR_SIN_ERR 27
ISR_SIN_ERR 28
ISR_CON_ERR 29
ISR_CON_ERR 30
ISR_SIN_ERR 31

IRQ_STUB 0,  32
IRQ_STUB 1,  33
IRQ_STUB 2,  34
IRQ_STUB 3,  35
IRQ_STUB 4,  36
IRQ_STUB 5,  37
IRQ_STUB 6,  38
IRQ_STUB 7,  39
IRQ_STUB 8,  40
IRQ_STUB 9,  41
IRQ_STUB 10, 42
IRQ_STUB 11, 43
IRQ_STUB 12, 44
IRQ_STUB 13, 45
IRQ_STUB 14, 46
IRQ_STUB 15, 47

isr_comun:
    cld
    pusha
    push %esp
    call isr_manejador
    add $4, %esp
    popa
    add $8, %esp
    iret

irq_comun:
    cld
    pusha
    push %esp
    call irq_manejador
    add $4, %esp
    popa
    add $8, %esp
    iret

.section .data
.global isr_tabla
isr_tabla:
.irp i,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    .long isr\i
.endr

.global irq_tabla
irq_tabla:
.irp i,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15
    .long irq\i
.endr

.section .note.GNU-stack,"",@progbits
EOF

cat << 'EOF' > linker.ld
ENTRY(_start)
SECTIONS
{
    . = 1M;
    _kernel_start = .;
    .text BLOCK(4K) : ALIGN(4K) { *(.multiboot) *(.text*) }
    .rodata BLOCK(4K) : ALIGN(4K) { *(.rodata*) }
    .data BLOCK(4K) : ALIGN(4K) { *(.data*) }
    .bss BLOCK(4K) : ALIGN(4K) { *(COMMON) *(.bss*) }
    _kernel_end = .;
}
EOF

cat << 'EOF' > reloj.h
#ifndef RELOJ_H
#define RELOJ_H
#include <stdint.h>

#define PIT_HZ 100

typedef struct {
    uint8_t seg;
    uint8_t min;
    uint8_t hora;
    uint8_t dia;
    uint8_t mes;
    uint16_t anio;
} fecha_hora_t;

void reloj_init(void);
int reloj_activo(void);
uint32_t reloj_ticks(void);
uint32_t reloj_uptime_seg(void);
void reloj_leer_rtc(fecha_hora_t *fh);
void reloj_refrescar_barra(void);
void reloj_obtener_hora_barra(uint8_t *h, uint8_t *m, uint8_t *s);
void reloj_cmd_date(const char *args);
void reloj_cmd_uptime(void);

#endif
EOF

cat << 'EOF' > reloj.c
/*
 * Modulo 1: Reloj hardware (CMOS/RTC) + Temporizador PIT en IRQ0 (vector 32)
 */
#include "reloj.h"

#define PIC1_CMD   0x20
#define PIC1_DATA  0x21
#define PIC2_CMD   0xA0
#define PIC2_DATA  0xA1
#define PIC_EOI    0x20

#define PIT_CH0    0x40
#define PIT_CMD    0x43
#define PIT_BASE   1193182u

#define CMOS_ADDR  0x70
#define CMOS_DATA  0x71

typedef struct {
    uint32_t edi, esi, ebp, esp, ebx, edx, ecx, eax;
    uint32_t vector, error;
    uint32_t eip, cs, eflags;
} irq_regs_t;

extern void kprint(const char *s);
extern void kputc(char c);
extern void kset_color(uint8_t c);
extern void kprint_dec(uint32_t v);
extern void kdibujar_reloj_barra(uint8_t h, uint8_t m, uint8_t s);

static volatile uint32_t pit_ticks = 0;
static volatile uint32_t sub_ticks = 0;
static volatile uint32_t uptime_segundos = 0;
static volatile int irq_encendido = 0;

static volatile uint8_t barra_h = 0;
static volatile uint8_t barra_m = 0;
static volatile uint8_t barra_s = 0;
static int tz_horas = 0;

static inline void outb(uint16_t port, uint8_t val) {
    __asm__ volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}
static inline uint8_t inb(uint16_t port) {
    uint8_t r;
    __asm__ volatile("inb %1, %0" : "=a"(r) : "Nd"(port));
    return r;
}
static inline void io_wait(void) {
    outb(0x80, 0);
}

static uint8_t cmos_leer(uint8_t reg) {
    outb(CMOS_ADDR, (uint8_t)(reg & 0x7F));
    return inb(CMOS_DATA);
}

static int cmos_actualizando(void) {
    outb(CMOS_ADDR, 0x0A);
    return (inb(CMOS_DATA) & 0x80) != 0;
}

static uint8_t bcd_a_bin(uint8_t v) {
    return (uint8_t)(((v >> 4) * 10) + (v & 0x0F));
}

static int es_bisiesto(uint16_t y) {
    return ((y % 4 == 0 && y % 100 != 0) || (y % 400 == 0));
}

static uint8_t dias_en_mes(uint8_t m, uint16_t y) {
    static const uint8_t dm[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (m < 1 || m > 12) return 30;
    if (m == 2 && es_bisiesto(y)) return 29;
    return dm[m - 1];
}

static void aplicar_tz(fecha_hora_t *fh, int offset) {
    int h = (int)fh->hora + offset;
    if (h >= 24) {
        h -= 24;
        fh->dia++;
        if (fh->dia > dias_en_mes(fh->mes, fh->anio)) {
            fh->dia = 1;
            fh->mes++;
            if (fh->mes > 12) { fh->mes = 1; fh->anio++; }
        }
    } else if (h < 0) {
        h += 24;
        if (fh->dia > 1) {
            fh->dia--;
        } else {
            if (fh->mes > 1) fh->mes--;
            else { fh->mes = 12; fh->anio--; }
            fh->dia = dias_en_mes(fh->mes, fh->anio);
        }
    }
    fh->hora = (uint8_t)h;
}

void reloj_leer_rtc(fecha_hora_t *fh) {
    uint8_t s1, m1, h1, d1, mo1, y1;
    uint8_t s2, m2, h2, d2, mo2, y2;

    do {
        while (cmos_actualizando()) {}
        s1  = cmos_leer(0x00);
        m1  = cmos_leer(0x02);
        h1  = cmos_leer(0x04);
        d1  = cmos_leer(0x07);
        mo1 = cmos_leer(0x08);
        y1  = cmos_leer(0x09);

        while (cmos_actualizando()) {}
        s2  = cmos_leer(0x00);
        m2  = cmos_leer(0x02);
        h2  = cmos_leer(0x04);
        d2  = cmos_leer(0x07);
        mo2 = cmos_leer(0x08);
        y2  = cmos_leer(0x09);
    } while (s1 != s2 || m1 != m2 || h1 != h2 || d1 != d2 || mo1 != mo2 || y1 != y2);

    uint8_t regB = cmos_leer(0x0B);
    int es_pm = (h1 & 0x80) != 0;
    h1 &= 0x7F;

    if (!(regB & 0x04)) {
        s1  = bcd_a_bin(s1);
        m1  = bcd_a_bin(m1);
        h1  = bcd_a_bin(h1);
        d1  = bcd_a_bin(d1);
        mo1 = bcd_a_bin(mo1);
        y1  = bcd_a_bin(y1);
    }

    if (!(regB & 0x02)) {
        if (es_pm && h1 < 12) h1 = (uint8_t)(h1 + 12);
        else if (!es_pm && h1 == 12) h1 = 0;
    }

    fh->seg  = s1 % 60;
    fh->min  = m1 % 60;
    fh->hora = h1 % 24;
    fh->dia  = (d1 >= 1 && d1 <= 31) ? d1 : 1;
    fh->mes  = (mo1 >= 1 && mo1 <= 12) ? mo1 : 1;
    fh->anio = (uint16_t)(2000 + y1);

    if (tz_horas != 0) aplicar_tz(fh, tz_horas);

    barra_h = fh->hora;
    barra_m = fh->min;
    barra_s = fh->seg;
}

static void pic_init(void) {
    outb(PIC1_CMD, 0x11); io_wait();
    outb(PIC2_CMD, 0x11); io_wait();

    outb(PIC1_DATA, 0x20); io_wait();
    outb(PIC2_DATA, 0x28); io_wait();

    outb(PIC1_DATA, 0x04); io_wait();
    outb(PIC2_DATA, 0x02); io_wait();

    outb(PIC1_DATA, 0x01); io_wait();
    outb(PIC2_DATA, 0x01); io_wait();

    outb(PIC1_DATA, 0xFE); io_wait();
    outb(PIC2_DATA, 0xFF); io_wait();
}

static void pit_init(uint32_t hz) {
    uint32_t div = PIT_BASE / hz;
    outb(PIT_CMD, 0x36);
    outb(PIT_CH0, (uint8_t)(div & 0xFF));
    outb(PIT_CH0, (uint8_t)((div >> 8) & 0xFF));
}

void reloj_refrescar_barra(void) {
    kdibujar_reloj_barra(barra_h, barra_m, barra_s);
}

void reloj_obtener_hora_barra(uint8_t *h, uint8_t *m, uint8_t *s) {
    if (h) *h = barra_h;
    if (m) *m = barra_m;
    if (s) *s = barra_s;
}

void reloj_init(void) {
    fecha_hora_t fh;
    reloj_leer_rtc(&fh);
    pic_init();
    pit_init(PIT_HZ);
    irq_encendido = 1;
    __asm__ volatile("sti");
}

int reloj_activo(void) {
    return irq_encendido;
}

uint32_t reloj_ticks(void) {
    return pit_ticks;
}

uint32_t reloj_uptime_seg(void) {
    return uptime_segundos;
}

void irq_manejador(irq_regs_t *r) {
    uint32_t vec = r->vector;

    if (vec == 39) {
        outb(PIC1_CMD, 0x0B);
        if (!(inb(PIC1_CMD) & 0x80)) return;
    } else if (vec == 47) {
        outb(PIC2_CMD, 0x0B);
        if (!(inb(PIC2_CMD) & 0x80)) {
            outb(PIC1_CMD, PIC_EOI);
            return;
        }
    }

    if (vec == 32) {
        pit_ticks++;
        sub_ticks++;
        if (sub_ticks >= PIT_HZ) {
            sub_ticks = 0;
            uptime_segundos++;
            barra_s++;
            if (barra_s >= 60) {
                barra_s = 0;
                barra_m++;
                if (barra_m >= 60) {
                    barra_m = 0;
                    barra_h++;
                    if (barra_h >= 24) barra_h = 0;
                }
            }
            kdibujar_reloj_barra(barra_h, barra_m, barra_s);
        }
    }

    if (vec >= 40) outb(PIC2_CMD, PIC_EOI);
    outb(PIC1_CMD, PIC_EOI);
}

static void imprimir_2dig(uint32_t v) {
    if (v < 10) kputc('0');
    kprint_dec(v);
}

static int dia_semana(uint16_t y, uint8_t m, uint8_t d) {
    static const int t[12] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (m < 3) y--;
    return (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;
}

static void imprimir_tz(int tz) {
    if (tz == 0) {
        kprint("hora del reloj virtual (offset 0)");
    } else {
        kprint("offset ");
        if (tz > 0) kputc('+');
        else { kputc('-'); tz = -tz; }
        kprint_dec((uint32_t)tz);
        kprint(" h");
    }
}

void reloj_cmd_date(const char *args) {
    while (*args == ' ') args++;
    if (args[0] == 't' && args[1] == 'z' && (args[2] == ' ' || args[2] == '\0')) {
        const char *p = args + 2;
        while (*p == ' ') p++;
        if (!*p) {
            kprint("Uso: date tz <-12..+12>  (ej: date tz -5 para Ecuador si la VM usa UTC)\n");
            return;
        }
        int signo = 1;
        if (*p == '-') { signo = -1; p++; }
        else if (*p == '+') { p++; }
        if (*p < '0' || *p > '9') {
            kprint("Error: especifica un número de horas entre -12 y +12.\n");
            return;
        }
        int val = 0;
        while (*p >= '0' && *p <= '9') { val = val * 10 + (*p - '0'); p++; }
        if (*p != '\0' || val > 12) {
            kprint("Error: el ajuste debe estar entre -12 y +12 horas.\n");
            return;
        }
        tz_horas = signo * val;
    } else if (*args != '\0') {
        kprint("Uso: date | date tz <-12..+12>\n");
        return;
    }

    static const char *dias[7] = {
        "Domingo", "Lunes", "Martes", "Miércoles", "Jueves", "Viernes", "Sábado"
    };
    fecha_hora_t fh;
    reloj_leer_rtc(&fh);
    reloj_refrescar_barra();

    kset_color(0x0B); kprint("Fecha y hora (CMOS/RTC 0x70/0x71): ");
    kset_color(0x0F);
    kprint(dias[dia_semana(fh.anio, fh.mes, fh.dia)]);
    kprint(" ");
    imprimir_2dig(fh.dia); kputc('/');
    imprimir_2dig(fh.mes); kputc('/');
    kprint_dec(fh.anio);
    kprint("  ");
    imprimir_2dig(fh.hora); kputc(':');
    imprimir_2dig(fh.min);  kputc(':');
    imprimir_2dig(fh.seg);
    kset_color(0x08);
    kprint("  ("); imprimir_tz(tz_horas); kprint(")\n");
    kset_color(0x07);
}

void reloj_cmd_uptime(void) {
    uint32_t seg_tot = uptime_segundos;
    uint32_t h = seg_tot / 3600;
    uint32_t m = (seg_tot % 3600) / 60;
    uint32_t s = seg_tot % 60;

    kset_color(0x0B); kprint("Tiempo encendido: ");
    kset_color(0x0F);
    imprimir_2dig(h); kputc(':');
    imprimir_2dig(m); kputc(':');
    imprimir_2dig(s);
    kset_color(0x07);
    kprint("  ("); kprint_dec(seg_tot); kprint(" segundos)\n");

    kset_color(0x0B); kprint("Temporizador PIT: ");
    kset_color(0x07);
    kprint_dec(PIT_HZ); kprint(" Hz (10 ms/tic) | ");
    kprint("Vector IDT 32 (IRQ0) | Tics atendidos: ");
    kset_color(0x0A);
    kprint_dec(pit_ticks);
    kset_color(0x07);
    kprint("\n");
}
EOF

cat << 'EOF' > proc.h
#ifndef PROC_H
#define PROC_H
#include <stdint.h>

#define MAX_PROCS  10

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

#endif
EOF

cat << 'EOF' > proc.c
/*
 * Modulo 2: Procesos (PCB), Cambio de Contexto Real (ctx_switch) y Planificacion (sched)
 *  - Tabla de PCBs con PID, PPID, Estado (Nuevo/Listo/Ejecucion/Bloqueado/Terminado),
 *    STAT (R/S/Z), Prioridad, CR3, ESP, EIP, tics de CPU y cambios de contexto.
 *  - Demo multitarea real: 3 tareas con pilas propias de 4 KB alternando mediante
 *    ctx_switch() en ensamblador (cpu.s) bajo Round Robin.
 *  - Planificador comparativo (sched): dibuja diagramas de Gantt y calcula tiempos
 *    promedio de Espera (TE) y Retorno (TR) para FCFS, SJF y Round Robin.
 */
#include "proc.h"
#include "reloj.h"

extern void kprint(const char *s);
extern void kputc(char c);
extern void kset_color(uint8_t c);
extern void kclear(void);
extern void kprint_hex(uint32_t v, int digitos);
extern void kprint_dec(uint32_t v);
extern void kprint_pad(const char *s, int ancho);
extern void ctx_switch(uint32_t *old_esp, uint32_t new_esp);

#define C_NORMAL 0x07
#define C_TITULO 0x0B
#define C_MORADO 0x0D
#define C_DATO   0x0F
#define C_OK     0x0A
#define C_ERROR  0x0C
#define C_AMAR   0x0E
#define C_TENUE  0x08

static pcb_t pcbs[MAX_PROCS];

static void p_scpy(char *d, const char *s, int max) {
    int i = 0;
    while (i < max - 1 && s[i]) { d[i] = s[i]; i++; }
    d[i] = '\0';
}

static inline uint32_t leer_cr3(void) {
    uint32_t v;
    __asm__ volatile("mov %%cr3, %0" : "=r"(v));
    return v;
}

static inline uint32_t leer_esp(void) {
    uint32_t v;
    __asm__ volatile("mov %%esp, %0" : "=r"(v));
    return v;
}

static const char *estado_nombre(uint8_t e) {
    switch (e) {
        case PROC_NUEVO: return "Nuevo";
        case PROC_LISTO: return "Listo";
        case PROC_EJEC:  return "Ejecución";
        case PROC_BLOQ:  return "Bloqueado";
        case PROC_TERM:  return "Terminado";
        default:         return "Libre";
    }
}

static char estado_stat(uint8_t e) {
    switch (e) {
        case PROC_EJEC:
        case PROC_LISTO: return 'R';
        case PROC_BLOQ:
        case PROC_NUEVO: return 'S';
        case PROC_TERM:  return 'Z';
        default:         return '-';
    }
}

static uint8_t estado_color(uint8_t e) {
    switch (e) {
        case PROC_EJEC:  return C_OK;
        case PROC_LISTO: return C_TITULO;
        case PROC_BLOQ:  return C_AMAR;
        case PROC_TERM:  return C_TENUE;
        default:         return C_NORMAL;
    }
}

static void registrar_pcb(int slot, uint32_t pid, uint32_t ppid, uint8_t estado,
                          uint8_t prio, uint32_t esp, uint32_t eip, const char *nom) {
    pcbs[slot].pid = pid;
    pcbs[slot].ppid = ppid;
    pcbs[slot].estado = estado;
    pcbs[slot].prioridad = prio;
    pcbs[slot].esp = esp;
    pcbs[slot].eip = eip;
    pcbs[slot].cr3 = leer_cr3();
    pcbs[slot].tics_cpu = 0;
    pcbs[slot].cambios_ctx = 0;
    p_scpy(pcbs[slot].nombre, nom, 16);
}

void proc_init(void) {
    for (int i = 0; i < MAX_PROCS; i++) pcbs[i].estado = PROC_LIBRE;
    uint32_t sp = leer_esp();
    registrar_pcb(0, 0, 0, PROC_BLOQ,  0, sp,         (uint32_t)proc_init,   "kernel/idle");
    registrar_pcb(1, 1, 0, PROC_BLOQ,  1, sp,         (uint32_t)proc_init,   "init/argos");
    registrar_pcb(2, 2, 1, PROC_LISTO, 1, sp,         (uint32_t)reloj_ticks, "reloj_irq0");
    registrar_pcb(3, 3, 1, PROC_EJEC,  2, sp,         (uint32_t)proc_cmd_ps, "shell");
    registrar_pcb(4, 4, 1, PROC_BLOQ,  2, sp,         (uint32_t)proc_init,   "tic340fs");
}

uint32_t proc_activos(void) {
    uint32_t n = 0;
    for (int i = 0; i < MAX_PROCS; i++) {
        if (pcbs[i].estado != PROC_LIBRE && pcbs[i].estado != PROC_TERM) n++;
    }
    return n;
}

static void sincronizar_pcbs_sistema(void) {
    uint32_t tics = reloj_ticks();
    uint32_t sp = leer_esp();
    uint32_t cr3 = leer_cr3();
    for (int i = 0; i < 5; i++) pcbs[i].cr3 = cr3;
    pcbs[0].tics_cpu = (tics > 10) ? (tics * 7) / 10 : tics;
    pcbs[1].tics_cpu = 1;
    pcbs[2].tics_cpu = tics;
    pcbs[3].esp = sp;
    pcbs[3].eip = (uint32_t)proc_cmd_ps;
    pcbs[3].tics_cpu = (tics > 10) ? (tics * 3) / 10 : 1;
    pcbs[3].cambios_ctx++;
}

static int parsear_uint(const char *s, uint32_t *out) {
    while (*s == ' ') s++;
    if (*s < '0' || *s > '9') return -1;
    uint32_t v = 0;
    while (*s >= '0' && *s <= '9') { v = v * 10 + (uint32_t)(*s - '0'); s++; }
    while (*s == ' ') s++;
    if (*s != '\0') return -1;
    *out = v;
    return 0;
}

static void mostrar_pcb_detalle(uint32_t pid) {
    int idx = -1;
    for (int i = 0; i < MAX_PROCS; i++) {
        if (pcbs[i].estado != PROC_LIBRE && pcbs[i].pid == pid) { idx = i; break; }
    }
    if (idx == -1) {
        kprint("Error: no existe un proceso con PID ");
        kprint_dec(pid);
        kprint(".\n");
        return;
    }
    pcb_t *p = &pcbs[idx];
    kset_color(C_MORADO); kprint("=== Ficha del Proceso (PCB) ===\n");
    kset_color(C_TITULO); kprint("  PID / PPID : ");
    kset_color(C_DATO);   kprint_dec(p->pid); kprint(" / "); kprint_dec(p->ppid);
    kset_color(C_TITULO); kprint("    Nombre: ");
    kset_color(C_DATO);   kprint(p->nombre); kprint("\n");

    kset_color(C_TITULO); kprint("  Estado     : ");
    kset_color(estado_color(p->estado));
    kprint(estado_nombre(p->estado));
    kprint(" (STAT="); kputc(estado_stat(p->estado)); kprint(")");
    kset_color(C_TITULO); kprint("    Prioridad: ");
    kset_color(C_DATO);   kprint_dec(p->prioridad); kprint("\n");

    kset_color(C_TITULO); kprint("  Registros  : ");
    kset_color(C_NORMAL); kprint("ESP="); kprint_hex(p->esp, 8);
    kprint("  EIP="); kprint_hex(p->eip, 8);
    kprint("  CR3="); kprint_hex(p->cr3, 8); kprint("\n");

    kset_color(C_TITULO); kprint("  Actividad  : ");
    kset_color(C_NORMAL); kprint("Tics CPU="); kprint_dec(p->tics_cpu);
    kprint("  |  Cambios de contexto="); kprint_dec(p->cambios_ctx); kprint("\n");
}

void proc_cmd_ps(const char *args) {
    sincronizar_pcbs_sistema();
    while (*args == ' ') args++;
    if (args[0] == 'p' && args[1] == 'c' && args[2] == 'b' && (args[3] == ' ' || args[3] == '\0')) {
        uint32_t pid = 0;
        if (parsear_uint(args + 3, &pid) != 0) {
            kprint("Uso: ps pcb <pid>   (ej: ps pcb 3)\n");
            return;
        }
        mostrar_pcb_detalle(pid);
        return;
    } else if (*args != '\0') {
        kprint("Uso: ps | ps pcb <pid>\n");
        return;
    }

    kset_color(C_MORADO);
    kprint("=== Tabla de Procesos (PCB) de ARGOS ===\n");
    kset_color(C_TITULO);
    kprint("PID  PPID  ST  ESTADO      PRIO  CR3         ESP         TICS    NOMBRE\n");
    kset_color(C_NORMAL);

    for (int i = 0; i < MAX_PROCS; i++) {
        if (pcbs[i].estado == PROC_LIBRE) continue;
        pcb_t *p = &pcbs[i];

        kset_color(C_DATO);
        kprint(" "); kprint_dec(p->pid);
        if (p->pid < 10) kprint("   "); else kprint("  ");
        kset_color(C_NORMAL);
        kprint(" "); kprint_dec(p->ppid);
        if (p->ppid < 10) kprint("    "); else kprint("   ");

        kset_color(estado_color(p->estado));
        kputc(estado_stat(p->estado)); kprint("   ");
        kprint_pad(estado_nombre(p->estado), 12);

        kset_color(C_NORMAL);
        kprint(" "); kprint_dec(p->prioridad); kprint("    ");
        kprint_hex(p->cr3, 8); kprint("  ");
        kprint_hex(p->esp, 8); kprint("  ");

        char tbuf[12];
        uint32_t v = p->tics_cpu;
        int n = 0;
        do { tbuf[n++] = (char)('0' + v % 10); v /= 10; } while (v);
        char tstr[12];
        for (int k = 0; k < n; k++) tstr[k] = tbuf[n - 1 - k];
        tstr[n] = '\0';
        kprint_pad(tstr, 8);

        kset_color(p->estado == PROC_EJEC ? C_OK : C_NORMAL);
        kprint(p->nombre);
        kprint("\n");
    }

    kset_color(C_TENUE);
    kprint("STAT: R=Ejecutando/Listo  S=Bloqueado/Dormido  Z=Terminado\n");
    kprint("Más detalle: ps pcb <pid>  |  proc demo  |  sched\n");
    kset_color(C_NORMAL);
}

/* ==================== CAMBIO DE CONTEXTO REAL (proc demo) ==================== */

#define DEMO_N 3
static uint8_t demo_pilas[DEMO_N][4096] __attribute__((aligned(16)));
static uint32_t esp_despachador = 0;
static volatile int demo_slot_actual = -1;
static int demo_pasos_meta[DEMO_N] = { 3, 2, 3 };
static int demo_pasos_hechos[DEMO_N];
static uint32_t demo_cambios_totales = 0;

static void demo_trampolin(void) {
    int slot = demo_slot_actual;
    int idx = slot - 5;
    int meta = demo_pasos_meta[idx];

    for (int paso = 1; paso <= meta; paso++) {
        pcbs[slot].estado = PROC_EJEC;
        pcbs[slot].tics_cpu += 10;
        demo_pasos_hechos[idx] = paso;
        uint32_t sp_actual = leer_esp();

        kset_color(C_TENUE);  kprint("  [Turno ");
        kset_color(C_DATO);   kprint_dec(demo_cambios_totales);
        kset_color(C_TENUE);  kprint("] ");
        kset_color(idx == 0 ? C_TITULO : (idx == 1 ? C_AMAR : C_OK));
        kprint_pad(pcbs[slot].nombre, 9);
        kset_color(C_NORMAL);
        kprint("(PID "); kprint_dec(pcbs[slot].pid);
        kprint(")  ESP="); kprint_hex(sp_actual, 8);
        kprint("  paso "); kprint_dec((uint32_t)paso);
        kputc('/'); kprint_dec((uint32_t)meta);

        if (paso < meta) {
            kset_color(C_TENUE); kprint(" -> Ejecución -> Listo (cediendo CPU)\n");
            kset_color(C_NORMAL);
            pcbs[slot].estado = PROC_LISTO;
            ctx_switch(&pcbs[slot].esp, esp_despachador);
        } else {
            kset_color(C_OK); kprint(" -> Terminado\n");
            kset_color(C_NORMAL);
            pcbs[slot].estado = PROC_TERM;
            ctx_switch(&pcbs[slot].esp, esp_despachador);
        }
    }

    for (;;) ctx_switch(&pcbs[slot].esp, esp_despachador);
}

void proc_cmd_demo(void) {
    static const char *nombres[DEMO_N] = { "tarea_A", "tarea_B", "tarea_C" };
    static const uint8_t prios[DEMO_N] = { 2, 1, 3 };

    kclear();
    kset_color(C_MORADO);
    kprint("=== Demostración real de Cambio de Contexto (Round Robin) ===\n");
    kset_color(C_NORMAL);
    kprint("Se crean 3 procesos con pilas independientes de 4 KB y se alternan con\n");
    kprint("ctx_switch() en ensamblador (cpu.s) guardando y restaurando ESP/EBP/EBX/ESI/EDI:\n\n");

    demo_cambios_totales = 0;
    pcbs[3].estado = PROC_BLOQ; /* shell espera mientras corren las tareas */

    for (int i = 0; i < DEMO_N; i++) {
        int slot = 5 + i;
        demo_pasos_hechos[i] = 0;

        /* Preparar pila inicial: direccion de retorno + 4 registros preservados */
        uint32_t *sp = (uint32_t *)(&demo_pilas[i][4096]);
        *--sp = (uint32_t)demo_trampolin;
        *--sp = 0; /* ebp */
        *--sp = 0; /* ebx */
        *--sp = 0; /* esi */
        *--sp = 0; /* edi */

        registrar_pcb(slot, (uint32_t)slot, 3, PROC_NUEVO, prios[i],
                      (uint32_t)sp, (uint32_t)demo_trampolin, nombres[i]);
        pcbs[slot].estado = PROC_LISTO;
    }

    int activos = DEMO_N;
    while (activos > 0) {
        activos = 0;
        for (int i = 0; i < DEMO_N; i++) {
            int slot = 5 + i;
            if (pcbs[slot].estado == PROC_LISTO) {
                activos++;
                demo_slot_actual = slot;
                demo_cambios_totales++;
                pcbs[slot].cambios_ctx++;
                ctx_switch(&esp_despachador, pcbs[slot].esp);
            }
        }
    }

    pcbs[3].estado = PROC_EJEC;
    pcbs[3].cambios_ctx++;

    kprint("\n");
    kset_color(C_TITULO); kprint("Resumen: ");
    kset_color(C_OK);     kprint("3 procesos completados");
    kset_color(C_NORMAL); kprint(" | Cambios de contexto reales: ");
    kset_color(C_DATO);   kprint_dec(demo_cambios_totales * 2);
    kset_color(C_NORMAL); kprint(" (ida y vuelta)\n");
    kset_color(C_TENUE);
    kprint("Escribe 'ps' para ver sus PCB actualizados o 'ps pcb 5' para inspeccionar tarea_A.\n");
    kset_color(C_NORMAL);
}

/* ==================== PLANIFICACION DE CPU (sched) ==================== */

#define MAX_SP   5
#define MAX_TIME 30

typedef struct {
    char id;
    int llegada;
    int rafaga;
} sp_t;

typedef struct {
    int8_t gantt[MAX_TIME];
    int total_t;
    int te[MAX_SP];
    int tr[MAX_SP];
    int sum_te;
    int sum_tr;
} sched_res_t;

static void sim_fcfs(const sp_t *p, int n, sched_res_t *r) {
    int hecho[MAX_SP] = {0};
    int t = 0, comp = 0;
    r->sum_te = 0; r->sum_tr = 0;

    while (comp < n && t < MAX_TIME) {
        int sel = -1;
        for (int i = 0; i < n; i++) {
            if (!hecho[i] && p[i].llegada <= t) {
                if (sel == -1 || p[i].llegada < p[sel].llegada) sel = i;
            }
        }
        if (sel == -1) {
            r->gantt[t++] = -1;
            continue;
        }
        for (int k = 0; k < p[sel].rafaga && t < MAX_TIME; k++) {
            r->gantt[t++] = (int8_t)sel;
        }
        hecho[sel] = 1;
        comp++;
        r->tr[sel] = t - p[sel].llegada;
        r->te[sel] = r->tr[sel] - p[sel].rafaga;
        r->sum_te += r->te[sel];
        r->sum_tr += r->tr[sel];
    }
    r->total_t = t;
}

static void sim_sjf(const sp_t *p, int n, sched_res_t *r) {
    int hecho[MAX_SP] = {0};
    int t = 0, comp = 0;
    r->sum_te = 0; r->sum_tr = 0;

    while (comp < n && t < MAX_TIME) {
        int sel = -1;
        for (int i = 0; i < n; i++) {
            if (!hecho[i] && p[i].llegada <= t) {
                if (sel == -1 || p[i].rafaga < p[sel].rafaga ||
                    (p[i].rafaga == p[sel].rafaga && p[i].llegada < p[sel].llegada)) {
                    sel = i;
                }
            }
        }
        if (sel == -1) {
            r->gantt[t++] = -1;
            continue;
        }
        for (int k = 0; k < p[sel].rafaga && t < MAX_TIME; k++) {
            r->gantt[t++] = (int8_t)sel;
        }
        hecho[sel] = 1;
        comp++;
        r->tr[sel] = t - p[sel].llegada;
        r->te[sel] = r->tr[sel] - p[sel].rafaga;
        r->sum_te += r->te[sel];
        r->sum_tr += r->tr[sel];
    }
    r->total_t = t;
}

static void sim_rr(const sp_t *p, int n, int q, sched_res_t *r) {
    int rem[MAX_SP], en_cola[MAX_SP];
    int cola[64], head = 0, tail = 0;
    int t = 0, comp = 0;
    r->sum_te = 0; r->sum_tr = 0;

    for (int i = 0; i < n; i++) { rem[i] = p[i].rafaga; en_cola[i] = 0; }

    for (int i = 0; i < n; i++) {
        if (p[i].llegada == 0) { cola[tail++ & 63] = i; en_cola[i] = 1; }
    }

    while (comp < n && t < MAX_TIME) {
        if (head == tail) {
            r->gantt[t++] = -1;
            for (int i = 0; i < n; i++) {
                if (!en_cola[i] && rem[i] > 0 && p[i].llegada <= t) {
                    cola[tail++ & 63] = i;
                    en_cola[i] = 1;
                }
            }
            continue;
        }
        int cur = cola[head++ & 63];
        int paso = (rem[cur] < q) ? rem[cur] : q;
        for (int k = 0; k < paso && t < MAX_TIME; k++) {
            r->gantt[t++] = (int8_t)cur;
            for (int i = 0; i < n; i++) {
                if (!en_cola[i] && rem[i] > 0 && p[i].llegada <= t) {
                    cola[tail++ & 63] = i;
                    en_cola[i] = 1;
                }
            }
        }
        rem[cur] -= paso;
        if (rem[cur] == 0) {
            comp++;
            r->tr[cur] = t - p[cur].llegada;
            r->te[cur] = r->tr[cur] - p[cur].rafaga;
            r->sum_te += r->te[cur];
            r->sum_tr += r->tr[cur];
        } else {
            cola[tail++ & 63] = cur;
        }
    }
    r->total_t = t;
}

static uint8_t color_proc(int idx) {
    static const uint8_t cols[MAX_SP] = { 0x0B, 0x0E, 0x0A, 0x0D, 0x0F };
    if (idx < 0 || idx >= MAX_SP) return C_TENUE;
    return cols[idx];
}

static void imprimir_prom(int suma, int n) {
    int dec = (suma * 10 + n / 2) / n;
    kprint_dec((uint32_t)(dec / 10));
    kputc('.');
    kprint_dec((uint32_t)(dec % 10));
}

static void imprimir_gantt(const char *etiq, const sched_res_t *r, const sp_t *p) {
    kset_color(C_TITULO);
    kprint_pad(etiq, 8);
    for (int t = 0; t < r->total_t; t++) {
        int id = r->gantt[t];
        kset_color(color_proc(id));
        kputc(id < 0 ? '-' : p[id].id);
        kputc(' ');
    }
    kset_color(C_NORMAL);
    kprint("\n");
}

static void imprimir_par(int a, int b) {
    char buf[16];
    int pos = 0;
    if (a >= 10) buf[pos++] = (char)('0' + a / 10);
    buf[pos++] = (char)('0' + a % 10);
    buf[pos++] = ' '; buf[pos++] = '/'; buf[pos++] = ' ';
    if (b >= 10) buf[pos++] = (char)('0' + b / 10);
    buf[pos++] = (char)('0' + b % 10);
    buf[pos] = '\0';
    kprint_pad(buf, 12);
}

void proc_cmd_sched(const char *args) {
    static const sp_t def[4] = {
        { 'A', 0, 5 }, { 'B', 1, 3 }, { 'C', 2, 4 }, { 'D', 4, 2 }
    };
    sp_t procs[MAX_SP];
    int n = 4;
    int q = 2;

    while (*args == ' ') args++;
    if (*args == '\0') {
        for (int i = 0; i < 4; i++) procs[i] = def[i];
    } else {
        /* Primer argumento: quantum q */
        const char *s = args;
        if (*s < '0' || *s > '9') {
            kprint("Uso: sched [q] [lleg,raf ...]  (ej: sched 3 0,5 1,3)\n");
            return;
        }
        q = 0;
        while (*s >= '0' && *s <= '9') { q = q * 10 + (*s - '0'); s++; }
        if (q < 1 || q > 10 || (*s != '\0' && *s != ' ')) {
            kprint("Error: el quantum q debe estar entre 1 y 10.\n");
            return;
        }
        while (*s == ' ') s++;
        if (*s == '\0') {
            for (int i = 0; i < 4; i++) procs[i] = def[i];
        } else {
            n = 0;
            int total_est = 0;
            while (*s) {
                while (*s == ' ') s++;
                if (!*s) break;
                if (n >= MAX_SP) { kprint("Error: máximo 5 procesos (A-E).\n"); return; }
                if (*s < '0' || *s > '9') { kprint("Uso: sched <q> <lleg,raf>... (ej: sched 3 0,5 1,3)\n"); return; }
                int ll = 0;
                while (*s >= '0' && *s <= '9') { ll = ll * 10 + (*s - '0'); s++; }
                if (*s != ',') { kprint("Error: separa llegada y ráfaga con coma (ej: 0,5).\n"); return; }
                s++;
                if (*s < '0' || *s > '9') { kprint("Error: falta la ráfaga tras la coma.\n"); return; }
                int rf = 0;
                while (*s >= '0' && *s <= '9') { rf = rf * 10 + (*s - '0'); s++; }
                if (*s != '\0' && *s != ' ') { kprint("Error de formato en procesos.\n"); return; }
                if (rf < 1 || rf > 15 || ll > 15) {
                    kprint("Error: llegada (0-15) y ráfaga (1-15) fuera de rango.\n");
                    return;
                }
                procs[n].id = (char)('A' + n);
                procs[n].llegada = ll;
                procs[n].rafaga = rf;
                if (ll > total_est) total_est = ll;
                total_est += rf;
                n++;
            }
            if (n < 2) { kprint("Error: ingresa al menos 2 procesos (ej: sched 3 0,5 1,3).\n"); return; }
            if (total_est > MAX_TIME) {
                kprint("Error: el tiempo total no debe superar 30 unidades.\n");
                return;
            }
        }
    }

    sched_res_t r_fcfs, r_sjf, r_rr;
    sim_fcfs(procs, n, &r_fcfs);
    sim_sjf(procs, n, &r_sjf);
    sim_rr(procs, n, q, &r_rr);

    kclear();
    kset_color(C_MORADO);
    kprint("=== Planificación de CPU: FCFS, SJF y Round Robin ===\n");
    kset_color(C_NORMAL);
    kprint("Procesos (llegada,ráfaga): ");
    for (int i = 0; i < n; i++) {
        kset_color(color_proc(i));
        kputc(procs[i].id);
        kset_color(C_NORMAL);
        kputc('('); kprint_dec((uint32_t)procs[i].llegada);
        kputc(','); kprint_dec((uint32_t)procs[i].rafaga);
        kprint(") ");
    }
    kset_color(C_TITULO); kprint("| q=");
    kset_color(C_DATO);   kprint_dec((uint32_t)q);
    kset_color(C_NORMAL); kprint("\n\n");

    int tmax = r_fcfs.total_t;
    kset_color(C_TENUE);
    kprint("Tiempo  ");
    for (int t = 0; t <= tmax; t += 2) {
        kprint_dec((uint32_t)t);
        if (t < 10) kprint("   ");
        else kprint("  ");
    }
    kprint("\n");

    char rr_lbl[10] = "RR q=0";
    if (q < 10) { rr_lbl[5] = (char)('0' + q); rr_lbl[6] = '\0'; }
    else { rr_lbl[5] = '1'; rr_lbl[6] = '0'; rr_lbl[7] = '\0'; }

    imprimir_gantt("FCFS", &r_fcfs, procs);
    imprimir_gantt("SJF",  &r_sjf,  procs);
    imprimir_gantt(rr_lbl, &r_rr,   procs);

    kprint("\n");
    kset_color(C_TITULO);
    kprint("Algoritmo    Política        Espera prom. (TE)   Retorno prom. (TR)\n");
    kset_color(C_NORMAL);

    kprint("FCFS         No apropiativo  ");
    kset_color(C_DATO); imprimir_prom(r_fcfs.sum_te, n); kset_color(C_NORMAL);
    kprint("                 ");
    kset_color(C_DATO); imprimir_prom(r_fcfs.sum_tr, n); kset_color(C_NORMAL); kprint("\n");

    kprint("SJF          No apropiativo  ");
    kset_color(C_OK); imprimir_prom(r_sjf.sum_te, n); kset_color(C_NORMAL);
    kprint("                 ");
    kset_color(C_OK); imprimir_prom(r_sjf.sum_tr, n); kset_color(C_NORMAL); kprint("\n");

    kprint_pad(rr_lbl, 13); kprint("Apropiativo     ");
    kset_color(C_AMAR); imprimir_prom(r_rr.sum_te, n); kset_color(C_NORMAL);
    kprint("                 ");
    kset_color(C_AMAR); imprimir_prom(r_rr.sum_tr, n); kset_color(C_NORMAL); kprint("\n");

    kprint("\n");
    kset_color(C_TITULO);
    kprint("Proc  Lleg  Ráf  | FCFS(TE/TR) | SJF(TE/TR)  | RR(TE/TR)\n");
    kset_color(C_NORMAL);
    for (int i = 0; i < n; i++) {
        kprint(" ");
        kset_color(color_proc(i)); kputc(procs[i].id);
        kset_color(C_NORMAL); kprint("     ");
        kprint_dec((uint32_t)procs[i].llegada);
        kprint(procs[i].llegada < 10 ? "     " : "    ");
        kprint_dec((uint32_t)procs[i].rafaga);
        kprint(procs[i].rafaga < 10 ? "    | " : "   | ");
        imprimir_par(r_fcfs.te[i], r_fcfs.tr[i]); kprint("| ");
        imprimir_par(r_sjf.te[i],  r_sjf.tr[i]);  kprint("| ");
        imprimir_par(r_rr.te[i],   r_rr.tr[i]);   kprint("\n");
    }

    kset_color(C_TENUE);
    kprint("Ejemplo personalizado: sched 3 0,5 1,3   (quantum 3, A(0,5) B(1,3))\n");
    kset_color(C_NORMAL);
}
EOF

cat << 'EOF' > audit.h
#ifndef AUDIT_H
#define AUDIT_H
#include <stdint.h>

#define LOG_INFO  0
#define LOG_OK    1
#define LOG_WARN  2
#define LOG_ALERT 3

void audit_init(void);
void audit_registrar(uint8_t nivel, const char *usuario, const char *evento, const char *detalle);
void audit_cmd_log(const char *args, int rol_actual);
uint32_t audit_total(void);

#endif
EOF

cat << 'EOF' > audit.c
/*
 * Modulo 4: Registro de Auditoria de Seguridad (log / log clear)
 *  - Buffer circular en memoria con los ultimos 32 eventos del sistema
 *  - Cada entrada guarda: secuencia, hora real (HH:MM:SS), usuario, evento y detalle
 *  - Acceso exclusivo para el Administrador Argos (intentos no autorizados quedan registrados)
 */
#include "audit.h"
#include "reloj.h"
#include "fs.h"

#define MAX_LOG 32

typedef struct {
    uint32_t seq;
    uint8_t  h, m, s;
    uint8_t  nivel;
    char     usuario[12];
    char     evento[14];
    char     detalle[40];
} audit_entry_t;

extern void kprint(const char *s);
extern void kputc(char c);
extern void kset_color(uint8_t c);
extern void kprint_dec(uint32_t v);
extern void kprint_pad(const char *s, int ancho);
extern const char *kernel_usuario_corto(void);

static audit_entry_t entradas[MAX_LOG];
static int log_head = 0;
static int log_count = 0;
static uint32_t log_seq = 0;

static void a_scpy(char *d, const char *s, int max) {
    int i = 0;
    while (i < max - 1 && s && s[i]) { d[i] = s[i]; i++; }
    d[i] = '\0';
}

static int a_igual(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static void imprimir_2dig(uint8_t v) {
    if (v < 10) kputc('0');
    kprint_dec(v);
}

void audit_init(void) {
    log_head = 0;
    log_count = 0;
    log_seq = 0;
}

void audit_registrar(uint8_t nivel, const char *usuario, const char *evento, const char *detalle) {
    int slot = log_head;
    log_head = (log_head + 1) % MAX_LOG;
    if (log_count < MAX_LOG) log_count++;
    log_seq++;

    uint8_t h = 0, m = 0, s = 0;
    reloj_obtener_hora_barra(&h, &m, &s);

    entradas[slot].seq = log_seq;
    entradas[slot].h = h;
    entradas[slot].m = m;
    entradas[slot].s = s;
    entradas[slot].nivel = nivel;
    a_scpy(entradas[slot].usuario, usuario ? usuario : "sistema", 12);
    a_scpy(entradas[slot].evento,  evento  ? evento  : "EVENTO",  14);
    a_scpy(entradas[slot].detalle, detalle ? detalle : "",        40);
}

uint32_t audit_total(void) {
    return (uint32_t)log_count;
}

static uint8_t color_nivel(uint8_t niv) {
    switch (niv) {
        case LOG_OK:    return 0x0A;
        case LOG_WARN:  return 0x0E;
        case LOG_ALERT: return 0x0C;
        default:        return 0x0B;
    }
}

void audit_cmd_log(const char *args, int rol_actual) {
    if (rol_actual != ROL_ADMIN) {
        audit_registrar(LOG_ALERT, kernel_usuario_corto(), "DENEGADO", "Intento de leer auditoria (log)");
        kset_color(0x0C);
        kprint("Permiso denegado: solo el Administrador Argos puede ver la auditoría.\n");
        kset_color(0x07);
        return;
    }

    while (*args == ' ') args++;
    if (a_igual(args, "clear")) {
        audit_init();
        audit_registrar(LOG_WARN, kernel_usuario_corto(), "LOG_CLEAR", "Registro limpiado por admin");
        kprint("Registro de auditoría reiniciado.\n");
        return;
    }

    int mostrar_todos = a_igual(args, "all");
    if (*args != '\0' && !mostrar_todos) {
        kprint("Uso: log | log all | log clear\n");
        return;
    }

    kset_color(0x0D);
    kprint("=== Registro de Auditoría de ARGOS (");
    kprint_dec((uint32_t)log_count);
    kprint(" eventos en memoria) ===\n");
    kset_color(0x0B);
    kprint("#    HORA      USUARIO    EVENTO       DETALLE\n");
    kset_color(0x07);

    if (log_count == 0) {
        kprint("  (sin eventos registrados)\n");
        return;
    }

    int max_ver = mostrar_todos ? log_count : 16;
    int saltar = (log_count > max_ver) ? (log_count - max_ver) : 0;
    int inicio = (log_head - log_count + MAX_LOG) % MAX_LOG;

    for (int i = saltar; i < log_count; i++) {
        int idx = (inicio + i) % MAX_LOG;
        audit_entry_t *e = &entradas[idx];

        kset_color(0x08);
        kprint_dec(e->seq);
        if (e->seq < 10) kprint("    ");
        else if (e->seq < 100) kprint("   ");
        else kprint("  ");

        kset_color(0x07);
        imprimir_2dig(e->h); kputc(':');
        imprimir_2dig(e->m); kputc(':');
        imprimir_2dig(e->s); kprint("  ");

        kset_color(0x0F);
        kprint_pad(e->usuario, 11);

        kset_color(color_nivel(e->nivel));
        kprint_pad(e->evento, 13);

        kset_color(0x07);
        kprint(e->detalle);
        kprint("\n");
    }

    if (saltar > 0) {
        kset_color(0x08);
        kprint("Mostrando últimos 16 eventos. Usa 'log all' para ver todos o 'log clear'.\n");
        kset_color(0x07);
    }
}
EOF

cat << 'EOF' > teclado.h
#ifndef TECLADO_H
#define TECLADO_H

#define KEY_ESC    27
#define KEY_ENTER  '\n'
#define KEY_BS     '\b'
#define KEY_TAB    '\t'
#define KEY_UP     0x100
#define KEY_DOWN   0x101
#define KEY_LEFT   0x102
#define KEY_RIGHT  0x103

int teclado_getkey(void);
char teclado_getchar(void);
void teclado_readline(char *destino, int max_len);
void teclado_hist_clear(void);

#endif
EOF

cat << 'EOF' > teclado.c
#include <stdint.h>
#include "teclado.h"
#include "reloj.h"

#define HIST_MAX 20
#define CMD_MAX  128

static inline uint8_t inb(uint16_t port) {
    uint8_t result;
    __asm__ volatile("inb %1, %0" : "=a"(result) : "Nd"(port));
    return result;
}

static const char scancode_ascii[128] = {
    0,  27, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b',
    '\t', 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n',
    0, 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`',
    0, '\\', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', 0,
    '*', 0, ' '
};

static const char scancode_shift[128] = {
    0,  27, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b',
    '\t', 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n',
    0, 'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~',
    0, '|', 'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?', 0,
    '*', 0, ' '
};

static uint8_t ultimo_sc = 0;
static int shift = 0;
static int bloq_mayus = 0;
static int prefijo_e0 = 0;

static char historial[HIST_MAX][CMD_MAX];
static int hist_total = 0;

extern void kputc(char c);
extern void kprint(const char *s);
extern void shell_autocompletar(char *destino, int *idx, int max_len);

static int t_slen(const char *s) {
    int n = 0;
    while (s[n]) n++;
    return n;
}

static int t_scmp(const char *a, const char *b) {
    while (*a && (*a == *b)) { a++; b++; }
    return *(const unsigned char *)a - *(const unsigned char *)b;
}

static void t_scpy(char *d, const char *s, int max) {
    int i = 0;
    while (i < max - 1 && s[i]) { d[i] = s[i]; i++; }
    d[i] = '\0';
}

int teclado_getkey(void) {
    while (1) {
        uint8_t estado = inb(0x64);
        if (!(estado & 0x01)) {
            if (reloj_activo()) __asm__ volatile("hlt");
            continue;
        }
        uint8_t sc = inb(0x60);
        if (estado & 0x20) continue;

        if (sc == 0xE0) { prefijo_e0 = 1; continue; }
        if (prefijo_e0) {
            prefijo_e0 = 0;
            if (sc == 0x48) return KEY_UP;
            if (sc == 0x50) return KEY_DOWN;
            if (sc == 0x4B) return KEY_LEFT;
            if (sc == 0x4D) return KEY_RIGHT;
            if (sc == 0x1C) return '\n';
            if (sc == 0x35) return '/';
            continue;
        }
        if (sc == 0x2A || sc == 0x36) { shift = 1; continue; }
        if (sc == 0xAA || sc == 0xB6) { shift = 0; continue; }
        if (sc == 0x3A) { bloq_mayus = !bloq_mayus; continue; }

        if (sc & 0x80) {
            if ((sc & 0x7F) == ultimo_sc) ultimo_sc = 0;
            continue;
        }
        if (sc == ultimo_sc || sc >= 128 || scancode_ascii[sc] == 0) continue;
        ultimo_sc = sc;

        char c = scancode_ascii[sc];
        int es_letra = (c >= 'a' && c <= 'z');
        if (es_letra) {
            if (shift ^ bloq_mayus) c = scancode_shift[sc];
        } else if (shift) {
            c = scancode_shift[sc];
        }
        return (int)(unsigned char)c;
    }
}

char teclado_getchar(void) {
    while (1) {
        int k = teclado_getkey();
        if (k < 0x100) return (char)k;
    }
}

void teclado_hist_clear(void) {
    hist_total = 0;
}

static void hist_guardar(const char *linea) {
    if (!linea[0]) return;
    if (hist_total > 0 && t_scmp(historial[hist_total - 1], linea) == 0) return;
    if (hist_total < HIST_MAX) {
        t_scpy(historial[hist_total], linea, CMD_MAX);
        hist_total++;
    } else {
        for (int i = 0; i < HIST_MAX - 1; i++) {
            t_scpy(historial[i], historial[i + 1], CMD_MAX);
        }
        t_scpy(historial[HIST_MAX - 1], linea, CMD_MAX);
    }
}

static void reemplazar_linea(char *destino, int *idx, int max_len, const char *nuevo) {
    while (*idx > 0) {
        (*idx)--;
        kputc('\b');
    }
    t_scpy(destino, nuevo, max_len);
    *idx = t_slen(destino);
    kprint(destino);
}

void teclado_readline(char *destino, int max_len) {
    char borrador[CMD_MAX];
    borrador[0] = '\0';
    int idx = 0;
    int hist_pos = hist_total;
    destino[0] = '\0';

    while (1) {
        int k = teclado_getkey();
        if (k == KEY_ENTER) {
            destino[idx] = '\0';
            kputc('\n');
            hist_guardar(destino);
            break;
        } else if (k == KEY_BS) {
            if (idx > 0) {
                idx--;
                destino[idx] = '\0';
                kputc('\b');
            }
        } else if (k == KEY_TAB) {
            destino[idx] = '\0';
            shell_autocompletar(destino, &idx, max_len);
        } else if (k == KEY_UP) {
            if (hist_total > 0 && hist_pos > 0) {
                if (hist_pos == hist_total) {
                    destino[idx] = '\0';
                    t_scpy(borrador, destino, CMD_MAX);
                }
                hist_pos--;
                reemplazar_linea(destino, &idx, max_len, historial[hist_pos]);
            }
        } else if (k == KEY_DOWN) {
            if (hist_pos < hist_total) {
                hist_pos++;
                if (hist_pos == hist_total) {
                    reemplazar_linea(destino, &idx, max_len, borrador);
                } else {
                    reemplazar_linea(destino, &idx, max_len, historial[hist_pos]);
                }
            }
        } else if (k >= 0x100 || k == KEY_ESC) {
            continue;
        } else if (idx < max_len - 1) {
            destino[idx++] = (char)k;
            destino[idx] = '\0';
            kputc((char)k);
        }
    }
}
EOF

cat << 'EOF' > ata.h
#ifndef ATA_H
#define ATA_H
#include <stdint.h>

int ata_read_sector(uint32_t lba, uint8_t *buf);
int ata_write_sector(uint32_t lba, const uint8_t *buf);

#endif
EOF

cat << 'EOF' > ata.c
#include "ata.h"

#define ATA_DATA    0x1F0
#define ATA_SECCNT  0x1F2
#define ATA_LBA0    0x1F3
#define ATA_LBA1    0x1F4
#define ATA_LBA2    0x1F5
#define ATA_DRIVE   0x1F6
#define ATA_STATUS  0x1F7
#define ATA_CMD     0x1F7

static inline uint8_t inb(uint16_t port) {
    uint8_t r;
    __asm__ volatile("inb %1, %0" : "=a"(r) : "Nd"(port));
    return r;
}

static inline void outb(uint16_t port, uint8_t val) {
    __asm__ volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}

static inline uint16_t inw(uint16_t port) {
    uint16_t r;
    __asm__ volatile("inw %1, %0" : "=a"(r) : "Nd"(port));
    return r;
}

static inline void outw(uint16_t port, uint16_t val) {
    __asm__ volatile("outw %0, %1" : : "a"(val), "Nd"(port));
}

static void ata_delay(void) {
    inb(ATA_STATUS); inb(ATA_STATUS); inb(ATA_STATUS); inb(ATA_STATUS);
}

static int ata_wait_bsy(void) {
    for (int t = 0; t < 200000; t++) {
        uint8_t st = inb(ATA_STATUS);
        if (st == 0xFF) return -1;
        if (!(st & 0x80)) return 0;
    }
    return -1;
}

static int ata_wait_drq(void) {
    for (int t = 0; t < 200000; t++) {
        uint8_t st = inb(ATA_STATUS);
        if (st == 0xFF || (st & 0x21)) return -1;
        if (!(st & 0x80) && (st & 0x08)) return 0;
    }
    return -1;
}

int ata_read_sector(uint32_t lba, uint8_t *buf) {
    if (ata_wait_bsy() != 0) return -1;
    outb(ATA_DRIVE, (uint8_t)(0xE0 | ((lba >> 24) & 0x0F)));
    ata_delay();
    outb(ATA_SECCNT, 1);
    outb(ATA_LBA0, (uint8_t)(lba & 0xFF));
    outb(ATA_LBA1, (uint8_t)((lba >> 8) & 0xFF));
    outb(ATA_LBA2, (uint8_t)((lba >> 16) & 0xFF));
    outb(ATA_CMD, 0x20);

    if (ata_wait_drq() != 0) return -1;
    for (int i = 0; i < 256; i++) {
        uint16_t w = inw(ATA_DATA);
        buf[i * 2] = (uint8_t)(w & 0xFF);
        buf[i * 2 + 1] = (uint8_t)(w >> 8);
    }
    return 0;
}

int ata_write_sector(uint32_t lba, const uint8_t *buf) {
    if (ata_wait_bsy() != 0) return -1;
    outb(ATA_DRIVE, (uint8_t)(0xE0 | ((lba >> 24) & 0x0F)));
    ata_delay();
    outb(ATA_SECCNT, 1);
    outb(ATA_LBA0, (uint8_t)(lba & 0xFF));
    outb(ATA_LBA1, (uint8_t)((lba >> 8) & 0xFF));
    outb(ATA_LBA2, (uint8_t)((lba >> 16) & 0xFF));
    outb(ATA_CMD, 0x30);

    if (ata_wait_drq() != 0) return -1;
    for (int i = 0; i < 256; i++) {
        uint16_t w = (uint16_t)buf[i * 2] | ((uint16_t)buf[i * 2 + 1] << 8);
        outw(ATA_DATA, w);
    }
    outb(ATA_CMD, 0xE7);
    ata_wait_bsy();
    return 0;
}
EOF

cat << 'EOF' > fs.h
#ifndef FS_H
#define FS_H
#include <stdint.h>

#define MAX_NODOS 64
#define MAX_NOMBRE 33
#define MAX_DATOS 1024

#define NODO_LIBRE 0
#define NODO_ARCH  1
#define NODO_DIR   2

#define PERM_R 0400
#define PERM_W 0200
#define PERM_X 0100

#define ROL_ADMIN    0
#define ROL_USUARIO  1
#define ROL_INVITADO 2

typedef struct {
    uint8_t tipo;
    int16_t padre;
    uint32_t tam;
    uint16_t permisos;
    char nombre[MAX_NOMBRE];
    char datos[MAX_DATOS];
} nodo_t;

int fs_init(void);
void fs_set_rol(int rol);
void fs_reset_dir(void);
int fs_mkdir(const char *nombre);
int fs_touch(const char *nombre);
int fs_write(const char *nombre, const char *contenido);
int fs_cat(const char *nombre);
int fs_edit(const char *nombre);
int fs_chmod(const char *modo_str, const char *nombre);
int fs_cp(const char *origen, const char *destino);
int fs_mv(const char *origen, const char *destino);
void fs_find(const char *patron);
int fs_stat(const char *nombre);
void fs_df(void);
void fs_ls(const char *ruta);
void fs_tree(int16_t padre, int nivel);
int fs_cd(const char *nombre);
int fs_rma(const char *nombre);
int fs_rme(const char *nombre);
int fs_save(void);
void fs_pwd(void);

int fs_hay_cambios(void);
int fs_estado_disco(void);
void fs_contar_nodos(int *usados, int *archivos, int *dirs, uint32_t *bytes);
int fs_listar_candidatos(const char *prefijo, int solo_dirs, int solo_archs, const char *out[], int max_out);

#endif
EOF

cat << 'EOF' > fs.c
#include "fs.h"
#include "ata.h"
#include "teclado.h"
#include "audit.h"

typedef struct {
    char firma[8];
    uint32_t version;
    uint32_t total_nodos;
    uint32_t checksum;
} superbloque_t;

static nodo_t nodos[MAX_NODOS];
static int16_t dir_actual = -1;
static int rol_actual = ROL_ADMIN;
static int fs_dirty = 0;
static int fs_disco_st = -1;
static char edit_buf[MAX_DATOS];
static uint8_t sec_buf[512];

extern void kprint(const char *str);
extern void kputc(char c);
extern void kset_color(uint8_t c);
extern void kprint_dec(uint32_t v);
extern void kprint_pad(const char *s, int ancho);
extern void kclear(void);
extern void kclear_editor(const char *nombre, int bytes, int max_bytes, int modificado);
extern void kactualizar_barra_editor(const char *nombre, int bytes, int max_bytes, int modificado);
extern int kconfirmar_guardar(const char *nombre);
extern const char *kernel_usuario_corto(void);

static int slen(const char *s) {
    int n = 0;
    while (s[n]) n++;
    return n;
}

static int scmp(const char *a, const char *b) {
    while (*a && (*a == *b)) { a++; b++; }
    return *(const unsigned char *)a - *(const unsigned char *)b;
}

static void scpy(char *d, const char *s, int max) {
    int i = 0;
    while (i < max - 1 && s[i]) { d[i] = s[i]; i++; }
    d[i] = '\0';
}

static char a_minuscula(char c) {
    if (c >= 'A' && c <= 'Z') return (char)(c + ('a' - 'A'));
    return c;
}

static int empieza_con(const char *str, const char *pre) {
    while (*pre) {
        if (*str++ != *pre++) return 0;
    }
    return 1;
}

static int contiene_ci(const char *texto, const char *patron) {
    if (!patron[0]) return 1;
    for (int i = 0; texto[i]; i++) {
        int j = 0;
        while (patron[j] && texto[i + j] &&
               a_minuscula(texto[i + j]) == a_minuscula(patron[j])) {
            j++;
        }
        if (patron[j] == '\0') return 1;
    }
    return 0;
}

static uint32_t calc_checksum(void) {
    uint32_t sum = 0;
    const uint8_t *p = (const uint8_t *)nodos;
    for (uint32_t i = 0; i < sizeof(nodos); i++) {
        sum = (sum * 31) + p[i];
    }
    return sum;
}

static void imprimir_permisos(uint8_t tipo, uint16_t p) {
    kputc(tipo == NODO_DIR ? 'd' : '-');
    kputc((p & 0400) ? 'r' : '-');
    kputc((p & 0200) ? 'w' : '-');
    kputc((p & 0100) ? 'x' : '-');
    kputc((p & 0040) ? 'r' : '-');
    kputc((p & 0020) ? 'w' : '-');
    kputc((p & 0010) ? 'x' : '-');
    kputc((p & 0004) ? 'r' : '-');
    kputc((p & 0002) ? 'w' : '-');
    kputc((p & 0001) ? 'x' : '-');
}

static void imprimir_octal(uint16_t p) {
    kputc('0');
    kputc((char)('0' + ((p >> 6) & 7)));
    kputc((char)('0' + ((p >> 3) & 7)));
    kputc((char)('0' + (p & 7)));
}

static int dir_permiso(uint16_t bit) {
    if (dir_actual == -1) return 1;
    return (nodos[dir_actual].permisos & bit) != 0;
}

static int puede_escribir_rol(void) {
    if (rol_actual == ROL_INVITADO) {
        audit_registrar(LOG_ALERT, kernel_usuario_corto(), "DENEGADO", "Invitado intento escribir en FS");
        kprint("Permiso denegado: el invitado solo tiene permisos de lectura.\n");
        return 0;
    }
    return 1;
}

static int puede_eliminar_rol(const char *tipo_txt) {
    if (rol_actual == ROL_INVITADO) {
        audit_registrar(LOG_ALERT, kernel_usuario_corto(), "DENEGADO", "Invitado intento eliminar");
        kprint("Permiso denegado: el invitado solo tiene permisos de lectura.\n");
        return 0;
    }
    if (rol_actual == ROL_USUARIO) {
        audit_registrar(LOG_ALERT, kernel_usuario_corto(), "DENEGADO", "Usuario comun intento eliminar");
        kprint("Permiso denegado: el usuario común no tiene permiso para eliminar ");
        kprint(tipo_txt);
        kprint(".\n");
        return 0;
    }
    return 1;
}

static int fs_load(void) {
    if (ata_read_sector(1, sec_buf) != 0) return -2;
    superbloque_t *sb = (superbloque_t *)sec_buf;
    const char *magic = "TIC340FS";
    for (int i = 0; i < 8; i++) {
        if (sb->firma[i] != magic[i]) return -1;
    }
    if (sb->version != 1 || sb->total_nodos != MAX_NODOS) return -1;
    uint32_t esperada = sb->checksum;

    uint8_t *dest = (uint8_t *)nodos;
    uint32_t total = sizeof(nodos);
    uint32_t sectores = (total + 511) / 512;

    for (uint32_t s = 0; s < sectores; s++) {
        if (ata_read_sector(2 + s, sec_buf) != 0) return -1;
        uint32_t offset = s * 512;
        uint32_t copiar = (total - offset < 512) ? (total - offset) : 512;
        for (uint32_t b = 0; b < copiar; b++) {
            dest[offset + b] = sec_buf[b];
        }
    }
    if (calc_checksum() != esperada) return -1;
    return 0;
}

int fs_init(void) {
    for (int i = 0; i < MAX_NODOS; i++) {
        nodos[i].tipo = NODO_LIBRE;
        nodos[i].padre = -1;
        nodos[i].tam = 0;
        nodos[i].permisos = 0;
    }
    int r = fs_load();
    fs_disco_st = r;
    fs_dirty = 0;
    if (r != 0) {
        for (int i = 0; i < MAX_NODOS; i++) nodos[i].tipo = NODO_LIBRE;
    }
    return r;
}

void fs_set_rol(int rol) {
    rol_actual = rol;
}

void fs_reset_dir(void) {
    dir_actual = -1;
}

int fs_hay_cambios(void) {
    return fs_dirty;
}

int fs_estado_disco(void) {
    return fs_disco_st;
}

void fs_contar_nodos(int *usados, int *archivos, int *dirs, uint32_t *bytes) {
    int u = 0, a = 0, d = 0;
    uint32_t b = 0;
    for (int i = 0; i < MAX_NODOS; i++) {
        if (nodos[i].tipo != NODO_LIBRE) {
            u++;
            if (nodos[i].tipo == NODO_ARCH) {
                a++;
                b += nodos[i].tam;
            } else if (nodos[i].tipo == NODO_DIR) {
                d++;
            }
        }
    }
    if (usados) *usados = u;
    if (archivos) *archivos = a;
    if (dirs) *dirs = d;
    if (bytes) *bytes = b;
}

static int resolver_dir(const char *ruta, int16_t *salida);

static int nombre_valido(const char *nombre) {
    int n = slen(nombre);
    if (n == 0) { kprint("Error: falta el nombre.\n"); return 0; }
    if (n > MAX_NOMBRE - 1) { kprint("Error: el nombre admite hasta 32 caracteres.\n"); return 0; }
    if (scmp(nombre, ".") == 0 || scmp(nombre, "..") == 0) { kprint("Error: nombre reservado.\n"); return 0; }
    for (int i = 0; i < n; i++) {
        if (nombre[i] == '/' || nombre[i] == ' ') {
            kprint("Error: el nombre no puede tener '/' ni espacios.\n");
            return 0;
        }
    }
    return 1;
}

static int nodo_libre(void) {
    for (int i = 0; i < MAX_NODOS; i++)
        if (nodos[i].tipo == NODO_LIBRE) return i;
    return -1;
}

static int buscar(const char *nombre, int16_t padre) {
    for (int i = 0; i < MAX_NODOS; i++)
        if (nodos[i].tipo != NODO_LIBRE && nodos[i].padre == padre && scmp(nodos[i].nombre, nombre) == 0)
            return i;
    return -1;
}

static int es_descendiente(int16_t posible_hijo, int16_t ancestro) {
    int16_t cur = posible_hijo;
    int guarda = 0;
    while (cur != -1 && guarda++ < MAX_NODOS) {
        if (cur == ancestro) return 1;
        cur = nodos[cur].padre;
    }
    return 0;
}

static void pwd_rec(int16_t d) {
    if (d == -1) return;
    pwd_rec(nodos[d].padre);
    kputc('/');
    kprint(nodos[d].nombre);
}

static void imprimir_ruta_nodo(int16_t id) {
    if (id == -1) kputc('/');
    else pwd_rec(id);
}

int fs_listar_candidatos(const char *prefijo, int solo_dirs, int solo_archs, const char *out[], int max_out) {
    if (!dir_permiso(PERM_R)) return 0;
    int n = 0;
    for (int i = 0; i < MAX_NODOS && n < max_out; i++) {
        if (nodos[i].tipo == NODO_LIBRE || nodos[i].padre != dir_actual) continue;
        if (solo_dirs && nodos[i].tipo != NODO_DIR) continue;
        if (solo_archs && nodos[i].tipo != NODO_ARCH) continue;
        if (empieza_con(nodos[i].nombre, prefijo)) {
            out[n++] = nodos[i].nombre;
        }
    }
    return n;
}

int fs_mkdir(const char *nombre) {
    if (!puede_escribir_rol()) return -1;
    if (!nombre_valido(nombre)) return -1;
    if (!dir_permiso(PERM_W)) {
        kprint("Permiso denegado: el directorio actual no permite escritura (w).\n");
        return -1;
    }
    if (buscar(nombre, dir_actual) != -1) {
        kprint("Error: ya existe un elemento con ese nombre.\n");
        return -1;
    }
    int i = nodo_libre();
    if (i == -1) { kprint("Error: no quedan nodos libres (máximo 64).\n"); return -1; }
    nodos[i].tipo = NODO_DIR;
    nodos[i].padre = dir_actual;
    nodos[i].tam = 0;
    nodos[i].permisos = 0755;
    scpy(nodos[i].nombre, nombre, MAX_NOMBRE);
    fs_dirty = 1;
    return i;
}

int fs_touch(const char *nombre) {
    if (!puede_escribir_rol()) return -1;
    if (!nombre_valido(nombre)) return -1;
    if (!dir_permiso(PERM_W)) {
        kprint("Permiso denegado: el directorio actual no permite escritura (w).\n");
        return -1;
    }
    int ex = buscar(nombre, dir_actual);
    if (ex != -1) return ex;
    int i = nodo_libre();
    if (i == -1) { kprint("Error: no quedan nodos libres (máximo 64).\n"); return -1; }
    nodos[i].tipo = NODO_ARCH;
    nodos[i].padre = dir_actual;
    nodos[i].tam = 0;
    nodos[i].permisos = 0644;
    scpy(nodos[i].nombre, nombre, MAX_NOMBRE);
    nodos[i].datos[0] = '\0';
    fs_dirty = 1;
    return i;
}

int fs_write(const char *nombre, const char *contenido) {
    if (!puede_escribir_rol()) return -1;
    int i = buscar(nombre, dir_actual);
    if (i == -1 || nodos[i].tipo != NODO_ARCH) {
        kprint("Error: el archivo no existe.\n");
        return -1;
    }
    if (!(nodos[i].permisos & PERM_W)) {
        kprint("Permiso denegado: archivo sin permiso de escritura (w).\n");
        return -1;
    }
    scpy(nodos[i].datos, contenido, MAX_DATOS);
    nodos[i].tam = (uint32_t)slen(nodos[i].datos);
    fs_dirty = 1;
    return 0;
}

int fs_cat(const char *nombre) {
    int i = buscar(nombre, dir_actual);
    if (i == -1 || nodos[i].tipo != NODO_ARCH) {
        kprint("Error: archivo no encontrado.\n");
        return -1;
    }
    if (!(nodos[i].permisos & PERM_R)) {
        kprint("Permiso denegado: archivo sin permiso de lectura (r).\n");
        return -1;
    }
    kprint(nodos[i].datos);
    kprint("\n");
    return 0;
}

static void editor_dibujar(const char *nombre, const char *buf, int len, int mod) {
    kclear_editor(nombre, len, MAX_DATOS - 1, mod);
    kprint(buf);
}

int fs_edit(const char *nombre) {
    if (!puede_escribir_rol()) return -1;
    int recien_creado = 0;
    int dirty_antes = fs_dirty;
    int i = buscar(nombre, dir_actual);
    if (i == -1) {
        i = fs_touch(nombre);
        if (i == -1) return -1;
        recien_creado = 1;
    }
    if (nodos[i].tipo != NODO_ARCH) {
        kprint("Error: no se puede editar un directorio.\n");
        return -1;
    }
    if (!(nodos[i].permisos & PERM_R)) {
        kprint("Permiso denegado: archivo sin permiso de lectura (r).\n");
        return -1;
    }
    if (!(nodos[i].permisos & PERM_W)) {
        kprint("Permiso denegado: archivo sin permiso de escritura (w).\n");
        return -1;
    }

    scpy(edit_buf, nodos[i].datos, MAX_DATOS);
    int len = slen(edit_buf);
    int mod = recien_creado;
    editor_dibujar(nombre, edit_buf, len, mod);

    int guardar = 0;
    int sin_cambios = 0;
    while (1) {
        int k = teclado_getkey();
        if (k == KEY_ESC) {
            mod = recien_creado || (scmp(edit_buf, nodos[i].datos) != 0);
            if (!mod) {
                sin_cambios = 1;
                break;
            }
            int decision = kconfirmar_guardar(nombre);
            if (decision == -1) {
                editor_dibujar(nombre, edit_buf, len, mod);
                continue;
            }
            guardar = decision;
            break;
        } else if (k == KEY_BS) {
            if (len > 0) {
                len--;
                edit_buf[len] = '\0';
                mod = recien_creado || (scmp(edit_buf, nodos[i].datos) != 0);
                editor_dibujar(nombre, edit_buf, len, mod);
            }
        } else if (k == KEY_TAB) {
            for (int s = 0; s < 2 && len < MAX_DATOS - 1; s++) {
                edit_buf[len++] = ' ';
                edit_buf[len] = '\0';
                kputc(' ');
            }
            mod = recien_creado || (scmp(edit_buf, nodos[i].datos) != 0);
            kactualizar_barra_editor(nombre, len, MAX_DATOS - 1, mod);
        } else if (k >= 0x100) {
            continue;
        } else if (len < MAX_DATOS - 1) {
            edit_buf[len++] = (char)k;
            edit_buf[len] = '\0';
            kputc((char)k);
            mod = recien_creado || (scmp(edit_buf, nodos[i].datos) != 0);
            kactualizar_barra_editor(nombre, len, MAX_DATOS - 1, mod);
        }
    }

    kclear();
    if (sin_cambios) {
        kprint("Sin cambios en '");
        kprint(nombre);
        kprint("'.\n");
    } else if (guardar) {
        scpy(nodos[i].datos, edit_buf, MAX_DATOS);
        nodos[i].tam = (uint32_t)slen(nodos[i].datos);
        fs_dirty = 1;
        audit_registrar(LOG_INFO, kernel_usuario_corto(), "EDITAR", nombre);
        kprint("Archivo '");
        kprint(nombre);
        kprint("' guardado en RAM (");
        kprint_dec(nodos[i].tam);
        kprint(" bytes). Usa 'save' para persistir en disco.\n");
    } else {
        if (recien_creado) {
            nodos[i].tipo = NODO_LIBRE;
            nodos[i].padre = -1;
            fs_dirty = dirty_antes;
        }
        kprint("Cambios descartados en '");
        kprint(nombre);
        kprint("'. No se guardó la edición.\n");
    }
    return 0;
}

int fs_chmod(const char *modo_str, const char *nombre) {
    if (rol_actual != ROL_ADMIN) {
        audit_registrar(LOG_ALERT, kernel_usuario_corto(), "DENEGADO", "chmod no autorizado");
        kprint("Permiso denegado: solo el Administrador puede cambiar permisos.\n");
        return -1;
    }
    if (slen(modo_str) != 3 ||
        modo_str[0] < '0' || modo_str[0] > '7' ||
        modo_str[1] < '0' || modo_str[1] > '7' ||
        modo_str[2] < '0' || modo_str[2] > '7') {
        kprint("Uso: chmod <modo> <archivo/dir> (ej: chmod 644 nota.txt)\n");
        return -1;
    }
    int i = buscar(nombre, dir_actual);
    if (i == -1) {
        kprint("Error: archivo o directorio no encontrado.\n");
        return -1;
    }
    uint16_t u = (uint16_t)(modo_str[0] - '0');
    uint16_t g = (uint16_t)(modo_str[1] - '0');
    uint16_t o = (uint16_t)(modo_str[2] - '0');
    nodos[i].permisos = (uint16_t)((u << 6) | (g << 3) | o);
    fs_dirty = 1;
    {
        char det[40]; int p = 0;
        for (int k = 0; k < 3 && p < 38; k++) det[p++] = modo_str[k];
        det[p++] = ' ';
        for (int k = 0; nodos[i].nombre[k] && p < 39; k++) det[p++] = nodos[i].nombre[k];
        det[p] = '\0';
        audit_registrar(LOG_WARN, kernel_usuario_corto(), "CHMOD", det);
    }

    kprint("Permisos actualizados: ");
    imprimir_permisos(nodos[i].tipo, nodos[i].permisos);
    kprint("  ");
    kprint(nodos[i].nombre);
    kprint("\n");
    return 0;
}

/* Copiar archivo: cp <origen> <destino | directorio> */
int fs_cp(const char *origen, const char *destino) {
    if (!puede_escribir_rol()) return -1;

    int src = buscar(origen, dir_actual);
    if (src == -1) {
        kprint("Error: archivo origen '"); kprint(origen); kprint("' no encontrado.\n");
        return -1;
    }
    if (nodos[src].tipo != NODO_ARCH) {
        kprint("Error: '"); kprint(origen); kprint("' es un directorio. 'cp' solo copia archivos.\n");
        return -1;
    }
    if (!(nodos[src].permisos & PERM_R)) {
        kprint("Permiso denegado: archivo origen sin permiso de lectura (r).\n");
        return -1;
    }

    /* Comprobar si destino es un directorio destino (/, .. o carpeta existente) */
    int es_dir_dest = 0;
    int16_t dir_dest = dir_actual;
    const char *nombre_final = destino;

    if (scmp(destino, "/") == 0) {
        es_dir_dest = 1;
        dir_dest = -1;
        nombre_final = nodos[src].nombre;
    } else if (scmp(destino, "..") == 0) {
        es_dir_dest = 1;
        dir_dest = (dir_actual == -1) ? -1 : nodos[dir_actual].padre;
        nombre_final = nodos[src].nombre;
    } else {
        int ex = buscar(destino, dir_actual);
        if (ex != -1 && nodos[ex].tipo == NODO_DIR) {
            es_dir_dest = 1;
            dir_dest = (int16_t)ex;
            nombre_final = nodos[src].nombre;
        }
    }

    if (es_dir_dest) {
        if (dir_dest != -1) {
            if (!(nodos[dir_dest].permisos & PERM_X) || !(nodos[dir_dest].permisos & PERM_W)) {
                kprint("Permiso denegado: directorio destino sin permiso de acceso/escritura (wx).\n");
                return -1;
            }
        }
        if (dir_dest == dir_actual) {
            kprint("Error: origen y destino son el mismo archivo.\n");
            return -1;
        }
    } else {
        if (!dir_permiso(PERM_W)) {
            kprint("Permiso denegado: el directorio actual no permite escritura (w).\n");
            return -1;
        }
        if (!nombre_valido(destino)) return -1;
    }

    int dst = buscar(nombre_final, dir_dest);
    if (dst == src) {
        kprint("Error: origen y destino son el mismo archivo.\n");
        return -1;
    }
    if (dst != -1) {
        if (nodos[dst].tipo != NODO_ARCH) {
            kprint("Error: ya existe un directorio con ese nombre en el destino.\n");
            return -1;
        }
        if (!(nodos[dst].permisos & PERM_W)) {
            kprint("Permiso denegado: el archivo destino no permite escritura (w).\n");
            return -1;
        }
    } else {
        dst = nodo_libre();
        if (dst == -1) {
            kprint("Error: no quedan nodos libres (máximo 64).\n");
            return -1;
        }
        nodos[dst].tipo = NODO_ARCH;
        nodos[dst].padre = dir_dest;
        nodos[dst].permisos = nodos[src].permisos;
        scpy(nodos[dst].nombre, nombre_final, MAX_NOMBRE);
    }

    scpy(nodos[dst].datos, nodos[src].datos, MAX_DATOS);
    nodos[dst].tam = nodos[src].tam;
    fs_dirty = 1;

    kprint("Copiado: ");
    imprimir_ruta_nodo((int16_t)src);
    kprint(" -> ");
    imprimir_ruta_nodo((int16_t)dst);
    kprint("\n");
    return 0;
}

/* Mover o renombrar archivo/directorio: mv <origen> <nuevo_nombre | directorio> */
int fs_mv(const char *origen, const char *destino) {
    if (!puede_escribir_rol()) return -1;
    if (!dir_permiso(PERM_W)) {
        kprint("Permiso denegado: el directorio actual no permite escritura (w).\n");
        return -1;
    }

    int src = buscar(origen, dir_actual);
    if (src == -1) {
        kprint("Error: '"); kprint(origen); kprint("' no encontrado.\n");
        return -1;
    }
    if (!(nodos[src].permisos & PERM_W)) {
        kprint("Permiso denegado: '"); kprint(origen); kprint("' no tiene permiso de escritura (w).\n");
        return -1;
    }

    /* Comprobar si destino es una carpeta destino (/, .. o subdirectorio) */
    int es_mover = 0;
    int16_t dir_dest = dir_actual;

    if (scmp(destino, "/") == 0) {
        es_mover = 1;
        dir_dest = -1;
    } else if (scmp(destino, "..") == 0) {
        es_mover = 1;
        dir_dest = (dir_actual == -1) ? -1 : nodos[dir_actual].padre;
    } else {
        int ex = buscar(destino, dir_actual);
        if (ex != -1) {
            if (nodos[ex].tipo == NODO_DIR) {
                es_mover = 1;
                dir_dest = (int16_t)ex;
            } else {
                kprint("Error: ya existe un archivo llamado '");
                kprint(destino);
                kprint("'. Usa otro nombre.\n");
                return -1;
            }
        }
    }

    if (es_mover) {
        if (dir_dest == dir_actual) {
            kprint("Aviso: el elemento ya se encuentra en ese directorio.\n");
            return 0;
        }
        if (nodos[src].tipo == NODO_DIR && es_descendiente(dir_dest, (int16_t)src)) {
            kprint("Error: no se puede mover un directorio dentro de sí mismo.\n");
            return -1;
        }
        if (dir_dest != -1) {
            if (!(nodos[dir_dest].permisos & PERM_X) || !(nodos[dir_dest].permisos & PERM_W)) {
                kprint("Permiso denegado: directorio destino sin permiso de acceso/escritura (wx).\n");
                return -1;
            }
        }
        if (buscar(nodos[src].nombre, dir_dest) != -1) {
            kprint("Error: ya existe un elemento con ese nombre en el directorio destino.\n");
            return -1;
        }
        nodos[src].padre = dir_dest;
        fs_dirty = 1;
        kprint("Movido a: ");
        imprimir_ruta_nodo((int16_t)src);
        kprint("\n");
        return 0;
    }

    if (!nombre_valido(destino)) return -1;
    scpy(nodos[src].nombre, destino, MAX_NOMBRE);
    fs_dirty = 1;
    kprint("Renombrado: '"); kprint(origen); kprint("' -> '"); kprint(destino); kprint("'\n");
    return 0;
}

static void find_rec(int16_t padre, const char *patron, int *total) {
    for (int i = 0; i < MAX_NODOS; i++) {
        if (nodos[i].tipo == NODO_LIBRE || nodos[i].padre != padre) continue;

        if (contiene_ci(nodos[i].nombre, patron)) {
            (*total)++;
            kset_color(0x0B);
            kprint("  [NOMBRE]    ");
            kset_color(0x0F);
            imprimir_ruta_nodo((int16_t)i);
            if (nodos[i].tipo == NODO_DIR) kputc('/');
            kset_color(0x07);
            kprint("\n");
        }

        if (nodos[i].tipo == NODO_ARCH && (nodos[i].permisos & PERM_R)) {
            if (contiene_ci(nodos[i].datos, patron)) {
                (*total)++;
                kset_color(0x0E);
                kprint("  [CONTENIDO] ");
                kset_color(0x07);
                imprimir_ruta_nodo((int16_t)i);
                kprint("\n");
            }
        }

        if (nodos[i].tipo == NODO_DIR &&
            (nodos[i].permisos & PERM_R) && (nodos[i].permisos & PERM_X)) {
            find_rec((int16_t)i, patron, total);
        }
    }
}

void fs_find(const char *patron) {
    if (!patron || !patron[0]) {
        kprint("Uso: find <texto>   (busca en nombres y contenido de archivos)\n");
        return;
    }
    kset_color(0x0D);
    kprint("=== Búsqueda en TIC340FS: \""); kprint(patron); kprint("\" ===\n");
    kset_color(0x07);
    int total = 0;
    find_rec(-1, patron, &total);
    if (total == 0) {
        kprint("  No se encontraron coincidencias.\n");
    } else {
        kset_color(0x0A);
        kprint("Total: "); kprint_dec((uint32_t)total);
        kprint(total == 1 ? " coincidencia.\n" : " coincidencias.\n");
        kset_color(0x07);
    }
}

int fs_stat(const char *nombre) {
    if (scmp(nombre, "/") == 0 || (scmp(nombre, ".") == 0 && dir_actual == -1)) {
        int hijos = 0;
        for (int i = 0; i < MAX_NODOS; i++)
            if (nodos[i].tipo != NODO_LIBRE && nodos[i].padre == -1) hijos++;
        kset_color(0x0D); kprint("=== Información del nodo (stat) ===\n");
        kset_color(0x0B); kprint("  Inodo    : "); kset_color(0x0F); kprint("raíz (-1)  |  Tipo: Directorio raíz\n");
        kset_color(0x0B); kprint("  Ruta     : "); kset_color(0x0F); kprint("/\n");
        kset_color(0x0B); kprint("  Permisos : "); kset_color(0x07); kprint("drwxr-xr-x (0755)\n");
        kset_color(0x0B); kprint("  Hijos    : "); kset_color(0x07); kprint_dec((uint32_t)hijos); kprint(" elemento(s)\n");
        return 0;
    }

    int idx = (scmp(nombre, ".") == 0) ? (int)dir_actual : buscar(nombre, dir_actual);
    if (idx == -1) {
        kprint("Error: '"); kprint(nombre); kprint("' no encontrado.\n");
        return -1;
    }

    nodo_t *nd = &nodos[idx];
    kset_color(0x0D); kprint("=== Información del nodo (stat) ===\n");
    kset_color(0x0B); kprint("  Inodo    : ");
    kset_color(0x0F); kputc('#'); kprint_dec((uint32_t)idx);
    kset_color(0x0B); kprint("    Tipo: ");
    kset_color(0x0F); kprint(nd->tipo == NODO_DIR ? "Directorio\n" : "Archivo regular\n");

    kset_color(0x0B); kprint("  Nombre   : ");
    kset_color(0x0F); kprint(nd->nombre);
    kset_color(0x0B); kprint("    Ruta: ");
    kset_color(0x07); imprimir_ruta_nodo((int16_t)idx);
    if (nd->tipo == NODO_DIR) kputc('/');
    kprint("\n");

    kset_color(0x0B); kprint("  Permisos : ");
    kset_color(0x0A); imprimir_permisos(nd->tipo, nd->permisos);
    kset_color(0x07); kprint("  (octal "); imprimir_octal(nd->permisos); kprint(")  [");
    kprint((nd->permisos & PERM_R) ? "R:Sí " : "R:No ");
    kprint((nd->permisos & PERM_W) ? "W:Sí " : "W:No ");
    kprint((nd->permisos & PERM_X) ? "X:Sí]\n" : "X:No]\n");

    if (nd->tipo == NODO_ARCH) {
        kset_color(0x0B); kprint("  Tamaño   : ");
        kset_color(0x0F); kprint_dec(nd->tam);
        kset_color(0x07); kprint(" / "); kprint_dec(MAX_DATOS); kprint(" bytes\n");
    } else {
        int hijos = 0;
        for (int j = 0; j < MAX_NODOS; j++)
            if (nodos[j].tipo != NODO_LIBRE && nodos[j].padre == idx) hijos++;
        kset_color(0x0B); kprint("  Contenido: ");
        kset_color(0x0F); kprint_dec((uint32_t)hijos);
        kset_color(0x07); kprint(" elemento(s) directo(s)\n");
    }

    kset_color(0x0B); kprint("  Padre    : ");
    kset_color(0x07);
    if (nd->padre == -1) kprint("/ (raíz)\n");
    else {
        kputc('#'); kprint_dec((uint32_t)nd->padre);
        kprint(" ("); imprimir_ruta_nodo(nd->padre); kprint(")\n");
    }
    return 0;
}

void fs_df(void) {
    int usados = 0, archs = 0, dirs = 0;
    uint32_t bytes_usados = 0;
    fs_contar_nodos(&usados, &archs, &dirs, &bytes_usados);
    int libres = MAX_NODOS - usados;
    int pct_nodos = (usados * 100) / MAX_NODOS;
    uint32_t cap_datos = MAX_NODOS * MAX_DATOS;
    uint32_t pct_datos = (bytes_usados * 100) / cap_datos;
    uint32_t sectores_tabla = ((uint32_t)sizeof(nodos) + 511u) / 512u;

    kset_color(0x0D);
    kprint("=== Espacio del Sistema de Archivos (TIC340FS) ===\n");

    kset_color(0x0B); kprint("  Nodos    : ");
    kset_color(0x0F); kprint_dec((uint32_t)usados);
    kset_color(0x07); kprint(" / "); kprint_dec(MAX_NODOS);
    kprint(" usados ("); kprint_dec((uint32_t)pct_nodos); kprint("%)  [");
    int llenos = (usados * 20) / MAX_NODOS;
    kset_color(pct_nodos >= 80 ? 0x0C : 0x0A);
    for (int i = 0; i < 20; i++) kputc(i < llenos ? '#' : '.');
    kset_color(0x07); kprint("]\n");

    kset_color(0x0B); kprint("  Desglose : ");
    kset_color(0x07); kprint("Archivos="); kprint_dec((uint32_t)archs);
    kprint("  |  Directorios="); kprint_dec((uint32_t)dirs);
    kprint("  |  Libres="); kset_color(0x0A); kprint_dec((uint32_t)libres);
    kset_color(0x07); kprint("\n");

    kset_color(0x0B); kprint("  Datos    : ");
    kset_color(0x0F); kprint_dec(bytes_usados);
    kset_color(0x07); kprint(" / "); kprint_dec(cap_datos);
    kprint(" bytes ("); kprint_dec(pct_datos); kprint("%)\n");

    kset_color(0x0B); kprint("  Disco ATA: ");
    kset_color(0x07); kprint("Superbloque LBA 1 + ");
    kprint_dec(sectores_tabla); kprint(" sectores de nodos (LBA 2..");
    kprint_dec(1 + sectores_tabla); kprint(")\n");

    kset_color(0x0B); kprint("  Estado   : ");
    if (fs_disco_st == -2) {
        kset_color(0x0C); kprint("Sin disco ATA (solo RAM)");
    } else if (fs_dirty) {
        kset_color(0x0E); kprint("Hay cambios sin guardar en disco (usa 'save')");
    } else {
        kset_color(0x0A); kprint("Sincronizado con disco ATA");
    }
    kset_color(0x07); kprint("\n");
}

void fs_ls(const char *ruta) {
    int16_t d = dir_actual;
    if (ruta && ruta[0] && resolver_dir(ruta, &d) != 0) return;
    if (d != -1 && !(nodos[d].permisos & PERM_R)) {
        kprint("Permiso denegado: directorio sin permiso de lectura (r).\n");
        return;
    }
    int hay = 0;
    for (int i = 0; i < MAX_NODOS; i++) {
        if (nodos[i].tipo != NODO_LIBRE && nodos[i].padre == d) {
            hay = 1;
            imprimir_permisos(nodos[i].tipo, nodos[i].permisos);
            kprint("  ");
            kprint(nodos[i].nombre);
            if (nodos[i].tipo == NODO_DIR) kprint("/\n");
            else kprint("\n");
        }
    }
    if (!hay) kprint("(directorio vacío)\n");
}

void fs_tree(int16_t padre, int nivel) {
    if (padre == -1 && nivel == 0) kprint("/\n");
    for (int i = 0; i < MAX_NODOS; i++) {
        if (nodos[i].tipo != NODO_LIBRE && nodos[i].padre == padre) {
            for (int j = 0; j < nivel; j++) kprint("  ");
            kprint("|- ");
            imprimir_permisos(nodos[i].tipo, nodos[i].permisos);
            kprint(" ");
            kprint(nodos[i].nombre);
            if (nodos[i].tipo == NODO_DIR) {
                kprint("/\n");
                fs_tree((int16_t)i, nivel + 1);
            } else {
                kprint("\n");
            }
        }
    }
}

static int resolver_dir(const char *ruta, int16_t *salida) {
    int16_t d = (ruta[0] == '/') ? -1 : dir_actual;
    const char *p = ruta;
    char comp[MAX_NOMBRE];
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        int n = 0, largo = 0;
        while (*p && *p != '/') {
            if (n < MAX_NOMBRE - 1) comp[n++] = *p;
            largo++;
            p++;
        }
        comp[n] = '\0';
        if (largo > MAX_NOMBRE - 1) { kprint("Error: nombre demasiado largo en la ruta.\n"); return -1; }
        if (scmp(comp, ".") == 0) continue;
        if (scmp(comp, "..") == 0) {
            if (d != -1) d = nodos[d].padre;
            continue;
        }
        int i = buscar(comp, d);
        if (i == -1 || nodos[i].tipo != NODO_DIR) {
            kprint("Directorio no encontrado: ");
            kprint(comp);
            kprint("\n");
            return -1;
        }
        if (!(nodos[i].permisos & PERM_X)) {
            kprint("Permiso denegado: '");
            kprint(comp);
            kprint("' no tiene permiso de acceso (x).\n");
            return -1;
        }
        d = (int16_t)i;
    }
    *salida = d;
    return 0;
}

int fs_cd(const char *ruta) {
    int16_t d;
    if (resolver_dir(ruta, &d) != 0) return -1;
    dir_actual = d;
    return 0;
}

int fs_rma(const char *nombre) {
    if (!puede_eliminar_rol("archivos")) return -1;
    if (!dir_permiso(PERM_W)) {
        kprint("Permiso denegado: el directorio actual no permite escritura (w).\n");
        return -1;
    }
    int i = buscar(nombre, dir_actual);
    if (i == -1) { kprint("Error: archivo no encontrado.\n"); return -1; }
    if (nodos[i].tipo != NODO_ARCH) {
        kprint("Error: '");
        kprint(nombre);
        kprint("' es un directorio. Usa 'rme' para eliminar directorios.\n");
        return -1;
    }
    if (!(nodos[i].permisos & PERM_W)) {
        kprint("Permiso denegado: archivo protegido sin permiso de escritura (w).\n");
        return -1;
    }
    nodos[i].tipo = NODO_LIBRE;
    nodos[i].padre = -1;
    fs_dirty = 1;
    audit_registrar(LOG_WARN, kernel_usuario_corto(), "ELIM_ARCH", nombre);
    kprint("Archivo '");
    kprint(nombre);
    kprint("' eliminado correctamente.\n");
    return 0;
}

int fs_rme(const char *nombre) {
    if (!puede_eliminar_rol("directorios")) return -1;
    if (!dir_permiso(PERM_W)) {
        kprint("Permiso denegado: el directorio actual no permite escritura (w).\n");
        return -1;
    }
    int i = buscar(nombre, dir_actual);
    if (i == -1) { kprint("Error: directorio no encontrado.\n"); return -1; }
    if (nodos[i].tipo != NODO_DIR) {
        kprint("Error: '");
        kprint(nombre);
        kprint("' es un archivo. Usa 'rma' para eliminar archivos.\n");
        return -1;
    }
    if (!(nodos[i].permisos & PERM_W)) {
        kprint("Permiso denegado: directorio protegido sin permiso de escritura (w).\n");
        return -1;
    }
    for (int j = 0; j < MAX_NODOS; j++) {
        if (nodos[j].tipo != NODO_LIBRE && nodos[j].padre == i) {
            kprint("Error: el directorio no está vacío. Elimina primero su contenido.\n");
            return -1;
        }
    }
    nodos[i].tipo = NODO_LIBRE;
    nodos[i].padre = -1;
    fs_dirty = 1;
    audit_registrar(LOG_WARN, kernel_usuario_corto(), "ELIM_DIR", nombre);
    kprint("Directorio '");
    kprint(nombre);
    kprint("' eliminado correctamente.\n");
    return 0;
}

int fs_save(void) {
    if (!puede_escribir_rol()) return -1;
    for (int i = 0; i < 512; i++) sec_buf[i] = 0;
    superbloque_t *sb = (superbloque_t *)sec_buf;
    const char *magic = "TIC340FS";
    for (int i = 0; i < 8; i++) sb->firma[i] = magic[i];
    sb->version = 1;
    sb->total_nodos = MAX_NODOS;
    sb->checksum = calc_checksum();

    if (ata_write_sector(1, sec_buf) != 0) {
        fs_disco_st = -2;
        kprint("Error: no se detectó disco ATA en IDE Primario Maestro.\n");
        return -1;
    }

    const uint8_t *src = (const uint8_t *)nodos;
    uint32_t total = sizeof(nodos);
    uint32_t sectores = (total + 511) / 512;

    for (uint32_t s = 0; s < sectores; s++) {
        for (int b = 0; b < 512; b++) sec_buf[b] = 0;
        uint32_t offset = s * 512;
        uint32_t copiar = (total - offset < 512) ? (total - offset) : 512;
        for (uint32_t b = 0; b < copiar; b++) {
            sec_buf[b] = src[offset + b];
        }
        if (ata_write_sector(2 + s, sec_buf) != 0) {
            kprint("Error escribiendo tabla de nodos en disco ATA.\n");
            return -1;
        }
    }

    fs_disco_st = 0;
    fs_dirty = 0;
    audit_registrar(LOG_OK, kernel_usuario_corto(), "SAVE_ATA", "TIC340FS persistido en disco");
    kprint("TIC340FS guardado en disco ATA (LBA 1..N) correctamente.\n");
    return 0;
}

void fs_pwd(void) {
    imprimir_ruta_nodo(dir_actual);
}
EOF

cat << 'EOF' > mem.h
#ifndef MEM_H
#define MEM_H
#include <stdint.h>

void gdt_init(void);
void idt_init(void);
void paginacion_init(uint32_t ram_kb);
void mem_comando(const char *args);
uint32_t mem_ram_mb(void);
uint32_t mem_kernel_kb(void);
uint32_t mem_pf_total(void);
int mem_paginacion_activa(void);

#endif
EOF

cat << 'EOF' > mem.c
#include "mem.h"
#include "reloj.h"

extern void kprint(const char *s);
extern void kputc(char c);
extern void kset_color(uint8_t c);
extern void kclear(void);
extern void kprint_hex(uint32_t v, int digitos);
extern void kprint_dec(uint32_t v);
extern void kprint_pad(const char *s, int ancho);
extern void gdt_flush(void *gdtr);
extern void idt_load(void *idtr);
extern uint32_t isr_tabla[32];
extern uint32_t irq_tabla[16];
extern char _kernel_start[], _kernel_end[];

#define C_NORMAL 0x07
#define C_TITULO 0x0B
#define C_MORADO 0x0D
#define C_DATO   0x0F
#define C_OK     0x0A
#define C_ERROR  0x0C
#define C_NUEVO  0x0E
#define C_TENUE  0x08

void *memset(void *d, int c, __SIZE_TYPE__ n) {
    uint8_t *p = (uint8_t *)d;
    while (n--) *p++ = (uint8_t)c;
    return d;
}
void *memcpy(void *d, const void *s, __SIZE_TYPE__ n) {
    uint8_t *a = (uint8_t *)d;
    const uint8_t *b = (const uint8_t *)s;
    while (n--) *a++ = *b++;
    return d;
}

#define barrera() __asm__ volatile("" ::: "memory")

typedef struct __attribute__((packed)) {
    uint16_t limite_bajo;
    uint16_t base_baja;
    uint8_t  base_media;
    uint8_t  acceso;
    uint8_t  granularidad;
    uint8_t  base_alta;
} gdt_entrada_t;

typedef struct __attribute__((packed)) {
    uint16_t limite;
    uint32_t base;
} dtr_t;

#define GDT_N 6
#define SEL_DEMO 0x28
#define DEMO_BASE 0x00200000u
#define DEMO_LIMITE 0x0FFFFu

static gdt_entrada_t gdt[GDT_N];
static dtr_t gdtr;
static const char *gdt_desc[GDT_N] = {
    "Nulo (obligatorio)", "Código del kernel", "Datos y pila kernel",
    "Código de usuario", "Datos de usuario", "Segmento de demostración"
};

static void gdt_set(int i, uint32_t base, uint32_t limite, uint8_t acceso, uint8_t flags) {
    gdt[i].limite_bajo = (uint16_t)(limite & 0xFFFF);
    gdt[i].base_baja = (uint16_t)(base & 0xFFFF);
    gdt[i].base_media = (uint8_t)((base >> 16) & 0xFF);
    gdt[i].acceso = acceso;
    gdt[i].granularidad = (uint8_t)(((limite >> 16) & 0x0F) | (flags & 0xF0));
    gdt[i].base_alta = (uint8_t)((base >> 24) & 0xFF);
}

static uint32_t gdt_base(int i) {
    return (uint32_t)gdt[i].base_baja | ((uint32_t)gdt[i].base_media << 16) |
           ((uint32_t)gdt[i].base_alta << 24);
}

static uint32_t gdt_limite(int i) {
    return (uint32_t)gdt[i].limite_bajo | ((uint32_t)(gdt[i].granularidad & 0x0F) << 16);
}

void gdt_init(void) {
    gdt_set(0, 0, 0, 0, 0);
    gdt_set(1, 0, 0xFFFFF, 0x9A, 0xC0);
    gdt_set(2, 0, 0xFFFFF, 0x92, 0xC0);
    gdt_set(3, 0, 0xFFFFF, 0xFA, 0xC0);
    gdt_set(4, 0, 0xFFFFF, 0xF2, 0xC0);
    gdt_set(5, DEMO_BASE, DEMO_LIMITE, 0x92, 0x40);
    gdtr.limite = (uint16_t)(sizeof(gdt) - 1);
    gdtr.base = (uint32_t)gdt;
    gdt_flush(&gdtr);
}

typedef struct __attribute__((packed)) {
    uint16_t offset_bajo;
    uint16_t selector;
    uint8_t  cero;
    uint8_t  tipo;
    uint16_t offset_alto;
} idt_entrada_t;

typedef struct {
    uint32_t edi, esi, ebp, esp, ebx, edx, ecx, eax;
    uint32_t vector, error;
    uint32_t eip, cs, eflags;
} regs_t;

static idt_entrada_t idt[256];
static dtr_t idtr;

static const char *nombres_exc[32] = {
    "División por cero", "Depuración", "NMI", "Breakpoint", "Desbordamiento",
    "Fuera de rango", "Opcode inválido", "Dispositivo no disponible",
    "Doble falta", "Coprocesador", "TSS inválido", "Segmento no presente",
    "Fallo de pila", "Protección general (#GP)", "Fallo de página (#PF)",
    "Reservada", "Error de coma flotante", "Alineación", "Machine check",
    "SIMD", "Virtualización", "Control", "Reservada", "Reservada", "Reservada",
    "Reservada", "Reservada", "Reservada", "Reservada", "Reservada",
    "Seguridad", "Reservada"
};

static void idt_set_gate(int vec, uint32_t off) {
    idt[vec].offset_bajo = (uint16_t)(off & 0xFFFF);
    idt[vec].selector = 0x08;
    idt[vec].cero = 0;
    idt[vec].tipo = 0x8E;
    idt[vec].offset_alto = (uint16_t)(off >> 16);
}

void idt_init(void) {
    for (int i = 0; i < 32; i++) idt_set_gate(i, isr_tabla[i]);
    for (int i = 0; i < 16; i++) idt_set_gate(32 + i, irq_tabla[i]);
    idtr.limite = (uint16_t)(sizeof(idt) - 1);
    idtr.base = (uint32_t)idt;
    idt_load(&idtr);
}

static void detener(const char *motivo, regs_t *r) {
    kset_color(0x4F);
    kprint("\n EXCEPCIÓN ");
    kprint_dec(r->vector);
    kprint(": ");
    kprint(motivo);
    kprint(" | EIP=");
    kprint_hex(r->eip, 8);
    kprint(" error=");
    kprint_hex(r->error, 2);
    kprint(" \n Sistema detenido. Reinicia la máquina virtual. ");
    kset_color(C_NORMAL);
    for (;;) __asm__ volatile("cli; hlt");
}

#define VBASE    0x40000000u
#define NPAG     10
#define MAXM     4
#define MAXR     20
#define PG_P     0x01
#define PG_RW    0x02
#define PG_A     0x20
#define PG_D     0x40
#define FIRMA(p) (0xA9050000u | (uint32_t)(p))

static uint32_t dir_paginas[1024] __attribute__((aligned(4096)));
static uint32_t tabla_identidad[1024] __attribute__((aligned(4096)));
static uint32_t tabla_virtual[1024] __attribute__((aligned(4096)));
static uint8_t marcos[MAXM][4096] __attribute__((aligned(4096)));
static uint8_t swap_area[NPAG][4096] __attribute__((aligned(4096)));

static uint32_t ram_total_kb;
static volatile uint32_t pf_total, pf_corrida, swap_escrituras;
static volatile uint32_t ult_cr2, ult_error;

static volatile int marco_pag[MAXM];
static int n_marcos = 3;
static int algoritmo;
static uint32_t t_carga[NPAG], t_uso[NPAG];
static uint32_t reloj;
static int refs[MAXR];
static int nrefs, idx_ref;

static inline void invlpg(uint32_t dir) {
    __asm__ volatile("invlpg (%0)" : : "r"(dir) : "memory");
}

static inline uint32_t leer_cr0(void) { uint32_t v; __asm__ volatile("mov %%cr0, %0" : "=r"(v)); return v; }
static inline uint32_t leer_cr2(void) { uint32_t v; __asm__ volatile("mov %%cr2, %0" : "=r"(v)); return v; }
static inline uint32_t leer_cr3(void) { uint32_t v; __asm__ volatile("mov %%cr3, %0" : "=r"(v)); return v; }

void paginacion_init(uint32_t ram_kb) {
    ram_total_kb = ram_kb;
    for (int i = 0; i < 1024; i++) {
        dir_paginas[i] = 0;
        tabla_virtual[i] = 0;
        tabla_identidad[i] = ((uint32_t)i * 4096u) | PG_P | PG_RW;
    }
    tabla_identidad[0] = 0;
    dir_paginas[0] = (uint32_t)tabla_identidad | PG_P | PG_RW;
    dir_paginas[VBASE >> 22] = (uint32_t)tabla_virtual | PG_P | PG_RW;
    for (int f = 0; f < MAXM; f++) marco_pag[f] = -1;

    __asm__ volatile("mov %0, %%cr3" : : "r"((uint32_t)dir_paginas) : "memory");
    uint32_t cr0 = leer_cr0() | 0x80000000u;
    __asm__ volatile("mov %0, %%cr0" : : "r"(cr0) : "memory");
}

static void copiar_pagina(uint8_t *dst, const uint8_t *src) {
    uint32_t *d = (uint32_t *)dst;
    const uint32_t *s = (const uint32_t *)src;
    for (int i = 0; i < 1024; i++) d[i] = s[i];
}

static int elegir_victima(void) {
    int mejor = 0;
    if (algoritmo == 2) {
        int dist_mejor = -1;
        for (int f = 0; f < n_marcos; f++) {
            int q = marco_pag[f], d = 1000;
            for (int j = idx_ref + 1; j < nrefs; j++)
                if (refs[j] == q) { d = j; break; }
            if (d > dist_mejor) { dist_mejor = d; mejor = f; }
        }
        return mejor;
    }
    uint32_t menor = 0xFFFFFFFFu;
    for (int f = 0; f < n_marcos; f++) {
        int q = marco_pag[f];
        uint32_t t = (algoritmo == 0) ? t_carga[q] : t_uso[q];
        if (t < menor) { menor = t; mejor = f; }
    }
    return mejor;
}

static void pf_manejador(regs_t *r) {
    uint32_t cr2 = leer_cr2();
    ult_cr2 = cr2;
    ult_error = r->error;
    if (cr2 < VBASE || cr2 >= VBASE + NPAG * 4096u || (r->error & PG_P)) {
        detener(cr2 < 4096 ? "Fallo de página: puntero nulo" : "Fallo de página no válido", r);
    }
    int pag = (int)((cr2 - VBASE) >> 12);
    pf_total++;
    pf_corrida++;

    int m = -1;
    for (int f = 0; f < n_marcos; f++)
        if (marco_pag[f] == -1) { m = f; break; }
    if (m == -1) {
        m = elegir_victima();
        int v = marco_pag[m];
        if (tabla_virtual[v] & PG_D) {
            copiar_pagina(swap_area[v], marcos[m]);
            swap_escrituras++;
        }
        tabla_virtual[v] = 0;
        invlpg(VBASE + (uint32_t)v * 4096u);
    }
    copiar_pagina(marcos[m], swap_area[pag]);
    marco_pag[m] = pag;
    t_carga[pag] = reloj;
    t_uso[pag] = reloj;
    tabla_virtual[pag] = (uint32_t)marcos[m] | PG_P | PG_RW;
    invlpg(cr2 & ~0xFFFu);
}

void isr_manejador(regs_t *r) {
    if (r->vector == 14) { pf_manejador(r); return; }
    detener(nombres_exc[r->vector & 31], r);
}

static int traducir(uint32_t lineal, uint32_t *fisica, uint32_t *tabla) {
    uint32_t pde = dir_paginas[lineal >> 22];
    if (!(pde & PG_P)) return -1;
    uint32_t *pt = (uint32_t *)(pde & ~0xFFFu);
    uint32_t pte = pt[(lineal >> 12) & 0x3FF];
    if (!(pte & PG_P)) return -1;
    *tabla = pde & ~0xFFFu;
    *fisica = (pte & ~0xFFFu) | (lineal & 0xFFF);
    return 0;
}

static uint16_t leer_seg(int cual) {
    uint16_t v = 0;
    switch (cual) {
        case 0: __asm__ volatile("mov %%cs, %0" : "=r"(v)); break;
        case 1: __asm__ volatile("mov %%ds, %0" : "=r"(v)); break;
        case 2: __asm__ volatile("mov %%ss, %0" : "=r"(v)); break;
        case 3: __asm__ volatile("mov %%es, %0" : "=r"(v)); break;
        case 4: __asm__ volatile("mov %%fs, %0" : "=r"(v)); break;
        default: __asm__ volatile("mov %%gs, %0" : "=r"(v)); break;
    }
    return v;
}

static void imprimir_registros_seg(void) {
    static const char *nom[6] = { "CS=", "DS=", "SS=", "ES=", "FS=", "GS=" };
    kprint("  ");
    for (int i = 0; i < 6; i++) {
        kset_color(C_TENUE); kprint(nom[i]);
        kset_color(C_DATO); kprint_hex(leer_seg(i), 4);
        kprint("  ");
    }
    kset_color(C_NORMAL);
    kprint("\n");
}

static void titulo(const char *t) {
    kset_color(C_MORADO);
    kprint(t);
    kset_color(C_NORMAL);
    kprint("\n");
}

static void etiqueta(const char *t) {
    kset_color(C_TITULO);
    kprint(t);
    kset_color(C_NORMAL);
}

static void mem_resumen(void) {
    titulo("=== Gestión de memoria de ARGOS ===");
    uint32_t ini = (uint32_t)_kernel_start, fin = (uint32_t)_kernel_end;
    etiqueta("RAM detectada: ");
    kprint_dec(ram_total_kb / 1024); kprint(" MB");
    etiqueta("   Kernel: ");
    kprint_hex(ini, 8); kprint(" - "); kprint_hex(fin, 8);
    kprint(" ("); kprint_dec((fin - ini) / 1024); kprint(" KB)\n");

    etiqueta("Segmentación: ");
    kprint("GDT con "); kprint_dec(GDT_N);
    kprint(" descriptores en "); kprint_hex(gdtr.base, 8);
    kprint(" (modelo plano 4 GB + demo)\n");
    imprimir_registros_seg();

    uint32_t cr0 = leer_cr0();
    int tablas = 0;
    for (int i = 0; i < 1024; i++) if (dir_paginas[i] & PG_P) tablas++;
    etiqueta("Paginación: ");
    if (cr0 & 0x80000000u) { kset_color(C_OK); kprint("ACTIVA"); }
    else { kset_color(C_ERROR); kprint("INACTIVA"); }
    kset_color(C_NORMAL);
    kprint(" (CR0.PG=1)  CR3="); kprint_hex(leer_cr3(), 8);
    kprint("  páginas de 4 KB\n");
    kprint("  Tablas de páginas activas: "); kprint_dec((uint32_t)tablas);
    kprint(" | mapeo identidad 0-4 MB | página 0 sin mapear\n");
    kprint("  Memoria virtual: "); kprint_hex(VBASE, 8);
    kprint(", "); kprint_dec(NPAG); kprint(" páginas, hasta ");
    kprint_dec(MAXM); kprint(" marcos físicos, swap en RAM\n");

    etiqueta("Interrupciones: ");
    kprint("IDT 48 vectores (0-31 CPU, 32-47 PIC) | #PF: ");
    kset_color(C_DATO); kprint_dec(pf_total); kset_color(C_NORMAL);
    kprint(" | IRQ0: ");
    kset_color(C_OK); kprint_dec(reloj_ticks()); kset_color(C_NORMAL);
    kprint("\n");
    if (pf_total > 0) {
        kprint("  Último fallo: CR2="); kprint_hex(ult_cr2, 8);
        kprint("  error="); kprint_hex(ult_error, 2);
        kprint((ult_error & 2) ? " (página no presente, escritura)\n"
                               : " (página no presente, lectura)\n");
    }
    kprint("\n");
    etiqueta("Más detalle: ");
    kprint("mem seg  |  mem pag <marcos> <páginas>  (ej: mem pag 3 7 0 1 2 0)\n");
}

static void mem_seg(void) {
    kclear();
    titulo("=== Segmentación: tabla GDT leída de memoria ===");
    kset_color(C_TITULO);
    kprint("Selector  Base        Límite   Gran.  Tipo    DPL  Descripción\n");
    kset_color(C_NORMAL);
    for (int i = 0; i < GDT_N; i++) {
        kprint("  "); kprint_hex((uint32_t)(i * 8), 2); kprint("    ");
        if (i == 0) {
            kprint("-           -        -      -       -    ");
        } else {
            uint8_t acc = gdt[i].acceso;
            int gran4k = (gdt[i].granularidad & 0x80) != 0;
            kprint_hex(gdt_base(i), 8); kprint("  ");
            kprint_hex(gdt_limite(i), 5); kprint("  ");
            kprint_pad(gran4k ? "4 KB" : "byte", 7);
            kprint_pad((acc & 0x08) ? "Código" : "Datos", 8);
            kprint_dec((acc >> 5) & 3); kprint("    ");
        }
        kprint(gdt_desc[i]);
        kprint("\n");
    }
    dtr_t actual;
    __asm__ volatile("sgdt %0" : "=m"(actual));
    kprint("GDTR (sgdt): base="); kprint_hex(actual.base, 8);
    kprint("  límite="); kprint_dec(actual.limite); kprint(" bytes\n");
    imprimir_registros_seg();

    const uint32_t desp = 0x100;
    uint32_t w0 = 0x4F475241u;
    uint32_t w1 = 0x00000053u;
    uint16_t fs_viejo = leer_seg(4);
    __asm__ volatile("mov %0, %%fs" : : "r"((uint16_t)SEL_DEMO));
    __asm__ volatile("movl %0, %%fs:(%1)" : : "r"(w0), "r"(desp) : "memory");
    __asm__ volatile("movl %0, %%fs:4(%1)" : : "r"(w1), "r"(desp) : "memory");
    __asm__ volatile("mov %0, %%fs" : : "r"(fs_viejo));

    uint32_t lineal = gdt_base(5) + desp, fisica = 0, tabla = 0;
    kprint("\n");
    titulo("Traducción real de una dirección (lógica -> lineal -> física):");
    kprint("  Se cargó FS="); kprint_hex(SEL_DEMO, 2);
    kprint(" y se escribió \"ARGOS\" en FS:"); kprint_hex(desp, 4); kprint("\n");
    etiqueta("  Lógica  "); kprint_hex(SEL_DEMO, 4); kprint(":"); kprint_hex(desp, 8);
    kprint("\n");
    etiqueta("  Lineal  "); kprint_hex(lineal, 8);
    kprint("  = base del segmento "); kprint_hex(gdt_base(5), 8);
    kprint(" + desplazamiento\n");
    if (traducir(lineal, &fisica, &tabla) == 0) {
        etiqueta("  Página  ");
        kprint("PDE["); kprint_dec(lineal >> 22); kprint("] -> tabla ");
        kprint_hex(tabla, 8); kprint(", PTE["); kprint_dec((lineal >> 12) & 0x3FF);
        kprint("], offset "); kprint_hex(lineal & 0xFFF, 3); kprint("\n");
        etiqueta("  Física  "); kprint_hex(fisica, 8);
        kprint("  contenido leído: \"");
        const char *p = (const char *)fisica;
        for (int i = 0; i < 8 && p[i]; i++) kputc(p[i]);
        kprint("\"\n");
    }
    kprint("  Límite del segmento: "); kprint_hex(gdt_limite(5), 5);
    kprint(" -> acceder a FS:10000 provocaría #GP (vector 13)\n");
}

static int8_t tabla_estado[3][MAXR][MAXM];
static uint8_t hubo_fallo[3][MAXR];
static uint32_t fallos_alg[3];
static int datos_ok[3];
static uint32_t usos[NPAG];

static void ejecutar_algoritmo(int a) {
    algoritmo = a;
    reloj = 0;
    pf_corrida = 0;
    for (int f = 0; f < MAXM; f++) marco_pag[f] = -1;
    for (int p = 0; p < NPAG; p++) {
        uint32_t *s = (uint32_t *)swap_area[p];
        s[0] = FIRMA(p);
        s[1] = 0;
        usos[p] = 0;
        tabla_virtual[p] = 0;
        invlpg(VBASE + (uint32_t)p * 4096u);
    }
    int ok = 1;
    for (int i = 0; i < nrefs; i++) {
        idx_ref = i;
        int p = refs[i];
        uint32_t antes = pf_corrida;
        volatile uint32_t *v = (volatile uint32_t *)(VBASE + (uint32_t)p * 4096u);
        if (v[0] != FIRMA(p)) ok = 0;
        v[1] = v[1] + 1;
        usos[p]++;
        barrera();
        reloj++;
        /* Registra el uso reciente para LRU y limpia el bit Accessed (A) de la PTE */
        t_uso[p] = reloj;
        for (int f = 0; f < n_marcos; f++) {
            int q = marco_pag[f];
            if (q >= 0 && (tabla_virtual[q] & PG_A)) {
                t_uso[q] = reloj;
                tabla_virtual[q] &= ~PG_A;
                invlpg(VBASE + (uint32_t)q * 4096u);
            }
        }
        for (int f = 0; f < MAXM; f++) tabla_estado[a][i][f] = (int8_t)marco_pag[f];
        hubo_fallo[a][i] = (uint8_t)(pf_corrida != antes);
    }
    for (int p = 0; p < NPAG; p++) {
        const uint32_t *src = (const uint32_t *)swap_area[p];
        for (int f = 0; f < n_marcos; f++)
            if (marco_pag[f] == p) src = (const uint32_t *)marcos[f];
        if (src[0] != FIRMA(p) || src[1] != usos[p]) ok = 0;
    }
    fallos_alg[a] = pf_corrida;
    datos_ok[a] = ok;
}

static void imprimir_algoritmo(int a, const char *nombre) {
    kset_color(C_TITULO);
    kprint_pad(nombre, 7);
    for (int i = 0; i < nrefs; i++) kprint("---");
    kprint(" ");
    kset_color(C_DATO);
    kprint_dec(fallos_alg[a]);
    kprint(" fallos\n");
    for (int f = 0; f < n_marcos; f++) {
        kset_color(C_TENUE);
        kprint(" M"); kprint_dec((uint32_t)f); kprint("    ");
        for (int i = 0; i < nrefs; i++) {
            int val = tabla_estado[a][i][f];
            int previo = (i > 0) ? tabla_estado[a][i - 1][f] : -1;
            kprint("  ");
            if (val < 0) { kset_color(C_TENUE); kputc('.'); }
            else {
                kset_color((hubo_fallo[a][i] && val != previo) ? C_NUEVO : C_NORMAL);
                kputc((char)('0' + val));
            }
        }
        kprint("\n");
    }
    kset_color(C_NORMAL);
}

static void mem_pag(const char *args) {
    static const int def[] = { 7, 0, 1, 2, 0, 3, 0, 4, 2, 3, 0, 3, 2, 1, 2 };
    int numeros[MAXR + 1];
    int n = 0;
    const char *p = args;
    while (*p) {
        while (*p == ' ') p++;
        if (!*p) break;
        if (*p < '0' || *p > '9') { n = -1; break; }
        int v = 0;
        while (*p >= '0' && *p <= '9') { v = v * 10 + (*p - '0'); p++; }
        if (*p && *p != ' ') { n = -1; break; }
        if (n > MAXR) { n = -2; break; }
        numeros[n++] = v;
    }
    if (n == -1 || n == 1) {
        kprint("Uso: mem pag <marcos 1-4> <páginas 0-9...>   (ej: mem pag 3 7 0 1 2 0 3 0 4)\n");
        return;
    }
    if (n == -2) { kprint("Error: máximo 20 referencias.\n"); return; }
    if (n == 0) {
        n_marcos = 3;
        nrefs = (int)(sizeof(def) / sizeof(def[0]));
        for (int i = 0; i < nrefs; i++) refs[i] = def[i];
    } else {
        if (numeros[0] < 1 || numeros[0] > MAXM) { kprint("Error: los marcos deben ser de 1 a 4.\n"); return; }
        n_marcos = numeros[0];
        nrefs = n - 1;
        for (int i = 0; i < nrefs; i++) {
            if (numeros[i + 1] >= NPAG) { kprint("Error: las páginas van de 0 a 9.\n"); return; }
            refs[i] = numeros[i + 1];
        }
    }

    uint32_t pf_antes = pf_total, swap_antes = swap_escrituras;
    for (int a = 0; a < 3; a++) ejecutar_algoritmo(a);

    kclear();
    titulo("=== Paginación: reemplazo de páginas con fallos #PF reales ===");
    kprint_dec((uint32_t)n_marcos); kprint(" marcos de 4 KB | página n = ");
    kprint_hex(VBASE, 8); kprint(" + n*4 KB | respaldo en swap (RAM)\n");
    kset_color(C_TITULO);
    kprint("Ref.   ");
    kset_color(C_DATO);
    for (int i = 0; i < nrefs; i++) { kprint("  "); kputc((char)('0' + refs[i])); }
    kprint("\n");
    imprimir_algoritmo(0, "FIFO");
    imprimir_algoritmo(1, "LRU");
    imprimir_algoritmo(2, "Óptimo");

    etiqueta("Resultado: ");
    kprint("FIFO="); kprint_dec(fallos_alg[0]);
    kprint("  LRU="); kprint_dec(fallos_alg[1]);
    kprint("  Óptimo="); kprint_dec(fallos_alg[2]);
    kprint(" | #PF reales: "); kprint_dec(pf_total - pf_antes);
    kprint(" | a swap: "); kprint_dec(swap_escrituras - swap_antes);
    kprint("\n");
    int ok = datos_ok[0] && datos_ok[1] && datos_ok[2];
    etiqueta("Integridad: ");
    kset_color(ok ? C_OK : C_ERROR);
    kprint(ok ? "OK, ningún dato se perdió al sacar páginas a swap" : "ERROR en los datos");
    kset_color(C_NORMAL);
    kprint("\n");
    kset_color(C_NUEVO); kprint("Amarillo");
    kset_color(C_NORMAL); kprint(": página traída a un marco por un fallo de página (vector 14)\n");
}

void mem_comando(const char *args) {
    while (*args == ' ') args++;
    if (*args == '\0') { mem_resumen(); return; }
    if (args[0] == 's' && args[1] == 'e' && args[2] == 'g' && (args[3] == '\0' || args[3] == ' ')) {
        mem_seg();
        return;
    }
    if (args[0] == 'p' && args[1] == 'a' && args[2] == 'g' && (args[3] == '\0' || args[3] == ' ')) {
        mem_pag(args + 3);
        return;
    }
    kprint("Uso: mem | mem seg | mem pag <marcos> <páginas...>\n");
}

uint32_t mem_ram_mb(void) {
    return ram_total_kb / 1024u;
}

uint32_t mem_kernel_kb(void) {
    uint32_t ini = (uint32_t)_kernel_start;
    uint32_t fin = (uint32_t)_kernel_end;
    return (fin > ini) ? ((fin - ini) / 1024u) : 0u;
}

uint32_t mem_pf_total(void) {
    return pf_total;
}

int mem_paginacion_activa(void) {
    return (leer_cr0() & 0x80000000u) != 0;
}
EOF

cat << 'EOF' > kernel.c
#include <stdint.h>
#include "fs.h"
#include "mem.h"
#include "teclado.h"
#include "reloj.h"
#include "proc.h"
#include "audit.h"

#define VGA_ADDR 0xB8000
#define COLS 80
#define ROWS 25
#define COLOR_BARRA   0x1F  /* blanco sobre azul */
#define COLOR_RELOJ   0x1E  /* amarillo sobre azul */
#define COLOR_MORADO  0x05
#define COLOR_CELESTE 0x0B

static volatile uint16_t * const vga = (volatile uint16_t *)VGA_ADDR;
static int cx = 0;
static int cy = 2;
static uint8_t color_actual = 0x07;

typedef struct {
    const char *nombre_corto;
    const char *nombre_completo;
    const char *desc_permisos;
    const char *clave;
    int rol;
} usuario_t;

static const usuario_t usuarios[3] = {
    { "admin",    "Administrador Argos", "Todos los permisos",      "argos", ROL_ADMIN },
    { "usuario",  "Usuario Común",       "Lectura y escritura",     "1234",  ROL_USUARIO },
    { "invitado", "Invitado",            "Solo lectura",            "",      ROL_INVITADO }
};

static int usuario_activo = 0;

const char *kernel_usuario_corto(void) {
    return usuarios[usuario_activo].nombre_corto;
}

static inline void outb(uint16_t port, uint8_t val) {
    __asm__ volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}
static inline void outw(uint16_t port, uint16_t val) {
    __asm__ volatile("outw %0, %1" : : "a"(val), "Nd"(port));
}
static inline uint8_t inb(uint16_t port) {
    uint8_t r;
    __asm__ volatile("inb %1, %0" : "=a"(r) : "Nd"(port));
    return r;
}

static void cursor_init(void) {
    outb(0x3D4, 0x0A); outb(0x3D5, (uint8_t)((inb(0x3D5) & 0xC0) | 13));
    outb(0x3D4, 0x0B); outb(0x3D5, (uint8_t)((inb(0x3D5) & 0xE0) | 15));
}
static void cursor_mover(void) {
    uint16_t pos = (uint16_t)(cy * COLS + cx);
    outb(0x3D4, 0x0F); outb(0x3D5, (uint8_t)(pos & 0xFF));
    outb(0x3D4, 0x0E); outb(0x3D5, (uint8_t)(pos >> 8));
}
static void cursor_pos(int x, int y) {
    cx = x;
    cy = y;
    cursor_mover();
}

static void vga_fuente_tildes(void) {
    static const uint8_t base[4] = { 'A', 'I', 'O', 'U' };
    static const uint8_t destino[4] = { 0x9B, 0x9C, 0x9D, 0x9E };
    volatile uint8_t *fuente = (volatile uint8_t *)0xA0000;

    outb(0x3C4, 0x02); outb(0x3C5, 0x04);
    outb(0x3C4, 0x04); outb(0x3C5, 0x07);
    outb(0x3CE, 0x04); outb(0x3CF, 0x02);
    outb(0x3CE, 0x05); outb(0x3CF, 0x00);
    outb(0x3CE, 0x06); outb(0x3CF, 0x04);

    for (int k = 0; k < 4; k++) {
        uint8_t g[16];
        for (int r = 0; r < 16; r++) g[r] = fuente[base[k] * 32 + r];
        volatile uint8_t *d = fuente + destino[k] * 32;
        d[0] = 0x0C;
        d[1] = 0x18;
        d[2] = 0x00;
        for (int r = 3; r < 16; r++) d[r] = g[r - 1];
    }

    outb(0x3C4, 0x02); outb(0x3C5, 0x03);
    outb(0x3C4, 0x04); outb(0x3C5, 0x03);
    outb(0x3CE, 0x04); outb(0x3CF, 0x00);
    outb(0x3CE, 0x05); outb(0x3CF, 0x10);
    outb(0x3CE, 0x06); outb(0x3CF, 0x0E);
}

void kset_color(uint8_t c) {
    color_actual = c;
}

static uint8_t utf8_a_vga(uint8_t a, uint8_t b) {
    if (a == 0xC3) {
        switch (b) {
            case 0x81: return 0x9B;
            case 0x89: return 0x90;
            case 0x8D: return 0x9C;
            case 0x93: return 0x9D;
            case 0x9A: return 0x9E;
            case 0x91: return 0xA5;
            case 0x9C: return 0x9A;
            case 0xA1: return 0xA0;
            case 0xA9: return 0x82;
            case 0xAD: return 0xA1;
            case 0xB3: return 0xA2;
            case 0xBA: return 0xA3;
            case 0xB1: return 0xA4;
            case 0xBC: return 0x81;
        }
    } else if (a == 0xC2) {
        switch (b) {
            case 0xBF: return 0xA8;
            case 0xA1: return 0xAD;
            case 0xBA: return 0xA7;
            case 0xB0: return 0xF8;
        }
    }
    return '?';
}

static int largo_visible(const char *s) {
    int n = 0;
    for (const uint8_t *p = (const uint8_t *)s; *p; p++)
        if ((*p & 0xC0) != 0x80) n++;
    return n;
}

static void vga_texto_en(int x, int y, uint8_t color, const char *s) {
    const uint8_t *p = (const uint8_t *)s;
    while (*p && x < COLS) {
        uint8_t c = *p++;
        uint8_t glifo;
        if ((c == 0xC3 || c == 0xC2) && *p) {
            glifo = utf8_a_vga(c, *p++);
        } else if (c >= 0x80) {
            while ((*p & 0xC0) == 0x80) p++;
            glifo = '?';
        } else {
            glifo = c;
        }
        vga[y * COLS + x] = (uint16_t)((color << 8) | glifo);
        x++;
    }
}

static void vga_dibujar_caja(int x0, int y0, int ancho, int alto, uint8_t color_fondo, uint8_t color_borde) {
    for (int y = y0; y < y0 + alto; y++) {
        for (int x = x0; x < x0 + ancho; x++) {
            uint8_t ch = ' ';
            uint8_t col = color_fondo;
            if (y == y0 || y == y0 + alto - 1) {
                ch = (x == x0 || x == x0 + ancho - 1) ? '+' : '-';
                col = color_borde;
            } else if (x == x0 || x == x0 + ancho - 1) {
                ch = '|';
                col = color_borde;
            }
            vga[y * COLS + x] = (uint16_t)((col << 8) | ch);
        }
    }
}

void kdibujar_reloj_barra(uint8_t h, uint8_t m, uint8_t s) {
    char buf[9];
    buf[0] = (char)('0' + (h / 10));
    buf[1] = (char)('0' + (h % 10));
    buf[2] = ':';
    buf[3] = (char)('0' + (m / 10));
    buf[4] = (char)('0' + (m % 10));
    buf[5] = ':';
    buf[6] = (char)('0' + (s / 10));
    buf[7] = (char)('0' + (s % 10));
    buf[8] = '\0';
    for (int i = 0; i < 8; i++) {
        vga[71 + i] = (uint16_t)((COLOR_RELOJ << 8) | (uint8_t)buf[i]);
    }
}

static void barra_titulo(const char *t) {
    int largo = largo_visible(t);
    int ini = (COLS - largo) / 2;
    for (int i = 0; i < COLS; i++) vga[i] = (uint16_t)((COLOR_BARRA << 8) | ' ');
    vga_texto_en(ini, 0, COLOR_BARRA, t);
    reloj_refrescar_barra();
}

void kclear(void) {
    for (int i = 0; i < COLS * ROWS; i++) vga[i] = (0x07 << 8) | ' ';
    barra_titulo("ARGOS - SISTEMA OPERATIVO");
    cx = 0;
    cy = 2;
    color_actual = 0x07;
    cursor_mover();
}

static void uint_a_str(uint32_t v, char *out) {
    char tmp[12];
    int n = 0;
    do { tmp[n++] = (char)('0' + (v % 10)); v /= 10; } while (v);
    for (int i = 0; i < n; i++) out[i] = tmp[n - 1 - i];
    out[n] = '\0';
}

/* Actualiza solo la fila 0 del editor con nombre, '*' si modificado y contador de bytes */
void kactualizar_barra_editor(const char *nombre, int bytes, int max_bytes, int modificado) {
    for (int i = 0; i < 70; i++) vga[i] = (COLOR_BARRA << 8) | ' ';

    int x = 1;
    const char *pre = "EDITOR | ";
    for (int i = 0; pre[i] && x < 70; i++) vga[x++] = (uint16_t)((COLOR_BARRA << 8) | (uint8_t)pre[i]);

    for (int i = 0; nombre[i] && i < 20 && x < 70; i++)
        vga[x++] = (uint16_t)((0x1B << 8) | (uint8_t)nombre[i]);

    if (modificado && x < 70) {
        vga[x++] = (uint16_t)((0x1E << 8) | '*');
    }

    const char *sep = " | ";
    for (int i = 0; sep[i] && x < 70; i++) vga[x++] = (uint16_t)((COLOR_BARRA << 8) | (uint8_t)sep[i]);

    char b1[12], b2[12];
    uint_a_str((uint32_t)bytes, b1);
    uint_a_str((uint32_t)max_bytes, b2);
    uint8_t col_cnt = (bytes >= max_bytes - 64) ? 0x1E : 0x1A;
    if (bytes >= max_bytes) col_cnt = 0x1C;

    for (int i = 0; b1[i] && x < 70; i++) vga[x++] = (uint16_t)((col_cnt << 8) | (uint8_t)b1[i]);
    if (x < 70) vga[x++] = (uint16_t)((COLOR_BARRA << 8) | '/');
    for (int i = 0; b2[i] && x < 70; i++) vga[x++] = (uint16_t)((COLOR_BARRA << 8) | (uint8_t)b2[i]);

    const char *suf = " B | ESC: salir";
    for (int i = 0; suf[i] && x < 70; i++) vga[x++] = (uint16_t)((COLOR_BARRA << 8) | (uint8_t)suf[i]);

    reloj_refrescar_barra();
}

void kclear_editor(const char *nombre, int bytes, int max_bytes, int modificado) {
    for (int i = 0; i < COLS * ROWS; i++) vga[i] = (0x07 << 8) | ' ';
    for (int i = 0; i < COLS; i++) vga[i] = (COLOR_BARRA << 8) | ' ';
    kactualizar_barra_editor(nombre, bytes, max_bytes, modificado);
    cx = 0;
    cy = 2;
    color_actual = 0x07;
    cursor_mover();
}

static void kscroll(void) {
    for (int r = 2; r < ROWS - 1; r++) {
        for (int c = 0; c < COLS; c++) {
            vga[r * COLS + c] = vga[(r + 1) * COLS + c];
        }
    }
    for (int c = 0; c < COLS; c++) {
        vga[(ROWS - 1) * COLS + c] = (0x07 << 8) | ' ';
    }
    cy = ROWS - 1;
}

void kputc(char c) {
    if (c == '\n') { cx = 0; cy++; }
    else if (c == '\b') {
        if (cx > 0) cx--;
        else if (cy > 2) { cy--; cx = COLS - 1; }
        vga[cy * COLS + cx] = (0x07 << 8) | ' ';
    } else {
        vga[cy * COLS + cx] = (uint16_t)((color_actual << 8) | (uint8_t)c);
        cx++;
        if (cx >= COLS) { cx = 0; cy++; }
    }
    if (cy >= ROWS) kscroll();
    cursor_mover();
}

void kprint(const char *s) {
    const uint8_t *p = (const uint8_t *)s;
    while (*p) {
        uint8_t c = *p++;
        if ((c == 0xC3 || c == 0xC2) && *p) {
            kputc((char)utf8_a_vga(c, *p++));
        } else if (c >= 0x80) {
            while ((*p & 0xC0) == 0x80) p++;
            kputc('?');
        } else {
            kputc((char)c);
        }
    }
}

void kprint_pad(const char *s, int ancho) {
    int visibles = largo_visible(s);
    kprint(s);
    while (visibles++ < ancho) kputc(' ');
}

void kprint_hex(uint32_t v, int digitos) {
    static const char hex[] = "0123456789ABCDEF";
    kputc('0'); kputc('x');
    for (int i = digitos - 1; i >= 0; i--) kputc(hex[(v >> (i * 4)) & 0xF]);
}

void kprint_dec(uint32_t v) {
    char buf[11];
    int n = 0;
    do { buf[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n--) kputc(buf[n]);
}

void kprint_logo(void) {
    kset_color(COLOR_MORADO);
    kprint("           ..\n");
    kprint("          :##:\n");
    kprint("         :####:           T E C N O L Ó G I C O\n");
    kprint("        :######:          U N I V E R S I T A R I O\n");
    kprint("       :###::###:\n");
    kset_color(COLOR_CELESTE);
    kprint("      :###:++:###:         ###   ####   ####   ###   ####\n");
    kprint("     :###:++++:###:       #   #  #   # #      #   # #\n");
    kprint("    :###:++##++:###:      #####  ####  #  ##  #   #  ###\n");
    kprint("   :###:++####++:###:     #   #  #  #  #   #  #   #     #\n");
    kprint("  :###:++++++++++:###:    #   #  #   #  ####   ###  ####\n");
    kprint(" :###:============:###:\n\n");
    kset_color(0x07);
}

int kconfirmar_guardar(const char *nombre) {
    int opcion = 1;
    const int x0 = 13, y0 = 8, ancho = 54, alto = 9;

    while (1) {
        vga_dibujar_caja(x0, y0, ancho, alto, 0x1F, 0x1B);
        vga_texto_en(x0 + 6, y0 + 2, 0x1F, "¿Desea guardar la edición de este archivo?");

        vga_texto_en(x0 + 6, y0 + 3, 0x1B, "Archivo: ");
        vga_texto_en(x0 + 15, y0 + 3, 0x1E, nombre);

        uint8_t col_si = (opcion == 1) ? 0x30 : 0x17;
        uint8_t col_no = (opcion == 0) ? 0x30 : 0x17;
        vga_texto_en(x0 + 13, y0 + 5, col_si, "  [  Sí  ]  ");
        vga_texto_en(x0 + 29, y0 + 5, col_no, "  [  No  ]  ");

        vga_texto_en(x0 + 3, y0 + 7, 0x17, "Flechas: elegir | Enter: aceptar | ESC: volver");
        cursor_pos(opcion == 1 ? x0 + 18 : x0 + 34, y0 + 5);

        int k = teclado_getkey();
        if (k == KEY_LEFT || k == KEY_RIGHT || k == KEY_UP || k == KEY_DOWN || k == KEY_TAB) {
            opcion = !opcion;
        } else if (k == KEY_ENTER) {
            return opcion;
        } else if (k == KEY_ESC) {
            return -1;
        }
    }
}

/* Cuadro de aviso de cambios sin guardar antes de reboot / shutdown
 * Devuelve: 0 = Guardar y continuar, 1 = Continuar sin guardar, 2 = Cancelar
 */
static int kconfirmar_energia(int es_reboot) {
    int opcion = 0;
    const int x0 = 8, y0 = 8, ancho = 64, alto = 9;

    while (1) {
        vga_dibujar_caja(x0, y0, ancho, alto, 0x1F, 0x1E);
        vga_texto_en(x0 + 5, y0 + 2, 0x1E,
            es_reboot ? "ATENCIÓN: Hay cambios sin guardar antes de reiniciar"
                      : "ATENCIÓN: Hay cambios sin guardar antes de apagar");
        vga_texto_en(x0 + 5, y0 + 3, 0x1F, "¿Desea guardar TIC340FS en el disco ATA primero?");

        uint8_t c0 = (opcion == 0) ? 0x30 : 0x17;
        uint8_t c1 = (opcion == 1) ? 0x30 : 0x17;
        uint8_t c2 = (opcion == 2) ? 0x30 : 0x17;
        vga_texto_en(x0 + 4,  y0 + 5, c0, " [ Guardar y seguir ] ");
        vga_texto_en(x0 + 28, y0 + 5, c1, " [ Sin guardar ] ");
        vga_texto_en(x0 + 47, y0 + 5, c2, " [ Cancelar ] ");

        vga_texto_en(x0 + 7, y0 + 7, 0x17, "Flechas Izq/Der: elegir | Enter: aceptar | ESC: cancelar");
        cursor_pos(opcion == 0 ? x0 + 7 : (opcion == 1 ? x0 + 31 : x0 + 50), y0 + 5);

        int k = teclado_getkey();
        if (k == KEY_LEFT) opcion = (opcion + 2) % 3;
        else if (k == KEY_RIGHT || k == KEY_TAB) opcion = (opcion + 1) % 3;
        else if (k == KEY_ENTER) return opcion;
        else if (k == KEY_ESC) return 2;
    }
}

/* ==================== PANEL SYSINFO (ESTILO NEOFETCH) ==================== */
static void cmd_sysinfo(void) {
    kclear();

    /* Logo compacto a la izquierda (filas 3..13) */
    vga_texto_en(11, 3,  COLOR_MORADO,  "..");
    vga_texto_en(10, 4,  COLOR_MORADO,  ":##:");
    vga_texto_en(9,  5,  COLOR_MORADO,  ":####:");
    vga_texto_en(8,  6,  COLOR_MORADO,  ":######:");
    vga_texto_en(7,  7,  COLOR_MORADO,  ":###::###:");
    vga_texto_en(6,  8,  COLOR_CELESTE, ":###:++:###:");
    vga_texto_en(5,  9,  COLOR_CELESTE, ":###:++++:###:");
    vga_texto_en(4,  10, COLOR_CELESTE, ":###:++##++:###:");
    vga_texto_en(3,  11, COLOR_CELESTE, ":###:++####++:###:");
    vga_texto_en(2,  12, COLOR_CELESTE, ":###:++++++++++:###:");
    vga_texto_en(1,  13, COLOR_CELESTE, ":###:============:###:");
    vga_texto_en(4,  15, 0x0F,          "TECNOLÓGICO ARGOS");
    vga_texto_en(6,  16, 0x08,          "TIC340 · x86");

    int usados = 0, archs = 0, dirs = 0;
    uint32_t bytes_fs = 0;
    fs_contar_nodos(&usados, &archs, &dirs, &bytes_fs);

    uint32_t up = reloj_uptime_seg();
    uint32_t uh = up / 3600, um = (up % 3600) / 60, us = up % 60;

    /* Columna derecha de informacion en vivo (col 27) */
    const int X = 27;

    cursor_pos(X, 3);
    kset_color(0x0A); kprint(usuarios[usuario_activo].nombre_corto);
    kset_color(0x07); kprint("@");
    kset_color(COLOR_CELESTE); kprint("argos");
    kset_color(0x08); kprint("  (ARGOS OS v4.0)");

    cursor_pos(X, 4);
    kset_color(COLOR_MORADO);
    kprint("------------------------------------------------");

    cursor_pos(X, 5);
    kset_color(COLOR_CELESTE); kprint("Usuario    : ");
    kset_color(0x0F); kprint(usuarios[usuario_activo].nombre_completo);
    kset_color(0x08); kprint(" ("); kprint(usuarios[usuario_activo].desc_permisos); kprint(")");

    cursor_pos(X, 6);
    kset_color(COLOR_CELESTE); kprint("CPU / Modo : ");
    kset_color(0x07); kprint("x86 32-bit Protegido (GDT 6 + IDT 48)");

    cursor_pos(X, 7);
    kset_color(COLOR_CELESTE); kprint("Memoria    : ");
    kset_color(0x0F); kprint_dec(mem_ram_mb()); kprint(" MB RAM");
    kset_color(0x07); kprint(" | Kernel: "); kprint_dec(mem_kernel_kb()); kprint(" KB");

    cursor_pos(X, 8);
    kset_color(COLOR_CELESTE); kprint("Paginación : ");
    if (mem_paginacion_activa()) { kset_color(0x0A); kprint("ACTIVA (CR0.PG=1)"); }
    else { kset_color(0x0C); kprint("INACTIVA"); }
    kset_color(0x07); kprint(" | #PF: ");
    kset_color(0x0E); kprint_dec(mem_pf_total());

    cursor_pos(X, 9);
    kset_color(COLOR_CELESTE); kprint("Timer PIT  : ");
    kset_color(0x07); kprint("100 Hz (IRQ0) | Tics: ");
    kset_color(0x0A); kprint_dec(reloj_ticks());

    cursor_pos(X, 10);
    kset_color(COLOR_CELESTE); kprint("Encendido  : ");
    kset_color(0x0F);
    if (uh < 10) kputc('0');
    kprint_dec(uh); kputc(':');
    if (um < 10) kputc('0');
    kprint_dec(um); kputc(':');
    if (us < 10) kputc('0');
    kprint_dec(us);
    kset_color(0x07); kprint(" | Procesos activos: ");
    kset_color(0x0F); kprint_dec(proc_activos());

    cursor_pos(X, 11);
    kset_color(COLOR_CELESTE); kprint("TIC340FS   : ");
    kset_color(0x0F); kprint_dec((uint32_t)usados); kprint("/64 nodos");
    kset_color(0x07); kprint(" ("); kprint_dec((uint32_t)archs); kprint(" arch, ");
    kprint_dec((uint32_t)dirs); kprint(" dir, "); kprint_dec(bytes_fs); kprint(" B)");

    cursor_pos(X, 12);
    kset_color(COLOR_CELESTE); kprint("Disco ATA  : ");
    if (fs_estado_disco() == -2) {
        kset_color(0x0C); kprint("No detectado (solo RAM)");
    } else if (fs_hay_cambios()) {
        kset_color(0x0E); kprint("Conectado (cambios sin guardar)");
    } else {
        kset_color(0x0A); kprint("Conectado y sincronizado");
    }

    cursor_pos(X, 13);
    kset_color(COLOR_CELESTE); kprint("Auditoría  : ");
    kset_color(0x07); kprint_dec(audit_total()); kprint(" eventos registrados (cmd: log)");

    /* Barra de paleta de colores VGA (fila 15) */
    static const uint8_t pal[8] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x0B };
    for (int i = 0; i < 8; i++) {
        int px = X + i * 4;
        uint8_t col = (i < 7) ? pal[i] : 0x3F;
        vga[15 * COLS + px]     = (uint16_t)((col << 8) | ' ');
        vga[15 * COLS + px + 1] = (uint16_t)((col << 8) | ' ');
        vga[15 * COLS + px + 2] = (uint16_t)((col << 8) | ' ');
    }

    kset_color(0x07);
    cursor_pos(0, 18);
}

/* ==================== APAGADO Y REINICIO REALES ==================== */
static void cmd_energia(int es_reboot) {
    if (fs_hay_cambios() && usuarios[usuario_activo].rol != ROL_INVITADO) {
        int dec = kconfirmar_energia(es_reboot);
        kclear();
        if (dec == 2) {
            kprint(es_reboot ? "Reinicio cancelado.\n" : "Apagado cancelado.\n");
            return;
        }
        if (dec == 0) {
            fs_save();
        }
    }

    audit_registrar(LOG_WARN, kernel_usuario_corto(),
                    es_reboot ? "REBOOT" : "SHUTDOWN",
                    es_reboot ? "Reinicio solicitado" : "Apagado solicitado");

    kclear();
    kprint_logo();
    kset_color(0x0E);
    kprint(es_reboot ? "  Reiniciando ARGOS OS...\n" : "  Apagando ARGOS OS...\n");
    kset_color(0x07);

    __asm__ volatile("cli");

    if (es_reboot) {
        /* 1) Pulso de reset por controlador de teclado PS/2 (0x64 -> 0xFE) */
        for (int t = 0; t < 100000; t++) {
            if (!(inb(0x64) & 0x02)) break;
        }
        outb(0x64, 0xFE);

        /* 2) Respaldo: Fast Reset por puerto 0x92 */
        outb(0x92, (uint8_t)(inb(0x92) | 0x01));

        /* 3) Respaldo final: Triple Fault controlado cargando IDT vacia */
        struct __attribute__((packed)) { uint16_t lim; uint32_t base; } nula = { 0, 0 };
        __asm__ volatile("lidt %0; int $3" : : "m"(nula));
    } else {
        /* 1) Apagado ACPI directo en VirtualBox */
        outw(0x4004, 0x3400);
        /* 2) Apagado ACPI en QEMU >= 2.0 */
        outw(0x0604, 0x2000);
        /* 3) Apagado ACPI en Bochs / QEMU antiguo */
        outw(0xB004, 0x2000);

        kset_color(0x0A);
        kprint("\n  Sistema detenido de forma segura.\n");
        kset_color(0x07);
        kprint("  Ya puedes cerrar la ventana de la máquina virtual.\n");
    }

    for (;;) __asm__ volatile("hlt");
}

static int igual(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static int prefijo_de(const char *str, const char *pre) {
    while (*pre) {
        if (*str++ != *pre++) return 0;
    }
    return 1;
}

static void kernel_imprimir_prompt(void) {
    kset_color(0x0A);
    kprint(usuarios[usuario_activo].nombre_corto);
    kset_color(0x07);
    kprint("@");
    kset_color(COLOR_CELESTE);
    kprint("argos");
    kset_color(0x07);
    kprint(":");
    kset_color(0x0D);
    fs_pwd();
    kset_color(0x07);
    kprint("> ");
}

/* ==================== AUTOCOMPLETADO CON TAB ==================== */
static const char * const lista_comandos[] = {
    "cat", "cd", "chmod", "clear", "cp", "date", "df", "edit", "find",
    "help", "log", "logo", "logout", "ls", "mem", "mkdir", "mv", "proc",
    "ps", "pwd", "reboot", "rma", "rme", "save", "sched", "shutdown",
    "stat", "sysinfo", "touch", "tree", "uptime", "whoami", "write"
};
#define NUM_COMANDOS ((int)(sizeof(lista_comandos) / sizeof(lista_comandos[0])))

void shell_autocompletar(char *destino, int *idx, int max_len) {
    const char *cands[64];
    int n_cands = 0;

    int ini = 0;
    while (ini < *idx && destino[ini] == ' ') ini++;

    int ult_esp = -1;
    for (int i = ini; i < *idx; i++) {
        if (destino[i] == ' ') ult_esp = i;
    }

    const char *token = (ult_esp == -1) ? (destino + ini) : (destino + ult_esp + 1);
    int tok_len = *idx - (int)(token - destino);

    if (ult_esp == -1) {
        for (int i = 0; i < NUM_COMANDOS && n_cands < 64; i++) {
            if (prefijo_de(lista_comandos[i], token)) {
                cands[n_cands++] = lista_comandos[i];
            }
        }
    } else {
        char cmd_base[24];
        int cl = 0;
        for (int i = ini; i < *idx && destino[i] != ' ' && cl < 23; i++) {
            cmd_base[cl++] = destino[i];
        }
        cmd_base[cl] = '\0';

        int arg_num = 0;
        int en_pal = 0;
        for (int i = ini; i < ult_esp + 1; i++) {
            if (destino[i] != ' ') {
                if (!en_pal) { arg_num++; en_pal = 1; }
            } else {
                en_pal = 0;
            }
        }

        if (arg_num == 1 && igual(cmd_base, "mem")) {
            static const char * const sub[2] = { "seg", "pag" };
            for (int i = 0; i < 2; i++)
                if (prefijo_de(sub[i], token)) cands[n_cands++] = sub[i];
        } else if (arg_num == 1 && igual(cmd_base, "proc")) {
            if (prefijo_de("demo", token)) cands[n_cands++] = "demo";
        } else if (arg_num == 1 && igual(cmd_base, "ps")) {
            if (prefijo_de("pcb", token)) cands[n_cands++] = "pcb";
        } else if (arg_num == 1 && igual(cmd_base, "date")) {
            if (prefijo_de("tz", token)) cands[n_cands++] = "tz";
        } else if (arg_num == 1 && igual(cmd_base, "log")) {
            static const char * const sub[2] = { "all", "clear" };
            for (int i = 0; i < 2; i++)
                if (prefijo_de(sub[i], token)) cands[n_cands++] = sub[i];
        } else {
            int solo_dirs = igual(cmd_base, "cd") || igual(cmd_base, "rme");
            int solo_archs = igual(cmd_base, "cat") || igual(cmd_base, "edit") ||
                             igual(cmd_base, "rma") ||
                             (arg_num == 1 && (igual(cmd_base, "write") || igual(cmd_base, "cp")));
            n_cands = fs_listar_candidatos(token, solo_dirs, solo_archs, cands, 64);
        }
    }

    if (n_cands == 0) return;

    int lcp = 0;
    while (cands[0][lcp]) {
        char ch = cands[0][lcp];
        int todos = 1;
        for (int i = 1; i < n_cands; i++) {
            if (cands[i][lcp] != ch) { todos = 0; break; }
        }
        if (!todos) break;
        lcp++;
    }

    if (lcp > tok_len) {
        for (int i = tok_len; i < lcp && *idx < max_len - 1; i++) {
            char ch = cands[0][i];
            destino[(*idx)++] = ch;
            destino[*idx] = '\0';
            kputc(ch);
        }
        return;
    }

    if (n_cands > 1) {
        kputc('\n');
        kset_color(0x0B);
        int col = 0;
        for (int i = 0; i < n_cands; i++) {
            int l = largo_visible(cands[i]);
            if (col + l + 2 >= COLS) { kputc('\n'); col = 0; }
            kprint("  ");
            kprint(cands[i]);
            col += l + 2;
        }
        kset_color(0x07);
        kputc('\n');
        kernel_imprimir_prompt();
        kprint(destino);
    }
}

static void pantalla_login(void) {
    int sel = 0;
    int pidiendo_clave = 0;
    char clave[32];
    int clen = 0;
    const char *error_msg = "";

    while (1) {
        for (int i = 0; i < COLS * ROWS; i++) vga[i] = (0x07 << 8) | ' ';
        barra_titulo("ARGOS - INICIO DE SESIÓN");

        vga_texto_en(11, 1,  COLOR_MORADO,  "..");
        vga_texto_en(10, 2,  COLOR_MORADO,  ":##:");
        vga_texto_en(9,  3,  COLOR_MORADO,  ":####:           T E C N O L Ó G I C O");
        vga_texto_en(8,  4,  COLOR_MORADO,  ":######:          U N I V E R S I T A R I O");
        vga_texto_en(7,  5,  COLOR_MORADO,  ":###::###:");
        vga_texto_en(6,  6,  COLOR_CELESTE, ":###:++:###:         ###   ####   ####   ###   ####");
        vga_texto_en(5,  7,  COLOR_CELESTE, ":###:++++:###:       #   #  #   # #      #   # #");
        vga_texto_en(4,  8,  COLOR_CELESTE, ":###:++##++:###:      #####  ####  #  ##  #   #  ###");
        vga_texto_en(3,  9,  COLOR_CELESTE, ":###:++####++:###:     #   #  #  #  #   #  #   #     #");
        vga_texto_en(2,  10, COLOR_CELESTE, ":###:++++++++++:###:    #   #  #   #  ####   ###  ####");
        vga_texto_en(1,  11, COLOR_CELESTE, ":###:============:###:");

        const int x0 = 11, y0 = 13, ancho = 58, alto = 10;
        vga_dibujar_caja(x0, y0, ancho, alto, 0x1F, 0x1B);
        vga_texto_en(x0 + 17, y0 + 1, 0x1E, "INICIO DE SESIÓN DE USUARIO");

        for (int i = 0; i < 3; i++) {
            int y = y0 + 3 + i;
            uint8_t col = (i == sel) ? 0x30 : 0x1F;
            for (int x = x0 + 2; x < x0 + ancho - 2; x++) {
                vga[y * COLS + x] = (uint16_t)((col << 8) | ' ');
            }
            vga_texto_en(x0 + 3, y, col, (i == sel) ? "> " : "  ");
            vga_texto_en(x0 + 5, y, col, usuarios[i].nombre_completo);
            vga_texto_en(x0 + 27, y, (i == sel) ? 0x30 : 0x1B, "| ");
            vga_texto_en(x0 + 29, y, (i == sel) ? 0x30 : 0x17, usuarios[i].desc_permisos);
        }

        if (pidiendo_clave) {
            vga_texto_en(x0 + 4, y0 + 7, 0x1F, "Contraseña: ");
            for (int i = 0; i < 20; i++) {
                vga[(y0 + 7) * COLS + x0 + 16 + i] = (0x0F << 8) | ' ';
            }
            for (int i = 0; i < clen && i < 20; i++) {
                vga[(y0 + 7) * COLS + x0 + 16 + i] = (0x0F << 8) | '*';
            }
            cursor_pos(x0 + 16 + clen, y0 + 7);
        } else {
            vga_texto_en(x0 + 4, y0 + 7, 0x17, "Flechas Arr/Abj para elegir usuario y pulsa Enter.");
            cursor_pos(x0 + 3, y0 + 3 + sel);
        }

        if (error_msg[0]) {
            vga_texto_en(x0 + 4, y0 + 8, 0x1C, error_msg);
        }

        vga_texto_en(8, 24, 0x08, "Flechas Arr/Abj: elegir | Enter: ingresar | ESC: cancelar clave");

        int k = teclado_getkey();
        if (!pidiendo_clave) {
            error_msg = "";
            if (k == KEY_UP) {
                sel = (sel + 2) % 3;
            } else if (k == KEY_DOWN) {
                sel = (sel + 1) % 3;
            } else if (k == KEY_ENTER) {
                if (usuarios[sel].clave[0] == '\0') {
                    usuario_activo = sel;
                    fs_set_rol(usuarios[sel].rol);
                    audit_registrar(LOG_OK, usuarios[sel].nombre_corto, "LOGIN", "Inicio de sesion (sin clave)");
                    return;
                } else {
                    pidiendo_clave = 1;
                    clen = 0;
                    clave[0] = '\0';
                }
            }
        } else {
            if (k == KEY_ESC) {
                pidiendo_clave = 0;
                clen = 0;
                clave[0] = '\0';
                error_msg = "";
            } else if (k == KEY_ENTER) {
                clave[clen] = '\0';
                if (igual(clave, usuarios[sel].clave)) {
                    usuario_activo = sel;
                    fs_set_rol(usuarios[sel].rol);
                    audit_registrar(LOG_OK, usuarios[sel].nombre_corto, "LOGIN", "Inicio de sesion exitoso");
                    return;
                } else {
                    audit_registrar(LOG_ALERT, usuarios[sel].nombre_corto, "LOGIN_FAIL", "Contrasena incorrecta");
                    error_msg = "Contraseña incorrecta. Intenta de nuevo.";
                    clen = 0;
                    clave[0] = '\0';
                }
            } else if (k == KEY_BS) {
                if (clen > 0) {
                    clen--;
                    clave[clen] = '\0';
                }
            } else if (k < 0x100 && k != KEY_TAB && clen < 20) {
                clave[clen++] = (char)k;
                clave[clen] = '\0';
                error_msg = "";
            }
        }
    }
}

static void ayuda_linea(const char *cmd, const char *desc) {
    kprint("  ");
    kset_color(COLOR_CELESTE);
    kprint_pad(cmd, 19);
    kset_color(0x07);
    kprint(": ");
    kprint(desc);
    kprint("\n");
}

static void mostrar_ayuda(void) {
    kprint("Lista de comandos del sistema:\n");
    ayuda_linea("mkdir / cd / pwd", "Crea carpetas, navega rutas o muestra ruta actual");
    ayuda_linea("ls [ruta] / tree", "Lista archivos y árbol de directorios con permisos");
    ayuda_linea("touch / write / cat", "Crea archivo, escribe texto o muestra su contenido");
    ayuda_linea("edit <archivo>", "Editor con contador de bytes y aviso de guardado");
    ayuda_linea("cp / mv <or> <dst>", "Copia archivos (cp) o renombra/mueve (mv)");
    ayuda_linea("find / stat / df", "Busca texto, ficha de inodo (stat) o espacio (df)");
    ayuda_linea("chmod <modo> <nom>", "Cambia permisos (solo Administrador)");
    ayuda_linea("rma / rme <nombre>", "Elimina archivo (rma) o directorio vacío (rme)");
    ayuda_linea("save", "Guarda el sistema de archivos en el disco ATA");
    ayuda_linea("date [tz] / uptime", "Reloj real CMOS/RTC y tics del timer PIT (IRQ0)");
    ayuda_linea("ps / proc demo", "Tabla PCB (ps [pcb <id>]) y cambio de contexto real");
    ayuda_linea("sched [q] [ll,r..]", "Diagrama de Gantt y métricas FCFS, SJF y RR");
    ayuda_linea("mem / seg / pag", "Memoria: mem | mem seg | mem pag <m> <refs>");
    ayuda_linea("sysinfo", "Panel resumen del sistema (RAM, CPU, FS, disco)");
    ayuda_linea("log [all | clear]", "Auditoría de seguridad (solo Administrador)");
    ayuda_linea("whoami / logout", "Muestra usuario activo o cierra sesión");
    ayuda_linea("reboot / shutdown", "Reinicio o apagado seguro con aviso de 'save'");
    ayuda_linea("logo / clear", "Muestra el logo o limpia la pantalla");
    kset_color(0x08);
    kprint("  Tips: Flechas Arr/Abj = historial | Tab = autocompletar comandos/archivos.\n");
    kset_color(0x07);
}

static void mostrar_bienvenida(int estado_fs) {
    kclear();
    kprint_logo();
    if (estado_fs == 0) {
        kprint("Sistema de archivos TIC340FS cargado desde el disco ATA.\n");
    } else if (estado_fs == -2) {
        kprint("No se detectó disco ATA (IDE primario maestro): archivos solo en RAM.\n");
    } else {
        kprint("Disco sin formato previo. Usa 'save' para guardar en disco.\n");
    }
    kprint("Sesión iniciada como: ");
    kset_color(0x0E);
    kprint(usuarios[usuario_activo].nombre_completo);
    kset_color(0x07);
    kprint(" (");
    kprint(usuarios[usuario_activo].desc_permisos);
    kprint(")\n");
    kprint("Bienvenido. Escribe ");
    kset_color(COLOR_CELESTE);
    kprint("help");
    kset_color(0x07);
    kprint(" para ver los comandos o ");
    kset_color(COLOR_CELESTE);
    kprint("sysinfo");
    kset_color(0x07);
    kprint(" para ver el estado del sistema.\n\n");
}

static int requiere_arg(const char *arg, const char *uso) {
    if (*arg) return 1;
    kprint("Uso: ");
    kprint(uso);
    kprint("\n");
    return 0;
}

static int dividir_dos_args(char *arg, char **a1, char **a2) {
    if (!*arg) return 0;
    char *esp = arg;
    while (*esp && *esp != ' ') esp++;
    if (*esp != ' ') return 0;
    *esp = '\0';
    char *resto = esp + 1;
    while (*resto == ' ') resto++;
    if (!*resto) return 0;
    *a1 = arg;
    *a2 = resto;
    return 1;
}

void kernel_main(uint32_t magic, uint32_t mbi_dir) {
    uint32_t ram_kb = 0;
    if (magic == 0x2BADB002u) {
        const uint32_t *mbi = (const uint32_t *)mbi_dir;
        if (mbi[0] & 1) ram_kb = mbi[2] + 1024;
    }
    vga_fuente_tildes();
    cursor_init();
    gdt_init();
    idt_init();
    paginacion_init(ram_kb);
    reloj_init();
    proc_init();
    audit_init();

    int estado_fs = fs_init();
    audit_registrar(LOG_INFO, "sistema", "ARRANQUE",
                    estado_fs == 0 ? "Kernel listo + TIC340FS ATA" : "Kernel listo (FS en RAM)");

    pantalla_login();
    mostrar_bienvenida(estado_fs);

    char linea[128];
    while (1) {
        kernel_imprimir_prompt();
        teclado_readline(linea, 128);

        char *cmd = linea;
        while (*cmd == ' ') cmd++;
        char *arg = cmd;
        while (*arg && *arg != ' ') arg++;
        if (*arg) { *arg++ = '\0'; while (*arg == ' ') arg++; }
        char *fin = arg;
        while (*fin) fin++;
        while (fin > arg && fin[-1] == ' ') *--fin = '\0';

        if (cmd[0] == '\0') continue;
        else if (igual(cmd, "mkdir")) { if (requiere_arg(arg, "mkdir <dir>")) fs_mkdir(arg); }
        else if (igual(cmd, "cd")) fs_cd(*arg ? arg : "/");
        else if (igual(cmd, "pwd")) { fs_pwd(); kprint("\n"); }
        else if (igual(cmd, "touch")) { if (requiere_arg(arg, "touch <archivo>")) fs_touch(arg); }
        else if (igual(cmd, "cat")) { if (requiere_arg(arg, "cat <archivo>")) fs_cat(arg); }
        else if (igual(cmd, "edit")) { if (requiere_arg(arg, "edit <archivo>")) fs_edit(arg); }
        else if (igual(cmd, "stat")) { fs_stat(*arg ? arg : "."); }
        else if (igual(cmd, "df")) fs_df();
        else if (igual(cmd, "find")) { if (requiere_arg(arg, "find <texto>")) fs_find(arg); }
        else if (igual(cmd, "cp")) {
            char *a1, *a2;
            if (dividir_dos_args(arg, &a1, &a2)) fs_cp(a1, a2);
            else kprint("Uso: cp <archivo_origen> <destino | directorio>\n");
        }
        else if (igual(cmd, "mv")) {
            char *a1, *a2;
            if (dividir_dos_args(arg, &a1, &a2)) fs_mv(a1, a2);
            else kprint("Uso: mv <origen> <nuevo_nombre | directorio>\n");
        }
        else if (igual(cmd, "rma")) { if (requiere_arg(arg, "rma <archivo>")) fs_rma(arg); }
        else if (igual(cmd, "rme")) { if (requiere_arg(arg, "rme <directorio>")) fs_rme(arg); }
        else if (igual(cmd, "rm")) {
            kprint("Usa 'rma <archivo>' para eliminar archivos o 'rme <directorio>' para directorios.\n");
        }
        else if (igual(cmd, "chmod") || igual(cmd, "write")) {
            int es_chmod = igual(cmd, "chmod");
            char *a1, *a2;
            if (dividir_dos_args(arg, &a1, &a2)) {
                if (es_chmod) fs_chmod(a1, a2);
                else fs_write(a1, a2);
            } else {
                kprint(es_chmod ? "Uso: chmod <modo> <archivo/dir> (ej: chmod 644 nota.txt)\n"
                                : "Uso: write <archivo> <texto>\n");
            }
        }
        else if (igual(cmd, "ls")) fs_ls(arg);
        else if (igual(cmd, "tree")) fs_tree(-1, 0);
        else if (igual(cmd, "save")) fs_save();
        else if (igual(cmd, "date")) reloj_cmd_date(arg);
        else if (igual(cmd, "uptime")) reloj_cmd_uptime();
        else if (igual(cmd, "ps")) proc_cmd_ps(arg);
        else if (igual(cmd, "proc")) {
            if (igual(arg, "demo")) proc_cmd_demo();
            else kprint("Uso: proc demo\n");
        }
        else if (igual(cmd, "sched")) proc_cmd_sched(arg);
        else if (igual(cmd, "sysinfo")) cmd_sysinfo();
        else if (igual(cmd, "log")) audit_cmd_log(arg, usuarios[usuario_activo].rol);
        else if (igual(cmd, "reboot")) cmd_energia(1);
        else if (igual(cmd, "shutdown")) cmd_energia(0);
        else if (igual(cmd, "logo")) { kclear(); kprint_logo(); }
        else if (igual(cmd, "mem")) mem_comando(arg);
        else if (igual(cmd, "clear")) kclear();
        else if (igual(cmd, "help")) mostrar_ayuda();
        else if (igual(cmd, "whoami")) {
            kprint("Usuario: ");
            kprint(usuarios[usuario_activo].nombre_completo);
            kprint(" (");
            kprint(usuarios[usuario_activo].nombre_corto);
            kprint(") | Permisos: ");
            kprint(usuarios[usuario_activo].desc_permisos);
            kprint("\n");
        }
        else if (igual(cmd, "logout") || igual(cmd, "salir")) {
            audit_registrar(LOG_INFO, usuarios[usuario_activo].nombre_corto, "LOGOUT", "Sesion cerrada");
            fs_reset_dir();
            teclado_hist_clear();
            pantalla_login();
            mostrar_bienvenida(fs_estado_disco());
        }
        else kprint("Comando no reconocido. Escribe 'help' para ver la ayuda.\n");
    }
}
EOF

CFLAGS="-m32 -ffreestanding -fno-pie -fno-pic -fno-stack-protector -fno-tree-loop-distribute-patterns -O2 -Wall -Wextra"
as --32 boot.s -o boot.o
as --32 cpu.s -o cpu.o
gcc $CFLAGS -c reloj.c -o reloj.o
gcc $CFLAGS -c proc.c -o proc.o
gcc $CFLAGS -c audit.c -o audit.o
gcc $CFLAGS -c teclado.c -o teclado.o
gcc $CFLAGS -c ata.c -o ata.o
gcc $CFLAGS -c fs.c -o fs.o
gcc $CFLAGS -c mem.c -o mem.o
gcc $CFLAGS -c kernel.c -o kernel.o
ld -m elf_i386 -T linker.ld -o kernel.elf boot.o cpu.o reloj.o proc.o audit.o teclado.o ata.o fs.o mem.o kernel.o

mkdir -p isodir/boot/grub
cp kernel.elf isodir/boot/kernel.elf
cat << 'EOF' > isodir/boot/grub/grub.cfg
set timeout=0
set default=0
menuentry "ARGOS - Sistema Operativo" {
    multiboot /boot/kernel.elf
    boot
}
EOF

grub-mkrescue -o argos_os.iso isodir
echo "Listo: ~/argos_os/argos_os.iso"
if [ -d "/mnt/c/Users/Public" ]; then
    cp argos_os.iso /mnt/c/Users/Public/argos_os.iso
    echo "Copiado a Windows: C:\\Users\\Public\\argos_os.iso"
fi
