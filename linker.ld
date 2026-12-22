ENTRY(_start)
SECTIONS
{
    . = 1M;
    _kernel_start = .;
    .text BLOCK(4K) : ALIGN(4K) { *(.multiboot) *(.text*) }
    .rodata BLOCK(4K) : ALIGN(4K) { *(.rodata*) }
    .data BLOCK(4K) : ALIGN(4K) { *(.data*) }
    .bss BLOCK(4K) : ALIGN(4K) { *(COMMON) *(.bss*) }
    _kernel_end = .;
}

/* Depuración: paginacion_init() solo mapea los primeros 8 MB (mapeo
 * identidad, 2 tablas de páginas desde la Mejora 14). El último MB queda
 * para el segmento de demostración de "mem seg" (DEMO_BASE en mem.c). Si el
 * kernel crece más allá, fallaría al arrancar con un fallo de página
 * difícil de entender. Mejor que falle al compilar. */
ASSERT(_kernel_end <= 0x700000, "El kernel supera los 7 MB (ver paginacion_init() y DEMO_BASE en mem.c)")
