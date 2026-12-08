"use strict";

window.SixPackUsbSerial = (() => {
  const ZENITH_USB = { usbVendorId: 0xcafe, usbProductId: 0x4001 };
  const MAX_LINE_BYTES = 511;

  function isUsbSerialAvailable() {
    return typeof window.navigator?.serial?.requestPort === "function";
  }

  async function setTelemetryStreaming(port, enabled) {
    const action = enabled ? "ON" : "OFF";
    const writer = port.writable.getWriter();
    try {
      await writer.write(new TextEncoder().encode(`IMU ${action}\nGPS ${action}\nMAG ${action}\n`));
    } finally {
      writer.releaseLock();
    }
  }

  function createLineReader(onLine) {
    const line = new Uint8Array(MAX_LINE_BYTES);
    const decoder = new TextDecoder();
    let length = 0;
    let discard = false;

    return chunk => {
      for (const byte of chunk) {
        if (byte === 10) {
          const end = line[length - 1] === 13 ? length - 1 : length;
          if (!discard && end > 0) onLine(decoder.decode(line.subarray(0, end)));
          length = 0;
          discard = false;
        } else if (length === line.length || byte > 127) {
          discard = true;
        } else if (!discard) {
          line[length++] = byte;
        }
      }
    };
  }

  class UsbSerialSource {
    #onLine;
    #onDisconnect;
    #opening = false;
    #session = null;

    constructor({ onLine, onDisconnect }) {
      this.#onLine = onLine;
      this.#onDisconnect = onDisconnect;
    }

    async connect() {
      if (this.#opening || this.#session?.closing) {
        throw new Error("La conexión USB está cambiando de estado.");
      }
      if (this.#session) return;
      if (!isUsbSerialAvailable()) throw new Error("Web Serial no está disponible en este navegador.");

      this.#opening = true;
      try {
        const port = await window.navigator.serial.requestPort({ filters: [ZENITH_USB] });
        await port.open({ baudRate: 115200 });
        try {
          await port.setSignals({ dataTerminalReady: true });
          await setTelemetryStreaming(port, true);
        } catch (error) {
          await port.close().catch(() => {});
          throw error;
        }

        const session = { port, reader: null, readTask: null, closing: null };
        this.#session = session;
        session.readTask = this.#read(session);
        void session.readTask.then(async error => {
          if (!session.closing) {
            try {
              await this.#stop(session, false);
            } finally {
              this.#onDisconnect(error);
            }
          }
        }).catch(() => {});
      } finally {
        this.#opening = false;
      }
    }

    async disconnect() {
      if (this.#session) await this.#stop(this.#session, true);
    }

    async #read(session) {
      try {
        while (!session.closing && session.port.readable) {
          const stream = session.port.readable;
          const reader = stream.getReader();
          session.reader = reader;
          const readLines = createLineReader(this.#onLine);
          try {
            while (!session.closing) {
              const { value, done } = await reader.read();
              if (done) return new Error("El puerto USB dejó de enviar datos.");
              if (!session.closing) readLines(value);
            }
          } catch (error) {
            // Web Serial can replace the stream after a recoverable read error.
            if (!session.port.readable || session.port.readable === stream) throw error;
          } finally {
            reader.releaseLock();
            session.reader = null;
          }
        }
        return new Error("El puerto USB dejó de enviar datos.");
      } catch (error) {
        return error;
      }
    }

    #stop(session, notifyDevice) {
      session.closing ??= this.#close(session, notifyDevice);
      return session.closing;
    }

    async #close(session, notifyDevice) {
      try {
        if (notifyDevice && session.port.writable) await setTelemetryStreaming(session.port, false);
      } finally {
        try {
          await session.reader?.cancel().catch(() => {});
          await session.readTask;
          await session.port.close();
        } finally {
          this.#session = null;
        }
      }
    }
  }

  return { UsbSerialSource, isUsbSerialAvailable };
})();
