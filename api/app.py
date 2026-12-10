"""Fabric cloud API: accounts, device binding and MQTT bridge.

The browser never talks to the MQTT broker directly: it logs in here and
receives state over Server-Sent Events. Commands are published with the
internal ``fabric-api`` broker account, and every request is checked
against the device number bound to the account.
"""

from __future__ import annotations

import asyncio
import base64
import hashlib
import hmac
import json
import logging
import os
import re
import secrets
import sqlite3
import threading
import time
from collections import defaultdict, deque
from contextlib import asynccontextmanager
from typing import Any

import paho.mqtt.client as mqtt
from fastapi import Depends, FastAPI, HTTPException, Request, Response
from fastapi.responses import JSONResponse, StreamingResponse
from pydantic import BaseModel, Field

logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(message)s")
log = logging.getLogger("fabric.api")

DB_PATH = os.environ.get("FABRIC_DB", "/data/fabric.db")
MQTT_HOST = os.environ.get("MQTT_HOST", "mosquitto")
MQTT_PORT = int(os.environ.get("MQTT_PORT", "1883"))
MQTT_USER = os.environ.get("MQTT_USER", "fabric-api")
MQTT_PASS = os.environ.get("MQTT_PASS", "")
PREFIX = os.environ.get("FABRIC_PREFIX", "fabric")

COOKIE = "fabric_session"
COOKIE_SECURE = os.environ.get("COOKIE_SECURE", "1") == "1"
SESSION_TTL = 30 * 24 * 3600

NICK_RE = re.compile(r"^[A-Za-z0-9_.-]{3,24}$")
ESP_RE = re.compile(r"^[A-Za-z0-9_-]{1,32}$")
TARGET_KEYS = {
    "power",
    "loop_mask",
    "manual",
    "temp_c_x100",
    "rh_x100",
    "co2",
    "lux",
    "soil_pct",
    "pwm",
    "relays",
}

# --- SQLite ----------------------------------------------------------------


def db_connect() -> sqlite3.Connection:
    con = sqlite3.connect(DB_PATH, timeout=10)
    con.row_factory = sqlite3.Row
    con.execute("PRAGMA busy_timeout=5000")
    return con


def db_init() -> None:
    parent = os.path.dirname(DB_PATH)
    if parent:
        os.makedirs(parent, exist_ok=True)
    con = db_connect()
    con.executescript(
        """
        PRAGMA journal_mode=WAL;

        CREATE TABLE IF NOT EXISTS users (
            id         INTEGER PRIMARY KEY AUTOINCREMENT,
            nick       TEXT NOT NULL COLLATE NOCASE UNIQUE,
            pass_hash  TEXT NOT NULL,
            esp_no     TEXT NOT NULL UNIQUE,
            created_at INTEGER NOT NULL
        );

        CREATE TABLE IF NOT EXISTS sessions (
            token      TEXT PRIMARY KEY,
            user_id    INTEGER NOT NULL REFERENCES users(id) ON DELETE CASCADE,
            expires_at INTEGER NOT NULL
        );

        CREATE TABLE IF NOT EXISTS devices (
            esp_no     TEXT PRIMARY KEY,
            device_id  TEXT NOT NULL,
            updated_at INTEGER NOT NULL
        );
        """
    )
    con.commit()
    con.close()


# --- passwords and sessions ------------------------------------------------


def hash_password(password: str) -> str:
    salt = secrets.token_bytes(16)
    digest = hashlib.scrypt(
        password.encode("utf-8"), salt=salt, n=2**14, r=8, p=1, dklen=32
    )
    return "scrypt$16384$8$1${}${}".format(
        base64.b64encode(salt).decode("ascii"),
        base64.b64encode(digest).decode("ascii"),
    )


