#include <DHT.h>
#include <Wire.h>
#include <driver/gpio.h>
#include <hd44780.h>
#include <hd44780ioClass/hd44780_I2Cexp.h>
// Activa MQTT completando ConfigMqtt.local.h con los datos de tu broker.
#if __has_include("ConfigMqtt.local.h")
#include "ConfigMqtt.local.h"
#else
constexpr char MQTT_HOST[] = "";
constexpr char MQTT_USUARIO[] = "";
constexpr char MQTT_CLAVE[] = "";
constexpr char MQTT_CA[] = "";
#endif
#include <Preferences.h>
#include <PubSubClient.h>
#include <WebServer.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <time.h>
#include <atomic>
#include <vector>

namespace {
constexpr char TEMA[] = "agroprecision/riego/telemetria";
constexpr int SECTORES = 2;
constexpr int RELE_BOMBA = SECTORES;
constexpr char NOMBRE_AP[] = "Riego-Config";
#if __has_include("ConfigPortal.local.h")
#include "ConfigPortal.local.h"
#else
constexpr char CLAVE_AP[] = "";
#endif
constexpr uint16_t PUERTO_MQTT = 8883;
constexpr uint32_t PLAZO_WIFI_MS = 25000;
constexpr uint32_t REINTENTO_MS = 30000;
constexpr uint32_t ENVIO_MS = 30000;
constexpr uint32_t ESPERA_ESCANEO_MS = 600;
constexpr uint32_t ESCANEO_POR_CANAL_MS = 350;
constexpr uint32_t ESPERA_PAUSA_PORTAL_MS = 1500;
constexpr time_t HORA_VALIDA = 1700000000;  // Descarta la hora inicial sin sincronizar.

constexpr char PORTAL[] = R"HTML(<!doctype html>
<html lang="es"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Wi-Fi de AgroPrecisión</title>
<style>body{font:1rem system-ui;max-width:26rem;margin:2rem auto;padding:1rem;color:#15332c}
label,input,button,select{display:block;width:100%;box-sizing:border-box}input,button,select{font:inherit;padding:.65rem;margin:.3rem 0 1rem}</style>
<h1>Configurar Wi-Fi</h1>
<form id="wifi" method="post" action="/wifi">
<label>Red Wi-Fi<select id="red" name="ssid" disabled></select></label>
<button type="button" id="buscar">Volver a buscar redes</button>
<p id="busqueda" role="status">Buscando redes Wi-Fi de 2,4 GHz…</p>
<details id="manual">
<summary>Ingresar el nombre de mi red</summary>
<label>Nombre exacto de la red<input name="ssidManual" maxlength="32"></label>
</details>
<label>Contraseña<input type="password" name="clave" maxlength="64"></label>
<button id="conectar" disabled>Probar conexión</button>
</form>
<p id="estado" role="status"></p>
<script>
const red = document.getElementById('red');
const buscar = document.getElementById('buscar');
const conectar = document.getElementById('conectar');
const busqueda = document.getElementById('busqueda');
const formulario = document.getElementById('wifi');
const estado = document.getElementById('estado');
const manual = document.getElementById('manual');
let conexionOcupada = true;
let listaAnterior = '';
let consultando = false;

function actualizarBoton() {
  const nombreManual = manual.open && formulario.elements.ssidManual.value;
  conectar.disabled = conexionOcupada || (!nombreManual && (red.disabled || !red.value));
}

async function consultar() {
  if (consultando) return;
  consultando = true;
  try {
    const datos = await (await fetch('/redes', {cache:'no-store'})).json();
    const lista = JSON.stringify(datos.redes);
    if (lista !== listaAnterior) {
      const seleccion = red.value;
      red.replaceChildren(new Option('Selecciona tu red', ''));
      for (const nombre of datos.redes) red.add(new Option(nombre, nombre));
      if (datos.redes.includes(seleccion)) red.value = seleccion;
      listaAnterior = lista;
    }
    buscar.disabled = datos.ocupado || datos.buscando;
    red.disabled = datos.buscando || !datos.redes.length;
    conexionOcupada = datos.buscando || datos.ocupado;
    actualizarBoton();
    busqueda.textContent = datos.buscando ? 'Buscando redes Wi-Fi…'
      : datos.error ? 'Vuelve a buscar o ingresa el nombre de tu red.'
      : datos.redes.length ? '' : 'No se encontraron redes visibles de 2,4 GHz. Puedes ingresar el nombre.';

    const respuesta = await fetch('/estado', {cache:'no-store'});
    estado.textContent = await respuesta.text();
  } catch {} finally {
    consultando = false;
  }
}
buscar.onclick = async () => {
  buscar.disabled = true;
  try {
    await fetch('/buscar', {method:'POST'});
  } catch {
    busqueda.textContent = 'Vuelve a conectarte al Wi-Fi del ESP32.';
  } finally {
    consultar();
  }
};
red.onchange = actualizarBoton;
manual.ontoggle = actualizarBoton;
formulario.elements.ssidManual.oninput = actualizarBoton;
formulario.onsubmit = async (evento) => {
  evento.preventDefault();
  const datos = new URLSearchParams(new FormData(formulario));
  if (!manual.open) datos.delete('ssidManual');
  conectar.disabled = true;
  formulario.elements.clave.value = '';
  try {
    const respuesta = await fetch('/wifi', {method:'POST', body:datos});
    if (respuesta.status === 202) {
      estado.textContent = 'Riego-Config se pausará. Mira la LCD. Si falla, vuelve a conectarte al portal.';
    }
  } catch {
    estado.textContent = 'Vuelve a conectarte al Wi-Fi del ESP32.';
  } finally {
    consultar();
  }
};
consultar(); setInterval(consultar, 1500);
</script>
</html>)HTML";

struct Credenciales {
  char ssid[33];
  char clave[65];
};

struct Lectura {
  float aire;
  bool sueloSeco[SECTORES];
  float porcentajeSuelo[SECTORES];
  uint8_t valvulasAbiertas;
  bool bomba;
  uint32_t instante;
};

enum class EstadoWifi : uint8_t { Inicio, Portal, Conectando, Conectado, Error };

Preferences preferencias;
WebServer portal(80);
WiFiClientSecure tls;
PubSubClient mqtt(tls);
QueueHandle_t cola = nullptr;
Credenciales guardadas{};
Credenciales enPrueba{};
char idMqtt[32];
bool almacenamientoDisponible = false;
bool portalActivo = false;
bool intentando = false;
bool pruebaManual = false;
bool pruebaEnEspera = false;
bool redOperativa = false;
bool buscandoRedes = false;
bool escaneoPendiente = false;
bool escaneoInicialSolicitado = false;
bool errorBusqueda = false;
std::vector<String> redesEncontradas;
const char* estadoPortal = "Selecciona tu red e ingresa su contraseña.";
char detalleConexion[172];
std::atomic<bool> asociacionWifi{false};
std::atomic<uint8_t> motivoWifi{0};
std::atomic<EstadoWifi> estadoLcdWifi{EstadoWifi::Inicio};
std::atomic<bool> portalLcdActivo{false};
uint32_t inicioIntento = 0;
uint32_t inicioSolicitud = 0;
uint32_t ultimoErrorWifi = 0;
uint32_t conexionConfirmada = 0;
uint32_t inicioEsperaEscaneo = 0;

bool tieneMqtt() {
  return MQTT_HOST[0] && MQTT_USUARIO[0] && MQTT_CLAVE[0] && MQTT_CA[0];
}

void iniciarIntento(const Credenciales& datos, bool manual) {
  motivoWifi.store(0);
  asociacionWifi.store(false);
  const wl_status_t inicio = WiFi.begin(datos.ssid, datos.clave);
  Serial.printf("Wi-Fi: intento iniciado, estado %d.\n", static_cast<int>(inicio));
  intentando = true;
  pruebaManual = manual;
  inicioIntento = millis();
  estadoLcdWifi.store(EstadoWifi::Conectando);
}

void registrarEventoWifi(arduino_event_id_t evento, arduino_event_info_t info) {
  if (evento == ARDUINO_EVENT_WIFI_STA_CONNECTED) {
    motivoWifi.store(0);
    asociacionWifi.store(true);
  } else if (evento == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
    const uint8_t motivo = info.wifi_sta_disconnected.reason;
    if (motivo != WIFI_REASON_ASSOC_LEAVE) {
      asociacionWifi.store(false);
      motivoWifi.store(motivo);
    }
  }
}

const char* explicarFalloWifi(uint8_t motivo, bool asociado) {
  switch (motivo) {
    case WIFI_REASON_NO_AP_FOUND:
      return "El ESP32 no encontró esa red. Verifica el nombre exacto, la señal y que sea de 2,4 GHz.";
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
      return "Falló la autenticación. Revisa la clave y que el router permita WPA2-Personal.";
    case WIFI_REASON_ASSOC_FAIL:
      return "El router no aceptó la conexión. Revisa la señal y la configuración Wi-Fi del router.";
    default:
      return asociado ? "El ESP32 se asoció, pero no obtuvo una IP. Revisa que el DHCP del router esté activo."
                      : "El intento terminó sin conexión. Revisa que la red sea de 2,4 GHz y vuelve a probar.";
  }
}

bool aceptarClave(const String& clave) {
  if (clave.isEmpty() || (clave.length() >= 8 && clave.length() <= 63)) return true;
  if (clave.length() != 64) return false;
  for (size_t i = 0; i < clave.length(); ++i) {
    if (!isxdigit(static_cast<unsigned char>(clave[i]))) return false;
  }
  return true;
}

bool accesoDesdeAp() {
  if (portalActivo && portal.client().localIP() == WiFi.softAPIP()) return true;
  portal.send(403, "text/plain; charset=utf-8", "Conéctate a la red de configuración del ESP32.");
  return false;
}

void mostrarPortal(int codigo) {
  portal.sendHeader("Cache-Control", "no-store");
  portal.send(codigo, "text/html; charset=utf-8", PORTAL);
}

bool redEncontrada(const String& nombre) {
  for (const String& red : redesEncontradas) {
    if (red == nombre) return true;
  }
  return false;
}

void iniciarBusqueda() {
  buscandoRedes = true;
  escaneoPendiente = true;
  errorBusqueda = false;
  inicioEsperaEscaneo = millis();
}

void atenderBusqueda() {
  if (!buscandoRedes) return;
  if (escaneoPendiente) {
    if (millis() - inicioEsperaEscaneo < ESPERA_ESCANEO_MS) return;
    escaneoPendiente = false;
    const int16_t resultado = WiFi.scanNetworks(true, false, false, ESCANEO_POR_CANAL_MS);
    if (resultado == WIFI_SCAN_RUNNING) return;
    buscandoRedes = false;
    errorBusqueda = true;
    Serial.printf("Wi-Fi: no se pudo iniciar el escaneo (%d).\n", resultado);
    return;
  }
  const int16_t cantidad = WiFi.scanComplete();
  if (cantidad == WIFI_SCAN_RUNNING) return;
  buscandoRedes = false;
  errorBusqueda = cantidad < 0;
  if (errorBusqueda) {
    esp_wifi_scan_stop();
    Serial.printf("Wi-Fi: el escaneo no terminó (%d).\n", cantidad);
  } else {
    redesEncontradas.clear();
    for (int16_t i = 0; i < cantidad && i < 256; ++i) {
      const String nombre = WiFi.SSID(static_cast<uint8_t>(i));
      if (nombre.length() && !redEncontrada(nombre)) redesEncontradas.push_back(nombre);
    }
    Serial.printf("Wi-Fi: %u redes visibles.\n", static_cast<unsigned>(redesEncontradas.size()));
  }
  WiFi.scanDelete();
}

void agregarCadenaJson(String& json, const String& nombre) {
  json += '"';
  for (size_t i = 0; i < nombre.length(); ++i) {
    const unsigned char caracter = nombre[i];
    if (caracter == '"' || caracter == '\\') json += '\\';
    if (caracter < 0x20) {
      char escape[7];
      snprintf(escape, sizeof(escape), "\\u%04x", static_cast<unsigned>(caracter));
      json += escape;
    } else {
      json += static_cast<char>(caracter);
    }
  }
  json += '"';
}

void configurarRutas() {
  portal.on("/", HTTP_GET, [] {
    if (accesoDesdeAp()) mostrarPortal(200);
  });
  portal.on("/estado", HTTP_GET, [] {
    if (!accesoDesdeAp()) return;
    portal.sendHeader("Cache-Control", "no-store");
    portal.send(200, "text/plain; charset=utf-8", estadoPortal);
  });
  portal.on("/redes", HTTP_GET, [] {
    if (!accesoDesdeAp()) return;
    String json = "{\"redes\":[";
    for (size_t i = 0; i < redesEncontradas.size(); ++i) {
      if (i) json += ',';
      agregarCadenaJson(json, redesEncontradas[i]);
    }
    json += "],\"buscando\":";
    json += buscandoRedes ? "true" : "false";
    json += ",\"ocupado\":";
    json += (intentando || pruebaEnEspera || redOperativa) ? "true" : "false";
    json += ",\"error\":";
    json += errorBusqueda ? "true}" : "false}";
    portal.sendHeader("Cache-Control", "no-store");
    portal.send(200, "application/json; charset=utf-8", json);
  });
  portal.on("/buscar", HTTP_POST, [] {
    if (!accesoDesdeAp()) return;
    if (buscandoRedes || intentando || pruebaEnEspera || redOperativa) {
      portal.send(409);
      return;
    }
    iniciarBusqueda();
    portal.send(202);
  });
  portal.on("/wifi", HTTP_POST, [] {
    if (!accesoDesdeAp()) return;
    if (redOperativa || buscandoRedes || intentando || pruebaEnEspera) {
      mostrarPortal(409);
      return;
    }

    const String ssidManual = portal.arg("ssidManual");
    const String ssid = ssidManual.length() ? ssidManual : portal.arg("ssid");
    const String clave = portal.arg("clave");
    if (ssid.isEmpty() || ssid.length() > 32 || (!ssidManual.length() && !redEncontrada(ssid)) ||
        !aceptarClave(clave)) {
      estadoPortal = "Revisa el nombre exacto de la red y la longitud de su contraseña.";
      mostrarPortal(400);
      return;
    }

    ssid.toCharArray(enPrueba.ssid, sizeof(enPrueba.ssid));
    clave.toCharArray(enPrueba.clave, sizeof(enPrueba.clave));
    estadoPortal = "Riego-Config se pausará durante la prueba. Mira el estado en la LCD.";
    pruebaEnEspera = true;
    inicioSolicitud = millis();
    mostrarPortal(202);
  });
}

void abrirPortal() {
  if (portalActivo) return;
  if (strlen(CLAVE_AP) < 8 || strlen(CLAVE_AP) > 63) return;
  WiFi.mode(WIFI_AP_STA);
  if (!WiFi.softAP(NOMBRE_AP, CLAVE_AP)) {
    Serial.println("No se pudo abrir el portal Wi-Fi.");
    return;
  }
  portalActivo = true;
  portalLcdActivo.store(true);
  portal.begin();
  if (estadoLcdWifi.load() != EstadoWifi::Error) estadoLcdWifi.store(EstadoWifi::Portal);
  Serial.printf("Red de configuración: %s | http://192.168.4.1/\n", NOMBRE_AP);
}

void cerrarPortal(bool descartarRedes) {
  portal.stop();
  portalActivo = false;
  portalLcdActivo.store(false);
  if (descartarRedes) {
    escaneoInicialSolicitado = false;
    redesEncontradas.clear();
  }
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
}

void atenderWifi() {
  atenderBusqueda();
  if (portalActivo) portal.handleClient();
  const uint32_t ahora = millis();

  if (pruebaEnEspera && ahora - inicioSolicitud >= ESPERA_PAUSA_PORTAL_MS) {
    pruebaEnEspera = false;
    cerrarPortal(false);
    iniciarIntento(enPrueba, true);
    return;
  }

  if (WiFi.status() == WL_CONNECTED) {
    if (!redOperativa) {
      redOperativa = true;
      intentando = false;
      conexionConfirmada = ahora;
      estadoLcdWifi.store(EstadoWifi::Conectado);
      if (pruebaManual) {
        guardadas = enPrueba;
        const bool persistidas = almacenamientoDisponible &&
            preferencias.putBytes("wifi", &guardadas, sizeof(guardadas)) == sizeof(guardadas);
        estadoPortal = persistidas ? "Conectado. La red quedó guardada."
                                  : "Conectado. No se pudo guardar la red.";
        if (!persistidas) Serial.println("Wi-Fi conectado sin guardar credenciales.");
      } else {
        estadoPortal = "Conectado a la red guardada.";
      }
      Serial.printf("Wi-Fi conectado. IP: %s\n", WiFi.localIP().toString().c_str());
      configTime(0, 0, "pool.ntp.org", "time.nist.gov");
      if (!portalActivo) {
        escaneoInicialSolicitado = false;
        redesEncontradas.clear();
      }
    }
    if (portalActivo && ahora - conexionConfirmada >= 5000) cerrarPortal(true);
    return;
  }

  if (redOperativa) {
    redOperativa = false;
    estadoLcdWifi.store(EstadoWifi::Error);
    tls.stop();
    estadoPortal = "Se perdió la conexión. Puedes configurar otra red.";
    if (guardadas.ssid[0]) iniciarIntento(guardadas, false);
    return;
  }

  if (intentando && ahora - inicioIntento >= PLAZO_WIFI_MS) {
    const uint8_t motivo = motivoWifi.load();
    const bool asociado = asociacionWifi.load();
    intentando = false;
    WiFi.disconnect(false, false);
    ultimoErrorWifi = ahora;
    const char* explicacion = explicarFalloWifi(motivo, asociado);
    if (motivo) {
      snprintf(detalleConexion, sizeof(detalleConexion), "%s (código %u)", explicacion,
               static_cast<unsigned>(motivo));
    } else {
      snprintf(detalleConexion, sizeof(detalleConexion), "%s", explicacion);
    }
    estadoPortal = detalleConexion;
    estadoLcdWifi.store(EstadoWifi::Error);
    Serial.printf("Wi-Fi: %s\n", detalleConexion);
  }

  if (!intentando) {
    if (!portalActivo) {
      if (ahora - ultimoErrorWifi < 1000) return;
      if (!escaneoInicialSolicitado) {
        // Busca en modo estación antes de compartir el radio con el portal.
        WiFi.mode(WIFI_STA);
        escaneoInicialSolicitado = true;
        iniciarBusqueda();
      } else if (!buscandoRedes) {
        abrirPortal();
        if (!portalActivo) ultimoErrorWifi = ahora;
      }
      return;
    }
    if (!buscandoRedes && !pruebaEnEspera && !pruebaManual &&
        guardadas.ssid[0] && ahora - ultimoErrorWifi >= REINTENTO_MS) {
      iniciarIntento(guardadas, false);
    }
  }
}

void atenderMqtt(uint32_t ahora, const Lectura& lectura, bool hayLectura) {
  static uint32_t ultimoIntento = 0;
  static uint32_t ultimoEnvio = 0;
  static uint8_t ultimasValvulas = 0xff;
  static bool ultimaBomba = false;

  const time_t hora = time(nullptr);
  if (!redOperativa || portalActivo || !tieneMqtt() || hora < HORA_VALIDA) return;

  if (!mqtt.connected()) {
    if (ultimoIntento && ahora - ultimoIntento < REINTENTO_MS) return;
    ultimoIntento = ahora;
    if (!mqtt.connect(idMqtt, MQTT_USUARIO, MQTT_CLAVE)) {
      Serial.printf("MQTT: conexión rechazada o no disponible (%d).\n", mqtt.state());
      return;
    }
    ultimasValvulas = 0xff;
    Serial.println("Broker MQTT conectado.");
  }

  mqtt.loop();
  if (!hayLectura || (lectura.valvulasAbiertas == ultimasValvulas &&
      lectura.bomba == ultimaBomba && ahora - ultimoEnvio < ENVIO_MS)) return;

  char aire[12] = "null";
  if (isfinite(lectura.aire) && lectura.aire >= 0 && lectura.aire <= 100) {
    snprintf(aire, sizeof(aire), "%.1f", lectura.aire);
  }

  const time_t horaMedicion = hora - (ahora - lectura.instante) / 1000;
  struct tm utc;
  char fecha[24];
  if (!gmtime_r(&horaMedicion, &utc) ||
      !strftime(fecha, sizeof(fecha), "%Y-%m-%dT%H:%M:%SZ", &utc)) return;

  char mensaje[420];
  const int longitud = snprintf(mensaje, sizeof(mensaje),
      "{\"timestamp\":\"%s\",\"airHumidity\":%s,\"zones\":["
      "{\"id\":1,\"soilHumidity\":%.2f,\"soilDry\":%s,\"valveOpen\":%s},"
      "{\"id\":2,\"soilHumidity\":%.2f,\"soilDry\":%s,\"valveOpen\":%s}],\"pumpOn\":%s}",
      fecha, aire, lectura.porcentajeSuelo[0], lectura.sueloSeco[0] ? "true" : "false", (lectura.valvulasAbiertas & 1u) ? "true" : "false",
      lectura.porcentajeSuelo[1], lectura.sueloSeco[1] ? "true" : "false", (lectura.valvulasAbiertas & 2u) ? "true" : "false",
      lectura.bomba ? "true" : "false");
  if (longitud > 0 && longitud < static_cast<int>(sizeof(mensaje)) &&
      mqtt.publish(TEMA, mensaje, true)) {
    ultimoEnvio = ahora;
    ultimasValvulas = lectura.valvulasAbiertas;
    ultimaBomba = lectura.bomba;
  }
}

void tareaRed(void*) {
  const uint32_t id = static_cast<uint32_t>(ESP.getEfuseMac() >> 24);
  snprintf(idMqtt, sizeof(idMqtt), "agroprecision-%08lX", static_cast<unsigned long>(id));
  WiFi.persistent(false);
  WiFi.setAutoReconnect(false);
  WiFi.onEvent(registrarEventoWifi);
  WiFi.mode(WIFI_STA);
  almacenamientoDisponible = preferencias.begin("agro-riego", false);
  if (almacenamientoDisponible &&
      preferencias.getBytesLength("wifi") == sizeof(guardadas)) {
    preferencias.getBytes("wifi", &guardadas, sizeof(guardadas));
    guardadas.ssid[sizeof(guardadas.ssid) - 1] = '\0';
    guardadas.clave[sizeof(guardadas.clave) - 1] = '\0';
  }
  configurarRutas();
  if (guardadas.ssid[0]) iniciarIntento(guardadas, false);

  if (tieneMqtt()) {
    tls.setCACert(MQTT_CA);
    tls.setHandshakeTimeout(5);
    mqtt.setServer(MQTT_HOST, PUERTO_MQTT);
    mqtt.setSocketTimeout(4);
    mqtt.setBufferSize(512);
  } else {
    Serial.println("MQTT pendiente: completa ConfigMqtt.local.h.");
  }

  Lectura lectura{};
  bool hayLectura = false;
  for (;;) {
    atenderWifi();
    if (xQueueReceive(cola, &lectura, 0) == pdPASS) hayLectura = true;
    atenderMqtt(millis(), lectura, hayLectura);
    vTaskDelay(pdMS_TO_TICKS(25));
  }
}
}  // namespace

