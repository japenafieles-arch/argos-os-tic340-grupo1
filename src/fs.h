#ifndef FS_H
#define FS_H
#include <stdint.h>

/* Mejora 14 (Clase 12): 512 archivos y carpetas (antes 128). Los primeros
 * NODOS_BASE siguen en el mismo lugar del disco; los demás van en una zona
 * nueva, después de los bloques. Así los discos viejos se leen igual. */
#define MAX_NODOS   512
#define NODOS_BASE  128
#define NODOS_EXTRA (MAX_NODOS - NODOS_BASE)
#define FS_TXT2(x)  #x
#define FS_TXT(x)   FS_TXT2(x)
#define MAX_NODOS_TXT FS_TXT(MAX_NODOS)      /* "512", para armar mensajes */
#define MAX_NOMBRE 33
#define MAX_DATOS 4096   /* parte del archivo que vive dentro del nodo (igual que en v2) */

/* Mejora 6 (Clase 12): archivos grandes con bloques encadenados (tipo FAT).
 * Los primeros 4095 bytes de un archivo siguen dentro de su nodo; lo que
 * pasa de ahí va a bloques de 512 bytes (1 bloque = 1 sector del disco)
 * enlazados con una tabla FAT: FAT[5] = 8, FAT[8] = 9, FAT[9] = FIN. */
#define FS_BLOQUE       512                       /* bytes por bloque */
#define FS_NUM_BLOQUES  1024                      /* 1024 x 512 B = 512 KB extra */
#define FS_EN_NODO      (MAX_DATOS - 1)           /* 4095 bytes caben en el nodo */
#define MAX_ARCHIVO     32768                     /* tamaño máximo: 32 KB por archivo */

#define NODO_LIBRE 0
#define NODO_ARCH  1
#define NODO_DIR   2

#define PERM_R 0400
#define PERM_W 0200
#define PERM_X 0100

#define ROL_ADMIN    0
#define ROL_USUARIO  1
#define ROL_INVITADO 2

typedef struct {
    uint8_t tipo;
    int16_t padre;
    uint32_t tam;
    uint16_t permisos;
    char nombre[MAX_NOMBRE];
    char datos[MAX_DATOS];
} nodo_t;

typedef struct {
    int16_t  id;
    uint8_t  tipo;
    uint16_t permisos;
    uint32_t tam;
    char     nombre[MAX_NOMBRE];
} fs_item_t;

typedef struct {
    int16_t id;
    int16_t padre;
    uint8_t tipo;
    uint8_t por_contenido;
    char    nombre[MAX_NOMBRE];
    char    ruta[72];
} fs_find_hit_t;

int fs_init(void);
void fs_set_rol(int rol);
void fs_reset_dir(void);
int fs_mkdir(const char *nombre);
int fs_touch(const char *nombre);
int fs_write(const char *nombre, const char *contenido);
int fs_cat(const char *nombre);
int fs_edit(const char *nombre);
int fs_chmod(const char *modo_str, const char *nombre);
int fs_cp(const char *origen, const char *destino);
int fs_mv(const char *origen, const char *destino);
void fs_find(const char *patron);
int fs_stat(const char *nombre);
void fs_df(void);
void fs_ls(const char *ruta);
void fs_tree(int16_t padre, int nivel);
int fs_cd(const char *nombre);
int fs_rma(const char *nombre);
int fs_rme(const char *nombre);
int fs_save(void);
int fs_copiar_a_clip(const char *nombre);
int fs_guardar_silencioso(const char *nombre, const char *contenido, const char **err_out);
void fs_pwd(void);

int fs_hay_cambios(void);
int fs_estado_disco(void);
int fs_fue_migrado_v1(void);
int fs_nodos_reparados_al_cargar(void);   /* Depuración: nodos corregidos al arrancar */
void fs_contar_nodos(int *usados, int *archivos, int *dirs, uint32_t *bytes);
int fs_listar_candidatos(const char *prefijo, int solo_dirs, int solo_archs, const char *out[], int max_out);

