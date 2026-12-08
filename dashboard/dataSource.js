// dataSource.js (NETPIE 2020 version)
// Credentials and the WebSocket URL come from config.js, which is NOT committed.
// Copy config.example.js to config.js and fill it in. Load order in index.html:
//   mqtt.min.js -> config.js -> dataSource.js -> script.js

const USE_FAKE_DATA = false;

const CFG = window.NETPIE_CONFIG || {};
const MQTT_URL = CFG.url || ""; // verify in step 1, e.g. "wss://mqtt.netpie.io:<port>/<path>"
const CLIENT_ID = CFG.clientId || ""; // the dashboard device's Client ID
const TOKEN = CFG.token || ""; // the dashboard device's Token  -> MQTT username
const SECRET = CFG.secret || ""; // the dashboard device's Secret -> MQTT password

// Topic names. Fill in the TODOs when your friend confirms them.
const TOPICS = {
  node: "@msg/raw/N1", // confirmed from the NETPIE device page
  gatewayData: "@msg/gw/status", // Gateway relay: {"data":{"flow","rain","total_l","seq","rssi","pdr"}}
  trash: "@msg/gw/image", // {"ts","ai_label":"clear","clog":0.02,"jpg":"<base64>",...}
  gatewayCmd: "@msg/gw/cmd", // confirmed by the Gateway friend. Payloads: see buildCommand()
  gatewayEvent: "@msg/gw/event", // {"type":"cmd_done","cmd_id":..,"valve":..,"pump":..}
};

// How long a dashboard tap keeps the valve open / the pump running (seconds).
// Gateway format: {"valve_open_s":10}, {"pump_on_s":30}, {"valve":0,"pump":0}, {"mode":"auto"}
const VALVE_OPEN_S = 10;
const PUMP_RUN_S = 30;

// "Discovery mode": subscribe to everything in the group, so unknown topics show up
// in the browser console (F12). When all TOPICS are known, you can narrow this to
// [TOPICS.node, TOPICS.gatewayData, TOPICS.trash].
const SUBSCRIBE_TO = ["@msg/#"];

const OFFLINE_AFTER_MS = 30000;
// When calm (no rain, water not high, valve closed, pump off) the Node deep-sleeps
// for 5 min and only sends one message per wake. Allow 6 min before "Offline".
const SLEEP_GRACE_MS = 6 * 60 * 1000;
let nodeMayBeAsleep = false;
// Which messages decide the Live badge: Live if ANY of these arrived recently.
// Both carry the Node's sensor data (directly, or relayed by the Gateway).
const LIVE_SOURCES = ["node", "gatewayData"];

// ---- Latency test: Gateway receives -> dashboard receives ----
// The Gateway adds gw_ts (its NTP time in ms) to @msg/raw/N1.
// Type latencyStats() in the Console to see mean / min / max.
const latencies = [];

function recordLatency(d) {
  const ts = Number(d.gw_ts);
  if (!ts) return; // message has no gw_ts, skip it
  const lat = Date.now() - ts;
  latencies.push(lat);
  console.log("latency", d.seq, lat, "ms");
}

window.latencyStats = function () {
  if (latencies.length === 0) return console.log("No samples yet");
  const sum = latencies.reduce((a, b) => a + b, 0);
  console.log({
    samples: latencies.length,
    mean_ms: Math.round(sum / latencies.length),
    min_ms: Math.min(...latencies),
    max_ms: Math.max(...latencies),
  });
};

let mqttClient = null;
let connected = false;
let wasOnline = null;
let onOnlineCb = () => {};
const lastSeen = { node: 0, gatewayData: 0, trash: 0 };
const reportedUnknown = new Set();

