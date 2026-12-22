# Mejoras 9 a 13 de ARGOS OS (14 de diciembre de 2026)

Cinco mejoras pensadas para quien no programa: una **cola de descargas**, una
**papelera de reciclaje**, un **conversor de unidades**, un **menú con 12
íconos** (Buscar, Descargas y Papelera a la vista) y un **tutorial de
bienvenida**. Siguen la numeración de las mejoras anteriores (1 a 8) y cada
una está en su propio commit:

```
git log --oneline
4730bfa Mejora 13: tutorial de bienvenida la primera vez que entra cada usuario
3c7bdfe Mejora 12: menú principal con 12 íconos (Buscar, Descargas y Papelera)
a0204b9 Mejora 11: conversor de unidades y buscador de archivos listo para el menú
5805bfb Mejora 10: papelera de reciclaje (Clase 12, archivos y directorios)
15d666e Mejora 9: cola de descargas en segundo plano (Clases 13 y 17, productor-consumidor)
```

Con `git show <commit>` se ven exactamente las líneas que cambiaron. En el
código, los comentarios `Mejora 9` ... `Mejora 13` marcan cada parte.

| Mejora | Clase | Qué gana el usuario | Archivos |
|---|---|---|---|
| 9. Cola de descargas | S13 (estados, PCB) y S17 (semáforos, productor-consumidor) | Pide páginas y PDF y sigue usando ArgosOS; un aviso le dice cuándo están listos | `semaforo.c` y `descargas.c` (nuevos), `reloj.c`, `net.c`, `proc.c`, `recordatorio.c`, `navegador.c`, `scholar.c`, `youtube.c`, `kernel.c` |
| 10. Papelera de reciclaje | S12 (directorios, nodos) | Lo borrado por error se recupera | `fs.c`, `fs.h`, `ui.c`, `kernel.c` |
| 11. Conversor de unidades y buscador | S09 (1 KB = 1024 B) | Pasa km a millas, °C a °F, libras a kg... | `apps.c`, `ui.c`, `kernel.c` |
| 12. Menú con 12 íconos | S11 (memoria de video VGA) | Buscar, Descargas y Papelera a un toque | `ui.c` |
| 13. Tutorial de bienvenida | S12 (superbloque) | La primera vez le enseña a usar ArgosOS | `tutorial.c` (nuevo), `fs.c`, `ui.c`, `kernel.c` |

### ¿El buscador y la calculadora ya existían?

Sí, pero estaban a medias:

- **Buscador:** existía el comando `find` y la tecla **B** escondida dentro de
  *Mis Archivos*. Ahora es un ícono propio del menú (**Buscar**, tecla B).
- **Calculadora:** estaba en *Aplicaciones → 1*, pero su conversor solo pasaba
  números entre decimal, hexadecimal y binario. Se agregó un **Conversor de
  Unidades** de verdad (*Aplicaciones → 6* y comando `convertir`).

---

## Mejora 9: cola de descargas (productor-consumidor con semáforos)

**Clases:** S13 (estados Nuevo, Listo, Ejecución, Bloqueado y el PCB) y S17
(comunicación entre procesos, semáforos, productor-consumidor).

### El problema

Al abrir una página o un PDF, el usuario tenía que quedarse mirando la
pantalla hasta que terminara de llegar. No podía pedir varias cosas y seguir
escribiendo su deber.

### La solución

Hay dos "procesos" que comparten un búfer circular de 6 lugares:

- **Productor:** el usuario (la shell o el Modo Fácil). Con la tecla **A**
  en el navegador, en Google Académico o en el comando `descargar`, deja un
  pedido en el búfer.
- **Consumidor:** el proceso de fondo `descargas` (PID 100). En cada turno
  saca un pedido, lo baja pantalla por pantalla desde la pasarela y lo guarda
  en `/Descargas`.

Se coordinan con tres **semáforos contadores de Dijkstra**:

| Semáforo | Valor inicial | Significa |
|---|---|---|
| `vacios` | 6 | lugares libres en el búfer |
| `llenos` | 0 | pedidos esperando ser bajados |
| `mutex` | 1 | solo uno a la vez toca los índices del búfer |

