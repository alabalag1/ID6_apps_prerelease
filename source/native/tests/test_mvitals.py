"""mvitals-qnx end to end on a simulated HSFZ gateway that answers with the G30's own idle replies (2026-11-27)."""
from pathlib import Path
import socket
import struct
import subprocess
import threading
import unittest

from test_transport import exact, frame

BUILD = Path(__file__).resolve().parents[1] / "build"
# (ecu, request) -> positive reply payload, from airplay-mirror/hu/apps-20261127-2037/{dme,dme-misfire,egs}.jsonl
CAR = {
    ("12", "224201"): "5e76", ("12", "22580b"): "5780", ("12", "224ab0"): "5e73", ("12", "22480c"): "030f",
    ("12", "225813"): "18", ("12", "2256d7"): "1381", ("12", "010e"): "7e", ("12", "22580f"): "67",
    ("12", "22586f"): "09fe", ("18", "22da12"): "0065", ("12", "225889"): "1012", ("12", "0105"): "8d",
    ("12", "015c"): "85",
    ("12", "06a2"): "0b2400020000ffffa20c2400000000ffff", ("12", "06a3"): "0b2400040000ffffa30c2400000000ffff",
    ("12", "06a4"): "0b2400050000ffffa40c2400010000ffff", ("12", "06a5"): "0b2400020000ffffa50c2400000000ffff",
}
NAMES = ["baro", "boost_act", "boost_tgt", "load_req", "load_act", "rail", "timing", "iat", "oil_p", "gearbox",
         "lambda", "coolant", "oil_t", "mis1", "mis2", "mis3", "mis4"]
FRAME = struct.Struct("<%dQ%dd2I" % (len(NAMES), len(NAMES)))


class MVitalsWorkerTest(unittest.TestCase):
    def test_car_replies_decode_into_the_frame(self):
        asked = []
        with socket.socket() as listener, socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as plugin:
            plugin.bind(("127.0.0.1", 42620))
            plugin.settimeout(5)
            listener.bind(("127.0.0.1", 0))
            listener.listen()
            listener.settimeout(5)

            def gateway():   # the worker gives the lease back and reconnects, so serve every connection
                try:
                    while True:
                        conn = listener.accept()[0]
                        with conn:
                            conn.settimeout(5)
                            while True:
                                try:
                                    size, control = struct.unpack(">IH", exact(conn, 6))
                                except (EOFError, OSError):
                                    break
                                body = exact(conn, size)
                                ecu, request = body[1:2].hex(), body[2:].hex()
                                asked.append((ecu, request))
                                answer = CAR.get((ecu, request))
                                reply = (bytes([body[2] + 0x40]) + body[3:] + bytes.fromhex(answer)) if answer \
                                    else bytes([0x7f, body[2], 0x31])
                                conn.sendall(frame(1, bytes.fromhex(ecu + "f4") + reply))
                except OSError:
                    pass

            threading.Thread(target=gateway, daemon=True).start()
            subprocess.run([BUILD / "mvitals", "--host", "127.0.0.1", "--port", str(listener.getsockname()[1]),
                            "--page", "2", "--cycles", "60"], check=True, timeout=20)
            last = None
            plugin.settimeout(0.5)
            try:
                while True:
                    last = plugin.recv(1024)
            except socket.timeout:
                pass
            except BlockingIOError:
                pass
        self.assertIsNotNone(last)
        self.assertEqual(len(last), FRAME.size)
        fields = FRAME.unpack(last)
        n = len(NAMES)
        samples, values, link, page = fields[:n], dict(zip(NAMES, fields[n:2 * n])), fields[-2], fields[-1]
        self.assertEqual((link, page), (1, 2))   # HSFZ, Fuel & ignition
        self.assertTrue(all(samples), [name for name, s in zip(NAMES, samples) if not s])
        expected = {"baro": 94.46, "boost_act": 87.5, "boost_tgt": 94.45, "load_req": 18.35, "load_act": 18.0,
                    "rail": 99.86, "timing": -1, "iat": 29.25, "oil_p": 2.558, "gearbox": 53, "lambda": 1.0044,
                    "coolant": 101, "oil_t": 93, "mis1": 0, "mis2": 0, "mis3": 1, "mis4": 0}
        for name, value in expected.items():
            self.assertAlmostEqual(values[name], value, delta=0.01, msg=name)
        self.assertIn(("18", "22da12"), asked)   # gearbox from the EGS on HSFZ
        # the page on screen is read most: every Fuel & ignition value more often than the Thermals ones
        self.assertGreater(asked.count(("12", "22580b")), asked.count(("12", "22580f")))


if __name__ == "__main__":
    unittest.main()
