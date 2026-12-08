"""Monitor de banco del GPS BZ-251 por el USB CDC de ZenithAircraft."""

import argparse
import math
import time
import tkinter as tk
from tkinter import ttk

from telemetry import Decoder, Frame, MAG_FRESH_MS, MagFrame

try:
    import serial
    from serial.tools import list_ports
except ModuleNotFoundError as exc:
    if exc.name != "serial":
        raise
    serial = None


BG = "#101921"
PANEL = "#18252F"
LINE = "#364955"
FG = "#EDF4F7"
MUTED = "#A9BDC9"
ACCENT = "#79E0D2"
WARNING = "#F2C781"
COURSE_MIN_SPEED_M_S = 1.0
USB_TIMEOUT_S = 2.5
MAG_TIMEOUT_S = 0.5
ZENITH_USB_ID = (0xCAFE, 0x4001)


def clock_text(utc_ms):
    hours, remainder = divmod(utc_ms, 3_600_000)
    minutes, remainder = divmod(remainder, 60_000)
    seconds, millis = divmod(remainder, 1_000)
    return f"{hours:02d}:{minutes:02d}:{seconds:02d}.{millis:03d}"


def demo_frame(elapsed):
    angle = elapsed * 0.16
    return Frame(
        sequence=int(elapsed * 10) + 1,
        time_ms=int(elapsed * 1000),
        age_ms=12,
        protocol="NMEA",
        latitude_deg=19.4326000 + 0.0006 * math.cos(angle),
        longitude_deg=-99.1332000 + 0.000636 * math.sin(angle),
        altitude_msl_m=2241.5 + 2.5 * math.sin(angle),
        speed_m_s=10.7,
        course_deg=math.degrees(angle + math.pi / 2) % 360,
        satellites=12,
        hdop=0.82,
        utc_ms=(54_000_000 + int(elapsed * 1000)) % 86_400_000,
        baud=115200,
        received_bytes=int(elapsed * 4000),
        uart_errors=0,
        lost_bytes=0,
        bad_packets=0,
        usb_drops=0,
    )


