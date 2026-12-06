#!/usr/bin/env python3
"""Instrument-cluster renderer for zgw-cluster (QNX).

    python3 host/cluster/server.py          # then open http://localhost:8090

zgw-cluster on QNX decides *what* may be shown (trusted speed source,
freshness, warning lamps, odometer) and streams one JSON frame every 50 ms
over UDP.  This process only relays those frames to the browser as
Server-Sent Events.  It holds no vehicle logic: if QNX goes silent, the page
shows "no signal" instead of the last value.
"""
from __future__ import annotations

import argparse
import json
import socket
import threading
import time
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

CLUSTER_PORT = 29538
STATIC = Path(__file__).resolve().parent / "static"
TYPES = {".html": "text/html; charset=utf-8", ".js": "text/javascript; charset=utf-8",
         ".css": "text/css; charset=utf-8", ".svg": "image/svg+xml"}


class Feed:
    """Latest frame from QNX plus a condition variable for SSE clients."""

    def __init__(self) -> None:
        self.cond = threading.Condition()
        self.frame: bytes | None = None
        self.seq = 0
        self.rx = 0

    def listen(self, port: int) -> None:
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        sock.bind(("0.0.0.0", port))
        while True:
            data, _ = sock.recvfrom(4096)
            try:
                json.loads(data)  # forward only well-formed frames
            except ValueError:
                continue
            with self.cond:
                self.frame = data
                self.seq += 1
                self.rx += 1
                self.cond.notify_all()


def make_handler(feed: Feed):
    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, fmt: str, *args) -> None:  # quiet
            pass

        def do_GET(self) -> None:
            path = self.path.split("?")[0]
            if path == "/events":
                return self.events()
            if path == "/latest":  # one frame, for scripts and screenshots
                body = feed.frame or b"null"
                self.send_response(HTTPStatus.OK)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.send_header("Cache-Control", "no-store")
                self.end_headers()
                self.wfile.write(body)
                return
            name = "index.html" if path == "/" else path.lstrip("/")
            f = (STATIC / name).resolve()
            if STATIC not in f.parents or not f.is_file():
                self.send_error(HTTPStatus.NOT_FOUND)
                return
            body = f.read_bytes()
            self.send_response(HTTPStatus.OK)
            self.send_header("Content-Type", TYPES.get(f.suffix, "application/octet-stream"))
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def events(self) -> None:
            self.send_response(HTTPStatus.OK)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Connection", "keep-alive")
            self.end_headers()
            seen = -1
            try:
                while True:
                    with feed.cond:
                        feed.cond.wait_for(lambda: feed.seq != seen, timeout=1.0)
                        frame, seq = feed.frame, feed.seq
                    if seq != seen and frame is not None:
                        seen = seq
                        self.wfile.write(b"data: " + frame + b"\n\n")
                    else:
                        self.wfile.write(b": idle\n\n")  # keeps the connection alive
                    self.wfile.flush()
            except (BrokenPipeError, ConnectionResetError):
                pass

    return Handler


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--port", type=int, default=8090, help="HTTP port (default 8090)")
    p.add_argument("--udp", type=int, default=CLUSTER_PORT, help="UDP port zgw-cluster sends to")
    args = p.parse_args()

    feed = Feed()
    threading.Thread(target=feed.listen, args=(args.udp,), daemon=True).start()
    srv = ThreadingHTTPServer(("0.0.0.0", args.port), make_handler(feed))
    srv.daemon_threads = True
    print(f"ZGW cluster: http://localhost:{args.port}   (zgw-cluster UDP {args.udp})", flush=True)

    def stats() -> None:
        while True:
            time.sleep(10)
            if feed.rx == 0:
                print("no frames from zgw-cluster yet - is the QNX stack running?", flush=True)

    threading.Thread(target=stats, daemon=True).start()
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
