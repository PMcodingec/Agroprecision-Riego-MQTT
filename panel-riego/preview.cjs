const http = require('node:http');
const { readFile } = require('node:fs/promises');
const path = require('node:path');
const mqtt = require('mqtt');

try {
  process.loadEnvFile(path.join(__dirname, '.env'));
} catch (error) {
  if (error.code !== 'ENOENT') throw error;
}

const { MQTT_URL, MQTT_TOPIC, MQTT_USERNAME, MQTT_PASSWORD } = process.env;
let endpoint;
try {
  const url = new URL(MQTT_URL);
  if (url.protocol === 'wss:' && !url.username && !url.password) endpoint = url;
} catch { /* La respuesta indicará que falta configurar MQTT. */ }
const configured = Boolean(endpoint && MQTT_TOPIC && !/[+#\u0000]/.test(MQTT_TOPIC) &&
    MQTT_USERNAME && MQTT_PASSWORD);

const files = new Map([
  ['/', ['index.html', 'text/html']],
  ['/index.html', ['index.html', 'text/html']],
  ['/panel.css', ['panel.css', 'text/css']],
  ['/panel.js', ['panel.js', 'text/javascript']],
  ['/history.js', ['history.js', 'text/javascript']],
]);
let state = 'waiting';
let sequence = Date.now();
const records = [];

const server = http.createServer(async (req, res) => {
  const url = new URL(req.url, 'http://127.0.0.1');
  const pathname = url.pathname;
  res.setHeader('Cache-Control', 'no-store');
  if (req.method !== 'GET') {
    res.writeHead(405).end();
    return;
  }
  if (pathname === '/api/mqtt-state') {
    const since = Number(url.searchParams.get('since')) || 0;
    res.setHeader('Content-Type', 'application/json; charset=utf-8');
    res.end(JSON.stringify({ configured, endpoint: endpoint ? endpoint.origin + endpoint.pathname : null,
      topic: MQTT_TOPIC || null, state, records: records.filter(record => record.id > since) }));
    return;
  }
  const file = files.get(pathname);
  if (!file) {
    res.writeHead(404).end();
    return;
  }
  try {
    const body = await readFile(path.join(__dirname, 'dist', file[0]));
    res.writeHead(200, { 'Content-Type': file[1] + '; charset=utf-8' }).end(body);
  } catch {
    res.writeHead(500).end();
  }
});

const port = Number(process.env.PORT ?? 4173);
const host = process.env.PORT ? '0.0.0.0' : '127.0.0.1';

server.listen(port, host, () => {
  console.log(`Panel escuchando en ${host}:${port}`);
  if (!configured) {
    console.log('MQTT pendiente: completa las credenciales de lectura en .env.');
    return;
  }
  const client = mqtt.connect(endpoint.href, { username: MQTT_USERNAME, password: MQTT_PASSWORD,
    reconnectPeriod: 5000, resubscribe: false });
  client.on('connect', () => {
    client.subscribe(MQTT_TOPIC, { qos: 0 }, (error, grants) => {
      state = !error && grants?.[0]?.qos === 0 ? 'connected' : 'denied';
    });
  });
  client.on('close', () => { if (state !== 'denied') state = 'offline'; });
  client.on('error', error => { state = [4, 5, 134, 135].includes(error.code) ? 'denied' : 'offline'; });
  client.on('message', (topic, payload) => {
    if (topic !== MQTT_TOPIC) return;
    try {
      const data = JSON.parse(payload.toString());
      if (!data || !Array.isArray(data.zones)) return;
      sequence = Math.max(Date.now(), sequence + 1);
      records.push({ id: sequence, data });
      if (records.length > 256) records.shift();
    } catch { /* Ignora paquetes que no sean datos JSON. */ }
  });
});