/* Helpers para Modo Facil (Explorador Visual y Buscador) */
int fs_get_rol(void);
int fs_en_raiz(void);
int fs_ir_a_dir(int16_t dir_id);
int fs_listar_dir_actual(fs_item_t *out, int max_out);
int fs_leer_archivo_buf(const char *nombre, char *out, int max_len);
int fs_mkdir_silencioso(const char *nombre, const char **err_out);
int fs_renombrar_silencioso(const char *origen, const char *nuevo_nombre, const char **err_out);
int fs_copiar_silencioso(const char *origen, const char *destino, const char **err_out);
int fs_mover_silencioso(const char *origen, const char *destino, const char **err_out);
int fs_eliminar_silencioso(const char *nombre, const char **err_out);   /* 1 = a la Papelera, 2 = para siempre */
int fs_save_silencioso(const char **err_out);
int fs_guardado_emergencia(const char **err_out);   /* Depuración: al caer el sistema */
int fs_buscar_resultados(const char *patron, fs_find_hit_t *out, int max_out);
void fs_ruta_actual_str(char *out, int max_len);
int  fs_leer_raiz_archivo(const char *nombre, char *out, int max_len);
int  fs_guardar_raiz_archivo(const char *nombre, const char *contenido, const char **err_out);

/* Preferencias persistentes en el superbloque del disco ATA */
int  fs_tiene_prefs_guardadas(void);
void fs_obtener_prefs(uint8_t *kbd, int8_t *tz, uint8_t *tema);
int  fs_guardar_prefs(uint8_t kbd, int8_t tz, uint8_t tema);

/* Mejora 13: tutorial de bienvenida (un bit por usuario en el superbloque) */
int  fs_tutorial_visto(int idx);
void fs_marcar_tutorial_visto(int idx);

/* Mejora 3: guardado con bit sucio y autoguardado */
void fs_autoguardado_tick(void);
void fs_cmd_autoguardado(const char *args);

/* Módulo 11: servidor web (rutas completas desde la raíz) */
int  fs_buscar_ruta(const char *ruta, int16_t *id_out, uint8_t *tipo_out);
int  fs_info_nodo(int16_t id, uint32_t *tam, uint16_t *permisos);   /* 0 = es un archivo */
int  fs_listar_hijos(int16_t padre, fs_item_t *out, int max_out);
void fs_ruta_de_nodo(int16_t id, char *out, int max_len);
int  fs_archivos_con_extension(const char *ext, int16_t *ids, int max_out);
int16_t fs_dir_actual_id(void);
int16_t fs_padre_de_nodo(int16_t id);

/* Mejora 6: lectura por partes y estado de los bloques */
int  fs_leer_nodo(int16_t id, uint32_t desde, char *out, int max);   /* bytes leídos */
int  fs_bloques_libres(void);
void fs_cmd_bloques(const char *nombre);                             /* comando: bloques <archivo> */

/* Mejora 7: base de datos (tablas en la carpeta /bd) */
int16_t fs_dir_raiz(const char *nombre, int crear, const char **err_out);
int  fs_leer_en_dir(int16_t dir, const char *nombre, char *out, int max_len);
int  fs_guardar_en_dir(int16_t dir, const char *nombre, const char *texto, const char **err_out);
int  fs_borrar_en_dir(int16_t dir, const char *nombre, const char **err_out);

/* Mejora 10: Papelera de reciclaje (carpeta /Papelera) */
typedef struct {
    int16_t  id;
    uint8_t  tipo;
    uint32_t tam;
    int      elementos;            /* si es carpeta: cuántos tiene dentro */
    char     nombre[MAX_NOMBRE];   /* nombre dentro de la papelera */
    char     original[MAX_NOMBRE]; /* nombre que tenía */
    char     carpeta[72];          /* carpeta de donde vino */
} fs_papelera_item_t;

int  fs_papelera_listar(fs_papelera_item_t *out, int max_out);
int  fs_papelera_restaurar(const char *nombre, char *destino, int max_dest, const char **err);
int  fs_papelera_borrar(const char *nombre, const char **err);
int  fs_papelera_vaciar(const char **err);
int  fs_papelera_ocupacion(void);
int  fs_es_papelera_o_dentro(int16_t id);
int  fs_dir_actual_es_papelera(void);

#endif
