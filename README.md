# ARGOS - Sistema Operativo

Sistema operativo de consola para x86 (32 bits), arrancado con GRUB (multiboot).

## Estructura

```
ArgosOS/
├── Makefile          Compila el kernel y la ISO
├── linker.ld         Mapa de memoria del kernel (carga en 1 MB)
├── boot/grub/        Configuración de GRUB para la ISO
├── src/              Código fuente del kernel
│   ├── boot.s        Punto de entrada (_start) y cabecera multiboot
│   ├── cpu.s         GDT, IDT, excepciones, IRQ y cambio de contexto
│   ├── kernel.c      Arranque, usuarios y shell de comandos
│   ├── ui.c          Menú Fácil y explorador de archivos
│   ├── fs.c          Sistema de archivos TIC340FS
│   ├── ata.c         Driver de disco ATA
│   ├── mem.c         Gestión de memoria
│   ├── proc.c        Procesos y planificador
│   ├── teclado.c     Driver de teclado
│   ├── reloj.c       Reloj y zona horaria
│   ├── audit.c       Registro de auditoría
│   ├── pci.c         Bus PCI
│   ├── e1000.c       Driver de red Intel e1000
│   ├── net.c         Pila de red (ARP, IP, TCP, DNS, HTTP)
│   ├── scholar.c     Búsqueda académica vía pasarela
│   ├── youtube.c     Reproductor de YouTube en VGA vía pasarela
│   ├── monitor.c     Monitor del sistema
│   ├── apps.c        Aplicaciones
│   └── juegos.c      Juegos
├── nube/             Pasarela Python (Fly.io) usada por scholar y YouTube
└── historial/        Scripts .sh antiguos (v2 ... colegios) y pasarelas previas
```

## Requisitos (Ubuntu o WSL)

```
sudo apt install -y build-essential gcc-multilib grub-pc-bin grub-common xorriso mtools
```

Para probar en QEMU: `sudo apt install -y qemu-system-x86`

## Compilar

```
make                 # kernel + ISO  ->  build/argos_os.iso
make kernel          # solo el kernel ->  build/kernel.elf
make run             # arranca la ISO en QEMU
make windows         # (WSL) copia la ISO y la pasarela a C:\Users\Public
make clean           # borra la carpeta build/
```

Con la pasarela en la nube (equivale a `bash argos_os_colegios.sh HOST PUERTO`):

```
make clean
make SCHOLAR_HOST=argos-scholar-tuusuario.fly.dev            # puerto 80
make SCHOLAR_HOST=mi-servidor.com SCHOLAR_PORT=8080
```

Haz `make clean` al cambiar de host para que `scholar.c` se vuelva a compilar.

## Historial

Antes el código vivía dentro de scripts `.sh` que generaban todos los archivos.
Esos scripts están en `historial/` sin cambios. A partir de ahora la fuente
es `src/` y los cambios se registran con git (`git log`).
