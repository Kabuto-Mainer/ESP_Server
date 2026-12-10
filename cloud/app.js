"use strict";

const $ = (sel) => document.querySelector(sel);
const $$ = (sel) => Array.from(document.querySelectorAll(sel));

const SENSOR_BITS = { temp: 1, light: 2, co2: 4, soil: 8, water: 16 };

const PWM_LABELS = [
  "Нагреватель",
  "LED-лента",
  "Пельтье",
  "Прогоночные",
  "AIO",
  "Рабочие",
  "Перемешивающие",
];

const RELAY_LABELS = ["Увлажнитель", "Клапаны", "Насос полива", "Помпа AIO"];

const FAULTS = [
  [1, "перегрев"],
  [2, "сухой бак"],
  [4, "датчик SHT"],
  [8, "датчик света"],
  [16, "датчик CO₂"],
  [32, "датчик почвы"],
  [64, "весы"],
  [128, "таймаут насоса"],
  [256, "нет связи"],
];

let state = null;
let me = null;
let events = null;
let lastMessageAt = 0;
let manualBusy = false;
let pendingPatch = null;
let patchTimer = null;

/* --- utils ------------------------------------------------------------- */

function show(el, visible) {
  el.classList.toggle("hidden", !visible);
}

function toast(text, isError = false) {
  const el = $("#toast");
  el.textContent = text;
  el.classList.toggle("err", isError);
  show(el, true);
  clearTimeout(toast._t);
  toast._t = setTimeout(() => show(el, false), 3200);
}

function setChip(id, text, cls) {
  const el = document.getElementById(id);
  if (!el) return;
  el.textContent = text;
  el.className = "chip" + (cls ? " " + cls : "");
}

function pct(permille) {
  return Math.round((Number(permille) || 0) / 10) + "%";
}

function clamp(v, lo, hi) {
  return Math.max(lo, Math.min(hi, v));
}

function fmtTemp(x100) {
  if (x100 === null || x100 === undefined) return "—";
  return (Number(x100) / 100).toFixed(1);
}

function fmtRh(x100) {
  if (x100 === null || x100 === undefined) return "—";
  return String(Math.round(Number(x100) / 100));
}

function fmtWater(g) {
  if (g === null || g === undefined) return "—";
  return (Number(g) / 1000).toFixed(2);
}

function setBar(id, fraction) {
  const el = $(id);
  if (el) el.style.width = clamp(fraction * 100, 0, 100).toFixed(1) + "%";
}

function decodeFaults(faults) {
  if (!faults) return "нет";
  return FAULTS.filter(([bit]) => faults & bit)
    .map(([, name]) => name)
    .join(", ");
}

async function api(path, options = {}) {
  const opts = { credentials: "same-origin", ...options };
  if (opts.body && typeof opts.body === "string") {
    opts.headers = { "Content-Type": "application/json", ...(opts.headers || {}) };
  }
  const res = await fetch(path, opts);
  let data = null;
  try {
    data = await res.json();
  } catch (_) {
    /* empty response */
  }
  if (!res.ok) {
    let msg = data && (data.detail || data.error || data.message);
    if (Array.isArray(msg)) {
      msg = msg.map((item) => item.msg || String(item)).join("; ");
    }
    const err = new Error(msg || `Ошибка ${res.status}`);
    err.status = res.status;
    throw err;
  }
  return data;
}

function validNick(nick) {
  return /^[A-Za-z0-9_.-]{3,24}$/.test(nick);
}

function validEsp(esp) {
  return /^[A-Za-z0-9_-]{1,32}$/.test(esp);
}

/* --- auth -------------------------------------------------------------- */

function showAuth(message = "") {
  if (events) {
    events.close();
    events = null;
  }
  state = null;
  me = null;
  lastMessageAt = 0;
  show($("#app"), false);
  show($("#connect-screen"), true);
  $("#a-error").textContent = message;
}

function enterApp(d) {
  me = d;
  localStorage.setItem("fabric.nick", d.nick || "");
  show($("#connect-screen"), false);
  show($("#app"), true);
  $("#device-name").textContent = d.device_id || `ESP № ${d.esp_no}`;
  $("#foot-id").textContent = d.device_id || "";
  openEvents();
  api("/api/get", { method: "POST" }).catch(() => {});
}

async function doLogin(nick, pass, remember) {
  const d = await api("/api/login", {
    method: "POST",
    body: JSON.stringify({ nick, password: pass, remember }),
  });
  enterApp(d);
}

