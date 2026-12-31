#!/usr/bin/env python3
"""Refuses a release that would publish personal or development details.

  python3 scripts/check_release.py [REF ...]     # default: HEAD and all tags
  python3 scripts/check_release.py --dir FOLDER  # an unpacked release package, without git

With refs it reads everything a push would make public: the files of every commit reachable from the refs,
commit messages, author and committer addresses, and tags. A clean newest version is not enough,
because old commits stay readable. It can't see pull request texts, release notes or images: read those yourself.

Private words of your own (project names, people, hosts) go one per line into .release-private-words, which is
git-ignored so that the list itself is never published. Installed as a hook, it runs before every push:

  git config core.hooksPath .githooks

Exit code: 0 clean, 1 something found, 2 could not check.
"""
import argparse
from pathlib import Path
import re
import subprocess
import sys

PATTERNS = [
    ('AI session link', r'claude\.ai/(?:code|chat|artifact|share)/\S+|chatgpt\.com/(?:c|share|codex)/\S+|(?m:^Claude-Session:.*)'),
    ('home folder path', r'/(?:home|Users)/[A-Za-z0-9_.-]+/|[A-Za-z]:\\Users\\[^\\\s]+'),
    ('private network address', r'\b(?:192\.168|10\.\d{1,3}|172\.(?:1[6-9]|2\d|3[01]))\.\d{1,3}\.\d{1,3}\b'),
    ('private key', r'-----BEGIN [A-Z ]*PRIVATE KEY-----'),
    ('access token', r'\b(?:gh[pousr]_[A-Za-z0-9]{30,}|github_pat_\w{30,}|sk-[A-Za-z0-9_-]{20,}|AKIA[0-9A-Z]{16}|AIza[\w-]{35})'),
    ('email address', r'[A-Za-z0-9_.+-]+@[A-Za-z0-9-]+(?:\.[A-Za-z0-9-]+)*\.[A-Za-z]{2,}'),
]
# Addresses that identify nobody. "git@github.com" and the like are not addresses of people either.
SAFE_EMAIL = re.compile(r'(?:.*@users\.noreply\.github\.com|noreply@.*|git@.*|.*@example\.(?:com|org|net))\Z', re.I)
WORDS_FILE = '.release-private-words'


def private_words(folder):
    path = Path(folder) / WORDS_FILE
    if not path.exists():
        return []
    return [w.strip() for w in path.read_text(encoding='utf-8').splitlines() if w.strip() and not w.startswith('#')]


def scan(text, words=()):
    """[(kind, matched text)] in `text`, each once."""
    found = []
    for kind, pattern in PATTERNS:
        for m in re.finditer(pattern, text):
            if kind == 'email address' and SAFE_EMAIL.match(m.group()):
                continue
            found.append((kind, m.group().strip()))
    for word in words:
        if re.search(re.escape(word), text, re.I):
            found.append(('private word', word))
    return list(dict.fromkeys(found))


def git(repo, *args, data=None):
    return subprocess.run(['git', '-C', str(repo), *args], input=data, check=True, capture_output=True).stdout


def scan_refs(repo, refs):
    """Every object a push of `refs` would publish."""
    words = private_words(git(repo, 'rev-parse', '--show-toplevel').decode().strip())
    if git(repo, 'rev-parse', '--is-shallow-repository').strip() == b'true':
        raise ValueError('shallow clone: old commits are missing, so they cannot be checked')
    names = {}
    for line in git(repo, 'rev-list', '--objects', *refs).decode('utf-8', 'replace').splitlines():
        sha, _, path = line.partition(' ')
        names[sha] = path
    # rev-list leaves out a tag object's own text and tagger when the ref is given as its commit.
    for ref in refs:
        names.setdefault(git(repo, 'rev-parse', '--verify', ref).decode().strip(), ref)
    stream = git(repo, 'cat-file', '--batch', data='\n'.join(names).encode() + b'\n')
    hits, pos = [], 0
    while pos < len(stream):
        end = stream.index(b'\n', pos)
        sha, kind, size = stream[pos:end].decode().split()
        body = stream[end + 1:end + 1 + int(size)].decode('utf-8', 'replace')
        pos = end + 2 + int(size)
        where = f'{kind} {sha[:9]} {names.get(sha, "")}'.strip()
        if kind == 'tree':
            body = names.get(sha, '')
        elif kind == 'blob':
            body = f'{names.get(sha, "")}\n{body}'
        hits += [(where, *hit) for hit in scan(body, words)]
    return hits


def scan_folder(folder):
    words = private_words(Path.cwd())
    hits = []
    files = [p for p in sorted(Path(folder).rglob('*')) if p.is_file()]
    if not files:
        raise ValueError(f'no files in {folder}')
    for path in files:
        name = str(path.relative_to(folder))
        hits += [(name, *hit) for hit in scan(name + '\n' + path.read_bytes().decode('utf-8', 'replace'), words)]
    return hits


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('refs', nargs='*')
    parser.add_argument('--dir')
    parser.add_argument('--repo', default='.')
    args = parser.parse_args()
    try:
        if args.dir:
            hits = scan_folder(args.dir)
        else:
            tags = git(args.repo, 'tag').decode().split()
            hits = scan_refs(args.repo, args.refs or ['HEAD', *(f'refs/tags/{t}' for t in tags)])
    except (subprocess.CalledProcessError, ValueError, OSError) as error:
        print(f'could not check: {getattr(error, "stderr", None) or error}', file=sys.stderr)
        return 2
    for where, kind, text in hits:
        print(f'{where}: {kind}: {text[:120]}')
    print(f'NOT CLEAN: {len(hits)} finding(s), nothing should be published' if hits else 'clean')
    return 1 if hits else 0


if __name__ == '__main__':
    sys.exit(main())