void iniciarRedRiego() {
  cola = xQueueCreate(1, sizeof(Lectura));
  if (!cola || xTaskCreatePinnedToCore(tareaRed, "RedRiego", 12288, nullptr, 1, nullptr, 0) != pdPASS) {
    if (cola) vQueueDelete(cola);
    cola = nullptr;
    Serial.println("No se pudo iniciar la tarea de red.");
  }
}

constexpr uint8_t PIN_DHT = 13;
constexpr uint8_t PIN_SDA = 21;
constexpr uint8_t PIN_SCL = 22;
constexpr uint8_t LCD_COLUMNAS = 20;
constexpr uint8_t LCD_FILAS = 4;
constexpr unsigned long INTERVALO_MS = 2000;
constexpr uint32_t PULSO_MANUAL_MS = 5000;
constexpr uint32_t ESPERA_VALVULA_MS = 750;
constexpr uint32_t BIENVENIDA_MS = 2000;
constexpr uint32_t PANTALLA_MS = 3000;
// Modulo en LOW. Usa true si todos los canales tienen un transistor NPN inversor.
// Usa false solo con entradas verificadas como compatibles con 3,3 V.
constexpr bool RELES_CON_TRANSISTOR = false;
constexpr gpio_num_t PINES_RELES[] = {GPIO_NUM_25, GPIO_NUM_26, GPIO_NUM_33};
constexpr uint8_t PINES_DO[SECTORES] = {18, 17};
constexpr uint8_t PINES_AO[SECTORES] = {34, 35};
constexpr int ADC_MAXIMO = 4095;
constexpr float UMBRAL_INICIO_RIEGO = 40.0f;
constexpr float UMBRAL_FIN_RIEGO = 50.0f;
constexpr uint32_t RELE_ENCENDIDO = RELES_CON_TRANSISTOR ? HIGH : LOW;
constexpr uint32_t RELE_APAGADO = RELES_CON_TRANSISTOR ? LOW : HIGH;

