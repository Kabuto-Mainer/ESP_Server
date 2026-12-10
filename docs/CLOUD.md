# Облачный релей: VPS + Mosquitto + nginx

> **Статус v0.4:** облако снова включено в сборку. ESP публикует новую
> модель климата (6 параметров), локальный сайт и ESP-NOW работают и без
> брокера. Облачный сайт `cloud/` переведён на те же уставки и исполнители.

Схема:

```
ESP32 server ──mqtts://domain:8883──▶ Mosquitto ──◀── mqtt://mosquitto:1883 ── API ──◀── HTTPS/SSE ── браузер
                                        ▲                                        (FastAPI + SQLite)
                                        └── nginx: статический сайт cloud/
```

- ESP32 публикует состояние в `fabric/<id>/state` (retained) и статус в
  `fabric/<id>/status` (LWT). В состоянии есть номер платы `no` из прошивки.
- Backend подписан на `fabric/+/state` и `fabric/+/status`, привязывает
  номер `no` к реальному `id` платы и отдаёт данные только владельцу номера.
- Сайт не подключается к MQTT: он логинится в API, получает состояние по
  SSE и отправляет команды через `POST /api/target`.
- Брокер и сайт живут на одном VPS. Сайт статический, аккаунты и SQLite —
  в контейнере `api`.

## 1. VPS и DNS

Где арендовать и сколько это стоит — [VPS.md](VPS.md). Минимально
достаточно 1 vCPU / 1 ГБ (Mosquitto + nginx). Нужны:

- Ubuntu 22.04/24.04 (или любой Linux с Docker);
- домен, A-запись которого указывает на IP VPS;
- открытые порты **80**, **443**, **8883/tcp** в файрволе и у провайдера.
- порты 1883 и 8083 наружу не открывать: 1883 доступен только контейнеру
  `api` внутри compose-сети, 8083 — только через nginx.

```bash
sudo apt update
sudo apt install -y docker.io docker-compose-plugin git
sudo ufw allow 80,443,8883/tcp
```

## 2. Код и конфиги

```bash
git clone <repo> fabric && cd fabric/deploy
mkdir -p certs mosquitto certbot-www letsencrypt
```

Ничего копировать внутри `deploy/mosquitto` не нужно: конфиг и ACL уже лежат
на месте. В `nginx/default.conf` замените `climate-box.online` на ваш домен,
если он другой. ACL привязывает ESP к его client id через `%c`, поэтому при
прошивке новой платы менять ACL не требуется.

## 3. TLS-сертификат

> Ниже вариант с certbot на хосте. В этом репозитории используется более
> простой вариант — certbot в контейнере; готовые команды есть в
> [deploy/README.md](../deploy/README.md), а продление — в
> `deploy/renew.sh` (cron).

Вариант с certbot (порт 80 должен быть свободен):

```bash
sudo apt install -y certbot
sudo certbot certonly --standalone -d example.com
```

Скопируйте сертификаты в `deploy/certs/`:

```bash
sudo cp /etc/letsencrypt/live/example.com/fullchain.pem certs/
sudo cp /etc/letsencrypt/live/example.com/privkey.pem  certs/
sudo cp /etc/letsencrypt/live/example.com/chain.pem    certs/
# Mosquitto inside the container runs as uid 1883; nginx master runs as root.
sudo chown -R 1883:1883 certs
sudo chmod 640 certs/privkey.pem
sudo chmod 644 certs/fullchain.pem certs/chain.pem
```

Продление. nginx уже занимает 80-й порт, поэтому обновляем через webroot
(каталог `certbot-www` примонтирован в nginx как
`/.well-known/acme-challenge`):

```bash
sudo tee /etc/letsencrypt/renewal-hooks/deploy/fabric.sh >/dev/null <<'EOF'
#!/bin/sh
cd /opt/fabric/deploy
cp /etc/letsencrypt/live/example.com/fullchain.pem certs/
cp /etc/letsencrypt/live/example.com/privkey.pem certs/
cp /etc/letsencrypt/live/example.com/chain.pem certs/
chown -R 1883:1883 certs
chmod 640 certs/privkey.pem
docker compose restart mosquitto nginx
EOF
sudo chmod +x /etc/letsencrypt/renewal-hooks/deploy/fabric.sh

sudo certbot renew --webroot -w /opt/fabric/deploy/certbot-www --dry-run
```

