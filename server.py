"""
Web control for the servo on the Arduino UNO.

The UNO stays plugged into this computer by USB. This script opens the
UNO's serial port and serves a web page. Open the page on your phone
(same WiFi network) to watch the distance sensor and control the servo:
  - Auto:   the servo follows the distance sensor (handled by the UNO)
  - Manual: drag the slider or tap an angle button

Run:  python3 server.py
"""

import glob
import json
import socket
import sys
import threading
import time
from collections import deque
from pathlib import Path
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

import serial  # pip3 install pyserial

PORT = 8000
BAUD = 115200  # must match Serial.begin() in the sketch
DISTANCE_HISTORY_SECONDS = 30

PAGE = Path(__file__).with_name("index.html").read_text(encoding="utf-8")


def find_port():
    if len(sys.argv) > 1:
        return sys.argv[1]
    ports = glob.glob("/dev/cu.usbmodem*") + glob.glob("/dev/cu.usbserial*") \
        + glob.glob("/dev/ttyACM*") + glob.glob("/dev/ttyUSB*")
    if not ports:
        sys.exit("No Arduino found. Plug in the UNO, or pass the port: python3 server.py /dev/cu.usbmodemXXXX")
    return ports[0]


def local_ip():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("8.8.8.8", 80))  # no data is sent; this just picks the WiFi interface
        return s.getsockname()[0]
    except OSError:
        return "localhost"
    finally:
        s.close()


port_name = find_port()
print(f"Opening Arduino on {port_name} ...")
arduino = serial.Serial(port_name, BAUD, timeout=1)
time.sleep(2)  # opening the port resets the UNO; give it time to boot
arduino.reset_input_buffer()
serial_lock = threading.Lock()

# Latest status from the UNO. cm: -1 = out of range, None = no reading yet
state = {"cm": None, "angle": 90, "auto": True, "sens": 2}
distance_history = deque()
serial_connected = True


def read_arduino():
    """Background thread: parse status lines like 'DIST 23 ANGLE 82 MODE A SENS 2'."""
    global serial_connected
    while True:
        try:
            line = arduino.readline().decode(errors="ignore").strip()
        except serial.SerialException:
            with serial_lock:
                serial_connected = False
            time.sleep(1)
            continue
        if line:
            with serial_lock:
                serial_connected = True
        parts = line.split()
        if len(parts) in (8, 10) and parts[0] == "DIST" and parts[2] == "ANGLE" \
                and parts[4] == "MODE" and parts[6] == "SENS":
            try:
                cm, angle, sens = int(parts[1]), int(parts[3]), int(parts[7])
            except ValueError:
                continue
            with serial_lock:
                now = time.monotonic()
                while distance_history and now - distance_history[0][0] > DISTANCE_HISTORY_SECONDS:
                    distance_history.popleft()
                distance_history.append((now, cm, angle))
                state.update(cm=cm, angle=angle, auto=parts[5] == "A", sens=sens)


threading.Thread(target=read_arduino, daemon=True).start()


class Handler(BaseHTTPRequestHandler):
    def reply(self, code, body=b"", content_type="text/plain"):
        self.send_response(code)
        self.send_header("Content-Type", content_type)
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        path = urlparse(self.path).path
        if path == "/":
            self.reply(200, PAGE.encode(), "text/html; charset=utf-8")
        elif path == "/connection-addresses":
            address = local_ip()
            urls = [] if address == "localhost" else [f"http://{address}:{self.server.server_port}"]
            self.reply(200, json.dumps(urls).encode(), "application/json")
        elif path in ("/ui/controls.js", "/ui/styles.css"):
            asset = Path(__file__).with_name("dist") / path.removeprefix("/ui/")
            content_type = "text/javascript" if asset.suffix == ".js" else "text/css"
            try:
                body = asset.read_bytes()
            except FileNotFoundError:
                self.reply(503, b"Dashboard assets unavailable. Run npm run build.")
            else:
                self.reply(200, body, content_type)
        elif path == "/state":
            with serial_lock:
                snapshot = state.copy()
                now = time.monotonic()
                snapshot["distance"] = [
                    [(now - timestamp) * 1000, cm, angle]
                    for timestamp, cm, angle in distance_history
                    if now - timestamp <= DISTANCE_HISTORY_SECONDS
                ]
                snapshot["mode"] = "auto" if snapshot["auto"] else "manual"
                snapshot["ports"] = [{
                    "path": port_name,
                    "connected": arduino.is_open and serial_connected,
                    "baudRate": BAUD,
                    "flowers": [1],
                }]
            self.reply(200, json.dumps(snapshot).encode(), "application/json")
        else:
            self.send_error(404)

    def do_POST(self):
        url = urlparse(self.path)
        value = parse_qs(url.query).get("value", [""])[0]

        if url.path == "/angle":
            try:
                command = str(max(0, min(180, int(value))))
            except ValueError:
                self.send_error(400, "value must be a number")
                return
        elif url.path == "/sensitivity":
            try:
                command = "S" + str(max(1, min(10, int(value))))
            except ValueError:
                self.send_error(400, "value must be a number")
                return
        elif url.path == "/mode" and value in ("auto", "manual"):
            command = "A" if value == "auto" else "M"
        else:
            self.send_error(404)
            return

        try:
            with serial_lock:
                arduino.write(f"{command}\n".encode())
        except serial.SerialException as e:
            self.send_error(500, f"Arduino not responding: {e}")
            return
        self.reply(204)

    def log_message(self, *args):
        pass  # keep the terminal quiet


print(f"\nOpen this on your phone (same WiFi):  http://{local_ip()}:{PORT}\n")
print(f"Dashboard on this computer: http://localhost:{PORT}")
print("Press Ctrl+C to stop.")
try:
    ThreadingHTTPServer(("0.0.0.0", PORT), Handler).serve_forever()
except KeyboardInterrupt:
    pass
finally:
    arduino.close()