async function doRegister(nick, pass, espNo, remember) {
  const d = await api("/api/register", {
    method: "POST",
    body: JSON.stringify({ nick, password: pass, esp_no: espNo, remember }),
  });
  enterApp(d);
}

/* --- live state over SSE ----------------------------------------------- */

function openEvents() {
  if (events) events.close();
  events = new EventSource("/api/events");
  events.onopen = () => setChip("chip-mqtt", "сервер: онлайн", "ok");
  events.onerror = () => setChip("chip-mqtt", "сервер: нет связи", "bad");

  events.addEventListener("hello", (ev) => {
    const d = JSON.parse(ev.data);
    me = Object.assign(me || {}, d);
    $("#device-name").textContent = d.device_id || `ESP № ${d.esp_no}`;
    $("#foot-id").textContent = d.device_id || "";
    if (d.state) {
      state = d.state;
      lastMessageAt = Date.now();
      render(state);
    }
    if (d.device_id) {
      setChip(
        "chip-device",
        d.online ? "устройство: онлайн" : "устройство: офлайн",
        d.online ? "ok" : "bad",
      );
    } else {
      setChip("chip-device", "устройство: не найдено", "warn");
      setChip("chip-data", "данные: ожидание", "warn");
    }
  });

  events.addEventListener("state", (ev) => {
    try {
      state = JSON.parse(ev.data);
      lastMessageAt = Date.now();
      render(state);
    } catch (e) {
      console.warn("bad state payload", e);
    }
  });

  events.addEventListener("status", (ev) => {
    const d = JSON.parse(ev.data);
    setChip(
      "chip-device",
      d.online ? "устройство: онлайн" : "устройство: офлайн",
      d.online ? "ok" : "bad",
    );
  });

  events.addEventListener("waiting", () => {
    setChip("chip-device", "устройство: не найдено", "warn");
    setChip("chip-data", "данные: ожидание", "warn");
  });
}

/* --- forms ------------------------------------------------------------- */

$("#auth-form").addEventListener("submit", async (ev) => {
  ev.preventDefault();
  const nick = $("#a-nick").value.trim();
  const pass = $("#a-pass").value;
  if (!nick || !pass) {
    $("#a-error").textContent = "Введите ник и пароль";
    return;
  }
  if (!validNick(nick)) {
    $("#a-error").textContent = "Ник: 3–24 символа, латиница, цифры, . _ -";
    return;
  }
  $("#a-error").textContent = "Вход…";
  try {
    await doLogin(nick, pass, $("#a-remember").checked);
  } catch (e) {
    $("#a-error").textContent = e.message;
  }
});

$("#btn-register").addEventListener("click", async () => {
  const nick = $("#a-nick").value.trim();
  const pass = $("#a-pass").value;
  const espNo = $("#a-esp").value.trim();
  if (!nick || !pass) {
    $("#a-error").textContent = "Введите ник и пароль";
    return;
  }
  if (!validNick(nick)) {
    $("#a-error").textContent = "Ник: 3–24 символа, латиница, цифры, . _ -";
    return;
  }
  if (pass.length < 6) {
    $("#a-error").textContent = "Пароль: минимум 6 символов";
    return;
  }
  if (!espNo || !validEsp(espNo)) {
    $("#a-error").textContent = "Номер ESP: 1–32 символа, латиница, цифры, _ -";
    return;
  }
  $("#a-error").textContent = "Регистрация…";
  try {
    await doRegister(nick, pass, espNo, $("#a-remember").checked);
  } catch (e) {
    $("#a-error").textContent = e.message;
  }
});

$("#btn-reconnect").addEventListener("click", async () => {
  try {
    await api("/api/logout", { method: "POST" });
  } catch (_) {
    /* already logged out */
  }
  showAuth();
});

/* --- commands ---------------------------------------------------------- */

function sendPatch(patch) {
  pendingPatch = Object.assign(pendingPatch || {}, patch);
  clearTimeout(patchTimer);
  patchTimer = setTimeout(flushPatch, 140);
}

async function flushPatch() {
  if (!pendingPatch) return;
  const body = pendingPatch;
  pendingPatch = null;
  try {
    await api("/api/target", { method: "POST", body: JSON.stringify(body) });
  } catch (e) {
    if (e.status === 401) {
      showAuth("Сессия истекла, войдите снова");
    } else {
      toast(e.message || "Не удалось отправить команду", true);
    }
  }
}

