import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / 'scripts/check_release.py'
SAFE = '1+someone@users.noreply.github.com'
# Put together here so that this file passes the check itself.
LINK = 'https://claude.ai/' + 'code/session_x1'
PERSON = 'someone' + '@' + 'mail.test'
HOME = '/home/' + 'someone/project'


class CheckReleaseTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.repo = Path(self.tmp.name) / 'repo'
        self.repo.mkdir()
        self.git('init', '-q', '-b', 'main')
        self.commit('start', {'a.txt': 'hello'})

    def git(self, *args, email=SAFE):
        env = dict(os.environ, GIT_AUTHOR_NAME='n', GIT_COMMITTER_NAME='n', GIT_AUTHOR_EMAIL=email, GIT_COMMITTER_EMAIL=email)
        subprocess.run(['git', '-C', str(self.repo), *args], check=True, capture_output=True, env=env)

    def commit(self, message, files, email=SAFE):
        for name, text in files.items():
            (self.repo / name).write_text(text)
        self.git('add', '-A')
        self.git('commit', '-q', '-m', message, email=email)

    def check(self, *args):
        return subprocess.run([sys.executable, str(SCRIPT), '--repo', str(self.repo), *args], capture_output=True, text=True)

    def assert_found(self, kind):
        done = self.check()
        self.assertEqual(done.returncode, 1, done.stdout + done.stderr)
        self.assertIn(kind, done.stdout)

    def test_clean_history_passes(self):
        self.git('tag', '-a', 'v1', '-m', 'one')
        done = self.check()
        self.assertEqual((done.returncode, done.stdout.strip()), (0, 'clean'), done.stderr)

    def test_file_removed_later_is_still_found(self):
        self.commit('oops', {'b.txt': f'cd {HOME}'})
        (self.repo / 'b.txt').unlink()
        self.commit('remove it', {})
        self.assert_found('home folder path')

    def test_commit_message_link(self):
        self.commit(f'work\n\nClaude-Session: {LINK}', {'c.txt': 'c'})
        self.assert_found('AI session link')

    def test_personal_address_of_an_author(self):
        self.commit('work', {'c.txt': 'c'}, email=PERSON)
        self.assert_found('email address')

    def test_personal_address_of_a_tagger(self):
        self.git('tag', '-a', 'v1', '-m', 'one', email=PERSON)
        self.assert_found('email address')

    def test_own_words_are_found_and_their_list_stays_local(self):
        self.commit('work', {'c.txt': 'about SecretGame'})
        (self.repo / '.release-private-words').write_text('# names\nsecretgame\n')
        self.assert_found('private word')
        self.assertIn('.release-private-words', (ROOT / '.gitignore').read_text().split())

    def test_unknown_ref_is_not_reported_as_clean(self):
        self.assertEqual(self.check('nothing-here').returncode, 2)

    def test_package_folder(self):
        package = Path(self.tmp.name) / 'package'
        package.mkdir()
        (package / 'game').write_bytes(b'\x7fELF\x00\xff' + HOME.encode() + b'\x00')
        self.assertEqual(self.check('--dir', str(package)).returncode, 1)
        (package / 'game').write_bytes(b'\x7fELF\x00\xff')
        self.assertEqual(self.check('--dir', str(package)).returncode, 0)

    def test_hook_stops_a_push(self):
        remote = Path(self.tmp.name) / 'remote.git'
        subprocess.run(['git', 'init', '-q', '--bare', str(remote)], check=True)
        (self.repo / 'scripts').mkdir()
        (self.repo / 'scripts/check_release.py').write_text(SCRIPT.read_text())
        self.git('config', 'core.hooksPath', str(ROOT / '.githooks'))
        self.commit('add the check', {})
        self.git('push', '-q', str(remote), 'main')
        self.git('push', '-q', str(remote), 'main:extra')
        self.git('push', '-q', str(remote), ':extra')
        self.commit(f'see {LINK}', {'d.txt': 'd'})
        with self.assertRaises(subprocess.CalledProcessError):
            self.git('push', '-q', str(remote), 'main')


if __name__ == '__main__':
    unittest.main()
