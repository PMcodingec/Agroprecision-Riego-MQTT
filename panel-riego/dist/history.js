const DAY = 86400000;
const FRESH_MS = 90000;
const LIMIT = 25000;
const LAST_SOURCE = 'agroprecision:last-history';
const ranges = { hour: 3600000, day: DAY, week: 7 * DAY };
const formatTime = new Intl.DateTimeFormat('es-EC', { timeZone: 'America/Guayaquil',
  month: 'short', day: 'numeric', hour: '2-digit', minute: '2-digit' });

export function advice(samples, now) {
  const last = samples.at(-1);
  if (!last || now - last.t > FRESH_MS) return 'Espera una lectura reciente antes de evaluar este sector.';
  if (last.dry === null) return 'Comprueba que el sensor del sector esté enviando su estado.';
  if (!last.dry) return 'El suelo está húmedo según el sensor. Mantén el umbral actual mientras el estado sea estable.';
  if (last.open) return 'El suelo está seco y se ordenó abrir la válvula. Revisa la próxima lectura después del riego.';

  let since = last.t;
  let lastClose = null;
  for (let i = samples.length - 2; i >= 0; --i) {
    const reading = samples[i];
    const next = samples[i + 1];
    if (since - reading.t > FRESH_MS || reading.dry !== true) break;
    if (lastClose === null && reading.open && !next.open) lastClose = next.t;
    since = reading.t;
  }
  if (lastClose !== null && last.t - lastClose >= 5 * 60000) {
    return 'El sensor sigue marcando seco varios minutos después de un cierre registrado. Comprueba el caudal y la ubicación de la sonda.';
  }
  if (last.t - since >= 10 * 60000) {
    return 'El sensor lleva al menos diez minutos marcando seco. Comprueba el suelo y el ajuste del potenciómetro.';
  }
  return 'El sensor marca suelo seco. Observa si el próximo ciclo cambia la lectura.';
}