class Monitor:
    def __init__(self, root, args):
        self.root = root
        self.demo = args.demo
        self.started = time.monotonic()
        self.connection = None
        self.connected_at = 0.0
        self.received_at = 0.0
        self.latest = None
        self.mag_expires_at = 0.0
        self.decoder = Decoder()
        self.port = tk.StringVar(value=args.port or "")
        self.link = tk.StringVar()
        self.position = tk.StringVar()
        self.course_value = tk.StringVar()
        self.course_detail = tk.StringVar()
        self.diagnostics = tk.StringVar()
        self.mag_reading = tk.StringVar()
        self.mag_heading = tk.StringVar()
        self.values = {}

        self.build_ui()
        self.render(None)
        self.render_mag(None)
        if self.demo:
            self.link.set("Datos simulados")
        else:
            self.link.set("USB desconectado" if serial else "Falta pyserial para abrir el puerto USB")
            self.scan()
            if args.auto_connect or args.port:
                self.connect()
        root.protocol("WM_DELETE_WINDOW", self.close)
        root.after(50, self.update)

    def build_ui(self):
        root = self.root
        root.title("ZenithAircraft · Monitor GPS BZ-251")
        root.configure(bg=BG)
        root.minsize(780, 480)
        style = ttk.Style(root)
        style.theme_use("clam")
        style.configure(".", font=("Segoe UI", 10))
        style.configure("TFrame", background=BG)
        style.configure("TLabel", background=BG, foreground=FG)
        style.configure("Title.TLabel", font=("Segoe UI Semibold", 24))
        style.configure("Link.TLabel", foreground=ACCENT)
        style.configure("Panel.TFrame", background=PANEL)
        style.configure("Panel.TLabel", background=PANEL, foreground=FG)
        style.configure("PanelTitle.TLabel", background=PANEL, foreground=FG,
                        font=("Segoe UI Semibold", 13))
        style.configure("Field.TLabel", background=PANEL, foreground=MUTED)
        style.configure("Value.TLabel", background=PANEL, foreground=FG,
                        font=("Consolas", 15))
        style.configure("Course.TLabel", background=PANEL, foreground=ACCENT,
                        font=("Consolas", 21, "bold"))
        style.configure("Position.TLabel", background=PANEL, foreground=WARNING)
        style.configure("Note.TLabel", foreground=MUTED)
        style.configure("TButton", padding=(9, 4))

        page = ttk.Frame(root, padding=(20, 14, 20, 15))
        page.pack(fill="both", expand=True)
        page.columnconfigure(0, weight=1)
        page.rowconfigure(1, weight=1)
        header = ttk.Frame(page)
        header.grid(row=0, column=0, sticky="ew", pady=(0, 10))
        header.columnconfigure(0, weight=1)
        ttk.Label(header, text="GPS BZ-251", style="Title.TLabel").grid(row=0, column=0, sticky="w")
        ttk.Label(header, textvariable=self.link, style="Link.TLabel", wraplength=410).grid(
            row=1, column=0, sticky="w")
        if not self.demo:
            controls = ttk.Frame(header)
            controls.grid(row=0, column=1, rowspan=2, sticky="e")
            self.port_picker = ttk.Combobox(controls, textvariable=self.port, state="readonly", width=10)
            self.port_picker.pack(side="left", padx=(0, 6))
            ttk.Button(controls, text="Buscar puertos", command=self.scan).pack(side="left", padx=(0, 6))
            self.link_button = ttk.Button(controls, text="Conectar", command=self.toggle_connection)
            self.link_button.pack(side="left")

        content = ttk.Frame(page)
        content.grid(row=1, column=0, sticky="nsew")
        content.columnconfigure(0, weight=3)
        content.columnconfigure(1, weight=2)
        content.rowconfigure(0, weight=1)
        navigation = ttk.Frame(content, style="Panel.TFrame", padding=15)
        navigation.grid(row=0, column=0, sticky="nsew", padx=(0, 10))
        navigation.columnconfigure((0, 1), weight=1)
        ttk.Label(navigation, text="Posición GNSS", style="PanelTitle.TLabel").grid(
            row=0, column=0, sticky="w")
        ttk.Label(navigation, textvariable=self.position, style="Position.TLabel").grid(
            row=1, column=0, columnspan=2, sticky="w", pady=(1, 7))
        self.add_value(navigation, 2, 0, "latitude", "Latitud")
        self.add_value(navigation, 2, 1, "longitude", "Longitud")
        self.add_value(navigation, 4, 0, "altitude", "Altitud sobre nivel medio del mar")
        self.add_value(navigation, 4, 1, "speed", "Velocidad sobre el suelo")
        self.add_value(navigation, 6, 0, "utc", "Hora UTC")
        self.add_value(navigation, 6, 1, "satellites", "Satélites usados · HDOP")
        self.copy_button = ttk.Button(navigation, text="Copiar coordenadas", command=self.copy_position)
        self.copy_button.grid(row=8, column=0, columnspan=2, sticky="w", pady=(7, 0))

        course = ttk.Frame(content, style="Panel.TFrame", padding=13)
        course.grid(row=0, column=1, sticky="nsew")
        ttk.Label(course, text="Curso sobre el suelo", style="PanelTitle.TLabel").pack()
        self.build_dial(course)
        ttk.Label(course, textvariable=self.course_value, style="Course.TLabel").pack()
        ttk.Label(course, textvariable=self.course_detail, style="Field.TLabel").pack()

        magnetometer = ttk.Frame(page, style="Panel.TFrame", padding=(13, 8))
        magnetometer.grid(row=2, column=0, sticky="ew", pady=(9, 5))
        magnetometer.columnconfigure(0, weight=1)
        ttk.Label(magnetometer, text="Rumbo magnético · preliminar (XY)", style="PanelTitle.TLabel").grid(
            row=0, column=0, sticky="w")
        ttk.Label(magnetometer, textvariable=self.mag_heading, style="Course.TLabel", width=7, anchor="e").grid(
            row=0, column=1, rowspan=2, padx=(12, 0), sticky="e")
        ttk.Label(magnetometer, textvariable=self.mag_reading, style="Panel.TLabel", wraplength=575).grid(
            row=1, column=0, sticky="w")
        ttk.Label(page, textvariable=self.diagnostics, style="Note.TLabel", wraplength=730).grid(
            row=3, column=0, sticky="w")

    def add_value(self, parent, row, column, key, label):
        value = self.values[key] = tk.StringVar()
        ttk.Label(parent, text=label, style="Field.TLabel").grid(row=row, column=column, sticky="w")
        ttk.Label(parent, textvariable=value, style="Value.TLabel").grid(
            row=row + 1, column=column, sticky="w", pady=(0, 7))

    def build_dial(self, parent):
        self.dial = tk.Canvas(parent, width=200, height=200, bg=PANEL, highlightthickness=0)
        self.dial.pack(pady=(2, 0))
        self.dial.create_oval(28, 28, 172, 172, outline=LINE, width=2)
        for degrees in range(0, 360, 15):
            angle = math.radians(degrees)
            inside = 60 if degrees % 90 == 0 else 67
            self.dial.create_line(100 + inside * math.sin(angle), 100 - inside * math.cos(angle),
                                  100 + 72 * math.sin(angle), 100 - 72 * math.cos(angle),
                                  fill=MUTED if degrees % 90 == 0 else LINE)
        for letter, x, y in (("N", 100, 16), ("E", 183, 100), ("S", 100, 184), ("O", 17, 100)):
            self.dial.create_text(x, y, text=letter, fill=FG, font=("Segoe UI Semibold", 10))
        self.dial.create_oval(96, 96, 104, 104, fill=MUTED, outline="")
        self.needle = self.dial.create_line(100, 100, 100, 42, arrow=tk.LAST,
                                            fill=ACCENT, width=3, state=tk.HIDDEN)

    def scan(self):
        ports = [] if serial is None else [
            info.device for info in list_ports.comports() if (info.vid, info.pid) == ZENITH_USB_ID
        ]
        self.port_picker.configure(values=ports)
        if not self.port.get() and len(ports) == 1:
            self.port.set(ports[0])

    def connect(self):
        if serial is None:
            return
        self.scan()
        selected = self.port.get()
        port = next((p for p in self.port_picker["values"] if selected.casefold() == p.casefold()), None)
        if port is None:
            self.link.set("Selecciona un puerto ZenithAircraft" if self.port_picker["values"]
                          else "Sin placa ZenithAircraft por USB")
            return
        try:
            self.connection = serial.Serial(port, 115200, timeout=0, write_timeout=0.2)
            self.connection.write(b"GPS ON\nMAG ON\n")
        except OSError as exc:
            self.disconnect(f"No se pudo abrir {port} · {exc}")
            return
        self.decoder = Decoder()
        self.connected_at = time.monotonic()
        self.mag_expires_at = 0.0
        self.render_mag(None)
        self.link.set(f"USB conectado · {port}")
        self.link_button.configure(text="Desconectar")
        self.port_picker.configure(state="disabled")

    def disconnect(self, status="USB desconectado"):
        if self.connection is not None:
            try:
                self.connection.write(b"GPS OFF\nMAG OFF\n")
            except OSError:
                pass
            self.connection.close()
            self.connection = None
        self.latest = None
        self.received_at = 0.0
        self.mag_expires_at = 0.0
        self.link.set(status)
        self.link_button.configure(text="Conectar")
        self.port_picker.configure(state="readonly")
        self.render(None)
        self.render_mag(None)

    def toggle_connection(self):
        if self.connection is None:
            self.connect()
        else:
            self.disconnect()

    def copy_position(self):
        if self.latest is not None and self.latest.latitude_deg is not None:
            self.root.clipboard_clear()
            self.root.clipboard_append(f"{self.latest.latitude_deg:.7f}, {self.latest.longitude_deg:.7f}")

    def render(self, frame):
        def value(attribute, formatter):
            datum = getattr(frame, attribute, None)
            return "—" if datum is None else formatter(datum)

        self.values["latitude"].set(value("latitude_deg", lambda n: f"{n:.7f}°"))
        self.values["longitude"].set(value("longitude_deg", lambda n: f"{n:.7f}°"))
        self.values["altitude"].set(value("altitude_msl_m", lambda n: f"{n:.2f} m"))
        self.values["speed"].set(value("speed_m_s", lambda n: f"{n:.2f} m/s"))
        self.values["utc"].set(value("utc_ms", clock_text))
        self.values["satellites"].set(f'{value("satellites", str)}  ·  {value("hdop", lambda n: f"{n:.2f}")}')
        have_position = frame is not None and frame.latitude_deg is not None
        self.copy_button.configure(state="normal" if have_position else "disabled")

        speed = getattr(frame, "speed_m_s", None)
        course = getattr(frame, "course_deg", None)
        moving = speed is not None and speed >= COURSE_MIN_SPEED_M_S
        if moving and course is not None:
            angle = math.radians(course)
            self.dial.coords(self.needle, 100, 100, 100 + 57 * math.sin(angle), 100 - 57 * math.cos(angle))
            self.dial.itemconfigure(self.needle, state=tk.NORMAL)
            self.course_value.set(f"{round(course, 1) % 360:.1f}°")
            self.course_detail.set("Referencia al norte verdadero")
        else:
            self.dial.itemconfigure(self.needle, state=tk.HIDDEN)
            self.course_value.set("—")
            self.course_detail.set("Velocidad inferior a 1 m/s" if speed is not None and not moving
                                   else "Curso sin determinar")

        if frame is None:
            self.position.set("Esperando telemetría GPS" if self.connection else "Sin telemetría GPS")
            self.diagnostics.set("")
            return
        if have_position:
            self.position.set("Posición válida")
        elif frame.protocol is not None:
            self.position.set("Receptor en línea · sin posición")
        else:
            self.position.set("USART2 · sin mensajes de navegación recientes")
        age = f"{frame.age_ms} ms" if frame.age_ms is not None else "—"
        self.diagnostics.set(
            f"{frame.protocol or 'UART'} · {frame.baud} bit/s · Edad {age} · RX {frame.received_bytes} B"
            f" · UART {frame.uart_errors} errores / {frame.lost_bytes} descartados"
            f" · Tramas erróneas {frame.bad_packets} · Descartes USB {frame.usb_drops}"
        )

    def render_mag(self, frame):
        heading = frame.heading_deg if frame is not None else None
        value = "—"
        if heading is not None:
            tenths = (round(heading * 100) + 5) // 10
            value = f"{tenths % 3600 / 10:.1f}°"
        if value != self.mag_heading.get():
            self.mag_heading.set(value)
        if frame is None:
            text = "Esperando tramas MAG" if self.connection else "Sin telemetría magnética"
        elif frame.axes_lsb is not None:
            x, y, z = frame.axes_lsb
            text = f"{frame.model} · X {x:+d}  Y {y:+d}  Z {z:+d} LSB · Edad {frame.age_ms} ms"
            if heading is None:
                text += " · Rumbo sin dato"
        else:
            reason = ("Esperando muestra", "Sin respuesta o ID conocido", "Fallo en el bus I²C",
                      "Campo fuera de rango", "Sin conversiones recientes")[frame.error]
            text = f"{frame.model or 'QMC5883'} · {reason} · Errores {frame.errors}"
        if text != self.mag_reading.get():
            self.mag_reading.set(text)

    def update(self):
        now = time.monotonic()
        if self.demo:
            self.latest = demo_frame(now - self.started)
            self.render(self.latest)
        elif self.connection is not None:
            try:
                chunk = self.connection.read(min(self.connection.in_waiting, 16384))
            except OSError as exc:
                self.disconnect(f"Se perdió el puerto USB · {exc}")
            else:
                last_gps = last_mag = None
                for frame in self.decoder.feed(chunk):
                    if isinstance(frame, MagFrame):
                        last_mag = frame
                    else:
                        last_gps = frame
                if last_gps is not None:
                    self.latest = last_gps
                    self.received_at = now
                    self.render(self.latest)
                elif now - max(self.connected_at, self.received_at) >= USB_TIMEOUT_S:
                    self.latest = None
                    self.render(None)
                    self.position.set("Sin tramas GPS en este puerto")
                if last_mag is not None:
                    age = last_mag.age_ms
                    self.mag_expires_at = now + (MAG_TIMEOUT_S if age is None else (MAG_FRESH_MS - age) / 1_000)
                    self.render_mag(last_mag)
                elif now >= self.mag_expires_at:
                    self.render_mag(None)
        self.root.after(50, self.update)

    def close(self):
        if self.connection is not None:
            self.disconnect()
        self.root.destroy()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--auto-connect", action="store_true")
    parser.add_argument("--port", help="Puerto USB CDC ZenithAircraft, por ejemplo COM11")
    parser.add_argument("--demo", action="store_true", help="Mostrar datos simulados sin abrir un puerto")
    args = parser.parse_args()
    root = tk.Tk()
    Monitor(root, args)
    root.mainloop()


if __name__ == "__main__":
    main()
