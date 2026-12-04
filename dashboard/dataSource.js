/* ---------- Switch + config ---------- */
const USE_FAKE_DATA = false; // true = test panel, false = MQTT

const MQTT_URL = "wss://broker.hivemq.com:8884/mqtt"; // public test broker
const MQTT_USER = ""; // later: from your cloud friend
const MQTT_PASS = "";
const PREFIX = "drainproj-embedded-67x67/"; // make this unique to you
const OFFLINE_AFTER_MS = 30000;

let mqttClient = null;
let lastSeen = 0;
let wasOnline = null;

/* ---------- Receive ---------- */
function startDataSource(onData, onOnline) {
  mqttClient = mqtt.connect(MQTT_URL, {
    username: MQTT_USER || undefined,
    password: MQTT_PASS || undefined,
  });

  mqttClient.on("connect", () => {
    mqttClient.subscribe(
      ["sensors/node-01/data", "gateway/data", "ai/trash"].map(
        (t) => PREFIX + t,
      ),
    );
  });

  mqttClient.on("message", (fullTopic, buf) => {
    const topic = fullTopic.slice(PREFIX.length);
    let d;
    try {
      d = JSON.parse(buf.toString());
    } catch (e) {
      return; // ignore broken messages
    }
    lastSeen = Date.now();

    if (topic === "sensors/node-01/data") {
      const out = {
        // node sends null when there is no echo; your UI uses -1
        distance_cm: d.distance_cm === null ? -1 : d.distance_cm,
        flow_lpm: d.flow_lpm,
        raining: d.rain, // rename rain -> raining
      };
      if (d.total_liters !== undefined) out.total_volume_l = d.total_liters;
      onData(out);
    } else {
      onData(d); // gateway/data and ai/trash already use your names
    }
  });

  // check every 5 s whether the node went quiet
  setInterval(() => {
    const online = Date.now() - lastSeen < OFFLINE_AFTER_MS;
    if (online !== wasOnline) {
      wasOnline = online;
      onOnline(online);
    }
  }, 5000);
}

/* ---------- Send ---------- */
function publishCommand(topic, value) {
  // topic is "gate" or "pump", value is "open"/"close"/"on"/"off"
  //console.log("sending", topic, value);
  if (!mqttClient) return;
  mqttClient.publish(
    PREFIX + "cmd/gateway",
    JSON.stringify({ [topic + "_cmd"]: value }),
  );
}
