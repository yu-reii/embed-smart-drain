/* ---------- Settings (change these in one place) ---------- */
const TANK_HEIGHT_CM = 28; // placeholder: inside height of the tank, sensor to floor
const THRESHOLD_PCT = 50; // rising / critical above this

const STATES = {
  normal: { label: "Normal", color: "#00BCD4", dark: true },
  trash: { label: "Trash detected", color: "#6C4CF1", dark: false },
  rising: { label: "Rising", color: "#E9B52F", dark: true },
  critical: { label: "Critical", color: "#E5484D", dark: false },
  error: { label: "Sensor error", color: "#8AA0A7", dark: false },
};

/* ---------- Data (field names agreed with the team) ---------- */
let data = {
  distance_cm: -1,
  flow_lpm: 0,
  total_volume_l: 0,
  raining: false,
  temp_c: null,
  humidity_pct: null,
  gate: "",
  pump: "",
  valve: "", // Node valve: "open" / "close"
  pump_guard: false, // true when the Node's no-flow guard stopped the pump
  trash_detected: false,
  image_url: "",
};
/*let data = {
  distance_cm: 12,
  flow_lpm: 18.4,
  total_volume_l: 1240,
  raining: true,
  temp_c: 29.6,
  humidity_pct: 78,
  gate: "open",
  pump: "off",
  trash_detected: false,
  image_url: "",
};*/

/* ---------- Logic ---------- */
function waterLevelPct(distanceCm) {
  if (distanceCm < 0) return null; // -1 = no echo
  const pct = ((TANK_HEIGHT_CM - distanceCm) / TANK_HEIGHT_CM) * 100;
  return Math.max(0, Math.min(100, pct));
}
function getState(pct, trash) {
  if (pct === null) return "error";
  if (pct < THRESHOLD_PCT) return trash ? "trash" : "normal";
  return trash ? "critical" : "rising";
}

/* ---------- Helpers ---------- */
const $ = (id) => document.getElementById(id);
const now = () =>
  new Date().toLocaleTimeString([], {
    hour: "2-digit",
    minute: "2-digit",
    hour12: false,
  });

function addLog(msg, color) {
  const li = document.createElement("li");
  li.innerHTML = `<time>${now()}</time><span class="dot" style="background:${color}"></span><span></span>`;
  li.lastChild.textContent = msg; // textContent: text from MQTT can't inject HTML
  const ul = $("log");
  ul.insertBefore(li, ul.firstChild);
  while (ul.children.length > 8) ul.removeChild(ul.lastChild);
}

