import { setupHistory } from './history.js';

const find = (selector) => document.querySelector(selector);
const history = setupHistory();
const status = find('#connection');
const updated = find('#updated');
const air = find('#air');
const pump = find('#pump');
const sectorIds = [1, 2];
const rows = sectorIds.map((id) => {
  const zone = find('#zone').content.firstElementChild.cloneNode(true);
  zone.querySelector('h3').textContent = 'Sector ' + id;
  find('#rows').append(zone);
  return zone;
});
const percent = new Intl.NumberFormat('es-EC', { maximumFractionDigits: 1 });
const date = new Intl.DateTimeFormat('es-EC', { dateStyle: 'short', timeStyle: 'medium', timeZone: 'America/Guayaquil' });
let connected = false;
let lastReading = null;

function refreshStatus() {
  if (!connected) return;
  status.dataset.state = lastReading && Date.now() - lastReading <= 90000 ? 'live' : 'waiting';
  status.textContent = !lastReading ? 'Broker conectado. Esperando al ESP32.'
    : Date.now() - lastReading > 90000 ? 'Sin lecturas recientes del ESP32.'
    : 'Recibiendo lecturas del ESP32.';
}

function isHumidity(value) {
  return Number.isFinite(value) && value >= 0 && value <= 100;
}

function render(data) {
  const time = Date.parse(data?.timestamp);
  if (!Number.isFinite(time) || time > Date.now() + 60000 ||
      !Array.isArray(data.zones) || data.zones.length !== sectorIds.length ||
      !(data.airHumidity === null || isHumidity(data.airHumidity))) return;
  const zones = sectorIds.map(id => data.zones.find(zone => zone?.id === id));
  if (!zones.every(zone => zone && (zone.soilHumidity === null || isHumidity(zone.soilHumidity)) &&
      typeof zone.valveOpen === 'boolean') || time < lastReading) return;
  lastReading = time;
  air.textContent = data.airHumidity === null ? '—' : percent.format(data.airHumidity) + ' %';
  pump.textContent = data.pumpOn === true ? 'Prendida' : data.pumpOn === false ? 'Apagada' : 'Sin lectura';
  pump.parentElement.dataset.active = data.pumpOn === true;
  rows.forEach((row, index) => {
    const { soilHumidity, soilDry, valveOpen } = zones[index];
    const meter = row.querySelector('meter');
    meter.parentElement.hidden = soilHumidity === null;
    meter.value = soilHumidity ?? 0;
    meter.setAttribute('aria-label', 'Humedad del suelo del sector ' + sectorIds[index]);
    row.querySelector('strong').textContent = soilHumidity !== null ? percent.format(soilHumidity) + ' %'
      : soilDry === true ? 'Seco' : soilDry === false ? 'Húmedo' : '—';
    row.dataset.soil = soilDry === true ? 'dry' : soilDry === false ? 'wet' : 'unknown';
    const valve = row.querySelector('.valve');
    valve.dataset.open = valveOpen;
    valve.textContent = valveOpen ? 'Válvula abierta' : 'Válvula cerrada';
  });
  updated.textContent = 'Última lectura ' + date.format(time);
  history.record(time, zones);
  refreshStatus();
}

let cursor = 0;
let source = '';

async function updatePreview() {
  try {
    const response = await fetch('/api/mqtt-state?since=' + cursor, { cache: 'no-store' });
    if (!response.ok) throw new Error('Vista previa no disponible');
    const { configured, endpoint, topic, state, records } = await response.json();
    if (!configured) {
      status.dataset.state = 'waiting';
      status.textContent = 'Completa las credenciales MQTT en el archivo .env local.';
      return;
    }
    const nextSource = JSON.stringify([endpoint, topic]);
    if (source !== nextSource) {
      source = nextSource;
      lastReading = null;
      history.source(new URL(endpoint), topic);
    }
    connected = state === 'connected';
    for (const record of records) {
      render(record.data);
      cursor = record.id;
    }
    if (connected) {
      refreshStatus();
    } else {
      status.dataset.state = state === 'waiting' ? 'waiting' : 'offline';
      status.textContent = state === 'denied' ? 'EMQX rechazó las credenciales o el permiso de lectura.'
        : state === 'waiting' ? 'Conectando al broker…' : 'Broker desconectado. Reintentando…';
    }
  } catch {
    connected = false;
    status.dataset.state = 'offline';
    status.textContent = 'Vista previa sin conexión. Reintentando…';
  } finally {
    setTimeout(updatePreview, 2000);
  }
}
setInterval(history.refresh, 30000);
updatePreview();