Certbot's systemd timer calls `certbot renew` without extra flags, so add the
webroot authenticator to the renewal config:

```bash
sudo sed -i 's/^authenticator = .*/authenticator = webroot/' \
  /etc/letsencrypt/renewal/example.com.conf
sudo sed -i '/^\[renewalparams\]/a webroot_path = /opt/fabric/deploy/certbot-www' \
  /etc/letsencrypt/renewal/example.com.conf
```

Для теста можно сгенерировать self-signed сертификат, но ESP32 с
certificate bundle его не примет без замены корня.

## 4. Пользователи и ACL

Создайте файл паролей (в контейнере, с RW-монтированием конфига):

```bash
docker run --rm -v "$PWD/mosquitto:/mosquitto/config" \
  eclipse-mosquitto:2 \
  mosquitto_passwd -c -b /mosquitto/config/passwd fabric-server 'ДЛИННЫЙ_ПАРОЛЬ_1'

docker run --rm -v "$PWD/mosquitto:/mosquitto/config" \
  eclipse-mosquitto:2 \
  mosquitto_passwd -b /mosquitto/config/passwd fabric-api 'ДЛИННЫЙ_ПАРОЛЬ_2'
```

Права:

```bash
docker run --rm -v "$PWD/mosquitto:/mosquitto/config" alpine sh -c \
  'chown 1883:1883 /mosquitto/config/passwd && chmod 640 /mosquitto/config/passwd'
```

`fabric-server` — учётка ESP: через `%c` (client id) она может писать только
свои `state`/`status` и читать свои `set`/`get`. `fabric-api` — учётка
backend: читает состояния всех плат и публикует команды. Пароль `fabric-api`
кладётся в `deploy/.env` как `API_MQTT_PASS`; в браузере он не используется.

> Пароли сайта хранятся в SQLite в виде scrypt-хешей. Пароль `fabric-api`
> знает только контейнер API.

## 5. Запуск

```bash
printf 'API_MQTT_PASS=ДЛИННЫЙ_ПАРОЛЬ_2\n' > .env
chmod 600 .env
docker compose up -d --build
docker compose logs -f mosquitto
docker compose logs -f api
```

Проверка извне:

```bash
curl -s https://example.com/api/health
# {"ok":true,"mqtt":true}

docker run --rm --network host -v /etc/ssl/certs:/etc/ssl/certs:ro \
  eclipse-mosquitto:2 mosquitto_sub -h example.com -p 8883 \
  --cafile /etc/ssl/certs/ca-certificates.crt \
  -u fabric-api -P 'ДЛИННЫЙ_ПАРОЛЬ_2' -t 'fabric/#' -v
```

## 6. Настройка ESP32

1. В прошивке задайте номер платы: `CONFIG_SERVER_DEVICE_NO` (menuconfig →
   Fabric server → Identity, или `server/sdkconfig.defaults`). Он публикуется
   в состоянии как `no`; по нему сайт привязывает аккаунт к ESP.
2. Подключитесь к точке доступа сервера (или его IP в LAN).
3. «Настройки» → «Облако (MQTT)»:
   - URI: `mqtts://example.com:8883`
   - Пользователь: `fabric-server`
   - Пароль: `ДЛИННЫЙ_ПАРОЛЬ_1`
   - Префикс: `fabric`
   - Галочка «Включить облачный релей».
4. Сохраните. В логах ESP: `cloud link -> mqtts://...`, затем
   `connected to broker`.
5. На дисплее/в состоянии появится «облако: онлайн». Через несколько секунд
   backend увидит `no` и запомнит связку `no → fabric-xxxxxx`.

## 7. Сайт

Откройте `https://example.com`. На форме три поля:

- **Ник** — имя аккаунта (3–24 символа);
- **Пароль** — минимум 6 символов;
- **Номер ESP** — тот же `CONFIG_SERVER_DEVICE_NO`, что в прошивке.