/* ---------- Render ---------- */
let shownImage = null; // the photo currently on screen
function render() {
  const pct = waterLevelPct(data.distance_cm);
  const key = getState(pct, data.trash_detected);
  const st = STATES[key];

  document.documentElement.style.setProperty("--state", st.color);
  $("fill").style.height = (pct ?? 0) + "%";
  $("pct").textContent = pct === null ? "--" : Math.round(pct) + "%";
  $("bracket").style.height = pct === null ? "0" : 100 - pct + "%";
  $("gapCm").textContent =
    data.distance_cm < 0 ? "--" : Math.round(data.distance_cm) + " cm";
  const chip = $("stateChip");
  chip.textContent = st.label;
  chip.classList.toggle("dark", st.dark);

  // Number(...) || 0 so a missing or null value from the hardware can't crash render()
  $("flow").textContent = (Number(data.flow_lpm) || 0).toFixed(1);
  $("volume").textContent = Math.round(Number(data.total_volume_l) || 0).toLocaleString();
  // Control Room card was removed from index.html; only fill it if it comes back.
  if ($("temp"))
    $("temp").textContent = data.temp_c === null ? "--" : data.temp_c.toFixed(1);
  if ($("hum"))
    $("hum").textContent =
      data.humidity_pct === null ? "--" : Math.round(data.humidity_pct);
  $("weather").textContent = data.raining ? "Raining" : "Dry";
  $("weatherSub").textContent = data.raining
    ? "Monitoring water level"
    : "No rain detected";

  const badge = $("trashBadge");
  badge.textContent = data.trash_detected ? "Trash detected" : "Clear";
  badge.classList.toggle("alert", data.trash_detected);
  // Build the <img> as an element, not an HTML string, so a strange image_url
  // from MQTT can't inject HTML into the page.
  // Only rebuild when the photo changed (render() runs every few seconds).
  if (data.image_url !== shownImage) {
    shownImage = data.image_url;
    if (data.image_url) {
      const img = document.createElement("img");
      img.src = data.image_url;
      img.alt = "Latest trash snapshot";
      $("snap").replaceChildren(img);
    } else {
      $("snap").innerHTML = $("snap").dataset.empty;
    }
  }
  $("aiInfo").textContent = data.ai_label
    ? `${data.ai_label} (${Math.round((data.trash_confidence || 0) * 100)}%)`
    : "--";
  $("updated").textContent = data.image_ts
    ? new Date(data.image_ts).toLocaleTimeString([], { hour: "2-digit", minute: "2-digit", hour12: false })
    : "--:--";

  document.querySelectorAll(".btn").forEach((b) => {
    const t = b.dataset.topic;
    b.classList.toggle("active", data[t] === b.dataset.v);
    // "Sending…" while we wait for the hardware to confirm this exact button
    const waiting = pending[t] && pending[t].value === b.dataset.v;
    b.textContent = waiting ? "Sending…" : b.dataset.label;
    b.style.opacity = waiting ? "0.6" : "";
  });
}

/* ---------- Pending commands ----------
   A click goes Dashboard -> NETPIE -> Gateway -> waits for the Node's next
   message (every 5 s, or up to 5 min if asleep) -> Node reports back.
   Until then the button says "Sending…". */
const PENDING_TIMEOUT_MS = 20000;
const pending = {}; // topic -> { value, at }
const NICE = { valve: "Valve", pump: "Pump", gate: "Gate" };

function clearConfirmedPending() {
  Object.keys(pending).forEach((t) => {
    if (data[t] === pending[t].value) {
      addLog(`${NICE[t] || t} confirmed by hardware.`, "#2FA866");
      delete pending[t];
    }
  });
}

setInterval(() => {
  let changed = false;
  Object.keys(pending).forEach((t) => {
    if (Date.now() - pending[t].at > PENDING_TIMEOUT_MS) {
      const hint = t === "valve" ? " (the valve only opens when water is high)" : "";
      addLog(
        `No confirmation for ${NICE[t] || t} yet: Node may be asleep${hint}.`,
        "#E9B52F",
      );
      delete pending[t];
      changed = true;
    }
  });
  if (changed) render();
}, 1000);

/* Call this whenever new data arrives (fake now, NETPIE later). */
function onData(incoming) {
  const before = getState(waterLevelPct(data.distance_cm), data.trash_detected);
  const prev = { ...data };
  data = { ...data, ...incoming };
  const after = getState(waterLevelPct(data.distance_cm), data.trash_detected);

  if (after !== before)
    addLog(`Status changed to ${STATES[after].label}.`, STATES[after].color);
  if (data.raining !== prev.raining)
    addLog(
      data.raining ? "Rain detected: monitoring water level." : "Rain stopped.",
      data.raining ? "#E9B52F" : "#2FA866",
    );
  if (data.trash_detected !== prev.trash_detected)
    addLog(
      data.trash_detected ? "Trash detected at trap." : "Trash cleared.",
      data.trash_detected ? "#6C4CF1" : "#2FA866",
    );
  if (data.gate !== prev.gate)
    addLog(data.gate === "open" ? "Gate opened." : "Gate closed.", "#2FA866");
  if (data.pump_guard && !prev.pump_guard)
    addLog("Pump stopped: no flow detected (dry-run guard).", "#E5484D");
  else if (data.pump !== prev.pump)
    addLog(
      data.pump === "on" ? "Pump turned on." : "Pump turned off.",
      "#2FA866",
    );
  if (incoming.gw_event) {
    const EVENT_TEXT = {
      flow_check_failed: "Valve/gate open but no water flowing: check for a blockage.",
    };
    const ev = incoming.gw_event;
    addLog(EVENT_TEXT[ev.type] || `Gateway event: ${ev.type}`, "#E5484D");
  }
  if (data.valve !== prev.valve && prev.valve !== "")
    addLog(data.valve === "open" ? "Valve opened." : "Valve closed.", "#2FA866");
  clearConfirmedPending();
  render();
}

