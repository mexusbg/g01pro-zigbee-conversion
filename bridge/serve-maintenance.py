"""Serve one authorized maintenance command to the G01Pro over pinned TLS."""

import argparse
import hashlib
from http.server import BaseHTTPRequestHandler, HTTPServer
import json
from pathlib import Path
import ssl
import time


class MaintenanceServer(HTTPServer):
    def get_request(self):
        connection, peer = super().get_request()
        # socketserver drops OSError from get_request() silently. Log every
        # attempt so "no request" can be told apart from "connected but TLS failed"
        # and from "connected from an unexpected address".
        try:
            if peer[0] != self.gateway:
                print(f"Rejected TCP connection from {peer[0]} (expected {self.gateway})", flush=True)
                raise OSError("Rejected connection from a different host")
            print(f"TCP connection from {peer[0]}:{peer[1]}", flush=True)
            connection.settimeout(8)
            return self.tls.wrap_socket(connection, server_side=True), peer
        except OSError as error:
            if peer[0] == self.gateway:
                print(f"TLS handshake with {peer[0]} failed: {error!r}", flush=True)
            connection.close()
            raise


class MaintenanceRequest(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def do_GET(self):
        self.close_connection = True
        if self.path != "/OTA_All.bin" or self.server.served:
            self.send_error(404)
            return

        payload = self.server.image
        status = {"probe": 204, "gecko": 202, "ota": 200}[self.server.command]
        try:
            if status == 200:
                self.send_firmware(payload)
            else:
                self.send_response(status)
                if status != 204:
                    self.send_header("Content-Length", "0")
                self.send_header("Connection", "close")
                self.end_headers()
            self.wfile.flush()
        except OSError as error:
            print(f"Bridge closed the response early: {error}", flush=True)
            return
        print(f"Bridge identity: {self.headers.get('User-Agent', 'not reported')!r}", flush=True)
        diagnostics = {
            name: self.headers.get(f"X-G01Pro-{header}")
            for name, header in (
                ("uptime_seconds", "Uptime-Seconds"),
                ("wifi_rssi_dbm", "WiFi-RSSI"),
                ("active_ota_slot", "OTA-Slot"),
                ("last_ota_this_boot", "Last-OTA"),
                ("heap_free", "Heap-Free"),
                ("heap_min_ever", "Heap-Min"),
                ("bridge", "Bridge"),
                ("reset", "Reset"),
            )
        }
        if any(value is not None for value in diagnostics.values()):
            for name in ("uptime_seconds", "wifi_rssi_dbm", "active_ota_slot", "heap_free", "heap_min_ever"):
                value = diagnostics[name]
                is_number = value and len(value) <= 12 and value.removeprefix("-").isascii() and value.removeprefix("-").isdigit()
                diagnostics[name] = int(value) if is_number else None
            diagnostics["build"] = self.headers.get("User-Agent")
            print(f"Diagnostics: {json.dumps(diagnostics)}", flush=True)
        self.server.served = True

    def send_firmware(self, payload):
        # The Realtek updater reads the response in 512-byte buffers. Send the
        # HTTP header and the start of the image in the same small TLS record.
        record_size = 512
        headers = (f"HTTP/1.1 200 OK\r\nContent-Length: {len(payload)}\r\n"
                   "Connection: close\r\n\r\n").encode("ascii")
        first = record_size - len(headers)
        self.log_request(200, len(payload))
        self.wfile.write(headers + payload[:first])
        for offset in range(first, len(payload), record_size):
            self.wfile.write(payload[offset:offset + record_size])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("command", choices=("probe", "gecko", "ota"))
    parser.add_argument("--bind", required=True, help="Local IPv4 address compiled into the bridge")
    parser.add_argument("--port", type=int, default=8443)
    parser.add_argument("--gateway", required=True, help="IPv4 address of the gateway")
    parser.add_argument("--cert", type=Path, required=True)
    parser.add_argument("--key", type=Path, required=True)
    parser.add_argument("--image", type=Path)
    parser.add_argument("--sha256")
    args = parser.parse_args()
    if args.command == "ota":
        if args.image is None or args.sha256 is None:
            parser.error("ota requires --image and --sha256")
        image = args.image.read_bytes()
        if hashlib.sha256(image).hexdigest() != args.sha256.lower():
            parser.error("firmware SHA-256 does not match")
    else:
        if args.image is not None or args.sha256 is not None:
            parser.error("--image and --sha256 are for ota only")
        image = b""

    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    context.maximum_version = ssl.TLSVersion.TLSv1_2
    context.load_cert_chain(args.cert, args.key)

    with MaintenanceServer((args.bind, args.port), MaintenanceRequest) as server:
        server.tls = context
        server.gateway = args.gateway
        server.command = args.command
        server.image = image
        server.served = False
        server.timeout = 1
        deadline = time.monotonic() + 120
        print(f"Waiting for {args.gateway} to request {args.command}", flush=True)
        while not server.served and time.monotonic() < deadline:
            server.handle_request()
        if not server.served:
            raise SystemExit("The gateway did not request the maintenance command")
        print(f"Served {args.command} to {args.gateway}", flush=True)


if __name__ == "__main__":
    main()