/* --- rendering --------------------------------------------------------- */

function buildActuators() {
  const pwm = $("#pwm");
  PWM_LABELS.forEach((label, i) => {
    const row = document.createElement("div");
    row.className = "actuator";
    const name = document.createElement("span");
    name.className = "act-name";
    name.textContent = label;
    const range = document.createElement("input");
    range.type = "range";
    range.min = "0";
    range.max = "1000";
    range.step = "1";
    range.dataset.pwm = String(i);
    range.className = "range";
    range.addEventListener("pointerdown", () => (manualBusy = true));
    range.addEventListener("pointerup", () => (manualBusy = false));
    range.addEventListener("pointercancel", () => (manualBusy = false));
    range.addEventListener("input", () => {
      const out = row.querySelector("output");
      out.textContent = pct(range.value);
      sendPatch({ pwm: currentPwm() });
    });
    const out = document.createElement("output");
    out.textContent = "—";
    row.append(name, range, out);
    pwm.append(row);
  });

  const relays = $("#relays");
  RELAY_LABELS.forEach((label, i) => {
    const lab = document.createElement("label");
    lab.className = "check relay";
    const input = document.createElement("input");
    input.type = "checkbox";
    input.dataset.relay = String(i);
    input.addEventListener("change", () => sendPatch({ relays: currentRelays() }));
    lab.append(input, document.createTextNode(" " + label));
    relays.append(lab);
  });
}

function currentPwm() {
  return $$("#pwm input[type=range]").map((r) => Number(r.value));
}

function currentRelays() {
  let mask = 0;
  $$("#relays input[type=checkbox]").forEach((c, i) => {
    if (c.checked) mask |= 1 << i;
  });
  return mask;
}

function loopMaskFromInputs() {
  let mask = 0;
  $$("input[data-loop]").forEach((c) => {
    if (c.checked) mask |= Number(c.dataset.loop);
  });
  return mask;
}

function sensorOk(t, bit) {
  return !!t.valid && (Number(t.status) & bit) !== 0;
}

