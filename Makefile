# ==========================================================================
#  ARGOS - Sistema Operativo
#  Makefile: compila el kernel (kernel.elf) y la imagen arrancable (ISO)
#
#  Uso rápido:
#    make                 -> compila kernel e ISO (pasarela en modo "auto", puerto 47810)
#    make kernel          -> solo build/kernel.elf
#    make run             -> arranca la ISO en QEMU
#    make windows         -> copia la ISO y la pasarela a C:\Users\Public (WSL)
#    make clean           -> borra todo lo compilado
#
#  Pasarela académica en la nube (igual que "bash argos_os_colegios.sh HOST PUERTO"):
#    make clean && make SCHOLAR_HOST=argos-scholar-tuusuario.fly.dev
#    make clean && make SCHOLAR_HOST=mi-servidor.com SCHOLAR_PORT=8080
#
#  Requisitos (Ubuntu / WSL):
#    sudo apt install -y build-essential gcc-multilib grub-pc-bin grub-common xorriso mtools
# ==========================================================================

# --- Carpetas ---------------------------------------------------------------
SRC_DIR   := src
BUILD_DIR := build
ISO_DIR   := $(BUILD_DIR)/isodir

# --- Herramientas -----------------------------------------------------------
CC  := gcc
AS  := as
LD  := ld

# Mismas opciones que usaban los scripts .sh
CFLAGS  := -m32 -ffreestanding -fno-pie -fno-pic -fno-stack-protector \
           -fno-tree-loop-distribute-patterns -O2 -Wall -Wextra
ASFLAGS := --32
LDFLAGS := -m elf_i386 -T linker.ld

# --- Pasarela académica (scholar / YouTube) ---------------------------------
# Si se indica un host y no un puerto, se usa el puerto 80 (como en el .sh).
SCHOLAR_HOST ?= auto
ifeq ($(SCHOLAR_HOST),auto)
SCHOLAR_PORT ?= 47810
else
SCHOLAR_PORT ?= 80
endif

# --- Archivos ---------------------------------------------------------------
# El orden es el mismo que en el comando "ld" original.
ASM_SRCS := boot.s cpu.s
C_SRCS   := reloj.c proc.c multitarea.c audit.c pci.c e1000.c net.c scholar.c youtube.c navegador.c servidor_web.c \
            monitor.c apps.c juegos.c ui.c teclado.c ata.c fs.c mem.c tuberia.c recordatorio.c basedatos.c semaforo.c descargas.c tutorial.c deshacer.c kernel.c

OBJS := $(addprefix $(BUILD_DIR)/,$(ASM_SRCS:.s=.o) $(C_SRCS:.c=.o))

KERNEL := $(BUILD_DIR)/kernel.elf
ISO    := $(BUILD_DIR)/argos_os.iso

# --- Reglas -----------------------------------------------------------------
.PHONY: all kernel iso run windows paquete clean

all: iso

kernel: $(KERNEL)

iso: $(ISO)

# Enlazar todos los objetos en el kernel
$(KERNEL): $(OBJS) linker.ld
	$(LD) $(LDFLAGS) -o $@ $(OBJS)

# Ensamblador (.s -> .o)
$(BUILD_DIR)/%.o: $(SRC_DIR)/%.s | $(BUILD_DIR)
	$(AS) $(ASFLAGS) $< -o $@

# C (.c -> .o). -MMD genera un .d para recompilar si cambia un .h
$(BUILD_DIR)/%.o: $(SRC_DIR)/%.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

# scholar.c recibe el host y puerto de la pasarela
$(BUILD_DIR)/scholar.o: $(SRC_DIR)/scholar.c | $(BUILD_DIR)
	@echo "Configurando pasarela académica: $(SCHOLAR_HOST):$(SCHOLAR_PORT)"
	$(CC) $(CFLAGS) -MMD -MP -DSCHOLAR_DEFAULT_HOST=\"$(SCHOLAR_HOST)\" \
	    -DSCHOLAR_DEFAULT_PORT=$(SCHOLAR_PORT) -c $< -o $@

# Imagen ISO arrancable con GRUB
$(ISO): $(KERNEL) boot/grub/grub.cfg
	mkdir -p $(ISO_DIR)/boot/grub
	cp $(KERNEL) $(ISO_DIR)/boot/kernel.elf
	cp boot/grub/grub.cfg $(ISO_DIR)/boot/grub/grub.cfg
	grub-mkrescue -o $@ $(ISO_DIR)
	@echo "Listo: $(ISO)"

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

# Probar en QEMU (tarjeta e1000 para la red)
run: $(ISO)
	qemu-system-i386 -cdrom $(ISO) -m 256M -nic user,model=e1000

# Copiar a Windows cuando se compila desde WSL
windows: $(ISO)
	cp $(ISO) /mnt/c/Users/Public/argos_os.iso
	mkdir -p /mnt/c/Users/Public/argos_nube
	cp nube/argos_scholar_gateway.py nube/iniciar_pasarela.bat nube/Dockerfile nube/fly.toml /mnt/c/Users/Public/argos_nube/
	cp nube/oracle/instalar_pasarela_oracle.sh nube/oracle/GUIA_ORACLE.md /mnt/c/Users/Public/argos_nube/
	$(MAKE) paquete
	rm -rf /mnt/c/Users/Public/ArgosOS_Windows
	cp -r $(BUILD_DIR)/ArgosOS_Windows /mnt/c/Users/Public/
	@echo "Instalador: C:\\Users\\Public\\ArgosOS_Windows\\Instalar_ArgosOS.bat"
	@echo "Copiado a Windows: C:\\Users\\Public\\argos_os.iso"
	@echo "Pasarela: abre C:\\Users\\Public\\argos_nube\\iniciar_pasarela.bat"

# Carpeta lista para llevar a cualquier PC con Windows (instalador de un clic):
# build/ArgosOS_Windows/ y build/ArgosOS_Windows.zip
PAQUETE := $(BUILD_DIR)/ArgosOS_Windows
paquete: $(ISO)
	rm -rf $(PAQUETE) $(PAQUETE).zip
	mkdir -p $(PAQUETE)
	cp $(ISO) nube/argos_scholar_gateway.py nube/windows/Instalar_ArgosOS.bat \
	   nube/windows/instalar_argos.ps1 nube/windows/LEEME.txt nube/iniciar_pasarela.bat \
	   nube/windows/Activar_servidor_web.bat nube/windows/activar_servidor_web.ps1 $(PAQUETE)/
	cd $(BUILD_DIR) && zip -qr ArgosOS_Windows.zip ArgosOS_Windows
	@echo "Listo: $(PAQUETE).zip (descomprimir y doble clic en Instalar_ArgosOS.bat)"

clean:
	rm -rf $(BUILD_DIR)

-include $(OBJS:.o=.d)
