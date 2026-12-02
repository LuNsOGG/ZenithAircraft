# Registrador autónomo BMP388 en microSD

El firmware adquiere por SPI1 a partir de las notificaciones DRDY del BMP388 CJMCU-388. El mismo flujo alimenta ambas alturas, el CDC de TinyUSB y el registrador. El registro empieza desde el arranque con cualquier alimentación válida para la placa y se ejecuta sin un host USB. El firmware se usa como registrador de datos en el avión RC.

## SDIO del lector integrado

La página 1 del esquema identifica la ranura como U5 y el MCU como STM32F407VET6 en U2. Las fotos muestran el zócalo integrado, el cristal Y2 marcado 8 MHz y la serigrafía DevEBox STM32F4XX_M V2.0. El dibujo representa un conector Micro-USB y el montaje reportado usa USB-C. El cotejo del cableado SDIO es documental. La continuidad de la unidad conectada y las transferencias quedan para banco. [Esquema STM32F4XX_M](../../../hardware/referencias/ZenithV3/original-schematic-STM32F407VGT6_STM32F4XX_M.pdf)

| Contacto U5 | Señal | MCU | Uso |
| --- | --- | --- | --- |
| 1 | DAT2 | PC10 AF12 | Pull-up, reservado para bus de cuatro bits |
| 2 | CD/DAT3 | PC11 AF12 | Pull-up para entrar en modo SD nativo |
| 3 | CMD | PD2 AF12 | Comando y respuesta, pull-up |
| 4 | VCC | 3V3 | Alimentación del zócalo |
| 5 | CLK | PC12 AF12 | Reloj SDIO |
| 6 | GND | GND | Retorno |
| 7 | DAT0 | PC8 AF12 | Datos y estado ocupado, pull-up |
| 8 | DAT1 | PC9 AF12 | Pull-up, reservado para bus de cuatro bits |
| 9 | NC | — | Sin detección dedicada en el esquema |

