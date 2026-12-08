@echo off
REM ==========================================================================
REM  ARGOS OS - Encender la pasarela de Internet en Windows
REM
REM  ARGOS no tiene HTTPS, asi que no puede entrar directo a Google Academico
REM  ni a YouTube. Esta pasarela (argos_scholar_gateway.py) corre en tu PC,
REM  recibe los pedidos de ARGOS por HTTP en el puerto 8080 y los reenvia por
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
echo Revisando librerias (Pillow y yt-dlp)...
%PY% -m pip install --quiet --disable-pip-version-check pillow yt-dlp

REM 3) Avisar si falta ffmpeg (sin el, YouTube usa capturas en lugar de video)
where ffmpeg >nul 2>nul || echo Aviso: falta ffmpeg. Para video fluido instala con: winget install ffmpeg

REM 4) Encender la pasarela en el puerto 8080
echo.
echo  Pasarela de ARGOS encendida. Deja esta ventana abierta.
echo  En ARGOS ve a Internet -^> 5. Verificar conexion.
echo.
set PORT=8080
%PY% argos_scholar_gateway.py
pause
