/*
 * Mejora 13: Tutorial de bienvenida (para quien nunca usó una consola).
 *
 * La primera vez que una persona entra con su usuario, antes del menú
 * aparece un recorrido corto de 9 pasos. Dos pasos son de práctica: hay
 * que mover la selección con las flechas y pulsar Esc, para aprender
 * haciendo. Se puede saltar con Esc en cualquier momento y volver a verlo
 * desde Ajustes -> 7 o con el comando "tutorial".
 *
 * ¿Cómo sabe ArgosOS que ya lo viste? En el superbloque del disco (LBA 1)
 * hay un byte con un bit por usuario (8 usuarios = 8 bits):
 *     bit 0 = admin, bit 1 = usuario, bit 2 = invitado, ...
 * Al terminar el tutorial se enciende tu bit y se escribe el superbloque.
 * Es una "máscara de bits", la misma idea que los permisos rwx.
 */
#include <stdint.h>
#include "tutorial.h"
#include "fs.h"
#include "teclado.h"

#define COLS 80

extern void kvga_texto_en(int x, int y, uint8_t color, const char *s);
extern void kvga_put_cell(int x, int y, uint8_t ch, uint8_t color);
extern void kvga_dibujar_caja(int x0, int y0, int ancho, int alto, uint8_t fondo, uint8_t borde);
extern void kvga_barra_titulo(const char *t);
extern void kvga_limpiar_area(int y_ini, int y_fin, uint8_t color);
extern void kset_cursor(int x, int y);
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

#define N_PASOS 9

/* Cada paso: título y hasta 7 líneas de texto */
typedef struct {
    const char *titulo;
    const char *lineas[7];
} paso_t;

static const paso_t pasos[N_PASOS] = {
    { "¡Bienvenido a ArgosOS!",
      { "ArgosOS es un sistema operativo liviano que se usa con el TECLADO.",
        "No necesitas mouse ni saber programar.",
        "",
        "En un minuto te enseño lo básico. Son 9 pasos cortos.",
        "",
        "Pulsa ENTER (la tecla grande de la derecha) para seguir.",
        "Si ya sabes usarlo, pulsa ESC para saltar el tutorial." } },
    { "Paso de práctica: las FLECHAS",
      { "Con las flechas del teclado mueves la selección (el recuadro",
        "de color). Así eliges en todos los menús de ArgosOS.",
        "",
        "Prueba ahora: pulsa la flecha DERECHA hasta llegar a la estrella.",
        0, 0, 0 } },
    { "Paso de práctica: ENTER y ESC",
      { "ENTER abre lo que está seleccionado.",
        "ESC sirve para volver atrás o cerrar una pantalla.",
        "",
        "Si alguna vez te pierdes, pulsa ESC varias veces y volverás",
        "al menú principal.",
        "",
        "Prueba ahora: pulsa la tecla ESC (arriba a la izquierda)." } },
    { "El menú principal",
      { "Después de este tutorial verás 12 íconos. Cada uno tiene su tecla:",
        "",
        "  1 Internet     2 Mis Archivos   3 Crear Nuevo   B Buscar",
        "  4 Aplicaciones 5 Juegos         D Descargas     P Papelera",
        "  6 Guardar      7 Ajustes        8 Consola       9 Salir",
        "",
        "Puedes moverte con las flechas y Enter, o pulsar su tecla." } },
    { "Escribir y GUARDAR",
      { "Con 3 Crear Nuevo haces un documento o una carpeta.",
        "¿Te equivocaste al escribir? Ctrl+Z lo deshace.",
        "Lo que escribes queda en la memoria. Para que no se pierda al",
        "apagar, entra a 6 Guardar. Si el ícono Guardar dice",
        "\"¡Pendiente!\", tienes cambios sin guardar.",
        "",
        "(ArgosOS también guarda solo cada cierto tiempo.)" } },
    { "Si borras algo por error: PAPELERA",
      { "Lo que borras no desaparece: va a la P Papelera.",
        "Desde ahí lo devuelves a su carpeta con Enter.",
        "",
        "¿No recuerdas dónde guardaste un archivo?",
        "Usa B Buscar: escribe una parte del nombre o una palabra",
        "que esté dentro del archivo.",
        0 } },
    { "Internet y DESCARGAS",
      { "En 1 Internet puedes buscar artículos, leer páginas y ver YouTube.",
        "",
        "Cuando una página o un PDF te sirva, pulsa la tecla A:",
        "se descargará SOLA mientras sigues haciendo otras cosas.",
        "Arriba aparecerá un aviso verde cuando termine, y lo",
        "encontrarás en la carpeta Descargas (ícono D).",
        0 } },
    { "Para programadores: la CONSOLA",
      { "8 Consola abre la terminal de comandos.",
        "",
        "  ayuda      muestra todos los comandos",
        "  menu       vuelve a este menú de íconos",
        "",
        "No hace falta usarla: todo lo importante está en los íconos.",
        0 } },
    { "¡Listo!",
      { "Ya sabes lo necesario para usar ArgosOS.",
        "",
        "Puedes volver a ver este tutorial cuando quieras:",
        "  7 Ajustes -> 7. Ver el tutorial de bienvenida",
        "  o escribe 'tutorial' en la consola.",
        "",
        "Pulsa ENTER para ir al menú principal." } },
};

