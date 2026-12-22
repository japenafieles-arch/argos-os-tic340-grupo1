#!/usr/bin/env python3
"""
ARGOS OS - Pasarela Internet v4.3 (Paginación Completa + YouTube HD 16:9 DAC)
---------------------------------------------------------------------------
Servicio multiusuario HTTP -> HTTPS para ARGOS OS (Tecnológico Universitario Argos).
- /health                   : Estado de la pasarela
- /search?q=<tema>&n=6      : Búsqueda en Google Académico (OpenAlex/Crossref fallback)
- /yt/search?q=<tema>&n=6   : Búsqueda real en YouTube (ytInitialData + Piped)
- /yt/batch?v=<id>&start=0&count=6 :
    * Streaming continuo en 1 solo proceso ffmpeg (sin seeks ni pausas a los 5 s)
    * Relación de aspecto 16:9 exacta en 64x36 píxeles (medios bloques VGA ▀ en 64x18)
    * Paleta VGA DAC personalizada de 16 colores por escena + dithering ordenado Bayer 2x2
    * Respaldo automático: Storyboard completo de YouTube -> Capturas HD -> Demos 6 FPS
"""

import html
import io
import json
import math
import os
import re
import shutil
import socket
import ssl
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
from collections import OrderedDict
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

try:
    from PIL import Image, ImageEnhance
    HAS_PIL = True
except Exception:
    HAS_PIL = False

# ---------------------------------------------------------------------------
# Herramientas para el video fluido de YouTube (Nivel 1: stream real a 12 FPS)
#   - yt-dlp : obtiene el enlace del video. Desde 2025 YouTube exige además un
#              motor de JavaScript (deno) para descifrar los enlaces.
#   - ffmpeg : decodifica el video a 64x36 píxeles.
# Si falta cualquiera de las tres, la pasarela cae al "storyboard" de YouTube
# (miniaturas sueltas a 3 FPS), que se ve como un GIF.
# Se buscan primero en el PATH y si no, en los paquetes de pip, así funciona
# en Windows sin tocar variables de entorno.
# ---------------------------------------------------------------------------
import importlib.util
import sysconfig


def _carpetas_scripts():
    """Carpetas donde pip deja los programas (yt-dlp.exe, deno.exe, ...)."""
    out = []
    for esquema in (None, "nt_user", "posix_user"):
        try:
            d = sysconfig.get_path("scripts", esquema) if esquema else sysconfig.get_path("scripts")
            if d and os.path.isdir(d) and d not in out:
                out.append(d)
        except Exception:
            pass
    return out


def _buscar_programa(nombre):
    ruta = shutil.which(nombre)
    if ruta:
        return ruta
    for d in _carpetas_scripts():
        ruta = shutil.which(nombre, path=d)
        if ruta:
            return ruta
    return None


def _buscar_ytdlp():
    ruta = _buscar_programa("yt-dlp")
    if ruta:
        return [ruta]
    if importlib.util.find_spec("yt_dlp") is not None:     # instalado con pip
        return [sys.executable, "-m", "yt_dlp"]
    return None


def _buscar_ffmpeg():
    ruta = _buscar_programa("ffmpeg")
    if ruta:
        return ruta
    try:                                                   # pip install imageio-ffmpeg
        import imageio_ffmpeg
        return imageio_ffmpeg.get_ffmpeg_exe()
    except Exception:
        return None


def _buscar_js():
    """Motor de JavaScript para yt-dlp. Si viene de pip (paquete "deno"), se
    añade su carpeta al PATH para que yt-dlp lo encuentre solo."""
    for nombre in ("deno", "node"):
        ruta = _buscar_programa(nombre)
        if ruta:
            break
    else:
        ruta = None
        try:
            import deno                                    # pip install deno
            ruta = deno.find_deno_bin()
        except Exception:
            pass
    if ruta:
        carpeta = os.path.dirname(ruta)
        if carpeta not in os.environ.get("PATH", "").split(os.pathsep):
            os.environ["PATH"] = carpeta + os.pathsep + os.environ.get("PATH", "")
    return ruta


YTDLP_CMD = _buscar_ytdlp()
FFMPEG_EXE = _buscar_ffmpeg()
JS_RUNTIME = _buscar_js()
HAS_FFMPEG = FFMPEG_EXE is not None
HAS_YTDLP = YTDLP_CMD is not None
HAS_JS = JS_RUNTIME is not None

# Dirección donde escucha. En Windows el instalador usa 127.0.0.1 (solo este PC):
# VirtualBox en NAT llega igual por 10.0.2.2 y Windows no muestra aviso del firewall.
HOST = os.environ.get("ARGOS_HOST", "0.0.0.0")
# Puerto 47810 por defecto (el 8080 suele estar ocupado por otros programas).
# Si está ocupado se prueba 47811 y 47812: ARGOS busca la pasarela en esos tres.
PORT = int(os.environ.get("PORT", "47810"))
PUERTOS_RESPALDO = [47810, 47811, 47812]
MAX_RESULTS = 6
TIMEOUT_SCHOLAR = 5
TIMEOUT_API = 7
CACHE_TTL_SEG = 600
CACHE_MAX_ITEMS = 200

# Geometria exacta 16:9 en consola VGA 80x25 con medios bloques (64 cols x 18 filas = 64x36 pixeles)
YT_W = 64
YT_H = 18
YT_PH = YT_H * 2  # 36 pixeles verticales
WIN_SEC = 6
WIN_FPS = 15                    # 15 cuadros por segundo (ARGOS precarga el tramo siguiente)
WIN_FRAMES = WIN_SEC * WIN_FPS  # 30 frames por ventana
MAX_VIDEO_SEC = 4 * 3600        # Hasta 4 horas por video (antes 10 min: los videos largos se cortaban)

_cache = {}
_cache_lock = threading.Lock()
_yt_search_cache = {}
_yt_meta_cache = OrderedDict()   # video_id -> (ts, meta_dict)
_yt_lock = threading.Lock()
_stream_lock = threading.Lock()
_active_stream = None            # Unico StreamSession activo (0 fugas de RAM en Fly.io)


def crear_ssl_ctx():
    try:
        return ssl.create_default_context()
    except Exception:
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
        ctx.check_hostname = False
        ctx.verify_mode = ssl.CERT_NONE
        return ctx


SSL_CTX = crear_ssl_ctx()

BROWSER_HEADERS = {
    "User-Agent": (
        "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
        "AppleWebKit/537.36 (KHTML, like Gecko) "
        "Chrome/125.0.0.0 Safari/537.36"
    ),
    "Accept-Language": "es-EC,es;q=0.9,en;q=0.8",
    "Accept": "text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8",
}


def limpiar_texto(txt, max_len=260):
    if not txt:
        return ""
    txt = html.unescape(str(txt))
    txt = re.sub(r"<[^>]+>", " ", txt)
    reemplazos = {
        "\u2013": "-", "\u2014": "-", "\u2212": "-",
        "\u2018": "'", "\u2019": "'", "\u201c": '"', "\u201d": '"',
        "\u2026": "...", "\u00a0": " ", "\u200b": "", "\ufeff": "",
        "\r": " ", "\n": " ", "\t": " ",
    }
    for k, v in reemplazos.items():
        txt = txt.replace(k, v)
    permitidos = set("áéíóúñüÁÉÍÓÚÑÜ¿¡º°")
    out = []
    for ch in txt:
        code = ord(ch)
        if 32 <= code < 127 or ch in permitidos:
            out.append(ch)
        elif ch in "àâäãå": out.append("a")
        elif ch in "èêë": out.append("e")
        elif ch in "ìîï": out.append("i")
        elif ch in "òôöõ": out.append("o")
        elif ch in "ùû": out.append("u")
        elif ch in "ÀÂÄÃÅ": out.append("A")
        elif ch in "ÈÊË": out.append("E")
        elif ch in "ÌÎÏ": out.append("I")
        elif ch in "ÒÔÖÕ": out.append("O")
        elif ch in "ÙÛ": out.append("U")
        elif ch in "çÇ": out.append("c" if ch == "ç" else "C")
        else:
            out.append(" ")
    txt = re.sub(r"\s+", " ", "".join(out)).strip()
    if len(txt) > max_len:
        txt = txt[: max_len - 3].rstrip() + "..."
    return txt


# ==============================================================================
#  MODULO 6: GOOGLE ACADEMICO (OpenAlex + Crossref fallback)
# ==============================================================================

def construir_apa(titulo, autores, anio, url):
    a = autores if autores else "Autor desconocido"
    y = anio if anio else "s.f."
    t = titulo if titulo else "Sin título"
    u = url if url else ""
    apa = f"{a} ({y}). {t}."
    if u:
        apa += f" {u}"
    return limpiar_texto(apa, 260)


def buscar_google_scholar(query, limit, page=1):
    q = urllib.parse.quote_plus(query)
    start = max(0, (page - 1) * limit)
    url = f"https://scholar.google.com/scholar?hl=es&as_sdt=0%2C5&q={q}&start={start}"
    req = urllib.request.Request(url, headers=BROWSER_HEADERS)
    with urllib.request.urlopen(req, timeout=TIMEOUT_SCHOLAR, context=SSL_CTX) as resp:
        raw = resp.read().decode("utf-8", errors="replace")

    low = raw.lower()
    if "gs_captcha" in low or "unusual traffic" in low or "no soy un robot" in low:
        raise RuntimeError("Google Scholar solicitó CAPTCHA")

    bloques = raw.split('class="gs_ri"')
    resultados = []
    for idx_blk, blk in enumerate(bloques[1:], start=1):
        if len(resultados) >= limit:
            break
        # El enlace [PDF] de este resultado está al final del bloque anterior
        pdfs = re.findall(r'class="gs_or_ggsm"[^>]*>\s*<a[^>]*href="([^"]+)"', bloques[idx_blk - 1])
        pdf_link = html.unescape(pdfs[-1]) if pdfs else ""
        blk = blk[:6000]
        m_title = re.search(r'<h3[^>]*class="gs_rt"[^>]*>(.*?)</h3>', blk, re.S)
        if not m_title:
            continue
        h3 = m_title.group(1)
        m_href = re.search(r'href="([^"]+)"', h3)
        link = html.unescape(m_href.group(1)) if m_href else ""
        h3_clean = re.sub(r'<span[^>]*class="gs_ct[^"]*"[^>]*>.*?</span>', "", h3, flags=re.S)
        titulo = limpiar_texto(h3_clean, 140)
        if not titulo:
            continue

        m_meta = re.search(r'<div[^>]*class="gs_a"[^>]*>(.*?)</div>', blk, re.S)
        meta = limpiar_texto(m_meta.group(1), 160) if m_meta else ""
        m_year = re.search(r"\b(19\d{2}|20\d{2})\b", meta)
        anio = m_year.group(1) if m_year else "s.f."
        autores = meta.split(" - ")[0].strip() if " - " in meta else meta
        autores = limpiar_texto(autores, 100)

        m_snip = re.search(r'<div[^>]*class="gs_rs"[^>]*>(.*?)</div>', blk, re.S)
        snippet = limpiar_texto(m_snip.group(1), 220) if m_snip else "Sin resumen disponible."

        m_cit = re.search(r'(?:Citado por|Cited by)\s+(\d+)', blk, re.I)
        citas = m_cit.group(1) if m_cit else "0"

        if not link:
            link = f"https://scholar.google.com/scholar?q={urllib.parse.quote_plus(titulo)}"

        resultados.append({
            "title": titulo,
            "authors": autores or "Autor no especificado",
            "year": anio,
            "cites": citas,
            "url": limpiar_texto(link, 140),
            "link_full": link,
            "pdf": pdf_link,
            "snippet": snippet,
            "apa": construir_apa(titulo, autores, anio, link),
        })

    if not resultados:
        raise RuntimeError("Sin resultados parseables en Google Scholar")
    has_more = (len(bloques) - 1 > limit) or ("siguiente" in low) or ("gs_ico_nav_next" in low)
    return "Google Scholar", resultados, has_more, 0


def reconstruir_abstract_openalex(inv_idx):
    if not isinstance(inv_idx, dict) or not inv_idx:
        return ""
    palabras = {}
    for palabra, posiciones in inv_idx.items():
        for pos in posiciones:
            if pos < 45:
                palabras[pos] = palabra
    if not palabras:
        return ""
    return " ".join(palabras[k] for k in sorted(palabras.keys()))


def buscar_openalex(query, limit, page=1):
    q = urllib.parse.quote_plus(query)
    url = f"https://api.openalex.org/works?search={q}&per-page={limit}&page={page}&sort=relevance_score:desc"
    headers = {"User-Agent": "ARGOS-OS-Scholar/8.9 (mailto:argos@tecnologicoargos.edu.ec)"}
    req = urllib.request.Request(url, headers=headers)
    with urllib.request.urlopen(req, timeout=TIMEOUT_API, context=SSL_CTX) as resp:
        data = json.loads(resp.read().decode("utf-8", errors="replace"))

    total_est = int((data.get("meta") or {}).get("count") or 0)
    resultados = []
    for w in data.get("results", [])[:limit]:
        titulo = limpiar_texto(w.get("display_name") or w.get("title") or "", 140)
        if not titulo:
            continue
        anio = str(w.get("publication_year") or "s.f.")
        citas = str(w.get("cited_by_count") or 0)

        auths = []
        for a in w.get("authorships", [])[:4]:
            name = (a.get("author") or {}).get("display_name")
            if name:
                auths.append(name)
        if len(w.get("authorships", [])) > 4:
            auths.append("et al.")
        autores = limpiar_texto(", ".join(auths), 100) or "Autor no especificado"

        link = w.get("doi") or ""
        if not link:
            loc = w.get("primary_location") or {}
            link = loc.get("landing_page_url") or ""
        if not link:
            link = f"https://scholar.google.com/scholar?q={urllib.parse.quote_plus(titulo)}"

        abs_txt = reconstruir_abstract_openalex(w.get("abstract_inverted_index"))
        venue = ((w.get("primary_location") or {}).get("source") or {}).get("display_name") or ""
        if abs_txt:
            snippet = limpiar_texto(abs_txt, 220)
        elif venue:
            snippet = limpiar_texto(f"Publicado en: {venue}.", 220)
        else:
            snippet = "Artículo indexado en índice académico abierto."

        # PDF de acceso abierto, si OpenAlex lo conoce
        pdf_link = ((w.get("best_oa_location") or {}).get("pdf_url")
                    or (w.get("open_access") or {}).get("oa_url") or "")

        resultados.append({
            "title": titulo,
            "authors": autores,
            "year": anio,
            "cites": citas,
            "url": limpiar_texto(link, 140),
            "link_full": link,
            "pdf": pdf_link,
            "snippet": snippet,
            "apa": construir_apa(titulo, autores, anio, link),
        })

    has_more = (page * limit < total_est) if total_est > 0 else (len(resultados) >= limit)
    return "Google Scholar / OpenAlex", resultados, has_more, total_est


def buscar_crossref(query, limit, page=1):
    q = urllib.parse.quote_plus(query)
    offset = max(0, (page - 1) * limit)
    url = f"https://api.crossref.org/works?query={q}&rows={limit}&offset={offset}"
    headers = {"User-Agent": "ARGOS-OS-Scholar/8.9 (mailto:argos@tecnologicoargos.edu.ec)"}
    req = urllib.request.Request(url, headers=headers)
    with urllib.request.urlopen(req, timeout=TIMEOUT_API, context=SSL_CTX) as resp:
        data = json.loads(resp.read().decode("utf-8", errors="replace"))

    msg = data.get("message") or {}
    total_est = int(msg.get("total-results") or 0)
    resultados = []
    items = msg.get("items", [])
    for it in items[:limit]:
        tit_list = it.get("title") or []
        titulo = limpiar_texto(tit_list[0] if tit_list else "", 140)
        if not titulo:
            continue
        anio = "s.f."
        for campo in ("published-print", "published-online", "created"):
            dp = (it.get(campo) or {}).get("date-parts")
            if dp and dp[0] and dp[0][0]:
                anio = str(dp[0][0])
                break
        citas = str(it.get("is-referenced-by-count") or 0)
        auths = []
        for a in it.get("author", [])[:4]:
            fam = a.get("family") or ""
            giv = a.get("given") or ""
            full = f"{giv} {fam}".strip()
            if full:
                auths.append(full)
        autores = limpiar_texto(", ".join(auths), 100) or "Autor no especificado"
        link = it.get("URL") or f"https://scholar.google.com/scholar?q={urllib.parse.quote_plus(titulo)}"
        pub = limpiar_texto(it.get("publisher") or "", 100)
        snippet = limpiar_texto(it.get("abstract") or (f"Editorial: {pub}." if pub else "Registro Crossref."), 220)
        pdf_link = next((l.get("URL") for l in (it.get("link") or [])
                         if "pdf" in (l.get("content-type") or "").lower() and l.get("URL")), "")

        resultados.append({
            "title": titulo,
            "authors": autores,
            "year": anio,
            "cites": citas,
            "url": limpiar_texto(link, 140),
            "link_full": link,
            "pdf": pdf_link,
            "snippet": snippet,
            "apa": construir_apa(titulo, autores, anio, link),
        })

    has_more = (page * limit < total_est) if total_est > 0 else (len(resultados) >= limit)
    return "Google Scholar / Crossref", resultados, has_more, total_est


