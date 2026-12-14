#ifndef BASEDATOS_H
#define BASEDATOS_H

/* Mejora 7 (Clase 19: introducción a los SGBD)
 * Mini base de datos de ArgosOS: tablas simples guardadas en /bd.
 *   Consola:    bd crear | insertar | buscar | ver | cambiar | borrar | resumen ...
 *   Modo Fácil: Aplicaciones -> 5. Base de Datos */

void bd_cmd(const char *args);     /* comando "bd" de la consola */
void bd_pantalla(void);            /* pantalla del Modo Fácil */
int  bd_a_html(const char *archivo, char *out, int max);   /* Mejora 8: tabla -> página web */

#endif
