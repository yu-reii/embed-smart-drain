// notify.js: LINE alert bot for the drainage monitor (M6)
// Listens to NETPIE like the dashboard, and sends a LINE message (with the
// trash snapshot if there is one) when the water state turns red (Critical).
//
// Run:   node notify.js          (normal)
//        node notify.js --test   (send one test message to LINE, then exit)
// Setup: copy .env.example to .env and fill it in. Never commit .env.

require("dotenv").config();
const mqtt = require("mqtt");
const fs = require("fs");
const path = require("path");

/* ---------- Settings ---------- */
const env = process.env;
// MQTT over TLS: secure WebSocket, the same URL the dashboard uses (proven to work).
// The certificate is checked by default. Alternative: mqtts://mqtt.netpie.io:1884
const NETPIE_URL = env.NETPIE_URL || "wss://mqtt.netpie.io:8084/mqtt";
const LINE_TOKEN = env.LINE_CHANNEL_ACCESS_TOKEN || "";
const LINE_TO = env.LINE_TO || ""; // empty = broadcast to everyone who added the OA as a friend
const DRY_RUN = env.DRY_RUN === "true"; // true = print alerts instead of sending (saves your quota)
const DASHBOARD_URL = env.DASHBOARD_URL || "";

// Same numbers as the dashboard's script.js
const TANK_HEIGHT_CM = Number(env.TANK_HEIGHT_CM || 28);
const THRESHOLD_PCT = 50;

// Which states send an alert. Spec: "แจ้งเตือนหากระดับน้ำเป็นสีแดง" = critical.
// For testing before the trash topic exists, set ALERT_STATES=critical,rising in .env
const ALERT_STATES = (env.ALERT_STATES || "critical").split(",").map((s) => s.trim());
const SEND_RECOVERY = env.SEND_RECOVERY !== "false"; // also send "back to normal"
const COOLDOWN_MS = Number(env.COOLDOWN_MIN || 10) * 60 * 1000; // at most 1 alert per 10 min

const TOPICS = {
  node: "@msg/raw/N1",
  trash: env.TRASH_TOPIC && !env.TRASH_TOPIC.includes("TODO") ? env.TRASH_TOPIC : "@msg/gw/image",
};

const STATE_TEXT = {
  normal: "🟢 ปกติ (Normal)",
  trash: "🟣 พบขยะ (Trash detected)",
  rising: "🟡 น้ำสูงขึ้น (Rising)",
  critical: "🔴 วิกฤต (Critical)",
};

/* ---------- Safe logging ----------
   Text from outside (MQTT messages, LINE's replies, error messages) is cleaned
   before printing: line breaks and control characters are replaced, so nobody can
   fake extra log lines (log injection, CWE-117). Long text is shortened. */
function clean(v, max = 300) {
  const s = typeof v === "string" ? v : JSON.stringify(v) ?? String(v);
  // eslint-disable-next-line no-control-regex
  const flat = s.replace(/[\u0000-\u001f\u007f-\u009f\u2028\u2029]/g, " ");
  return flat.length > max ? flat.slice(0, max) + "…" : flat;
}

/* ---------- History (for the test document) ----------
   Every Node reading -> data/history-YYYY-MM-DD.csv (opens in Excel)
   Every camera photo -> data/photos/<time>_<ai_label>.jpg + a row in the CSV */
const SAVE_HISTORY = env.SAVE_HISTORY !== "false";
const SAVE_PHOTOS = env.SAVE_PHOTOS !== "false";
const DATA_DIR = path.join(__dirname, "data");
const CSV_HEADER =
  "time,source,distance_cm,water_pct,state,rain,flow_lpm,total_liters,valve,pump,mode,ai_label,clog,photo_file\n";

