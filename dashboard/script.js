/* ---------- Settings (change these in one place) ---------- */
const TANK_HEIGHT_CM = 30; // placeholder: inside height of the tank, sensor to floor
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
};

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
  li.innerHTML = `<time>${now()}</time><span class="dot" style="background:${color}"></span><span>${msg}</span>`;
  const ul = $("log");
  ul.insertBefore(li, ul.firstChild);
  while (ul.children.length > 8) ul.removeChild(ul.lastChild);
}

/* ---------- Render ---------- */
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

  $("flow").textContent = data.flow_lpm.toFixed(1);
  $("volume").textContent = Math.round(data.total_volume_l).toLocaleString();
  $("temp").textContent = data.temp_c.toFixed(1);
  $("hum").textContent = Math.round(data.humidity_pct);
  $("weather").textContent = data.raining ? "Raining" : "Dry";
  $("weatherSub").textContent = data.raining
    ? "Monitoring water level"
    : "No rain detected";

  const badge = $("trashBadge");
  badge.textContent = data.trash_detected ? "Trash detected" : "Clear";
  badge.classList.toggle("alert", data.trash_detected);
  $("snap").innerHTML = data.image_url
    ? `<img src="${data.image_url}" alt="Latest trash snapshot">`
    : $("snap").dataset.empty;
  $("updated").textContent = now();

  document.querySelectorAll(".btn").forEach((b) => {
    b.classList.toggle("active", data[b.dataset.topic] === b.dataset.v);
  });
}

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
  if (data.pump !== prev.pump)
    addLog(
      data.pump === "on" ? "Pump turned on." : "Pump turned off.",
      "#2FA866",
    );
  render();
}

/* Commands. Fake now: pretend the ESP32 confirmed right away.
   With NETPIE: publish "@msg/" + topic with value, and let the
   ESP32's reported data call onData() when it has actually moved. */
function sendCommand(topic, value) {
  setTimeout(() => onData({ [topic]: value }), 300);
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

document.querySelectorAll(".btn").forEach((b) =>
  b.addEventListener("click", () => {
    if (data[b.dataset.topic] !== b.dataset.v)
      sendCommand(b.dataset.topic, b.dataset.v);
  }),
);

/* Test panel (delete with the card in index.html when real data is connected) */
const dist = $("dist");
dist.max = TANK_HEIGHT_CM;
dist.value = data.distance_cm;
$("distVal").textContent = data.distance_cm;
dist.addEventListener("input", () => {
  $("distVal").textContent = dist.value;
  onData({ distance_cm: +dist.value });
});
$("trashChk").addEventListener("change", (e) =>
  onData({ trash_detected: e.target.checked }),
);
$("rainChk").checked = data.raining;
$("rainChk").addEventListener("change", (e) =>
  onData({ raining: e.target.checked }),
);

addLog("Dashboard started.", "#2FA866");
render();
