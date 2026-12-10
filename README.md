# AgroPrecisión Riego MQTT

Sistema de riego de dos sectores con ESP32, sensores YL-69, bomba y electroválvulas. El firmware funciona localmente y comparte telemetría por MQTT con un panel web de solo lectura.

| Componente | Código |
|---|---|
| ESP32 y LCD | [Firmware y cableado](firmware/HumedadAmbiental/) |
| Panel, historial y consejos | [Vista previa web](panel-riego/) |

Cada sector comienza a regar por debajo del 40 % y termina al superar el 50 %. La bomba se comparte entre ambos sectores. El panel registra la telemetría en el navegador y presenta consejos mediante reglas locales.

Prepara el firmware con Arduino IDE y crea tus archivos locales a partir de las plantillas. Para el panel usa Node.js 22 o posterior. Copia `panel-riego/.env.example` a `panel-riego/.env`, completa un usuario MQTT de solo lectura y ejecuta desde `panel-riego`:

```sh
npm ci
npm run preview
```

Abre `http://127.0.0.1:4173/`. El proceso local mantiene las credenciales del broker fuera del navegador.
