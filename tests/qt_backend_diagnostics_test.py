"""Verify what a failure report keeps and hides when the backend never links."""

import tempfile
import unittest

from qt_backend_diagnostics import backend_diagnostics
from qt_command_secrets import command_secrets


class QtBackendDiagnosticsTest(unittest.TestCase):
    def report(self, command, *lines):
        with tempfile.NamedTemporaryFile("w", suffix=".log") as stream:
            stream.write("\n".join(lines))
            stream.flush()
            return backend_diagnostics(stream.name, command_secrets(command, "mac.lan"))

    def test_the_reason_stays_and_every_address_goes(self):
        for command in (
            "ssh -p 2222 root@tablet.example.invalid /data/qt/backend",
            "ssh tablet.example.invalid /data/qt/backend",
            "/usr/bin/ssh -l root tablet.example.invalid /data/qt/backend",
            "ssh -vp 2222 -o BatchMode=yes tablet.example.invalid /data/qt/backend",
            "env TERM=dumb ssh ssh://root@tablet.example.invalid:2222 /data/qt/backend",
        ):
            with self.subTest(command=command):
                report = self.report(
                    command,
                    "map: cannot open /etc/taq102/vibra.desk.json",
                    "ssh: connect to host tablet.example.invalid port 2222: refused",
                    "desk: master 192.168.1.50 via mac.lan refused",
                )
                self.assertIn("map: cannot open /etc/taq102/vibra.desk.json", report)
                self.assertIn("connect to host <host> port 2222: refused", report)
                self.assertIn("master <ip> via <host> refused", report)
                for detail in ("tablet.example", "mac.lan", "192.168.1.50"):
                    self.assertNotIn(detail, report)

    def test_a_jump_host_is_hidden_too(self):
        report = self.report("ssh -J gate.example.invalid:22 tablet backend", "gate.example.invalid closed, tablet unreachable")
        self.assertEqual(report, "<host> closed, <host> unreachable")

    def test_silent_backend_says_so(self):
        self.assertEqual(self.report("backend"), "(backend wrote nothing to stderr)")


if __name__ == "__main__":
    unittest.main()