DHT dht(PIN_DHT, DHT11);
hd44780_I2Cexp lcd;
bool lcdLista = false;
unsigned long ultimaLectura = 0;
enum class EtapaRiego : uint8_t { Reposo, Abriendo, Regando, Cerrando };
EtapaRiego etapaRiego = EtapaRiego::Reposo;
uint32_t inicioEtapa = 0;
uint8_t valvulasAbiertas = 0;
uint8_t demandaAutomatica = 0;
uint8_t demandaManual = 0;
uint32_t ultimaApertura = 0;
bool evaluarMuestra = false;
bool automaticoPausado = false;
float humedadAmbiental = NAN;
bool sueloSeco[SECTORES]{};
float porcentajeSuelo[SECTORES]{};
uint32_t inicioLcd = 0;

void actualizarTelemetria() {
  if (!cola) return;
  const Lectura lectura{humedadAmbiental,
                        {sueloSeco[0], sueloSeco[1]},
                        {porcentajeSuelo[0], porcentajeSuelo[1]},
                        valvulasAbiertas, etapaRiego == EtapaRiego::Regando, millis()};
  xQueueOverwrite(cola, &lectura);
}

int leerAdcSuelo(int sector) {
  int suma = 0;
  for (int i = 0; i < 8; ++i) suma += analogRead(PINES_AO[sector]);
  return suma / 8;
}

