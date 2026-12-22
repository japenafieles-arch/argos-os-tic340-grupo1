#ifndef DESHACER_H
#define DESHACER_H

/* Mejora 15: historial de cambios del editor (Ctrl+Z / Ctrl+Y) */
#define DES_OTRO     0   /* pegar, cortar, reemplazar...: un paso por operación */
#define DES_ESCRIBIR 1   /* letras seguidas: se juntan por palabras */
#define DES_BORRAR   2   /* Retroceso o Supr seguidos: se juntan por palabras */

void des_iniciar(void);
/* En la posición 'pos' quita 'quitar' bytes y pone 'n' bytes de 'txt'.
 * Todos los cambios del editor pasan por aquí. 0 = hecho, -1 = no cabe. */
int  des_cambiar(char *buf, int *len, int max, int pos, int quitar,
                 const char *txt, int n, int tipo);
int  des_deshacer(char *buf, int *len, int *cur);   /* 1 = deshizo, 0 = no hay más */
int  des_rehacer(char *buf, int *len, int *cur);
int  des_pasos(void);                               /* cuántos Ctrl+Z quedan */

#endif