function render(s) {
  const t = s.telem || {};
  const target = s.target || {};
  const ctrl = s.ctrl || {};
  const net = s.net || {};
  const online = !!ctrl.online;
  const manual = !!target.manual;
  const has = (bit) => online && sensorOk(t, bit);

  $("#device-name").textContent = s.name || s.id || "";
  $("#foot-id").textContent = s.id || "";
  $("#foot-fw").textContent = s.fw ? `прошивка ${s.fw}` : "";

  $("#btn-power").setAttribute("aria-pressed", target.power ? "true" : "false");
  $("#power-label").textContent = target.power ? "Включено" : "Выключено";

  const tempOk = has(SENSOR_BITS.temp);
  $("#m-temp").textContent = tempOk ? fmtTemp(t.temp_c_x100) : "—";
  setBar("#b-temp", tempOk ? (Number(t.temp_c_x100) / 100 + 10) / 60 : 0);
  if (document.activeElement !== $("#t-temp")) {
    $("#t-temp").value = (Number(target.temp_c_x100 || 0) / 100).toFixed(1);
  }

  const rhOk = has(SENSOR_BITS.temp);
  $("#m-rh").textContent = rhOk ? fmtRh(t.rh_x100) : "—";
  setBar("#b-rh", rhOk ? Number(t.rh_x100) / 10000 : 0);
  if (document.activeElement !== $("#t-rh")) {
    $("#t-rh").value = String(Math.round(Number(target.rh_x100 || 0) / 100));
  }

  const co2Ok = has(SENSOR_BITS.co2);
  $("#m-co2").textContent = co2Ok ? String(t.co2 ?? 0) : "—";
  setBar("#b-co2", co2Ok ? ((Number(t.co2) || 0) - 400) / 1600 : 0);
  if (document.activeElement !== $("#t-co2")) {
    $("#t-co2").value = String(target.co2 ?? 0);
  }

  const lightOk = has(SENSOR_BITS.light);
  $("#m-light").textContent = lightOk ? String(t.lux ?? 0) : "—";
  setBar("#b-light", lightOk ? (Number(t.lux) || 0) / 1000 : 0);
  if (document.activeElement !== $("#t-light")) {
    $("#t-light").value = String(target.lux ?? 0);
  }

  const soilOk = has(SENSOR_BITS.soil);
  $("#m-soil").textContent = soilOk ? String(t.soil_pct ?? 0) : "—";
  setBar("#b-soil", soilOk ? (Number(t.soil_pct) || 0) / 100 : 0);
  if (document.activeElement !== $("#t-soil")) {
    $("#t-soil").value = String(target.soil_pct ?? 0);
  }

  const waterOk = has(SENSOR_BITS.water);
  $("#m-water").textContent = waterOk ? fmtWater(t.water_g) : "—";
  setBar("#b-water", waterOk ? (Number(t.water_g) || 0) / 5000 : 0);

  const mask = Number(target.loop_mask || 0);
  $$("input[data-loop]").forEach((c) => {
    c.checked = (mask & Number(c.dataset.loop)) !== 0;
  });

  $("#manual").checked = manual;
  $$("#pwm input[type=range]").forEach((r, i) => {
    r.disabled = !manual;
    if (!manualBusy) r.value = String(t.pwm ? t.pwm[i] : 0);
    const out = r.closest(".actuator").querySelector("output");
    out.textContent = pct(t.pwm ? t.pwm[i] : 0);
  });
  $$("#relays input[type=checkbox]").forEach((c, i) => {
    c.disabled = !manual;
    c.checked = !!(Number(t.relays || 0) & (1 << i));
  });

  setChip("chip-ctrl", online ? "контроллер: онлайн" : "контроллер: нет связи",
          online ? "ok" : "bad");

  const faults = Number(t.faults || 0);
  $("#st-ctrl").textContent = online
    ? `${ctrl.name || "контроллер"} · ${((t.age_ms || 0) / 1000).toFixed(1)} с`
    : "нет связи";
  $("#st-rssi").textContent = online ? `${ctrl.rssi} дБм` : "—";
  $("#st-temp").textContent = tempOk ? `${fmtTemp(t.temp_c_x100)} °C` : "—";
  $("#st-rh").textContent = rhOk ? `${fmtRh(t.rh_x100)} %` : "—";
  $("#st-co2").textContent = co2Ok
    ? `${t.co2 ?? 0} ppm / ${t.tvoc ?? 0} ppb`
    : "—";
  $("#st-light").textContent = lightOk ? `${t.lux ?? 0} лк` : "—";
  $("#st-soil").textContent = soilOk
    ? `${t.soil_pct ?? 0} % (${t.soil_raw ?? 0})`
    : "—";
  $("#st-water").textContent = waterOk ? `${fmtWater(t.water_g)} кг` : "—";
  $("#st-rev").textContent = `${s.rev ?? "—"} / ${t.applied_rev ?? "—"}`;
  $("#st-faults").textContent = decodeFaults(faults);
  $("#st-net").textContent = net.sta
    ? `${net.ip || "—"} · ${net.rssi} дБм`
    : `AP ${net.ap_ssid || "—"} · канал ${net.channel}`;

  drawGraph(s);
}

/* --- graph ------------------------------------------------------------- */

