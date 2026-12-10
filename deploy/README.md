# deploy

Готовые конфиги для VPS: Mosquitto (MQTT/TLS + WebSocket + внутренний MQTT
для API), backend `../api` и nginx со статическим сайтом из `../cloud`.

Полная инструкция — [../docs/CLOUD.md](../docs/CLOUD.md).

Быстрый старт (из этой папки):

```bash
mkdir -p certs certbot-www letsencrypt

# 1. DNS A -> IP VPS.
# 2. Сертификат (порт 80 свободен):
docker run --rm -p 80:80 \
  -v "$PWD/letsencrypt:/etc/letsencrypt" \
  -v "$PWD/certbot-www:/var/www/certbot" \
  certbot/certbot certonly --standalone --non-interactive \
  --agree-tos --register-unsafely-without-email -d climate-box.online

# 3. Копии сертификатов для nginx/mosquitto:
docker run --rm -v "$PWD/letsencrypt:/le:ro" -v "$PWD/certs:/certs" alpine sh -c '
  cp /le/live/climate-box.online/fullchain.pem /certs/
  cp /le/live/climate-box.online/privkey.pem /certs/
  cp /le/live/climate-box.online/chain.pem /certs/
  chown -R 1883:1883 /certs
  chmod 640 /certs/privkey.pem
  chmod 644 /certs/fullchain.pem /certs/chain.pem'

# 4. Пользователи брокера: fabric-server (ESP) и fabric-api (backend).
docker run --rm -v "$PWD/mosquitto:/mosquitto/config" eclipse-mosquitto:2 \
  mosquitto_passwd -c -b /mosquitto/config/passwd fabric-server 'ПАРОЛЬ_ESP'
docker run --rm -v "$PWD/mosquitto:/mosquitto/config" eclipse-mosquitto:2 \
  mosquitto_passwd -b /mosquitto/config/passwd fabric-api 'ПАРОЛЬ_API'
docker run --rm -v "$PWD/mosquitto:/mosquitto/config" alpine sh -c \
  'chown 1883:1883 /mosquitto/config/passwd && chmod 640 /mosquitto/config/passwd'

# 5. Пароль API для compose:
printf 'API_MQTT_PASS=ПАРОЛЬ_API\n' > .env
chmod 600 .env

# 6. Запуск.
docker compose up -d --build

# 7. Продление (cron, каждый день):
( crontab -l 2>/dev/null; echo '17 3 * * * /opt/fabric/deploy/renew.sh >> /opt/fabric/deploy/renew.log 2>&1' ) | crontab -
```

Порты: 80/443 (nginx), 8883 (MQTT/TLS для ESP). Порты 1883 и 8083 наружу
не публикуются: 1883 — только для контейнера API, 8083 — через nginx `/mqtt`.
