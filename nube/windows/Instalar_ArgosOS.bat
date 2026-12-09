@echo off
REM ==========================================================================
REM  ARGOS OS - Instalador de un clic
REM  Doble clic aqui. Instala la pasarela de Internet (con arranque automatico)
REM  y crea/abre la maquina virtual ArgosOS en VirtualBox.
REM  Toda la logica esta en instalar_argos.ps1 (PowerShell), en esta carpeta.
REM ==========================================================================
chcp 65001 >nul
title Instalador de ARGOS OS
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0instalar_argos.ps1"
if errorlevel 1 (
    echo.
    echo  Algo fallo. Lee el mensaje en rojo de arriba o enviale una captura a tu ayudante.
)
echo.
pause
