"""Minimal DBC reader with encode/decode (Intel and Motorola byte order).

Enough for the project's demo database and typical vehicle DBCs - no external
dependencies, so the host tools run on a bare Python 3.10+.
"""
from __future__ import annotations

import re
from dataclasses import dataclass, field
from pathlib import Path

_BO = re.compile(r"^BO_\s+(\d+)\s+(\w+)\s*:\s*(\d+)\s+(\w+)")
_SG = re.compile(
    r"^\s*SG_\s+(\w+)\s*(\w*)\s*:\s*(\d+)\|(\d+)@([01])([+-])\s*"
    r"\(([^,]+),([^)]+)\)\s*\[([^|]*)\|([^\]]*)\]\s*\"([^\"]*)\""
)
_VAL = re.compile(r"^VAL_\s+(\d+)\s+(\w+)\s+(.*);")

E2E_COUNTER_BYTE = 6
E2E_CHECKSUM_BYTE = 7


@dataclass
class Signal:
    name: str
    start: int
    length: int
    little_endian: bool
    signed: bool
    factor: float
    offset: float
    minimum: float
    maximum: float
    unit: str
    choices: dict[int, str] = field(default_factory=dict)

    def _bit_positions(self) -> list[int]:
        """Bit positions from LSB to MSB of the raw value."""
        if self.little_endian:
            return list(range(self.start, self.start + self.length))
        pos, msb_first = self.start, []
        for _ in range(self.length):
            msb_first.append(pos)
            pos = pos + 15 if pos % 8 == 0 else pos - 1
        return msb_first[::-1]

    def decode_raw(self, data: bytes) -> int:
        raw = 0
        for i, pos in enumerate(self._bit_positions()):
            if pos // 8 < len(data) and data[pos // 8] >> (pos % 8) & 1:
                raw |= 1 << i
        if self.signed and raw & (1 << (self.length - 1)):
            raw -= 1 << self.length
        return raw

    def decode(self, data: bytes) -> float:
        return self.decode_raw(data) * self.factor + self.offset

    def encode_into(self, buf: bytearray, value: float) -> None:
        value = min(max(value, self.minimum), self.maximum) if self.maximum > self.minimum else value
        raw = int(round((value - self.offset) / self.factor))
        raw &= (1 << self.length) - 1
        for i, pos in enumerate(self._bit_positions()):
            byte, bit = divmod(pos, 8)
            if raw >> i & 1:
                buf[byte] |= 1 << bit
            else:
                buf[byte] &= ~(1 << bit) & 0xFF


@dataclass
class Message:
    frame_id: int
    name: str
    length: int
    sender: str
    signals: dict[str, Signal] = field(default_factory=dict)

    def encode(self, values: dict[str, float]) -> bytes:
        buf = bytearray(self.length)
        for name, value in values.items():
            self.signals[name].encode_into(buf, value)
        return bytes(buf)

    def decode(self, data: bytes) -> dict[str, float]:
        return {n: s.decode(data) for n, s in self.signals.items()}


class Database:
    def __init__(self, path: str | Path) -> None:
        self.messages: dict[int, Message] = {}
        self.by_name: dict[str, Message] = {}
        current: Message | None = None
        for line in Path(path).read_text(encoding="utf-8", errors="replace").splitlines():
            if m := _BO.match(line):
                fid = int(m.group(1)) & 0x1FFFFFFF  # strip DBC's extended-id flag
                current = Message(fid, m.group(2), int(m.group(3)), m.group(4))
                self.messages[fid] = current
                self.by_name[current.name] = current
            elif (m := _SG.match(line)) and current is not None:
                sig = Signal(
                    name=m.group(1),
                    start=int(m.group(3)),
                    length=int(m.group(4)),
                    little_endian=m.group(5) == "1",
                    signed=m.group(6) == "-",
                    factor=float(m.group(7)),
                    offset=float(m.group(8)),
                    minimum=float(m.group(9) or 0),
                    maximum=float(m.group(10) or 0),
                    unit=m.group(11),
                )
                current.signals[sig.name] = sig
            elif m := _VAL.match(line):
                msg = self.messages.get(int(m.group(1)) & 0x1FFFFFFF)
                if msg and m.group(2) in msg.signals:
                    pairs = re.findall(r'(\d+)\s+"([^"]*)"', m.group(3))
                    msg.signals[m.group(2)].choices = {int(k): v for k, v in pairs}

    def __getitem__(self, name: str) -> Message:
        return self.by_name[name]


def e2e_checksum(frame_id: int, data: bytes) -> int:
    """Same algorithm as zgw_e2e_checksum() in src/common/include/zgw/can.h."""
    s = (frame_id & 0xFF) + (frame_id >> 8 & 0xFF) + sum(data[:7])
    return (s & 0xFF) ^ 0xFF


def e2e_protect(frame_id: int, data: bytes, counter: int) -> bytes:
    buf = bytearray(data.ljust(8, b"\0"))
    buf[E2E_COUNTER_BYTE] = (buf[E2E_COUNTER_BYTE] & 0xF0) | (counter & 0x0F)
    buf[E2E_CHECKSUM_BYTE] = e2e_checksum(frame_id, bytes(buf))
    return bytes(buf)