void leerSuelo(bool registrar) {
  for (int i = 0; i < SECTORES; ++i) {
    const int adc = leerAdcSuelo(i);
    porcentajeSuelo[i] = (ADC_MAXIMO - adc) * 100.0f / ADC_MAXIMO;
    sueloSeco[i] = porcentajeSuelo[i] < UMBRAL_INICIO_RIEGO;
    if (registrar) {
      Serial.printf("Sector %d | DO GPIO%d=%d | AO GPIO%d ADC=%d | Humedad: %.2f %% (%s)\n",
                    i + 1, PINES_DO[i], digitalRead(PINES_DO[i]), PINES_AO[i], adc,
                    porcentajeSuelo[i], sueloSeco[i] ? "seco" : "humedo");
    }
  }
}

void registrarRele(int canal, uint32_t nivel) {
  const gpio_num_t pin = PINES_RELES[canal];
  const int lectura = gpio_get_level(pin);
  Serial.printf("Rele %s | GPIO%d orden=%u lectura=%d | %s\n",
                canal == RELE_BOMBA ? "Bomba/IN4" : canal == 0 ? "Valvula 1/IN1" : "Valvula 2/IN2",
                static_cast<int>(pin), static_cast<unsigned>(nivel), lectura,
                lectura == static_cast<int>(nivel) ? "OK" : "NO COINCIDE");
}

