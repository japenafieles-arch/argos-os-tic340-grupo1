# Depuración de ARGOS OS (14 de diciembre de 2026)

Revisión completa del código antes de la entrega del 21/12/2026.
Cada arreglo está en su propio commit de git (`git log --oneline`), así que
se puede ver exactamente qué líneas cambiaron con `git show <commit>`.

Cómo se buscaron los errores:

- Compilación con avisos extra (`-Wall -Wextra -Wshadow ...`), el analizador
  estático de GCC (`-fanalyzer`) y `cppcheck`.
- Medición de la pila de cada función con `gcc -fstack-usage`.
- Pruebas en QEMU, escribiendo comandos y leyendo la pantalla VGA
  (memoria `0xB8000`) de forma automática.

---

## 1. Se podían perder TODOS los archivos al descartar un archivo nuevo

**Archivo:** `src/fs.c` (función `fs_edit`) · **Clases:** S10 (bit sucio), S12 (archivos)

**Cómo pasaba:**

1. El usuario escribe `edit nuevo.txt` (un archivo que no existía).
2. Mientras escribe, pasa un minuto y salta el **autoguardado**: el archivo
   nuevo queda grabado en el disco.
3. Al salir del editor elige **No** guardar. El nodo se borraba en la RAM,
   pero **no se marcaba como sucio**, así que nunca se borraba del disco.
4. En el siguiente guardado, la suma de control (checksum) del superbloque
   se calculaba con la RAM, pero el disco seguía teniendo el archivo viejo.
5. Al reiniciar, la suma no coincidía y ARGOS arrancaba con el disco vacío.

Lo reproduje en QEMU: después de reiniciar, `ls` mostraba `(directorio vacío)`.

**Arreglo:** marcar el nodo como sucio al descartarlo.

```c
if (recien_creado) {
    nodos[i].tipo = NODO_LIBRE;
    nodos[i].padre = -1;
    marcar_sucio(i);          /* antes: fs_dirty = dirty_antes; */
}
```

---

## 2. Si el disco quedaba dañado, se borraba todo (ahora se recupera)

**Archivos:** `src/fs.c` (`fs_sanear_nodos`, `fs_load`, `fs_init`), `src/kernel.c`
· **Clase:** S12 (consistencia del sistema de archivos)

**Problema:** si la máquina virtual se apaga a mitad de un guardado, el
disco queda con unos nodos nuevos y otros viejos. Antes, cualquier diferencia
en la suma de control hacía que TIC340FS empezara **vacío**, y el siguiente
guardado (o el autoguardado) borraba lo que había en el disco.

**Arreglo:** una revisión parecida a `fsck` de Linux. Se cargan los nodos,
se revisa cada uno y se corrige solo lo que podría colgar el sistema:

| Problema en el nodo                    | Qué se hace                  |
|----------------------------------------|------------------------------|
| tipo desconocido                       | el nodo queda libre          |
| nombre vacío o sin `'\0'` al final     | libre / se corta el nombre   |
| datos sin `'\0'` o `tam` equivocado    | se corta y se recalcula `tam`|
| padre que no existe o ciclo (a → b → a)| el elemento pasa a la raíz   |

```c
int suma_ok = (calc_checksum() == esperada);
int reparados = fs_sanear_nodos();
if (!suma_ok) {
    fs_nodos_reparados = reparados;
    return -3;          /* nuevo estado: "recuperado" (antes: -1 = vacío) */
}
```

Al iniciar sesión aparece el aviso:
`Aviso: el disco tenía datos incompletos (¿se apagó mientras guardaba?)`.
El siguiente guardado reescribe la tabla completa y el disco queda bien.

Probado en QEMU dañando a propósito bytes del disco (un byte suelto, un
directorio que es su propio padre y un nombre sin fin): los archivos se
recuperaron.

---

## 3. Modo Fácil: crear un archivo con espacios no hacía nada

**Archivo:** `src/ui.c` (`ui_editar_archivo_nuevo`)

**Problema:** en *Crear Archivo o Carpeta* o en el explorador (tecla N), si
el nombre tenía espacios (`mi tarea.txt`), `fs_edit()` escribía el error en la
consola, pero el menú se redibujaba encima y el usuario no veía nada.

**Arreglo:** los espacios se cambian por `_` y, si aun así falla, el motivo
aparece en la barra inferior.

```c
for (int i = 0; nom[i]; i++) {
    if (nom[i] == ' ' || nom[i] == '/') { nom[i] = '_'; cambiados = 1; }
}
if (fs_edit(nom) != 0) {
    u_scpy(aviso, "No se pudo abrir: ese nombre es una carpeta o el archivo está protegido.", aviso_max);
}
```

---