Кнопка «Зарегистрироваться» создаёт аккаунт и привязывает номер ESP к нему;
кнопка «Войти» используется для существующего аккаунта (номер при входе можно
не заполнять). Пароль хранится в SQLite как scrypt-хеш, в браузере — только
cookie сессии.

> Регистрация открыта: номер ESP занимается первым зарегистрировавшимся.
> Регистрируйте свои номера сразу после установки. Если нужен закрытый
> инстанс, проще задать в прошивке длинный случайный номер, а не `1`.

Сайт можно хостить и отдельно (GitHub Pages, Netlify, S3), но тогда ему нужен
HTTPS-доступ к `/api/` на этом VPS; статической папки `cloud/` уже недостаточно.

## 8. Альтернатива без VPS

- **HiveMQ Cloud / EMQX Cloud** (free tier): создайте кластер, пользователей
  и ACL; ESP укажет `mqtts://<cluster>:8883`. Для сайта всё равно нужен
  backend `api/` (аккаунты и SQLite) — его можно разместить на любом хосте.
- Публичные брокеры без пароля **не используйте**: любой сможет управлять
  климатом и читать телеметрию.

## 9. Топики и payload

| Топик | Направление | Retain | Payload |
|---|---|---|---|
| `<prefix>/<id>/state` | ESP → API | да | JSON состояния (как `/api/state`), поле `no` — номер платы |
| `<prefix>/<id>/status` | ESP → API | да | `online` / `offline` (LWT) |
| `<prefix>/<id>/set` | API → ESP | нет | JSON-патч цели |
| `<prefix>/<id>/get` | API → ESP | нет | `{}` — запросить состояние |

Номер `no` — это `CONFIG_SERVER_DEVICE_NO` из прошивки. Backend запоминает
`no → id` по первому состоянию и хранит связку в SQLite (`devices`).

Патч цели — те же поля, что у `POST /api/target`:

```json
{"power":1}
{"loop_mask":31}
{"temp_c_x100":2400}
{"rh_x100":6000}
{"co2":800}
{"lux":300}
{"soil_pct":50}
{"manual":true,"pwm":[300,250,0,1000,600,600,400],"relays":3}
```

Поля можно комбинировать. Сервер увеличивает `revision`, сохраняет цель в
NVS и рассылает TARGET контроллеру.

## 10. Диагностика

- `docker compose logs mosquitto` — TLS-ошибки, отказы ACL.
- `docker compose logs api` — вход в MQTT, регистрации, ошибки публикации.
- `curl -s https://example.com/api/health` — `mqtt: true` значит, что API
  подключён к брокеру.
- `openssl s_client -connect example.com:8883 -servername example.com` —
  проверить цепочку.
- Сайт пишет «устройство: не найдено» — ESP ещё не присылал состояние с
  нужным `no`. Проверьте, что в прошивке задан `CONFIG_SERVER_DEVICE_NO`,
  и что в `state` есть поле `no`.
- Команды возвращают 409 — номер зарегистрирован, но backend ещё не видел
  плату с этим номером. Дождитесь первого `state` или нажмите «Войти» снова.
- Если браузер не подключается, а ESP подключается: проверьте 443 в файрволе
  и `docker compose ps` (контейнер `api` должен быть `Up`).
- `retain` означает, что сайт увидит последнее состояние сразу после
  подписки API, даже если ESP офлайн; поле `status` покажет `offline`.

## 11. Безопасность

- Только TLS (8883 и HTTPS), анонимный доступ выключен.
- Пароли сайта хранятся в SQLite как scrypt-хеши; в браузере — только
  HttpOnly/Secure cookie сессии. Пароль `fabric-api` есть только у backend.
- ACL привязывает ESP к client id через `%c`: плата не может писать в топики
  другой платы. Backend проверяет, что запрошенный номер принадлежит
  вошедшему пользователю.
- Регистрация открыта и работает по принципу «кто первый занял номер».
  Регистрируйте свои номера сразу; для публичного инстанса лучше задать в
  прошивке длинный случайный номер вместо `1`.
- Регулярно обновляйте Mosquitto/nginx/API и продлевайте сертификат.
- Локальный HTTP-сайт ESP не выставляйте в интернет: для внешнего доступа
  есть облачный путь.
