# ==========================================================================
#  ARGOS OS - Instalador de un clic para Windows
#
#  Lo abre "Instalar_ArgosOS.bat". Deja todo listo en este PC:
#    1. Python 3 (lo descarga e instala solo para tu usuario si falta)
#    2. Librerías de la pasarela: Pillow y yt-dlp (y ffmpeg si se puede)
#    3. La pasarela de Internet, que se enciende sola y oculta al iniciar
#       Windows (carpeta "Inicio" del usuario)
#    4. La máquina virtual "ArgosOS" en VirtualBox: red NAT con tarjeta
#       Intel PRO/1000, disco de 64 MB para tus archivos y la ISO puesta
#    5. Abre la máquina virtual
#    Además (Módulo 11) reenvía el puerto 47880 de Windows al puerto 80 de
#    ArgosOS, para abrir en el navegador las páginas .html guardadas en
#    ArgosOS: http://localhost:47880/Prueba.html
#
#  Se puede ejecutar las veces que quieras: si algo ya está hecho, lo salta.
#  Al ejecutarlo de nuevo con una ISO nueva, la máquina usa la ISO nueva.
#  No necesita permisos de administrador (salvo para instalar VirtualBox).
# ==========================================================================
$ErrorActionPreference = 'Stop'
$ProgressPreference    = 'SilentlyContinue'   # descargas más rápidas

$Origen  = $PSScriptRoot                                  # carpeta del instalador
$Destino = Join-Path $env:LOCALAPPDATA 'ArgosOS'          # donde queda instalado
$NombreVM = 'ArgosOS'
$PythonUrl = 'https://www.python.org/ftp/python/3.12.8/python-3.12.8-amd64.exe'

function Paso($texto) { Write-Host ""; Write-Host "==> $texto" -ForegroundColor Cyan }
function Bien($texto) { Write-Host "    $texto" -ForegroundColor Green }
function Aviso($texto) { Write-Host "    $texto" -ForegroundColor Yellow }

New-Item -ItemType Directory -Force -Path $Destino | Out-Null

# --------------------------------------------------------------------------
# 1) Python
# --------------------------------------------------------------------------
# Devuelve la ruta de python.exe si hay un Python 3 que funcione, o $null.
# (Ojo: "python" puede ser el atajo falso de la Microsoft Store, por eso se
#  prueba ejecutándolo y no solo buscándolo.)
function Buscar-Python {
    $candidatos = @()
    $candidatos += Get-ChildItem "$env:LOCALAPPDATA\Programs\Python\Python3*\python.exe" -ErrorAction SilentlyContinue |
                   Sort-Object FullName -Descending | ForEach-Object { $_.FullName }
    $candidatos += Get-ChildItem "$env:ProgramFiles\Python3*\python.exe" -ErrorAction SilentlyContinue |
                   ForEach-Object { $_.FullName }
    foreach ($exe in $candidatos) {
        try { & $exe -c "import sys" 2>$null; if ($LASTEXITCODE -eq 0) { return $exe } } catch {}
    }
    foreach ($cmd in @('py', 'python')) {
        try {
            if ($cmd -eq 'py') { $r = & py -3 -c "import sys;print(sys.executable)" 2>$null }
            else               { $r = & python -c "import sys;print(sys.executable)" 2>$null }
            if ($LASTEXITCODE -eq 0 -and $r) { return ($r | Select-Object -First 1).Trim() }
        } catch {}
    }
    return $null
}

Paso "1/5 Revisando Python..."
$Python = Buscar-Python
if (-not $Python) {
    Aviso "No hay Python. Descargándolo de python.org (unos 25 MB)..."
    $inst = Join-Path $env:TEMP 'python-instalador.exe'
    Invoke-WebRequest -Uri $PythonUrl -OutFile $inst -UseBasicParsing
    Aviso "Instalando Python solo para tu usuario (1-2 minutos)..."
    Start-Process -FilePath $inst -Wait -ArgumentList '/quiet', 'InstallAllUsers=0', 'PrependPath=1', 'Include_launcher=0', 'Include_test=0'
    $Python = Buscar-Python
    if (-not $Python) { throw "No se pudo instalar Python. Instálalo a mano desde https://www.python.org/downloads/" }
}
Bien "Python: $Python"