def verify_password(password: str, stored: str) -> bool:
    try:
        algo, n, r, p, salt_b64, digest_b64 = stored.split("$")
        if algo != "scrypt":
            return False
        salt = base64.b64decode(salt_b64)
        expected = base64.b64decode(digest_b64)
        actual = hashlib.scrypt(
            password.encode("utf-8"),
            salt=salt,
            n=int(n),
            r=int(r),
            p=int(p),
            dklen=len(expected),
        )
        return hmac.compare_digest(actual, expected)
    except (ValueError, TypeError):
        return False


def new_session(con: sqlite3.Connection, user_id: int) -> str:
    token = secrets.token_urlsafe(32)
    con.execute(
        "INSERT INTO sessions(token, user_id, expires_at) VALUES(?,?,?)",
        (token, user_id, int(time.time()) + SESSION_TTL),
    )
    con.commit()
    return token


def set_cookie(response: Response, token: str, remember: bool) -> None:
    options: dict[str, Any] = {
        "key": COOKIE,
        "value": token,
        "httponly": True,
        "secure": COOKIE_SECURE,
        "samesite": "lax",
        "path": "/",
    }
    if remember:
        options["max_age"] = SESSION_TTL
    response.set_cookie(**options)


def current_user(request: Request) -> sqlite3.Row:
    token = request.cookies.get(COOKIE)
    if not token:
        raise HTTPException(status_code=401, detail="Требуется вход")
    con = db_connect()
    try:
        row = con.execute(
            """
            SELECT u.id, u.nick, u.esp_no, s.expires_at
              FROM sessions s
              JOIN users u ON u.id = s.user_id
             WHERE s.token = ?
            """,
            (token,),
        ).fetchone()
        if row is None or row["expires_at"] < int(time.time()):
            con.execute("DELETE FROM sessions WHERE token = ?", (token,))
            con.commit()
            raise HTTPException(status_code=401, detail="Сессия истекла")
        return row
    finally:
        con.close()


# --- rate limiting ---------------------------------------------------------

_attempts: dict[str, deque[float]] = defaultdict(deque)
_attempts_lock = threading.Lock()


def rate_limit(key: str, limit: int, window: int) -> None:
    now = time.time()
    with _attempts_lock:
        bucket = _attempts[key]
        while bucket and bucket[0] < now - window:
            bucket.popleft()
        if len(bucket) >= limit:
            raise HTTPException(status_code=429, detail="Слишком много попыток, попробуйте позже")
        bucket.append(now)


def client_ip(request: Request) -> str:
    return request.headers.get("x-real-ip") or (
        request.client.host if request.client else "unknown"
    )


# --- MQTT bridge -----------------------------------------------------------

mqtt_client: mqtt.Client | None = None
mqtt_connected = False
loop: asyncio.AbstractEventLoop | None = None
subscribers: set["Subscriber"] = set()
id_to_no: dict[str, str] = {}
latest_state: dict[str, dict[str, Any]] = {}
latest_status: dict[str, str] = {}


class Subscriber:
    def __init__(self, esp_no: str) -> None:
        self.esp_no = esp_no
        self.queue: asyncio.Queue[tuple[str, Any]] = asyncio.Queue(maxsize=64)


def remember_device(esp_no: str, device_id: str) -> None:
    if id_to_no.get(device_id) == esp_no:
        return
    id_to_no[device_id] = esp_no
    con = db_connect()
    try:
        con.execute(
            "DELETE FROM devices WHERE device_id = ? AND esp_no <> ?",
            (device_id, esp_no),
        )
        con.execute(
            """
            INSERT INTO devices(esp_no, device_id, updated_at) VALUES(?,?,?)
            ON CONFLICT(esp_no) DO UPDATE
               SET device_id = excluded.device_id,
                   updated_at = excluded.updated_at
            """,
            (esp_no, device_id, int(time.time())),
        )
        con.commit()
    finally:
        con.close()


def lookup_device(esp_no: str) -> str | None:
    con = db_connect()
    try:
        row = con.execute(
            "SELECT device_id FROM devices WHERE esp_no = ?", (esp_no,)
        ).fetchone()
        return row["device_id"] if row else None
    finally:
        con.close()


