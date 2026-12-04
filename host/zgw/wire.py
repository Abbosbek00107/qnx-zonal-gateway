"""UDP wire format understood by devc-vcan (mirror of src/common/include/zgw/can.h).

    datagram = header + count * frame        (big-endian)
    header   = magic:u16 'ZG', version:u8 = 1, count:u8
    frame    = id:u32 (bit31 = extended), bus:u8, dlc:u8, flags:u8, rsv:u8, data[8]
"""
from __future__ import annotations

import socket
import struct
from dataclasses import dataclass, field

PORT = 29536
MAGIC = 0x5A47
VERSION = 1
MAX_FRAMES = 64
EFF_FLAG = 0x80000000

BUS_CHASSIS = 0
BUS_COMFORT = 1

_HDR = struct.Struct(">HBB")
_FRAME = struct.Struct(">IBBBB8s")


@dataclass
class Frame:
    can_id: int
    data: bytes = b""
    bus: int = BUS_CHASSIS
    extended: bool = False
    ts: float = 0.0  # seconds, used by replay scheduling only
    meta: dict = field(default_factory=dict)

    def __post_init__(self) -> None:
        if len(self.data) > 8:
            raise ValueError("CAN payload is at most 8 bytes")
        if self.can_id > (0x1FFFFFFF if self.extended else 0x7FF):
            self.extended = True

    def wire_id(self) -> int:
        return self.can_id | (EFF_FLAG if self.extended else 0)

    def __str__(self) -> str:
        cid = f"{self.can_id:08X}" if self.extended else f"{self.can_id:03X}"
        return f"vcan{self.bus} {cid}#{self.data.hex().upper()}"


def encode(frames: list[Frame]) -> bytes:
    if not 0 < len(frames) <= MAX_FRAMES:
        raise ValueError(f"1..{MAX_FRAMES} frames per datagram")
    out = bytearray(_HDR.pack(MAGIC, VERSION, len(frames)))
    for f in frames:
        out += _FRAME.pack(f.wire_id(), f.bus, len(f.data), 0, 0, f.data.ljust(8, b"\0"))
    return bytes(out)


class Sender:
    """Send frames to devc-vcan on the QNX target."""

    def __init__(self, host: str, port: int = PORT) -> None:
        self.addr = (host, port)
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sent = 0

    def send(self, frames: list[Frame]) -> None:
        for i in range(0, len(frames), MAX_FRAMES):
            chunk = frames[i : i + MAX_FRAMES]
            self.sock.sendto(encode(chunk), self.addr)
            self.sent += len(chunk)

    def close(self) -> None:
        self.sock.close()


def parse_candump_line(line: str, bus_map: dict[str, int] | None = None) -> Frame | None:
    """Parse one line of `candump -l` log format:  (1700000000.123456) can0 123#DEADBEEF"""
    line = line.strip()
    if not line or not line.startswith("("):
        return None
    try:
        ts_s, iface, payload = line.split()[:3]
        can_s, _, data_s = payload.partition("#")
        if data_s.startswith("R"):  # remote frame: no data
            data_s = ""
        bus = (bus_map or {}).get(iface, BUS_CHASSIS)
        return Frame(
            can_id=int(can_s, 16),
            data=bytes.fromhex(data_s),
            bus=bus,
            extended=len(can_s) > 3,
            ts=float(ts_s.strip("()")),
        )
    except ValueError:
        return None