void aplicarValvulas(uint8_t destino) {
  const uint8_t cambios = valvulasAbiertas ^ destino;
  if (!cambios) return;
  if (cambios & destino) ultimaApertura = millis();
  for (int i = 0; i < SECTORES; ++i) {
    const uint8_t bit = 1u << i;
    if (!(cambios & bit)) continue;
    const bool abrir = destino & bit;
    gpio_set_level(PINES_RELES[i], abrir ? RELE_ENCENDIDO : RELE_APAGADO);
    Serial.printf("Sector %d: válvula %s | suelo %.2f %%.\n",
                  i + 1, abrir ? "abierta" : "cerrada", porcentajeSuelo[i]);
  }
  valvulasAbiertas = destino;
  actualizarTelemetria();
}

void ordenarBomba(bool prender) {
  const gpio_num_t pin = PINES_RELES[RELE_BOMBA];
  const uint32_t nivel = prender ? RELE_ENCENDIDO : RELE_APAGADO;
  const esp_err_t resultado = gpio_set_level(pin, nivel);
  const int lecturaPin = gpio_get_level(pin);
  Serial.printf("Bomba %s | GPIO%d orden=%u lectura=%d | GPIO: %s\n",
                prender ? "PRENDER" : "APAGAR", static_cast<int>(pin),
                static_cast<unsigned>(nivel), lecturaPin, esp_err_to_name(resultado));
}

