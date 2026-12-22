#ifndef TUBERIA_H
#define TUBERIA_H

/* Mejora 5 (Clase 17): tubería "|" en la consola */
int  tuberia_hay(const char *linea);
void tuberia_ejecutar(const char *linea, void (*ejecutar)(const char *));
int  tuberia_capturando(void);
void tuberia_putc(char c);

#endif
