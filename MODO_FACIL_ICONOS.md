# Modo Fácil con íconos (14 dic 2026)

El menú principal del Modo Fácil ya no es una lista del 1 al 9. Ahora es una
**cuadrícula de 3 x 3 íconos** con el nombre de cada opción debajo. Se mantienen
las mismas 9 categorías y todo lo que hacía cada una.

ArgosOS sigue siendo **solo consola**: no hay modo gráfico. Los íconos se dibujan
con caracteres de bloque de la tabla de caracteres de la tarjeta VGA (█ ▀ ▄ ─ •),
en la misma pantalla de texto de 80 x 25.

![Menú con íconos](capturas/f1_menu_iconos.png)

## Cómo se usa

| Tecla | Qué hace |
|---|---|
| Flechas ← → | Ícono anterior / siguiente (al final de una fila pasa a la siguiente) |
| Flechas ↑ ↓ | Ícono de arriba / de abajo (da la vuelta: desde arriba salta abajo) |
| Tab | Siguiente ícono |
| Inicio / Fin | Primer ícono (Internet) / último (Salir) |
| Enter | Abre el ícono elegido |
| 1 a 9 | Atajo: resalta ese ícono y lo abre de inmediato (el número se ve en la esquina) |

Debajo de la cuadrícula aparece el nombre completo de la opción elegida y una
línea de ayuda, igual que antes. Si hay cambios sin guardar, el ícono **Guardar**
muestra `¡Pendiente!`; para el usuario Invitado, **Crear** y **Guardar** muestran
`Solo lectura`.

| Nº | Ícono | Nombre | Abre |
|---|---|---|---|
| 1 | Globo terráqueo | Internet | Académico, navegador, YouTube, diccionario, traductor, servidor web |
| 2 | Carpeta | Mis Archivos | Explorador de archivos |
| 3 | Hoja con + | Crear Nuevo | Crear archivo .txt o carpeta |
| 4 | Cuatro cuadros | Aplicaciones | Calculadora, agenda, Pomodoro, Administrador de Tareas, base de datos |
| 5 | Control de juego | Juegos | Snake, 2048 y Ahorcado |
| 6 | Disquete | Guardar | Guarda todo en el disco |
| 7 | Engranaje | Ajustes | Teclado, hora, tema e Internet |
| 8 | Ventana `>_` | Consola | Consola de comandos (modo avanzado) |
| 9 | Botón de encendido | Salir / Apagar | Cerrar sesión, reiniciar o apagar |

## Relación con la Clase 11 (E/S: la memoria de video VGA)

En la Clase 11 se vio que la pantalla VGA en modo texto es **E/S mapeada en
memoria (MMIO)**: la tarjeta de video lee la RAM a partir de `0xB8000`. Cada
casilla de la pantalla son 2 bytes:

```
  byte alto (atributo)          byte bajo (carácter)
  [ fondo 4 bits | letra 4 bits ] [ código de la tabla CP437 ]
```

Para dibujar un ícono basta con escribir en esa memoria el código de un
carácter de bloque (por ejemplo `0xDB` = █, `0xDF` = ▀, `0xDC` = ▄) con el color
que queramos. Con ▀ y ▄ se consigue el doble de resolución vertical: la mitad
de arriba lleva el color de la letra y la de abajo el color de fondo.

El kernel ya tenía `kvga_texto_en()`, pero esa función convierte las tildes de
UTF-8 (á, é, ñ...) y por eso los bytes `0xC2` y `0xC3` no se podían usar como
caracteres. Se agregó una función pequeña que escribe un carácter **tal cual**:

`src/kernel.c`
```c
/* Modo Fácil con íconos: escribe UN carácter de la tabla VGA (CP437) tal
 * cual, sin pasar por la conversión UTF-8. Así se pueden usar los bloques
 * █ ▀ ▄ ▌ ▐ (0xDB, 0xDF, 0xDC, 0xDD, 0xDE) para dibujar los íconos. */
void kvga_poner(int x, int y, uint8_t color, uint8_t glifo) {
    if (x < 0 || x >= COLS || y < 0 || y >= ROWS) return;
    vga[y * COLS + x] = (uint16_t)((color << 8) | glifo);
}
```

## Cómo se describe un ícono

Cada ícono son 4 filas de texto. Se escriben tres "capas" del mismo tamaño:
la forma (`g`), el color de la letra (`fg`) y el color de fondo (`bg`).
Así se puede dibujar un ícono nuevo sin tocar el código que lo pinta.

`src/ui.c`
```c
#define ICO_ALTO   4
#define MOS_ANCHO  24      /* columnas por mosaico                */
#define MOS_ALTO   6       /* filas por mosaico                   */
#define MOS_X0     4       /* columna del primer mosaico          */
#define MOS_Y0     3       /* fila del primer mosaico             */

typedef struct {
    const char *g[ICO_ALTO];
    const char *fg[ICO_ALTO];
    const char *bg[ICO_ALTO];
} icono_t;
```

