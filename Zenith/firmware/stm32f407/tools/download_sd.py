"""Descarga un CSV de Zenith por el mismo puerto USB CDC de la telemetría."""

import argparse
import json
from pathlib import Path
import re
import sys
import time
import zlib

import serial
from serial.tools import list_ports

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools" / "altitude_monitor"))
from telemetry import parse_line


LOG_NAME = re.compile(r"LOG[0-9]{5}\.CSV")
MAX_LINE = 511
CHUNK_BYTES = 192
RESPONSE_SECONDS = 12.0


class Link:
    def __init__(self, port):
        self.port = port
        self.buffer = b""
        self.discarding = False
        self.frames = 0
        self.both_valid = 0
        self.telemetry_errors = 0
        self.telemetry_gaps = 0
        self.last_seq = None

    def send(self, command):
        data = command.encode("ascii") + b"\n"
        if self.port.write(data) != len(data):
            raise OSError("Orden USB incompleta")

    def response(self):
        deadline = time.monotonic() + RESPONSE_SECONDS
        while time.monotonic() < deadline:
            if b"\n" not in self.buffer:
                if len(self.buffer) > MAX_LINE:
                    self.buffer = b""
                    self.discarding = True
                self.buffer += self.port.read(min(max(self.port.in_waiting, 1), 8192))
                continue
            line, self.buffer = self.buffer.split(b"\n", 1)
            if self.discarding or len(line) > MAX_LINE:
                self.discarding = False
                continue
            if not line.startswith(b"{"):
                continue
            try:
                frame = json.loads(line.decode("ascii"))
                if type(frame.get("sd")) is int and frame["sd"] == 1:
                    if frame.get("type") == "error":
                        raise RuntimeError(f"STM32: {frame.get('code')} ({frame.get('detail')})")
                    return frame
                sample = parse_line(line)
            except (ValueError, TypeError, KeyError, AttributeError, OverflowError):
                self.telemetry_errors += 1
                continue
            self.frames += 1
            self.both_valid += bool(sample.rel_ok and sample.asl_ok)
            if self.last_seq is not None:
                self.telemetry_gaps += ((sample.seq - self.last_seq) & 0xFFFFFFFF) - 1
            self.last_seq = sample.seq
        raise TimeoutError("Sin respuesta de descarga por USB. Comprueba la conexión y el firmware.")


def get_name(frame):
    name = frame.get("file")
    if not isinstance(name, str) or LOG_NAME.fullmatch(name) is None:
        raise ValueError("Nombre de sesión recibido inválido")
    return name


def download(link, name, finish, output_dir):
    if finish:
        link.send("SD FINISH")
        finish_frame = link.response()
        if finish_frame.get("type") != "finished":
            raise ValueError("El registrador no confirmó el cierre")
        name = get_name(finish_frame)

    link.send("SD GET" if name is None else f"SD GET {name}")
    begin = link.response()
    if begin.get("type") != "begin":
        raise ValueError("Respuesta de inicio inválida")
    received_name = get_name(begin)
    if name is not None and received_name != name:
        raise ValueError("El firmware respondió con otro archivo")
    total = begin.get("size")
    if type(total) is not int or not 0 <= total <= 0xFFFFFFFF:
        raise ValueError("Tamaño de archivo inválido")

    destination = output_dir / received_name
    partial = output_dir / f"{received_name}.part"
    if destination.exists():
        raise FileExistsError(f"Ya existe {destination}")
    offset = crc = 0
    with partial.open("xb") as stream:
        while offset < total:
            packet = link.response()
            packet_offset = packet.get("offset")
            if packet.get("type") != "data" or type(packet_offset) is not int or packet_offset != offset:
                raise ValueError(f"Bloque fuera de secuencia en el byte {offset}")
            encoded = packet.get("hex")
            if not isinstance(encoded, str):
                raise ValueError("Bloque sin datos")
            data = bytes.fromhex(encoded)
            if not 0 < len(data) <= min(CHUNK_BYTES, total - offset):
                raise ValueError("Longitud de bloque inválida")
            stream.write(data)
            offset += len(data)
            crc = zlib.crc32(data, crc)
        end = link.response()
        if end.get("type") != "end" or end.get("size") != total or end.get("crc32") != f"{crc:08x}":
            raise ValueError("El tamaño o CRC32 recibido no coincide")
    # Windows rename fails if the destination exists, including a concurrent creation.
    if destination.exists():
        raise FileExistsError(f"Ya existe {destination}")
    partial.rename(destination)
    return {"file": str(destination.resolve()), "bytes": total, "crc32": f"{crc:08x}"}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", help="Puerto COM. Si se omite, busca una sola placa Zenith.")
    selection = parser.add_mutually_exclusive_group()
    selection.add_argument("--file", type=str.upper, help="Sesión ya cerrada, por ejemplo LOG00001.CSV.")
    selection.add_argument("--finish", action="store_true", help="Cierra y descarga la sesión actual.")
    parser.add_argument("--out-dir", type=Path, default=Path.cwd(), help="Carpeta local de destino.")
    args = parser.parse_args()
    if args.file is not None and LOG_NAME.fullmatch(args.file) is None:
        parser.error("--file debe tener la forma LOG00001.CSV")
    if args.port is None:
        ports = [p.device for p in list_ports.comports() if (p.vid, p.pid) == (0xCAFE, 0x4001)]
        if len(ports) != 1:
            parser.error("Conecta una sola placa Zenith o indica --port.")
        args.port = ports[0]
    args.out_dir.mkdir(parents=True, exist_ok=True)
    try:
        with serial.Serial(args.port, 115200, timeout=0.2, write_timeout=1.0) as port:
            port.dtr = True
            link = Link(port)
            try:
                result = download(link, args.file, args.finish, args.out_dir)
            except (OSError, ValueError, RuntimeError, KeyboardInterrupt):
                try:
                    link.send("SD CANCEL")
                except OSError:
                    pass
                raise
        result.update(port=args.port, telemetry_frames=link.frames,
                      both_altitudes_valid=link.both_valid, telemetry_errors=link.telemetry_errors,
                      telemetry_sequence_gaps=link.telemetry_gaps)
        print(json.dumps(result, indent=2))
        return 0
    except (OSError, ValueError, RuntimeError, KeyboardInterrupt) as error:
        print(f"Descarga interrumpida: {error}. Se conserva cualquier archivo .part.", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
