# ==========================================================================
#  ARGOS OS - Activar el servidor web en TODAS tus máquinas virtuales
#
#  Instalar_ArgosOS.bat ya lo hace en la máquina "ArgosOS". Este script es
#  para tus otras máquinas (por ejemplo "Proyecto SO"): a cada máquina con
#  red NAT le agrega la regla de reenvío de puertos
#      127.0.0.1:47880 (Windows)  ->  puerto 80 (ArgosOS)
#  Funciona con la máquina apagada o encendida. Se puede repetir sin problema.
# ==========================================================================
$ErrorActionPreference = 'Stop'
$ReglaWeb = 'argos-web,tcp,127.0.0.1,47880,,80'

$VBox = $null
foreach ($d in @($env:VBOX_MSI_INSTALL_PATH, $env:VBOX_INSTALL_PATH, "$env:ProgramFiles\Oracle\VirtualBox")) {
    if ($d -and (Test-Path (Join-Path $d 'VBoxManage.exe'))) { $VBox = Join-Path $d 'VBoxManage.exe'; break }
}
if (-not $VBox) { throw "No encontré VirtualBox (VBoxManage.exe). ¿Está instalado?" }

$lista = & $VBox list vms
$hechas = 0
foreach ($linea in $lista) {
    if ($linea -notmatch '^"(.+)" \{') { continue }
    $vm = $Matches[1]
    $info = & $VBox showvminfo $vm --machinereadable
    $nic1 = ($info | Select-String '^nic1=') -replace '.*="?([^"]*)"?', '$1'
    $estado = ($info | Select-String '^VMState=') -replace '.*="?([^"]*)"?', '$1'
    if ($nic1 -ne 'nat') {
        Write-Host "  - $vm : su red no es NAT ($nic1), se deja igual" -ForegroundColor DarkGray
        continue
    }
    if ($estado -eq 'running') {
        try { & $VBox controlvm $vm natpf1 delete argos-web 2>$null | Out-Null } catch {}
        try { & $VBox controlvm $vm natpf1 $ReglaWeb 2>$null | Out-Null } catch {}
    } else {
        try { & $VBox modifyvm $vm --natpf1 delete argos-web 2>$null | Out-Null } catch {}
        try { & $VBox modifyvm $vm --natpf1 $ReglaWeb 2>$null | Out-Null } catch {}
    }
    Write-Host "  + $vm : listo (47880 de Windows -> 80 de ArgosOS)" -ForegroundColor Green
    $hechas++
}
Write-Host ""
if ($hechas -eq 0) { Write-Host "No encontré máquinas con red NAT." -ForegroundColor Yellow }
else {
    Write-Host "Ahora, en ArgosOS: Internet -> 7 (Servidor Web)." -ForegroundColor Cyan
    Write-Host "Y en tu navegador de Windows: http://localhost:47880/Prueba.html" -ForegroundColor Cyan
    Write-Host "(Si tienes dos máquinas encendidas a la vez, solo la primera recibe las visitas.)" -ForegroundColor DarkGray
}