void apagarBomba() {
  ordenarBomba(false);
  etapaRiego = EtapaRiego::Cerrando;
  inicioEtapa = millis();
  actualizarTelemetria();
}

void actualizarDemandaAutomatica() {
  if (!evaluarMuestra) return;
  evaluarMuestra = false;
  if (automaticoPausado) return;
  for (int i = 0; i < SECTORES; ++i) {
    const uint8_t bit = 1u << i;
    if (porcentajeSuelo[i] < UMBRAL_INICIO_RIEGO) demandaAutomatica |= bit;
    else if (porcentajeSuelo[i] > UMBRAL_FIN_RIEGO) demandaAutomatica &= ~bit;
  }
}

void atenderRiego() {
  if (Serial.available()) {
    const int comando = Serial.read();
    if (comando == '0') {
      automaticoPausado = true;
      demandaAutomatica = 0;
      demandaManual = 0;
      evaluarMuestra = false;
      Serial.println("Riego automatico pausado. Envia a para reanudar.");
    } else if (comando == 'a') {
      automaticoPausado = false;
      evaluarMuestra = true;
      Serial.println("Riego automatico reanudado.");
    } else if (comando >= '1' && comando <= '2' && etapaRiego == EtapaRiego::Reposo) {
      demandaManual = 1u << (comando - '1');
    } else if (comando == '4') {
      Serial.println("La bomba se activa durante el riego de un sector.");
    }
  }

  actualizarDemandaAutomatica();
  const uint32_t transcurrido = millis() - inicioEtapa;
  if (demandaManual && etapaRiego == EtapaRiego::Regando && transcurrido >= PULSO_MANUAL_MS) {
    demandaManual = 0;
  }
  const uint8_t demanda = demandaManual ? demandaManual : demandaAutomatica;
  switch (etapaRiego) {
    case EtapaRiego::Reposo:
      if (demanda) {
        etapaRiego = EtapaRiego::Abriendo;
        aplicarValvulas(demanda);
      }
      break;
    case EtapaRiego::Abriendo:
      aplicarValvulas(demanda);
      if (!demanda) {
        etapaRiego = EtapaRiego::Reposo;
      } else if (millis() - ultimaApertura >= ESPERA_VALVULA_MS) {
        ordenarBomba(true);
        etapaRiego = EtapaRiego::Regando;
        inicioEtapa = millis();
        actualizarTelemetria();
      }
      break;
    case EtapaRiego::Regando:
      if (!demanda) {
        apagarBomba();
      } else {
        // Da tiempo a la nueva válvula antes de cerrar la salida anterior.
        aplicarValvulas(valvulasAbiertas | demanda);
        if (millis() - ultimaApertura >= ESPERA_VALVULA_MS) aplicarValvulas(demanda);
      }
      break;
    case EtapaRiego::Cerrando:
      if (transcurrido >= ESPERA_VALVULA_MS) {
        etapaRiego = EtapaRiego::Reposo;
        aplicarValvulas(0);
      }
      break;
  }
}

