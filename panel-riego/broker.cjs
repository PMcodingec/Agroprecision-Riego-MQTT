const net = require('node:net');
const http = require('node:http');
const { createHash, timingSafeEqual } = require('node:crypto');
const aedes = require('aedes')();
const { WebSocketServer, createWebSocketStream } = require('ws');

const { MQTT_PUBLISH_PASSWORD, MQTT_READ_PASSWORD } = process.env;
const topic = 'agroprecision/riego/telemetria';
if (!MQTT_PUBLISH_PASSWORD || !MQTT_READ_PASSWORD || MQTT_PUBLISH_PASSWORD === MQTT_READ_PASSWORD) {
  throw new Error('Define MQTT_PUBLISH_PASSWORD y MQTT_READ_PASSWORD con valores distintos.');
}
const secrets = new Map([['riego-esp32', MQTT_PUBLISH_PASSWORD], ['riego-panel', MQTT_READ_PASSWORD]]);
const digest = value => createHash('sha256').update(value).digest();
aedes.authenticate = (client, username, password, done) => {
  const expected = secrets.get(username);
  const allowed = Boolean(expected && password && timingSafeEqual(digest(expected), digest(password)));
  if (allowed) client.role = username;
  done(null, allowed);
};
aedes.authorizePublish = (client, packet, done) =>
  done(client.role === 'riego-esp32' && packet.topic === topic ? null : new Error('Publicación denegada'));
aedes.authorizeSubscribe = (client, subscription, done) =>
  done(null, client.role === 'riego-panel' && subscription.topic === topic ? subscription : null);

const tcp = net.createServer(aedes.handle);
const web = http.createServer((request, response) => response.writeHead(404).end());
const ws = new WebSocketServer({ server: web, path: '/mqtt', maxPayload: 16384 });
ws.on('connection', socket => {
  const stream = createWebSocketStream(socket);
  stream.on('error', () => stream.destroy());
  aedes.handle(stream);
});
tcp.listen(1883, '127.0.0.1', () => console.log('MQTT local en 127.0.0.1:1883'));
web.listen(8083, '127.0.0.1', () => console.log('WebSocket local en ws://127.0.0.1:8083/mqtt'));