export function setupHistory() {
  const sector = document.querySelector('#history-sector');
  const range = document.querySelector('#history-range');
  const canvas = document.querySelector('#history-chart');
  const empty = document.querySelector('#history-empty');
  const description = document.querySelector('#history-description');
  const extent = document.querySelector('#history-extent');
  const hint = document.querySelector('#history-storage');
  const tips = [1, 2].map(id => document.querySelector('#tip-' + id));
  let key = '';
  let points = [];
  let storageAvailable = true;

  function useKey(next) {
    if (key === next) return;
    key = next;
    points = [];
    try {
      const saved = JSON.parse(localStorage.getItem(key) || '[]');
      if (Array.isArray(saved)) points = saved.filter(p => Number.isFinite(p?.t) &&
        Array.isArray(p.z) && p.z.length === 2 && p.z.every(z =>
          z && (z.dry === null || typeof z.dry === 'boolean') && typeof z.open === 'boolean'))
        .sort((a, b) => a.t - b.t).slice(-LIMIT);
      localStorage.setItem(LAST_SOURCE, key);
    } catch {
      storageAvailable = false;
    }
    refresh();
  }

  function record(t, zones) {
    if (!key || t < Date.now() - 7 * DAY) return;
    const z = zones.map(zone => ({ dry: typeof zone.soilDry === 'boolean' ? zone.soilDry : null,
      open: zone.valveOpen }));
    const previous = points.at(-1);
    if (previous && (t < previous.t || (t === previous.t &&
        z.every((state, i) => state.dry === previous.z[i].dry && state.open === previous.z[i].open)))) return;
    points.push({ t, z });
    const cutoff = Date.now() - 7 * DAY;
    while (points.length && (points[0].t < cutoff || points.length > LIMIT)) points.shift();
    try {
      localStorage.setItem(key, JSON.stringify(points));
    } catch {
      storageAvailable = false;
    }
    refresh();
  }

  function refresh() {
    const now = Date.now();
    tips.forEach((tip, i) => {
      tip.textContent = advice(points.map(p => ({ t: p.t, ...p.z[i] })), now);
    });
    hint.textContent = storageAvailable
      ? 'Hasta 7 días en este navegador. Se registran datos mientras el panel está conectado.'
      : 'El navegador no pudo guardar el historial. Las lecturas nuevas se conservan mientras esta página esté abierta.';

    const end = Math.max(now, points.at(-1)?.t ?? now);
    const start = end - ranges[range.value];
    const index = Number(sector.value) - 1;
    const visible = points.filter(p => p.t >= start && p.t <= end);
    const before = points.findLast(p => p.t < start && start - p.t <= FRESH_MS);
    const samples = (before ? [before, ...visible] : visible).map(p => ({ t: p.t, ...p.z[index] }));
    empty.hidden = samples.length > 0;
    canvas.hidden = samples.length === 0;
    extent.hidden = canvas.hidden;
    if (canvas.hidden) {
      description.textContent = '';
      return;
    }
    extent.firstElementChild.textContent = formatTime.format(start);
    extent.lastElementChild.textContent = formatTime.format(end);
    const count = visible.length === 1 ? '1 registro' : visible.length + ' registros';
    description.textContent = count + ' en el periodo. Última lectura visible: ' +
      formatTime.format(samples.at(-1).t) + '.';
    draw(samples, start, end);
  }

  function draw(samples, start, end) {
    const w = canvas.clientWidth;
    const h = canvas.clientHeight;
    if (!w || !h) return;
    const scale = Math.min(window.devicePixelRatio || 1, 2);
    canvas.width = Math.round(w * scale);
    canvas.height = Math.round(h * scale);
    const ctx = canvas.getContext('2d');
    if (!ctx) return;
    ctx.scale(scale, scale);
    const left = 70;
    const right = w - 12;
    const x = timestamp => left + (right - left) * (Math.max(start, timestamp) - start) / (end - start);
    const lanes = [
      { field: 'dry', label: 'Seco', alt: 'Húmedo', top: 32, bottom: 65, color: '#ffb997', tint: '#292338' },
      { field: 'open', label: 'Abierta', alt: 'Cerrada', top: 111, bottom: 144, color: '#71dec9', tint: '#142c3c' },
    ];
    ctx.font = '14px system-ui';
    ctx.textBaseline = 'middle';
    for (const lane of lanes) {
      ctx.fillStyle = lane.tint;
      ctx.fillRect(left, lane.top - 13, right - left, lane.bottom - lane.top + 26);
      ctx.fillStyle = lane.color;
      ctx.fillText(lane.label, 4, lane.top);
      ctx.fillText(lane.alt, 4, lane.bottom);
      ctx.strokeStyle = '#405474';
      ctx.lineWidth = 1;
      ctx.beginPath();
      for (const y of [lane.top, lane.bottom]) {
        ctx.moveTo(left, y);
        ctx.lineTo(right, y);
      }
      for (let mark = 0; mark <= 4; ++mark) {
        const gridX = left + (right - left) * mark / 4;
        ctx.moveTo(gridX, lane.top - 13);
        ctx.lineTo(gridX, lane.bottom + 13);
      }
      ctx.stroke();
      ctx.fillStyle = ctx.strokeStyle = lane.color;
      ctx.lineWidth = 3;
      ctx.beginPath();
      for (let i = 0; i < samples.length; i++) {
        const point = samples[i];
        if (point[lane.field] === null) continue;
        const y = point[lane.field] ? lane.top : lane.bottom;
        const next = samples[i + 1];
        const from = x(point.t);
        ctx.moveTo(from, y);
        if (next && next.t - point.t <= FRESH_MS) {
          const to = x(next.t);
          ctx.lineTo(to, y);
          if (next[lane.field] !== null) ctx.lineTo(to, next[lane.field] ? lane.top : lane.bottom);
        }
        if (point.t >= start) ctx.fillRect(from - 1, y - 2, 3, 4);
      }
      ctx.stroke();
    }
  }

  sector.addEventListener('change', refresh);
  range.addEventListener('change', refresh);
  new ResizeObserver(refresh).observe(canvas.parentElement);
  try {
    const previous = localStorage.getItem(LAST_SOURCE);
    if (previous?.startsWith('agroprecision:history:')) useKey(previous);
  } catch {
    storageAvailable = false;
  }
  refresh();

  return {
    source(endpoint, topic) {
      useKey('agroprecision:history:' + JSON.stringify([endpoint.origin, endpoint.pathname, topic]));
    },
    record,
    refresh,
  };
}
