/*
 * Modulo 8: Administrador de Tareas y Monitor de Recursos en Vivo (Dual-Mode)
 *  - Modo Facil (monitor_admin_tareas): Estilo Administrador de Tareas de Windows
 *    pensado para usuarios comunes desde el Menu Principal:
 *      * Pestana 1 (Rendimiento): CPU % real con grafica de historial en vivo,
 *        Memoria RAM (usada/libre), Almacenamiento (archivos/espacio) y Red/Internet.
 *      * Pestana 2 (Programas activos): Lista de tareas en lenguaje cotidiano.
 *  - Modo Tecnico (monitor_top): Monitor avanzado para programadores desde consola:
 *      * CPU % real (IRQ0 Busy vs Idle + sparkline), Kernel KB / RAM MB, CR0.PG, #PF,
 *        TIC340FS v2 ATA LBA28, Intel e1000 TX/RX y tabla PCB completa (PID/PPID/ESP/CTX).
 *  - Tecla TAB alterna en vivo entre ambos modos; tecla T ejecuta prueba real de carga CPU.
 */
#include <stdint.h>
#include "monitor.h"
#include "proc.h"
#include "multitarea.h"
#include "mem.h"
#include "fs.h"
#include "net.h"
#include "e1000.h"
#include "reloj.h"
#include "audit.h"
#include "teclado.h"
#include "scholar.h"

#define COLS 80

extern void kvga_texto_en(int x, int y, uint8_t color, const char *s);
extern void kvga_dibujar_caja(int x0, int y0, int ancho, int alto, uint8_t fondo, uint8_t borde);
extern void kvga_barra_titulo(const char *t);
extern void kvga_limpiar_area(int y_ini, int y_fin, uint8_t color);
extern void kset_cursor(int x, int y);
extern const char *kernel_usuario_nombre_completo(void);
extern const char *kernel_tema_nombre(void);

extern int     kernel_get_tema(void);
extern uint8_t kcol_fondo(void);
extern uint8_t kcol_barra(void);
extern uint8_t kcol_caja(void);
extern uint8_t kcol_borde(void);
extern uint8_t kcol_caja_tit(void);
extern uint8_t kcol_caja_ten(void);
extern uint8_t kcol_sel(void);
extern uint8_t kcol_acento(void);
extern uint8_t kcol_titulo(void);
extern uint8_t kcol_ok(void);
extern uint8_t kcol_aviso(void);
extern uint8_t kcol_tenue(void);
extern uint8_t kcol_dato(void);

static pcb_t snap[MAX_PROCS];

static int m_slen(const char *s) { int n = 0; while (s[n]) n++; return n; }

