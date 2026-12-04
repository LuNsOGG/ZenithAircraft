# SixPack SIL

Panel académico de seis instrumentos de vuelo para ejecutar en el navegador.

Abre [index.html](index.html) para usar el simulador sin instalar paquetes.

- [Descripción de SixPack](../README.md)
- [Guía de uso y comprobaciones manuales](../docs/informacion/GUIA_SIL.md)
- [Descripción general de ZenithAircraft](../../README.md)

## Telemetría en vivo por USB-C

Con Node.js 18 o posterior, ejecuta `node serve.cjs` desde esta carpeta. Abre
[SixPack en localhost](http://127.0.0.1:8080/) en Chrome o Edge de escritorio,
selecciona **USB en vivo** y pulsa **Conectar**. Elige el puerto USB CDC de
la STM32 (`CAFE:4001`, observado como COM11 en Windows). Cierra antes los
monitores Python o demás aplicaciones que tengan abierto ese puerto. **Simulador**
libera el puerto y vuelve a los controles SIL. Una secuencia que estaba en curso
queda pausada y se puede continuar.

| Instrumento | Fuente en USB |
|---|---|
| Velocidad | Velocidad sobre el suelo (GS) del BZ-251 en nudos. El anemómetro (ASI) del simulador representa velocidad aérea |
| Horizonte artificial | Actitud estimada con acelerómetro y giroscopio BMI160. Montaje Y+ hacia proa y Z+ hacia arriba |
| Altímetro | BMP388 en pies. Selección entre altitud barométrica estándar y altura relativa al cero de la placa |
| Coordinador de virajes | Tasa de guiñada estimada con BMI160 y bola aproximada a partir de la fuerza específica lateral. Suavizado con constantes de tiempo de 0,30 s y 0,45 s, respectivamente |
| Indicador de rumbo | Guiñada relativa del BMI160, inicializada por sesión o al recuperar la actitud. Puede derivar con el tiempo |
| Variómetro | Pendiente de la altitud barométrica en una ventana de hasta 2,5 s y suavizado con constante de tiempo de 0,60 s. Se muestra en ft/min y conserva su referencia al alternar el altímetro |

El panel GPS muestra posición, altitud GNSS sobre el nivel medio del mar,
velocidad en m/s, hora UTC, satélites usados y HDOP según la validez de cada
campo. El dial separado muestra **curso sobre el suelo respecto al norte
verdadero** desde 1 m/s, cuando el receptor entrega curso válido. El
magnetómetro QMC5883 queda pendiente mientras sus líneas I²C estén libres.
El altímetro y el variómetro conservan el BMP388 como fuente.

Las gráficas muestran 30 s de recepción: alturas barométricas (escalas
verticales independientes), velocidad vertical, aceleración y giro del BMI160,
velocidad sobre el suelo y altitud GNSS. Las tramas caducadas o inválidas y los
ejes saturados dejan huecos. SixPack envía `IMU ON` y `GPS ON` al conectar,
y `IMU OFF` y `GPS OFF` al desconectar. Por el mismo puerto CDC llegan BMP388
e IMU a hasta 20 Hz nominales y GPS a hasta 10 Hz nominales. El panel usa
[Web Serial](https://developer.chrome.com/docs/capabilities/serial/) y los
protocolos de [alturas](../../Zenith/tools/altitude_monitor/README.md#protocolo),
[IMU](../../Zenith/tools/bmi160_monitor/README.md#tramas-bmi160-v1) y
[GPS](../../Zenith/tools/gps_monitor/README.md#firmware-y-uso-por-sixpack).

## Pruebas de desarrollo

Con Node.js 18 o posterior, ejecuta desde esta carpeta:

```sh
node tests/run-tests.cjs
node --test tests/usb-telemetry.test.js tests/usb-serial.test.cjs
```

También puedes ejecutar `node SixPack/sil/tests/run-tests.cjs` desde la raíz del
repositorio. Las pruebas de desarrollo usan datos y puertos simulados.
