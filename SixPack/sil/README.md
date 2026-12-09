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
| Coordinador de virajes | Tasa de guiñada estimada con BMI160 y bola aproximada a partir de la fuerza específica lateral. Suavizado con constantes de tiempo de 0,30 s y 0,45 s, respectivamente. En USB y CSV, cada lectura se muestra según su propia validez |
| Indicador de rumbo | Rumbo magnético fusionado del BMI160 y el QMC5883. Sigue por giro durante cortes magnéticos |
| Variómetro | Pendiente de la altitud barométrica en una ventana de hasta 2,5 s y suavizado con constante de tiempo de 0,60 s. Se muestra en ft/min y conserva su referencia al alternar el altímetro |

El panel GPS muestra posición, altitud GNSS sobre el nivel medio del mar,
velocidad en m/s, hora UTC, satélites usados y HDOP según la validez de cada
campo. El dial separado muestra **curso sobre el suelo respecto al norte
verdadero** desde 1 m/s, cuando el receptor entrega curso válido. En USB en
vivo, el panel también muestra el **rumbo magnético preliminar** del QMC5883
en el plano del módulo, calculado con el mismo mapeo del indicador de rumbo.
El altímetro y el variómetro conservan el BMP388 como fuente.

El indicador de rumbo se inicia en **REL** hasta confirmar tres muestras
magnéticas coherentes. En **MAG**, el giroscopio propaga la actitud, el
acelerómetro corrige la inclinación y el campo magnético de tres ejes corrige
gradualmente la guiñada. La corrección usa muestras próximas en tiempo de la
STM32, una constante de 2,5 s y el recorrido angular corto al cruzar el norte.
Si pasan 450 ms sin una referencia magnética aceptada, aparece **GIRO** y el
rumbo sigue con el BMI160. Al recuperar el campo, la corrección vuelve de forma
gradual. Si se reinicia la actitud del BMI160, vuelve a **REL** al recuperarla.

El perfil de [calibración de banco](src/magnetic-calibration.js) corresponde
al QMC5883L del BZ-251 con la cerámica hacia arriba. Corrige los desplazamientos
y la escala de los ejes nativos, después alinea la proa con la referencia de
1° magnético. El panel XY y la fusión usan el mismo campo corregido. El perfil
se midió con el montaje de banco y el dial indica cuándo lo está usando.
El modo Registro SD presenta la guiñada relativa calculada con el BMI160.

Las gráficas muestran 30 s de recepción: alturas barométricas (escalas
verticales independientes), velocidad vertical, aceleración y giro del BMI160,
velocidad sobre el suelo y altitud GNSS. Las tramas caducadas o inválidas y los
ejes saturados dejan huecos. SixPack envía `IMU ON`, `GPS ON` y `MAG ON` al
conectar y sus comandos `OFF` al desconectar. Por el mismo puerto CDC llegan BMP388
e IMU hasta a 20 Hz nominales y GPS y magnetómetro hasta a 10 Hz nominales. El panel usa
[Web Serial](https://developer.chrome.com/docs/capabilities/serial/) y los
protocolos de [alturas](../../Zenith/tools/altitude_monitor/README.md#protocolo),
[IMU](../../Zenith/tools/bmi160_monitor/README.md#tramas-bmi160-v1) y
[GPS](../../Zenith/tools/gps_monitor/README.md#firmware-y-uso-por-sixpack).

Los instrumentos suavizan las indicaciones e interpolan entre dos muestras
válidas próximas. En USB se usa un búfer visual de 125 ms para el BMP388 y el
BMI160 y se interpolan intervalos de hasta 125 ms. GS usa un búfer de 200 ms y
un límite de 250 ms. En CSV se interpolan intervalos de hasta 100 ms, sin
retrasar el reloj de reproducción. Los cambios del cero relativo y los
reinicios de actitud interrumpen la interpolación del instrumento afectado.

El indicador **RETENIDO** aparece por instrumento desde 225 ms sin una muestra
válida nueva del BMP388 o BMI160 en USB y desde 150 ms en CSV. La indicación
caduca tras 500 ms en USB y 250 ms en CSV. GS muestra el aviso tras 350 ms si
deja de haber solución válida, o tras 500 ms si la solución sigue vigente pero
se reutiliza. Las gráficas USB usan las muestras recibidas y el VSI calculado
con esas muestras. Una desconexión del puerto borra de inmediato las
indicaciones.

## Reproducción de la microSD

Selecciona **Registro SD**, abre un `LOGnnnnn.CSV` v5 o v6 copiado al equipo y pulsa
**Reproducir**. El archivo se lee localmente. Puedes pausar y elegir un instante
de la grabación con el control de tiempo. El tiempo de reproducción empieza
en la primera fila registrada. Si falta el salto de línea que termina la
última fila, esa fila se omite y se informa en el panel. Los saltos recuperan
el estado de los filtros desde puntos de control de la grabación.

Junto al control de tiempo se indica la proporción de intervalos con fila y
los contadores acumulados al final del archivo. Al entrar en un hueco, el
panel muestra el intervalo de tiempo y los saltos de secuencia detectados.

El panel usa el BMP388 para altitud y VSI, el BMI160 para actitud y el BZ-251 para GS y curso.
Con v5, el HI indica guiñada relativa. En v6, los ejes del QMC5883 y las marcas de tiempo
del BMI160 alimentan la misma fusión y calibración de USB en vivo. El HI muestra REL, MAG o GIRO
según la vigencia de la referencia magnética en el tiempo de la grabación.
La descarga por USB se realiza con
[`download_sd.py`](../../Zenith/firmware/stm32f407/sd/README.md#descarga-por-usb-cdc).

## Pruebas de desarrollo

Con Node.js 18 o posterior, ejecuta desde esta carpeta:

```sh
node tests/run-tests.cjs
node --test tests/usb-telemetry.test.js tests/usb-serial.test.cjs
```

También puedes ejecutar `node SixPack/sil/tests/run-tests.cjs` desde la raíz del
repositorio. Las pruebas de desarrollo usan datos y puertos simulados.