static int m_igual(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static void m_scpy(char *d, const char *s, int max) {
    int i = 0;
    while (i < max - 1 && s && s[i]) { d[i] = s[i]; i++; }
    d[i] = '\0';
}

static void m_u32_str(uint32_t v, char *out) {
    char tmp[12];
    int n = 0;
    do { tmp[n++] = (char)('0' + (v % 10u)); v /= 10u; } while (v);
    for (int i = 0; i < n; i++) out[i] = tmp[n - 1 - i];
    out[n] = '\0';
}

static void m_hex8_str(uint32_t v, char *out) {
    static const char hx[] = "0123456789ABCDEF";
    out[0] = '0'; out[1] = 'x';
    for (int i = 0; i < 8; i++) out[2 + i] = hx[(v >> ((7 - i) * 4)) & 0xFu];
    out[10] = '\0';
}

static void m_ip_str(uint32_t ip, char *out) {
    int p = 0;
    for (int k = 3; k >= 0; k--) {
        uint32_t oct = (ip >> (k * 8)) & 0xFFu;
        char tmp[4]; int n = 0;
        do { tmp[n++] = (char)('0' + (oct % 10u)); oct /= 10u; } while (oct);
        while (n--) out[p++] = tmp[n];
        if (k > 0) out[p++] = '.';
    }
    out[p] = '\0';
}

static void m_uptime_str(char out[10]) {
    uint32_t up = reloj_uptime_seg();
    uint32_t uh = up / 3600u, um = (up % 3600u) / 60u, us = up % 60u;
    out[0] = (char)('0' + (uh / 10u) % 10u); out[1] = (char)('0' + uh % 10u); out[2] = ':';
    out[3] = (char)('0' + um / 10u);         out[4] = (char)('0' + um % 10u); out[5] = ':';
    out[6] = (char)('0' + us / 10u);         out[7] = (char)('0' + us % 10u); out[8] = '\0';
}

static uint8_t m_color_carga(uint32_t pct, int en_caja) {
    if (pct >= 80u) return en_caja ? (kernel_get_tema() == 1 ? 0x74 : 0x1C) : 0x0C;
    if (pct >= 45u) return en_caja ? kcol_caja_tit() : kcol_aviso();
    return en_caja ? (kernel_get_tema() == 1 ? 0x72 : 0x1A) : kcol_ok();
}

static void m_barra_progreso(int x, int y, int ancho, uint32_t pct, uint8_t col_lleno) {
    if (pct > 100u) pct = 100u;
    if (ancho > 32) ancho = 32;
    int llenos = (int)((pct * (uint32_t)ancho) / 100u);
    if (pct > 0u && llenos == 0) llenos = 1;
    char s[36];
    s[0] = '[';
    for (int i = 0; i < ancho; i++) s[1 + i] = (i < llenos) ? '#' : '.';
    s[1 + ancho] = ']';
    s[2 + ancho] = '\0';
    kvga_texto_en(x, y, col_lleno, s);
}

static void m_barra_inf(const char *texto, int es_aviso) {
    uint8_t bg = kcol_barra();
    uint8_t fg = es_aviso ? (uint8_t)((bg & 0xF0) | 0x0E) : bg;
    if (kernel_get_tema() == 2 && es_aviso) fg = 0x2F;
    char vacio[81];
    for (int i = 0; i < COLS; i++) vacio[i] = ' ';
    vacio[COLS] = '\0';
    kvga_texto_en(0, 24, bg, vacio);
    kvga_texto_en(1, 24, fg, texto);
}

static const char *m_est_nom_tec(uint8_t e) {
    switch (e) {
        case PROC_NUEVO: return "Nuevo    ";
        case PROC_LISTO: return "Listo    ";
        case PROC_EJEC:  return "Ejecución";
        case PROC_BLOQ:  return "Bloqueado";
        case PROC_TERM:  return "Terminado";
        default:         return "Libre    ";
    }
}

static char m_est_st(uint8_t e) {
    if (e == PROC_EJEC || e == PROC_LISTO) return 'R';
    if (e == PROC_BLOQ || e == PROC_NUEVO) return 'S';
    if (e == PROC_TERM) return 'Z';
    return '-';
}

/* Traduccion amigable de procesos del kernel para personas comunes */
static void m_info_amigable(const pcb_t *p, const char **nom, const char **tipo, const char **desc) {
    if (m_igual(p->nombre, "kernel/idle")) {
        *nom  = "Ahorro de energía (Sistema)";
        *tipo = "Sistema       ";
        *desc = "Mantiene el procesador descansando cuando no estás haciendo tareas.";
    } else if (m_igual(p->nombre, "init/argos")) {
        *nom  = "Inicio de ARGOS OS";
        *tipo = "Sistema       ";
        *desc = "Arranca todos los componentes principales al encender el equipo.";
    } else if (m_igual(p->nombre, "reloj_irq0")) {
        *nom  = "Reloj y temporizador";
        *tipo = "Segundo plano ";
        *desc = "Actualiza la hora, el cronómetro y mide el uso real del procesador.";
    } else if (m_igual(p->nombre, "shell")) {
        *nom  = "Escritorio y menú ARGOS";
        *tipo = "Aplicación    ";
        *desc = "Interfaz principal donde abres programas, el buscador y la consola.";
    } else if (m_igual(p->nombre, "tic340fs")) {
        *nom  = "Gestor de archivos y disco";
        *tipo = "Almacenamiento";
        *desc = "Administra tus carpetas, documentos y el guardado en el disco.";
    } else if (m_igual(p->nombre, "tarea_A")) {
        *nom  = "Tarea de prueba A";
        *tipo = "Multitarea    ";
        *desc = "Proceso de demostración que alterna turnos reales de procesador.";
    } else if (m_igual(p->nombre, "tarea_B")) {
        *nom  = "Tarea de prueba B";
        *tipo = "Multitarea    ";
        *desc = "Proceso de demostración que alterna turnos reales de procesador.";
    } else if (m_igual(p->nombre, "tarea_C")) {
        *nom  = "Tarea de prueba C";
        *tipo = "Multitarea    ";
        *desc = "Proceso de demostración que alterna turnos reales de procesador.";
    } else if (m_igual(p->nombre, "servidor_web")) {
        *nom  = "Servidor web";
        *tipo = "Segundo plano ";
        *desc = "Entrega tus páginas al navegador de Windows mientras usas ARGOS.";
    } else if (m_igual(p->nombre, "descargas")) {
        *nom  = "Cola de descargas";
        *tipo = "Segundo plano ";
        *desc = "Baja páginas y PDF a la carpeta Descargas mientras usas ARGOS.";
    } else {
        *nom  = p->nombre;
        *tipo = "Proceso       ";
        *desc = "Tarea administrada por el sistema operativo ARGOS OS.";
    }
}

static const char *m_est_amigable(const pcb_t *p) {
    if (m_igual(p->nombre, "kernel/idle")) return "En reposo  ";
    if (p->estado == PROC_EJEC)  return "En uso     ";
    if (p->estado == PROC_LISTO) return "Activo     ";
    if (p->estado == PROC_BLOQ)  return "Listo      ";
    if (p->estado == PROC_TERM)  return "Finalizado ";
    return "Inactivo   ";
}

/* Prueba real de carga de CPU (~1.1 s calculando primos sin hlt) para ver subir la grafica */
static uint32_t ejecutar_test_cpu(void) {
    m_barra_inf("Ejecutando prueba de carga real del procesador (1 s)... espera un momento", 1);
    uint32_t t0 = reloj_ticks();
    uint32_t primos = 0;
    uint32_t n = 2;
    teclado_senal_armar();              /* Mejora 2: Esc corta la prueba */
    while ((reloj_ticks() - t0) < 110u) {
        int es_p = 1;
        for (uint32_t d = 2; d * d <= n; d++) {
            if ((n % d) == 0u) { es_p = 0; break; }
        }
        if (es_p) primos++;
        n++;
        if (n > 25000u) n = 2;
        if (teclado_senal_recibida()) break;
    }
    teclado_senal_desarmar();
    return primos;
}

/* ==================== VISTA FACIL: PESTANA 1 (RENDIMIENTO ESTILO WINDOWS) ==================== */
static void dibujar_facil_rendimiento(const char *aviso) {
    kvga_barra_titulo("ARGOS - ADMINISTRADOR DE TAREAS");
    kvga_limpiar_area(1, 23, kcol_fondo());

    /* Barra de pestanas (fila 2) */
    kvga_texto_en(2, 2, kcol_sel(),   " 1. Rendimiento ");
    kvga_texto_en(19, 2, kcol_tenue(), " 2. Programas activos ");
    kvga_texto_en(53, 2, kcol_acento(), "TAB: Vista Programador");

    uint8_t cpu_pct = reloj_cpu_pct();
    char s1[16], s2[16], up_s[10];
    m_uptime_str(up_s);

    /* ===== 1) CUADRO CPU (cols 2..46, rows 3..13) ===== */
    kvga_dibujar_caja(2, 3, 45, 11, kcol_caja(), kcol_borde());
    kvga_texto_en(4, 4, kcol_caja_tit(), "PROCESADOR (CPU)");
    m_u32_str(cpu_pct, s1);
    kvga_texto_en(35, 4, kcol_caja_ten(), "Uso: ");
    kvga_texto_en(40, 4, m_color_carga(cpu_pct, 1), s1);
    kvga_texto_en(40 + m_slen(s1), 4, m_color_carga(cpu_pct, 1), "%");

    m_barra_progreso(4, 5, 30, cpu_pct, m_color_carga(cpu_pct, 1));

    /* Grafica de historial en vivo de 5 filas x 24 columnas (rows 6..10) */
    uint8_t hist[24];
    reloj_cpu_historial(hist, 24);
    kvga_texto_en(4,  6, kcol_caja_ten(), "100%|");
    kvga_texto_en(4,  7, kcol_caja_ten(), " 75%|");
    kvga_texto_en(4,  8, kcol_caja_ten(), " 50%|");
    kvga_texto_en(4,  9, kcol_caja_ten(), " 25%|");
    kvga_texto_en(4, 10, kcol_caja_ten(), "  0%+------------------------");

    for (int c = 0; c < 24; c++) {
        uint8_t v = hist[c];
        for (int row = 0; row < 4; row++) {
            uint8_t umbral = (uint8_t)((4 - row) * 25 - 12); /* 88, 63, 38, 13 */
            int y = 6 + row;
            if (v >= umbral) {
                kvga_texto_en(9 + c, y, m_color_carga(v, 1), "#");
            } else if (row == 3 && v > 0) {
                kvga_texto_en(9 + c, y, kcol_borde(), ".");
            }
        }
    }
    kvga_texto_en(34, 7, kcol_caja_ten(), "Historial");
    kvga_texto_en(34, 8, kcol_caja_ten(), "en vivo");
    kvga_texto_en(34, 9, kcol_borde(),    "(12 seg)");

    const char *est_cpu = (cpu_pct >= 80) ? "Carga alta" : (cpu_pct >= 40 ? "Uso moderado" : "Baja carga (óptimo)");
    kvga_texto_en(4, 11, kcol_caja_ten(), "Estado: ");
    kvga_texto_en(12, 11, m_color_carga(cpu_pct, 1), est_cpu);
    kvga_texto_en(4, 12, kcol_caja_ten(), "1 núcleo x86 | Encendido: ");
    kvga_texto_en(30, 12, kcol_caja(), up_s);

    /* ===== 2) CUADRO MEMORIA RAM (cols 48..77, rows 3..13) ===== */
    kvga_dibujar_caja(48, 3, 30, 11, kcol_caja(), kcol_borde());
    kvga_texto_en(50, 4, kcol_caja_tit(), "MEMORIA (RAM)");

    uint32_t ram_mb = mem_ram_mb();
    uint32_t ker_kb = mem_kernel_kb();
    uint32_t ram_kb = (ram_mb > 0) ? (ram_mb * 1024u) : 1024u;
    uint32_t pct_ram = (ker_kb * 100u) / ram_kb;
    if (pct_ram == 0 && ker_kb > 0) pct_ram = 1u;
    uint32_t usada_mb = (ker_kb + 1023u) / 1024u;
    uint32_t libre_mb = (ram_mb > usada_mb) ? (ram_mb - usada_mb) : 0u;

    m_barra_progreso(50, 5, 18, pct_ram, m_color_carga(pct_ram, 1));
    m_u32_str(pct_ram, s1);
    kvga_texto_en(71, 5, m_color_carga(pct_ram, 1), s1);
    kvga_texto_en(71 + m_slen(s1), 5, m_color_carga(pct_ram, 1), "%");

    m_u32_str(ker_kb, s1);
    kvga_texto_en(50, 7, kcol_caja_ten(), "En uso  : ");
    kvga_texto_en(60, 7, kcol_caja_tit(), s1);
    kvga_texto_en(60 + m_slen(s1), 7, kcol_caja(), " KB (~1 MB)");

    m_u32_str(libre_mb, s1);
    kvga_texto_en(50, 8, kcol_caja_ten(), "Libre   : ");
    kvga_texto_en(60, 8, kcol_ok(), s1);
    kvga_texto_en(60 + m_slen(s1), 8, kcol_caja(), " MB");

    m_u32_str(ram_mb, s1);
    kvga_texto_en(50, 9, kcol_caja_ten(), "Total   : ");
    kvga_texto_en(60, 9, kcol_caja(), s1);
    kvga_texto_en(60 + m_slen(s1), 9, kcol_caja(), " MB");

    kvga_texto_en(50, 11, kcol_caja_ten(), "Rendimiento:");
    kvga_texto_en(50, 12, kcol_ok(), "Excelente (ultraligero)");

    /* ===== 3) CUADRO ALMACENAMIENTO / DISCO (cols 2..46, rows 14..21) ===== */
    kvga_dibujar_caja(2, 14, 45, 8, kcol_fondo(), kcol_acento());
    kvga_texto_en(4, 15, kcol_titulo(), "ALMACENAMIENTO (DISCO)");

    int usados = 0, archs = 0, dirs = 0;
    uint32_t bytes_fs = 0;
    fs_contar_nodos(&usados, &archs, &dirs, &bytes_fs);
    uint32_t pct_fs = ((uint32_t)usados * 100u) / (uint32_t)MAX_NODOS;
    uint32_t kb_usados = (bytes_fs > 0) ? ((bytes_fs + 1023u) / 1024u) : 0u;

    m_barra_progreso(4, 16, 30, pct_fs, m_color_carga(pct_fs, 0));
    m_u32_str(pct_fs, s1);
    kvga_texto_en(37, 16, m_color_carga(pct_fs, 0), s1);
    kvga_texto_en(37 + m_slen(s1), 16, m_color_carga(pct_fs, 0), "%");

    m_u32_str((uint32_t)usados, s1);
    m_u32_str(kb_usados, s2);
    kvga_texto_en(4, 18, kcol_tenue(), "Archivos : ");
    kvga_texto_en(15, 18, kcol_dato(), s1);
    kvga_texto_en(15 + m_slen(s1), 18, kcol_fondo(), "/" MAX_NODOS_TXT "  (");
    int px = 15 + m_slen(s1) + 7;
    kvga_texto_en(px, 18, kcol_dato(), s2);
    kvga_texto_en(px + m_slen(s2), 18, kcol_fondo(), "/2559 KB)");   /* 512 x 4095 B + 1024 x 512 B */

    kvga_texto_en(4, 19, kcol_tenue(), "Estado   : ");
    if (fs_estado_disco() == -2)
        kvga_texto_en(15, 19, 0x0C, "Solo en memoria (sin disco)");
    else if (fs_hay_cambios())
        kvga_texto_en(15, 19, kcol_aviso(), "Cambios sin guardar (pulsa G)");
    else
        kvga_texto_en(15, 19, kcol_ok(), "Todo guardado en el disco");

    kvga_texto_en(4, 20, kcol_tenue(), "Usuario  : ");
    kvga_texto_en(15, 20, kcol_fondo(), kernel_usuario_nombre_completo());

    /* ===== 4) CUADRO RED E INTERNET (cols 48..77, rows 14..21) ===== */
    kvga_dibujar_caja(48, 14, 30, 8, kcol_fondo(), kcol_acento());
    kvga_texto_en(50, 15, kcol_titulo(), "RED E INTERNET");

    uint32_t tx = 0, rx = 0;
    e1000_stats(&tx, &rx);
    if (net_tiene_ip()) {
        char ip_s[20];
        m_ip_str(net_mi_ip(), ip_s);
        kvga_texto_en(50, 16, kcol_ok(), "Estado  : Conectado");
        kvga_texto_en(50, 17, kcol_tenue(), "Dir. IP : ");
        kvga_texto_en(60, 17, kcol_dato(), ip_s);
        m_u32_str(tx, s1);
        m_u32_str(rx, s2);
        kvga_texto_en(50, 18, kcol_tenue(), "Enviados: ");
        kvga_texto_en(60, 18, kcol_fondo(), s1);
        kvga_texto_en(60 + m_slen(s1), 18, kcol_tenue(), " paq.");
        kvga_texto_en(50, 19, kcol_tenue(), "Recib.  : ");
        kvga_texto_en(60, 19, kcol_fondo(), s2);
        kvga_texto_en(60 + m_slen(s2), 19, kcol_tenue(), " paq.");
        kvga_texto_en(50, 20, kcol_ok(), "Google Académico: Listo");
    } else {
        kvga_texto_en(50, 17, kcol_aviso(), "Estado: Sin conexión");
        kvga_texto_en(50, 19, kcol_tenue(), "Usa Ajustes -> Reconectar");
    }

    kvga_texto_en(3, 23, kcol_acento(), "1/2: Pestañas | T: Probar CPU | G: Guardar | TAB: Modo Técnico | ESC: Salir");
    if (aviso[0]) m_barra_inf(aviso, 1);
    else m_barra_inf("Administrador de Tareas (en vivo cada 0.5 s) | Pulsa T para probar la CPU", 0);
    kset_cursor(2, 2);
}

/* ==================== VISTA FACIL: PESTANA 2 (PROGRAMAS ACTIVOS) ==================== */
static void dibujar_facil_programas(int n_procs, int sel, const char *aviso) {
    kvga_barra_titulo("ARGOS - ADMINISTRADOR DE TAREAS");
    kvga_limpiar_area(1, 23, kcol_fondo());

    kvga_texto_en(2,  2, kcol_tenue(), " 1. Rendimiento ");
    kvga_texto_en(19, 2, kcol_sel(),   " 2. Programas activos ");
    kvga_texto_en(53, 2, kcol_acento(), "TAB: Vista Programador");

    uint8_t cpu_pct = reloj_cpu_pct();
    char s_n[8], s_cpu[8], s_ram[10];
    m_u32_str((uint32_t)n_procs, s_n);
    m_u32_str(cpu_pct, s_cpu);
    m_u32_str(mem_ram_mb(), s_ram);

    kvga_texto_en(2, 3, kcol_tenue(), "Tareas activas: ");
    kvga_texto_en(18, 3, kcol_dato(), s_n);
    kvga_texto_en(24, 3, kcol_tenue(), "| Uso de CPU: ");
    kvga_texto_en(38, 3, m_color_carga(cpu_pct, 0), s_cpu);
    kvga_texto_en(38 + m_slen(s_cpu), 3, m_color_carga(cpu_pct, 0), "%");
    kvga_texto_en(46, 3, kcol_tenue(), "| RAM libre: ~");
    m_u32_str(mem_ram_mb() > 1 ? mem_ram_mb() - 1 : 0, s_ram);
    kvga_texto_en(60, 3, kcol_ok(), s_ram);
    kvga_texto_en(60 + m_slen(s_ram), 3, kcol_tenue(), " MB");

    kvga_dibujar_caja(2, 4, 76, 18, kcol_fondo(), kcol_acento());
    kvga_texto_en(4, 5, kcol_acento(), "PROGRAMA / SERVICIO              TIPO            ESTADO       CPU");

    const char *desc_sel = "Selecciona una tarea con las flechas para ver qué hace.";
    for (int i = 0; i < n_procs && i < 11; i++) {
        int y = 6 + i;
        int is_sel = (i == sel);
        uint8_t col = is_sel ? kcol_sel() : kcol_fondo();

        char bg[75];
        for (int c = 0; c < 74; c++) bg[c] = ' ';
        bg[74] = '\0';
        kvga_texto_en(3, y, col, bg);

        const char *nom = 0, *tipo = 0, *desc = 0;
        m_info_amigable(&snap[i], &nom, &tipo, &desc);
        if (is_sel) desc_sel = desc;

        const char *est = m_est_amigable(&snap[i]);
        char cpu_s[10];
        if (m_igual(snap[i].nombre, "kernel/idle")) {
            uint8_t idl = (cpu_pct <= 100) ? (uint8_t)(100 - cpu_pct) : 0;
            m_u32_str(idl, cpu_s);
            int l = m_slen(cpu_s);
            cpu_s[l] = '%'; cpu_s[l + 1] = '\0';
        } else if (m_igual(snap[i].nombre, "shell")) {
            m_u32_str(cpu_pct, cpu_s);
            int l = m_slen(cpu_s);
            cpu_s[l] = '%'; cpu_s[l + 1] = '\0';
        } else if (snap[i].estado == PROC_TERM) {
            m_scpy(cpu_s, "0%", sizeof(cpu_s));
        } else {
            m_scpy(cpu_s, "<1%", sizeof(cpu_s));
        }

        uint8_t c_est = is_sel ? kcol_sel() :
                        (snap[i].estado == PROC_EJEC ? kcol_ok() :
                        (snap[i].estado == PROC_TERM ? kcol_tenue() : kcol_acento()));

        kvga_texto_en(4,  y, is_sel ? kcol_sel() : kcol_dato(), nom);
        kvga_texto_en(37, y, is_sel ? kcol_sel() : kcol_tenue(), tipo);
        kvga_texto_en(53, y, c_est, est);
        kvga_texto_en(66, y, is_sel ? kcol_sel() : kcol_dato(), cpu_s);
    }

    kvga_texto_en(4, 19, kcol_titulo(), "Descripción:");
    kvga_texto_en(4, 20, kcol_fondo(), desc_sel);

    kvga_texto_en(3, 23, kcol_acento(), "1/2: Pestañas | Arr/Abj: Elegir | T: Probar CPU | TAB: Técnico | ESC: Salir");
    if (aviso[0]) m_barra_inf(aviso, 1);
    else m_barra_inf("Programas y servicios en ejecución | 1: Gráficas | M: Multitarea en vivo", 0);
    kset_cursor(3, n_procs > 0 ? (6 + sel) : 6);
}

/* ==================== VISTA TECNICA (PROGRAMADOR: TOP) ==================== */
static void dibujar_tecnico(int n_procs, int sel, const char *aviso) {
    kvga_barra_titulo("ARGOS - MONITOR TÉCNICO DEL KERNEL (TOP)");
    kvga_limpiar_area(1, 23, kcol_fondo());

    uint32_t ahora = reloj_ticks();
    uint8_t  cpu_pct = reloj_cpu_pct();
    char up_s[10], tics_s[14], s1[14], s2[14], s3[14];
    m_uptime_str(up_s);
    m_u32_str(ahora, tics_s);

    /* Fila 2: Encendido, PIT 100Hz, Busy/Idle y Sesion */
    kvga_texto_en(2, 2, kcol_acento(), "Up: ");
    kvga_texto_en(6, 2, kcol_dato(), up_s);
    kvga_texto_en(15, 2, kcol_tenue(), "| PIT 100Hz: ");
    kvga_texto_en(28, 2, kcol_ok(), tics_s);
    kvga_texto_en(38, 2, kcol_tenue(), "| Busy/Idle: ");
    m_u32_str(reloj_tics_busy(), s1);
    m_u32_str(reloj_tics_idle(), s2);
    kvga_texto_en(51, 2, kcol_aviso(), s1);
    int px = 51 + m_slen(s1);
    kvga_texto_en(px, 2, kcol_tenue(), "/");
    kvga_texto_en(px + 1, 2, kcol_ok(), s2);

    /* Caja de Hardware y Recursos (filas 3..9) */
    kvga_dibujar_caja(2, 3, 76, 7, kcol_caja(), kcol_borde());

    /* Fila 4: CPU x86 real + sparkline 16 muestras */
    kvga_texto_en(4, 4, kcol_caja_tit(), "CPU x86 ");
    m_barra_progreso(13, 4, 14, cpu_pct, m_color_carga(cpu_pct, 1));
    m_u32_str(cpu_pct, s1);
    kvga_texto_en(30, 4, m_color_carga(cpu_pct, 1), s1);
    kvga_texto_en(30 + m_slen(s1), 4, m_color_carga(cpu_pct, 1), "%");

    uint8_t hist[16];
    reloj_cpu_historial(hist, 16);
    char spark[20];
    spark[0] = '[';
    for (int i = 0; i < 16; i++) {
        uint8_t v = hist[i];
        spark[1 + i] = (v >= 80) ? '#' : (v >= 55 ? '=' : (v >= 30 ? ':' : (v >= 10 ? '.' : '_')));
    }
    spark[17] = ']';
    spark[18] = '\0';
    kvga_texto_en(36, 4, kcol_caja_ten(), "Hist:");
    kvga_texto_en(41, 4, kcol_borde(), spark);
    kvga_texto_en(61, 4, kcol_caja_ten(), "IRQ0 (hlt)");

    /* Fila 5: Memoria RAM / Kernel / Paginacion */
    uint32_t ram_mb = mem_ram_mb();
    uint32_t ker_kb = mem_kernel_kb();
    uint32_t ram_kb = (ram_mb > 0) ? (ram_mb * 1024u) : 1024u;
    uint32_t pct_ram = (ker_kb * 100u) / ram_kb;
    if (pct_ram == 0 && ker_kb > 0) pct_ram = 1u;
    m_u32_str(ker_kb, s1);
    m_u32_str(ram_mb, s2);
    m_u32_str(mem_pf_total(), s3);

    kvga_texto_en(4, 5, kcol_caja_tit(), "MEMORIA ");
    m_barra_progreso(13, 5, 14, pct_ram, m_color_carga(pct_ram, 1));
    kvga_texto_en(30, 5, kcol_caja(), "Kernel ");
    kvga_texto_en(37, 5, kcol_caja_tit(), s1);
    kvga_texto_en(37 + m_slen(s1), 5, kcol_caja(), " KB / ");
    px = 37 + m_slen(s1) + 6;
    kvga_texto_en(px, 5, kcol_caja_tit(), s2);
    kvga_texto_en(px + m_slen(s2), 5, kcol_caja(), " MB");
    kvga_texto_en(57, 5, kcol_borde(), mem_paginacion_activa() ? "PG=1" : "PG=0");
    kvga_texto_en(63, 5, kcol_caja_ten(), "#PF:");
    kvga_texto_en(68, 5, kcol_caja_tit(), s3);

    /* Fila 6: Disco TIC340FS v2 ATA PIO LBA28 */
    int usados = 0, archs = 0, dirs = 0;
    uint32_t bytes_fs = 0;
    fs_contar_nodos(&usados, &archs, &dirs, &bytes_fs);
    uint32_t pct_fs = ((uint32_t)usados * 100u) / (uint32_t)MAX_NODOS;
    m_u32_str((uint32_t)usados, s1);
    m_u32_str(bytes_fs, s2);

    kvga_texto_en(4, 6, kcol_caja_tit(), "DISCO FS");
    m_barra_progreso(13, 6, 14, pct_fs, m_color_carga(pct_fs, 1));
    kvga_texto_en(30, 6, kcol_caja(), "Nodos ");
    kvga_texto_en(36, 6, kcol_caja_tit(), s1);
    kvga_texto_en(36 + m_slen(s1), 6, kcol_caja(), "/" MAX_NODOS_TXT " | ");
    px = 36 + m_slen(s1) + 7;
    kvga_texto_en(px, 6, kcol_caja(), s2);
    kvga_texto_en(px + m_slen(s2), 6, kcol_caja(), " B");
    if (fs_estado_disco() == -2)
        kvga_texto_en(62, 6, 0x1C, "[Solo RAM]");
    else if (fs_hay_cambios())
        kvga_texto_en(62, 6, kcol_caja_tit(), "[Pend. G] ");
    else
        kvga_texto_en(62, 6, kcol_ok(), "[ATA OK]  ");

    /* Fila 7: Red Intel e1000 */
    uint32_t tx = 0, rx = 0;
    e1000_stats(&tx, &rx);
    m_u32_str(tx, s1);
    m_u32_str(rx, s2);
    kvga_texto_en(4, 7, kcol_caja_tit(), "RED NIC ");
    if (net_tiene_ip()) {
        char ip_s[20];
        m_ip_str(net_mi_ip(), ip_s);
        kvga_texto_en(13, 7, kcol_ok(), "e1000 ACTIVA ");
        kvga_texto_en(27, 7, kcol_caja_tit(), ip_s);
        kvga_texto_en(45, 7, kcol_caja_ten(), "TX:");
        kvga_texto_en(48, 7, kcol_caja(), s1);
        kvga_texto_en(57, 7, kcol_caja_ten(), "RX:");
        kvga_texto_en(60, 7, kcol_caja(), s2);
    } else if (net_listo()) {
        kvga_texto_en(13, 7, kcol_caja_tit(), "e1000 sin IP (usa 'net dhcp')");
    } else {
        kvga_texto_en(13, 7, kcol_caja_ten(), "Sin NIC e1000 detectada");
    }

    /* Fila 8: Auditoria, teclado y pasarela */
    m_u32_str(audit_total(), s3);
    kvga_texto_en(4, 8, kcol_caja_ten(), "Audit: ");
    kvga_texto_en(11, 8, kcol_caja_tit(), s3);
    kvga_texto_en(15, 8, kcol_caja_ten(), "ev | Kbd:");
    kvga_texto_en(24, 8, kcol_borde(), teclado_get_layout() == KBD_ES ? "ES" : (teclado_get_layout() == KBD_US ? "US" : "LA"));
    kvga_texto_en(27, 8, kcol_caja_ten(), "| GW: ");
    kvga_texto_en(33, 8, kcol_borde(), scholar_gateway_str());

    /* Caja de Tabla de Procesos PCB (filas 10..22) */
    kvga_dibujar_caja(2, 10, 76, 13, kcol_fondo(), kcol_acento());
    kvga_texto_en(4, 10, kcol_titulo(), " TABLA DE PROCESOS EN VIVO (PCB) ");
    kvga_texto_en(54, 10, kcol_acento(), " TAB: Vista Fácil ");
    kvga_texto_en(4, 11, kcol_acento(), "PID  PPID  ST  ESTADO     PRIO  TICS     CTX   ESP         NOMBRE");

    for (int i = 0; i < n_procs && i < 10; i++) {
        int y = 12 + i;
        int is_sel = (i == sel);
        uint8_t col = is_sel ? kcol_sel() : kcol_fondo();

        char bg[75];
        for (int c = 0; c < 74; c++) bg[c] = ' ';
        bg[74] = '\0';
        kvga_texto_en(3, y, col, bg);

        pcb_t *p = &snap[i];
        char b_pid[8], b_ppid[8], b_prio[8], b_tics[12], b_ctx[10], b_esp[12];
        char b_st[2] = { m_est_st(p->estado), '\0' };
        m_u32_str(p->pid, b_pid);
        m_u32_str(p->ppid, b_ppid);
        m_u32_str(p->prioridad, b_prio);
        m_u32_str(p->tics_cpu, b_tics);
        m_u32_str(p->cambios_ctx, b_ctx);
        m_hex8_str(p->esp, b_esp);

        uint8_t c_est = is_sel ? kcol_sel() :
                        (p->estado == PROC_EJEC ? kcol_ok() :
                        (p->estado == PROC_LISTO ? kcol_acento() :
                        (p->estado == PROC_BLOQ ? kcol_aviso() : kcol_tenue())));

        kvga_texto_en(4,  y, is_sel ? kcol_sel() : kcol_dato(), b_pid);
        kvga_texto_en(9,  y, col, b_ppid);
        kvga_texto_en(15, y, c_est, b_st);
        kvga_texto_en(19, y, c_est, m_est_nom_tec(p->estado));
        kvga_texto_en(30, y, col, b_prio);
        kvga_texto_en(36, y, col, b_tics);
        kvga_texto_en(45, y, col, b_ctx);
        kvga_texto_en(51, y, is_sel ? kcol_sel() : kcol_tenue(), b_esp);
        kvga_texto_en(63, y, is_sel ? kcol_sel() : kcol_dato(), p->nombre);
    }

    kvga_texto_en(3, 23, kcol_acento(), "M: Multitarea | D: proc demo | T: Test CPU | G: Save ATA | TAB: Vista Fácil");
    if (aviso[0]) m_barra_inf(aviso, 1);
    else m_barra_inf("Monitor Técnico en vivo (0.5 s IRQ0) | TAB: Modo Windows | ESC/Q: Salir", 0);
    kset_cursor(3, n_procs > 0 ? (12 + sel) : 12);
}

/* ==================== BUCLE COMPARTIDO (MODO FACIL / TECNICO) ==================== */
static void monitor_bucle(int modo_tecnico_ini) {
    int modo_tec = modo_tecnico_ini; /* 0 = Facil (Windows), 1 = Tecnico (Programador) */
    int tab_facil = 0;               /* 0 = Rendimiento, 1 = Programas activos */
    int sel = 0;
    int redibujar = 1;
    uint32_t ult_ref = 0xFFFFFFFFu;
    char aviso[76] = "";

    while (1) {
        uint32_t ahora = reloj_ticks();
        if (redibujar || (ahora - ult_ref) >= 50u) {
            redibujar = 0;
            ult_ref = ahora;

            int n_procs = proc_obtener_snapshot(snap, MAX_PROCS);
            if (n_procs <= 0) sel = 0;
            else if (sel >= n_procs) sel = n_procs - 1;

            if (modo_tec) {
                dibujar_tecnico(n_procs, sel, aviso);
            } else if (tab_facil == 0) {
                dibujar_facil_rendimiento(aviso);
            } else {
                dibujar_facil_programas(n_procs, sel, aviso);
            }
            aviso[0] = '\0';
        }

        int k = teclado_poll_key();
        if (k == 0) {
            reloj_hlt();
            continue;
        }

        if (k == KEY_ESC || k == 'q' || k == 'Q') {
            break;
        } else if (k == KEY_TAB) {
            modo_tec = !modo_tec;
            m_scpy(aviso, modo_tec ? "Cambiado a Modo Técnico (información del kernel y PCB)."
                                   : "Cambiado a Vista Fácil (estilo Administrador de Tareas).", sizeof(aviso));
            redibujar = 1;
        } else if (!modo_tec && (k == '1' || k == KEY_LEFT)) {
            tab_facil = 0;
            redibujar = 1;
        } else if (!modo_tec && (k == '2' || k == KEY_RIGHT)) {
            tab_facil = 1;
            redibujar = 1;
        } else if (k == KEY_UP) {
            int n = proc_obtener_snapshot(snap, MAX_PROCS);
            if (n > 0) sel = (sel + n - 1) % n;
            redibujar = 1;
        } else if (k == KEY_DOWN) {
            int n = proc_obtener_snapshot(snap, MAX_PROCS);
            if (n > 0) sel = (sel + 1) % n;
            redibujar = 1;
        } else if (k == 't' || k == 'T') {
            uint32_t pr = ejecutar_test_cpu();
            char n_pr[12];
            m_u32_str(pr, n_pr);
            int p = 0;
            const char *m1 = "Prueba CPU lista (";
            const char *m2 = " primos calculados). Observa el pico en la gráfica.";
            for (int i = 0; m1[i] && p < 74; i++) aviso[p++] = m1[i];
            for (int i = 0; n_pr[i] && p < 74; i++) aviso[p++] = n_pr[i];
            for (int i = 0; m2[i] && p < 74; i++) aviso[p++] = m2[i];
            aviso[p] = '\0';
            redibujar = 1;
        } else if (k == 'r' || k == 'R') {
            fecha_hora_t fh;
            reloj_leer_rtc(&fh);
            m_scpy(aviso, "Métricas actualizadas al instante.", sizeof(aviso));
            redibujar = 1;
        } else if (k == 'g' || k == 'G') {
            const char *err = 0;
            if (fs_save_silencioso(&err) == 0)
                m_scpy(aviso, "¡Todos tus archivos quedaron guardados en el disco!", sizeof(aviso));
            else
                m_scpy(aviso, err ? err : "No se pudo guardar en el disco.", sizeof(aviso));
            redibujar = 1;
        } else if (k == 'm' || k == 'M') {
            multitarea_pantalla();               /* Mejora 17 */
            redibujar = 1;
        } else if (modo_tec && (k == 'd' || k == 'D')) {
            proc_cmd_demo();
            kvga_texto_en(2, 23, 0x0E, "Pulsa cualquier tecla para volver al Monitor Técnico (top)...");
            teclado_getkey();
            m_scpy(aviso, "Demo multitarea completada: revisa tarea_A/B/C en la tabla PCB.", sizeof(aviso));
            redibujar = 1;
        }
    }
}

void monitor_admin_tareas(void) {
    monitor_bucle(0);
}

void monitor_top(void) {
    monitor_bucle(1);
}
