"""Unit tests for the host-side DBC codec and wire format:  python3 -m pytest host/tests"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from zgw.dbc import Database, Signal, e2e_checksum, e2e_protect  # noqa: E402
from zgw.target import DBC_PATH, load_routes  # noqa: E402
from zgw.wire import Frame, encode, parse_candump_line  # noqa: E402


def test_roundtrip_all_messages():
    db = Database(DBC_PATH)
    assert len(db.messages) == 19
    for msg in db.messages.values():
        values = {n: (s.minimum + s.maximum) / 2 for n, s in msg.signals.items()}
        decoded = msg.decode(msg.encode(values))
        for name, value in values.items():
            assert abs(decoded[name] - value) <= msg.signals[name].factor, (msg.name, name)


def test_signed_signal():
    db = Database(DBC_PATH)
    msg = db["EPS_Steering"]
    assert msg.decode(msg.encode({"SteeringAngle": -123.4}))["SteeringAngle"] == -123.4


def test_motorola_signal():
    sig = Signal("x", start=7, length=16, little_endian=False, signed=False,
                 factor=1, offset=0, minimum=0, maximum=65535, unit="")
    buf = bytearray(8)
    sig.encode_into(buf, 0x1234)
    assert buf[:2] == b"\x12\x34"
    assert sig.decode(bytes(buf)) == 0x1234


def test_e2e_matches_c_algorithm():
    data = e2e_protect(0x100, bytes(8), counter=5)
    assert data[6] & 0x0F == 5
    assert data[7] == e2e_checksum(0x100, data)
    # (0x00 + 0x01 + 5) ^ 0xFF
    assert data[7] == (0x06 ^ 0xFF)


def test_wire_and_candump():
    f = parse_candump_line("(1700000000.5) can1 18DAF110#0102")
    assert f.extended and f.can_id == 0x18DAF110 and f.data == b"\x01\x02" and f.bus == 0
    pkt = encode([Frame(0x123, b"\xAA", bus=1)])
    assert pkt[:4] == b"\x5A\x47\x01\x01" and len(pkt) == 4 + 16


def test_routes():
    routes = load_routes()
    assert routes[0x100]["domain"] == "safety" and routes[0x100]["dst"] == 2
    assert routes[0x310]["dst"] is None


if __name__ == "__main__":  # run without pytest:  python3 host/tests/test_dbc.py
    tests = [v for k, v in sorted(globals().items()) if k.startswith("test_")]
    for t in tests:
        t()
        print(f"ok   {t.__name__}")
    print(f"{len(tests)} passed")
