# Pasarela de ARGOS en Oracle Cloud (gratis y siempre encendida)

ARGOS no tiene HTTPS, así que usa una pasarela (`argos_scholar_gateway.py`)
que recibe pedidos HTTP simples y entra a Google Académico y YouTube por HTTPS.
Si la pasarela está en Oracle Cloud, la ISO funciona sola en cualquier PC.

## 1. Crear el servidor
Oracle Cloud → menú ☰ → **Compute → Instances → Create instance**:

- **Name:** `argos-pasarela`
- **Image:** *Change image* → **Canonical Ubuntu 24.04**
- **Shape:** *Change shape* → **VM.Standard.E2.1.Micro** (dice *Always Free-eligible*)
- **Networking:** crear red nueva (VCN) con subred pública y
  **Assign a public IPv4 address** activado
- **Add SSH keys:** *Generate a key pair for me* → **Save private key** (se descarga un `.key`)
- **Show advanced options → Management → Initialization script:**
  *Choose cloud-init script file* → `instalar_pasarela_oracle.sh`
- **Create**. Copia la **Public IP address** cuando aparezca.

## 2. Abrir el puerto 80
En la página de la instancia: enlace de la **Subnet** → **Security** (Security Lists)
→ **Default Security List** → **Add Ingress Rules**:
Source CIDR `0.0.0.0/0`, IP Protocol `TCP`, Destination Port Range `80` → **Add**.

## 3. Copiar la pasarela (espera 5 minutos tras crear el servidor)
En PowerShell, dentro de la carpeta donde están el `.key` y el `.py`:

```
scp -i .\ssh-key-XXXX.key .\argos_scholar_gateway.py ubuntu@IP_PUBLICA:/home/ubuntu/
```

Responde `yes` la primera vez. Si sale *UNPROTECTED PRIVATE KEY FILE*:

```
icacls .\ssh-key-XXXX.key /inheritance:r /grant:r "$($env:USERNAME):R"
```

## 4. Comprobar
Abre en el navegador `http://IP_PUBLICA/health`. Debe decir `OK ARGOS-GATEWAY`.

## 5. Compilar la ISO con esa pasarela
```
make clean && make SCHOLAR_HOST=IP_PUBLICA
```
La ISO usa Oracle por defecto; si Oracle no responde, prueba sola la pasarela del PC.

## Si algo falla
Entra por SSH (`ssh -i .\ssh-key-XXXX.key ubuntu@IP_PUBLICA`) y revisa:
`cat /var/log/argos-instalacion.log` y `systemctl status argos-pasarela`.
Oracle puede borrar servidores gratis que pasen 7 días casi sin uso; si pasa,
se repite esta guía y se cambia la IP en ARGOS con `scholar gw NUEVA_IP`.
