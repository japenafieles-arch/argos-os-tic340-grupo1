#ifndef NAVEGADOR_H
#define NAVEGADOR_H

/* Modulo 10: navegador web de texto y lector de PDF */
void navegador_abrir_desde_menu(void);
void navegador_cmd(const char *args);
int  navegador_leer_id(const char *id, int pdf);
/* Mejora 9: piezas que usa la cola de descargas */
void navegador_copiar_vga(char *dst, int max, const char *src, int len);
void navegador_a_url(const char *in, char *out, int max);

#endif
