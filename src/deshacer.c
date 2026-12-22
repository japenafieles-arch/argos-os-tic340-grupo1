/*
 * Mejora 15: deshacer y rehacer en el editor (Ctrl+Z / Ctrl+Y)
 *
 * Es una PILA, la misma idea de push y pop de ensamblador (Clase 5): el
 * último cambio que entra es el primero que se deshace.
 *
 *      escribir "Hola"     push  ->  | cambio 3 |  <- cima (n_des)
 *      borrar una línea    push      | cambio 2 |
 *      Ctrl+Z              pop       | cambio 1 |
 *
 * No se guarda una copia del texto en cada paso (serían 32 KB por tecla).
 * Todo cambio, sea cual sea, se puede describir igual:
 *
 *      "en la posición POS se quitaron estos bytes y se pusieron estos otros"
 *
 *  - Deshacer: quitar los puestos y volver a poner los quitados.
 *  - Rehacer:  quitar otra vez los quitados y poner los puestos.
 *
 * Los bytes quitados y puestos van seguidos en 'almacen'. Lo que se deshace
 * no se borra: queda encima de la cima para poder rehacerlo. Si después de
 * deshacer se escribe algo nuevo, esa parte ya no sirve y se descarta.
 */
#include <stdint.h>
#include "deshacer.h"

#define MAX_CAMBIOS 1024
#define TAM_ALMACEN 131072     /* 128 KB: alcanza para cambiar un archivo entero (32 + 32 KB) */

typedef struct {
    int pos;       /* dónde fue el cambio */
    int quitados;  /* bytes que había */
    int puestos;   /* bytes nuevos */
    int ini;       /* dónde empiezan en el almacén (primero quitados, luego puestos) */
    int tipo;
} cambio_t;

static cambio_t cambios[MAX_CAMBIOS];
static char     almacen[TAM_ALMACEN];
static int      n_des = 0;     /* cima: cambios[0 .. n_des-1] se pueden deshacer */
static int      n_total = 0;   /* cambios[n_des .. n_total-1] se pueden rehacer */

void des_iniciar(void) { n_des = 0; n_total = 0; }
int  des_pasos(void)   { return n_des; }

/* Primer byte libre del almacén, justo después del cambio 'k-1' */
static int fin_almacen(int k) {
    return k == 0 ? 0 : cambios[k - 1].ini + cambios[k - 1].quitados + cambios[k - 1].puestos;
}

/* Quita y pone bytes en el texto, moviendo lo que está a la derecha */
static void aplicar(char *buf, int *len, int pos, int quitar, const char *txt, int n) {
    int dif = n - quitar;
    if (dif < 0) for (int i = pos + quitar; i <= *len; i++) buf[i + dif] = buf[i];
    if (dif > 0) for (int i = *len; i >= pos + quitar; i--) buf[i + dif] = buf[i];
    for (int i = 0; i < n; i++) buf[pos + i] = txt[i];
    *len += dif;
    buf[*len] = '\0';
}

/* Olvida los cambios más viejos hasta que quepan 'bytes' más. Se libera de
 * una vez un cuarto del almacén para no tener que hacerlo en cada tecla. */
static void hacer_sitio(int bytes) {
    int usado = fin_almacen(n_des);
    if (n_des < MAX_CAMBIOS && usado + bytes <= TAM_ALMACEN) return;
    int meta = TAM_ALMACEN - bytes;
    if (meta > TAM_ALMACEN * 3 / 4) meta = TAM_ALMACEN * 3 / 4;
    int k = 0;
    while (k < n_des && (n_des - k > MAX_CAMBIOS * 3 / 4 || usado - cambios[k].ini > meta)) k++;
    int corte = (k < n_des) ? cambios[k].ini : usado;
    for (int i = corte; i < usado; i++) almacen[i - corte] = almacen[i];
    for (int i = k; i < n_des; i++) { cambios[i - k] = cambios[i]; cambios[i - k].ini -= corte; }
    n_des -= k;
    n_total = n_des;
}

static int es_espacio(char c) { return c == ' ' || c == '\n'; }

/* ¿El cambio nuevo continúa al anterior? Así "Hola" se deshace como una
 * palabra y no letra por letra. Devuelve 1 si lo juntó. */
static int juntar(const char *buf, int pos, int quitar, const char *txt, int n, int tipo) {
    if (n_des == 0 || tipo == DES_OTRO) return 0;
    cambio_t *c = &cambios[n_des - 1];
    int fin = c->ini + c->quitados + c->puestos;
    if (c->tipo != tipo || fin + 1 > TAM_ALMACEN) return 0;

    if (tipo == DES_ESCRIBIR && n == 1 && quitar == 0 && c->puestos > 0 && pos == c->pos + c->puestos) {
        if (es_espacio(almacen[fin - 1]) && !es_espacio(txt[0])) return 0;   /* empieza otra palabra */
        almacen[fin] = txt[0];
        c->puestos++;
        return 1;
    }
    if (tipo == DES_BORRAR && n == 0 && quitar == 1 && c->puestos == 0) {
        if (pos + 1 == c->pos) {                       /* Retroceso: el byte va al principio */
            if (es_espacio(buf[pos]) && !es_espacio(almacen[c->ini])) return 0;
            for (int i = fin; i > c->ini; i--) almacen[i] = almacen[i - 1];
            almacen[c->ini] = buf[pos];
            c->pos = pos;
            c->quitados++;
            return 1;
        }
        if (pos == c->pos) {                           /* Supr: el byte va al final */
            if (es_espacio(buf[pos]) && !es_espacio(almacen[fin - 1])) return 0;
            almacen[fin] = buf[pos];
            c->quitados++;
            return 1;
        }
    }
    return 0;
}

int des_cambiar(char *buf, int *len, int max, int pos, int quitar,
                const char *txt, int n, int tipo) {
    if (*len - quitar + n > max) return -1;
    if (quitar == 0 && n == 0) return 0;
    n_total = n_des;                                   /* lo que se podía rehacer ya no sirve */
    if (!juntar(buf, pos, quitar, txt, n, tipo)) {
        hacer_sitio(quitar + n);
        cambio_t *c = &cambios[n_des];                 /* push */
        c->pos = pos;
        c->quitados = quitar;
        c->puestos = n;
        c->ini = fin_almacen(n_des);
        c->tipo = tipo;
        for (int i = 0; i < quitar; i++) almacen[c->ini + i] = buf[pos + i];
        for (int i = 0; i < n; i++) almacen[c->ini + quitar + i] = txt[i];
        n_des++;
        n_total = n_des;
    }
    aplicar(buf, len, pos, quitar, txt, n);
    return 0;
}

int des_deshacer(char *buf, int *len, int *cur) {
    if (n_des == 0) return 0;
    cambio_t *c = &cambios[--n_des];                   /* pop (queda encima, para rehacer) */
    aplicar(buf, len, c->pos, c->puestos, almacen + c->ini, c->quitados);
    *cur = c->pos + c->quitados;
    return 1;
}

int des_rehacer(char *buf, int *len, int *cur) {
    if (n_des == n_total) return 0;
    cambio_t *c = &cambios[n_des++];
    aplicar(buf, len, c->pos, c->quitados, almacen + c->ini + c->quitados, c->puestos);
    *cur = c->pos + c->puestos;
    return 1;
}
