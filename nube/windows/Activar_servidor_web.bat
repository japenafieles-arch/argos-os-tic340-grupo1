@echo off
REM ==========================================================================
REM  ARGOS OS - Servidor web: reenvio de puertos en tus maquinas virtuales
REM  Doble clic aqui para poder abrir en Windows las paginas guardadas en
REM  ArgosOS: http://localhost:47880/Prueba.html
REM  (El instalador ya lo hace en la maquina "ArgosOS"; esto sirve para las demas.)
REM ==========================================================================
chcp 65001 >nul
title ArgosOS - Activar servidor web
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0activar_servidor_web.ps1"
echo.
pause