El consumidor no hace espera activa: si `wait(llenos)` no puede pasar, su PCB
pasa a **Bloqueado** y queda en la cola del semáforo. Lo despierta el
`signal(llenos)` del productor. Al revés pasa lo mismo: si el búfer está lleno,
la shell queda **Bloqueada** en `wait(vacios)` hasta que el consumidor saque un
pedido.

### El semáforo (`src/semaforo.c`)

```c
int sem_wait(semaforo_t *s, int slot) {
    int antes = s->valor;
    s->valor--;
    s->total_wait++;
    if (s->valor >= 0) {
        anotar_op(nombre_slot(slot), "wait", s, antes, "pasa");
        return 1;                                   /* había lugar: sigue */
    }
    /* No hay lugar: el proceso se bloquea y entra a la cola (FIFO) */
    if (s->n_espera < SEM_MAX_ESPERA) s->cola[s->n_espera++] = slot;
    s->total_bloqueos++;
    proc_cambiar_estado(slot, PROC_BLOQ);           /* EJECUCIÓN -> BLOQUEADO */
    anotar_op(nombre_slot(slot), "wait", s, antes, "se BLOQUEA");
    return 0;
}

int sem_signal(semaforo_t *s, int quien) {
    int antes = s->valor;
    s->valor++;
    s->total_signal++;
    int despertado = -1;
    if (s->valor <= 0 && s->n_espera > 0) {
        despertado = s->cola[0];                    /* el primero que llegó */
        for (int i = 1; i < s->n_espera; i++) s->cola[i - 1] = s->cola[i];
        s->n_espera--;
        proc_cambiar_estado(despertado, PROC_LISTO);   /* BLOQUEADO -> LISTO */
    }
    /* ... anota la operación en la bitácora ... */
    return despertado;
}
```

Un valor negativo dice cuántos procesos están esperando (por ejemplo,
`vacios = -1` significa "la shell espera un lugar").

### El productor (`descargas_encolar` en `src/descargas.c`)

```c
    /* 1) wait(vacios): ¿queda un lugar en el búfer? */
    if (!sem_wait(&vacios, PROC_SLOT_SHELL)) {
        /* Cola llena: la shell queda BLOQUEADA en la cola del semáforo.
         * Mientras tanto la CPU sigue dando turnos al consumidor (reloj_hlt),
         * que es quien hará signal(vacios) al sacar un pedido. */
        while (sem_esperando(&vacios, PROC_SLOT_SHELL)) {
            barra_espera();
            int k = teclado_poll_key();
            if (k == KEY_ESC) {                      /* el usuario se cansa */
                sem_cancelar_espera(&vacios, PROC_SLOT_SHELL);
                return 1;
            }
            for (int i = 0; i < 10; i++) reloj_hlt();   /* ~0,1 s */
        }
        proc_cambiar_estado(PROC_SLOT_SHELL, PROC_EJEC);   /* LISTO -> EJECUCIÓN */
    }

    /* 2) wait(mutex): entrar a la sección crítica */
    while (!sem_wait(&mutex, PROC_SLOT_SHELL)) {
        while (sem_esperando(&mutex, PROC_SLOT_SHELL)) reloj_hlt();
    }

    /* 3) Sección crítica: dejar el pedido en el búfer circular */
    pedido_t *p = &bufer[entrada];
    p->tipo = (uint8_t)tipo;
    d_cpy(p->ref, ref, sizeof(p->ref));
    d_cpy(p->titulo, (titulo && titulo[0]) ? titulo : ref, sizeof(p->titulo));
    entrada = (entrada + 1) % DESC_N;
    en_bufer++;

    /* 4) signal(mutex) y signal(llenos): "hay un pedido más" */
    sem_signal(&mutex, PROC_SLOT_SHELL);
    sem_signal(&llenos, PROC_SLOT_SHELL);
```

### El consumidor (`tomar_pedido` y `consumidor_turno`)

