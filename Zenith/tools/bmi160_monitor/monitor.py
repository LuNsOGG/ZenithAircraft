"""Live six-axis USB CDC monitor for the ZenithAircraft BMI160."""

import argparse
from collections import deque
import math
import time
import tkinter as tk
from tkinter import ttk

import serial
from serial.tools import list_ports

from aircraft_view import AircraftView
from attitude import AXES, GRAVITY, AttitudeEstimator, Mounting
from telemetry import Decoder, Frame


BG = "#101722"
CARD = "#1a2433"
GRID = "#303e50"
TEXT = "#edf3fa"
MUTED = "#a9b7c8"
AXIS_COLORS = ("#49dbc9", "#90b9ff", "#ffcb73")
FRESH_SECONDS = 0.5
HISTORY_SECONDS = 30
ZENITH_USB = (0xCAFE, 0x4001)

FAULTS = (
    "Sin error",
    "Sin respuesta en I²C",
    "Identificación inesperada",
    "Tiempo de espera de I²C",
    "Error de bus I²C",
    "La configuración no se confirmó",
    "Sin muestra nueva de ambos sensores",
)


class Bmi160Monitor:
    def __init__(self, root, auto_connect=False, demo=False, mounting=Mounting()):
        self.root = root
        self.demo = demo
        self.auto_connect = auto_connect and not demo
        self.connection = None
        self.decoder = Decoder()
        self.estimator = AttitudeEstimator(mounting)
        self.sample = None
        self.last_rx = 0.0
        self.last_scan = 0.0
        self.origin = time.monotonic()
        self.history = deque(maxlen=720)
        self.notice = ""
        self.attitude_notice = ""
        self.attitude_notice_until = 0.0

        root.title("ZenithAircraft | BMI160" + (" | DEMOSTRACIÓN" if demo else ""))
        root.geometry("1120x730")
        root.minsize(960, 635)
        root.configure(bg=BG)
        root.protocol("WM_DELETE_WINDOW", self.close)
        style = ttk.Style(root)
        style.theme_use("clam")
        style.configure("Imu.TCombobox", fieldbackground=CARD, background=CARD, foreground=TEXT)
        style.map("Imu.TCombobox", fieldbackground=[("readonly", CARD)],
                  selectbackground=[("readonly", CARD)], selectforeground=[("readonly", TEXT)])

        top = tk.Frame(root, bg=BG)
        top.pack(fill="x", padx=26, pady=(18, 12))
        tk.Label(top, text="BMI160 en tiempo real", fg=TEXT, bg=BG,
                 font=("Segoe UI", 26, "bold")).pack(anchor="w")
        self.status = tk.Label(top, fg=MUTED, bg=BG, font=("Segoe UI", 11), anchor="w")
        self.status.pack(fill="x", pady=(4, 0))

        controls = tk.Frame(root, bg=BG)
        controls.pack(fill="x", padx=26, pady=(0, 12))
        self.port = tk.StringVar()
        self.combo = ttk.Combobox(controls, textvariable=self.port, width=17,
                                  state="readonly", style="Imu.TCombobox")
        self.combo.pack(side="left", ipady=5)
        refresh_button = self.button(controls, "Actualizar puertos", self.scan)
        refresh_button.pack(side="left", padx=8)
        self.connect_button = self.button(controls, "Conectar", self.toggle_connection)
        self.connect_button.pack(side="left")
        if demo:
            for widget in (self.combo, refresh_button, self.connect_button):
                widget.configure(state="disabled")

        footer = tk.Frame(root, bg=CARD)
        footer.pack(side="bottom", fill="x", padx=26, pady=(0, 18))
        self.details = tk.Label(footer, bg=CARD, fg=TEXT, font=("Segoe UI", 11), anchor="w")
        self.details.pack(fill="x", padx=16, pady=(10, 3))
        self.counters = tk.Label(footer, bg=CARD, fg=MUTED, font=("Segoe UI", 10), anchor="w")
        self.counters.pack(fill="x", padx=16, pady=(0, 10))

        cards = tk.Frame(root, bg=BG)
        cards.pack(fill="both", expand=True, padx=26, pady=(0, 14))
        cards.columnconfigure(0, weight=2, minsize=306)
        cards.columnconfigure(1, weight=3)
        for row in (0, 1):
            cards.rowconfigure(row, weight=1, uniform="measurement_rows")
        self.aircraft, self.attitude_status, self.angle_values = self.attitude_card(cards, mounting)
        self.accel_labels, self.accel_plot = self.card(
            cards, 0, "Acelerómetro", "m/s²", "Rango ±4 g")
        self.gyro_labels, self.gyro_plot = self.card(
            cards, 1, "Giroscopio", "°/s", "Rango ±500 °/s")

        if not demo:
            self.scan()
        self.tick()

    @staticmethod
    def button(parent, text, command):
        return tk.Button(parent, text=text, command=command, bg=CARD, fg=TEXT,
                         activebackground="#293a50", activeforeground=TEXT, relief="flat",
                         padx=14, pady=7, font=("Segoe UI", 10), cursor="hand2")

    def attitude_card(self, parent, mounting):
        frame = tk.Frame(parent, bg=CARD)
        frame.grid(row=0, rowspan=2, column=0, sticky="nsew", padx=(0, 12))
        tk.Label(frame, text="Actitud del avión", fg=TEXT, bg=CARD,
                 font=("Segoe UI", 16, "bold")).pack(anchor="w", padx=16, pady=(12, 2))
        status = tk.Label(frame, text="Esperando el BMI160", fg=MUTED, bg=CARD, font=("Segoe UI", 10))
        status.pack(anchor="w", padx=16, pady=(0, 8))
        view = AircraftView(frame, bg=CARD, height=155, highlightthickness=0)
        view.pack(fill="both", expand=True, padx=12)
        angles = tk.Frame(frame, bg=CARD)
        angles.pack(fill="x", padx=10, pady=(10, 4))
        values = []
        for col, name in enumerate(("Alabeo", "Cabeceo", "Guiñada rel.")):
            angles.columnconfigure(col, weight=1, uniform="angles")
            tk.Label(angles, text=name, fg=AXIS_COLORS[col], bg=CARD,
                     font=("Segoe UI", 10, "bold")).grid(row=0, column=col)
            label = tk.Label(angles, text="—", fg=TEXT, bg=CARD, font=("Segoe UI", 19, "bold"))
            label.grid(row=1, column=col)
            values.append(label)
        controls = tk.Frame(frame, bg=CARD)
        controls.pack(fill="x", padx=8)
        self.level_button = self.button(controls, "Nivelar horizonte", self.level_horizon)
        self.level_button.pack(side="left")
        self.yaw_button = self.button(controls, "Cero de guiñada", self.zero_yaw)
        self.yaw_button.pack(side="left")
        tk.Label(frame, text=f"Montaje IMU · proa {mounting.nose.upper()} · arriba {mounting.up.upper()}",
                 fg=MUTED, bg=CARD, font=("Segoe UI", 9)).pack(anchor="w", padx=16, pady=(3, 11))
        return view, status, values

    def level_horizon(self):
        if time.monotonic() - self.last_rx <= FRESH_SECONDS and self.estimator.zero_horizon():
            self.attitude_notice = "Horizonte puesto a cero"
        else:
            self.attitude_notice = "Déjalo nivelado y quieto 1 s. Pulsa de nuevo."
        self.attitude_notice_until = time.monotonic() + 2.5

    def zero_yaw(self):
        if time.monotonic() - self.last_rx <= FRESH_SECONDS and self.estimator.zero_yaw():
            self.attitude_notice = "Guiñada a cero · sesgo compensado"
        else:
            self.attitude_notice = "Déjalo quieto 2 s. Pulsa de nuevo."
        self.attitude_notice_until = time.monotonic() + 2.5

    @staticmethod
    def card(parent, row, title, unit, sensor_range):
        frame = tk.Frame(parent, bg=CARD)
        frame.grid(row=row, column=1, sticky="nsew", pady=(0, 6) if row == 0 else (6, 0))
        header = tk.Frame(frame, bg=CARD)
        header.pack(fill="x", padx=14, pady=(8, 2))
        caption = tk.Frame(header, bg=CARD)
        caption.pack(side="left", padx=(0, 8))
        tk.Label(caption, text=f"{title} · {unit}", fg=TEXT, bg=CARD,
                 font=("Segoe UI", 14, "bold")).pack(anchor="w")
        tk.Label(caption, text=sensor_range, fg=MUTED, bg=CARD,
                 font=("Segoe UI", 9)).pack(anchor="w")
        axes = tk.Frame(header, bg=CARD)
        axes.pack(side="left", fill="x", expand=True)
        labels = []
        for index, (axis, color) in enumerate(zip("XYZ", AXIS_COLORS)):
            axes.columnconfigure(index, weight=1, uniform="axes")
            tk.Label(axes, text=axis, fg=color, bg=CARD, font=("Segoe UI", 9, "bold")).grid(
                row=0, column=index)
            value = tk.Label(axes, text="—", fg=TEXT, bg=CARD, font=("Segoe UI", 16, "bold"))
            value.grid(row=1, column=index)
            labels.append(value)
        canvas = tk.Canvas(frame, bg=CARD, height=120, highlightthickness=0)
        canvas.pack(fill="both", expand=True, padx=6, pady=(3, 5))
        return labels, canvas

    def scan(self):
        self.last_scan = time.monotonic()
        ports = list(list_ports.comports())
        targets = [port.device for port in ports if (port.vid, port.pid) == ZENITH_USB]
        self.combo["values"] = targets + [port.device for port in ports if port.device not in targets]
        if self.port.get() not in self.combo["values"] and targets:
            self.port.set(targets[0])
        if self.auto_connect and self.connection is None and len(targets) == 1:
            self.port.set(targets[0])
            self.connect(targets[0])

    def connect(self, port):
        try:
            self.connection = serial.Serial(port, 115200, timeout=0, write_timeout=0.2)
            self.connection.dtr = True
            if self.connection.write(b"IMU ON\n") != 7:
                raise serial.SerialTimeoutException("Suscripción incompleta")
        except (OSError, ValueError, serial.SerialException) as error:
            self.disconnect()
            self.notice = f"No se pudo abrir {port} · {error}"
            return
        self.decoder = Decoder()
        self.notice = ""
        self.connect_button.configure(text="Desconectar")

    def disconnect(self):
        if self.connection is not None:
            try:
                self.connection.close()
            except (OSError, serial.SerialException):
                pass
            self.connection = None
        self.connect_button.configure(text="Conectar")
        self.sample = None
        self.last_rx = 0.0
        self.estimator.reset()
        self.history.clear()

    def toggle_connection(self):
        if self.connection is not None:
            self.auto_connect = False
            self.disconnect()
        elif self.port.get():
            self.connect(self.port.get())
        else:
            self.notice = "Selecciona el puerto COM de la STM32."

    def accept(self, frame, now):
        previous = self.sample
        self.sample = frame
        self.last_rx = now
        if previous is not None and previous.valid and frame.valid:
            if ((frame.time_ms - previous.time_ms) & 0xFFFFFFFF) > 0x7FFFFFFF:
                self.history.clear()
            elif frame.sequence == previous.sequence:
                return
        self.history.append((now - frame.age_ms / 1000, frame.accel_m_s2, frame.gyro_deg_s))
        if frame.valid and frame.accel_m_s2 is not None and frame.gyro_deg_s is not None:
            self.estimator.update(frame.time_ms, frame.accel_m_s2, frame.gyro_deg_s, frame.saturation)
        else:
            self.estimator.reset()

    def receive(self, now):
        if self.demo:
            elapsed = now - self.origin
            roll = math.radians(32 * math.sin(0.48 * elapsed))
            pitch = math.radians(19 * math.sin(0.31 * elapsed))
            roll_rate = 32 * 0.48 * math.cos(0.48 * elapsed)
            pitch_rate = 19 * 0.31 * math.cos(0.31 * elapsed)
            yaw_rate = 32 * 0.26 * math.cos(0.26 * elapsed)
            accel = (GRAVITY * math.sin(pitch), -GRAVITY * math.sin(roll) * math.cos(pitch),
                     -GRAVITY * math.cos(roll) * math.cos(pitch))
            gyro = (roll_rate - yaw_rate * math.sin(pitch),
                    pitch_rate * math.cos(roll) + yaw_rate * math.sin(roll) * math.cos(pitch),
                    -pitch_rate * math.sin(roll) + yaw_rate * math.cos(roll) * math.cos(pitch))
            mounting = self.estimator.mounting
            self.accept(Frame(int(elapsed * 50), int(elapsed * 1000), 0, True, 0, 0x68, 0xD1,
                              2, 0, 0, 0, mounting.to_sensor(accel), mounting.to_sensor(gyro)), now)
        elif self.connection is not None:
            try:
                waiting = self.connection.in_waiting
                if waiting:
                    for frame in self.decoder.feed(self.connection.read(min(waiting, 8192))):
                        self.accept(frame, now)
            except (OSError, serial.SerialException) as error:
                self.disconnect()
                self.notice = f"USB desconectado · {error}"

    def draw_plot(self, canvas, channel, unit, minimum_span, now):
        canvas.delete("all")  # Clears only the rendered chart items.
        width, height = canvas.winfo_width(), canvas.winfo_height()
        left, right, top, bottom = 59, width - 16, 25, height - 29
        if right <= left or bottom <= top:
            return
        points = [(row[0], row[channel]) for row in self.history if now - row[0] <= HISTORY_SECONDS]
        values = [value for _, axes in points if axes is not None for value in axes]
        if not values:
            canvas.create_text(width / 2, height / 2, text="Esperando mediciones válidas",
                               fill=MUTED, font=("Segoe UI", 10))
            return
        low, high = min(values), max(values)
        middle = (low + high) / 2
        half_span = max(high - low, minimum_span) * 0.59
        for index in range(5):
            y = top + index * (bottom - top) / 4
            canvas.create_line(left, y, right, y, fill=GRID)
            canvas.create_text(left - 7, y, text=f"{middle + half_span * (1 - index / 2):.1f}",
                               anchor="e", fill=MUTED, font=("Segoe UI", 9))
        canvas.create_text(left, top - 14, text=unit, anchor="w", fill=MUTED, font=("Segoe UI", 9))
        for x, title, anchor in ((left, "−30 s", "w"), (right, "ahora", "e")):
            canvas.create_text(x, bottom + 14, text=title, anchor=anchor, fill=MUTED, font=("Segoe UI", 9))
        for axis, color in enumerate(AXIS_COLORS):
            segment = []
            previous_time = 0.0
            for timestamp, axes in points:
                if axes is None or timestamp - previous_time > FRESH_SECONDS:
                    if len(segment) >= 4:
                        canvas.create_line(*segment, fill=color, width=2)
                    segment = []
                if axes is not None:
                    segment.extend((
                        left + (1 - (now - timestamp) / HISTORY_SECONDS) * (right - left),
                        top + (middle + half_span - axes[axis]) / (2 * half_span) * (bottom - top),
                    ))
                previous_time = timestamp
            if len(segment) >= 4:
                canvas.create_line(*segment, fill=color, width=2)

    def update_readings(self, now):
        frame = self.sample
        recent = frame is not None and now - self.last_rx <= FRESH_SECONDS
        valid = recent and frame.valid
        if self.demo:
            status, color = "DEMOSTRACIÓN · Datos simulados", AXIS_COLORS[2]
        elif self.notice:
            status, color = self.notice, AXIS_COLORS[2]
        elif self.connection is None:
            status, color = "Sin conexión USB", MUTED
        elif not recent:
            status, color = f"{self.connection.port} · Esperando tramas recientes del BMI160", MUTED
        elif valid:
            state = "Lectura válida · ejes saturados marcados con *" if frame.saturation else "Lectura válida"
            status, color = f"{self.connection.port} · {state}", AXIS_COLORS[0]
        else:
            state = FAULTS[frame.error] if frame.error else (
                "Esperando el sensor", "Configurando el sensor", "Esperando una muestra nueva", "Reintentando"
            )[frame.state]
            status, color = f"{self.connection.port} · {state}", AXIS_COLORS[2]
        self.status.configure(text=status, fg=color)

        for offset, labels, axes, precision in (
            (0, self.accel_labels, frame.accel_m_s2 if valid else None, 3),
            (3, self.gyro_labels, frame.gyro_deg_s if valid else None, 2),
        ):
            for axis, label in enumerate(labels):
                saturated = axes is not None and frame.saturation & (1 << (offset + axis))
                text = "—" if axes is None else f"{axes[axis]:+.{precision}f}" + ("*" if saturated else "")
                label.configure(text=text, fg=AXIS_COLORS[2] if saturated else TEXT)

        identity = f"ID 0x{frame.chip_id:02X} · I²C 0x{frame.address:02X}" if recent and frame.address else "BMI160"
        timestamp = f"Tiempo de placa {frame.time_ms / 1000:.3f} s · Muestra {frame.sequence} · Edad {frame.age_ms} ms" if valid else "Sin muestra vigente"
        self.details.configure(text=f"{identity}   |   {timestamp}")
        diagnostics = f"Errores del sensor {frame.errors} · Tramas IMU omitidas por USB {frame.drops}" if recent else "USB CDC · 20 Hz nominales"
        self.counters.configure(text=f"{diagnostics} · Tramas inválidas {self.decoder.errors}")

        if not valid:
            self.estimator.reset()
        attitude = self.estimator.current
        control_state = "normal" if attitude else "disabled"
        self.level_button.configure(state=control_state)
        self.yaw_button.configure(state=control_state)
        if attitude is None:
            status = "Esperando referencia de gravedad" if valid else "Esperando el BMI160"
            self.attitude_status.configure(text=status, fg=MUTED)
            for value in self.angle_values:
                value.configure(text="—")
        else:
            status = "Horizonte referenciado" if self.estimator.horizon_zeroed else "Actitud estimada · guiñada relativa"
            if attitude.gyro_only:
                status = "Solo giroscopio · corrección suspendida"
            if now < self.attitude_notice_until:
                status = self.attitude_notice
            self.attitude_status.configure(text=status, fg=AXIS_COLORS[2] if attitude.gyro_only else MUTED)
            for value, angle in zip(self.angle_values, (attitude.roll_deg, attitude.pitch_deg, attitude.yaw_deg)):
                rounded = round(angle, 1)
                value.configure(text=f"{rounded:+.1f}°" if rounded else "0.0°")
        self.aircraft.render(attitude)

    def tick(self):
        now = time.monotonic()
        if not self.demo and self.connection is None and now - self.last_scan > 2:
            self.scan()
        self.receive(now)
        self.update_readings(now)
        self.draw_plot(self.accel_plot, 1, "m/s²", 1, now)
        self.draw_plot(self.gyro_plot, 2, "°/s", 5, now)
        self.root.after(50, self.tick)

    def close(self):
        self.disconnect()
        self.root.destroy()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--auto-connect", action="store_true", help="Abrir el único puerto USB de Zenith")
    parser.add_argument("--demo", action="store_true", help="Mostrar datos simulados")
    parser.add_argument("--nose-axis", choices=AXES, default=Mounting().nose, help="Eje de la IMU que apunta a proa")
    parser.add_argument("--up-axis", choices=AXES, default=Mounting().up, help="Eje de la IMU que apunta arriba")
    args = parser.parse_args()
    try:
        mounting = Mounting(args.nose_axis, args.up_axis)
    except ValueError as error:
        parser.error(str(error))
    root = tk.Tk()
    Bmi160Monitor(root, args.auto_connect, args.demo, mounting)
    root.mainloop()


if __name__ == "__main__":
    main()