def buscar_academico(query, limit=MAX_RESULTS, page=1):
    page = max(1, min(page, 100))
    key = (query.lower().strip(), limit, page)
    ahora = time.time()
    with _cache_lock:
        ent = _cache.get(key)
        if ent and (ahora - ent[0]) < CACHE_TTL_SEG:
            return ent[1], ent[2], ent[3], ent[4]

    for fn in (buscar_google_scholar, buscar_openalex, buscar_crossref):
        try:
            fuente, res, has_more, total_est = fn(query, limit, page)
            if res:
                with _cache_lock:
                    if len(_cache) >= CACHE_MAX_ITEMS:
                        _cache.clear()
                    _cache[key] = (ahora, fuente, res, has_more, total_est)
                return fuente, res, has_more, total_est
        except Exception:
            continue
    return "Sin conexión", [], False, 0


def formatear_respuesta(fuente, resultados, page=1, has_more=False, total_est=0):
    lineas = [
        f"SOURCE: {limpiar_texto(fuente, 48)}",
        f"PAGE: {int(page)}",
        f"MORE: {1 if has_more else 0}",
        f"TOTAL: {int(total_est)}",
        f"COUNT: {len(resultados)}",
    ]
    for r in resultados:
        lineas.append("---")
        lineas.append(f"TITLE: {limpiar_texto(r['title'], 140)}")
        lineas.append(f"AUTHORS: {limpiar_texto(r['authors'], 100)}")
        lineas.append(f"YEAR: {limpiar_texto(r['year'], 6)}")
        lineas.append(f"CITES: {limpiar_texto(r['cites'], 10)}")
        lineas.append(f"URL: {limpiar_texto(r['url'], 140)}")
        lineas.append(f"SNIPPET: {limpiar_texto(r['snippet'], 220)}")
        lineas.append(f"APA: {limpiar_texto(r['apa'], 260)}")
        # ID corto para leer el artículo en la consola: el PDF si se conoce, si no su página
        destino = r.get("pdf") or r.get("link_full") or r.get("url") or ""
        nav_recordar_articulo(destino, r.get("title"), r.get("link_full"), r.get("pdf"))
        if destino.startswith("http") and "scholar.google." not in destino:
            lineas.append(f"RID: {nav_id(destino)}")
            lineas.append(f"HASPDF: {1 if r.get('pdf') else 0}")
    lineas.append("END")
    return "\n".join(lineas) + "\n"


# ==============================================================================
#  MODULO 9: YOUTUBE HD 16:9 (64x36 MEDIOS BLOQUES) + PALETA DAC PERSONALIZADA
# ==============================================================================

HEX_DIGS = "0123456789ABCDEF"

CLASSIC_VGA_PAL = [
    (0, 0, 0), (0, 0, 170), (0, 170, 0), (0, 170, 170),
    (170, 0, 0), (170, 0, 170), (170, 85, 0), (170, 170, 170),
    (85, 85, 85), (85, 85, 255), (85, 255, 85), (85, 255, 255),
    (255, 85, 85), (255, 85, 255), (255, 255, 85), (255, 255, 255),
]

# Matriz Bayer 2x2 para dithering ordenado (suaviza degradados sin parpadeo temporal)
BAYER2 = (
    (-12, 4),
    (12, -4),
)


def pal_a_hex(pal16):
    return ",".join(f"{r:02X}{g:02X}{b:02X}" for (r, g, b) in pal16[:16])


