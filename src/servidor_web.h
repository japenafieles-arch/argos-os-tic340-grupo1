#ifndef SERVIDOR_WEB_H
#define SERVIDOR_WEB_H
#include <stdint.h>

/* Módulo 11: servidor web de ArgosOS
 * Escucha en el puerto 80 de ArgosOS y entrega los archivos de TIC340FS
 * (.html, .css, .js...) al navegador de Windows. VirtualBox reenvía el
 * puerto 47880 de Windows al puerto 80 de ArgosOS. */
#define SERVIDOR_WEB_PUERTO        80      /* puerto dentro de ArgosOS */
#define SERVIDOR_WEB_PUERTO_PC     47880   /* puerto en Windows (reenvío de VirtualBox) */

void servidor_web_rx(uint32_t src_ip, const uint8_t *seg, int len);  /* lo llama net.c */
void servidor_web_abrir_desde_menu(void);   /* Modo Fácil: Internet -> 7 */
void servidor_web_cmd(const char *args);     /* consola: servidor [fondo|estado|detener|ejemplo] */
int  servidor_web_activo(void);              /* Mejora 8: 1 = encendido (en segundo plano o no) */

#endif
