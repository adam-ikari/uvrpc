#!/usr/bin/env python3
"""Check that the API reference index lists exactly what the public headers
declare.

The headers under include/ are the source of truth. The index page has one
table row per function, starting with its name in backticks:

    | `uvrpc_server_create` | stable | ... |

This reports any declared function missing from the index and any indexed
function the headers no longer declare, so the index cannot drift from the
code. Run from anywhere; exit code 1 means a mismatch.
"""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HEADERS = sorted((ROOT / 'include').glob('*.h'))
INDEX = ROOT / 'docs' / 'api-reference' / 'index.md'
# A public function nobody exercises is a hole in the suite, so every declared
# name has to appear somewhere in these trees.
USAGE_DIRS = ('tests', 'examples', 'benchmark')
USAGE_SUFFIXES = {'.c', '.cc', '.cpp', '.h', '.hpp', '.sh', '.py'}

# Declarations are matched per `;`-terminated statement, after comments and
# preprocessor lines are gone: many span several lines. A typedef is skipped
# because a function-pointer typedef names its type inside `(*name)`.
DECL = re.compile(r'^[A-Za-z_][A-Za-z0-9_ \t\*]*?\b([A-Za-z_]\w*)\s*\([^;]*\)$')
ROW = re.compile(r'^\|\s*`([A-Za-z_]\w*)`\s*\|\s*([a-z]+)\s*\|')


def declared_functions():
    found = {}
    for header in HEADERS:
        text = header.read_text(encoding='utf-8')
        text = re.sub(r'/\*.*?\*/', ' ', text, flags=re.S)
        text = re.sub(r'//[^\n]*', ' ', text)
        text = re.sub(r'^[ \t]*#[^\n]*', ' ', text, flags=re.M)
        text = text.replace('extern "C" {', ' ').replace('extern "C"', ' ')
        for statement in text.split(';'):
            statement = ' '.join(statement.split())
            if not statement or statement.startswith('typedef'):
                continue
            statement = statement.lstrip('{} ')
            match = DECL.match(statement)
            if match:
                found[match.group(1)] = header.name
    return found


def usage_text():
    parts = []
    for directory in USAGE_DIRS:
        base = ROOT / directory
        if not base.exists():
            continue
        for path in base.rglob('*'):
            if path.is_file() and path.suffix in USAGE_SUFFIXES:
                parts.append(path.read_text(encoding='utf-8', errors='ignore'))
    return '\n'.join(parts)


def unexercised(declared):
    text = usage_text()
    return sorted(name for name in declared
                  if not re.search(r'\b' + re.escape(name) + r'\b', text))


def indexed_functions():
    if not INDEX.exists():
        return {}
    found = {}
    for line in INDEX.read_text(encoding='utf-8').splitlines():
        match = ROW.match(line.strip())
        if match:
            found[match.group(1)] = True
    return found


def main():
    declared = declared_functions()
    indexed = indexed_functions()

    missing = sorted(set(declared) - set(indexed))
    stale = sorted(set(indexed) - set(declared))

    # The status column is a claim too. TLS is a deferred area by project
    # decision, so every TLS function has to say experimental; anything else
    # must at least be one of the two words.
    unexercised_names = unexercised(declared)
    for name in unexercised_names:
        print('declared but never used by tests/examples/benchmark: {} ({})'
              .format(name, declared[name]))

    status_problems = 0
    if INDEX.exists():
        for line in INDEX.read_text(encoding='utf-8').splitlines():
            match = ROW.match(line.strip())
            if not match:
                continue
            name, status = match.group(1), match.group(2)
            if status not in ('stable', 'experimental'):
                print('unknown status {!r}: {}'.format(status, name))
                status_problems += 1
            elif 'tls' in name and status != 'experimental':
                print('TLS function marked {!r}: {}'.format(status, name))
                status_problems += 1

    for name in missing:
        print('missing from the index: {} ({})'.format(name, declared[name]))
    for name in stale:
        print('indexed but not declared: {}'.format(name))

    print('{} declared, {} indexed, {} missing, {} stale, {} status problem(s), '
          '{} unexercised'
          .format(len(declared), len(indexed), len(missing), len(stale),
                  status_problems, len(unexercised_names)))
    return 1 if missing or stale or status_problems or unexercised_names else 0


if __name__ == '__main__':
    sys.exit(main())