def _letterbox_pil(img, w=YT_W, h=YT_PH):
    """Escala preservando proporcion exacta 16:9 (sin deformar) sobre fondo negro."""
    if img.mode != "RGB":
        img = img.convert("RGB")
    iw, ih = img.size
    if iw <= 0 or ih <= 0:
        return Image.new("RGB", (w, h), (0, 0, 0))
    scale = min(w / iw, h / ih)
    nw = max(1, int(round(iw * scale)))
    nh = max(1, int(round(ih * scale)))
    resamp = Image.Resampling.BILINEAR if hasattr(Image, "Resampling") else Image.BILINEAR
    resized = img.resize((nw, nh), resamp)
    try:
        resized = ImageEnhance.Color(resized).enhance(1.22)
        resized = ImageEnhance.Contrast(resized).enhance(1.12)
    except Exception:
        pass
    canvas = Image.new("RGB", (w, h), (0, 0, 0))
    canvas.paste(resized, ((w - nw) // 2, (h - nh) // 2))
    return canvas


def extraer_paleta_optima(pil_imgs):
    """Extrae 14 colores optimos del lote + negro (0) y blanco (15) para el HUD."""
    if not HAS_PIL or not pil_imgs:
        return list(CLASSIC_VGA_PAL)
    # Muestras repartidas por todo el tramo (antes solo los 6 primeros cuadros:
    # si la escena cambiaba a mitad del tramo, salía con colores equivocados)
    paso = max(1, len(pil_imgs) // 8)
    muestras = pil_imgs[::paso][:8]
    montaje = Image.new("RGB", (YT_W * len(muestras), YT_PH), (0, 0, 0))
    for idx, im in enumerate(muestras):
        montaje.paste(im, (idx * YT_W, 0))
    try:
        # Corte por mediana + 3 pasadas de k-means: colores más fieles que el
        # octree rápido de antes (que daba tonos "corridos" en piel y cielos)
        q = montaje.quantize(colors=14, method=Image.Quantize.MEDIANCUT if hasattr(Image, "Quantize") else 0,
                             kmeans=3)
        raw_pal = q.getpalette() or []
        colores = []
        for i in range(14):
            if i * 3 + 2 < len(raw_pal):
                colores.append((raw_pal[i * 3], raw_pal[i * 3 + 1], raw_pal[i * 3 + 2]))
        while len(colores) < 14:
            colores.append(CLASSIC_VGA_PAL[1 + (len(colores) % 14)])
        # Ordenar colores por luminancia para consistencia visual
        colores.sort(key=lambda c: c[0] * 299 + c[1] * 587 + c[2] * 114)
        return [(0, 0, 0)] + colores + [(255, 255, 255)]
    except Exception:
        return list(CLASSIC_VGA_PAL)


def _construir_lut_paleta(pal16):
    """Construye LUT rapida 8x8x8 (512 entradas) -> indice 0..15 para una paleta custom."""
    lut = [0] * 512
    for r3 in range(8):
        r = r3 * 36 + 18
        for g3 in range(8):
            g = g3 * 36 + 18
            for b3 in range(8):
                b = b3 * 36 + 18
                best_i = 0
                best_d = 999999999
                for idx, (pr, pg, pb) in enumerate(pal16):
                    dr = r - pr
                    dg = g - pg
                    db = b - pb
                    d = dr * dr * 2 + dg * dg * 3 + db * db
                    if d < best_d:
                        best_d = d
                        best_i = idx
                lut[(r3 << 6) | (g3 << 3) | b3] = best_i
    return lut


def rgb_a_frame_halfblock(rgb_bytes, lut, w=YT_W, h=YT_H):
    """Convierte 64x36 RGB24 con dithering Bayer 2x2 en 18 filas x 128 hex (top+bot)."""
    lines = []
    stride = w * 3
    hex_d = HEX_DIGS
    for r in range(h):
        y_top = r * 2
        y_bot = y_top + 1
        off_t = y_top * stride
        off_b = y_bot * stride
        b_row_t = BAYER2[y_top & 1]
        b_row_b = BAYER2[y_bot & 1]
        row = []
        for x in range(w):
            dt = b_row_t[x & 1]
            db = b_row_b[x & 1]
            it = off_t + x * 3
            rt = rgb_bytes[it] + dt
            gt = rgb_bytes[it + 1] + dt
            bt = rgb_bytes[it + 2] + dt
            rt = 0 if rt < 0 else (255 if rt > 255 else rt)
            gt = 0 if gt < 0 else (255 if gt > 255 else gt)
            bt = 0 if bt < 0 else (255 if bt > 255 else bt)
            ct = lut[((rt >> 5) << 6) | ((gt >> 5) << 3) | (bt >> 5)]

            ib = off_b + x * 3
            rb = rgb_bytes[ib] + db
            gb = rgb_bytes[ib + 1] + db
            bb = rgb_bytes[ib + 2] + db
            rb = 0 if rb < 0 else (255 if rb > 255 else rb)
            gb = 0 if gb < 0 else (255 if gb > 255 else gb)
            bb = 0 if bb < 0 else (255 if bb > 255 else bb)
            cb = lut[((rb >> 5) << 6) | ((gb >> 5) << 3) | (bb >> 5)]

            row.append(hex_d[ct] + hex_d[cb])
        lines.append("".join(row))
    return "\n".join(lines)


# Última paleta usada por cada video: así los colores no "saltan" de un tramo a otro
_yt_pal_prev = OrderedDict()


def estabilizar_paleta(nueva, previa):
    """Cada tramo de 2 s trae su propia paleta de 16 colores. Si un color nuevo se
    parece mucho a uno del tramo anterior, se reusa el anterior: en la misma escena
    la imagen ya no cambia de tono cada 2 segundos; en un cambio de escena sí se
    usan los colores nuevos."""
    if not previa or len(previa) != 16:
        return nueva
    usados = set()
    medio = []
    for c in nueva[1:15]:
        mejor, mejor_d = None, 10 ** 9
        for j in range(1, 15):
            if j in usados:
                continue
            p = previa[j]
            d = (c[0] - p[0]) ** 2 * 2 + (c[1] - p[1]) ** 2 * 3 + (c[2] - p[2]) ** 2
            if d < mejor_d:
                mejor, mejor_d = j, d
        if mejor is not None and mejor_d < 2400:      # ~20 niveles de diferencia por canal
            usados.add(mejor)
            medio.append(previa[mejor])
        else:
            medio.append(c)
    medio.sort(key=lambda c: c[0] * 299 + c[1] * 587 + c[2] * 114)
    return [nueva[0]] + medio + [nueva[15]]


def convertir_lote_pil(pil_imgs, clave=None):
    pal16 = extraer_paleta_optima(pil_imgs)
    if clave:
        with _yt_lock:
            previa = _yt_pal_prev.get(clave)
        pal16 = estabilizar_paleta(pal16, previa)
        with _yt_lock:
            _yt_pal_prev[clave] = pal16
            _yt_pal_prev.move_to_end(clave)
            while len(_yt_pal_prev) > 16:
                _yt_pal_prev.popitem(last=False)
    frames = [_frame_con_paleta(im, pal16) for im in pil_imgs]
    return pal_a_hex(pal16), frames


def _frame_con_paleta(im, pal16):
    """Pasa un cuadro de 64x36 a los 16 colores de la paleta y lo convierte en
    18 filas de 128 dígitos hex (color de arriba + color de abajo de cada celda ▀).

    Antes se usaba un tramado (dithering) Bayer 2x2: con tan pocos píxeles se
    veía como una cuadrícula de puntos de dos colores ("fallas de color").
    Ahora cada píxel toma el color MÁS PARECIDO de la paleta (Pillow lo calcula
    exacto, en C), sin tramado: la imagen queda limpia."""
    paleta = Image.new("P", (1, 1))
    plano = []
    for _ in range(16):                       # 16 copias = 256 entradas: índice % 16 = color real
        for c in pal16:
            plano.extend(c)
    paleta.putpalette(plano)
    sin_tramado = Image.Dither.NONE if hasattr(Image, "Dither") else 0
    idx = im.convert("RGB").quantize(palette=paleta, dither=sin_tramado).tobytes()
    hd = HEX_DIGS
    filas = []
    for r in range(YT_H):
        top = idx[(r * 2) * YT_W:(r * 2 + 1) * YT_W]
        bot = idx[(r * 2 + 1) * YT_W:(r * 2 + 2) * YT_W]
        filas.append("".join(hd[t & 15] + hd[b & 15] for t, b in zip(top, bot)))
    return "\n".join(filas)


# ==================== DEMOS HD 16:9 (64x36 + PALETAS DAC PROPIAS) ====================

def _pixgrid_a_frame(grid):
    """grid es YT_PH (36) filas de YT_W (64) indices 0..15 -> 18 filas de 128 hex."""
    lines = []
    hd = HEX_DIGS
    for r in range(YT_H):
        top = grid[r * 2]
        bot = grid[r * 2 + 1]
        lines.append("".join(hd[top[x]] + hd[bot[x]] for x in range(YT_W)))
    return "\n".join(lines)


def generar_demo_hd(demo_id):
    total = 48
    w, ph = YT_W, YT_PH
    frames = []

    if demo_id == "DEMO_TIERRA":
        pal = [
            (0, 0, 0),       # 0 Espacio negro
            (10, 22, 64),    # 1 Oceano noche
            (18, 48, 118),   # 2 Oceano profundo
            (28, 86, 178),   # 3 Oceano medio
            (48, 138, 224),  # 4 Oceano brillante
            (92, 190, 250),  # 5 Atmosfera cian
            (20, 68, 32),    # 6 Bosque sombra
            (38, 116, 48),   # 7 Bosque medio
            (72, 168, 66),   # 8 Tierra verde
            (132, 198, 86),  # 9 Sabana clara
            (184, 166, 98),  # A Desierto
            (160, 172, 190), # B Nube sombra
            (210, 222, 236), # C Nube media
            (255, 226, 120), # D Estrella dorada
            (130, 160, 220), # E Estrella azul
            (255, 255, 255), # F Nieve polar / HUD
        ]
        cx, cy = w / 2.0, ph / 2.0
        rad = 15.2
        for f in range(total):
            ang = f * (2.0 * math.pi / total)
            grid = [[0] * w for _ in range(ph)]
            for y in range(ph):
                dy = (y - cy) / rad
                for x in range(w):
                    dx = (x - cx) / rad
                    r2 = dx * dx + dy * dy
                    if r2 <= 1.0:
                        dz = math.sqrt(max(0.0, 1.0 - r2))
                        lon = math.atan2(dx, dz) + ang
                        lat = math.asin(max(-1.0, min(1.0, dy)))
                        light = max(0.08, min(1.0, dx * -0.45 + dy * -0.28 + dz * 0.85))
                        if r2 > 0.86 and light > 0.35:
                            grid[y][x] = 5  # halo atmosferico
                            continue
                        if abs(lat) > 1.18:
                            grid[y][x] = 15 if light > 0.55 else (12 if light > 0.3 else 11)
                            continue
                        land = (
                            math.sin(lon * 2.0) * math.cos(lat * 2.1)
                            + 0.45 * math.cos(lon * 3.0 - lat * 1.6)
                            + 0.25 * math.sin(lon * 5.0 + lat * 2.8)
                        )
                        cloud = math.sin(lon * 3.2 - ang * 0.5 + lat * 3.0) * math.cos(lat * 4.0)
                        if cloud > 0.68 and light > 0.35:
                            grid[y][x] = 15 if light > 0.72 else 12
                        elif land > 0.22:
                            if land > 0.65 and abs(lat) < 0.55:
                                grid[y][x] = 10 if light > 0.4 else 6
                            else:
                                grid[y][x] = 9 if light > 0.78 else (8 if light > 0.55 else (7 if light > 0.32 else 6))
                        else:
                            grid[y][x] = 4 if light > 0.72 else (3 if light > 0.48 else (2 if light > 0.25 else 1))
                    else:
                        hval = (x * 73 + y * 151) % 131
                        if hval == 0:
                            grid[y][x] = 13 if ((f + x) % 6) < 3 else 15
                        elif hval == 53:
                            grid[y][x] = 14 if ((f + y) % 8) < 4 else 1
            frames.append(_pixgrid_a_frame(grid))
        return "DEMO HD 16:9 (6 FPS)", 6, 8, "Planeta Tierra 3D (64x36 píxeles reales + Paleta DAC VGA)", pal_a_hex(pal), frames

    if demo_id == "DEMO_MATRIX":
        pal = [
            (0, 0, 0),
            (0, 22, 6), (0, 44, 12), (0, 68, 18), (0, 96, 26),
            (0, 128, 34), (0, 160, 42), (0, 192, 52), (16, 220, 68),
            (48, 240, 96), (96, 250, 136), (144, 255, 176),
            (188, 255, 210), (218, 255, 232), (238, 255, 245), (255, 255, 255),
        ]
        drops = [(x * 11 + 5) % ph for x in range(w)]
        speeds = [1 + (x % 3) for x in range(w)]
        for f in range(total):
            grid = [[0] * w for _ in range(ph)]
            for x in range(w):
                head = (drops[x] + f * speeds[x]) % (ph + 14)
                for y in range(ph):
                    d = head - y
                    if 0 <= d < 14:
                        idx = max(1, 15 - d)
                        if (x + y + f) % 5 == 0 and d > 1:
                            idx = max(1, idx - 2)
                        grid[y][x] = idx
            frames.append(_pixgrid_a_frame(grid))
        return "DEMO HD 16:9 (6 FPS)", 6, 8, "Lluvia Matrix en 16 tonos reales de fósforo verde (DAC VGA)", pal_a_hex(pal), frames

    if demo_id == "DEMO_ARGOS":
        pal = [
            (0, 0, 0),
            (18, 12, 48), (36, 18, 86), (62, 24, 128), (94, 34, 168),
            (132, 48, 206), (168, 72, 232), (18, 64, 118), (24, 112, 168),
            (36, 164, 214), (72, 214, 246), (148, 238, 255),
            (218, 164, 34), (250, 206, 62), (255, 236, 132), (255, 255, 255),
        ]
        art = [
            "  ###   ####   ####   ###   ####     ###   #### ",
            " #   #  #   # #      #   # #        #   # #     ",
            " #####  ####  #  ##  #   #  ###     #   #  ###  ",
            " #   #  #  #  #   #  #   #     #    #   #     # ",
            " #   #  #   #  ####   ###  ####      ###  ####  ",
        ]
        for f in range(total):
            t = f * 0.26
            grid = [[0] * w for _ in range(ph)]
            for y in range(ph):
                for x in range(w):
                    v = math.sin(x * 0.14 + t) + math.cos(y * 0.22 - t * 0.8) + math.sin((x + y) * 0.09 + t * 0.5)
                    norm = (v + 3.0) / 6.0
                    if y < ph // 2:
                        grid[y][x] = 1 + min(5, max(0, int(norm * 6)))
                    else:
                        grid[y][x] = 7 + min(4, max(0, int(norm * 5)))
            # Logo central con escala vertical x2 (10 pixeles de alto)
            y0 = 13
            x0 = (w - len(art[0])) // 2
            for ry, ln in enumerate(art):
                for rx, ch in enumerate(ln):
                    if ch != " ":
                        c_logo = 14 if (ry < 2) else (13 if ry < 4 else 12)
                        if (f // 3 + rx // 6) % 4 == 0:
                            c_logo = 15
                        grid[y0 + ry * 2][x0 + rx] = c_logo
                        grid[y0 + ry * 2 + 1][x0 + rx] = c_logo
            # Barras decorativas doradas arriba y abajo
            for x in range(6, w - 6):
                sh = 13 if ((x + f) % 8 < 4) else 12
                grid[9][x] = sh
                grid[26][x] = sh
            frames.append(_pixgrid_a_frame(grid))
        return "DEMO HD 16:9 (6 FPS)", 6, 8, "Intro Oficial ARGOS OS (64x36 px + Paleta Morado/Cian/Oro DAC)", pal_a_hex(pal), frames

    # DEMO_ONDAS (espectro arcoiris suave en 16 colores DAC)
    pal = [
        (0, 0, 0),
        (24, 18, 92), (34, 48, 168), (28, 108, 224), (24, 178, 232),
        (32, 224, 168), (82, 236, 94), (176, 240, 56), (246, 222, 48),
        (255, 162, 44), (246, 92, 54), (226, 46, 104), (186, 44, 174),
        (132, 54, 214), (210, 148, 255), (255, 255, 255),
    ]
    for f in range(total):
        t = f * 0.24
        grid = [[0] * w for _ in range(ph)]
        for y in range(ph):
            for x in range(w):
                v = (
                    math.sin(x * 0.14 + t)
                    + math.sin(y * 0.22 - t * 1.1)
                    + math.sin((x * 0.11 + y * 0.16) + t * 0.7)
                    + math.sin(math.hypot(x - 32.0, y - 18.0) * 0.26 - t * 1.4)
                )
                norm = (v + 4.0) / 8.0
                grid[y][x] = 1 + (int(norm * 14.0) % 14)
        frames.append(_pixgrid_a_frame(grid))
    return "DEMO HD 16:9 (6 FPS)", 6, 8, "Plasma HD 64x36 con degradado continuo en DAC VGA", pal_a_hex(pal), frames


DEMO_CATALOGO = [
    {"id": "DEMO_ARGOS",  "title": "[DEMO HD] Intro ARGOS OS (16:9 + Paleta DAC)",  "channel": "ARGOS OS", "duration": "0:08", "views": "64x36 @ 6 FPS"},
    {"id": "DEMO_TIERRA", "title": "[DEMO HD] Planeta Tierra 3D Rotando (64x36)",   "channel": "ARGOS OS", "duration": "0:08", "views": "64x36 @ 6 FPS"},
    {"id": "DEMO_MATRIX", "title": "[DEMO HD] Matrix 16 Tonos Fósforo Verde (DAC)", "channel": "ARGOS OS", "duration": "0:08", "views": "64x36 @ 6 FPS"},
    {"id": "DEMO_ONDAS",  "title": "[DEMO HD] Plasma Arcoíris Continuo (64x36)",    "channel": "ARGOS OS", "duration": "0:08", "views": "64x36 @ 6 FPS"},
]


# ==================== BUSQUEDA YOUTUBE PAGINADA (/yt/search) ====================

def _yt_extraer_texto(obj):
    if isinstance(obj, dict):
        if "simpleText" in obj:
            return str(obj["simpleText"])
        if "runs" in obj and isinstance(obj["runs"], list):
            return "".join(str(r.get("text", "")) for r in obj["runs"] if isinstance(r, dict))
    return ""


def _yt_recorrer_videos(nodo, out, seen_ids, max_total, cont_out):
    if isinstance(nodo, dict):
        if "videoRenderer" in nodo and isinstance(nodo["videoRenderer"], dict):
            vr = nodo["videoRenderer"]
            vid = vr.get("videoId") or ""
            if len(vid) == 11 and vid not in seen_ids and len(out) < max_total:
                titulo = limpiar_texto(_yt_extraer_texto(vr.get("title")), 100)
                canal = limpiar_texto(_yt_extraer_texto(vr.get("ownerText")) or _yt_extraer_texto(vr.get("longBylineText")), 42)
                dur = limpiar_texto(_yt_extraer_texto(vr.get("lengthText")), 12) or "EN VIVO"
                vistas = limpiar_texto(_yt_extraer_texto(vr.get("shortViewCountText")) or _yt_extraer_texto(vr.get("viewCountText")), 24)
                if titulo:
                    seen_ids.add(vid)
                    out.append({
                        "id": vid,
                        "title": titulo,
                        "channel": canal or "YouTube",
                        "duration": dur,
                        "views": vistas or "YouTube",
                    })
                    return
        if "continuationCommand" in nodo and isinstance(nodo["continuationCommand"], dict):
            tok = nodo["continuationCommand"].get("token")
            if tok and not cont_out[0]:
                cont_out[0] = str(tok)
        for val in nodo.values():
            _yt_recorrer_videos(val, out, seen_ids, max_total, cont_out)
    elif isinstance(nodo, list):
        for item in nodo:
            _yt_recorrer_videos(item, out, seen_ids, max_total, cont_out)


def _yt_cargar_continuacion(sess, max_total=120):
    """Carga el siguiente bloque (~20 videos) desde YouTube InnerTube o Piped nextpage."""
    if len(sess["videos"]) >= max_total:
        sess["cont"] = None
        sess["piped_next"] = None
        return 0

    antes = len(sess["videos"])
    seen = {v["id"] for v in sess["videos"]}

    # 1) Continuacion oficial de YouTube InnerTube
    if sess.get("cont") and sess.get("api_key"):
        token = sess["cont"]
        sess["cont"] = None
        try:
            url = f"https://www.youtube.com/youtubei/v1/search?key={urllib.parse.quote(sess['api_key'], safe='')}"
            payload = json.dumps({
                "context": {
                    "client": {
                        "clientName": "WEB",
                        "clientVersion": sess.get("client_ver") or "2.20240520.00.00",
                        "hl": "es",
                        "gl": "EC",
                    }
                },
                "continuation": token,
            }).encode("utf-8")
            hdrs = dict(BROWSER_HEADERS)
            hdrs["Content-Type"] = "application/json"
            hdrs["Origin"] = "https://www.youtube.com"
            req = urllib.request.Request(url, data=payload, headers=hdrs, method="POST")
            with urllib.request.urlopen(req, timeout=7, context=SSL_CTX) as resp:
                data = json.loads(resp.read().decode("utf-8", errors="replace"))
            next_c = [None]
            _yt_recorrer_videos(data, sess["videos"], seen, max_total, next_c)
            sess["cont"] = next_c[0]
            return len(sess["videos"]) - antes
        except Exception as e:
            print(f"[ARGOS-YT] Continuación YouTube falló: {e}", flush=True)
            return 0

    # 2) Continuacion Piped API (respaldo)
    if sess.get("piped_base") and sess.get("piped_next"):
        np = sess["piped_next"]
        sess["piped_next"] = None
        try:
            q_enc = urllib.parse.quote_plus(sess["query"])
            np_enc = urllib.parse.quote_plus(np)
            url = f"{sess['piped_base']}/nextpage/search?nextpage={np_enc}&q={q_enc}&filter=videos"
            req = urllib.request.Request(url, headers=BROWSER_HEADERS)
            with urllib.request.urlopen(req, timeout=6, context=SSL_CTX) as resp:
                data = json.loads(resp.read().decode("utf-8", errors="replace"))
            for it in (data.get("items") or []):
                if len(sess["videos"]) >= max_total:
                    break
                u = it.get("url") or ""
                mv = re.search(r"v=([A-Za-z0-9_-]{11})", u)
                if not mv or mv.group(1) in seen:
                    continue
                seen.add(mv.group(1))
                dur_s = int(it.get("duration") or 0)
                dur = f"{dur_s // 60}:{dur_s % 60:02d}" if dur_s > 0 else "Video"
                sess["videos"].append({
                    "id": mv.group(1),
                    "title": limpiar_texto(it.get("title") or "Video", 100),
                    "channel": limpiar_texto(it.get("uploaderName") or "YouTube", 42),
                    "duration": dur,
                    "views": limpiar_texto(f"{it.get('views', '')} vistas", 24),
                })
            sess["piped_next"] = data.get("nextpage")
            return len(sess["videos"]) - antes
        except Exception as e:
            print(f"[ARGOS-YT] Continuación Piped falló: {e}", flush=True)
            return 0

    return 0


def buscar_youtube(query, limit=6, page=1):
    page = max(1, min(page, 25))
    ql = query.lower().strip()
    if not ql or ql in ("demo", "demos", "test", "prueba"):
        if page == 1:
            return "ARGOS Demos HD 16:9", DEMO_CATALOGO[:limit], False, len(DEMO_CATALOGO)
        return "ARGOS Demos HD 16:9", [], False, len(DEMO_CATALOGO)

    ahora = time.time()
    sess = None
    with _yt_lock:
        ent = _yt_search_cache.get(ql)
        if ent and (ahora - ent["ts"]) < CACHE_TTL_SEG:
            sess = ent

    if sess is None:
        videos = []
        seen = set()
        fuente = "YouTube"
        api_key = ""
        client_ver = "2.20240520.00.00"
        cont_tok = [None]
        piped_base = None
        piped_next = None

        try:
            q = urllib.parse.quote_plus(query)
            url = f"https://www.youtube.com/results?search_query={q}&hl=es&gl=EC"
            req = urllib.request.Request(url, headers=BROWSER_HEADERS)
            with urllib.request.urlopen(req, timeout=8, context=SSL_CTX) as resp:
                raw = resp.read().decode("utf-8", errors="replace")

            mk = re.search(r'"INNERTUBE_API_KEY":"([^"]+)"', raw)
            if mk:
                api_key = mk.group(1)
            mv = re.search(r'"INNERTUBE_CLIENT_VERSION":"([^"]+)"', raw)
            if mv:
                client_ver = mv.group(1)

            m = re.search(r"var ytInitialData\s*=\s*(\{.*?\});\s*</script>", raw, re.S)
            if not m:
                m = re.search(r"ytInitialData\"\s*\]\s*=\s*(\{.*?\});", raw, re.S)
            if m:
                data = json.loads(m.group(1))
                _yt_recorrer_videos(data, videos, seen, 120, cont_tok)
        except Exception as e:
            print(f"[ARGOS-YT] Error buscando en YouTube: {e}", flush=True)

        if not videos:
            for base in ("https://pipedapi.kavin.rocks", "https://pipedapi.tokhmi.xyz"):
                try:
                    url = f"{base}/search?q={urllib.parse.quote_plus(query)}&filter=videos"
                    req = urllib.request.Request(url, headers=BROWSER_HEADERS)
                    with urllib.request.urlopen(req, timeout=6, context=SSL_CTX) as resp:
                        data = json.loads(resp.read().decode("utf-8", errors="replace"))
                    for it in (data.get("items") or []):
                        if len(videos) >= 120:
                            break
                        u = it.get("url") or ""
                        mv = re.search(r"v=([A-Za-z0-9_-]{11})", u)
                        if not mv or mv.group(1) in seen:
                            continue
                        seen.add(mv.group(1))
                        dur_s = int(it.get("duration") or 0)
                        dur = f"{dur_s // 60}:{dur_s % 60:02d}" if dur_s > 0 else "Video"
                        videos.append({
                            "id": mv.group(1),
                            "title": limpiar_texto(it.get("title") or "Video", 100),
                            "channel": limpiar_texto(it.get("uploaderName") or "YouTube", 42),
                            "duration": dur,
                            "views": limpiar_texto(f"{it.get('views', '')} vistas", 24),
                        })
                    if videos:
                        fuente = "YouTube / Piped"
                        piped_base = base
                        piped_next = data.get("nextpage")
                        break
                except Exception:
                    continue

        if not videos:
            return "Sin resultados", [], False, 0

        sess = {
            "ts": ahora,
            "query": query,
            "source": fuente,
            "videos": videos,
            "cont": cont_tok[0],
            "api_key": api_key,
            "client_ver": client_ver,
            "piped_base": piped_base,
            "piped_next": piped_next,
        }
        with _yt_lock:
            if len(_yt_search_cache) >= 60:
                _yt_search_cache.clear()
            _yt_search_cache[ql] = sess

    # Si el usuario pide una pagina que supera lo acumulado, pedir la continuacion oficial
    start_idx = (page - 1) * limit
    need = start_idx + limit
    intentos = 0
    while len(sess["videos"]) < need and intentos < 2:
        if not (sess.get("cont") or sess.get("piped_next")):
            break
        agregados = _yt_cargar_continuacion(sess, max_total=120)
        intentos += 1
        if agregados <= 0:
            break

    slice_vids = sess["videos"][start_idx : start_idx + limit]
    total_disp = len(sess["videos"])
    has_more = (start_idx + limit < total_disp) or (bool(sess.get("cont") or sess.get("piped_next")) and total_disp < 120)
    return sess["source"], slice_vids, has_more, total_disp


def formatear_yt_search(fuente, resultados, page=1, has_more=False, total_disp=0):
    lineas = [
        f"SOURCE: {limpiar_texto(fuente, 48)}",
        f"PAGE: {int(page)}",
        f"MORE: {1 if has_more else 0}",
        f"TOTAL: {int(total_disp)}",
        f"COUNT: {len(resultados)}",
    ]
    for r in resultados:
        lineas.append("---")
        lineas.append(f"ID: {r['id']}")
        lineas.append(f"TITLE: {limpiar_texto(r['title'], 100)}")
        lineas.append(f"CHANNEL: {limpiar_texto(r['channel'], 42)}")
        lineas.append(f"DURATION: {limpiar_texto(r['duration'], 14)}")
        lineas.append(f"VIEWS: {limpiar_texto(r['views'], 26)}")
    lineas.append("END")
    return "\n".join(lineas) + "\n"


# ==================== VIDEO COMPLETO POR VENTANAS + RESPUESTAS ====================

def _descargar_bytes(url, timeout=6):
    req = urllib.request.Request(url, headers=BROWSER_HEADERS)
    with urllib.request.urlopen(req, timeout=timeout, context=SSL_CTX) as resp:
        return resp.read()


def _parse_dur_str(txt):
    """Convierte '3:45' o '1:02:10' o '225' a segundos."""
    s = (txt or "").strip()
    if not s:
        return 0
    if s.isdigit():
        return int(s)
    partes = s.split(":")
    try:
        vals = [int(p) for p in partes]
        if len(vals) == 2:
            return vals[0] * 60 + vals[1]
        if len(vals) == 3:
            return vals[0] * 3600 + vals[1] * 60 + vals[2]
    except Exception:
        pass
    return 0


_yt_motivo = {}   # video_id -> por qué no se pudo bajar el video real (se muestra en ARGOS)


def actualizar_ytdlp_en_fondo():
    """YouTube cambia su página cada pocas semanas y un yt-dlp viejo deja de
    funcionar (entonces el video cae a "vista previa", que se ve como GIF).
    Una vez al día, al arrancar, la pasarela actualiza yt-dlp con pip en segundo
    plano. Si no hay Internet o pip falla, no pasa nada: sigue con la versión que tiene."""
    if importlib.util.find_spec("yt_dlp") is None:
        return                                   # yt-dlp no vino de pip: no se toca
    marca = os.path.join(os.path.expanduser("~"), ".argos_ytdlp_actualizado")
    try:
        if time.time() - os.path.getmtime(marca) < 24 * 3600:
            return
    except OSError:
        pass

    def tarea():
        cmd = [sys.executable, "-m", "pip", "install", "--quiet", "--disable-pip-version-check",
               "--upgrade", "yt-dlp[default]"]
        if sys.prefix == sys.base_prefix:        # fuera de un entorno virtual: instalar para el usuario
            cmd.append("--user")
        try:
            r = subprocess.run(cmd, capture_output=True, text=True, timeout=300)
            if r.returncode == 0:
                with open(marca, "w") as f:
                    f.write(time.strftime("%Y-%m-%d %H:%M"))
                print("[ARGOS-YT] yt-dlp actualizado (o ya estaba al día)", flush=True)
            else:
                print(f"[ARGOS-YT] No se pudo actualizar yt-dlp: {(r.stderr or '').strip()[-200:]}", flush=True)
        except Exception as e:
            print(f"[ARGOS-YT] No se pudo actualizar yt-dlp: {e}", flush=True)

    threading.Thread(target=tarea, daemon=True).start()


def _motivo_ytdlp(stderr):
    """Traduce el error de yt-dlp a una frase corta en español para la pantalla de ARGOS."""
    e = (stderr or "").lower()
    if "sign in to confirm" in e or "not a bot" in e:
        return "YouTube pidió verificar que no eres un robot: prueba más tarde"
    if "javascript" in e or "js runtime" in e or "n challenge" in e or "signature" in e:
        return "Falta motor JavaScript (deno): ejecuta Instalar_ArgosOS.bat"
    if "age" in e and ("restrict" in e or "confirm your age" in e):
        return "Video con restricción de edad: no se puede ver sin cuenta"
    if "private" in e or "unavailable" in e or "removed" in e:
        return "YouTube no permite ver este video (privado o no disponible)"
    if "requested format is not available" in e:
        return "YouTube no ofreció un formato compatible: actualiza yt-dlp"
    if "http error 403" in e or "forbidden" in e:
        return "YouTube negó el acceso (403): la pasarela actualizará yt-dlp"
    ult = [ln for ln in (stderr or "").splitlines() if ln.strip()]
    return ("yt-dlp: " + ult[-1].replace("ERROR:", "").strip())[:72] if ult else "yt-dlp falló"


def _resolver_meta_video(video_id):
    """Resuelve una sola vez la fuente del video (Full Stream, Full Storyboard o Miniaturas HD)."""
    ahora = time.time()
    with _yt_lock:
        ent = _yt_meta_cache.get(video_id)
        if ent and (ahora - ent[0]) < CACHE_TTL_SEG:
            _yt_meta_cache.move_to_end(video_id)
            return ent[1]

    meta = None

    # Nivel 1: Stream real completo con yt-dlp + ffmpeg (decodificado por ventanas de 6s)
    if HAS_YTDLP and HAS_FFMPEG:
        try:
            yt_url = f"https://www.youtube.com/watch?v={video_id}"
            cmd = YTDLP_CMD + [
                "--no-playlist", "--no-warnings",
            ]
            if JS_RUNTIME and os.path.basename(JS_RUNTIME).lower().startswith("node"):
                cmd += ["--js-runtimes", "node"]      # yt-dlp solo activa deno por defecto
            # Se piden la duración, las cabeceras HTTP y el enlace directo del video.
            # Las cabeceras se pasan luego a ffmpeg: YouTube rechaza (403) a veces
            # un enlace pedido con otro "navegador" distinto al que usó yt-dlp.
            cmd += [
                "-f", "worst[ext=mp4]/18/worstvideo[height<=360]/worst",
                "--print", "%(duration)s", "--print", "%(http_headers)j", "--print", "%(url)s",
                yt_url,
            ]
            # 25 s: la primera vez yt-dlp y deno tardan más en descifrar el enlace
            p = subprocess.run(cmd, capture_output=True, text=True, timeout=25)
            if p.returncode != 0:
                _yt_motivo[video_id] = _motivo_ytdlp(p.stderr)
                print(f"[ARGOS-YT] yt-dlp falló: {(p.stderr or '').strip()[-300:]}", flush=True)
            if p.returncode == 0:
                lines = [ln.strip() for ln in p.stdout.splitlines() if ln.strip()]
                stream_url = next((ln for ln in lines if ln.startswith("http")), "")
                dur_line = next((ln for ln in lines if not ln.startswith(("http", "{"))), "")
                try:
                    cabeceras = json.loads(next((ln for ln in lines if ln.startswith("{")), "{}"))
                except Exception:
                    cabeceras = {}
                if not stream_url:
                    _yt_motivo[video_id] = "yt-dlp no devolvió el enlace del video"
                if stream_url:
                    _yt_motivo.pop(video_id, None)
                    try:
                        dur_s = int(float(dur_line))
                    except ValueError:
                        dur_s = _parse_dur_str(dur_line)
                    if dur_s <= 0:
                        dur_s = 180
                    dur_s = min(dur_s, MAX_VIDEO_SEC)
                    meta = {
                        "kind": "stream",
                        "stream_url": stream_url,
                        "headers": cabeceras if isinstance(cabeceras, dict) else {},
                        "mode": f"VIDEO COMPLETO 16:9 ({WIN_FPS} FPS)",
                        "fps": WIN_FPS,
                        "dur": dur_s,
                        "total": max(WIN_FRAMES, dur_s * WIN_FPS),
                        "sub": f"Video real completo 16:9 (64x36 DAC) | youtu.be/{video_id}",
                    }
        except subprocess.TimeoutExpired:
            _yt_motivo[video_id] = "yt-dlp tardó demasiado (Internet lento): prueba de nuevo"
        except Exception as e:
            _yt_motivo[video_id] = f"yt-dlp no se pudo ejecutar: {e}"
            print(f"[ARGOS-YT] Nivel 1 (yt-dlp) no disponible para {video_id}: {e}", flush=True)
    elif not HAS_YTDLP:
        _yt_motivo[video_id] = "Falta yt-dlp en la pasarela: ejecuta Instalar_ArgosOS.bat"
    else:
        _yt_motivo[video_id] = "Falta ffmpeg en la pasarela: ejecuta Instalar_ArgosOS.bat"

    # Nivel 2: Storyboard completo de YouTube (decenas de escenas reales a lo largo de todo el video)
    if meta is None and HAS_PIL:
        try:
            url = f"https://www.youtube.com/watch?v={video_id}&hl=es"
            raw = _descargar_bytes(url, timeout=7).decode("utf-8", errors="replace")

            dur_s = 0
            ml = re.search(r'"lengthSeconds":"(\d+)"', raw)
            if ml:
                dur_s = int(ml.group(1))

            desc = ""
            md = re.search(r'"shortDescription":"((?:\\.|[^"\\])*)"', raw)
            if md:
                try:
                    desc = limpiar_texto(json.loads('"' + md.group(1) + '"'), 72)
                except Exception:
                    desc = ""

            ms = re.search(r'"playerStoryboardSpecRenderer":\{"spec":"([^"]+)"', raw)
            if ms:
                spec = ms.group(1).replace("\\u0026", "&").replace("\\/", "/")
                partes = spec.split("|")
                if len(partes) >= 2:
                    base_url = partes[0]
                    niveles = partes[1:]
                    elegido = 1 if len(niveles) >= 2 else 0
                    campos = niveles[elegido].split("#")
                    if len(campos) >= 8:
                        tw, th = int(campos[0]), int(campos[1])
                        total_thumbs = int(campos[2])
                        cols, rows = int(campos[3]), int(campos[4])
                        m_name, sigh = campos[6], campos[7]
                        if tw > 0 and th > 0 and cols > 0 and rows > 0:
                            pil_tiles = []
                            max_tiles = 72
                            por_hoja = cols * rows
                            hojas_nec = min(5, max(1, (min(total_thumbs, max_tiles) + por_hoja - 1) // por_hoja))
                            for hoja in range(hojas_nec):
                                if len(pil_tiles) >= max_tiles:
                                    break
                                sb_url = base_url.replace("$L", str(elegido)).replace("$N", m_name.replace("$M", str(hoja)))
                                sep = "&" if "?" in sb_url else "?"
                                sb_url = f"{sb_url}{sep}sigh={urllib.parse.quote(sigh, safe='')}"
                                try:
                                    sheet = Image.open(io.BytesIO(_descargar_bytes(sb_url, timeout=5)))
                                    sw, sh = sheet.size
                                    for r in range(rows):
                                        for c in range(cols):
                                            if len(pil_tiles) >= max_tiles or len(pil_tiles) >= total_thumbs:
                                                break
                                            x0, y0 = c * tw, r * th
                                            if x0 + tw <= sw and y0 + th <= sh:
                                                pil_tiles.append(_letterbox_pil(sheet.crop((x0, y0, x0 + tw, y0 + th)), YT_W, YT_PH))
                                except Exception:
                                    break
                            if len(pil_tiles) >= 4:
                                meta = {
                                    "kind": "pil_list",
                                    "imgs": pil_tiles,
                                    "mode": "STORYBOARD HD 16:9 (3 FPS)",
                                    "fps": 3,
                                    "dur": dur_s if dur_s > 0 else max(1, len(pil_tiles) // 3),
                                    "total": len(pil_tiles),
                                    "sub": _yt_motivo.get(video_id) or desc or "Imágenes sueltas del video (storyboard)",
                                }
        except Exception as e:
            print(f"[ARGOS-YT] Nivel 2 (storyboard) falló para {video_id}: {e}", flush=True)

    # Nivel 3: 4 capturas oficiales HD en i.ytimg.com con animacion 16:9 Ken Burns (24 frames)
    if meta is None and HAS_PIL:
        urls = [
            f"https://i.ytimg.com/vi/{video_id}/hqdefault.jpg",
            f"https://i.ytimg.com/vi/{video_id}/hq1.jpg",
            f"https://i.ytimg.com/vi/{video_id}/hq2.jpg",
            f"https://i.ytimg.com/vi/{video_id}/hq3.jpg",
        ]
        imgs = []
        for u in urls:
            try:
                im = Image.open(io.BytesIO(_descargar_bytes(u, timeout=4))).convert("RGB")
                iw, ih = im.size
                if ih >= 300:
                    cy = int(ih * 0.125)
                    im = im.crop((0, cy, iw, ih - cy))
                imgs.append(im)
            except Exception:
                continue
        if imgs:
            pil_frames = []
            pasos = 6
            for idx, im in enumerate(imgs):
                iw, ih = im.size
                for s in range(pasos):
                    zoom = 1.0 - (s * 0.022)
                    nw = max(40, int(iw * zoom))
                    nh = max(22, int(ih * zoom))
                    dx = int(((iw - nw) * s) / max(1, pasos - 1)) if (idx % 2 == 0) else int(((iw - nw) * (pasos - 1 - s)) / max(1, pasos - 1))
                    dy = (ih - nh) // 2
                    pil_frames.append(_letterbox_pil(im.crop((dx, dy, dx + nw, dy + nh)), YT_W, YT_PH))
            meta = {
                "kind": "pil_list",
                "imgs": pil_frames,
                "mode": "CAPTURAS HD 16:9 (4 FPS)",
                "fps": 4,
                "dur": max(1, len(pil_frames) // 4),
                "total": len(pil_frames),
                "sub": _yt_motivo.get(video_id) or "Solo 4 capturas del video",
            }

    if meta is None:
        m_s, fps, dur, sub, pal_h, fr = generar_demo_hd("DEMO_ONDAS")
        meta = {
            "kind": "static",
            "mode": "RESPALDO HD 16:9",
            "fps": fps,
            "dur": dur,
            "total": len(fr),
            "sub": _yt_motivo.get(video_id) or "Instala pillow/yt-dlp/ffmpeg: ejecuta Instalar_ArgosOS.bat",
            "pal_hex": pal_h,
            "frames": fr,
        }

    with _yt_lock:
        if len(_yt_meta_cache) >= 16:
            _yt_meta_cache.popitem(last=False)
        _yt_meta_cache[video_id] = (ahora, meta)
    return meta


def _read_exact(pipe, nbytes):
    """Lee exactamente nbytes de un pipe stdout (maneja lecturas parciales)."""
    buf = bytearray()
    while len(buf) < nbytes:
        chunk = pipe.read(nbytes - len(buf))
        if not chunk:
            return None
        buf.extend(chunk)
    return bytes(buf)


class StreamSession:
    """
    Lector continuo en UN solo proceso ffmpeg (sin abrir nuevas conexiones ni -ss cada 6 s).
    - Mantiene un buffer rodante en RAM (~60-75 frames RGB24 = ~500 KB).
    - Aplica contrapresion automatica si se adelanta >45 frames (9 s) al reproductor.
    - Se cierra automaticamente tras 25 s de inactividad o al cambiar de video.
    """
    FRAME_SZ = YT_W * YT_PH * 3

    def __init__(self, video_id, stream_url, start_frame, fps, dur, headers=None):
        self.video_id = video_id
        self.stream_url = stream_url
        self.headers = headers or {}
        self.fps = max(1, int(fps))
        self.dur = max(1, int(dur))
        self.base_frame = max(0, int(start_frame))
        self.next_idx = self.base_frame
        self.last_req_frame = self.base_frame
        self.last_access = time.time()
        self.frames = {}   # frame_idx -> bytes (YT_W*YT_PH*3)
        self.reconexiones = 0
        self.leidos_ok = 0
        self.eof = False
        self.closed = False
        self.proc = None
        self.cond = threading.Condition()
        self._start_ffmpeg()
        self._thread = threading.Thread(target=self._reader_loop, daemon=True)
        self._thread.start()

    def _start_ffmpeg(self, desde_frame=None):
        if desde_frame is None:
            desde_frame = self.base_frame
        start_sec = desde_frame / float(self.fps)
        cmd = [
            FFMPEG_EXE, "-hide_banner", "-loglevel", "error",
            "-user_agent", self.headers.get("User-Agent") or BROWSER_HEADERS["User-Agent"],
            "-reconnect", "1", "-reconnect_streamed", "1", "-reconnect_delay_max", "2",
            "-rw_timeout", "10000000",
        ]
        extra = "".join(f"{k}: {v}\r\n" for k, v in self.headers.items()
                        if k.lower() not in ("user-agent",) and isinstance(v, str))
        if extra:
            cmd += ["-headers", extra]
        # Solo usar -ss cuando el usuario salta manualmente (start=0 lee directo sin HTTP Range seek)
        if start_sec >= 0.5:
            cmd += ["-ss", f"{start_sec:.2f}"]
        cmd += [
            "-i", self.stream_url,
            "-an", "-sn", "-dn",
            "-vf", (
                f"fps={self.fps},"
                f"scale={YT_W}:{YT_PH}:force_original_aspect_ratio=decrease,"
                f"pad={YT_W}:{YT_PH}:(ow-iw)/2:(oh-ih)/2:black,"
                "eq=contrast=1.12:saturation=1.22"
            ),
            "-f", "rawvideo", "-pix_fmt", "rgb24", "pipe:1",
        ]
        try:
            self.proc = subprocess.Popen(
                cmd,
                stdout=subprocess.PIPE,
                stderr=subprocess.DEVNULL,
                bufsize=self.FRAME_SZ * 4,
            )
            print(f"[ARGOS-YT] Stream continuo iniciado para {self.video_id} desde frame {self.base_frame} ({start_sec:.1f}s)", flush=True)
        except Exception as e:
            print(f"[ARGOS-YT] Error lanzando ffmpeg continuo: {e}", flush=True)
            self.eof = True
            self.proc = None

    def _reader_loop(self):
        try:
            if not self.proc or not self.proc.stdout:
                with self.cond:
                    self.eof = True
                    self.cond.notify_all()
                return

            while True:
                with self.cond:
                    while not self.closed and (self.next_idx - self.last_req_frame) > 100:
                        if (time.time() - self.last_access) > 25.0:
                            self.closed = True
                            break
                        self.cond.wait(timeout=0.5)
                    if self.closed:
                        break
                    if (time.time() - self.last_access) > 25.0:
                        self.closed = True
                        break

                raw = _read_exact(self.proc.stdout, self.FRAME_SZ) if self.proc else None
                if raw is None:
                    # ¿Final real del video o YouTube cortó la conexión a mitad?
                    # YouTube suele cerrar descargas largas o que quedan quietas un rato
                    # (la pasarela deja de leer cuando va muy adelantada). Si falta video,
                    # se vuelve a abrir desde el cuadro donde se quedó, sin que ARGOS lo note.
                    falta_video = self.next_idx < self.dur * self.fps - self.fps * 3
                    if falta_video and not self.closed and self.reconexiones < 5:
                        self.reconexiones += 1
                        print(f"[ARGOS-YT] YouTube cortó el video en el cuadro {self.next_idx}; "
                              f"reconectando ({self.reconexiones}/5)", flush=True)
                        self._kill_proc()
                        time.sleep(min(3.0, 0.7 * self.reconexiones))   # esperar un poco más cada vez
                        self._start_ffmpeg(desde_frame=self.next_idx)
                        if self.proc is not None:
                            continue
                    with self.cond:
                        self.eof = True
                        self.cond.notify_all()
                    break
                self.leidos_ok += 1
                if self.leidos_ok % 150 == 0:
                    self.reconexiones = 0          # 10 s seguidos sin cortes: reiniciar la cuenta

                with self.cond:
                    self.frames[self.next_idx] = raw
                    self.next_idx += 1
                    # Mantener solo una ventana rodante compacta (~6 s atras, ~9 s adelante)
                    min_keep = max(self.base_frame, self.last_req_frame - 60)
                    if len(self.frames) > 180:
                        for old_k in [k for k in self.frames if k < min_keep]:
                            del self.frames[old_k]
                    self.cond.notify_all()
        except Exception as e:
            print(f"[ARGOS-YT] Lector continuo finalizado ({self.video_id}): {e}", flush=True)
        finally:
            with self.cond:
                self.eof = True
                self.cond.notify_all()
            self._kill_proc()

    def _kill_proc(self):
        p = self.proc
        self.proc = None
        if p is not None:
            try:
                if p.stdout:
                    p.stdout.close()
            except Exception:
                pass
            try:
                p.terminate()
                p.wait(timeout=1.0)
            except Exception:
                try:
                    p.kill()
                    p.wait(timeout=1.0)
                except Exception:
                    pass

    def close(self):
        with self.cond:
            self.closed = True
            self.cond.notify_all()
        self._kill_proc()

    def can_serve(self, start):
        with self.cond:
            if self.closed:
                return False
            if start in self.frames:
                return True
            if self.eof:
                return False
            # Sirve si el frame pedido esta por llegar pronto (hasta 24 frames adelante)
            return self.base_frame <= start <= self.next_idx + 48

    def get_rgb_batch(self, start, count, timeout=9.5):
        deadline = time.time() + timeout
        with self.cond:
            self.last_access = time.time()
            if start > self.last_req_frame:
                self.last_req_frame = start
            self.cond.notify_all()

            while not self.closed:
                have = 0
                for i in range(count):
                    if (start + i) in self.frames:
                        have += 1
                    else:
                        break
                if have >= count:
                    return [self.frames[start + i] for i in range(count)], False
                if self.eof:
                    if have > 0:
                        return [self.frames[start + i] for i in range(have)], True
                    return [], True
                rem = deadline - time.time()
                if rem <= 0:
                    if have > 0:
                        return [self.frames[start + i] for i in range(have)], False
                    return [], False
                self.cond.wait(timeout=min(0.4, rem))
        return [], True


def _obtener_stream_session(video_id, meta, start_frame):
    global _active_stream
    with _stream_lock:
        if _active_stream is not None:
            if _active_stream.video_id == video_id and _active_stream.can_serve(start_frame):
                return _active_stream
            old = _active_stream
            _active_stream = None
            old.close()
        sess = StreamSession(video_id, meta["stream_url"], start_frame, meta["fps"], meta["dur"], meta.get("headers"))
        _active_stream = sess
        return sess


def _cerrar_stream_activo():
    global _active_stream
    with _stream_lock:
        if _active_stream is not None:
            old = _active_stream
            _active_stream = None
            old.close()


def _rgb_lote_a_halfblock(rgb_list, clave=None):
    if HAS_PIL:
        pil_imgs = [Image.frombytes("RGB", (YT_W, YT_PH), raw) for raw in rgb_list]
        return convertir_lote_pil(pil_imgs, clave)
    lut = _construir_lut_paleta(CLASSIC_VGA_PAL)
    return pal_a_hex(CLASSIC_VGA_PAL), [rgb_a_frame_halfblock(raw, lut, YT_W, YT_H) for raw in rgb_list]


def _fallback_storyboard_o_capturas(video_id):
    """Si el stream real no esta disponible, cambia a Storyboard HD."""
    with _yt_lock:
        _yt_meta_cache.pop(video_id, None)
    if HAS_PIL:
        try:
            url = f"https://www.youtube.com/watch?v={video_id}&hl=es"
            raw = _descargar_bytes(url, timeout=6).decode("utf-8", errors="replace")
            dur_s = 0
            ml = re.search(r'"lengthSeconds":"(\d+)"', raw)
            if ml:
                dur_s = int(ml.group(1))
            ms = re.search(r'"playerStoryboardSpecRenderer":\{"spec":"([^"]+)"', raw)
            if ms:
                spec = ms.group(1).replace("\\u0026", "&").replace("\\/", "/")
                partes = spec.split("|")
                if len(partes) >= 2:
                    base_url = partes[0]
                    niveles = partes[1:]
                    elegido = 1 if len(niveles) >= 2 else 0
                    campos = niveles[elegido].split("#")
                    if len(campos) >= 8:
                        tw, th = int(campos[0]), int(campos[1])
                        total_thumbs = int(campos[2])
                        cols, rows = int(campos[3]), int(campos[4])
                        m_name, sigh = campos[6], campos[7]
                        pil_tiles = []
                        max_tiles = 60
                        por_hoja = max(1, cols * rows)
                        hojas_nec = min(4, max(1, (min(total_thumbs, max_tiles) + por_hoja - 1) // por_hoja))
                        for hoja in range(hojas_nec):
                            if len(pil_tiles) >= max_tiles:
                                break
                            sb_url = base_url.replace("$L", str(elegido)).replace("$N", m_name.replace("$M", str(hoja)))
                            sep = "&" if "?" in sb_url else "?"
                            sb_url = f"{sb_url}{sep}sigh={urllib.parse.quote(sigh, safe='')}"
                            try:
                                sheet = Image.open(io.BytesIO(_descargar_bytes(sb_url, timeout=5)))
                                sw, sh = sheet.size
                                for r in range(rows):
                                    for c in range(cols):
                                        if len(pil_tiles) >= max_tiles or len(pil_tiles) >= total_thumbs:
                                            break
                                        x0, y0 = c * tw, r * th
                                        if x0 + tw <= sw and y0 + th <= sh:
                                            pil_tiles.append(_letterbox_pil(sheet.crop((x0, y0, x0 + tw, y0 + th)), YT_W, YT_PH))
                            except Exception:
                                break
                        if len(pil_tiles) >= 4:
                            meta = {
                                "kind": "pil_list",
                                "imgs": pil_tiles,
                                "mode": "STORYBOARD HD 16:9 (3 FPS)",
                                "fps": 3,
                                "dur": dur_s if dur_s > 0 else max(1, len(pil_tiles) // 3),
                                "total": len(pil_tiles),
                                "sub": _yt_motivo.get(video_id) or "ffmpeg no pudo leer el video real",
                            }
                            with _yt_lock:
                                # Guardar solo 1 minuto: luego se vuelve a intentar el video real
                                _yt_meta_cache[video_id] = (time.time() - CACHE_TTL_SEG + 60, meta)
                            return meta
        except Exception:
            pass
    return None


def formatear_yt_batch(video_id, start, count):
    count = max(1, min(count, 40))   # ARGOS pide lotes de hasta 30 cuadros

    # 1) Videos Demo integrados (64x36 HD + Paletas DAC propias)
    if video_id.startswith("DEMO_"):
        with _yt_lock:
            ent = _yt_meta_cache.get(video_id)
            if ent:
                meta = ent[1]
            else:
                mode, fps, dur, sub, pal_hex, fr = generar_demo_hd(video_id)
                meta = {"mode": mode, "fps": fps, "dur": dur, "total": len(fr), "sub": sub, "pal_hex": pal_hex, "frames": fr}
                _yt_meta_cache[video_id] = (time.time(), meta)
        total = meta["total"]
        start = start % total
        lote = [meta["frames"][(start + i) % total] for i in range(count)]
        pal_hex = meta["pal_hex"]
        return _armar_respuesta_batch(meta["mode"], meta["fps"], meta["dur"], total, start, pal_hex, meta["sub"], lote)

    if not re.match(r"^[A-Za-z0-9_-]{11}$", video_id):
        return formatear_yt_batch("DEMO_ARGOS", start, count)

    meta = _resolver_meta_video(video_id)
    total = max(1, meta["total"])
    start = start % total

    if meta["kind"] == "stream":
        sess = _obtener_stream_session(video_id, meta, start)
        rgb_list, hit_eof = sess.get_rgb_batch(start, count, timeout=9.5)

        if not rgb_list and hit_eof and start > 0:
            # Llego al final real del video o se corto la conexion: reiniciar desde 0 o refrescar URL
            _cerrar_stream_activo()
            if start >= total - 15:
                start = 0
                sess = _obtener_stream_session(video_id, meta, 0)
                rgb_list, hit_eof = sess.get_rgb_batch(0, count, timeout=8.0)
            else:
                # Corte a mitad del video: primero reabrir con el mismo enlace...
                sess = _obtener_stream_session(video_id, meta, start)
                rgb_list, hit_eof = sess.get_rgb_batch(start, count, timeout=8.0)
            if not rgb_list and start < total - 15:
                # ...y si tampoco, pedir a yt-dlp un enlace nuevo (los enlaces de YouTube caducan)
                _cerrar_stream_activo()
                with _yt_lock:
                    _yt_meta_cache.pop(video_id, None)
                meta2 = _resolver_meta_video(video_id)
                if meta2["kind"] == "stream":
                    meta = meta2
                    sess = _obtener_stream_session(video_id, meta, start)
                    rgb_list, hit_eof = sess.get_rgb_batch(start, count, timeout=8.0)
                else:
                    meta = meta2

        if rgb_list and meta["kind"] == "stream":
            pal_hex, lote = _rgb_lote_a_halfblock(rgb_list, video_id)
            # Solo es el final si de verdad está cerca del final; si no, fue un corte
            # y la próxima petición abre una sesión nueva desde ese punto
            cerca_del_final = start + len(lote) >= total - meta["fps"] * 5
            real_total = (start + len(lote)) if (hit_eof and cerca_del_final) else total
            return _armar_respuesta_batch(meta["mode"], meta["fps"], meta["dur"], max(1, real_total), start, pal_hex, meta["sub"], lote)

        if not rgb_list and not hit_eof and meta["kind"] == "stream":
            # ffmpeg sigue trabajando pero aún no llegan cuadros (por ejemplo tras un
            # salto largo en un video de más de una hora). Se responde "sin cuadros":
            # ARGOS reintenta el mismo tramo en un momento y la sesión sigue abierta.
            # Antes aquí se pasaba a la vista previa aunque el video real estuviera llegando.
            print(f"[ARGOS-YT] Tramo {start} aún cargando; ARGOS reintentará", flush=True)
            return _armar_respuesta_batch(meta["mode"], meta["fps"], meta["dur"], total, start, "",
                                          "Cargando el video...", [])

        # Si el stream real no dio frames, caer a Storyboard HD
        _cerrar_stream_activo()
        _yt_motivo.setdefault(video_id, "ffmpeg no pudo leer el video (YouTube cortó la descarga)")
        fb = _fallback_storyboard_o_capturas(video_id)
        if fb is not None:
            meta = fb
        else:
            # Sin storyboard tampoco: animación de respaldo (antes daba error 500 por falta de "frames")
            m_s, fps_d, dur_d, sub_d, pal_d, fr_d = generar_demo_hd("DEMO_ONDAS")
            meta = {"kind": "static", "mode": "RESPALDO HD 16:9", "fps": fps_d, "dur": dur_d,
                    "total": len(fr_d), "pal_hex": pal_d, "frames": fr_d,
                    "sub": _yt_motivo.get(video_id) or "ffmpeg no pudo leer el video real"}

    if meta["kind"] == "pil_list":
        imgs = meta["imgs"]
        total = len(imgs)
        start = start % total
        sub_imgs = [imgs[(start + i) % total] for i in range(count)]
        pal_hex, lote = convertir_lote_pil(sub_imgs)
        return _armar_respuesta_batch(meta["mode"], meta["fps"], meta["dur"], total, start, pal_hex, meta["sub"], lote)

    # Respaldo estatico
    fr = meta["frames"]
    total = len(fr)
    start = start % total
    lote = [fr[(start + i) % total] for i in range(count)]
    return _armar_respuesta_batch(meta["mode"], meta["fps"], meta["dur"], total, start, meta["pal_hex"], meta["sub"], lote)


def _armar_respuesta_batch(modo, fps, dur, total, start, pal_hex, sub, lote):
    out = [
        f"MODE: {limpiar_texto(modo, 34)}",
        f"FPS: {fps}",
        f"DUR: {int(dur)}",
        f"TOTAL: {int(total)}",
        f"START: {int(start)}",
        f"COUNT: {len(lote)}",
        f"PAL: {pal_hex}",
        f"SUB: {limpiar_texto(sub, 72)}",
    ]
    for fr in lote:
        out.append("FRAME")
        out.append(fr)
    out.append("END")
    return "\n".join(out) + "\n"


# ==============================================================================
#  MODULO 10: NAVEGADOR DE TEXTO Y LECTOR DE PDF
#  ARGOS no entiende HTTPS ni HTML ni PDF: la pasarela descarga la página o el
#  PDF, saca solo el texto, lo corta en líneas de 78 columnas y lo entrega por
#  "pantallas" de 20 líneas. Los enlaces se cambian por números [n] y por un
#  identificador corto (ID), así ARGOS nunca maneja direcciones largas.
#
#  Rutas:
#    /web/search?q=tema&page=1        -> resultados de búsqueda (DuckDuckGo, Bing o Wikipedia)
#    /web/read?id=ID&p=1              -> una pantalla de texto de la página
#    /web/read?url=DIRECCION&p=1      -> igual, con una dirección escrita a mano
#    /web/read?id=ID&p=1&pdf=1        -> busca el PDF del artículo y lo lee
# ==============================================================================
import hashlib
import textwrap
import unicodedata
from html.parser import HTMLParser

try:
    from pypdf import PdfReader          # pip install pypdf (lector de PDF)
    HAS_PYPDF = True
except Exception:
    HAS_PYPDF = False

NAV_COLS = 78                 # ancho de cada línea de texto en la consola
NAV_LINEAS = 20               # líneas por pantalla
NAV_MAX_BYTES = 25 * 1024 * 1024   # tamaño máximo a descargar (PDF grandes)
NAV_MAX_LINEAS = 6000         # tope de líneas por documento (unas 300 pantallas)
NAV_RES_POR_PAG = 8           # resultados de búsqueda por página

_nav_ids = OrderedDict()      # ID corto -> dirección completa
_nav_docs = OrderedDict()     # dirección -> documento ya convertido a texto
_nav_busquedas = OrderedDict()  # consulta -> lista de resultados
_nav_lock = threading.Lock()


def nav_texto(txt):
    """Deja solo caracteres que ARGOS puede mostrar: ASCII y letras del español.
    El resto se cambia por su letra base (é->é, è->e, “->")."""
    if not txt:
        return ""
    txt = html.unescape(str(txt))
    for k, v in {"–": "-", "—": "-", "−": "-", "•": "*", "·": "*",
                 "‘": "'", "’": "'", "“": '"', "”": '"', "«": '"',
                 "»": '"', "…": "...", " ": " ", "​": "", "﻿": "",
                 "\t": " ", "\r": ""}.items():
        txt = txt.replace(k, v)
    permitidos = set("áéíóúñüÁÉÍÓÚÑÜ¿¡º°")
    out = []
    for ch in txt:
        if ch in "\n\x00" or 32 <= ord(ch) < 127 or ch in permitidos:
            out.append(ch)
        else:
            base = unicodedata.normalize("NFKD", ch)
            base = "".join(c for c in base if 32 <= ord(c) < 127)
            out.append(base if base else " ")
    return "".join(out)


def nav_id(url):
    """ID corto (10 letras) para una dirección. ARGOS pide /web/read?id=..."""
    i = hashlib.sha1(url.encode("utf-8", "replace")).hexdigest()[:10]
    with _nav_lock:
        _nav_ids[i] = url
        _nav_ids.move_to_end(i)
        while len(_nav_ids) > 20000:
            _nav_ids.popitem(last=False)
    return i


def nav_url_de_id(i):
    with _nav_lock:
        return _nav_ids.get(i)


def _host(url):
    try:
        return urllib.parse.urlparse(url).netloc
    except Exception:
        return ""


def _url_corta(url, n=70):
    u = re.sub(r"^https?://(www\.)?", "", url or "")
    return u if len(u) <= n else u[: n - 3] + "..."


# ---------- Búsqueda web ----------

def _buscar_ddg(q):
    url = "https://html.duckduckgo.com/html/?" + urllib.parse.urlencode({"q": q, "kl": "es-es"})
    req = urllib.request.Request(url, headers=BROWSER_HEADERS)
    with urllib.request.urlopen(req, timeout=8, context=SSL_CTX) as r:
        raw = r.read().decode("utf-8", "replace")
    res = []
    for blk in re.split(r'class="[^"]*result__body', raw)[1:]:
        m = re.search(r'class="result__a"[^>]*href="([^"]+)"[^>]*>(.*?)</a>', blk, re.S)
        if not m:
            continue
        href = html.unescape(m.group(1))
        if "uddg=" in href:                       # enlace de redirección de DuckDuckGo
            href = urllib.parse.unquote(urllib.parse.parse_qs(urllib.parse.urlparse(href).query).get("uddg", [""])[0])
        if href.startswith("//"):
            href = "https:" + href
        if not href.startswith("http") or "duckduckgo.com/y.js" in href:
            continue                              # anuncios
        ms = re.search(r'class="result__snippet"[^>]*>(.*?)</a>', blk, re.S)
        res.append((limpiar_texto(m.group(2), 120), href, limpiar_texto(ms.group(1) if ms else "", 230)))
    return "DuckDuckGo", res


def _buscar_bing(q):
    url = "https://www.bing.com/search?" + urllib.parse.urlencode({"q": q, "setlang": "es", "count": "30"})
    req = urllib.request.Request(url, headers=BROWSER_HEADERS)
    with urllib.request.urlopen(req, timeout=8, context=SSL_CTX) as r:
        raw = r.read().decode("utf-8", "replace")
    res = []
    for blk in raw.split('<li class="b_algo"')[1:]:
        m = re.search(r'<h2[^>]*>\s*<a[^>]*href="([^"]+)"[^>]*>(.*?)</a>', blk, re.S)
        if not m:
            continue
        href = html.unescape(m.group(1))
        ms = re.search(r'<p[^>]*>(.*?)</p>', blk, re.S)
        if href.startswith("http"):
            res.append((limpiar_texto(m.group(2), 120), href, limpiar_texto(ms.group(1) if ms else "", 230)))
    return "Bing", res


def _buscar_wikipedia(q):
    url = "https://es.wikipedia.org/w/api.php?" + urllib.parse.urlencode(
        {"action": "query", "list": "search", "srsearch": q, "format": "json", "srlimit": "20"})
    req = urllib.request.Request(url, headers={"User-Agent": "ARGOS-OS/8.10 (navegador de texto)"})
    with urllib.request.urlopen(req, timeout=8, context=SSL_CTX) as r:
        data = json.loads(r.read().decode("utf-8", "replace"))
    res = []
    for it in (data.get("query") or {}).get("search", []):
        t = it.get("title") or ""
        res.append((limpiar_texto(t, 120), "https://es.wikipedia.org/wiki/" + urllib.parse.quote(t.replace(" ", "_")),
                    limpiar_texto(it.get("snippet") or "", 230)))
    return "Wikipedia", res


def nav_buscar(q, page=1):
    clave = q.strip().lower()
    with _nav_lock:
        ent = _nav_busquedas.get(clave)
    if ent and time.time() - ent[0] < CACHE_TTL_SEG:
        fuente, res = ent[1], ent[2]
    else:
        fuente, res = "Sin conexión", []
        for motor in (_buscar_ddg, _buscar_bing, _buscar_wikipedia):
            try:
                fuente, res = motor(q)
                if res:
                    break
            except Exception as e:
                print(f"[ARGOS-WEB] {motor.__name__} falló: {e}", flush=True)
        if res:
            with _nav_lock:
                _nav_busquedas[clave] = (time.time(), fuente, res)
                while len(_nav_busquedas) > 100:
                    _nav_busquedas.popitem(last=False)
    total = len(res)
    ini = (page - 1) * NAV_RES_POR_PAG
    lote = res[ini: ini + NAV_RES_POR_PAG]
    out = [f"SOURCE: {fuente}", f"PAGE: {page}",
           f"MORE: {1 if ini + NAV_RES_POR_PAG < total else 0}", f"TOTAL: {total}", f"COUNT: {len(lote)}"]
    for titulo, url, snip in lote:
        out += ["---", f"TITLE: {titulo or _host(url)}", f"URL: {_url_corta(url)}",
                f"ID: {nav_id(url)}", f"SNIPPET: {snip}"]
    out.append("END")
    return "\n".join(out) + "\n"


# ---------- HTML -> texto ----------

class _HtmlATexto(HTMLParser):
    """Recorre el HTML y arma texto plano. Salta menús, scripts y estilos.
    Los títulos van en MAYÚSCULAS, las listas con "* " y los enlaces con [n]."""
    SALTAR = {"script", "style", "noscript", "svg", "nav", "footer", "header", "aside",
              "form", "button", "select", "iframe", "template", "head"}
    BLOQUE = {"p", "div", "br", "li", "tr", "h1", "h2", "h3", "h4", "h5", "h6", "section",
              "article", "blockquote", "pre", "table", "ul", "ol", "dd", "dt", "figcaption", "main"}
    PARRAFO = {"p", "h1", "h2", "h3", "h4", "h5", "h6", "blockquote", "pre", "table", "ul", "ol"}

    # Clases que solo meten ruido en modo texto (notas al pie [1], "editar", cajas de navegación)
    CLASES_SALTAR = {"reference", "mw-editsection", "navbox", "noprint", "mw-empty-elt", "metadata"}

    def __init__(self, base_url):
        super().__init__(convert_charrefs=True)
        self.base = base_url
        self.partes = []
        self.saltar = 0
        self.saltar_cls = None     # [etiqueta, profundidad] del elemento saltado por su clase
        self.meta_doi = ""         # DOI del artículo (etiqueta <meta name="citation_doi">)
        self.meta_titulo = ""      # título del artículo (<meta name="citation_title">)
        self.titulo = ""
        self.en_title = False
        self.en_h = 0
        self.links = []            # (numero, url)
        self.link_actual = None
        self.pdf_meta = ""

    def handle_starttag(self, tag, attrs):
        a = dict(attrs)
        if tag == "meta" and a.get("content"):
            nombre = (a.get("name") or "").lower()
            if nombre == "citation_pdf_url":
                self.pdf_meta = urllib.parse.urljoin(self.base, a["content"])
            elif nombre in ("citation_doi", "dc.identifier", "prism.doi") and "10." in a["content"]:
                self.meta_doi = self.meta_doi or a["content"]
            elif nombre == "citation_title":
                self.meta_titulo = self.meta_titulo or a["content"]
        if tag == "title":
            self.en_title = True
        # Elemento saltado por su clase: contar etiquetas iguales anidadas para saber cuándo termina
        if self.saltar_cls:
            if tag == self.saltar_cls[0]:
                self.saltar_cls[1] += 1
            return
        clases = set((a.get("class") or "").split())
        if clases & self.CLASES_SALTAR and tag not in ("br", "img", "meta", "link", "hr", "input"):
            self.saltar_cls = [tag, 1]
            return
        if tag in self.SALTAR:
            self.saltar += 1
            return
        if self.saltar:
            return
        if tag in self.BLOQUE:
            self.partes.append("\n")
        if tag in ("h1", "h2", "h3"):
            self.en_h += 1
        if tag == "li":
            self.partes.append("* ")
        if tag == "a" and a.get("href"):
            href = urllib.parse.urljoin(self.base, a["href"].strip())
            if href.startswith("http") and len(self.links) < 400:
                self.link_actual = href

    def handle_endtag(self, tag):
        if tag == "title":
            self.en_title = False
        if self.saltar_cls:
            if tag == self.saltar_cls[0]:
                self.saltar_cls[1] -= 1
                if self.saltar_cls[1] <= 0:
                    self.saltar_cls = None
            return
        if tag in self.SALTAR:
            self.saltar = max(0, self.saltar - 1)
            return
        if self.saltar:
            return
        if tag in ("h1", "h2", "h3"):
            self.en_h = max(0, self.en_h - 1)
        if tag in self.PARRAFO:
            self.partes.append("\n\x00\n")      # \x00 = línea en blanco entre párrafos
        elif tag in self.BLOQUE:
            self.partes.append("\n")
        if tag == "a" and self.link_actual:
            n = len(self.links) + 1
            self.links.append((n, self.link_actual))
            self.partes.append(f"[{n}]")
            self.link_actual = None

    def handle_data(self, data):
        if self.en_title:
            self.titulo += data
        if self.saltar or self.saltar_cls:
            return
        self.partes.append(data.upper() if self.en_h else data)


def _envolver(texto):
    """Corta el texto en líneas de NAV_COLS columnas y quita líneas vacías repetidas."""
    lineas = []
    for parrafo in texto.split("\n"):
        parrafo = re.sub(r"[ \t]+", " ", parrafo).strip()
        if parrafo == "\x00" or (not parrafo and "\x00" not in texto):
            # Línea en blanco (una sola, aunque vengan varias seguidas)
            if lineas and lineas[-1] != "":
                lineas.append("")
            continue
        if not parrafo:
            continue
        parrafo = parrafo.replace("\x00", "")
        lineas.extend(textwrap.wrap(parrafo, NAV_COLS, break_long_words=True, break_on_hyphens=False) or [""])
        if len(lineas) >= NAV_MAX_LINEAS:
            lineas = lineas[:NAV_MAX_LINEAS] + ["", "(Documento recortado: es demasiado largo)"]
            break
    while lineas and lineas[0] == "":
        lineas.pop(0)
    return lineas or ["(La página no tiene texto para mostrar)"]


# ---------- Descarga y detección de captchas ----------
#
# Muchas páginas (editoriales de revistas, a veces Wikipedia) ponen una
# "verificación de humano" (captcha) cuando les llega una petición que no viene
# de un navegador gráfico. Un captcha está hecho justamente para que solo una
# persona lo resuelva, así que ARGOS NO intenta pasarlo. Lo que hace es:
#   1) reconocer que la respuesta es un captcha (y no la página real),
#   2) buscar la misma información por un camino oficial que no lo pide:
#        - Wikipedia     -> su API pública (api.php)
#        - PDF científico -> índices de acceso abierto (OpenAlex, Semantic
#                            Scholar, arXiv), que dan enlaces directos libres
#        - otras páginas -> la copia guardada en Internet Archive
#   3) si no hay ningún camino, mostrar un mensaje claro en vez de un error.

# User-Agent sincero para las API públicas (Wikipedia pide identificarse así)
API_UA = "ArgosOS/1.0 (sistema operativo educativo; navegador de texto) Python-urllib"

# Direcciones de las API (se pueden cambiar para hacer pruebas sin Internet)
WIKI_API = "https://{dominio}/w/api.php"
OPENALEX_API = "https://api.openalex.org"
S2_API = "https://api.semanticscholar.org/graph/v1"
WAYBACK_API = "https://archive.org/wayback/available"

# Señales en el HTML de que la página es un captcha o una barrera anti-robots
_MARCAS_CAPTCHA = (
    "g-recaptcha", "recaptcha/api", "h-captcha", "hcaptcha.com", "cf-chl", "challenge-platform",
    "cf-turnstile", "captcha-delivery", "px-captcha", "/sorry/index", "geo.captcha",
    "just a moment...", "checking your browser", "verify you are human", "verifica que eres humano",
    "unusual traffic", "trafico inusual", "tráfico inusual", "are you a robot", "not a robot",
    "no soy un robot", "attention required", "access denied", "request unsuccessful",
    "bot detection", "please enable cookies", "enable javascript and cookies",
)


class Bloqueado(Exception):
    """La página respondió con un captcha o bloqueó la petición."""

    def __init__(self, url, estado):
        super().__init__(f"captcha o bloqueo (HTTP {estado})")
        self.url = url
        self.estado = estado


def es_bloqueo(estado, tipo, datos):
    """¿La respuesta es un captcha / bloqueo anti-robots en vez del contenido?"""
    if estado == 429:                       # "demasiadas peticiones"
        return True
    if "html" not in tipo and "text" not in tipo and tipo:
        return False                        # un PDF o una imagen no es un captcha
    if datos[:5] == b"%PDF-":
        return False
    muestra = datos[:200000].decode("utf-8", "replace").lower()
    tiene_marca = any(m in muestra for m in _MARCAS_CAPTCHA)
    if estado in (401, 403, 503):
        # Estos códigos con una marca de captcha son un bloqueo seguro.
        # Un 403 "a secas" también lo tratamos como bloqueo (acceso negado al robot).
        return tiene_marca or estado == 403
    if not tiene_marca:
        return False
    # Página con código 200 que menciona captcha: solo cuenta si casi no tiene texto
    # (así un artículo que HABLA de captchas no se confunde con uno).
    visible = re.sub(r"<script.*?</script>|<style.*?</style>|<[^>]+>", " ", muestra, flags=re.S)
    return len(re.sub(r"\s+", " ", visible)) < 2500


def _descargar(url, cabeceras=None, timeout=15):
    """Descarga una dirección. Devuelve (dirección_final, tipo, bytes, código_http).
    A diferencia de urlopen, un error 403/429/503 no lanza excepción: se devuelve
    el cuerpo para poder ver si es un captcha."""
    cab = dict(BROWSER_HEADERS, Accept="text/html,application/xhtml+xml,application/pdf,*/*;q=0.8")
    if cabeceras:
        cab.update(cabeceras)
    req = urllib.request.Request(url, headers=cab)
    try:
        with urllib.request.urlopen(req, timeout=timeout, context=SSL_CTX) as r:
            tipo = (r.headers.get("Content-Type") or "").lower()
            return r.geturl(), tipo, r.read(NAV_MAX_BYTES + 1), r.status
    except urllib.error.HTTPError as e:
        tipo = (e.headers.get("Content-Type") or "").lower() if e.headers else ""
        try:
            cuerpo = e.read(300000)
        except Exception:
            cuerpo = b""
        return url, tipo, cuerpo, e.code


def _abrir(url, cabeceras=None):
    """Como _descargar, pero lanza Bloqueado si es un captcha y RuntimeError si es otro error."""
    final, tipo, datos, estado = _descargar(url, cabeceras)
    if es_bloqueo(estado, tipo, datos):
        print(f"[ARGOS-WEB] Captcha/bloqueo en {url} (HTTP {estado})", flush=True)
        raise Bloqueado(final, estado)
    if estado >= 400:
        raise RuntimeError(f"el sitio respondió con el error {estado}"
                           + (" (no existe la página)" if estado == 404 else ""))
    return final, tipo, datos


def _api_json(url, timeout=10):
    """Pide un JSON a una API pública con un User-Agent sincero."""
    req = urllib.request.Request(url, headers={"User-Agent": API_UA, "Accept": "application/json"})
    with urllib.request.urlopen(req, timeout=timeout, context=SSL_CTX) as r:
        return json.loads(r.read().decode("utf-8", "replace"))


def _decodificar_html(datos, tipo):
    m = re.search(r"charset=([\w-]+)", tipo)
    if not m:
        m = re.search(rb'<meta[^>]+charset=["\']?([\w-]+)', datos[:3000], re.I)
    enc = (m.group(1).decode() if m and isinstance(m.group(1), bytes) else (m.group(1) if m else "utf-8"))
    try:
        return datos.decode(enc, "replace")
    except LookupError:
        return datos.decode("utf-8", "replace")


def _pdf_a_lineas(datos):
    if not HAS_PYPDF:
        return "PDF", ["No se puede leer el PDF: falta la librería pypdf en la pasarela.",
                       "Arreglo: vuelve a ejecutar Instalar_ArgosOS.bat (o: py -m pip install --user pypdf)."]
    lector = PdfReader(io.BytesIO(datos))
    titulo = ""
    try:
        titulo = (lector.metadata.title or "") if lector.metadata else ""
    except Exception:
        pass
    trozos = []
    for i, pag in enumerate(lector.pages):
        try:
            t = pag.extract_text() or ""
        except Exception:
            t = ""
        # Unir líneas cortadas a mitad de frase (en el PDF cada renglón viene separado)
        t = re.sub(r"-\n(?=[a-záéíóúñ])", "", t)
        t = re.sub(r"(?<![.:;!?])\n(?!\n)", " ", t)
        trozos.append(f"\n--- Página {i + 1} de {len(lector.pages)} ---\n{t}\n")
        if sum(len(x) for x in trozos) > NAV_MAX_LINEAS * NAV_COLS:
            trozos.append("\n(PDF recortado: es demasiado largo)\n")
            break
    lineas = _envolver(nav_texto("".join(trozos)))
    if len(lineas) < 4:
        lineas += ["", "Este PDF casi no tiene texto (puede ser una imagen escaneada)."]
    return nav_texto(titulo) or "Documento PDF", lineas


def _buscar_pdf_en_html(html_txt, base, parser):
    """En la página de un artículo, encuentra el enlace a su PDF."""
    if parser.pdf_meta:
        return parser.pdf_meta
    if "arxiv.org/abs/" in base:
        return base.replace("/abs/", "/pdf/")
    for m in re.finditer(r'href="([^"]+)"', html_txt):
        h = html.unescape(m.group(1))
        hl = h.lower()
        if hl.endswith(".pdf") or "/pdf/" in hl or "type=pdf" in hl or "download" in hl and "pdf" in hl:
            return urllib.parse.urljoin(base, h)
    return ""


# ---------- Datos de los artículos de Google Académico ----------
# Cuando Académico muestra un artículo, guardamos su título y DOI. Si luego el PDF
# pide captcha, con esos datos se busca una copia libre en otros índices.

_nav_articulos = OrderedDict()   # dirección -> {"titulo":..., "doi":...}
_RE_DOI = re.compile(r"\b(10\.\d{4,9}/[^\s\"'<>#?&]+)", re.I)


def _extraer_doi(texto):
    m = _RE_DOI.search(urllib.parse.unquote(texto or ""))
    if not m:
        return ""
    doi = m.group(1).rstrip(".,;)")
    return re.sub(r"(\.pdf|/pdf|/full|/abstract|/epdf)$", "", doi, flags=re.I)


def nav_recordar_articulo(*args):
    """nav_recordar_articulo(destino, titulo, enlace, pdf): asocia título y DOI a sus direcciones."""
    destino, titulo, enlace, pdf = (list(args) + [None] * 4)[:4]
    info = {"titulo": titulo or "", "doi": _extraer_doi(enlace) or _extraer_doi(pdf) or _extraer_doi(destino)}
    with _nav_lock:
        for u in (destino, enlace, pdf):
            if u and u.startswith("http"):
                _nav_articulos[u] = info
                _nav_articulos.move_to_end(u)
        while len(_nav_articulos) > 2000:
            _nav_articulos.popitem(last=False)


def _info_articulo(url):
    with _nav_lock:
        info = dict(_nav_articulos.get(url) or {})
    info.setdefault("titulo", "")
    info["doi"] = info.get("doi") or _extraer_doi(url)
    return info


# ---------- Wikipedia por su API (no pide captcha) ----------

_RE_WIKI = re.compile(r"^https?://([a-z0-9-]+)\.(?:m\.)?(wikipedia|wiktionary|wikibooks|wikiquote|"
                      r"wikisource|wikiversity|wikivoyage)\.org/wiki/([^?#]+)", re.I)


def _wikipedia_doc(url):
    """Si la dirección es un artículo de Wikipedia, lo trae por la API oficial
    (action=parse). Devuelve el documento o None si no es Wikipedia o falla."""
    m = _RE_WIKI.match(url)
    if not m:
        return None
    dominio = f"{m.group(1).lower()}.{m.group(2).lower()}.org"
    titulo = urllib.parse.unquote(m.group(3)).replace("_", " ")
    api = WIKI_API.format(dominio=dominio) + "?" + urllib.parse.urlencode({
        "action": "parse", "page": titulo, "prop": "text|displaytitle", "format": "json",
        "formatversion": "2", "redirects": "1", "disableeditsection": "1", "disabletoc": "1"})
    try:
        data = _api_json(api, timeout=12)
    except Exception as e:
        print(f"[ARGOS-WEB] API de Wikipedia falló ({e}); se intenta la página normal", flush=True)
        return None
    if "parse" not in data:
        # Artículo inexistente: la API lo dice claro
        if (data.get("error") or {}).get("code") == "missingtitle":
            return {"titulo": "Wikipedia: artículo no encontrado", "tipo": "WEB", "url": url, "links": [],
                    "lineas": [f'Wikipedia no tiene un artículo llamado "{nav_texto(titulo)}".', "",
                               "Prueba buscarlo con: web " + nav_texto(titulo)]}
        return None
    parse = data["parse"]
    base = f"https://{dominio}/wiki/" + urllib.parse.quote(parse.get("title", titulo).replace(" ", "_"))
    p = _HtmlATexto(base)
    try:
        p.feed(parse.get("text") or "")
    except Exception:
        pass
    nombre = re.sub(r"<[^>]+>", "", parse.get("displaytitle") or parse.get("title") or titulo)
    lineas = [nav_texto(nombre).upper(), ""] + _envolver(nav_texto("".join(p.partes)))
    return {"titulo": nav_texto(nombre) + " - Wikipedia", "tipo": "WEB", "url": base,
            "links": p.links, "lineas": lineas}


# ---------- PDF libres en índices de acceso abierto ----------

def _pdf_alternativos(url, info):
    """Lista de direcciones de PDF libres del mismo artículo, buscadas por DOI o título
    en arXiv, OpenAlex y Semantic Scholar. Son servicios públicos pensados para esto."""
    cands = []
    m = re.search(r"arxiv\.org/(?:abs|pdf)/([\w.\-/]+?)(?:v\d+)?(?:\.pdf)?$", url)
    if m:
        cands.append(f"https://arxiv.org/pdf/{m.group(1)}")
    doi, titulo = info.get("doi", ""), (info.get("titulo") or "").strip()

    # OpenAlex: reúne los repositorios libres (universidades, PubMed Central, Zenodo...)
    try:
        if doi:
            obras = [_api_json(f"{OPENALEX_API}/works/doi:{urllib.parse.quote(doi)}")]
        elif titulo:
            obras = (_api_json(f"{OPENALEX_API}/works?" + urllib.parse.urlencode(
                {"search": titulo, "per-page": "1"})).get("results") or [])
        else:
            obras = []
        for w in obras[:1]:
            for loc in [w.get("best_oa_location") or {}] + list(w.get("locations") or []):
                if loc.get("pdf_url"):
                    cands.append(loc["pdf_url"])
            oa = (w.get("open_access") or {}).get("oa_url")
            if oa:
                cands.append(oa)
            doi = doi or _extraer_doi((w.get("doi") or ""))
    except Exception as e:
        print(f"[ARGOS-WEB] OpenAlex no respondió: {e}", flush=True)

    # Semantic Scholar: otro índice con enlaces a PDF libres y a arXiv
    try:
        campos = "openAccessPdf,externalIds"
        if doi:
            obras = [_api_json(f"{S2_API}/paper/DOI:{urllib.parse.quote(doi)}?fields={campos}")]
        elif titulo:
            obras = (_api_json(f"{S2_API}/paper/search/match?" + urllib.parse.urlencode(
                {"query": titulo, "fields": campos})).get("data") or [])
        else:
            obras = []
        for w in obras[:1]:
            u = (w.get("openAccessPdf") or {}).get("url")
            if u:
                cands.append(u)
            ax = (w.get("externalIds") or {}).get("ArXiv")
            if ax:
                cands.append(f"https://arxiv.org/pdf/{ax}")
    except Exception as e:
        print(f"[ARGOS-WEB] Semantic Scholar no respondió: {e}", flush=True)

    # Quitar repetidos y la dirección original; arXiv primero (nunca pide captcha)
    vistos, salida = {url}, []
    for c in sorted(cands, key=lambda c: 0 if "arxiv.org" in c else 1):
        if c and c.startswith("http") and c not in vistos:
            vistos.add(c)
            salida.append(c)
    return salida[:6]


# ---------- Copia guardada en Internet Archive ----------

def _copia_archivada(url):
    """Busca la copia más reciente de la página en Internet Archive (web.archive.org).
    Devuelve (dirección_de_la_copia, fecha 'dd/mm/aaaa') o None."""
    try:
        data = _api_json(f"{WAYBACK_API}?" + urllib.parse.urlencode({"url": url}), timeout=10)
    except Exception as e:
        print(f"[ARGOS-WEB] Internet Archive no respondió: {e}", flush=True)
        return None
    snap = (data.get("archived_snapshots") or {}).get("closest") or {}
    if not snap.get("available") or not snap.get("url"):
        return None
    ts = snap.get("timestamp") or ""
    fecha = f"{ts[6:8]}/{ts[4:6]}/{ts[0:4]}" if len(ts) >= 8 else "fecha desconocida"
    # "id_" pide la página original, sin la barra de Internet Archive ni enlaces reescritos
    copia = re.sub(r"/web/(\d+)/", r"/web/\1id_/", snap["url"], count=1)
    if copia.startswith("http://web.archive.org/"):
        copia = "https://" + copia[len("http://"):]
    return copia, fecha


# ---------- Convertir lo descargado en documento ----------

def _doc_de_datos(final, tipo, datos):
    """Convierte bytes descargados en documento. Devuelve (doc, parser, html) —
    parser y html son None si era un PDF."""
    if len(datos) > NAV_MAX_BYTES:
        return ({"titulo": "Archivo muy grande", "tipo": "WEB", "url": final, "links": [],
                 "lineas": ["El archivo pasa de 25 MB y no se puede mostrar en la consola."]}, None, None)
    if "pdf" in tipo or datos[:5] == b"%PDF-":
        titulo, lineas = _pdf_a_lineas(datos)
        return {"titulo": titulo, "tipo": "PDF", "url": final, "links": [], "lineas": lineas}, None, None
    html_txt = _decodificar_html(datos, tipo)
    p = _HtmlATexto(final)
    try:
        p.feed(html_txt)
    except Exception:
        pass
    doc = {"titulo": nav_texto(p.titulo).strip() or _host(final), "tipo": "WEB", "url": final,
           "links": p.links, "lineas": _envolver(nav_texto("".join(p.partes)))}
    return doc, p, html_txt


def _con_aviso(doc, *aviso):
    """Pone unas líneas de aviso al principio del documento."""
    lineas = []
    for a in aviso:
        lineas += textwrap.wrap(nav_texto(a), NAV_COLS) or [""]
    doc["lineas"] = lineas + [""] + doc["lineas"]
    return doc


def _doc_bloqueado(url, quiere_pdf, busco_pdf):
    """Mensaje claro cuando la página pide captcha y no hay otra forma de leerla."""
    lineas = [
        "Este sitio pide comprobar que eres una persona (un captcha) antes de",
        "mostrar su contenido. Los captchas están hechos para resolverse a mano en un",
        "navegador gráfico, así que ArgosOS no puede pasar esa verificación.",
        "",
        "Lo que ArgosOS ya intentó por ti:",
        "* Buscar una copia guardada de la página en Internet Archive: no hay ninguna.",
    ]
    if busco_pdf:
        lineas.append("* Buscar el artículo gratis en arXiv, OpenAlex y Semantic Scholar: no está.")
    lineas += [
        "",
        "Qué puedes hacer:",
        "* Pulsa B (o ESC) para volver y abre otro resultado.",
    ]
    if quiere_pdf:
        lineas.append("* En Google Académico, prueba otro artículo con [PDF disponible].")
    lineas += [
        "* Para temas generales abre un resultado de Wikipedia (se lee sin captcha).",
        "* Si necesitas justo esta página, ábrela en el navegador de tu PC:",
        "  " + _url_corta(url, 76),
    ]
    return {"titulo": "Página protegida con captcha", "tipo": "WEB", "url": url, "links": [],
            "lineas": lineas, "temporal": True}


def _obtener_doc_real(url, quiere_pdf):
    info = _info_articulo(url) if quiere_pdf else {}
    bloqueado = False
    pagina = None
    error = None

    # 1) Wikipedia: siempre por su API (evita su verificación anti-robots)
    if not quiere_pdf:
        doc = _wikipedia_doc(url)
        if doc:
            return doc

    # 2) Descarga normal
    try:
        final, tipo, datos = _abrir(url)
        doc, p, html_txt = _doc_de_datos(final, tipo, datos)
        if not quiere_pdf or doc["tipo"] == "PDF":
            return doc
        # Se pidió el PDF y llegó la página del artículo: buscar su enlace al PDF
        pagina = doc
        info["doi"] = info.get("doi") or _extraer_doi(p.meta_doi)
        info["titulo"] = info.get("titulo") or nav_texto(p.meta_titulo or p.titulo).strip()
        pdf = _buscar_pdf_en_html(html_txt, final, p)
        if pdf and pdf not in (url, final):
            try:
                f2, t2, d2 = _abrir(pdf)
                doc2, _, _ = _doc_de_datos(f2, t2, d2)
                if doc2["tipo"] == "PDF":
                    return doc2
            except Bloqueado:
                bloqueado = True
            except Exception as e:
                print(f"[ARGOS-WEB] No se pudo bajar el PDF {pdf}: {e}", flush=True)
    except Bloqueado:
        bloqueado = True
    except Exception as e:
        if not quiere_pdf:
            raise
        error = e          # con PDF aún quedan los índices de acceso abierto

    # 3) PDF: buscar el mismo artículo en índices de acceso abierto
    if quiere_pdf:
        for alt in _pdf_alternativos(url, info):
            try:
                f3, t3, d3 = _abrir(alt)
                doc3, _, _ = _doc_de_datos(f3, t3, d3)
                if doc3["tipo"] == "PDF":
                    motivo = "pedía captcha" if bloqueado else "no estaba disponible"
                    print(f"[ARGOS-WEB] PDF libre encontrado en {alt}", flush=True)
                    return _con_aviso(doc3, f"(El PDF de la editorial {motivo}. Esta es una copia libre "
                                            f"del mismo artículo, tomada de {_host(f3)}.)")
            except Exception as e:
                print(f"[ARGOS-WEB] Copia libre {alt} no sirvió: {e}", flush=True)
        if pagina:
            aviso = ("(El PDF de este artículo pide captcha y no se encontró una copia libre. "
                     "Se muestra la página del artículo.)" if bloqueado else
                     "(No se encontró un PDF libre de este artículo. Se muestra su página web.)")
            return _con_aviso(pagina, aviso)

    if not bloqueado:
        raise error or RuntimeError("no se encontró el PDF del artículo")

    # 4) Página con captcha: copia guardada en Internet Archive
    copia = _copia_archivada(url)
    if copia:
        try:
            f4, t4, d4 = _abrir(copia[0])
            doc4, _, _ = _doc_de_datos(f4, t4, d4)
            doc4["url"] = url
            return _con_aviso(doc4, f"(Esta página pide captcha. Se muestra la copia guardada en "
                                    f"Internet Archive el {copia[1]}; puede estar desactualizada.)")
        except Exception as e:
            print(f"[ARGOS-WEB] La copia de Internet Archive no sirvió: {e}", flush=True)

    # 5) Nada funcionó: explicar en vez de dar error
    return _doc_bloqueado(url, quiere_pdf, quiere_pdf)


def nav_obtener_doc(url, quiere_pdf=False):
    """Descarga y convierte (con caché). Devuelve dict con titulo, tipo, lineas, links.
    Si la página pide captcha, prueba caminos alternativos (ver arriba)."""
    clave = ("PDF|" if quiere_pdf else "") + url
    with _nav_lock:
        ent = _nav_docs.get(clave)
        if ent and time.time() - ent[0] < CACHE_TTL_SEG:
            _nav_docs.move_to_end(clave)
            return ent[1]

    doc = _obtener_doc_real(url, quiere_pdf)

    # Los avisos de captcha se guardan solo 1 minuto (quizá luego la página sí abra)
    guardado = time.time() - (CACHE_TTL_SEG - 60 if doc.get("temporal") else 0)
    with _nav_lock:
        _nav_docs[clave] = (guardado, doc)
        while len(_nav_docs) > 30:
            _nav_docs.popitem(last=False)
    return doc


def nav_leer(url, pantalla=1, quiere_pdf=False):
    try:
        doc = nav_obtener_doc(url, quiere_pdf)
    except Exception as e:
        doc = {"titulo": "No se pudo abrir la página", "tipo": "WEB", "url": url, "links": [],
               "lineas": ["No se pudo descargar esta dirección:", _url_corta(url, 76), "",
                          f"Motivo: {limpiar_texto(str(getattr(e, 'reason', '') or e) or type(e).__name__, 200)}"]}
    lineas = doc["lineas"]
    total = max(1, (len(lineas) + NAV_LINEAS - 1) // NAV_LINEAS)
    pantalla = max(1, min(pantalla, total))
    trozo = lineas[(pantalla - 1) * NAV_LINEAS: pantalla * NAV_LINEAS]
    # Enlaces que aparecen en esta pantalla, con su ID corto
    nums = set(int(n) for n in re.findall(r"\[(\d+)\]", "\n".join(trozo)))
    out = [f"TITLE: {limpiar_texto(doc['titulo'], 76)}", f"KIND: {doc['tipo']}",
           f"URL: {_url_corta(doc['url'])}", f"SELF: {nav_id(doc['url'])}",
           f"PAGE: {pantalla}", f"PAGES: {total}"]
    for n, u in doc["links"]:
        if n in nums:
            out.append(f"LINK: {n} {nav_id(u)}")
    out.append("TEXT")
    out += [l[:NAV_COLS] for l in trozo]
    out.append("END")
    return "\n".join(out) + "\n"


# ==============================================================================
#  SERVIDOR HTTP MULTIUSUARIO
# ==============================================================================


def _argos_http_json(url, timeout=6):
    req = urllib.request.Request(
        url,
        headers={
            "User-Agent": "ARGOS-OS-Educativo/1.0 (https://tecnologicoargos.edu.ec)",
            "Accept": "application/json",
        },
    )
    ctx = globals().get("SSL_CTX")
    with urllib.request.urlopen(req, timeout=timeout, context=ctx) as resp:
        return json.loads(resp.read().decode("utf-8", errors="replace"))


def _argos_traducir(texto, src="es", dst="en"):
    texto = (texto or "").strip()[:220]
    src = src if src in ("es", "en") else "es"
    dst = dst if dst in ("es", "en") else ("en" if src == "es" else "es")
    if src == dst:
        dst = "en" if src == "es" else "es"

    trans = ""
    alt = ""
    fuente = "Traductor ARGOS"
    q = urllib.parse.quote(texto)

    try:
        u = f"https://translate.googleapis.com/translate_a/single?client=gtx&sl={src}&tl={dst}&dt=t&q={q}"
        data = _argos_http_json(u, timeout=6)
        if isinstance(data, list) and data and isinstance(data[0], list):
            partes = [seg[0] for seg in data[0] if isinstance(seg, list) and seg and seg[0]]
            trans = "".join(partes).strip()
            fuente = "Traductor (ES/EN)"
    except Exception:
        pass

    if not trans:
        try:
            u = f"https://api.mymemory.translated.net/get?q={q}&langpair={src}|{dst}"
            data = _argos_http_json(u, timeout=6)
            trans = ((data.get("responseData") or {}).get("translatedText") or "").strip()
            for m in (data.get("matches") or []):
                cand = (m.get("translation") or "").strip()
                if cand and cand.lower() != trans.lower():
                    alt = cand
                    break
            fuente = "MyMemory (ES/EN)"
        except Exception:
            pass

    if not trans:
        trans = "No se pudo traducir en este momento. Intenta otra palabra o frase."

    lineas = [
        f"SOURCE: {limpiar_texto(fuente, 40)}",
        f"SRC: {src}",
        f"DST: {dst}",
        f"ORIG: {limpiar_texto(texto, 220)}",
        f"TRANS: {limpiar_texto(trans, 240)}",
    ]
    if alt:
        lineas.append(f"ALT: {limpiar_texto(alt, 180)}")
    lineas.append("END")
    return "\n".join(lineas) + "\n"


def _argos_diccionario(palabra, lang="es"):
    palabra = (palabra or "").strip()[:64]
    lang = "en" if lang == "en" else "es"
    tipo = ""
    defs = []
    ejemplo = ""
    fuente = "Diccionario ARGOS"

    if lang == "en":
        try:
            u = f"https://api.dictionaryapi.dev/api/v2/entries/en/{urllib.parse.quote(palabra.lower())}"
            data = _argos_http_json(u, timeout=6)
            if isinstance(data, list) and data:
                entry = data[0]
                for m in (entry.get("meanings") or []):
                    if not tipo:
                        tipo = m.get("partOfSpeech") or ""
                    for d in (m.get("definitions") or []):
                        dt = (d.get("definition") or "").strip()
                        if dt and len(defs) < 3:
                            defs.append(dt)
                        if not ejemplo and d.get("example"):
                            ejemplo = d.get("example")
                fuente = "DictionaryAPI (EN)"
        except Exception:
            pass
    else:
        try:
            u = (
                "https://es.wiktionary.org/w/api.php?action=query&prop=extracts"
                f"&explaintext=1&redirects=1&format=json&titles={urllib.parse.quote(palabra.lower())}"
            )
            data = _argos_http_json(u, timeout=6)
            pages = (data.get("query") or {}).get("pages") or {}
            for pid, pg in pages.items():
                if str(pid) == "-1":
                    continue
                ext = pg.get("extract") or ""
                lines = [ln.strip() for ln in ext.splitlines()]
                i = 0
                while i < len(lines):
                    ln = lines[i]
                    if not ln:
                        i += 1
                        continue
                    if ln.startswith("===") and not tipo and "Etimolog" not in ln and "Pronunciac" not in ln and "Forma" not in ln:
                        t_cand = ln.strip("= ").strip()
                        if t_cand:
                            tipo = t_cand
                    elif re.match(r"^[1-5](?:\s+.*)?$", ln):
                        rest = re.sub(r"^[1-5]\s*", "", ln).strip()
                        if (not rest or (len(rest) < 35 and "." not in rest)) and (i + 1) < len(lines):
                            nxt = lines[i + 1]
                            if nxt and not nxt.startswith("=") and not re.match(r"^[1-9](?:\s|$)", nxt) and not nxt.lower().startswith("ejemplo:"):
                                d_clean = f"({rest}) {nxt}" if rest else nxt
                                i += 1
                            else:
                                d_clean = rest
                        else:
                            d_clean = rest
                        if len(d_clean) >= 18 and len(defs) < 3:
                            defs.append(d_clean)
                    elif not ejemplo and ln.lower().startswith("ejemplo:"):
                        ejemplo = ln[8:].strip()
                    i += 1
                if defs:
                    fuente = "Wikcionario (ES)"
                break
        except Exception:
            pass

        if not defs:
            try:
                u = f"https://es.wikipedia.org/api/rest_v1/page/summary/{urllib.parse.quote(palabra)}"
                data = _argos_http_json(u, timeout=6)
                ext = (data.get("extract") or "").strip()
                if ext:
                    tipo = tipo or (data.get("description") or "Concepto")
                    defs.append(ext)
                    fuente = "Wikipedia Escolar (ES)"
            except Exception:
                pass

    if not defs:
        defs.append("No se encontró definición exacta. Verifica la ortografía o prueba otra palabra.")

    lineas = [
        f"SOURCE: {limpiar_texto(fuente, 40)}",
        f"WORD: {limpiar_texto(palabra, 60)}",
        f"LANG: {lang}",
        f"TYPE: {limpiar_texto(tipo or 'Definición', 48)}",
    ]
    for i, d in enumerate(defs[:3], 1):
        lineas.append(f"DEF{i}: {limpiar_texto(d, 220)}")
    if ejemplo:
        lineas.append(f"EX1: {limpiar_texto(ejemplo, 180)}")
    lineas.append("END")
    return "\n".join(lineas) + "\n"

class ArgosGatewayHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def enviar_texto(self, codigo, texto):
        data = texto.encode("utf-8", errors="replace")
        self.send_response(codigo)
        self.send_header("Content-Type", "text/plain; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(data)
        self.close_connection = True

    def do_GET(self):
        parsed = urllib.parse.urlparse(self.path)
        qs = urllib.parse.parse_qs(parsed.query)

        _p_ed = urllib.parse.urlparse(self.path)
        if _p_ed.path == "/translate":
            _q = urllib.parse.parse_qs(_p_ed.query)
            _txt = (_q.get("q") or [""])[0].strip()
            _src = (_q.get("src") or ["es"])[0].strip().lower()
            _dst = (_q.get("dst") or ["en"])[0].strip().lower()
            if not _txt:
                self.enviar_texto(400, "ERROR: falta parametro q\n")
                return
            self.enviar_texto(200, _argos_traducir(_txt, _src, _dst))
            return
        if _p_ed.path == "/dict":
            _q = urllib.parse.parse_qs(_p_ed.query)
            _w = (_q.get("q") or [""])[0].strip()
            _lg = (_q.get("lang") or ["es"])[0].strip().lower()
            if not _w:
                self.enviar_texto(400, "ERROR: falta parametro q\n")
                return
            self.enviar_texto(200, _argos_diccionario(_w, _lg))
            return
        if parsed.path in ("/", "/health"):
            caps = f"PIL={'SI' if HAS_PIL else 'NO'} FFMPEG={'SI' if HAS_FFMPEG else 'NO'} YTDLP={'SI' if HAS_YTDLP else 'NO'} JS={'SI' if HAS_JS else 'NO'} PDF={'SI' if HAS_PYPDF else 'NO'}"
            self.enviar_texto(200, f"OK ARGOS-GATEWAY v4.3 (Scholar + YouTube HD 16:9 + Paginacion | {caps})\n")
            return

        if parsed.path == "/search":
            q = (qs.get("q") or [""])[0].strip()
            try:
                n = max(1, min(int((qs.get("n") or [str(MAX_RESULTS)])[0]), MAX_RESULTS))
            except ValueError:
                n = MAX_RESULTS
            try:
                page = max(1, min(int((qs.get("page") or ["1"])[0]), 100))
            except ValueError:
                page = 1
            if not q:
                self.enviar_texto(400, "ERROR: falta parametro q\n")
                return
            print(f"[ARGOS-SCHOLAR] '{q}' (n={n}, p={page}) desde {self.client_address[0]}", flush=True)
            fuente, res, has_more, tot = buscar_academico(q, n, page)
            print(f"[ARGOS-SCHOLAR] -> {len(res)} resultado(s) p={page} more={has_more} via {fuente}", flush=True)
            self.enviar_texto(200, formatear_respuesta(fuente, res, page=page, has_more=has_more, total_est=tot))
            return

        if parsed.path == "/yt/search":
            q = (qs.get("q") or [""])[0].strip()
            try:
                n = max(1, min(int((qs.get("n") or ["6"])[0]), 6))
            except ValueError:
                n = 6
            try:
                page = max(1, min(int((qs.get("page") or ["1"])[0]), 25))
            except ValueError:
                page = 1
            print(f"[ARGOS-YT] Buscando '{q}' (n={n}, p={page}) desde {self.client_address[0]}", flush=True)
            fuente, res, has_more, tot = buscar_youtube(q, n, page)
            print(f"[ARGOS-YT] -> {len(res)} video(s) p={page} more={has_more} tot={tot} via {fuente}", flush=True)
            self.enviar_texto(200, formatear_yt_search(fuente, res, page=page, has_more=has_more, total_disp=tot))
            return

        if parsed.path == "/yt/batch":
            vid = (qs.get("v") or ["DEMO_ARGOS"])[0].strip()
            try:
                start = max(0, int((qs.get("start") or ["0"])[0]))
            except ValueError:
                start = 0
            try:
                count = max(1, min(int((qs.get("count") or ["6"])[0]), 40))
            except ValueError:
                count = 6
            print(f"[ARGOS-YT] Batch HD v={vid} start={start} count={count}", flush=True)
            body = formatear_yt_batch(vid, start, count)
            self.enviar_texto(200, body)
            return

        if parsed.path == "/web/search":
            q = (qs.get("q") or [""])[0].strip()
            try:
                page = max(1, min(int((qs.get("page") or ["1"])[0]), 20))
            except ValueError:
                page = 1
            if not q:
                self.enviar_texto(400, "ERROR: falta parametro q\n")
                return
            print(f"[ARGOS-WEB] Buscando '{q}' p={page}", flush=True)
            self.enviar_texto(200, nav_buscar(q, page))
            return

        if parsed.path == "/web/read":
            ident = (qs.get("id") or [""])[0].strip()
            url = (qs.get("url") or [""])[0].strip()
            if ident:
                url = nav_url_de_id(ident) or ""
                if not url:
                    self.enviar_texto(200, "TITLE: Enlace caducado\nKIND: WEB\nURL: -\nSELF: -\nPAGE: 1\nPAGES: 1\nTEXT\n"
                                           "Este enlace ya no está en la memoria de la pasarela (se reinició).\n"
                                           "Vuelve a hacer la búsqueda.\nEND\n")
                    return
            if url and not url.startswith("http"):
                url = "https://" + url            # el usuario escribió "es.wikipedia.org/..."
            try:
                pant = max(1, int((qs.get("p") or ["1"])[0]))
            except ValueError:
                pant = 1
            quiere_pdf = (qs.get("pdf") or ["0"])[0] == "1"
            print(f"[ARGOS-WEB] Leyendo {url} pantalla={pant}{' (PDF)' if quiere_pdf else ''}", flush=True)
            self.enviar_texto(200, nav_leer(url, pant, quiere_pdf))
            return

        self.enviar_texto(404, "Rutas: /health | /search?q=tema | /yt/search?q=tema | /yt/batch?v=ID | /web/search?q= | /web/read?id=\n")

    def log_message(self, fmt, *args):
        pass


class ServidorArgos(ThreadingHTTPServer):
    # En Windows, SO_REUSEADDR deja que dos programas escuchen en el mismo puerto
    # y el tráfico llega a cualquiera de los dos. Se desactiva y se pide el puerto
    # en exclusiva, así se detecta de verdad si está ocupado.
    allow_reuse_address = (os.name != "nt")

    def server_bind(self):
        if os.name == "nt" and hasattr(socket, "SO_EXCLUSIVEADDRUSE"):
            self.socket.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
        super().server_bind()


def puerto_en_uso(p):
    """Devuelve None si el puerto está libre, "argos" si ya hay una pasarela de
    ARGOS en él, u "otro" si lo usa otro programa."""
    try:
        with socket.create_connection(("127.0.0.1", p), timeout=0.7):
            pass
    except OSError:
        return None
    try:
        with urllib.request.urlopen(f"http://127.0.0.1:{p}/health", timeout=2) as r:
            if b"ARGOS" in r.read(200):
                return "argos"
    except Exception:
        pass
    return "otro"


def main():
    puerto = PORT
    if len(sys.argv) > 1:
        try:
            puerto = int(sys.argv[1])
        except ValueError:
            pass
    srv = None
    candidatos = [puerto] + [p for p in PUERTOS_RESPALDO if p != puerto]
    for p in candidatos:
        uso = puerto_en_uso(p)
        if uso == "argos":
            print(f"[ARGOS-GW] Ya hay una pasarela de ARGOS encendida en el puerto {p}. No hace falta otra.", flush=True)
            sys.exit(0)
        if uso == "otro":
            print(f"[ARGOS-GW] Otro programa usa el puerto {p}. Probando otro...", flush=True)
            continue
        try:
            srv = ServidorArgos((HOST, p), ArgosGatewayHandler)
            puerto = p
            break
        except OSError as e:
            print(f"[ARGOS-GW] El puerto {p} está ocupado o bloqueado ({e}). Probando otro...", flush=True)
    if srv is None:
        print("[ARGOS-GW] No hay puerto libre. ¿Ya hay otra pasarela abierta? Ciérrala e intenta de nuevo.", flush=True)
        sys.exit(1)
    print("===================================================================", flush=True)
    print("  ARGOS OS - Pasarela Internet v4.3 (Paginación + YouTube HD 16:9 DAC)", flush=True)
    print(f"  Escuchando en http://{HOST}:{puerto}", flush=True)
    print(f"  Motores: Pillow={HAS_PIL} | ffmpeg={HAS_FFMPEG} | yt-dlp={HAS_YTDLP} | JavaScript={HAS_JS}", flush=True)
    if HAS_FFMPEG and HAS_YTDLP and HAS_JS:
        print(f"  YouTube: video fluido a {WIN_FPS} FPS listo", flush=True)
    else:
        faltan = [n for n, ok in (("ffmpeg", HAS_FFMPEG), ("yt-dlp", HAS_YTDLP), ("deno", HAS_JS)) if not ok]
        print(f"  YouTube: falta {', '.join(faltan)} -> se verá como GIF (storyboard).", flush=True)
        print('  Arreglo: py -m pip install --user -U "yt-dlp[default]" imageio-ffmpeg deno', flush=True)
    actualizar_ytdlp_en_fondo()
    print(f"  Lector de PDF: {'listo' if HAS_PYPDF else 'falta pypdf (py -m pip install --user pypdf)'}", flush=True)
    print("===================================================================", flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        print("\n[ARGOS-GW] Pasarela detenida.", flush=True)
        srv.server_close()


if __name__ == "__main__":
    main()
