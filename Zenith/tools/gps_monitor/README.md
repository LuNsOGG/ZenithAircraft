# Monitor GPS BZ-251

Puedes abrir [Iniciar_monitor.cmd](Iniciar_monitor.cmd) o iniciar el monitor desde esta carpeta.

```powershell
python -B monitor.py --auto-connect
python -B monitor.py --demo
```

Requiere Python 3.10+, Tkinter y pyserial 3.5 para la conexión real. El arranque automático busca una sola ZenithAircraft con VID/PID `CAFE:4001`. También puedes elegir el COM en la ventana o indicar `--port COM11` si Windows conserva ese número. El USB CDC admite una sola aplicación con el puerto abierto a la vez.

La ventana distingue el enlace USB, el enlace UART y la validez de la posición. Muestra coordenadas en grados decimales, altitud GNSS sobre el nivel medio del mar, velocidad sobre el suelo, hora UTC, satélites usados y HDOP cuando están disponibles. El dial indica curso sobre el suelo con referencia al norte verdadero y se habilita desde 1 m/s. Este umbral pertenece al monitor. El curso GNSS describe la trayectoria. Para el rumbo de proa de SixPack hace falta un magnetómetro con orientación y calibración verificadas. [Manual de integración u-blox M10](https://content.u-blox.com/sites/default/files/documents/MAX-M10M-00B_IntegrationManual_UBX-22038241.pdf#page=17)

## Cableado de esta etapa

| BZ-251 | DevEBox STM32F407VET6 |
| --- | --- |
| TX | PA3, USART2 RX (AF7) |
| RX | PA2, reservado para USART2 TX. El firmware de lectura deja PA2 como entrada. |
| VCC | 5 V |
| GND | GND común |
| SCL (pin 5) | PE12, contacto 17 de J3. |
| SDA (pin 6) | PE11, contacto 18 de J3. |
| PPS, si está expuesto | Libre |

Verifica que TX y RX correspondan al arnés de la unidad y al nivel lógico de 3,3 V. El fabricante documenta salida NMEA/UBX, configuración de 115200 bit/s y una frecuencia predeterminada de 10 Hz. La frecuencia real depende de la configuración de la unidad. Leer el magnetómetro requiere conectar SCL y SDA y verificar sus pull-ups y niveles antes de conectarlos al STM32. [Ficha del BZ-251](https://bzgnss.com/products/bzgnss-bz-121-bz-181-bz-251-dual-protocol-gps-positioning-module-suitable-fpv-out-of-control-rescue-fixed-wing-crossing-drones) · [Cableado del GPS y la brújula](https://robu-prod-media.s3.ap-south-1.amazonaws.com/uploads/2024/02/R100759.pdf#page=3)

## Firmware y uso por SixPack

`usart2.c/.h` recibe en 8N1 con un búfer circular de 1024 bytes por DMA1, stream 5, canal 4. `bz251.c/.h` procesa un máximo de 96 bytes por servicio, incluido el servicio cooperativo de SD. Arranca en 230 400 bit/s, la velocidad observada en banco en esta unidad. Prueba también 115 200, 38 400, 9 600 y 57 600 bit/s si pasan 2,5 s sin GGA, RMC o NAV-PVT válidos a nivel de protocolo. La lectura funciona con o sin una posición válida. [Mapa de DMA en STM32 RM0090](https://www.st.com/resource/en/reference_manual/rm0090-stm32f407-advanced-armbased-32bit-mcus-stmicroelectronics.pdf#page=310)

Comprueba las sumas de verificación NMEA y UBX. Combina las aportaciones de GGA y RMC si coinciden en su hora UTC y llegan con menos de 500 ms de separación. Da prioridad a UBX NAV-PVT mientras esté reciente cuando ambos protocolos están activos. El receptor sigue con su configuración de origen. [Descripción de las interfaces M10](https://content.u-blox.com/sites/default/files/documents/u-blox-M10-SPG-5.21_InterfaceDescription_UBXDOC-304424225-20430.pdf)

Cada cliente CDC habilita `"gps":1` con `GPS ON\n`. El flujo se emite hasta 10 Hz nominales y se intercalan las tramas activas de los otros sensores. `GPS OFF\n` o cerrar el puerto detiene el envío USB. El CSV v5 usa la misma solución GPS y la guarda en la fila del BMP388 y el BMI160 aunque el monitor esté cerrado. [Columnas y unidades del CSV](../../firmware/stm32f407/sd/README.md#csv-v5-para-sil-sixpack)

| Campo JSON | Interpretación |
| --- | --- |
| `gps` | Versión del mensaje, `1`. |
| `seq`, `ms`, `age_ms` | Secuencia de publicaciones y tiempo nominal desde el arranque en TIM2. `ms` indica cuándo la STM32 terminó de decodificar el mensaje, con el retardo de UART y del bucle. `age_ms=-1` marca la ausencia de mensajes de navegación recientes. |
| `proto` | `0` sin mensaje vigente, `1` NMEA, `2` UBX. |
| `valid` | Máscara de validez. Bit 0 posición, 1 altitud, 2 velocidad, 3 curso, 4 satélites, 5 HDOP, 6 hora UTC. Leer cada magnitud solo con su bit activo. |
| `lat_e7`, `lon_e7` | Grados decimales multiplicados por 10 000 000. Latitud sur y longitud oeste llevan signo negativo. |
| `alt_msl_mm`, `speed_mm_s`, `cog_e5` | Altitud sobre el nivel medio del mar en mm, velocidad sobre el suelo en mm/s y curso en grados multiplicados por 100 000. |
| `sv`, `hdop_centi`, `utc_ms` | Satélites usados, HDOP multiplicado por 100 cuando llega GGA y hora GNSS en ms desde medianoche UTC. |
| `baud`, `rx`, `uart_err`, `rx_lost`, `bad`, `drops` | Velocidad local, bytes recibidos, incidentes de UART/DMA, bytes descartados de la cola, errores de tramas y publicaciones GPS descartadas en USB. |

Para consumir las posiciones en otra aplicación, usa el bit 0 de `valid`, conserva la referencia temporal de `ms` y revisa `age_ms`. Una secuencia repetida en USB identifica una publicación reutilizada. En NMEA, dos secuencias con la misma hora UTC pueden aportar campos de una misma solución. El curso y la velocidad son magnitudes sobre el suelo. El monitor presenta los datos del receptor sin aplicar una corrección de altitud o de rumbo.

## Verificación en banco

Tras una carga autorizada, el Watch permite observar `g_bz251_fix`, `g_bz251_status` y `g_usart2_status`. Con vista al cielo, comprueba el avance de secuencia y la validez de latitud y longitud. En una captura de un solo COM, habilita `IMU ON` y `GPS ON` y comprueba simultáneamente `v:1`, `imu:1` y `gps:1`. Compara las tasas y descartes con la captura de referencia de v4. La exactitud, el rumbo magnético y el comportamiento en la aeronave requieren sus propias mediciones.
## Magnetómetro

El magnetómetro usa un bus I²C por software en PE12 (SCL) y PE11 (SDA), con
salidas de drenador abierto y pull-ups externos a 3,3 V en su propio bus.
El firmware verifica la identidad del QMC5883L en `0x0D` o del QMC5883P en
`0x2C`. También comprueba si el QMC5883L responde en `0x0C`, dirección publicada
en la ficha del [BZ-251 rev. 1.0](https://device.report/m/7204e90255a063cc1e53bc7d9d564ea980e7bc12613c66eeedcafe4a0ea25ac7_optim.pdf#page=7).
El monitor se suscribe con `MAG ON` y muestra los ejes nativos X/Y/Z en cuentas
(LSB), su edad y el rumbo magnético preliminar. `MAG OFF` deshabilita su envío
por USB. La trama `mag:1` llega con independencia de la posición y la velocidad GNSS.

`heading_cdeg` contiene un entero entre `0` y `35999` en centésimas de grado.
El firmware aplica `atan2(Y, X)` y supone el sensor nivelado, con +X al frente,
+Y a la izquierda y +Z hacia arriba. El campo es `null` si la muestra caduca,
falla o carece de componente en XY. Las imágenes anteriores enviaban solo los ejes.
Para usarlo como rumbo de proa hace falta verificar el montaje, calibrar el campo
magnético y compensar la inclinación. [Nota de aplicación NXP AN4248](https://www.nxp.com/docs/en/application-note/AN4248.pdf)
