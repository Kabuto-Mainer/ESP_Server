#!/bin/sh
# Renew the Let's Encrypt certificate and restart the containers.
# Intended for cron: nginx must be up so the webroot challenge is served.
set -eu
cd "$(dirname "$0")"

DOMAIN=climate-box.online

docker run --rm \
  -v "$PWD/letsencrypt:/etc/letsencrypt" \
  -v "$PWD/certbot-www:/var/www/certbot" \
  certbot/certbot renew --webroot -w /var/www/certbot \
    --no-random-sleep-on-renew --quiet

# Refresh the copies that nginx and mosquitto mount read-only.
docker run --rm \
  -v "$PWD/letsencrypt:/le:ro" \
  -v "$PWD/certs:/certs" \
  alpine sh -c "
    cp /le/live/$DOMAIN/fullchain.pem /certs/
    cp /le/live/$DOMAIN/privkey.pem /certs/
    cp /le/live/$DOMAIN/chain.pem /certs/
    chown -R 1883:1883 /certs
    chmod 640 /certs/privkey.pem
    chmod 644 /certs/fullchain.pem /certs/chain.pem
  "

docker compose restart mosquitto nginx