```c
static void tomar_pedido(void) {
    proc_fondo_estado(slot_cons, PROC_EJEC);
    if (!sem_wait(&mutex, slot_cons)) return;     /* se reintenta en el próximo turno */
    actual = bufer[salida];
    salida = (salida + 1) % DESC_N;
    en_bufer--;
    sem_signal(&mutex, slot_cons);
    sem_signal(&vacios, slot_cons);               /* "quedó un lugar libre" */
    /* ... prepara la primera pantalla ... */
    c_estado = C_PEDIR;
}

static void consumidor_turno(void) {
    switch (c_estado) {
    case C_SIN_TRABAJO:
        /* wait(llenos): ¿hay algún pedido? Si no, se bloquea y ya no
         * vuelve a mirar hasta que el productor haga signal(llenos). */
        if (sem_wait(&llenos, slot_cons)) tomar_pedido();
        else c_estado = C_BLOQ_LLENOS;
        break;

    case C_BLOQ_LLENOS:
        /* Solo sale cuando signal(llenos) lo saca de la cola del semáforo */
        if (!sem_esperando(&llenos, slot_cons)) tomar_pedido();
        break;

    case C_PEDIR:            /* pide la pantalla N a la pasarela */
        /* ... */
        proc_fondo_estado(slot_cons, PROC_BLOQ);      /* espera E/S (la red) */
        c_estado = C_ESPERANDO_RED;
        break;

    case C_ESPERANDO_RED:    /* llegó la respuesta: la agrega al documento */
        /* ... si era la última pantalla: guardar_documento() y aviso ... */
        break;
    }
}
```

El consumidor es una **máquina de estados**: cada turno hace un paso corto y
devuelve la CPU. Así el usuario puede seguir escribiendo mientras se baja todo
(multitarea **cooperativa**, la misma idea del servidor web de la Mejora 8).

### Varios procesos de fondo a la vez (`src/reloj.c`)

Antes `reloj_hlt()` solo daba turno a una tarea (el servidor web). Ahora hay
una lista de hasta 4, y el servidor web y las descargas funcionan juntos:

```c
void reloj_hlt(void) {
    if (!irq_encendido) return;
    if (!en_tarea_ociosa) {
        en_tarea_ociosa = 1;          /* no volver a entrar si una tarea espera */
        for (int i = 0; i < MAX_TAREAS_OCIOSAS; i++)
            if (tareas_ociosas[i]) tareas_ociosas[i]();
        en_tarea_ociosa = 0;
    }
    cpu_en_idle = 1;
    __asm__ volatile("hlt" ::: "memory");
}
```

### Compartir la red con el usuario (`src/net.c`)

ArgosOS tiene un solo cliente TCP. Si el usuario abre una página mientras se
descarga algo, **el usuario tiene prioridad**: la descarga de fondo suelta la
red (`net_http_async_es_mia()` devuelve 0) y repite esa pantalla más tarde. Al
mirar un video de YouTube la cola se pausa sola, para que el video no se
corte.

### Cómo se usa

| Dónde | Qué hacer |
|---|---|
| Navegador (Internet → 2) | En la lista de resultados o leyendo una página: tecla **A** |
| Google Académico | En un artículo con PDF: tecla **A** (*Bajar PDF*) |
| Menú principal | Ícono **Descargas** (tecla **D**): progreso, **N** nueva, **Enter** abrir, **P** pausar, **I** *Ver por dentro* |
| Consola | `descargar es.wikipedia.org/wiki/Quito`, `descargas`, `descargas sem`, `descargas pausa`, `descargas seguir`, `descargas limpiar` |

Al terminar aparece arriba el aviso verde **DESCARGAS: Lista Quito.txt en
/Descargas** con un pitido, esté el usuario donde esté.

**Para la defensa:** en *Descargas → I (Ver por dentro)* se ve el búfer, la
tabla de semáforos con sus colas, el estado de cada proceso y la bitácora de
`wait`/`signal`. Con **P** (pausar) y **L** (llenar con 8 páginas de
Wikipedia) se ve cómo el productor se **bloquea** en `wait(vacios)` con el
búfer lleno, y cómo al reanudar el consumidor hace `signal(vacios)` y lo
**despierta**.

![Ver por dentro: productor bloqueado](capturas/d2_por_dentro_productor_bloqueado.png)
![Ver por dentro: el consumidor lo despierta](capturas/d3_por_dentro_despierta.png)
![Pantalla de descargas](capturas/d1_descargas_progreso.png)
![ps con dos procesos de fondo](capturas/d4_ps_dos_procesos_fondo.png)

### Límites (dicho con honestidad)

