// config.example.js -> copy to config.js and fill in. config.js is in .gitignore.
// Use the DASHBOARD device's keys from portal.netpie.io, never the Gateway's or Node's.
window.NETPIE_CONFIG = {
  url: "wss://mqtt.netpie.io:8084/mqtt", // port not confirmed yet: check the F12 console for "[NETPIE] Connected"
  clientId: "PUT-DASHBOARD-CLIENT-ID-HERE",
  token: "PUT-DASHBOARD-TOKEN-HERE",
  secret: "PUT-DASHBOARD-SECRET-HERE",
};