Ejemplo: el disquete de **Guardar** (cuerpo azul `1`, ventanita gris `7`/`8`
y etiqueta blanca `F`):

```c
    /* 6. Guardar: un disquete azul con su etiqueta blanca */
    {{ "  ####  _",
       "         ",
       " ####### ",
       " ####### " },
     { "  7787  1",
       "         ",
       " FFFFFFF ",
       " FFFFFFF " },
     { "11111111 ",
       "111111111",
       "111111111",
       "111111111" }},
```

La letra de la forma se traduce al código de la tabla VGA:

```c
/* Traduce la letra de la "forma" al carácter de la tabla VGA (CP437) */
static uint8_t icono_glifo(char c) {
    switch (c) {
        case '#': return 0xDB;   /* █ */
        case '^': return 0xDF;   /* ▀ */
        case '_': return 0xDC;   /* ▄ */
        case '[': return 0xDD;   /* ▌ */
        case ']': return 0xDE;   /* ▐ */
        case '-': return 0xC4;   /* ─ */
        case 'o': return 0x07;   /* • */
        case '*': return 0xFE;   /* ■ */
        case 'u': return '_';    /* guion bajo (el '_' ya es ▄) */
        default:  return (uint8_t)c;
    }
}
```

## Cómo se pinta (y cómo se adapta a los 3 temas)

`dibujar_icono()` recorre las 4 filas y escribe cada casilla con
`kvga_poner()`. Además corrige los colores para que el dibujo se vea en los
tres temas de Ajustes:

- **Argos Azul** (fondo negro, selección celeste): colores normales.
- **Lectura Claro** (fondo gris): si un color es igual al fondo (gris sobre
  gris) se cambia por negro o blanco para que no desaparezca.
- **Retro Verde**: todo se pasa a dos tonos de verde (los colores oscuros a
  verde oscuro y los claros a verde brillante), así el globo sigue teniendo
  continentes.

Solo se usan fondos del 0 al 7: en modo texto el bit 7 del atributo hace
parpadear la casilla en lugar de dar un fondo claro.

```c
/* Dibuja el ícono "ic" con su esquina superior izquierda en (x, y).
 * fondo = color de fondo del mosaico (0-7). Si un color del ícono es igual
 * al fondo (por ejemplo, gris sobre el tema claro), se cambia por negro o
 * blanco para que el dibujo no desaparezca. En el tema Retro Verde todo se
 * dibuja en tonos verdes. */
static void dibujar_icono(const icono_t *ic, int x, int y, uint8_t fondo) {
    int verde = (kernel_get_tema() == 2);
    for (int f = 0; f < ICO_ALTO; f++) {
        for (int c = 0; ic->g[f][c]; c++) {
            int fg = hex_val(ic->fg[f][c]);
            int bg = hex_val(ic->bg[f][c]);
            if (fg < 0) fg = 0x0F;
            if (bg < 0 || bg > 7) bg = fondo;     /* sin fondo propio */

            if (verde) {
                /* Colores oscuros (azul, café, rojo oscuro...) -> verde oscuro;
                 * colores claros -> verde brillante. Así el globo conserva
                 * sus continentes aunque todo sea verde. */
                int oscuro = (fg == 0 || fg == 1 || fg == 4 || fg == 6 ||
                              fg == 8 || fg == 9);
                fg = oscuro ? 0x02 : 0x0A;
                if (bg != fondo) bg = (fondo == 0) ? 0x02 : 0x00;
                if (fg == bg) fg = 0x0A;
            } else {
                if (bg == fondo && bg != 0 && ic->bg[f][c] != ' ')
                    bg = 0;                       /* p. ej. disquete azul sobre selección azul */
                if ((fg & 7) == bg && fg != 0x0F)
                    fg = (bg == 0 || bg == 1 || bg == 4 || bg == 5) ? 0x0F : 0x00;
            }
            char ch = ic->g[f][c];
            uint8_t glifo = icono_glifo(ch);
            kvga_poner(x + c, y + f, (uint8_t)((bg << 4) | (fg & 0x0F)), glifo);
        }
    }
}
```

Cada opción del menú es un "mosaico" de 24 columnas x 6 filas: número del
atajo, ícono centrado y nombre. El mosaico elegido se pinta con el color de
selección del tema.

