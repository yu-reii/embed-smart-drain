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
  gatewayData: "@msg/gw/status", // confirmed by Gateway friend: gate, pump, temp_c, humidity_pct
  trash: "@msg/TODO-ai-trash", // trash_detected, trash_confidence, image_url
  gatewayCmd: "@msg/TODO-cmd-gateway", // the dashboard publishes {"gate_cmd":"open"} etc.
};

// "Discovery mode": subscribe to everything in the group, so unknown topics show up
// in the browser console (F12). When all TOPICS are known, you can narrow this to
// [TOPICS.node, TOPICS.gatewayData, TOPICS.trash].
const SUBSCRIBE_TO = ["@msg/#"];

const OFFLINE_AFTER_MS = 30000;
// Which message decides the Live badge. "node" = sensor data is actually arriving,
// whether the Node publishes it directly or the Gateway relays it.
const LIVE_SOURCE = "node";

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
      return;
    }

    if (topic === TOPICS.node) {
      lastSeen.node = Date.now();
      onData(mapNode(d));
    } else if (topic === TOPICS.gatewayData) {
      lastSeen.gatewayData = Date.now();
      onData(pick(d, ["gate", "pump", "temp_c", "humidity_pct"]));
    } else if (topic === TOPICS.trash) {
      lastSeen.trash = Date.now();
      onData(pick(d, ["trash_detected", "trash_confidence", "image_url"]));
    } else if (!reportedUnknown.has(topic)) {
      reportedUnknown.add(topic);
      console.info("[NETPIE] Message on a topic not in TOPICS:", topic, d);
    }
    updateOnline();
  });

  setInterval(updateOnline, 5000);
}

// @msg/raw/N1 -> dashboard field names. node_id, seq, mode, rain_raw are ignored.
function mapNode(d) {
  const out = {};
  if ("distance_cm" in d)
    out.distance_cm = d.distance_cm === null ? -1 : d.distance_cm;
  if ("flow_lpm" in d) out.flow_lpm = d.flow_lpm;
  if ("rain" in d) out.raining = d.rain;
  if ("total_liters" in d) out.total_volume_l = d.total_liters;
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

function updateOnline() {
  const fresh = Date.now() - lastSeen[LIVE_SOURCE] < OFFLINE_AFTER_MS;
  const online = connected && fresh;
  if (online !== wasOnline) {
    wasOnline = online;
    onOnlineCb(online);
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
  mqttClient.publish(
    TOPICS.gatewayCmd,
    JSON.stringify({ [topic + "_cmd"]: value }),
  );
}