function startDataSource(onData, onOnline) {
  onOnlineCb = onOnline;

  if (!MQTT_URL || !CLIENT_ID || !TOKEN) {
    console.error(
      "[NETPIE] Missing url / clientId / token. Create config.js from config.example.js.",
    );
    updateOnline();
    return;
  }

  mqttClient = mqtt.connect(MQTT_URL, {
    clientId: CLIENT_ID, // must be the device's Client ID, not a random one
    username: TOKEN,
    password: SECRET || undefined,
    clean: true,
    keepalive: 30,
    reconnectPeriod: 5000, // slow retries: NETPIE can block clients that fail too often
    connectTimeout: 10000,
  });

  mqttClient.on("connect", () => {
    connected = true;
    console.info("[NETPIE] Connected");
    mqttClient.subscribe(SUBSCRIBE_TO, { qos: 0 }, (err, granted) => {
      if (err) {
        console.error("[NETPIE] Subscribe error:", err.message);
        return;
      }
      (granted || []).forEach((g) => {
        if (g.qos === 128)
          console.error("[NETPIE] Subscribe refused for", g.topic);
      });
    });
    updateOnline();
  });

  mqttClient.on("close", () => {
    connected = false;
    updateOnline();
  });
  mqttClient.on("offline", () => {
    connected = false;
    updateOnline();
  });

  mqttClient.on("error", (err) => {
    console.error("[NETPIE] Error:", err.message);
    // 4/5 (MQTT 3.1.1) or 134/135 (MQTT 5) = bad credentials / not authorized.
    // Stop retrying instead of hammering the broker with a wrong Token.
    if ([4, 5, 134, 135].includes(err.code)) {
      console.error(
        "[NETPIE] Check Client ID / Token / Secret in config.js. Stopped retrying.",
      );
      mqttClient.end(true);
    }
  });

  mqttClient.on("message", (topic, buf) => {
    if (topic === TOPICS.gatewayCmd) return; // our own commands echo back via @msg/#

    let d;
    try {
      d = JSON.parse(buf.toString());
    } catch (e) {
      console.warn("[NETPIE] Non-JSON message on", topic, buf.toString());
      // Broken event (e.g. long Thai text cut off by the Gateway): still log its type.
      const m =
        topic === TOPICS.gatewayEvent &&
        buf.toString().match(/"type":"([^"]+)"/);
      if (m) onData({ gw_event: { type: m[1], detail: "", at: Date.now() } });
      return;
    }

    if (topic === TOPICS.node) {
      lastSeen.node = Date.now();
      recordLatency(d);
      // Same rule as the Node's readAndSend(): it stays awake only if one of these is true.
      nodeMayBeAsleep = !(
        d.rain ||
        d.water_high ||
        d.valve ||
        Number(d.pump) === 1
      );
      onData(mapNode(d));
    } else if (topic === TOPICS.gatewayData) {
      lastSeen.gatewayData = Date.now();
      onData(mapGateway(d));
    } else if (topic === TOPICS.gatewayEvent) {
      if (d.type === "cmd_done") {
        console.info(
          "[NETPIE] Node finished command",
          d.cmd_id,
          "valve:",
          d.valve,
          "pump:",
          d.pump,
        );
        const out = {};
        if ("valve" in d) out.valve = Number(d.valve) ? "open" : "close"; // true/1 -> open
        if ("pump" in d) Object.assign(out, mapPump(d.pump));
        onData(out);
      } else if (d.type) {
        // Other Gateway events, e.g. "flow_check_failed": show them in the Event log.
        onData({
          gw_event: { type: d.type, detail: d.detail || "", at: Date.now() },
        });
      }
    } else if (topic === TOPICS.trash) {
      lastSeen.trash = Date.now();
      onData(mapTrash(d));
    } else if (!reportedUnknown.has(topic)) {
      reportedUnknown.add(topic);
      console.info("[NETPIE] Message on a topic not in TOPICS:", topic, d);
    }
    updateOnline();
  });

  setInterval(updateOnline, 5000);
}

// @msg/raw/N1 -> dashboard field names.
// Ignored: node_id, seq, mode, rain_raw, ack, water_high (the dashboard computes 50% itself; same threshold).
function mapNode(d) {
  const out = {};
  if ("distance_cm" in d)
    out.distance_cm = d.distance_cm === null ? -1 : d.distance_cm;
  if ("flow_lpm" in d) out.flow_lpm = d.flow_lpm;
  if ("rain" in d) out.raining = d.rain;
  if ("total_liters" in d) out.total_volume_l = d.total_liters;
  // valve is on the Node (separate from the Gateway's gate). Use the same
  // "open"/"close" strings as the gate so the button logic works unchanged.
  if ("valve" in d) out.valve = d.valve ? "open" : "close";
  if ("pump" in d) Object.assign(out, mapPump(d.pump));
  return out;
}

// Node pump code: 0 = off, 1 = running, 2 = stopped by the no-flow guard.
// The buttons need "on"/"off"; pump_guard tells the log why it stopped.
function mapPump(p) {
  if (p === "on" || p === "off") return { pump: p, pump_guard: false }; // already a string
  return { pump: Number(p) === 1 ? "on" : "off", pump_guard: Number(p) === 2 };
}