void escribirFila(uint8_t fila, const char* mensaje) {
  static char filas[LCD_FILAS][LCD_COLUMNAS + 1]{};
  char siguiente[LCD_COLUMNAS + 1];
  snprintf(siguiente, sizeof(siguiente), "%-*.*s", LCD_COLUMNAS, LCD_COLUMNAS, mensaje);
  if (strcmp(filas[fila], siguiente) == 0) return;
  memcpy(filas[fila], siguiente, sizeof(siguiente));
  lcd.setCursor(0, fila);
  lcd.print(siguiente);
}

void mostrarBienvenida(const char* tercera, const char* cuarta) {
  escribirFila(0, "Bienvenidos a");
  escribirFila(1, "Agroprecisi\x01n");
  escribirFila(2, tercera);
  escribirFila(3, cuarta);
}

void mostrarLecturas(uint32_t pagina) {
  char valor[21];
  escribirFila(0, "Agroprecision");
  if (pagina == 0) {
    escribirFila(1, "Humedad del Aire");
    escribirFila(2, "");
    if (isfinite(humedadAmbiental)) {
      snprintf(valor, sizeof(valor), "%.0f %%", humedadAmbiental);
    } else {
      snprintf(valor, sizeof(valor), "Sin lectura");
    }
  } else if (pagina == SECTORES + 1) {
    escribirFila(1, "Bomba");
    escribirFila(2, "");
    snprintf(valor, sizeof(valor), "%s", etapaRiego == EtapaRiego::Regando ? "Prendida" : "Apagada");
  } else {
    escribirFila(1, "Humedad del suelo");
    char sector[12];
    snprintf(sector, sizeof(sector), "Sector %u", static_cast<unsigned>(pagina));
    escribirFila(2, sector);
    const int sectorIndex = pagina - 1;
    const char* estado = sueloSeco[sectorIndex] ? "Seco" : "Humedo";
    snprintf(valor, sizeof(valor), "%.2f %% | %s", porcentajeSuelo[sectorIndex], estado);
  }
  escribirFila(3, valor);
}