# --------------------------------------------------------------------------
# 2) Librerías para YouTube fluido (todas por pip, sin tocar el PATH):
#    Pillow (imágenes), yt-dlp[default] (enlaces de YouTube), deno (motor de
#    JavaScript que YouTube exige a yt-dlp) e imageio-ffmpeg (trae ffmpeg).
# --------------------------------------------------------------------------
Paso "2/5 Instalando librerías de la pasarela..."
Aviso "Descargando librerías (la primera vez son unos 100 MB, ten paciencia)..."
& $Python -m pip install --user --quiet --disable-pip-version-check --upgrade pillow "yt-dlp[default]" deno imageio-ffmpeg pypdf
if ($LASTEXITCODE -ne 0) { Aviso "pip tuvo un problema; YouTube podría verse como GIF. Vuelve a ejecutar el instalador." }
else { Bien "Pillow, yt-dlp, deno, ffmpeg y pypdf listos (YouTube y lector de PDF)" }

# --------------------------------------------------------------------------
# 3) Pasarela: copiarla y hacer que arranque sola y oculta con Windows
# --------------------------------------------------------------------------
Paso "3/5 Configurando la pasarela de Internet..."
Copy-Item (Join-Path $Origen 'argos_scholar_gateway.py') $Destino -Force
$Gateway = Join-Path $Destino 'argos_scholar_gateway.py'

# Script VBS que lanza Python sin ventana (WindowStyle 0 = oculta).
# ARGOS_HOST=127.0.0.1: solo escucha en este PC, así Windows no pide permiso
# en el firewall; VirtualBox en NAT llega a ella por 10.0.2.2.
# Carpeta donde pip deja yt-dlp.exe (Scripts del usuario) para que la pasarela lo encuentre
$Scripts = & $Python -c "import sysconfig;print(sysconfig.get_path('scripts','nt_user'))"
$vbs = @"
' ARGOS OS - enciende la pasarela de Internet sin mostrar ventanas
Set sh = CreateObject("WScript.Shell")
sh.Environment("Process")("ARGOS_HOST") = "127.0.0.1"
sh.Environment("Process")("PORT") = "47810"
sh.Environment("Process")("PATH") = "$Scripts;" & sh.Environment("Process")("PATH")
sh.CurrentDirectory = "$Destino"
sh.Run """$Python"" -u ""$Gateway""", 0, False
"@
$Lanzador = Join-Path $Destino 'pasarela_oculta.vbs'
Set-Content -Path $Lanzador -Value $vbs -Encoding Unicode