/* Commands. Fake now: pretend the ESP32 confirmed right away.
   With NETPIE: publish "@msg/" + topic with value, and let the
   ESP32's reported data call onData() when it has actually moved. */
function sendCommand(topic, value) {
  if (topic === "system") {
    // One-shot actions: no state to highlight, so just log the click.
    addLog(
      value === "stop" ? "Sent: stop valve and pump." : "Sent: back to automatic mode.",
      value === "stop" ? "#E5484D" : "#2FA866",
    );
    if (!USE_FAKE_DATA) publishCommand(topic, value);
    return;
  }
  pending[topic] = { value, at: Date.now() };
  addLog(`Sent: ${NICE[topic] || topic} ${value} (waiting for hardware…)`, "#8AA0A7");
  render();
  if (USE_FAKE_DATA) {
    setTimeout(() => onData({ [topic]: value }), 300);
  } else {
    publishCommand(topic, value); // button turns green only when hardware reports back
  }
}

// state: "live", "sleep" (Node in its 5-min deep sleep) or "offline".
// true/false still work, so fake-data mode is unchanged.
const LIVE_STYLE = {
  live: { text: "Live", color: "" },
  sleep: { text: "Sleeping", color: "#8AA0A7" },
  offline: { text: "Offline", color: "#E5484D" },
};
function setLive(state) {
  if (state === true) state = "live";
  if (state === false) state = "offline";
  const s = LIVE_STYLE[state] || LIVE_STYLE.offline;
  $("liveText").textContent = s.text;
  $("live").style.color = s.color;
  $("live").querySelector("i").style.background = s.color;
}
/* ---------- Setup ---------- */
$("snap").dataset.empty = $("snap").innerHTML;
$("today").textContent = new Date().toLocaleDateString("en-GB", {
  weekday: "short",
  day: "numeric",
  month: "short",
  year: "numeric",
});

$("legend").innerHTML = ["normal", "trash", "rising", "critical"]
  .map(
    (k) =>
      `<li><i style="background:${STATES[k].color}"></i>${STATES[k].label}</li>`,
  )
  .join("");
$("note").textContent =
  `Normal: below ${THRESHOLD_PCT}%, no trash. Trash detected: below ${THRESHOLD_PCT}%, trash. ` +
  `Rising: above ${THRESHOLD_PCT}%, no trash. Critical: above ${THRESHOLD_PCT}%, trash.`;

document.querySelectorAll(".btn").forEach((b) => {
  b.dataset.label = b.textContent.trim(); // so render() can swap in "Sending…" and back
  b.addEventListener("click", () => {
    const t = b.dataset.topic;
    if (pending[t] && pending[t].value === b.dataset.v) return; // already waiting
    if (data[t] !== b.dataset.v) sendCommand(t, b.dataset.v);
  });
});

if (!USE_FAKE_DATA) {
  setLive("offline"); // offline until the first message arrives
  const LIVE_LOG = {
    live: ["Node online.", "#2FA866"],
    sleep: ["Node sleeping (calm, wakes every 5 min).", "#8AA0A7"],
    offline: ["Node offline (no data).", "#E5484D"],
  };
  startDataSource(onData, (state) => {
    setLive(state);
    addLog(...LIVE_LOG[state]);
  });
}
addLog("Dashboard started.", "#2FA866");
render();
