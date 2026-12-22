FROM python:3.12-slim
RUN apt-get update && apt-get install -y --no-install-recommends ffmpeg && rm -rf /var/lib/apt/lists/*
# yt-dlp[default] + deno: YouTube exige un motor de JavaScript para dar el enlace del video
RUN pip install --no-cache-dir pillow "yt-dlp[default]" deno pypdf
WORKDIR /app
COPY argos_scholar_gateway.py /app/argos_scholar_gateway.py
ENV PORT=8080
EXPOSE 8080
CMD ["python3", "-u", "/app/argos_scholar_gateway.py"]