- **Los videos no entran en la cola.** Cada archivo de ArgosOS guarda como
  máximo 32 KB (Mejora 6), y un video de unos segundos son cientos de cuadros.
  La cola baja páginas web y PDF como texto.
- Una página o PDF muy largo se corta en 32 KB y el archivo lo avisa al final.
- Los nombres salen del título de la página (sin tildes, cortados en " - "); si
  ya existe, se agrega `_2`. Los PDF terminan en `_pdf.txt`.

---

## Mejora 10: papelera de reciclaje

**Clase:** S12 (archivos y directorios: el nombre y la carpeta de un archivo
son solo datos de su nodo).

### El problema

`rma` y `rme` (y la tecla Supr del explorador) borraban para siempre. Un error
y se perdía el deber.

### La solución

Borrar ahora **mueve** el nodo a una carpeta `/Papelera`. No se copia nada:
solo cambian el nombre y la carpeta padre del nodo. La papelera guarda en su
propio campo `datos` un pequeño índice con una línea por elemento:

```
nombre_en_papelera <TAB> nombre_original <TAB> carpeta_original
```

```c
static int mover_a_papelera(int i, const char **err) {
    int16_t pap = papelera_id(1);              /* la crea si no existe */
    /* ... ruta de la carpeta de donde viene ... */
    char nuevo[MAX_NOMBRE];
    nombre_libre_en(pap, nodos[i].nombre, nuevo);   /* lista.txt -> lista_2.txt si choca */

    /* Añadir la línea al índice (si no cabe, la papelera está llena) */
    const char *partes[3] = { nuevo, nodos[i].nombre, ruta };
    for (int k = 0; k < 3; k++) {
        for (int c = 0; partes[k][c]; c++) d[ld++] = partes[k][c];
        d[ld++] = (k < 2) ? '\t' : '\n';
    }
    d[ld] = '\0';

    /* El "borrado": solo cambian el nombre y la carpeta padre del nodo */
    scpy(nodos[i].nombre, nuevo, MAX_NOMBRE);
    nodos[i].padre = pap;
    marcar_sucio(i);
    marcar_sucio(pap);
    return 0;
}
```

Restaurar hace lo contrario. Si la carpeta original ya no existe, el archivo
vuelve a la raíz `/`:

```c
    if (fs_buscar_ruta(carpeta, &dest, &tipo) != 0 || tipo != NODO_DIR || en_papelera(dest)) {
        dest = -1;          /* la carpeta ya no está: a la raíz */
        a_raiz = 1;
    }
    nombre_libre_en(dest, original, final);
    scpy(nodos[i].nombre, final, MAX_NOMBRE);
    nodos[i].padre = dest;
```

Borrar algo que **ya está** en la papelera sí lo elimina para siempre (y
libera sus bloques de la FAT de la Mejora 6):

```c
static int eliminar_o_papelera(int i, const char **err) {
    if (en_papelera(i)) {
        /* ... */
        borrar_para_siempre(i);          /* recursivo: carpeta con todo lo de adentro */
        if (ln >= 0) pap_quitar_linea(pap, ln);
        return 2;                        /* borrado para siempre */
    }
    return mover_a_papelera(i, err) == 0 ? 1 : -1;   /* 1 = a la papelera */
}
```

Como la papelera es una carpeta normal del TIC340FS, **sobrevive al
reinicio** sin cambiar el formato del disco. Ahora `rme` también acepta
carpetas con cosas adentro, porque ya no es peligroso.

### Cómo se usa

| Dónde | Qué hacer |
|---|---|
| Menú principal | Ícono **Papelera** (tecla **P**): **Enter/R** recuperar, **D** borrar para siempre, **V** vaciar |
| Mis Archivos | Supr pregunta "¿Enviar a la Papelera?"; dentro de la papelera pregunta "¿Borrar PARA SIEMPRE?" |
| Consola | `papelera`, `papelera restaurar <nombre>` (o `restaurar <nombre>`), `papelera borrar <nombre>`, `papelera vaciar` |

Solo el Administrador puede borrar para siempre o vaciar. La carpeta Papelera
no se puede borrar.

![Pantalla de la papelera](capturas/p1_papelera_pantalla.png)
![Papelera en consola](capturas/p2_papelera_consola.png)