def dispatch(device_id: str, kind: str, payload: Any) -> None:
    esp_no = id_to_no.get(device_id)
    if not esp_no:
        return
    for sub in list(subscribers):
        if sub.esp_no != esp_no:
            continue
        try:
            sub.queue.put_nowait((kind, payload))
        except asyncio.QueueFull:
            log.warning("SSE queue full for esp %s", esp_no)


def on_connect(client: mqtt.Client, userdata: Any, flags: Any, reason_code: Any,
               properties: Any = None) -> None:
    global mqtt_connected
    mqtt_connected = reason_code == 0
    if mqtt_connected:
        client.subscribe([(f"{PREFIX}/+/state", 1), (f"{PREFIX}/+/status", 1)])
        log.info("MQTT connected, subscribed to %s/+/state and status", PREFIX)
    else:
        log.error("MQTT connect failed: %s", reason_code)


def on_disconnect(client: mqtt.Client, userdata: Any, *args: Any) -> None:
    global mqtt_connected
    mqtt_connected = False
    log.warning("MQTT disconnected")


def on_message(client: mqtt.Client, userdata: Any, msg: mqtt.MQTTMessage) -> None:
    try:
        parts = msg.topic.split("/")
        if len(parts) != 3 or parts[0] != PREFIX:
            return
        device_id, kind = parts[1], parts[2]
        text = msg.payload.decode("utf-8", "replace")
        if kind == "state":
            data = json.loads(text)
            if not isinstance(data, dict):
                return
            esp_no = str(data.get("no", "")).strip()
            if esp_no:
                remember_device(esp_no, device_id)
            latest_state[device_id] = data
            if loop is not None:
                loop.call_soon_threadsafe(dispatch, device_id, "state", data)
        elif kind == "status":
            online = text.strip() == "online"
            latest_status[device_id] = "online" if online else "offline"
            if loop is not None:
                loop.call_soon_threadsafe(
                    dispatch, device_id, "status", {"online": online}
                )
    except Exception:
        log.exception("bad MQTT message on %s", msg.topic)


def sse(event: str, data: Any) -> str:
    return f"event: {event}\ndata: {json.dumps(data, ensure_ascii=False)}\n\n"


# --- API models ------------------------------------------------------------


class RegisterIn(BaseModel):
    nick: str = Field(min_length=3, max_length=24)
    password: str = Field(min_length=6, max_length=128)
    esp_no: str = Field(min_length=1, max_length=32)
    remember: bool = True


class LoginIn(BaseModel):
    nick: str = Field(min_length=1, max_length=24)
    password: str = Field(min_length=1, max_length=128)
    remember: bool = True


# --- application -----------------------------------------------------------


@asynccontextmanager
async def lifespan(app: FastAPI):
    global loop, mqtt_client
    loop = asyncio.get_running_loop()
    db_init()

    con = db_connect()
    for row in con.execute("SELECT esp_no, device_id FROM devices"):
        id_to_no[row["device_id"]] = row["esp_no"]
    con.close()

    mqtt_client = mqtt.Client(
        mqtt.CallbackAPIVersion.VERSION2, client_id="fabric-api"
    )
    if MQTT_USER:
        mqtt_client.username_pw_set(MQTT_USER, MQTT_PASS)
    mqtt_client.on_connect = on_connect
    mqtt_client.on_disconnect = on_disconnect
    mqtt_client.on_message = on_message
    mqtt_client.reconnect_delay_set(1, 30)
    mqtt_client.connect_async(MQTT_HOST, MQTT_PORT, keepalive=30)
    mqtt_client.loop_start()
    log.info("connecting to MQTT %s:%s", MQTT_HOST, MQTT_PORT)

    yield

    mqtt_client.loop_stop()
    mqtt_client.disconnect()


app = FastAPI(title="Fabric", lifespan=lifespan)