// @msg/gw/status -> dashboard field names.
// Seen so far: {"data":{"flow":0,"rain":1,"rain_raw":4095,"total_l":0,"seq":72,"rssi":-23,"pdr":100}}
// Fields may be inside "data" or at the top level, so both are read.
// gate/pump/temp_c/humidity_pct are picked up too if the Gateway adds them later.
// Newer format: {"data":{"state":"NORMAL","mode":"manual","gate":100,"valve":0,"pump":1,"cmd_id":25,...}}
// valve/pump are NOT taken from here: the Gateway's view can lag behind the Node
// (seen: Gateway pump 1 while the Node already reported 2), which would make the
// buttons flicker. They come from @msg/raw/N1 and @msg/gw/event instead.
function mapGateway(d) {
  const src = d.data && typeof d.data === "object" ? { ...d, ...d.data } : d;
  const out = pick(src, ["temp_c", "humidity_pct"]);
  if ("gate" in src) {
    // gate: number (assumed % open, 0 = closed) or already "open"/"close"
    out.gate =
      typeof src.gate === "number"
        ? src.gate > 0
          ? "open"
          : "close"
        : src.gate;
  }
  if ("mode" in src) out.system = src.mode === "auto" ? "auto" : "manual"; // lights up the Auto button
  if ("flow" in src) out.flow_lpm = src.flow;
  if ("rain" in src) out.raining = Boolean(src.rain); // 1/0 -> true/false
  if ("total_l" in src) out.total_volume_l = src.total_l;
  return out;
}

// @msg/gw/image -> dashboard fields.
// {"node_id":"N1","ts":1765040000000,"state":"WATCH","ai_label":"clear","clog":0.02,"jpg":"/9j/4AAQ..."}
// ai_label "clear" = no trash; any other label = trash. clog = AI confidence (0..1).
// The photo arrives inside the message as base64 JPEG, so it becomes a data: URL.
function mapTrash(d) {
  const out = {};
  if ("trash_detected" in d) out.trash_detected = Boolean(d.trash_detected);
  else if ("ai_label" in d)
    out.trash_detected = String(d.ai_label).toLowerCase() !== "clear";
  if ("ai_label" in d) out.ai_label = String(d.ai_label);
  if ("clog" in d) out.trash_confidence = Number(d.clog);
  else if ("trash_confidence" in d)
    out.trash_confidence = Number(d.trash_confidence);
  if (typeof d.jpg === "string" && /^[A-Za-z0-9+/=\s]+$/.test(d.jpg)) {
    out.image_url = "data:image/jpeg;base64," + d.jpg.replace(/\s/g, "");
  } else if (typeof d.image_url === "string") {
    out.image_url = d.image_url;
  }
  if ("ts" in d) out.image_ts = Number(d.ts);
  return out;
}

// Copy only the listed fields that are present, so a missing field
// never overwrites a good value in `data` with undefined.
function pick(obj, keys) {
  const out = {};
  keys.forEach((k) => {
    if (k in obj) out[k] = obj[k];
  });
  return out;
}

// Calls onOnline with "live", "sleep" or "offline".
function updateOnline() {
  const age = Date.now() - Math.max(...LIVE_SOURCES.map((s) => lastSeen[s]));
  let state = "offline";
  if (connected && age < OFFLINE_AFTER_MS) state = "live";
  else if (connected && nodeMayBeAsleep && age < SLEEP_GRACE_MS)
    state = "sleep";
  if (state !== wasOnline) {
    wasOnline = state;
    onOnlineCb(state);
  }
}

function publishCommand(topic, value) {
  if (!mqttClient || !connected) {
    console.warn("[NETPIE] Not connected, command not sent:", topic, value);
    return;
  }
  if (TOPICS.gatewayCmd.includes("TODO")) {
    console.warn("[NETPIE] Command topic not set yet in TOPICS.gatewayCmd");
    return;
  }
  const payload = buildCommand(topic, value);
  console.info("[NETPIE] Sending", TOPICS.gatewayCmd, payload);
  mqttClient.publish(TOPICS.gatewayCmd, JSON.stringify(payload));
}

// Button (topic, value) -> the JSON the Gateway forwards to the Node.
// No cmd_id here: the Gateway adds it (its own counter), so the IDs never clash.
function buildCommand(topic, value) {
  if (topic === "valve")
    return { valve_open_s: value === "open" ? VALVE_OPEN_S : 0 };
  if (topic === "pump") return { pump_on_s: value === "on" ? PUMP_RUN_S : 0 };
  if (topic === "system" && value === "stop") return { valve: 0, pump: 0 };
  if (topic === "system" && value === "auto") return { mode: "auto" };
  return { [topic + "_cmd"]: value }; // gate: format not decided yet
}
