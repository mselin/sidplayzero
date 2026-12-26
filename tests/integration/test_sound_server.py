# SPDX-License-Identifier: GPL-3.0-or-later
"""The sound server going away while a tune plays (SPEC-078, FIND-041), with a real one: PulseAudio, started
here with an output that is heard nowhere, killed, and started again.

`spz_tool sound-out` plays through the app's own sink and software backend. It reads `play`, `stop` and
`position` from its input, and prints a line for each and for whatever happens to the output (tool_sound.cpp).
"""

import os
import queue
import shutil
import signal
import subprocess
import tempfile
import threading
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TOOL = Path(os.environ.get("SPZ_SIM_BUILD", ROOT / "build" / "simulator")) / "src" / "spz_tool"
PATIENCE = 20     # seconds until an answer counts as never coming


class SoundServer(unittest.TestCase):
    def setUp(self):
        self.assertIsNotNone(shutil.which("pulseaudio"), "pulseaudio is not installed")
        self.home = tempfile.mkdtemp(prefix="spz-pulse-")
        self.addCleanup(shutil.rmtree, self.home, True)
        # A home and a socket of its own, so that nobody's real sound server is touched; and no ALSA, so
        # that PulseAudio is the only way out.
        self.env = {**os.environ, "HOME": self.home, "XDG_RUNTIME_DIR": self.home, "ALSA_CONFIG_PATH": "/dev/null"}
        for name in ("PULSE_SERVER", "PULSE_RUNTIME_PATH", "XDG_CONFIG_HOME"):
            self.env.pop(name, None)
        self.server = None
        self.addCleanup(self.kill_server)
        self.start_server()
        self.lines = queue.Queue()
        self.tool = subprocess.Popen([TOOL, "sound-out"], env=self.env, text=True, stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        self.addCleanup(self.end_tool)
        threading.Thread(target=lambda: [self.lines.put(line.strip()) for line in self.tool.stdout], daemon=True).start()

    def start_server(self):
        # norewinds: the output asks for sound little by little, as a sound card does, not two seconds at once.
        self.server = subprocess.Popen(
            ["pulseaudio", "-n", "--daemonize=no", "--exit-idle-time=-1", "--use-pid-file=no",
             "-L", "module-null-sink norewinds=1", "-L", "module-native-protocol-unix"],
            env=self.env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def kill_server(self):
        if self.server:
            self.server.send_signal(signal.SIGKILL)
            self.server.wait()
        self.server = None

    def end_tool(self):
        self.tool.kill()
        self.tool.wait()
        self.tool.stdin.close()
        self.tool.stdout.close()

    def ask(self, line):
        self.tool.stdin.write(line + "\n")
        self.tool.stdin.flush()

    def expect(self, wanted):
        try:
            self.assertEqual(self.lines.get(timeout=PATIENCE), wanted)
        except queue.Empty:
            self.fail(f"no answer in {PATIENCE} s, where '{wanted}' should have come")

    def play(self):
        """Starts the sound, once the server answers."""
        deadline = time.monotonic() + PATIENCE
        while subprocess.run(["pactl", "info"], env=self.env, capture_output=True).returncode != 0:
            self.assertLess(time.monotonic(), deadline, "the sound server did not start")
            time.sleep(0.05)
        self.ask("play")
        self.expect("output = playing PulseAudio")

    def position(self):
        self.ask("position")
        return int(self.lines.get(timeout=PATIENCE).removeprefix("position = "))

    def assert_plays_on(self):
        """Three seconds of sound are asked for, more than the ring buffer holds, so they were really taken."""
        start, deadline = self.position(), time.monotonic() + PATIENCE
        while self.position() < start + 3 * 48000:
            self.assertLess(time.monotonic(), deadline, "the sound does not go on")
            time.sleep(0.1)

    def assert_closes(self):
        self.tool.stdin.close()
        self.expect("output = closed")
        self.assertEqual(self.tool.wait(timeout=PATIENCE), 0)

    def test_server_comes_back(self):
        """SPEC-078 when the sound server is killed during a tune and starts again, the tune carries on, and the output closes"""
        self.play()
        self.assert_plays_on()
        self.kill_server()
        self.start_server()
        self.expect("output = lost")
        self.expect("output = back")
        self.assert_plays_on()
        self.assert_closes()

    def test_server_stays_away(self):
        """SPEC-078 when the sound server is killed during a tune and stays away, the output is given up, and plays again once it is back"""
        self.play()
        self.kill_server()
        self.expect("output = lost")
        self.expect("output = gone")
        self.start_server()
        self.play()
        self.assert_plays_on()
        self.assert_closes()

    def test_server_restarts_unheard(self):
        """SPEC-078 when the sound server is started anew while nothing plays, the next tune plays"""
        self.play()
        self.ask("stop")
        self.expect("output = stopped")
        self.kill_server()
        self.start_server()
        time.sleep(3)     # the backend has done whatever it does about it
        while not self.lines.empty():
            self.lines.get()
        self.play()
        self.assert_plays_on()
        self.assert_closes()


if __name__ == "__main__":
    unittest.main()
