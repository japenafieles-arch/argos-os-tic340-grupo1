@echo off
REM ==========================================================================
REM  ARGOS OS - Encender la pasarela de Internet en Windows
REM
REM  ARGOS no tiene HTTPS, asi que no puede entrar directo a Google Academico
REM  ni a YouTube. Esta pasarela (argos_scholar_gateway.py) corre en tu PC,
REM  recibe los pedidos de ARGOS por HTTP en el puerto 47810 y los reenvia por
REM  HTTPS. En VirtualBox (red NAT) ARGOS ve a tu PC como 10.0.2.2.
REM
REM  Uso: doble clic en este archivo y dejar la ventana abierta mientras
REM  usas ARGOS. Para apagarla, cierra la ventana o pulsa Ctrl+C.
REM ==========================================================================
chcp 65001 >nul
set PYTHONIOENCODING=utf-8
cd /d "%~dp0"

REM 1) Buscar Python (primero el lanzador "py", luego "python")
set PY=
where py >nul 2>nul && set PY=py -3
if not defined PY (where python >nul 2>nul && set PY=python)
if not defined PY (
    echo.
    echo  No se encontro Python en este PC.
    echo  Instalalo desde https://www.python.org/downloads/
    echo  ^(marca la casilla "Add python.exe to PATH"^) y vuelve a abrir este archivo.
    echo.
    pause
    exit /b 1
)

REM 2) Instalar las librerias para YouTube (solo la primera vez tarda)
echo Revisando librerias (Pillow, yt-dlp, deno y ffmpeg)...
%PY% -m pip install --user --quiet --disable-pip-version-check --upgrade pillow "yt-dlp[default]" deno imageio-ffmpeg pypdf

REM 3) Agregar al PATH la carpeta donde pip deja yt-dlp.exe (si no, la pasarela no lo ve)
for /f "usebackq delims=" %%i in (`%PY% -c "import sysconfig;print(sysconfig.get_path('scripts','nt_user'))"`) do set "PATH=%%i;%PATH%"

REM 4) Encender la pasarela en el puerto 47810 (o 47811/47812 si esta ocupado), solo para este PC (127.0.0.1):
REM    VirtualBox en NAT llega por 10.0.2.2 y Windows no muestra aviso de firewall.
REM    Si usas VirtualBox 7, la VM debe tener activado "localhost reachable":
REM    VBoxManage modifyvm "NOMBRE_DE_TU_VM" --nat-localhostreachable1 on
echo.
echo  Pasarela de ARGOS encendida. Deja esta ventana abierta.
echo  En ARGOS ve a Internet -^> 6. Verificar conexion.
echo.
set PORT=47810
set ARGOS_HOST=127.0.0.1
REM Cerrar una pasarela vieja que siga encendida (si no, la nueva no arranca)
powershell -NoProfile -Command "Get-CimInstance Win32_Process | Where-Object { $_.CommandLine -like '*argos_scholar_gateway*' } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force }" >nul 2>nul
%PY% argos_scholar_gateway.py
pause
