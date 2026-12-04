# Monitor USB del BMI160

Abre `Iniciar_monitor.cmd` en Windows o ejecuta:

```powershell
python -B monitor.py --auto-connect
```

Requiere Python 3.10+, Tkinter y pyserial 3.5. Usa el mismo USB CDC que el
[monitor de altitud](../altitude_monitor/README.md). Cierra cualquier otro
monitor o herramienta que tenga abierto el COM. La conexión automática exige
un único puerto con VID/PID `CAFE:4001`. Usa `--demo` para ver datos simulados.

El monitor dibuja X, Y y Z de aceleración en m/s² y velocidad angular en °/s.
Las cifras conservan los ejes físicos del sensor. La aceleración en reposo
incluye la contribución de la gravedad. El asterisco marca un eje saturado.
Las lecturas caducadas o inválidas aparecen como guiones.

## Actitud del avión

El avión 3D gira en alabeo, cabeceo y guiñada. El alabeo positivo baja el ala
derecha, el cabeceo positivo sube la proa y la guiñada positiva gira hacia la
derecha. La guiñada se integra desde una referencia local y deriva con el
sesgo del giroscopio. La cámara está centrada detrás de la cola.

Con el avión nivelado y quieto durante aproximadamente un segundo, pulsa
**Nivelar horizonte** para tomar esa posición como 0° de alabeo y cabeceo.
El nivelado promedia la gravedad de las muestras quietas y compensa el sesgo
del giroscopio que afecta la inclinación. El ajuste dura mientras el monitor
permanece abierto. Para **Cero de guiñada**, mantén el avión inmóvil dos
segundos. El botón toma la orientación actual como 0° y compensa el promedio
de la velocidad angular alrededor de la vertical con esas muestras. La
compensación puede requerir repetirse si cambia el sesgo del giroscopio.
Un corte que obliga al estimador a reiniciarse toma una nueva referencia
relativa de guiñada y conserva el sesgo estimado durante la sesión.

El montaje predeterminado usa **Y+ del BMI160 hacia la proa y Z+ hacia arriba**.
Este giro intercambia los ejes que alimentaban el alabeo y el cabeceo. Si la
proa apunta al otro extremo del eje Y, abre el monitor así:

```powershell
python -B monitor.py --auto-connect --nose-axis=-y --up-axis=+z
```

Los seis valores y sus gráficas conservan los ejes nativos del sensor. Solo
la vista de actitud aplica la orientación del montaje. El estimador propaga
la vertical con el giroscopio y usa el acelerómetro para corregirla cuando su
lectura es compatible con la gravedad. Con aceleración o vibración, la actitud
puede desviarse. Si se suspende la corrección durante 2 s, la vista espera
una nueva referencia. Los saltos de tiempo mayores de 250 ms y la saturación
del giro descartan la estimación anterior. Son umbrales para esta vista de
banco. [Convención de ejes de NASA](https://rotorcraft.arc.nasa.gov/Publications/files/NASA%20TP-2009-215402-app3.pdf#page=71)

`attitude.py` contiene el estimador reutilizable para alimentar posteriormente
el horizonte artificial de SixPack. Recibe la marca de tiempo de la placa,
los tres ejes en m/s² y los tres ejes en °/s. Devuelve `roll_deg`, `pitch_deg`,
`yaw_deg` relativo, `time_ms` y `gyro_only` mientras hay actitud vigente. La estimación usa las
tramas USB disponibles a 20 Hz nominales.

## Firmware y depuración

| Pad del BMI160 | DevEBox |
|---|---|
| `SCL` | `PB8` |
| `SDA` | `PB9` |
| `GND` | `GND` |
| Entrada de 3,3 V | `3V3` |

I²C1 usa 80 kHz nominales, por la errata de START repetido de ST en modo
estándar. Usa pull-ups externos a 3,3 V y verifica la entrada de alimentación
de tu revisión del módulo. Para el CSV v4, el sensor se configura a 200 Hz con
rangos ±4 g y ±500 °/s. El firmware consulta ambos bits de dato nuevo cada
2 ms nominales y lee los seis ejes en el mismo sondeo cuando están listos.
La adquisición se atiende también durante las esperas cooperativas de SD.
La cadencia real de esta configuración queda pendiente de medir en banco.
El muestreo usa los registros de salida sin FIFO.

En el Watch de VS Code agrega `g_bmi160_status` y `g_bmi160_sample`.
En operación normal, `chip_id` es `0xD1`, `address` es `0x68` o `0x69`,
`state` es `2` y `sequence` avanza. Los vectores del Watch están en mm/s²
y milésimas de °/s. En banco, mantén la placa quieta y después inclínala y
gírala para comprobar que responden los ejes. La prueba de reposo y movimiento
comprueba funcionalidad y deja la calibración para un ensayo separado.

## Tramas BMI160 v1

Al abrir el puerto, el monitor envía `IMU ON\n`. Las líneas JSON con
`"imu":1` salen a un máximo de 20 Hz nominales por el mismo CDC. El cierre
del puerto o `IMU OFF\n` desactiva el envío. El decodificador ignora las
tramas de altura y de descarga de SD.

| Campo | Interpretación |
|---|---|
| `seq` | Secuencia de muestras nuevas desde el arranque |
| `ms` | Tiempo nominal de la STM32 en ms, al inicio de la lectura I²C de los datos |
| `age_ms` | Edad de una muestra vigente al construir la trama |
| `ok` | 1 para dato vigente y 0 para dato inválido, ausente o con al menos 100 ms de edad |
| `sat` | Máscara de saturación. Bits 0–2 para aceleración X/Y/Z y 3–5 para giro X/Y/Z |
| `a_mm_s2` | Aceleración X/Y/Z en mm/s², o `null` si `ok=0` |
| `g_mdps` | Giro X/Y/Z en milésimas de °/s, o `null` si `ok=0` |
| `addr`, `id`, `state`, `err` | Identificación y diagnóstico del sensor |
| `errors`, `drops` | Errores acumulados del BMI160 y tramas de IMU omitidas por USB |

```powershell
python -B -m unittest -v
```
