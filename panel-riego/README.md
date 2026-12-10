# Panel web de AgroPrecisión

El panel muestra la humedad del aire y de dos sectores, además del estado de las válvulas y la bomba. Guarda hasta siete días de lecturas recibidas en el navegador mientras la página está conectada.

1. Copia `.env.example` como `.env`.
2. Completa la URL WebSocket segura del broker, el tema y las credenciales de un usuario MQTT de solo lectura. Si la contraseña incluye espacios o `#`, escríbela entre comillas.
3. Ejecuta `npm ci` y `npm run preview` con Node.js 22 o posterior.
4. Abre `http://127.0.0.1:4173/`. Reinicia el proceso si modificas el archivo `.env`.

El servidor de vista previa escucha en la interfaz local. El navegador recibe la telemetría sin acceder al archivo de credenciales.