void actualizarPantalla(uint32_t ahora) {
  if (!lcdLista || ahora - inicioLcd < BIENVENIDA_MS) return;
  static EstadoWifi anterior = EstadoWifi::Inicio;
  static uint32_t cambioEstado = 0;
  const EstadoWifi actual = estadoLcdWifi.load();
  if (anterior != actual) {
    anterior = actual;
    cambioEstado = ahora;
  }
  const uint32_t transcurrido = ahora - cambioEstado;

  switch (actual) {
    case EstadoWifi::Portal:
      mostrarBienvenida("Configurar WiFi en", "red Riego-Config");
      break;
    case EstadoWifi::Conectando:
      mostrarBienvenida("Conectando al WiFi", "");
      break;
    case EstadoWifi::Conectado:
      if (transcurrido < BIENVENIDA_MS) mostrarBienvenida("Conectado al WiFi", "");
      else mostrarLecturas(((transcurrido - BIENVENIDA_MS) / PANTALLA_MS) % (SECTORES + 2));
      break;
    case EstadoWifi::Error:
      if (transcurrido >= PANTALLA_MS && portalLcdActivo.load()) {
        mostrarBienvenida("Configurar WiFi en", "red Riego-Config");
      } else {
        mostrarBienvenida("Error en conexion", "Revisa Riego-Config");
      }
      break;
    case EstadoWifi::Inicio:
      mostrarBienvenida("Iniciando", "");
      break;
  }
}

void setup() {
  // Mantén desenergizado el antiguo relé de sector 3 si su cable sigue puesto.
  gpio_set_level(GPIO_NUM_27, RELE_APAGADO);
  gpio_set_direction(GPIO_NUM_27, GPIO_MODE_OUTPUT);
  for (const gpio_num_t pin : PINES_RELES) {
    gpio_set_level(pin, RELE_APAGADO);
    gpio_set_direction(pin, GPIO_MODE_INPUT_OUTPUT);
  }
  Serial.begin(115200);
  if (strlen(CLAVE_AP) < 8 || strlen(CLAVE_AP) > 63) {
    Serial.println("Define CLAVE_AP en ConfigPortal.local.h para habilitar Riego-Config.");
  }
  ordenarBomba(false);
  Serial.println("Riego: 1 o 2 prueba un sector; 0 pausa el automatico; a reanuda.");
  for (const uint8_t pin : PINES_DO) pinMode(pin, INPUT_PULLDOWN);
  analogReadResolution(12);
  dht.begin();
  Wire.begin(PIN_SDA, PIN_SCL);
  const int resultadoLcd = lcd.begin(LCD_COLUMNAS, LCD_FILAS);
  lcdLista = resultadoLcd == 0;

  if (lcdLista) {
    lcd.backlight();
    uint8_t letraOConAcento[] = {0x02, 0x04, 0x0e, 0x11, 0x11, 0x11, 0x0e, 0x00};
    lcd.createChar(1, letraOConAcento);
    mostrarBienvenida("Iniciando", "");
  } else {
    Serial.printf("LCD I2C no detectada o incompatible (error %d).\n", resultadoLcd);
  }
  inicioLcd = millis();
  ultimaLectura = inicioLcd;
  leerSuelo(true);
  evaluarMuestra = true;
  iniciarRedRiego();
}

void loop() {
  const unsigned long ahora = millis();
  const bool nuevaLectura = ahora - ultimaLectura >= INTERVALO_MS;
  if (nuevaLectura) {
    ultimaLectura = ahora;
    leerSuelo(true);
    evaluarMuestra = true;
  }
  atenderRiego();
  actualizarPantalla(ahora);
  if (!nuevaLectura) return;

  humedadAmbiental = dht.readHumidity();
  for (int i = 0; i < SECTORES; ++i) {
    registrarRele(i, (valvulasAbiertas & (1u << i)) ? RELE_ENCENDIDO : RELE_APAGADO);
  }
  registrarRele(RELE_BOMBA, etapaRiego == EtapaRiego::Regando ? RELE_ENCENDIDO : RELE_APAGADO);
  actualizarTelemetria();
  if (isnan(humedadAmbiental)) {
    Serial.println("Sin lectura del DHT11. Revisa DATA, VCC y GND.");
    return;
  }

  char lectura[17];
  snprintf(lectura, sizeof(lectura), "%.0f %% HR", humedadAmbiental);
  Serial.printf("Humedad ambiental: %s\n", lectura);
}