function drawGraph(s) {
  const canvas = $("#graph");
  if (!canvas) return;
  const dpr = window.devicePixelRatio || 1;
  const cssW = canvas.clientWidth || 400;
  const cssH = canvas.clientHeight || 200;
  if (canvas.width !== Math.round(cssW * dpr) || canvas.height !== Math.round(cssH * dpr)) {
    canvas.width = Math.round(cssW * dpr);
    canvas.height = Math.round(cssH * dpr);
  }
  const ctx = canvas.getContext("2d");
  ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
  ctx.clearRect(0, 0, cssW, cssH);

  const history = s.history || {};
  const temp = (history.temp || []).slice(-180);
  const rh = (history.rh || []).slice(-180);
  const n = Math.max(temp.length, rh.length);

  const gutter = 8;
  const plotX = gutter;
  const plotW = Math.max(40, cssW - gutter * 2);
  const plotY = 8;
  const plotH = Math.max(40, cssH - 28);
  const bottom = plotY + plotH;

  ctx.strokeStyle = "rgba(148,163,184,.14)";
  ctx.lineWidth = 1;
  for (let i = 0; i <= 2; i++) {
    const y = plotY + (plotH / 2) * i;
    ctx.beginPath();
    ctx.setLineDash(i === 2 ? [] : [4, 4]);
    ctx.moveTo(plotX, y + 0.5);
    ctx.lineTo(plotX + plotW, y + 0.5);
    ctx.stroke();
    ctx.setLineDash([]);
  }

  if (n < 2) {
    ctx.fillStyle = "rgba(148,163,184,.8)";
    ctx.font = "13px system-ui, sans-serif";
    ctx.fillText("нет данных — устройство ещё не прислало состояние", plotX + 4,
                 plotY + plotH / 2);
    return;
  }

  const xFor = (i) => plotX + (n > 1 ? (i * plotW) / (n - 1) : 0);
  const yTemp = (v) => bottom - clamp((v / 100 + 10) / 60, 0, 1) * plotH;
  const yRh = (v) => bottom - clamp(v / 10000, 0, 1) * plotH;

  const line = (data, yFn, color, fill) => {
    if (data.length < 2) return;
    const pts = data.map((v, i) => [xFor(i), yFn(v)]);
    if (fill) {
      const grad = ctx.createLinearGradient(0, plotY, 0, bottom);
      grad.addColorStop(0, fill);
      grad.addColorStop(1, "rgba(0,0,0,0)");
      ctx.beginPath();
      ctx.moveTo(pts[0][0], bottom);
      for (const p of pts) ctx.lineTo(p[0], p[1]);
      ctx.lineTo(pts[pts.length - 1][0], bottom);
      ctx.closePath();
      ctx.fillStyle = grad;
      ctx.fill();
    }
    ctx.beginPath();
    ctx.moveTo(pts[0][0], pts[0][1]);
    for (const p of pts) ctx.lineTo(p[0], p[1]);
    ctx.strokeStyle = color;
    ctx.lineWidth = 2;
    ctx.lineJoin = "round";
    ctx.stroke();
  };

  line(temp, yTemp, "#fbbf24", "rgba(251,191,36,.22)");
  line(rh, yRh, "#38bdf8", "rgba(56,189,248,.12)");

  ctx.fillStyle = "rgba(148,163,184,.85)";
  ctx.font = "11px system-ui, sans-serif";
  ctx.fillText("3 минуты", plotX, cssH - 4);
}

/* --- controls ---------------------------------------------------------- */

$("#btn-power").addEventListener("click", () => {
  if (!state) return;
  sendPatch({ power: state.target.power ? 0 : 1 });
  flushPatch();
});

$$("input[data-loop]").forEach((c) => {
  c.addEventListener("change", () => sendPatch({ loop_mask: loopMaskFromInputs() }));
});

$("#manual").addEventListener("change", (ev) => {
  const on = ev.target.checked;
  if (on && state && state.telem) {
    sendPatch({
      manual: true,
      pwm: state.telem.pwm || currentPwm(),
      relays: Number(state.telem.relays || 0),
    });
  } else {
    sendPatch({ manual: false });
  }
  flushPatch();
});

const targetFields = [
  ["#t-temp", (v) => ({ temp_c_x100: Math.round(v * 100) })],
  ["#t-rh", (v) => ({ rh_x100: Math.round(v * 100) })],
  ["#t-co2", (v) => ({ co2: Math.round(v) })],
  ["#t-light", (v) => ({ lux: Math.round(v) })],
  ["#t-soil", (v) => ({ soil_pct: Math.round(v) })],
];

targetFields.forEach(([sel, make]) => {
  const el = $(sel);
  el.addEventListener("change", () => {
    const v = Number(el.value);
    if (!Number.isFinite(v)) return;
    sendPatch(make(v));
    flushPatch();
  });
});

/* --- stale indicator --------------------------------------------------- */

setInterval(() => {
  if (!state || !lastMessageAt) {
    if (state) setChip("chip-data", "данные: ожидание", "warn");
    return;
  }
  const age = (Date.now() - lastMessageAt) / 1000;
  $("#st-age").textContent = `${age.toFixed(0)} с назад`;
  if (age > 30) {
    setChip("chip-data", "данные: устарели", "bad");
  } else if (age > 8) {
    setChip("chip-data", "данные: задержка", "warn");
  } else {
    setChip("chip-data", "данные: актуальны", "ok");
  }
}, 1000);

/* --- boot -------------------------------------------------------------- */

buildActuators();

const params = new URLSearchParams(location.search);
const presetEsp = params.get("id") || params.get("no") || params.get("esp");
if (presetEsp) $("#a-esp").value = presetEsp;

const savedNick = localStorage.getItem("fabric.nick");
if (savedNick) $("#a-nick").value = savedNick;

(async () => {
  try {
    const d = await api("/api/me");
    enterApp(d);
  } catch (e) {
    showAuth(e.status === 401 ? "" : "Нет связи с сервером");
  }
})();