---

## Mejora 11: conversor de unidades y buscador en el menú

**Clase:** S09 (en informática 1 KB = 1024 bytes, como en las páginas de
memoria).

### El conversor

Ocho categorías: Longitud, Peso/Masa, Temperatura, Tiempo, Volumen, Velocidad,
Área y Datos (informática). Cada unidad se describe con una fracción
`num/den` respecto a la unidad base de su categoría:

```c
static const unidad_t u_longitud[] = {           /* base: milímetros */
    { "milímetros",  "mm", 1, 1 },        { "centímetros", "cm", 10, 1 },
    { "metros",      "m",  1000, 1 },     { "kilómetros",  "km", 1000000, 1 },
    { "pulgadas",    "in", 254, 10 },     { "pies",        "ft", 3048, 10 },
    { "yardas",      "yd", 9144, 10 },    { "millas",      "mi", 1609344, 1 },
};
static const unidad_t u_datos[] = {         /* base: bytes (1 KB = 1024 B, Clase 9) */
    { "bits", "bit", 1, 8 },          { "bytes", "B", 1, 1 },       { "kilobytes", "KB", 1024, 1 },
    { "megabytes", "MB", 1048576, 1 }, { "gigabytes", "GB", 1073741824LL, 1 },
};
```

El kernel no usa números decimales de la FPU, así que trabaja en **punto
fijo**: cada cantidad se guarda multiplicada por 1 000 000. Para no desbordar,
la multiplicación y la división se hacen por partes:

```c
/* a * num / den sin desbordar tan pronto: (a/den)*num + (a%den)*num/den */
static int conv_muldiv(int64_t a, int64_t num, int64_t den, int64_t *out) {
    int neg = a < 0;
    uint64_t ua = neg ? (uint64_t)(-a) : (uint64_t)a, rem = 0;
    uint64_t q = udivmod64(ua, (uint64_t)den, &rem);
    if (q != 0 && (uint64_t)num > udivmod64(0x7FFFFFFFFFFFFFFFULL, q, 0)) return -1;   /* demasiado grande */
    uint64_t r = q * (uint64_t)num + udivmod64(rem * (uint64_t)num, (uint64_t)den, 0);
    *out = neg ? -(int64_t)r : (int64_t)r;
    return 0;
}
```

(`udivmod64` es la división de 64 bits propia del kernel: en 32 bits, `/` con
`int64_t` pediría la función `__udivdi3` de libgcc, que el kernel no tiene.)

La temperatura no es una fracción (tiene un "+32"), así que pasa siempre por
grados Celsius:

```c
    if (c == 2) {                          /* temperatura: pasar por Celsius */
        if (de == 0) cel = v;
        else if (de == 1) conv_muldiv(v - 32 * CONV_ESC, 5, 9, &cel);   /* °F -> °C */
        else cel = v - 273150000LL;                                      /* K  -> °C */
        /* ... y de Celsius a la unidad pedida ... */
    }
```

**Cómo se usa:** *Aplicaciones → 6*. Se escribe la cantidad (acepta también
`2*3+1`), **Arr/Abj** elige la unidad, **Izq/Der** la categoría, y la pantalla
muestra la cantidad en todas las unidades de esa categoría. En consola:

```
convertir 5 km mi        -> 5 km = 3.106855 mi
convertir 30 C F         -> 30 C = 86 F
convertir 1 GB MB        -> 1 GB = 1 024 MB
```

![Conversor de unidades](capturas/c1_conversor_unidades.png)

### El buscador

La búsqueda por nombre o por texto ya existía (`find` y la tecla B dentro de
*Mis Archivos*). Se hizo pública (`ui_buscador()`) para que el menú la abra
directo. **Enter** en un resultado abre el archivo (o entra a la carpeta
si es una carpeta).

![Buscador](capturas/b1_buscar_archivos.png)

---

## Mejora 12: menú principal con 12 íconos

**Clase:** S11 (la pantalla es memoria en 0xB8000).

La cuadrícula pasó de 3x3 a **4x3**. Los mosaicos son más angostos (18
columnas) y hay tres íconos nuevos dibujados con bloques ▀ ▄ █: una **lupa**
(Buscar), una **flecha hacia abajo** (Descargas) y un **bote de basura**
(Papelera). Los números 1 a 9 siguen abriendo lo mismo que antes; las letras
**B**, **D** y **P** abren los nuevos.

