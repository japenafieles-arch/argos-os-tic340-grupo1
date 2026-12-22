#ifndef UI_H
#define UI_H

/* Devuelve: 0 = ir a consola avanzada, 1 = cerrar sesion (logout), 2 = reiniciar, 3 = apagar */
int ui_menu_principal(void);
void ui_explorador_archivos(void);

void ui_papelera(void);            /* Mejora 10 */
void ui_buscador(void);            /* Mejora 11 */

#endif
