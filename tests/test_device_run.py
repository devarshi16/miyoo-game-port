import os
from pathlib import Path
import subprocess
import tempfile
import time
import unittest

SCRIPT = Path(__file__).resolve().parents[1] / 'scripts/device_run.sh'
FREQ = 'sys/devices/system/cpu/cpu0/cpufreq'


class DeviceRunTests(unittest.TestCase):
    """A fake device: frequency files, a framebuffer, cpuclock, and pidof/killall that log their calls."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        for d in (FREQ, 'dev', 'mnt/SDCARD/.tmp_update/bin', 'shims', 'work'):
            (self.root / d).mkdir(parents=True)
        self.work = self.root / 'work'
        self.normal = {'scaling_max_freq': '1200000', 'scaling_min_freq': '400000', 'scaling_governor': 'ondemand'}
        for name, value in self.normal.items():
            (self.root / FREQ / name).write_text(value + '\n')
        (self.root / 'dev/fb0').write_bytes(b'menu picture')
        self.shim('mnt/SDCARD/.tmp_update/bin/cpuclock',
                  '[ $# -gt 0 ] || { cat "$MIYOO_ROOT/clock"; exit; }\necho "$1" > "$MIYOO_ROOT/clock"\n'
                  'for f in max min; do echo ${1}000 > "$MIYOO_ROOT/%s/scaling_${f}_freq"; done\n'
                  'echo userspace > "$MIYOO_ROOT/%s/scaling_governor"' % (FREQ, FREQ))
        (self.root / 'clock').write_text('1200\n')
        self.shim('shims/pidof', '[ "$1" = MainUI ] || [ "$1" = "${BUSY:-}" ]')
        self.shim('shims/killall', 'echo "$*" >> "$MIYOO_ROOT/calls"')
        self.env = dict(os.environ, MIYOO_ROOT=str(self.root), PATH=f"{self.root}/shims:{os.environ['PATH']}")

    def shim(self, name, body):
        path = self.root / name
        path.write_text('#!/bin/sh\n' + body + '\n')
        path.chmod(0o755)

    def call(self, *args, **env):
        return subprocess.run(['sh', str(SCRIPT), *map(str, args)], env={**self.env, **env}, capture_output=True, text=True, timeout=20)

    def assert_restored(self):
        for name, value in self.normal.items():
            self.assertEqual((self.root / FREQ / name).read_text().strip(), value)
        self.assertEqual((self.root / 'dev/fb0').read_bytes(), b'menu picture')
        self.assertEqual((self.root / 'calls').read_text().split('\n')[:2], ['-STOP MainUI', '-CONT MainUI'])
        self.assertFalse((self.work / 'screen.save').exists())

    def finish(self):
        for _ in range(100):
            if (self.work / 'run.done').exists():
                return
            time.sleep(0.1)
        self.fail('detached run never finished')

    def test_runs_at_the_clock_and_restores(self):
        seen = 'cat "$MIYOO_ROOT/%s/scaling_max_freq"; echo game > "$MIYOO_ROOT/dev/fb0"; pwd' % FREQ
        done = self.call('run', 1500, self.work, 'sh', '-c', seen)
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertIn('running at 1500 MHz', done.stdout)
        self.assertIn('1500000', done.stdout)
        self.assertIn(str(self.work), done.stdout)
        self.assert_restored()

    def test_failure_keeps_its_exit_code_and_restores(self):
        self.assertEqual(self.call('run', 1500, self.work, 'sh', '-c', 'exit 7').returncode, 7)
        self.assert_restored()

    def test_interrupted_run_restores_and_stops_the_game(self):
        p = subprocess.Popen(['sh', str(SCRIPT), 'run', '1500', str(self.work), 'sh', '-c', 'echo $$ > pid; exec sleep 30'], env=self.env,
                             stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        for _ in range(100):
            if (self.work / 'pid').exists() and (self.work / 'pid').read_text().strip():
                break
            time.sleep(0.05)
        p.terminate()
        self.assertEqual(p.wait(timeout=10), 130)
        self.assert_restored()
        with self.assertRaises(ProcessLookupError):
            os.kill(int((self.work / 'pid').read_text()), 0)

    def test_detached_run_reports_running_then_result(self):
        self.assertEqual(self.call('start', 1500, self.work, 'sh', '-c', 'sleep 1; echo "two  words"; exit 4').returncode, 0)
        self.assertEqual(self.call('result', self.work).returncode, 2)
        self.assertEqual(self.call('start', 1500, self.work, 'true').returncode, 3)
        self.finish()
        result = self.call('result', self.work)
        self.assertEqual(result.returncode, 1)
        self.assertIn('two  words', result.stdout)
        self.assertIn('exit code 4', result.stdout)
        self.assert_restored()

    def test_busy_device_is_left_alone(self):
        self.assertEqual(self.call('run', 1500, self.work, 'true', BUSY='retroarch').returncode, 3)
        self.assertFalse((self.root / 'calls').exists())
        self.assertEqual((self.root / FREQ / 'scaling_governor').read_text().strip(), 'ondemand')

    def test_stock_clock_is_not_touched(self):
        self.assertEqual(self.call('run', 'stock', self.work, 'true').returncode, 0)
        self.assert_restored()


if __name__ == '__main__':
    unittest.main()