# Carpeta "Inicio" del usuario: todo lo que esté ahí se abre al iniciar sesión.
# En un Windows recién instalado esa carpeta puede no existir todavía y
# GetFolderPath('Startup') devuelve una cadena vacía: por eso se pide con la
# opción "Create" y, si aun así no sale, se arma la ruta a mano y se crea.
$Inicio = ''
try {
    $Inicio = [Environment]::GetFolderPath([Environment+SpecialFolder]::Startup,
                                           [Environment+SpecialFolderOption]::Create)
} catch {}
if ([string]::IsNullOrWhiteSpace($Inicio)) {
    $Inicio = Join-Path $env:APPDATA 'Microsoft\Windows\Start Menu\Programs\Startup'
}
$EnInicio = $false
try {
    New-Item -ItemType Directory -Force -Path $Inicio -ErrorAction Stop | Out-Null
    Copy-Item $Lanzador (Join-Path $Inicio 'ArgosOS Pasarela.vbs') -Force -ErrorAction Stop
    $EnInicio = $true
} catch {}
if (-not $EnInicio) {
    # Plan B: la lista "Run" del registro del usuario también abre programas al iniciar sesión
    try {
        Set-ItemProperty -Path 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run' `
            -Name 'ArgosOS Pasarela' -Value "wscript.exe `"$Lanzador`"" -ErrorAction Stop
        $EnInicio = $true
    } catch {}
}
if ($EnInicio) {
    Bien "Se encenderá sola cada vez que inicies Windows"
} else {
    Aviso "No se pudo poner la pasarela en el Inicio de Windows."
    Aviso "Cada vez que prendas el PC, abre: $Lanzador"
}

# ¿Ya está encendida? Si no, encenderla ahora
# Devuelve el puerto donde responde una pasarela de ARGOS (47810-47812), o $null.
# Se exige que /health diga "ARGOS": otro programa podría usar el mismo puerto.
function Pasarela-Activa {
    foreach ($p in 47810, 47811, 47812) {
        try {
            $r = Invoke-WebRequest -Uri "http://127.0.0.1:$p/health" -UseBasicParsing -TimeoutSec 2
            if ($r.StatusCode -eq 200 -and $r.Content -match 'ARGOS') { return $p }
        } catch {}
    }
    return $null
}
# Si ya hay una pasarela VIEJA encendida (de una instalación anterior), cerrarla:
# la nueva no arranca mientras otra ocupe el puerto, y seguiría corriendo la vieja.
$viejas = Get-CimInstance Win32_Process -ErrorAction SilentlyContinue |
    Where-Object { $_.CommandLine -like '*argos_scholar_gateway*' }
foreach ($proc in $viejas) {
    Stop-Process -Id $proc.ProcessId -Force -ErrorAction SilentlyContinue
}
if ($viejas) {
    Bien "Se cerró la pasarela anterior para usar la versión nueva"
    Start-Sleep -Seconds 2
}
if (-not (Pasarela-Activa)) {
    Start-Process -FilePath 'wscript.exe' -ArgumentList "`"$Lanzador`""
    for ($i = 0; $i -lt 15 -and -not (Pasarela-Activa); $i++) { Start-Sleep -Seconds 1 }
}
$PuertoGw = Pasarela-Activa
if ($PuertoGw) { Bien "Pasarela encendida en http://127.0.0.1:$PuertoGw" }
else { Aviso "La pasarela no respondió todavía; ArgosOS lo volverá a intentar." }

# --------------------------------------------------------------------------
# 4) VirtualBox: crear (o actualizar) la máquina virtual ArgosOS
# --------------------------------------------------------------------------
Paso "4/5 Preparando la máquina virtual en VirtualBox..."
$VBox = $null
foreach ($d in @($env:VBOX_MSI_INSTALL_PATH, $env:VBOX_INSTALL_PATH, "$env:ProgramFiles\Oracle\VirtualBox")) {
    if ($d -and (Test-Path (Join-Path $d 'VBoxManage.exe'))) { $VBox = Join-Path $d 'VBoxManage.exe'; break }
}
if (-not $VBox) {
    Aviso "VirtualBox no está instalado."
    if (Get-Command winget -ErrorAction SilentlyContinue) {
        Aviso "Instalándolo (Windows pedirá permiso de administrador)..."
        winget install -e --id Oracle.VirtualBox --accept-package-agreements --accept-source-agreements | Out-Null
        if (Test-Path "$env:ProgramFiles\Oracle\VirtualBox\VBoxManage.exe") { $VBox = "$env:ProgramFiles\Oracle\VirtualBox\VBoxManage.exe" }
    }
    if (-not $VBox) {
        Start-Process 'https://www.virtualbox.org/wiki/Downloads'
        throw "Instala VirtualBox y vuelve a abrir Instalar_ArgosOS.bat"
    }
}

# La ISO se copia a la carpeta de instalación (así la carpeta del USB se puede quitar)
$IsoOrigen = Join-Path $Origen 'argos_os.iso'
$Iso = Join-Path $Destino 'argos_os.iso'

# VirtualBox 7 trae apagado por defecto que la VM llegue a los programas del PC
# (127.0.0.1) usando la dirección 10.0.2.2. La pasarela está justo ahí, así que
# hay que encenderlo. En VirtualBox 6 esta opción no existe (ya venía permitido).
function Permitir-Localhost($vm) {
    try { & $VBox modifyvm $vm --nat-localhostreachable1 on 2>$null | Out-Null } catch {}
}

# Módulo 11 (servidor web): reenvío de puertos de VirtualBox.
# La VM está detrás del NAT de VirtualBox (IP 10.0.2.15), así que Windows no
# la ve directamente. Esta regla hace que lo que llegue a 127.0.0.1:47880 en
# Windows pase al puerto 80 de ArgosOS, donde escucha su servidor web.
#   regla = nombre, protocolo, IP de Windows, puerto de Windows, IP de la VM (vacía = la suya), puerto de la VM
$ReglaWeb = 'argos-web,tcp,127.0.0.1,47880,,80'
function Activar-ServidorWeb($vm, $encendida) {
    # Se borra la regla vieja (si existe) y se crea de nuevo; así se puede repetir sin error
    if ($encendida) {
        try { & $VBox controlvm $vm natpf1 delete argos-web 2>$null | Out-Null } catch {}
        try { & $VBox controlvm $vm natpf1 $ReglaWeb 2>$null | Out-Null } catch {}
    } else {
        try { & $VBox modifyvm $vm --natpf1 delete argos-web 2>$null | Out-Null } catch {}
        try { & $VBox modifyvm $vm --natpf1 $ReglaWeb 2>$null | Out-Null } catch {}
    }
}

# ¿Existe ya una VM con ese nombre creada por este instalador?
$vms = & $VBox list vms
$existe = [bool]($vms | Where-Object { $_ -like "`"$NombreVM`" *" })
if ($existe) {
    $marca = & $VBox getextradata $NombreVM 'argos/instalador'
    if ($marca -notmatch 'si') {
        # Es una VM tuya hecha a mano: no se toca, se crea otra con otro nombre
        $NombreVM = 'ArgosOS (instalador)'
        $existe = [bool]($vms | Where-Object { $_ -like "`"$NombreVM`" *" })
    }
}

if ($existe) {
    $estado = (& $VBox showvminfo $NombreVM --machinereadable | Select-String '^VMState=') -replace '.*="?([^"]*)"?', '$1'
    if ($estado -eq 'running') {
        Aviso "La máquina '$NombreVM' ya está abierta. Ciérrala y vuelve a ejecutar el instalador para cambiar la ISO."
        Activar-ServidorWeb $NombreVM $true
    } else {
        Copy-Item $IsoOrigen $Iso -Force
        & $VBox storageattach $NombreVM --storagectl 'IDE' --port 1 --device 0 --type dvddrive --medium $Iso | Out-Null
        Permitir-Localhost $NombreVM
        Activar-ServidorWeb $NombreVM $false
        Bien "Máquina '$NombreVM' actualizada con la ISO nueva"
    }
} else {
    Copy-Item $IsoOrigen $Iso -Force
    & $VBox createvm --name $NombreVM --ostype Other --register | Out-Null
    & $VBox setextradata $NombreVM 'argos/instalador' 'si'
    # 256 MB de RAM, red NAT con Intel PRO/1000 MT Desktop (82540EM), que es la que ArgosOS reconoce
    & $VBox modifyvm $NombreVM --memory 256 --vram 16 --cpus 1 --nic1 nat --nictype1 82540EM --cableconnected1 on --boot1 dvd --boot2 disk --boot3 none --boot4 none
    & $VBox storagectl $NombreVM --name 'IDE' --add ide --controller PIIX4
    # Disco de 64 MB donde TIC340FS guarda tus archivos (canal primario, maestro)
    $Disco = Join-Path $Destino 'argos_disco.vdi'
    if (-not (Test-Path $Disco)) { & $VBox createmedium disk --filename $Disco --size 64 --format VDI | Out-Null }
    & $VBox storageattach $NombreVM --storagectl 'IDE' --port 0 --device 0 --type hdd --medium $Disco
    # La ISO en el canal secundario
    & $VBox storageattach $NombreVM --storagectl 'IDE' --port 1 --device 0 --type dvddrive --medium $Iso
    Permitir-Localhost $NombreVM
    Activar-ServidorWeb $NombreVM $false
    Bien "Máquina '$NombreVM' creada (red NAT + Intel PRO/1000, disco de 64 MB)"
}

Bien "Servidor web: http://localhost:47880 de Windows -> puerto 80 de ArgosOS"
# Si otro programa ya usa el 47880, VirtualBox no puede tomarlo: avisar
$ocupado = Get-NetTCPConnection -LocalPort 47880 -State Listen -ErrorAction SilentlyContinue |
    Where-Object { (Get-Process -Id $_.OwningProcess -ErrorAction SilentlyContinue).ProcessName -notmatch 'VirtualBox|VBox' }
if ($ocupado) { Aviso "Ojo: otro programa ya usa el puerto 47880; el servidor web de ArgosOS no se verá en Windows hasta cerrarlo." }

# --------------------------------------------------------------------------
# 5) Abrir ArgosOS
# --------------------------------------------------------------------------
Paso "5/5 Abriendo ArgosOS..."
& $VBox startvm $NombreVM | Out-Null
Bien "¡Listo! En ArgosOS entra a Internet -> 6 (Verificar conexión) para comprobar la conexión."
Bien "Servidor web: en ArgosOS entra a Internet -> 7 y abre en Windows http://localhost:47880/Prueba.html"
Write-Host ""
Write-Host "La próxima vez solo abre la máquina '$NombreVM' en VirtualBox." -ForegroundColor White