static int t_vis(const char *s) {
    int n = 0;
    for (int i = 0; s && s[i]; i++) if (((uint8_t)s[i] & 0xC0) != 0x80) n++;
    return n;
}

/* Puntos de avance: ● para los pasos hechos, ○ para los que faltan */
static void dibujar_avance(int paso) {
    int x = (COLS - (N_PASOS * 2 - 1)) / 2;
    for (int i = 0; i < N_PASOS; i++)
        kvga_put_cell(x + i * 2, 20, i <= paso ? 0x07 : 0xF9, i <= paso ? kcol_ok() : kcol_tenue());
}

static void dibujar_paso(int paso, const char *nombre, const char *aviso, uint8_t col_aviso) {
    kvga_barra_titulo("ARGOS - TUTORIAL DE BIENVENIDA");
    kvga_limpiar_area(1, 23, kcol_fondo());
    const paso_t *p = &pasos[paso];

    kvga_dibujar_caja(4, 2, 72, 17, kcol_caja(), kcol_borde());
    char num[24] = "Paso ";
    int q = 5;
    num[q++] = (char)('1' + paso);
    const char *de = " de 9";
    for (int i = 0; de[i]; i++) num[q++] = de[i];
    num[q] = '\0';
    kvga_texto_en(63, 3, kcol_caja_ten(), num);

    /* Título (en el primer paso, con el nombre de la persona) */
    if (paso == 0 && nombre && nombre[0]) {
        const char *hola = "¡Hola, ";
        int lt = t_vis(hola) + t_vis(nombre) + 1;
        int x = (COLS - lt) / 2;
        kvga_texto_en(x, 4, kcol_caja_tit(), hola);
        kvga_texto_en(x + t_vis(hola), 4, kcol_caja_tit(), nombre);
        kvga_texto_en(x + t_vis(hola) + t_vis(nombre), 4, kcol_caja_tit(), "!");
        kvga_texto_en((COLS - t_vis(p->titulo)) / 2, 5, kcol_caja_tit(), p->titulo);
    } else {
        kvga_texto_en((COLS - t_vis(p->titulo)) / 2, 4, kcol_caja_tit(), p->titulo);
    }
    for (int i = 0; i < 7; i++)
        if (p->lineas[i]) kvga_texto_en(7, 7 + i, kcol_caja(), p->lineas[i]);

    dibujar_avance(paso);
    if (aviso && aviso[0]) kvga_texto_en((COLS - t_vis(aviso)) / 2, 17, col_aviso, aviso);
}

static void barra(const char *t) {
    char v[81];
    for (int i = 0; i < COLS; i++) v[i] = ' ';
    v[COLS] = '\0';
    kvga_texto_en(0, 24, kcol_barra(), v);
    kvga_texto_en(1, 24, kcol_barra(), t);
}

/* Práctica de flechas: 5 casillas, hay que llegar a la estrella.
 * Devuelve 1 = lo logró, 0 = saltar tutorial (Esc). */
