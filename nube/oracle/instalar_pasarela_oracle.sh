#!/bin/bash
# ==========================================================================
#  ARGOS OS - Instalar la pasarela de Internet en Oracle Cloud (Ubuntu)
#
#  Este script se pega en "cloud-init" al crear el servidor (instancia) en
#  Oracle Cloud. Oracle lo ejecuta solo, como administrador, la primera vez
#  que el servidor arranca. Deja todo listo para que la pasarela funcione
#  siempre en el puerto 80 (HTTP simple, que es lo que entiende ARGOS):
#
#    1. Crea 1 GB de memoria de intercambio (swap), porque el servidor
#       gratis solo tiene 1 GB de RAM y ffmpeg necesita un poco más a veces.
#    2. Instala Python, Pillow (imágenes), ffmpeg (video), yt-dlp y deno (YouTube).
#    3. Abre el puerto 80 en el firewall interno de Ubuntu.
#    4. Crea el servicio "argos-pasarela" que arranca solo al encender el
#       servidor y se reinicia si se cae.
#
#  Lo único que falta después es copiar argos_scholar_gateway.py a
#  /home/ubuntu/ (con scp). El servicio lo detecta y arranca en ~10 s.
#  También se puede ejecutar a mano:  sudo bash instalar_pasarela_oracle.sh
# ==========================================================================
exec > /var/log/argos-instalacion.log 2>&1   # registro para revisar errores
set -x

# --- 1) Swap de 1 GB (solo si no existe) ---------------------------------
if [ ! -f /swapfile ]; then
    fallocate -l 1G /swapfile || dd if=/dev/zero of=/swapfile bs=1M count=1024
    chmod 600 /swapfile
    mkswap /swapfile
    swapon /swapfile
    echo '/swapfile none swap sw 0 0' >> /etc/fstab
fi

# --- 2) Programas que usa la pasarela ------------------------------------
export DEBIAN_FRONTEND=noninteractive
apt-get update
apt-get install -y python3 python3-venv ffmpeg curl iptables-persistent
# Entorno de Python propio con Pillow, yt-dlp (+ su parte de JavaScript) y deno,
# el motor de JavaScript que YouTube exige a yt-dlp. Se actualiza cada día.
python3 -m venv /opt/argos
/opt/argos/bin/pip install --upgrade pip pillow "yt-dlp[default]" deno pypdf
echo '0 4 * * * root /opt/argos/bin/pip install -q --upgrade "yt-dlp[default]" deno' > /etc/cron.d/argos-ytdlp

# --- 3) Abrir el puerto 80 en el firewall de Ubuntu ----------------------
# Las imágenes de Oracle traen reglas que rechazan todo salvo SSH (22).
iptables -C INPUT -p tcp --dport 80 -j ACCEPT 2>/dev/null || \
    iptables -I INPUT 1 -p tcp --dport 80 -j ACCEPT
netfilter-persistent save

# --- 4) Servicio que mantiene la pasarela encendida ----------------------
cat > /etc/systemd/system/argos-pasarela.service <<'SERVICIO'
[Unit]
Description=Pasarela de Internet de ARGOS OS (Google Académico y YouTube)
After=network-online.target
Wants=network-online.target
# Sin límite de reintentos: espera hasta que se copie el archivo .py
StartLimitIntervalSec=0

[Service]
User=ubuntu
WorkingDirectory=/home/ubuntu
Environment=PORT=80
Environment=PYTHONUNBUFFERED=1
# Permite usar el puerto 80 sin ser administrador
AmbientCapabilities=CAP_NET_BIND_SERVICE
ExecStart=/opt/argos/bin/python -u /home/ubuntu/argos_scholar_gateway.py
Restart=always
RestartSec=10

[Install]
WantedBy=multi-user.target
SERVICIO

systemctl daemon-reload
systemctl enable --now argos-pasarela.service
echo "ARGOS: instalación terminada" > /home/ubuntu/ARGOS_LISTO.txt