```c
static const char teclas_menu[N_MOSAICOS] = {
    '1', '2', '3', 'B',
    '4', '5', 'D', 'P',
    '6', '7', '8', '9'
};
```

Los íconos muestran avisos: Descargas dice **"N pend."** mientras hay pedidos
y la Papelera **"N dentro"**. Los íconos se ven bien en los tres temas (Argos
Azul, Lectura Claro y Retro Verde).

![Menú con 12 íconos](capturas/m1_menu_12_iconos.png)

---

## Mejora 13: tutorial de bienvenida

**Clase:** S12 (el superbloque guarda datos del sistema de archivos entero).

La primera vez que cada usuario inicia sesión aparece un tutorial de 9 pasos:
qué es ArgosOS, cómo moverse con las flechas (con una **práctica**: llevar el
cursor hasta una estrella), cómo salir con **Esc** (también se practica), qué
hace cada ícono, dónde se guardan los archivos, la papelera, las descargas y
la consola. Se puede volver a ver en *Ajustes → 7* o con el comando
`tutorial`.

### Dónde se recuerda que ya lo vio

En el **superbloque** (LBA 1) se agregó un byte con un bit por usuario
(hasta 8):

```c
typedef struct {
    /* ... campos anteriores ... */
    uint8_t  tutorial_visto;     /* Mejora 13: un bit por usuario que ya vio el tutorial */
} superbloque_t;
```

```c
int fs_tutorial_visto(int idx) {
    if (idx < 0 || idx > 7) return 1;
    return (tutorial_mask_mem >> idx) & 1u;
}

void fs_marcar_tutorial_visto(int idx) {
    if (idx < 0 || idx > 7) return;
    tutorial_mask_mem |= (uint8_t)(1u << idx);
    if (fs_disco_st == 0 && !fs_migrado_v1 && !fs_es_v2) {
        llenar_superbloque_v3(checksum_disco, checksum_bloques_disco);
        ata_write_sector(1u, sec_buf);       /* se guarda al instante */
    }
}
```

```c
/* Lo llama el kernel después de iniciar sesión */
void tutorial_si_primera_vez(int usuario_idx, const char *nombre) {
    if (fs_tutorial_visto(usuario_idx)) return;
    tutorial_mostrar(nombre);
    fs_marcar_tutorial_visto(usuario_idx);
}
```

Se escribe solo el sector del superbloque (igual que el tema y el teclado),
así que no hace falta pulsar Guardar. Un disco viejo tiene ese byte en 0, por
lo que cada usuario ve el tutorial una vez.

![Bienvenida](capturas/t1_tutorial_bienvenida.png)
![Práctica con flechas](capturas/t2_tutorial_flechas.png)
![Los íconos](capturas/t3_tutorial_iconos.png)

---

## Cómo se probó

Todo se probó en QEMU desde un disco nuevo, tecleando como un usuario:

1. Primer inicio de admin: aparece el tutorial; al reiniciar ya no aparece.
   El invitado lo ve su primera vez.
2. Se crean carpetas y archivos, se enciende `servidor fondo` y se piden 4
   páginas con `descargar`. `ps` muestra `descargas` (100) y `servidor_web`
   (101) a la vez. Las 4 se guardan en `/Descargas` con su aviso.
3. *Ver por dentro*: con la cola en pausa se llena el búfer y la shell queda
   Bloqueada en `wait(vacios)` (valor -1); al reanudar el consumidor la
   despierta.
4. Navegar en Internet mientras se descarga: el navegador siempre responde y
   las descargas terminan sin fallas.
5. Papelera: borrar archivo, carpeta con cosas, nombres repetidos
   (`lista_2.txt`), guardar y reiniciar, restaurar, vaciar. No deja borrar la
   carpeta Papelera.
6. Conversor: 5 km = 3.106855 mi, 30 °C = 86 °F, 98.6 °F = 37 °C,
   2.5 lb = 1.13398 kg, 1 GB = 1 024 MB; no deja mezclar categorías.

Para las descargas reales hace falta la pasarela encendida en el PC
(la misma de Internet, puerto 47810).