static int practica_flechas(const char *nombre) {
    int pos = 0, meta = 4;
    const char *aviso = "";
    uint8_t col = kcol_tenue();
    while (1) {
        dibujar_paso(1, nombre, aviso, col);
        for (int i = 0; i <= meta; i++) {
            int x = 14 + i * 11;
            uint8_t c = (i == pos) ? kcol_sel() : kcol_caja_ten();
            kvga_texto_en(x, 13, c, "        ");
            kvga_texto_en(x, 14, c, "        ");
            kvga_texto_en(x, 15, c, "        ");
            if (i == meta) kvga_put_cell(x + 3, 14, 0x0F, (uint8_t)((c & 0xF0) | 0x0E));   /* ☼ estrella */
            else { char n[2] = { (char)('1' + i), '\0' }; kvga_texto_en(x + 3, 14, c, n); }
        }
        barra(pos == meta ? "¡Llegaste! Pulsa ENTER para seguir | ESC: saltar el tutorial"
                          : "Flecha DERECHA / IZQUIERDA: mover | ESC: saltar el tutorial");
        kset_cursor(14 + pos * 11 + 3, 14);
        int k = teclado_getkey();
        if (k == KEY_ESC) return 0;
        if (k == KEY_RIGHT && pos < meta) pos++;
        else if (k == KEY_LEFT && pos > 0) pos--;
        else if (k == KEY_ENTER && pos == meta) return 1;
        else if (k == KEY_ENTER || k == KEY_DOWN || k == KEY_UP) { aviso = "Usa la flecha DERECHA (->) para avanzar."; col = kcol_aviso(); continue; }
        if (pos == meta) { aviso = "¡Muy bien! Así se elige en ArgosOS."; col = kcol_ok(); }
        else { aviso = ""; }
    }
}

/* Práctica de Esc: hay que pulsar Esc (aquí Esc NO salta el tutorial).
 * Devuelve 1 cuando lo logra. */
static void practica_esc(const char *nombre) {
    const char *aviso = "";
    uint8_t col = kcol_tenue();
    int logrado = 0;
    while (1) {
        dibujar_paso(2, nombre, aviso, col);
        barra(logrado ? "Pulsa ENTER para seguir"
                      : "Pulsa ESC para practicar (aquí no se sale del tutorial)");
        kset_cursor(0, 24);
        int k = teclado_getkey();
        if (!logrado && k == KEY_ESC) { logrado = 1; aviso = "¡Perfecto! Con ESC siempre puedes volver atrás."; col = kcol_ok(); }
        else if (logrado && k == KEY_ENTER) return;
        else if (!logrado) { aviso = "Esa no es. La tecla ESC está arriba a la izquierda."; col = kcol_aviso(); }
    }
}

void tutorial_mostrar(const char *nombre) {
    int paso = 0;
    while (paso < N_PASOS) {
        if (paso == 1) {
            if (!practica_flechas(nombre)) break;
            paso++;
            continue;
        }
        if (paso == 2) { practica_esc(nombre); paso++; continue; }

        dibujar_paso(paso, nombre, "", 0);
        barra(paso == N_PASOS - 1 ? "ENTER: ir al menú principal | Flecha IZQUIERDA: paso anterior"
                                  : "ENTER o flecha DERECHA: seguir | IZQUIERDA: atrás | ESC: saltar tutorial");
        kset_cursor(0, 24);
        int k = teclado_getkey();
        if (k == KEY_ESC && paso < N_PASOS - 1) break;
        if (k == KEY_ENTER || k == KEY_RIGHT || k == ' ') paso++;
        else if (k == KEY_LEFT && paso > 0) paso = (paso == 3) ? 0 : paso - 1;   /* las prácticas no se repiten */
    }
}

/* Lo llama el kernel después de iniciar sesión */
void tutorial_si_primera_vez(int usuario_idx, const char *nombre) {
    if (fs_tutorial_visto(usuario_idx)) return;
    tutorial_mostrar(nombre);
    fs_marcar_tutorial_visto(usuario_idx);
}
