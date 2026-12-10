# AgroPrecisión en el ESP32

Abre `HumedadAmbiental.ino` en Arduino IDE. Selecciona **ESP32 Dev Module** y el puerto serie de tu placa. El sketch usa DHT sensor library de Adafruit, hd44780 y PubSubClient 2.8.

## Configurar Wi-Fi desde el celular

1. Copia `ConfigPortal.local.h.example` como `ConfigPortal.local.h`, elige una clave propia de 8 a 63 caracteres y carga el sketch. Desde el celular, busca **Riego-Config** y conéctate con esa clave. Si el ESP32 arranca sin credenciales o falla el intento con la red guardada, primero escanea las redes cercanas y después abre el portal.
2. Conéctate a esa red, conserva la conexión aunque el celular indique que carece de internet y abre **http://192.168.4.1/**.
3. Selecciona tu Wi-Fi de **2,4 GHz** de la lista, escribe su contraseña y pulsa **Probar conexión**. Si tu red no aparece, pulsa **Volver a buscar redes** o abre **Ingresar el nombre de mi red** y escribe el nombre exacto.
4. **Riego-Config** se pausa durante la prueba. La LCD dice **Conectando a WiFi**. Si aparece **Conectado a WiFi**, la conexión funcionó y el ESP32 intenta guardar la red. Si aparece **Error en conexion**, vuelve a conectarte a **Riego-Config** con la misma clave y abre el portal para ver el diagnóstico.

## MQTT con EMQX Cloud

1. En tu despliegue Serverless, crea un usuario con permiso de publicar en `agroprecision/riego/telemetria` y descarga el certificado CA del despliegue.
2. Copia `ConfigMqtt.local.h.example` como `ConfigMqtt.local.h` en la misma carpeta. Completa el host, el usuario, la contraseña y el certificado PEM. Escribe el host sin protocolo ni puerto. Mantén el archivo local fuera del repositorio.
3. Compila y carga el sketch. El ESP32 sincroniza la hora por NTP para validar TLS y publica en el puerto **8883**. El último mensaje queda retenido para los nuevos suscriptores.
4. En el `.env` local del panel usa `wss://HOST:8084/mqtt`, el mismo tema y un usuario con permiso de solo lectura.

El mensaje incluye `airHumidity` del DHT11, `soilDry` y `valveOpen` para cada sector y `pumpOn` para la bomba.

Alimenta los módulos YL-69 a 3,3 V y usa GND común. Conecta **AO1 a GPIO34** y **AO2 a GPIO35**. Las conexiones **DO1 a GPIO18** y **DO2 a GPIO17** sirven para diagnóstico.

El porcentaje relativo se calcula con el promedio de ocho lecturas ADC según la escala de 12 bits: 4095 equivale a 0 % y 0 equivale a 100 %. El monitor serie a **115200**, la LCD y MQTT muestran el porcentaje con dos decimales.

El monitor también indica cada dos segundos los niveles esperados y leídos en GPIO25, GPIO26 y GPIO33. `NO COINCIDE` señala una discrepancia en el pin del ESP32. Para comprobar el contacto del relé, mide `COM` y `NO` con la carga desconectada.

Las válvulas usan GPIO25 y GPIO26. La bomba usa **GPIO33 → IN4**. El ESP32 revisa el suelo cada 2 segundos. Cada sector solicita riego por debajo de 40 % y deja de solicitarlo al superar 50 %. Las dos válvulas pueden estar abiertas al mismo tiempo. Al comenzar, se abren las válvulas solicitadas y se espera 750 ms antes de encender la bomba. Cuando cesa la última solicitud, primero se apaga la bomba y luego, tras 750 ms, se cierra la última válvula. Los comandos `1` y `2` inician una prueba manual de cinco segundos, `0` detiene el riego y pausa el automático, y `a` lo reanuda.

La LCD 20×4 alterna entre la humedad del aire, los dos sectores y la bomba. El panel muestra **Seco** o **Húmedo** y el estado comandado de cada electroválvula.
