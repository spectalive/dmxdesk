"""Verify the integration check's map argument and its failure report."""

import shlex
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

SCRIPT = Path(__file__).with_name("qt_pipe_integration.py")
BACKEND = """
import sys
print("argv " + " ".join(sys.argv[1:]), file=sys.stderr)
print("map: cannot open " + sys.argv[sys.argv.index("--map") + 1], file=sys.stderr)
sys.exit(1)
"""


class QtPipeIntegrationTest(unittest.TestCase):
    def run_check(self, *extra):
        with tempfile.TemporaryDirectory() as temp:
            backend = Path(temp) / "backend.py"
            backend.write_text(BACKEND)
            command = f"{shlex.quote(sys.executable)} {shlex.quote(str(backend))}"
            return subprocess.run(
                [sys.executable, str(SCRIPT), "--connect-host", "127.0.0.1",
                 "--backend-command", command, *extra],
                capture_output=True, text=True, timeout=20,
            )

    def test_map_is_required(self):
        result = self.run_check()
        self.assertEqual(result.returncode, 2)
        self.assertIn("--map", result.stderr)

    def test_unlinked_backend_reports_redacted_diagnostics(self):
        result = self.run_check("--map", "/usr/share/dmxdesk/vibra.desk.json")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("desk did not link to the mock master", result.stderr)
        self.assertIn("--map /usr/share/dmxdesk/vibra.desk.json", result.stderr)
        self.assertIn("map: cannot open /usr/share/dmxdesk/vibra.desk.json", result.stderr)
        self.assertIn("--host <host>", result.stderr)
        self.assertNotIn("127.0.0.1", result.stderr)


if __name__ == "__main__":
    unittest.main()