@app.post("/api/register")
def register(body: RegisterIn, request: Request) -> Response:
    nick = body.nick.strip()
    esp_no = body.esp_no.strip()
    if not NICK_RE.fullmatch(nick):
        raise HTTPException(status_code=400, detail="Ник: 3–24 символа, латиница, цифры, . _ -")
    if not ESP_RE.fullmatch(esp_no):
        raise HTTPException(status_code=400, detail="Номер ESP: 1–32 символа, латиница, цифры, _ -")
    rate_limit(f"reg:{client_ip(request)}", 10, 3600)

    con = db_connect()
    try:
        if con.execute("SELECT 1 FROM users WHERE nick = ?", (nick,)).fetchone():
            raise HTTPException(status_code=409, detail="Этот ник уже занят")
        if con.execute("SELECT 1 FROM users WHERE esp_no = ?", (esp_no,)).fetchone():
            raise HTTPException(
                status_code=409, detail="Этот номер ESP уже привязан к аккаунту"
            )
        cur = con.execute(
            "INSERT INTO users(nick, pass_hash, esp_no, created_at) VALUES(?,?,?,?)",
            (nick, hash_password(body.password), esp_no, int(time.time())),
        )
        con.commit()
        token = new_session(con, int(cur.lastrowid))
    except sqlite3.IntegrityError:
        con.rollback()
        raise HTTPException(status_code=409, detail="Ник или номер ESP уже заняты")
    finally:
        con.close()

    response = JSONResponse({"nick": nick, "esp_no": esp_no})
    set_cookie(response, token, body.remember)
    log.info("registered %s for esp %s", nick, esp_no)
    return response


@app.post("/api/login")
def login(body: LoginIn, request: Request) -> Response:
    rate_limit(f"login:{client_ip(request)}", 20, 300)
    con = db_connect()
    try:
        row = con.execute(
            "SELECT id, nick, esp_no, pass_hash FROM users WHERE nick = ?",
            (body.nick.strip(),),
        ).fetchone()
        if row is None or not verify_password(body.password, row["pass_hash"]):
            raise HTTPException(status_code=401, detail="Неверный ник или пароль")
        token = new_session(con, int(row["id"]))
    finally:
        con.close()

    response = JSONResponse({"nick": row["nick"], "esp_no": row["esp_no"]})
    set_cookie(response, token, body.remember)
    return response


@app.post("/api/logout")
def logout(request: Request, response: Response) -> dict[str, bool]:
    token = request.cookies.get(COOKIE)
    if token:
        con = db_connect()
        try:
            con.execute("DELETE FROM sessions WHERE token = ?", (token,))
            con.commit()
        finally:
            con.close()
    response.delete_cookie(COOKIE, path="/")
    return {"ok": True}


@app.get("/api/me")
def me(user: sqlite3.Row = Depends(current_user)) -> dict[str, Any]:
    device_id = lookup_device(user["esp_no"])
    return {
        "nick": user["nick"],
        "esp_no": user["esp_no"],
        "device_id": device_id,
    }


@app.get("/api/events")
async def events(request: Request, user: sqlite3.Row = Depends(current_user)):
    sub = Subscriber(user["esp_no"])
    subscribers.add(sub)

    async def stream():
        try:
            yield ": connected\n\n"
            device_id = lookup_device(user["esp_no"])
            yield sse(
                "hello",
                {
                    "nick": user["nick"],
                    "esp_no": user["esp_no"],
                    "device_id": device_id,
                    "online": latest_status.get(device_id) == "online"
                    if device_id
                    else False,
                    "state": latest_state.get(device_id) if device_id else None,
                },
            )
            if device_id is None:
                yield sse("waiting", {"esp_no": user["esp_no"]})

            while True:
                if await request.is_disconnected():
                    break
                try:
                    kind, payload = await asyncio.wait_for(sub.queue.get(), timeout=15)
                except asyncio.TimeoutError:
                    yield ": ping\n\n"
                    continue
                yield sse(kind, payload)
        finally:
            subscribers.discard(sub)

    return StreamingResponse(
        stream(),
        media_type="text/event-stream",
        headers={
            "Cache-Control": "no-cache",
            "X-Accel-Buffering": "no",
            "Connection": "keep-alive",
        },
    )