## 4. Pila del kernel más grande y control del tamaño del kernel

**Archivos:** `src/boot.s`, `linker.ld` · **Clase:** S09/S10 (memoria)

- `gcc -fstack-usage` mostró que la ruta más profunda (menú → Google
  Académico → HTTP → TCP) usa unos **9 KB** de pila, más lo que apilan las
  interrupciones. La pila era de 16 KB. Un desbordamiento de pila no avisa:
  pisa en silencio las variables que están debajo. Ahora es de **32 KB**.

```asm
stack_bottom:
.skip 32768          # antes: .skip 16384
stack_top:
```

- `paginacion_init()` solo mapea los primeros **4 MB** (mapeo identidad).
  El kernel hoy ocupa ~1,3 MB, pero si crece más de 4 MB fallaría al
  arrancar con un fallo de página difícil de entender. Ahora el error sale
  al compilar:

```ld
ASSERT(_kernel_end <= 0x400000, "El kernel supera los 4 MB mapeados por paginacion_init() (mem.c)")
```

---

## 5. Reiniciar/suspender seguía aunque fallara el guardado

**Archivo:** `src/kernel.c` (`cmd_energia`)

Si al reiniciar el usuario elegía *Guardar* y el guardado fallaba, el equipo
se reiniciaba igual y se perdían los cambios. Ahora se cancela y se avisa.

```c
if (dec == 0 && fs_save() != 0) {
    kprint("No se pudo guardar: reinicio cancelado para no perder cambios.\n");
    return 0;
}
```

---

## 6. Textos que se salían de la pantalla o de los recuadros

**Archivos:** `src/ui.c`, `src/juegos.c`, `src/apps.c`, `src/teclado.c`, `src/reloj.c`

Revisé todas las pantallas del Modo Fácil en QEMU. Se acortaron los textos
que rompían el borde del recuadro o se cortaban en la columna 80:
ayuda del menú principal, ventana *¿Qué deseas crear?*, información de los
juegos, nombre del teclado en Ajustes, aviso de la agenda vacía, y las salidas
de `date` y `uptime` (que pasaban de 80 columnas y se partían a mitad de una
palabra).

---

## 7. Navegador: posible caída con una página sin identificador

**Archivo:** `src/navegador.c` (`cargar_pantalla`)

`cppcheck` encontró que, si la pasarela no mandaba el identificador de una
página, se leía un puntero nulo y ARGOS se detenía con
*Fallo de página: puntero nulo*. Ahora solo falla esa carga.

```c
if ((!id || !id[0]) && !url_escrita) return -1;
```

---

## 8. Guardar los cambios al cerrar sesión

**Archivo:** `src/kernel.c` (`pantalla_login`)

Si el administrador cambiaba a **Invitado**, sus cambios se quedaban solo en
la RAM: el Invitado no puede guardar y el autoguardado no corre en su sesión.
Al apagar la máquina virtual se perdían. Ahora, al cerrar sesión, se guardan
solos y aparece *Cambios de la sesión anterior guardados.*

---

## 9. Guardado de emergencia si el sistema se detiene

**Archivos:** `src/mem.c` (`detener`), `src/fs.c` (`fs_guardado_emergencia`)
· **Clase:** S11 (interrupciones y excepciones)

Cuando ocurre una excepción grave (por ejemplo, un fallo de página), ARGOS
muestra la pantalla roja y se detiene. Antes se perdía todo lo que no estaba
guardado. Ahora el manejador intenta guardar una vez antes de parar:

```c
static int en_emergencia = 0;
if (!en_emergencia && fs_hay_cambios() && fs_estado_disco() != -2) {
    en_emergencia = 1;              /* si falla DURANTE el guardado, no se repite */
    kprint(fs_guardado_emergencia(&err) == 0
           ? " Tus archivos se guardaron en el disco antes de detenerse. \n"
           : " No se pudieron guardar los últimos cambios. \n");
}
```

Probado forzando un puntero nulo en una compilación de prueba: el archivo
creado justo antes del fallo seguía ahí al reiniciar.

---

## Lo que se revisó y estaba bien

- Planificador (`sched`): FCFS, SJF y Round Robin dan los mismos tiempos
  que el cálculo a mano.
- Validación de entradas: `sched`, `mem pag`, `sleep`, `autoguardado`,
  `calc` (división por cero) rechazan valores fuera de rango.
- Rutas (`cd ../..`, `cd a/b`, `ls a/b`), permisos (`chmod 000`) y `rme` de
  carpetas con contenido.
- Roles: el Invitado no puede crear, mover ni borrar; el Usuario Común no
  puede borrar.
- Explorador: copiar, mover a carpeta, renombrar y crear carpetas.