```c
/* Dibuja el mosaico i (0-8): fondo, número, ícono centrado y nombre */
static void dibujar_mosaico(int i, int sel, const char *nombre, const char *estado) {
    int col = i % 3, fila = i / 3;
    int x = MOS_X0 + col * MOS_ANCHO;
    int y = MOS_Y0 + fila * MOS_ALTO;
    uint8_t attr = (i == sel) ? kcol_sel() : kcol_fondo();
    uint8_t fondo = (uint8_t)((attr >> 4) & 0x07);

    /* Fondo del mosaico (el elegido se pinta con el color de selección) */
    char vacio[MOS_ANCHO - 1];
    for (int c = 0; c < MOS_ANCHO - 2; c++) vacio[c] = ' ';
    vacio[MOS_ANCHO - 2] = '\0';
    for (int f = 0; f < MOS_ALTO; f++) kvga_texto_en(x, y + f, attr, vacio);

    /* Número del atajo en la esquina */
    char num[2] = { (char)('1' + i), '\0' };
    kvga_texto_en(x + 1, y, (i == sel) ? attr : kcol_tenue(), num);

    /* Ícono centrado en el mosaico */
    const icono_t *ic = &iconos_menu[i];
    int ancho_ic = u_slen(ic->g[0]);
    dibujar_icono(ic, x + (MOS_ANCHO - 2 - ancho_ic) / 2, y + 1, fondo);

    /* Nombre (y estado, si hay) centrado debajo del ícono */
    char linea[MOS_ANCHO];
    int n = 0;
    for (int k = 0; nombre[k] && n < MOS_ANCHO - 3; k++) linea[n++] = nombre[k];
    linea[n] = '\0';
    int visibles = 0;   /* las letras con tilde ocupan 2 bytes y 1 casilla */
    for (int k = 0; linea[k]; k++) if (((uint8_t)linea[k] & 0xC0) != 0x80) visibles++;
    uint8_t col_nom = (i == sel) ? attr : (uint8_t)((attr & 0xF0) | (kcol_dato() & 0x0F));
    if (estado && estado[0]) {
        /* Con estado, el nombre va en la fila 5 y el estado en la esquina */
        kvga_texto_en(x + MOS_ANCHO - 3 - u_slen(estado), y,
                      (i == sel) ? attr : kcol_aviso(), estado);
    }
    kvga_texto_en(x + (MOS_ANCHO - 2 - visibles) / 2, y + 5, col_nom, linea);
}
```

## La cuadrícula y la navegación con flechas

En `ui_menu_principal()` la lista de 9 renglones se cambió por 9 mosaicos.
La posición de cada uno sale de su número: `columna = i % 3` y
`fila = i / 3`. Por eso moverse a la derecha es `+1`, bajar es `+3` y el
`% 9` hace que la selección dé la vuelta.

```c
        /* Filas 3..20: la cuadrícula de 3 x 3 íconos */
        for (int i = 0; i < 9; i++) {
            const char *estado = 0;
            if (i == 5 && fs_hay_cambios()) estado = "¡Pendiente!";
            else if ((i == 2 || i == 5) && fs_get_rol() == ROL_INVITADO) estado = "Solo lectura";
            dibujar_mosaico(i, sel, nombres[i], estado);
        }
```

```c
        /* Si se pulsó un número, primero se muestra el ícono elegido
         * resaltado y luego se abre (en la vuelta anterior del ciclo). */
        int k;
        if (abrir_directo) { abrir_directo = 0; k = KEY_ENTER; }
        else k = teclado_getkey();
        if (k == KEY_RIGHT || k == KEY_TAB) sel = (sel + 1) % 9;
        else if (k == KEY_LEFT)  sel = (sel + 8) % 9;
        else if (k == KEY_DOWN)  sel = (sel + 3) % 9;
        else if (k == KEY_UP)    sel = (sel + 6) % 9;
        else if (k == KEY_HOME)  sel = 0;
        else if (k == KEY_END)   sel = 8;
        else if (k >= '1' && k <= '9') { sel = k - '1'; abrir_directo = 1; continue; }
```

Al pulsar un número, el menú primero se redibuja con ese ícono resaltado y
recién en la siguiente vuelta del ciclo lo abre (`abrir_directo`). Así el
usuario ve qué eligió aunque se abra una ventana encima.

## Capturas

| | |
|---|---|
| ![Navegación con flechas](capturas/f2_flechas_juegos.png) | ![Guardar pendiente](capturas/f3_guardar_pendiente.png) |
| Flechas: Juegos elegido | Carpeta recién creada: Guardar muestra ¡Pendiente! |
| ![Tema claro](capturas/f4_tema_claro.png) | ![Tema retro](capturas/f5_tema_retro.png) |
| Tema Lectura Claro | Tema Retro Verde |

## Archivos cambiados

| Archivo | Cambio |
|---|---|
| `src/kernel.c` | Nueva función `kvga_poner()` (un carácter de la tabla VGA sin conversión UTF-8) |
| `src/ui.c` | Íconos (`icono_t`, `iconos_menu`), `dibujar_icono()`, `dibujar_mosaico()` y `ui_menu_principal()` con cuadrícula y flechas |

## Cómo se probó

En QEMU con la ISO generada por `make`: flechas en las 4 direcciones (incluida
la vuelta de arriba a abajo), Tab, Inicio/Fin, atajos 1-9, Enter en cada
categoría (Internet, Crear, Aplicaciones, Ajustes, Consola y vuelta con
`menu`, Salir), aviso `¡Pendiente!` tras crear una carpeta y desaparición al
guardar, y los tres temas visuales. Compila sin avisos (`-Wall -Wextra`).