@app.post("/api/target")
def target(patch: dict[str, Any], user: sqlite3.Row = Depends(current_user)) -> dict[str, bool]:
    if not patch:
        raise HTTPException(status_code=400, detail="Пустой патч")
    unknown = set(patch) - TARGET_KEYS
    if unknown:
        raise HTTPException(status_code=400, detail=f"Неизвестные поля: {', '.join(sorted(unknown))}")

    def is_int(value: Any, low: int, high: int) -> bool:
        return isinstance(value, int) and not isinstance(value, bool) and low <= value <= high

    if "power" in patch and not isinstance(patch["power"], (bool, int)):
        raise HTTPException(status_code=400, detail="Некорректный power")
    if "manual" in patch and not isinstance(patch["manual"], (bool, int)):
        raise HTTPException(status_code=400, detail="Некорректный manual")
    if "loop_mask" in patch and not is_int(patch["loop_mask"], 0, 31):
        raise HTTPException(status_code=400, detail="Некорректный loop_mask")
    if "temp_c_x100" in patch and not is_int(patch["temp_c_x100"], -1000, 6000):
        raise HTTPException(status_code=400, detail="Некорректный temp_c_x100")
    if "rh_x100" in patch and not is_int(patch["rh_x100"], 0, 10000):
        raise HTTPException(status_code=400, detail="Некорректный rh_x100")
    if "co2" in patch and not is_int(patch["co2"], 400, 5000):
        raise HTTPException(status_code=400, detail="Некорректный co2")
    if "lux" in patch and not is_int(patch["lux"], 0, 20000):
        raise HTTPException(status_code=400, detail="Некорректный lux")
    if "soil_pct" in patch and not is_int(patch["soil_pct"], 0, 100):
        raise HTTPException(status_code=400, detail="Некорректный soil_pct")
    if "relays" in patch and not is_int(patch["relays"], 0, 15):
        raise HTTPException(status_code=400, detail="Некорректный relays")
    if "pwm" in patch:
        pwm = patch["pwm"]
        if not isinstance(pwm, list) or len(pwm) > 7 or not all(
            is_int(v, 0, 1000) for v in pwm
        ):
            raise HTTPException(status_code=400, detail="Некорректный pwm")

    device_id = lookup_device(user["esp_no"])
    if not device_id:
        raise HTTPException(status_code=409, detail="ESP с таким номером ещё не выходил на связь")
    if not mqtt_connected or mqtt_client is None:
        raise HTTPException(status_code=503, detail="Нет связи с брокером")
    info = mqtt_client.publish(
        f"{PREFIX}/{device_id}/set",
        json.dumps(patch, separators=(",", ":"), ensure_ascii=False),
        qos=1,
    )
    if info.rc != mqtt.MQTT_ERR_SUCCESS:
        raise HTTPException(status_code=503, detail="Не удалось отправить команду")
    return {"ok": True}


@app.post("/api/get")
def request_state(user: sqlite3.Row = Depends(current_user)) -> dict[str, bool]:
    device_id = lookup_device(user["esp_no"])
    if not device_id:
        raise HTTPException(status_code=409, detail="ESP с таким номером ещё не выходил на связь")
    if not mqtt_connected or mqtt_client is None:
        raise HTTPException(status_code=503, detail="Нет связи с брокером")
    info = mqtt_client.publish(f"{PREFIX}/{device_id}/get", "{}", qos=1)
    if info.rc != mqtt.MQTT_ERR_SUCCESS:
        raise HTTPException(status_code=503, detail="Не удалось запросить состояние")
    return {"ok": True}


@app.get("/api/health")
def health() -> dict[str, Any]:
    return {"ok": True, "mqtt": bool(mqtt_connected)}
