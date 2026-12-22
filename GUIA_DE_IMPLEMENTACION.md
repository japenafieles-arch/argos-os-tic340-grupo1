# Guía práctica de implementación de ArgosOS

Esta guía explica cómo poner en marcha ArgosOS en un colegio, un grupo barrial
o una casa comunal. No hace falta saber programar para seguir los pasos 1 a 6.

ArgosOS funciona **dentro de una máquina virtual**: no borra ni cambia el
Windows de la computadora.

## 1. Qué se necesita

| Requisito | Detalle |
|---|---|
| Computadora | Windows 10 u 11 |
| Memoria para ArgosOS | 256 MB (es lo que asigna el instalador) |
| Disco para los archivos | 64 MB (el instalador crea el disco virtual) |
| VirtualBox | Si falta, el instalador intenta instalarlo |
| Internet | Para la instalación y para las funciones de red; el resto funciona sin conexión |

## 2. Qué descargar

Los dos archivos están en la carpeta [`descargas/`](descargas/):

- **[ArgosOS_Windows.zip](descargas/ArgosOS_Windows.zip)**: la opción
  recomendada. Trae el instalador, la pasarela de Internet y la ISO.
- **[argos_os.iso](descargas/argos_os.iso)**: solo el sistema, para quien
  prefiera crear la máquina virtual a mano.

En GitHub, abre el archivo y pulsa el botón de descarga (*Download raw file*).

## 3. Instalación con un clic (recomendada)

1. Descomprime `ArgosOS_Windows.zip`. No lo abras desde dentro del zip.
2. Haz doble clic en `Instalar_ArgosOS.bat`.
3. Espera a que termine. La primera vez descarga unos 100 MB de librerías, y
   Windows puede pedir permiso para instalar VirtualBox.
4. ArgosOS se abre solo. Las siguientes veces, abre VirtualBox y arranca la
   máquina "ArgosOS".

El instalador se puede ejecutar de nuevo si algo falla: salta lo que ya está
hecho. Para actualizar, apaga la máquina y ejecútalo con la ISO nueva en la
misma carpeta; los archivos guardados se conservan.

## 4. Instalación a mano (alternativa)

Crea en VirtualBox una máquina nueva con estos valores:

| Opción | Valor |
|---|---|
| Tipo de sistema | Other / Other-Unknown (32 bits), sin EFI |
| Memoria | 256 MB |
| Disco | 64 MB, en el controlador **IDE**, canal primario maestro |
| Unidad óptica | `argos_os.iso`, en el canal IDE secundario |
| Red | NAT, adaptador **Intel PRO/1000 MT Desktop (82540EM)** |

Así ArgosOS ya funciona sin Internet. Para usar Internet, descomprime
`ArgosOS_Windows.zip`, abre `iniciar_pasarela.bat` (necesita Python 3) y deja
esa ventana abierta. En VirtualBox 7 hay que permitir además el acceso al PC.
Con la máquina apagada, en PowerShell (cambia NOMBRE):

```
& "C:\Program Files\Oracle\VirtualBox\VBoxManage.exe" modifyvm "NOMBRE" --nat-localhostreachable1 on
```

## 5. Primer uso

1. Elige un usuario:

   | Usuario | Clave inicial | Para quién |
   |---|---|---|
   | `admin` | `argos` | La persona encargada |
   | `usuario` | `1234` | Uso diario |
   | `invitado` | (sin clave) | Visitas |

2. La primera vez aparece un tutorial. Para repetirlo: Ajustes → 7.
3. En el menú, muévete con las flechas y abre con Enter. También sirven las
   teclas que se ven junto a cada ícono (1 a 9, B, D y P).
4. Guarda con el ícono **Guardar** y apaga desde **Salir / Apagar**, no
   cerrando la ventana de golpe.

Para crear más usuarios: Salir / Apagar → 1. Cambiar / Crear usuario.

Las claves iniciales son públicas porque están en esta guía, y ArgosOS guarda
las claves sin cifrar. No uses una clave personal ni guardes datos delicados.

![Menú principal de ArgosOS](capturas/m1_menu_12_iconos.png)

## 6. Comprobar que todo funciona

| Prueba | Cómo hacerla | Resultado esperado |
|---|---|---|
| Archivos | Crea un archivo, guárdalo, reinicia y vuelve a abrirlo | El texto sigue ahí |
| Internet | Internet → 6. Verificar conexión | Los cuatro pasos salen bien |
| Servidor web | Internet → 7, tecla N para crear el ejemplo; en Windows abre `http://localhost:47880/Prueba.html` | Se ve la página |
| Pasar archivos | Con el servidor encendido, abre `http://localhost:47880/subir` | El archivo de texto (hasta 32 KB) llega a ArgosOS |

## 7. Uso con un grupo

1. Instala y comprueba (paso 6) cada computadora **antes** de la sesión.
2. Empieza con el tutorial y una tarea corta: crear un archivo, escribir en él,
   guardarlo y volver a abrirlo.
3. Sigue con una actividad: el conversor de unidades, la base de datos
   (Aplicaciones → 5) o una búsqueda en Internet.
4. Quien quiera aprender comandos puede abrir **Consola** y escribir `ayuda`.
   Con `menu` se vuelve al menú de íconos.
5. Anota qué costó entender y qué falló, para mejorar la siguiente sesión.

## 8. Problemas frecuentes

| Problema | Solución |
|---|---|
| La pasarela no responde | Ejecuta otra vez `Instalar_ArgosOS.bat` con la máquina apagada. Si la creaste a mano, revisa el paso 4 |
| No encuentra la tarjeta de red | Cambia el adaptador a Intel PRO/1000 MT Desktop |
| Los archivos no se conservan | Revisa que la máquina tenga el disco de 64 MB en el controlador IDE |
| `localhost:47880` no abre | Enciende el servidor en ArgosOS (Internet → 7). Si la máquina es tuya, ejecuta `Activar_servidor_web.bat` |
| Una página pide captcha | ArgosOS no los resuelve; prueba con otra página |

Para quitar la pasarela del arranque de Windows: Win+R, escribe
`shell:startup` y borra `ArgosOS Pasarela.vbs`.

## 9. Compilar desde el código (opcional)

En Ubuntu o WSL:

```
sudo apt install -y build-essential gcc-multilib grub-pc-bin grub-common xorriso mtools zip
make            # crea build/argos_os.iso
make paquete    # crea build/ArgosOS_Windows.zip
```

La estructura del código y cada mejora se explican en el [README](README.md).

## 10. Alcance de las pruebas

Las mejoras 14 a 17 (512 archivos, deshacer en el editor, subir archivos desde
Windows y multitarea) se probaron en el emulador QEMU. **Todavía no se han
probado en VirtualBox ni en un Windows real**, así que conviene hacer las
comprobaciones del paso 6 antes de usar ArgosOS con un grupo.
