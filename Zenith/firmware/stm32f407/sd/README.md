# Registrador autónomo en microSD

El registrador reutiliza las lecturas del BMP388 por SPI1, del BMI160 por I²C1, del GPS BZ-251 por USART2 y del QMC5883 por I²C de software. Un CSV v6 por sesión guarda una instantánea de las últimas muestras. El registro arranca de forma autónoma con la placa alimentada.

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
- Durante la espera de una tarjeta legible se vuelve a intentar el montaje cada 2 s después de un intento fallido. Los primeros registros quedan en RAM hasta alcanzar el límite. Ante un fallo al crear el archivo o una vez abierta la sesión, el registro queda en estado de fallo hasta reiniciar. La adquisición de los tres sensores y el CDC siguen atendidos durante las esperas de SD.
- Desde v4, la cola conserva hasta 512 filas combinadas, unos 2,56 s a la cadencia nominal de 200 filas/s. El búfer de escritura agrega 4 KiB. Si se llena la cola, se descartan filas nuevas y aumenta `sd_rows_dropped`. Si el muestreo del bucle llega tarde y salta intervalos de 5 ms, aumenta `schedule_rows_missed`. Se intenta sincronizar aproximadamente cada segundo.
- Al fallar una escritura, `g_sd_logger_unconfirmed_rows` cuenta las filas aceptadas pendientes de confirmación, incluidas las filas que FatFs recibió desde el último `f_sync` exitoso. Las filas nuevas rechazadas después del fallo incrementan los contadores de pérdida. Un corte puede afectar registros recientes, el último sector y metadatos FAT. La sincronización periódica reduce la exposición, sin garantía de integridad frente a cortes.

