import importlib.util
import tempfile
import threading
import time
import unittest
from pathlib import Path
from urllib.error import HTTPError
from urllib.request import Request, urlopen

PANEL_PATH = Path(__file__).parents[1] / "tools" / "control_panel.py"
spec = importlib.util.spec_from_file_location("panel", PANEL_PATH)
panel = importlib.util.module_from_spec(spec)
spec.loader.exec_module(panel)


class FakeSerial:
    def __init__(self):
        self.commands = []
        self.in_waiting = 0

    def write(self, value):
        self.commands.append(value.decode().strip())

    def read(self, size):
        return b""

    def close(self):
        pass


class PanelTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.bridge = panel.Bridge(Path(self.temp.name))
        self.fake = FakeSerial()
        with self.bridge.lock:
            self.bridge.device = self.fake
            self.bridge.state = {
                "firmware": panel.FIRMWARE,
                "protocol": 1,
                "pwm_ready": True,
                "mode": "idle",
                "best": 10,
            }
            self.bridge.last_seen = time.monotonic()

    def tearDown(self):
        self.bridge.close()
        self.temp.cleanup()

    def arm(self):
        request = {"owner": "test-client", "controls_enabled": True}
        return self.bridge.action("arm", request)["session"]

    def control(self, session, **changes):
        request = {
            "owner": "test-client",
            "session": session,
            "sequence": 1,
            "throttle": 10,
            "yaw": 63,
            "pitch": 63,
            "trim": 81,
            "channel": 1,
        }
        return self.bridge.action("control", {**request, **changes})

    def assert_no_control_sent(self):
        self.assertFalse(any(c.startswith("SET") for c in self.fake.commands))

    def test_no_automatic_emission(self):
        time.sleep(0.06)
        self.assertEqual(self.fake.commands, [])

    def test_arm_requires_enabled_controls(self):
        with self.assertRaises(ValueError):
            self.bridge.action(
                "arm", {"owner": "test-client", "controls_enabled": False}
            )
        self.assertEqual(self.fake.commands, [])

    def test_stop_rejects_inflight_control(self):
        self.bridge.state["best"] = 0  # The IR receiver is optional.
        session = self.arm()
        self.bridge.stop()
        with self.assertRaises(ValueError):
            self.control(session)
        self.assertEqual(self.fake.commands[-1], "STOP")
        self.assert_no_control_sent()

    def test_invalid_control_stops(self):
        session = self.arm()
        with self.assertRaises(ValueError):
            self.control(session, throttle=128)
        self.assertEqual(self.fake.commands[-1], "STOP")

    def test_full_throttle(self):
        session = self.arm()
        self.control(session, throttle=127)
        self.assertEqual(self.fake.commands[-1], f"SET {session} 1 127 63 63 81 1")

    def test_other_tab_cannot_control(self):
        session = self.arm()
        with self.assertRaises(ValueError):
            self.control(session, owner="second-tab")
        self.assert_no_control_sent()

    def test_host_timeout(self):
        self.arm()
        with self.bridge.lock:
            self.bridge.last_control -= 1
        time.sleep(0.06)
        self.assertEqual(self.fake.commands[-1], "STOP")
        self.assertEqual(self.bridge.session, 0)

    def test_duplicate_sequence(self):
        session = self.arm()
        self.control(session)
        with self.assertRaises(ValueError):
            self.control(session)
        self.assertEqual(self.fake.commands[-1], "STOP")

    def test_disconnect_resets_state_when_stop_fails(self):
        def broken_write(value):
            raise OSError("usb gone")

        self.fake.write = broken_write
        with self.bridge.lock:
            self.bridge.port = "/dev/ttyUSB0"
        with self.assertRaises(ValueError):
            self.bridge.disconnect()
        self.assertIsNone(self.bridge.device)
        self.assertIsNone(self.bridge.port)
        self.assertEqual(self.bridge.state, {})
        self.assertEqual(self.bridge.session, 0)

    def test_foreign_origin_rejected(self):
        server = panel.ThreadingHTTPServer(
            ("127.0.0.1", 0), panel.BaseHTTPRequestHandler
        )
        port = server.server_port
        server.RequestHandlerClass = panel.make_handler(self.bridge, "secret", port)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            request = Request(
                f"http://127.0.0.1:{port}/api/test",
                data=b'{"helicopter_off":true}',
                headers={
                    "Origin": "https://foreign.example",
                    "X-Control-Token": "secret",
                    "Content-Type": "application/json",
                },
            )
            with self.assertRaises(HTTPError) as error:
                urlopen(request)
            self.assertEqual(error.exception.code, 403)
            self.assertEqual(self.fake.commands, [])
        finally:
            server.shutdown()
            server.server_close()


if __name__ == "__main__":
    unittest.main()
