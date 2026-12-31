import errno
import importlib.util
import json
import queue
import tempfile
import threading
import time
import unittest
from pathlib import Path
from unittest import mock
from urllib.error import HTTPError
from urllib.request import Request, urlopen

PANEL_PATH = Path(__file__).parents[1] / "tools" / "control_panel.py"
spec = importlib.util.spec_from_file_location("panel", PANEL_PATH)
panel = importlib.util.module_from_spec(spec)
spec.loader.exec_module(panel)


def status(mode="idle", event="status", **changes):
    return {
        "event": event,
        "ok": True,
        "firmware": panel.FIRMWARE,
        "protocol": 1,
        "pwm_ready": True,
        "mode": mode,
        "best": 10,
        **changes,
    }


class FakeDevice:
    """Stands in for /dev/helykopter. Reading waits for data, like in the driver."""

    def __init__(self):
        self.commands = []
        self.incoming = queue.Queue()
        self.error = None

    def write(self, value):
        if self.error:
            raise OSError(self.error, "fake error")
        self.commands.append(value.decode().strip())

    def read(self, size):
        data = self.incoming.get()
        if isinstance(data, Exception):
            raise data
        return data

    def send(self, event):
        self.incoming.put(json.dumps(event).encode() + b"\n")

    def close(self):
        self.incoming.put(ValueError("closed"))


def wait_for(condition):
    deadline = time.monotonic() + 2
    while not condition():
        if time.monotonic() > deadline:
            raise AssertionError("condition not met in time")
        time.sleep(0.005)


class PanelTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.bridge = panel.Bridge(Path(self.temp.name))
        self.fake = FakeDevice()
        with self.bridge.lock:
            self.bridge.device = self.fake
            self.bridge.state = status()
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
        self.assertEqual(self.fake.commands[-1], "SET 127 63 63 81 1")

    def test_other_tab_cannot_control(self):
        session = self.arm()
        with self.assertRaises(ValueError):
            self.control(session, owner="second-tab")
        self.assert_no_control_sent()

    def test_host_timeout(self):
        self.arm()
        with self.bridge.lock:
            self.bridge.last_control -= 1
        wait_for(lambda: self.fake.commands)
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
        with self.assertRaises(ValueError):
            self.bridge.disconnect()
        self.assertIsNone(self.bridge.device)
        self.assertEqual(self.bridge.state, {})
        self.assertEqual(self.bridge.session, 0)

    def connect(self):
        """Connects a new fake device through the same code as the real one."""
        device = FakeDevice()
        device.send(status())
        with mock.patch.object(panel, "open_device", return_value=device):
            self.assertTrue(self.bridge.connect()["connected"])
        return device

    def refuse(self, session, error, **changes):
        self.fake.error = error
        original = self.bridge.stop

        def stop():
            self.fake.error = None  # The driver never refuses STOP.
            original()

        with mock.patch.object(self.bridge, "stop", stop):
            with self.assertRaises(ValueError) as raised:
                self.control(session, **changes)
        return str(raised.exception)

    def test_arm_sends_nothing(self):
        self.arm()
        self.assertEqual(self.fake.commands, [])

    def test_ir_test(self):
        self.bridge.action("test", {"helicopter_off": True})
        self.assertEqual(self.fake.commands, ["TEST"])
        with self.assertRaises(ValueError):
            self.arm()

    def test_connect_sends_only_stop(self):
        device = self.connect()
        self.assertEqual(device.commands, ["STOP"])

    def test_open_errors_are_explained(self):
        for code, message in panel.OPEN_ERRORS.items():
            broken = mock.Mock()
            broken.open.side_effect = OSError(code, "fake error")
            with mock.patch.object(panel, "DEVICE", broken):
                with self.assertRaises(ValueError) as raised:
                    self.bridge.connect()
            self.assertEqual(str(raised.exception), message)
            self.assertFalse(self.bridge.snapshot()["connected"])

    def test_lost_board_ends_connection(self):
        device = self.connect()
        self.arm()
        device.incoming.put(OSError(errno.ENODEV, "No such device"))
        wait_for(lambda: self.bridge.device is None)
        self.assertEqual(self.bridge.session, 0)
        self.assertFalse(self.bridge.snapshot()["connected"])
        self.connect()

    def test_broken_lines_are_skipped(self):
        device = self.connect()
        device.incoming.put(b"\0\0\0secutive\":0}\n{\"event\":\"sta")
        device.incoming.put(b"tus\"}\n[1]\n")
        device.send(status(best=3))
        wait_for(lambda: self.bridge.state.get("best") == 3)

    def test_refused_command_stops_but_stays_connected(self):
        for code, message in panel.REFUSALS.items():
            with self.bridge.lock:
                self.bridge.ready_at = 0
            self.assertEqual(self.refuse(self.arm(), code), message)
            self.assertEqual(self.fake.commands[-1], "STOP")
            self.assertEqual(self.bridge.session, 0)
            self.assertTrue(self.bridge.snapshot()["connected"])

    def test_no_restart_before_driver_is_ready(self):
        self.control(self.arm())
        self.bridge.stop()
        self.assertEqual(self.bridge.snapshot()["device"]["mode"], "stopping")
        with self.assertRaises(ValueError):
            self.arm()
        with self.bridge.lock:
            self.bridge.ready_at -= panel.STOP_REST
        self.assertEqual(self.bridge.snapshot()["device"]["mode"], "idle")
        self.arm()

    def test_stop_without_control_needs_no_rest(self):
        self.arm()
        self.bridge.stop()
        self.arm()

    def test_session_ends_with_the_esp32(self):
        for ending in (
            status("stopping", reason="watchdog"),
            status("idle", event="ready", reason="boot"),
            status("idle", event="ack", ok=False),
        ):
            with self.bridge.lock:
                self.bridge.ready_at = 0
                self.control(self.arm())
                self.bridge.handle_event(status("idle"))  # Sent before our SET.
                self.assertNotEqual(self.bridge.session, 0)
                self.bridge.handle_event(status("control"))
                self.assertNotEqual(self.bridge.session, 0)
                self.bridge.handle_event(ending)
                self.assertEqual(self.bridge.session, 0)
                self.assertEqual(self.fake.commands[-1], "STOP")
                self.bridge.state = status()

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