function csvCell(v) {
  if (v === undefined || v === null) return "";
  const s = String(v);
  return /[",\n]/.test(s) ? `"${s.replace(/"/g, '""')}"` : s;
}
function bangkokStamp() {
  // "2026-12-07 03:05:12" in Bangkok time
  return new Date().toLocaleString("sv-SE", { timeZone: "Asia/Bangkok" });
}
function appendHistory(row) {
  if (!SAVE_HISTORY) return;
  try {
    fs.mkdirSync(DATA_DIR, { recursive: true });
    const file = path.join(DATA_DIR, `history-${bangkokStamp().slice(0, 10)}.csv`);
    // "﻿" lets Excel read the file as UTF-8 (Thai text, °, etc.)
    if (!fs.existsSync(file)) fs.writeFileSync(file, "﻿" + CSV_HEADER);
    fs.appendFileSync(file, row.map(csvCell).join(",") + "\n");
  } catch (e) {
    console.error("[HISTORY] Could not write:", clean(e.message));
  }
}
function savePhoto(jpgBase64, label) {
  if (!SAVE_PHOTOS || typeof jpgBase64 !== "string" || !/^[A-Za-z0-9+/=\s]+$/.test(jpgBase64)) return "";
  try {
    const dir = path.join(DATA_DIR, "photos");
    fs.mkdirSync(dir, { recursive: true });
    const safeLabel = String(label || "unknown").replace(/[^A-Za-z0-9_-]/g, "");
    const ms = String(Date.now() % 1000).padStart(3, "0"); // two photos in one second don't clash
    const name = `${bangkokStamp().replace(/[: ]/g, "-")}-${ms}_${safeLabel}.jpg`;
    fs.writeFileSync(path.join(dir, name), Buffer.from(jpgBase64, "base64"));
    return `photos/${name}`;
  } catch (e) {
    console.error("[HISTORY] Could not save photo:", clean(e.message));
    return "";
  }
}

/* ---------- State ---------- */
const data = { distance_cm: -1, trash_detected: false, image_url: "" };
let lastState = null; // last valid state (sensor errors are skipped)
let lastAlertAt = 0;

function waterLevelPct(d) {
  if (d === null || d === undefined || d < 0) return null;
  return Math.max(0, Math.min(100, ((TANK_HEIGHT_CM - d) / TANK_HEIGHT_CM) * 100));
}
function getState(pct, trash) {
  if (pct === null) return "error";
  if (pct < THRESHOLD_PCT) return trash ? "trash" : "normal";
  return trash ? "critical" : "rising";
}

/* ---------- LINE Messaging API ---------- */
async function sendLine(messages) {
  if (DRY_RUN) {
    console.log("[DRY RUN] would send:", JSON.stringify(messages, null, 2));
    return true;
  }
  if (!LINE_TOKEN) {
    console.error("[LINE] LINE_CHANNEL_ACCESS_TOKEN is missing in .env");
    return false;
  }
  const url = LINE_TO
    ? "https://api.line.me/v2/bot/message/push"
    : "https://api.line.me/v2/bot/message/broadcast";
  const body = LINE_TO ? { to: LINE_TO, messages } : { messages };
  try {
    const res = await fetch(url, {
      method: "POST",
      headers: { "Content-Type": "application/json", Authorization: `Bearer ${LINE_TOKEN}` },
      body: JSON.stringify(body),
    });
    if (!res.ok) {
      console.error(`[LINE] Error ${res.status}:`, clean(await res.text()));
      return false;
    }
    console.log("[LINE] Sent");
    return true;
  } catch (e) {
    console.error("[LINE] Network error:", clean(e.message));
    return false;
  }
}

function buildAlert(state, pct) {
  const time = new Date().toLocaleString("th-TH", { timeZone: "Asia/Bangkok" });
  let text =
    `${STATE_TEXT[state] || state}\n` +
    `ระดับน้ำ ${Math.round(pct)}% (ห่างจากเซนเซอร์ ${Math.round(data.distance_cm)} cm)\n` +
    `ขยะ: ${data.trash_detected ? "พบขยะที่ตะแกรง" : "ไม่พบ"}` +
    (data.ai_label ? ` (AI: ${data.ai_label} ${Math.round((data.clog || 0) * 100)}%)` : "") + "\n" +
    `เวลา: ${time}`;
  if (DASHBOARD_URL) text += `\nดูเพิ่ม: ${DASHBOARD_URL}`;
  const messages = [{ type: "text", text }];
  // LINE only accepts images from a public https URL (JPEG or PNG)
  if (data.image_url && data.image_url.startsWith("https://")) {
    messages.push({
      type: "image",
      originalContentUrl: data.image_url,
      previewImageUrl: data.image_url,
    });
  }
  return messages;
}

async function checkAndNotify() {
  const pct = waterLevelPct(data.distance_cm);
  const state = getState(pct, data.trash_detected);
  if (state === "error" || state === lastState) return; // no change, or no echo

  const prev = lastState;
  lastState = state;
  if (prev === null) {
    console.log(`[STATE] Start: ${state}`);
    // Alert right away if the bot starts while it is already red
    if (!ALERT_STATES.includes(state)) return;
  } else {
    console.log(`[STATE] ${prev} -> ${state}`);
  }

  const now = Date.now();
  if (ALERT_STATES.includes(state)) {
    if (now - lastAlertAt < COOLDOWN_MS) {
      console.log("[ALERT] Skipped (cooldown)");
      return;
    }
    if (await sendLine(buildAlert(state, pct))) lastAlertAt = now;
  } else if (SEND_RECOVERY && prev && ALERT_STATES.includes(prev)) {
    await sendLine([{ type: "text", text: `✅ กลับสู่สถานะ ${STATE_TEXT[state]}\nระดับน้ำ ${Math.round(pct)}%` }]);
  }
}

/* ---------- One incoming MQTT message ---------- */
function handleMessage(topic, buf) {
  let d;
  try { d = JSON.parse(buf.toString()); } catch { return; }
  const t = new Date().toLocaleTimeString("en-GB", { timeZone: "Asia/Bangkok" });
  if (topic === TOPICS.node) {
    console.log(`[MSG ${t}] ${clean(topic)} distance_cm=${clean(d.distance_cm)} mode=${clean(d.mode)}` +
      (d.distance_cm === null ? "  (no echo: sensor error, ignored)" : ""));
  } else {
    // don't print the photo itself (thousands of characters)
    const { jpg, ...rest } = d;
    console.log(`[MSG ${t}] ${clean(topic)}`, clean(rest) + (jpg ? " (+photo)" : ""));
  }
  if (topic === TOPICS.node) {
    const pct = waterLevelPct(d.distance_cm === null ? -1 : d.distance_cm);
    appendHistory([
      bangkokStamp(), "node", d.distance_cm,
      pct === null ? "" : Math.round(pct),
      getState(pct, data.trash_detected),
      d.rain, d.flow_lpm, d.total_liters, d.valve, d.pump, d.mode,
      data.ai_label, data.clog, "",
    ]);
  } else if (topic === TOPICS.trash) {
    const photo = savePhoto(d.jpg, d.ai_label);
    appendHistory([
      bangkokStamp(), "camera", "", "", "", "", "", "", "", "", d.state,
      d.ai_label, d.clog, photo,
    ]);
  }
  if (topic === TOPICS.node && "distance_cm" in d) {
    data.distance_cm = d.distance_cm === null ? -1 : d.distance_cm;
  } else if (topic === TOPICS.trash) {
    // @msg/gw/image: {"ai_label":"clear","clog":0.02,"jpg":"<base64>",...}
    if ("trash_detected" in d) data.trash_detected = Boolean(d.trash_detected);
    else if ("ai_label" in d) data.trash_detected = String(d.ai_label).toLowerCase() !== "clear";
    if ("ai_label" in d) data.ai_label = String(d.ai_label);
    if ("clog" in d) data.clog = Number(d.clog);
    // LINE only shows images from a public https link. The photo here is base64
    // inside the message, so it can't be attached until it is uploaded somewhere.
    if (typeof d.image_url === "string") data.image_url = d.image_url;
  }
  // Handle a failure here so one bad send can never become an unhandled rejection.
  checkAndNotify().catch((e) => console.error("[ALERT] Failed:", clean(e.message)));
}

/* ---------- NETPIE ---------- */
function start() {
  const { NETPIE_CLIENT_ID, NETPIE_TOKEN, NETPIE_SECRET } = env;
  if (!NETPIE_CLIENT_ID || !NETPIE_TOKEN) {
    console.error("[NETPIE] Missing NETPIE_CLIENT_ID / NETPIE_TOKEN in .env");
    process.exit(1);
  }
  const client = mqtt.connect(NETPIE_URL, {
    clientId: NETPIE_CLIENT_ID,
    username: NETPIE_TOKEN,
    password: NETPIE_SECRET || undefined,
    reconnectPeriod: 5000,
    keepalive: 30,
  });

  client.on("connect", () => {
    console.log("[NETPIE] Connected. Waiting for " + TOPICS.node + " (the Node can sleep up to 5 min)...");
    client.subscribe([TOPICS.node, TOPICS.trash], (err, granted) => {
      if (err) console.error("[NETPIE] Subscribe error:", clean(err.message));
      (granted || []).forEach((g) => {
        if (g.qos === 128) console.error("[NETPIE] Subscribe refused for", clean(g.topic));
      });
    });
  });
  client.on("close", () => console.log("[NETPIE] Disconnected"));
  client.on("error", (err) => {
    // Some network errors have an empty message (AggregateError): show the real causes.
    const detail = err.message || (err.errors || []).map((e) => e.code || e.message).join(", ") || err.code || String(err);
    console.error("[NETPIE] Error:", clean(detail));
    if ([4, 5, 134, 135].includes(err.code)) {
      console.error("[NETPIE] Wrong Client ID / Token / Secret. Stopping.");
      process.exit(1);
    }
  });

  client.on("message", handleMessage);
}

/* ---------- Main ---------- */
if (require.main === module) {
  if (process.argv.includes("--test")) {
    // exitCode instead of process.exit(): exiting right after fetch() crashes Node on
    // Windows ("Assertion failed: !(handle->flags & UV_HANDLE_CLOSING)").
    sendLine([{ type: "text", text: "✅ ทดสอบบอทแจ้งเตือน Drainage Monitor" }])
      .then((ok) => {
        process.exitCode = ok ? 0 : 1;
      })
      .catch((e) => {
        console.error("[LINE] Test failed:", clean(e.message));
        process.exitCode = 1;
      });
  } else {
    console.log(`Alerts on: ${ALERT_STATES.join(", ")} | cooldown ${COOLDOWN_MS / 60000} min | ${DRY_RUN ? "DRY RUN" : "LIVE"}`);
    start();
  }
}

module.exports = { clean, waterLevelPct, getState, buildAlert, checkAndNotify, handleMessage, data };