El código de FatFs es R0.16 con los parches oficiales 1 y 2. Se incluyen su licencia, las fuentes usadas y una configuración sin exFAT, nombres largos ni funciones de formateo. El SHA-256 del archivo original descargado es `99f7dc1f7e095356e4a9e3dbe29959090d8b948afe2bbc5441e52fdf4b85449e`. [Archivo oficial](https://elm-chan.org/fsw/ff/archives.html) · [Parches oficiales](https://elm-chan.org/fsw/ff/patches.html)

## CSV v6 para SIL SixPack

Cada fila usa `format_version=6`, conserva el orden de las 41 columnas de v5 y añade 10 campos al final.

| Columnas | Uso |
| --- | --- |
| `imu_time_ms`, `mag_time_ms` | Marcas de adquisición del BMI160 y QMC5883 en TIM2, en ms módulo 2³². Coinciden con `ms` en las tramas USB. |
| `mag_sequence`, `mag_age_ms`, `mag_valid` | Secuencia de la muestra, edad al capturar la fila en ms y validez. Una muestra vigente tiene edad de 0 a 249 ms. La edad es `-1` cuando `mag_valid=0`. |
| `mag_model`, `mag_error` | Modelo QMC5883 y código de estado de adquisición. Usan la misma codificación que `model` y `err` por USB. |
| `mag_bx_lsb`, `mag_by_lsb`, `mag_bz_lsb` | Tres ejes nativos en LSB, enteros de 16 bits con signo. Quedan vacíos cuando `mag_valid=0`. |

El SIL usa `time_us` para reproducir la sesión y las marcas de TIM2 para alinear la fusión. Las filas que reutilizan una muestra magnética conservan su secuencia y su tiempo de adquisición.

## CSV v5 para SIL SixPack

CSV ASCII con separación por comas, punto decimal y líneas CRLF. v5 conserva las primeras 29 columnas de v4 y añade 12 del GPS. Cada fila toma una instantánea en una rejilla nominal de 5 ms. Si un sensor todavía no ha entregado otra lectura, se conserva su secuencia y aumenta su edad mientras siga vigente. Si se publican varias entre filas, se toma la más reciente. [Ejemplo sintético v5](sixpack_log_v5.csv) · [Ejemplo sintético v4](sixpack_log_v4.csv)

| Columnas | Uso |
| --- | --- |
| `format_version`, `time_us`, `sequence` | Versión `5`, instante real de la fila en el TIM5 extendido a 64 bits y secuencia de la rejilla. Un salto de secuencia puede corresponder a un intervalo omitido o a una fila descartada. |
| `bmp_sequence`, `bmp_age_us`, `bmp_valid`, `pressure_pa`, `temperature_c` | Secuencia de adquisición, edad en µs, validez, presión en Pa y temperatura en °C. La marca de DRDY se reconstruye con `time_us - bmp_age_us`. |
| `relative_altitude_m`, `estimated_altitude_m`, `relative_valid`, `estimated_valid` | Ambas alturas filtradas en m con validez independiente. La estimada usa atmósfera estándar. |
| `reference_revision`, `reference_time_us`, `reference_pa` | La revisión aumenta al aplicar ZERO o fijar la referencia. La marca exacta del último cambio aparece en la primera fila encolada que lo refleja. La presión de referencia queda vacía mientras está pendiente. |
| `imu_sequence`, `imu_age_us`, `imu_valid`, `imu_saturated_axes` | Secuencia de adquisición independiente, edad en µs, validez y máscara de saturación. Bits 0–2 para acelerómetro X/Y/Z y 3–5 para giróscopo X/Y/Z. El tiempo del comienzo de la ráfaga I²C es `time_us - imu_age_us`. |
| `imu_ax_mm_s2`, `imu_ay_mm_s2`, `imu_az_mm_s2`, `imu_gx_mdeg_s`, `imu_gy_mdeg_s`, `imu_gz_mdeg_s` | Seis ejes nativos. Dividir por 1 000 para obtener m/s² y °/s. El montaje de banco usa Y+ hacia proa y Z+ hacia arriba. |
| `sd_rows_dropped`, `schedule_rows_missed`, `bmp_events_overrun`, `bmi_errors` | Contadores acumulados de descarte de filas, intervalos de registro omitidos, DRDY acumulados del BMP388 y errores de adquisición BMI160. |
| `gps_sequence`, `gps_age_ms`, `gps_protocol` | Secuencia de publicación del receptor decodificado, edad en ms según TIM2 y protocolo. `0` indica ausencia de publicación vigente, `1` NMEA y `2` UBX. |
| `gps_valid` | Máscara decimal igual a la de USB. Bits 0 posición, 1 altitud, 2 velocidad, 3 curso, 4 satélites, 5 HDOP y 6 UTC. Cada magnitud queda vacía si su bit es cero. Una publicación reciente sin fix de posición todavía puede aportar satélites u hora. |
| `gps_lat_e7`, `gps_lon_e7` | Latitud y longitud con signo. Dividir entre 10 000 000 para obtener grados decimales. |
| `gps_alt_msl_mm`, `gps_speed_mm_s`, `gps_cog_e5` | Altitud GNSS sobre el nivel medio del mar en mm, velocidad sobre el suelo en mm/s y curso sobre el suelo respecto al norte verdadero en grados multiplicados por 100 000. |
| `gps_sv`, `gps_hdop_centi`, `gps_utc_ms` | Satélites usados, HDOP multiplicado por 100 cuando el receptor lo aporta y hora GNSS en ms desde medianoche UTC. |

Para el BMP388 y el BMI160, la edad `-1` indica ausencia de lectura reciente o una edad de al menos 100 ms. Las mediciones ausentes y las alturas inválidas quedan vacías. Una lectura BMP388 con valores compensados y tiempo incierto puede conservar presión y temperatura con `bmp_valid=0`. Para el horizonte de SIL SixPack, usa los ejes válidos del IMU y su tiempo de adquisición. La secuencia del sensor permite evitar aplicar dos veces una misma lectura.

El GPS se registra aunque el monitor esté cerrado. Su edad se cuenta desde que el firmware decodificó el mensaje, con el retardo de UART y del bucle. Al llegar a 2 500 ms o si aún no hay un mensaje, `gps_age_ms=-1`, `gps_protocol=0`, `gps_valid=0` y las magnitudes quedan vacías. Las filas pueden reutilizar la misma publicación GPS. NMEA puede publicar GGA y RMC para la misma hora UTC, de modo que el contador de secuencias distingue publicaciones y la hora UTC permite agrupar las de una misma solución. El curso representa la trayectoria sobre el suelo. El rumbo de proa requiere una fuente independiente. [Monitor GPS](../../../tools/gps_monitor/README.md)

El BMI160 se configura a 200 Hz en ambos grupos de ejes. El sondeo comprueba dato nuevo cada 2 ms nominales y lee los seis ejes en la misma llamada. Se conserva I²C1 a 80 kHz. La tasa de lecturas únicas y la continuidad del registro v4 quedan pendientes de medir en banco. [Ficha técnica BMI160](https://www.bosch-sensortec.com/media/boschsensortec/downloads/datasheets/bst-bmi160-ds000.pdf)

## CSV históricos v1 a v3

CSV ASCII sin BOM, separado por comas, con punto decimal, líneas CRLF y encabezado único. v3 conserva las 17 columnas de v2 y añade 10 al final. v1 tiene 13 columnas. Cada archivo contiene la versión con la que se generó. Los campos que no aplican al tipo de fila quedan vacíos. [Ejemplo v1](sixpack_log_v1.csv) · [Ejemplo v2](sixpack_log_v2.csv) · [Ejemplo v3](sixpack_log_v3.csv)

| Campo | Significado |
| --- | --- |
| `format_version` | Entero `1`, `2` o `3` en cada fila. |
| `record` | `sample` para BMP388, `imu` para BMI160 desde v3, `reference_set`, `reference_clear` o `status`. |
| `time_us` | Microsegundos nominales desde el inicio de TIM5, extendidos a 64 bits. En `sample` es la marca de DRDY. En `imu` es la marca tomada justo antes de sondear la lectura I²C de los seis ejes. En `reference_set` es la marca de la muestra BMP388 que completa la captura. En `reference_clear` es el instante de aplicación de ZERO. En `status` es el momento de tomar los contadores. |
| `sequence` | Para BMP388, contador de 32 bits por intento de adquisición atendido. Para BMI160, contador independiente de nuevas lecturas publicadas. Ambos parten de 1. En `reference_set` identifica la muestra BMP388 que completó la captura. |
| `pressure_pa`, `temperature_c` | Medidas compensadas, en Pa y °C, con tres decimales. Se guardan en `sample` cuando el resultado aporta dos valores finitos. |
| `valid` | En `sample`, vale `1` con medidas válidas y tiempo conocido, o `0` con lectura inválida o tiempo incierto. En `imu`, vale `1` por cada lectura nueva publicada. |
| `reference_pa` | Presión media de referencia, en Pa, cuando el cero se fija o se vuelve a fijar. |
| `bmp_flags`, `bmp_result` | Máscara decimal y resultado de la adquisición. Sus definiciones están en [application.h](../Core/Inc/application.h) y [bmp388.h](../Core/Inc/bmp388.h). |
| `sd_samples_dropped`, `sd_events_dropped` | Totales acumulados de filas BMP388 y eventos del cero rechazados por el registrador. Solo en `status`. |
| `bmp_events_overrun` | Total acumulado de notificaciones DRDY que la adquisición observó acumuladas y no atendió por separado. Solo en `status`. |
| `relative_altitude_m`, `estimated_altitude_m` | Desde v2, altura relativa y altitud barométrica estimada filtradas, en m. Se guardan desde el mismo cálculo que usa el CDC, tras aplicar la muestra de esa secuencia. |
| `relative_valid`, `estimated_valid` | Desde v2 y solo en filas `sample`, `1` indica una altura válida y `0` indica una altura ausente. La altitud estimada puede ser válida antes del primer cero relativo o durante una recaptura. |
| `imu_ax_mm_s2`, `imu_ay_mm_s2`, `imu_az_mm_s2` | Aceleración del BMI160 en mm/s² en los ejes nativos. Dividir entre 1 000 para obtener m/s². |
| `imu_gx_mdeg_s`, `imu_gy_mdeg_s`, `imu_gz_mdeg_s` | Velocidad angular del BMI160 en milésimas de °/s en los ejes nativos. Dividir entre 1 000 para obtener °/s. |
| `imu_saturated_axes` | Máscara decimal de saturación. Bits 0 a 2 para acelerómetro X/Y/Z y bits 3 a 5 para giróscopo X/Y/Z. |
| `sd_imu_samples_dropped`, `bmi_errors`, `bmi_last_error` | Solo en `status`. Total de filas BMI160 rechazadas por el registrador, total de errores de adquisición del BMI160 y último código de error, según [bmi160.h](../Core/Inc/bmi160.h). |

Para reproducir la captura en SixPack, usa `sample.valid=1` para los datos de presión y temperatura, y lee cada altura según su marca de validez. Los ejes `imu` usan el montaje del sensor, con Y+ hacia la proa y Z+ hacia arriba en la configuración física probada. Relaciona los sensores mediante `time_us`, ya que sus tasas de lectura son distintas. Dentro de cada sensor se conserva el orden de secuencia. Un hueco de secuencia en una captura completa identifica una fila rechazada por el registrador. Las conversiones sin lectura quedan fuera de esa secuencia. Los errores del BMI160 aparecen en `status` y sus ejes se guardan solo al publicar una lectura nueva.

Las filas `status` pueden preceder en el archivo a muestras pendientes con tiempo anterior. Los ejemplos son extractos sintéticos. La altitud estimada usa la atmósfera estándar. La importación del CSV en SIL SixPack está pendiente.

## Descargar por USB-C

Desde la raíz `stm32f407`, con Python y pyserial, cierra el monitor si tiene abierto el puerto COM. La herramienta detecta una sola placa Zenith de forma automática. También admite indicar `--port COM11`.

```powershell
python -B tools/download_sd.py --finish --out-dir build/descargas
python -B tools/download_sd.py --file LOG00001.CSV --out-dir build/descargas
```

`--finish` finaliza la sesión actual, vacía la cola y sincroniza y cierra el CSV antes de descargarlo. La adquisición y la telemetría USB CDC siguen funcionando. El siguiente arranque crea otra sesión. `--file` lee una sesión cerrada de v1 a v6 mientras el registrador puede seguir escribiendo en su archivo actual. Sin opciones de selección, el cliente descarga la sesión actual si ya está cerrada. Los nombres de salida existentes se conservan y una transferencia incompleta queda como `.part`.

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

1. **Arranque autónomo.** Con la placa apagada, insertar la tarjeta, desconectar el ST-Link y alimentar por USB con una fuente sin host de datos. Mantener la placa quieta al menos 20 s y dejar que el GPS adquiera posición con vista al cielo. Conectar al host y finalizar la sesión para descargarla. Verificar 41 columnas y que el bit 0 de `gps_valid` pase a 1 al aparecer la posición. Comprobar que las filas conservan las otras lecturas incluso cuando falta GPS. Buscar el primer cambio de `reference_revision` cerca de los 13 s de adquisición BMP388 limpia. Medir por separado la cadencia de filas y de publicaciones únicas por sensor usando las secuencias y edades.
2. **Sesiones y CDC.** Conservar la primera captura. Arrancar otra vez con la misma tarjeta, conectar el monitor USB y comprobar ambas alturas y el flujo CDC nominal de 20 Hz. Con la placa quieta, enviar ZERO y esperar al menos 5 s. Verificar dos cambios de revisión en el CSV nuevo. La presión de referencia queda vacía al aplicar ZERO y reaparece al terminar la recaptura. Comparar el hash del primer archivo con el del paso anterior.
3. **Tarjeta ausente.** Arrancar sin tarjeta y esperar al menos 5 s. Confirmar adquisición, alturas y CDC. En Watch, comprobar `g_sd_logger_state=0`, `g_sd_logger_session_number=0` y crecimiento de `g_sd_logger_row_drops` al saturarse la cola. Apagar, insertar la tarjeta y repetir un arranque para verificar que vuelve a registrar.
4. **Retrasos y reloj.** En una captura larga, comparar `g_sd_logger_queue_high_water`, los contadores de filas programadas y descartadas y `g_bmp388_event_overrun_count`. Contrastar huecos de secuencia con los contadores de la fila y con la cadencia por CDC. Para comprobar el rollover físicamente, ejecutar más de 72 min sin pausas SWD y revisar `time_us` alrededor de `4294967296` µs. TIM5 se congela al detener el núcleo.
5. **Corte de energía.** Usar una tarjeta de prueba con copias de sus archivos y desconectar SWD. Con otro archivo en curso, cortar únicamente su alimentación en un momento distinto entre repeticiones. Leer la tarjeta con la placa apagada y conservar una copia del CSV tal como quedó. Anotar el último tiempo y secuencia recuperables, el estado de la cabecera, cualquier fila incompleta y el estado del volumen. Si se puede leer el volumen, encender de nuevo y comprobar que se crea otro archivo y que los CSV anteriores siguen íntegros mediante sus hashes.

En Watch, `g_sd_logger_state` vale `0` durante la espera, `1` al elegir archivo, `2` al registrar, `3` tras un fallo, `4` durante la finalización y `5` con la sesión cerrada. Para diagnosticar el estado de la tarjeta, consulta `g_sd_logger_fs_result`, `g_sd_disk_error`, `g_sd_disk_last_command`, `g_sd_disk_host_status` y `g_sd_disk_card_response`. Los contadores `g_sd_logger_rows_written` y `g_sd_logger_rows_synced` distinguen la entrega a FatFs de la última sincronización exitosa.