El transporte usa SD nativo de un bit con DMA2 Stream 3, canal 4. Comparte PLLQ a 48 MHz con USB, arranca a 387 kHz y transfiere a 8 MHz nominales con el divisor activo. El control de flujo del reloj SDIO queda desactivado de acuerdo con la errata de ST. [RM0090, capítulo SDIO](https://www.st.com/resource/en/reference_manual/dm00031020-stm32f405-415-stm32f407-417-stm32f427-437-and-stm32f429-439-advanced-arm-based-32-bit-mcus-stmicroelectronics.pdf) · [ES0182, sección SDIO](https://www.st.com/resource/en/errata_sheet/dm00037591.pdf)

## Sesiones y pérdidas

- Una sesión de arranque crea un archivo en la raíz, a partir de `LOG00001.CSV`. La búsqueda salta los nombres existentes y FatFs exige creación exclusiva. Usa una tarjeta con FAT32 existente. FatFs también admite FAT12 y FAT16 con esta configuración. La fecha de directorio es fija por falta de un reloj de calendario configurado.
- Durante la espera de una tarjeta legible se vuelve a intentar el montaje cada 2 s después de un intento fallido. Los primeros registros quedan en RAM hasta alcanzar el límite. Ante un fallo al crear el archivo o una vez abierta la sesión, el registro queda en estado de fallo hasta reiniciar. BMP388, alturas y CDC siguen atendidos durante las esperas de SD.
- La cola conserva hasta 512 registros pendientes. Las muestras pueden ocupar hasta 496 posiciones, con 16 reservadas para eventos del cero. A 196 Hz son unos 2,5 s de muestras en la cola. El búfer de escritura agrega 2 KiB. Si se llena la cola, se descartan registros nuevos y se incrementa el contador del tipo correspondiente. Se intenta sincronizar aproximadamente cada segundo.
- Al fallar una escritura, `g_sd_logger_unconfirmed_rows` cuenta las filas aceptadas pendientes de confirmación, incluidas las filas que FatFs recibió desde el último `f_sync` exitoso. Las filas nuevas rechazadas después del fallo incrementan los contadores de pérdida. Un corte puede afectar registros recientes, el último sector y metadatos FAT. La sincronización periódica reduce la exposición, sin garantía de integridad frente a cortes.

El código de FatFs es R0.16 con los parches oficiales 1 y 2. Se incluyen su licencia, las fuentes usadas y una configuración sin exFAT, nombres largos ni funciones de formateo. El SHA-256 del archivo original descargado es `99f7dc1f7e095356e4a9e3dbe29959090d8b948afe2bbc5441e52fdf4b85449e`. [Archivo oficial](https://elm-chan.org/fsw/ff/archives.html) · [Parches oficiales](https://elm-chan.org/fsw/ff/patches.html)

## CSV v1 y v2 para SIL SixPack

CSV ASCII sin BOM, separado por comas, con punto decimal, líneas CRLF y encabezado único. v1 tiene 13 campos y v2 tiene 17. Cada archivo contiene la versión con la que se generó. Un campo vacío representa un dato sin valor para ese tipo de registro. [Ejemplo v1](sixpack_log_v1.csv) · [Ejemplo v2](sixpack_log_v2.csv)

| Campo | Significado |
| --- | --- |
| `format_version` | Entero `1` o `2` en cada fila |
| `record` | `sample`, `reference_set`, `reference_clear` o `status` |
| `time_us` | Microsegundos nominales desde el inicio de TIM5, como entero de 64 bits. En `sample` es la marca de DRDY. En `reference_set` es la marca de la muestra que completa la captura. En `reference_clear` es el instante en que se aplica ZERO. En `status` es el momento de tomar los contadores. |
| `sequence` | Contador de 32 bits desde 1 por intento de adquisición atendido, antes de encolar. En `reference_set` identifica la muestra que completó la captura. |
| `pressure_pa`, `temperature_c` | Medidas compensadas, en Pa y °C, con tres decimales. Se guardan en `sample` cuando el resultado aporta dos valores finitos. |
| `valid` | `1` para muestra con medidas válidas y tiempo conocido. `0` para lectura inválida o tiempo incierto. |
| `reference_pa` | Presión media de referencia, en Pa, cuando el cero se fija o se vuelve a fijar. |
| `bmp_flags`, `bmp_result` | Máscara decimal y resultado de la adquisición. Sus definiciones están en [application.h](../Core/Inc/application.h) y [bmp388.h](../Core/Inc/bmp388.h). |
| `sd_samples_dropped`, `sd_events_dropped` | Totales acumulados de filas de muestra y de eventos del cero rechazadas por el registrador. Solo en `status`. |
| `bmp_events_overrun` | Total acumulado de notificaciones DRDY que la adquisición observó acumuladas y no atendió por separado. Solo en `status`. |
| `relative_altitude_m`, `estimated_altitude_m` | En v2, altura relativa y altitud barométrica estimada filtradas, en m. Se guardan desde el mismo cálculo que usa el CDC, tras aplicar la muestra de esa secuencia. |
| `relative_valid`, `estimated_valid` | En v2 y solo en filas `sample`, `1` indica una altura válida y `0` indica una altura ausente. La altitud estimada puede ser válida antes del primer cero relativo o durante una recaptura. |

Para reproducir la captura en SixPack, usa `sample.valid=1` para los datos de medida, aplica `reference_set` desde la secuencia indicada y considera el cero pendiente tras `reference_clear`. Las filas `status` son diagnósticos fuera de secuencia. Un `status` puede quedar antes de muestras pendientes con tiempo anterior, y un DRDY que ya esperaba al aplicar ZERO puede quedar tras `reference_clear` con tiempo anterior. Dentro de las filas de muestra se conserva el orden de secuencia. Los huecos de secuencia muestran filas de muestra rechazadas por la cola en el archivo completo. Las conversiones que no produjeron un intento de lectura solo se reflejan si las detectan los contadores de adquisición.

Los ejemplos son extractos sintéticos. Para reproducir v2 en SIL SixPack, lee ambas columnas en metros y aplica sus marcas de validez por separado. La estimada es barométrica bajo atmósfera estándar. Las columnas de presión, temperatura y referencia se conservan para el análisis y para reproducir sesiones v1. La integración del acelerómetro, giroscopio, GPS, magnetómetro y airspeed queda para una etapa posterior.

## Descargar por USB-C

Desde la raíz `stm32f407`, con Python y pyserial, cierra el monitor si tiene abierto el puerto COM. La herramienta detecta una sola placa Zenith de forma automática. También admite indicar `--port COM11`.

```powershell
python -B tools/download_sd.py --finish --out-dir build/descargas
python -B tools/download_sd.py --file LOG00001.CSV --out-dir build/descargas
```

`--finish` finaliza la sesión actual, vacía la cola y sincroniza y cierra el CSV antes de descargarlo. El BMP388 y ambas alturas CDC siguen funcionando. El siguiente arranque crea otra sesión. `--file` lee una sesión cerrada v1 o v2 mientras el registrador puede seguir escribiendo en su archivo actual. Sin opciones de selección, el cliente descarga la sesión actual si ya está cerrada. Los nombres de salida existentes se conservan y una transferencia incompleta queda como `.part`.

El puerto intercala telemetría JSON `v:1` con mensajes de descarga `sd:1`. El cliente comprueba orden, cantidad de bytes y CRC32 del archivo, e informa cuántas tramas de alturas recibió durante la descarga. El protocolo acepta `SD FINISH`, `SD GET`, `SD GET LOG00001.CSV` y `SD CANCEL` como líneas ASCII. La exportación usa un bloque de 192 bytes, apertura de archivo en lectura y espacio reservado a la telemetría en el búfer CDC.

## Compilación

El siguiente bloque compila ambas configuraciones desde la raíz `stm32f407` en PowerShell con los bundles instalados.

```powershell
$b = Join-Path $env:LOCALAPPDATA 'stm32cube\bundles'
$cmake = Join-Path $b 'cmake\4.4.0+st.1\bin\cmake.exe'
$ninja = Join-Path $b 'ninja\1.13.2+st.1\bin\ninja.exe'
$env:Path = (Join-Path $b 'gnu-tools-for-stm32\14.3.1+st.2\bin') + ';' + $env:Path
foreach ($config in 'Debug', 'Release') {
    & $cmake --preset $config "-DCMAKE_MAKE_PROGRAM=$ninja"
    if ($LASTEXITCODE -ne 0) { throw "Falló la configuración de $config" }
    & $cmake --build --preset $config
    if ($LASTEXITCODE -ne 0) { throw "Falló la compilación de $config" }
}
```

Los productos están en `build/Debug` y `build/Release`. Para la regresión de software, ejecuta `python tests/run_bmp388_checks.py` con Unicorn instalado localmente. La prueba del registrador usa el código C y FatFs sobre una imagen FAT simulada en RAM.

## Prueba en banco

Realizar estas pruebas después de autorizar la carga y respaldar la Flash actual. En el montaje probado, USB-C alimenta la placa y el ST-Link V2 conecta SWDIO, SWCLK y GND, con sus salidas de alimentación desconectadas. Usar una microSD de prueba ya preparada con FAT32 y espacio libre.

1. **Arranque autónomo.** Con la placa apagada, insertar la tarjeta, desconectar el ST-Link y alimentar por USB con una fuente sin host de datos. Mantener la placa quieta al menos 20 s, cortar la energía y leer la tarjeta en la PC. Verificar que el nuevo CSV contiene muestras desde el arranque, con Pa, °C y tiempos crecientes entre muestras. Buscar `reference_set` cerca de los 13 s de datos válidos continuos. Comparar la cadencia con la línea base de unos 196 Hz.
2. **Sesiones y CDC.** Conservar la primera captura. Arrancar otra vez con la misma tarjeta, conectar el monitor USB y comprobar ambas alturas y el flujo CDC nominal de 20 Hz. Con la placa quieta, enviar ZERO y esperar al menos 5 s. Apagar y comprobar en la PC que el archivo nuevo contiene `reference_clear` y después `reference_set` con la presión de la recaptura. Comparar el hash del primer archivo con el del paso anterior.
3. **Tarjeta ausente.** Arrancar sin tarjeta y esperar al menos 5 s. Confirmar adquisición, alturas y CDC. En Watch, comprobar `g_sd_logger_state=0`, `g_sd_logger_session_number=0` y crecimiento de `g_sd_logger_sample_drops` al saturarse la cola. Retomar la ejecución si se hizo una pausa SWD. Apagar, insertar la tarjeta y repetir un arranque para verificar que vuelve a registrar.
4. **Retrasos y reloj.** En una captura larga, comparar `g_sd_logger_queue_high_water`, ambos contadores de pérdidas y `g_bmp388_event_overrun_count`. Contrastar los huecos del CSV con `status` y con la cadencia por CDC. Para comprobar el rollover físicamente, ejecutar más de 72 min sin pausas SWD y revisar la secuencia y el tiempo alrededor de `4294967296` µs. TIM5 se congela al detener el núcleo.
5. **Corte de energía.** Usar una tarjeta de prueba con copias de sus archivos y desconectar SWD. Con otro archivo en curso, cortar únicamente su alimentación en un momento distinto entre repeticiones. Leer la tarjeta con la placa apagada y conservar una copia del CSV tal como quedó. Anotar el último tiempo y secuencia recuperables, el estado de la cabecera, cualquier fila incompleta y el estado del volumen. Si se puede leer el volumen, encender de nuevo y comprobar que se crea otro archivo y que los CSV anteriores siguen íntegros mediante sus hashes.

En Watch, `g_sd_logger_state` vale `0` durante la espera, `1` al elegir archivo, `2` al registrar, `3` tras un fallo, `4` durante la finalización y `5` con la sesión cerrada. Para diagnosticar el estado de la tarjeta, consulta `g_sd_logger_fs_result`, `g_sd_disk_error`, `g_sd_disk_last_command`, `g_sd_disk_host_status` y `g_sd_disk_card_response`. Los contadores `g_sd_logger_rows_written` y `g_sd_logger_rows_synced` distinguen la entrega a FatFs de la última sincronización exitosa.
