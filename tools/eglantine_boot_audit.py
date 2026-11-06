#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the inkypaint contributors
"""Inventory Eglantine boot calls without copying log payloads or credentials into the report."""
import argparse
import collections
import json
from pathlib import Path
import re

LINE = re.compile(r'^\[\s*([\d.]+)\]\s+(\S+)\s+<(\w+)>\s+(.+?):(\d+):([^:]+):\s*(.*)')
COMMAND = re.compile(r'InfoType\s+\d+|TIPC\s+\d+|nx2:[\w:]+|cmd(?:=|\s+)\d+')


def audit(path, seconds):
    methods = collections.Counter()
    commands = collections.Counter()
    events = 0
    build = None
    with path.open(errors='replace') as stream:
        for line in stream:
            match = LINE.match(line)
            if not match:
                continue
            stamp, category, level, source, location, method, message = match.groups()
            if float(stamp) > seconds:
                break
            if build is None and message.startswith('Eglantine Version:'):
                build = message.removeprefix('Eglantine Version:').strip()
            if not category.startswith(('Service', 'Kernel.SVC')):
                continue
            events += 1
            methods[(category, source, method)] += 1
            if 'STUBBED' in message or 'nx2' in message.lower():
                identities = tuple(COMMAND.findall(message))
                commands[(category, source, method, identities, 'STUBBED' in message)] += 1
    return {
        'reference_build': build,
        'cutoff_seconds': seconds,
        'events': events,
        'methods': [dict(category=c, source=s, method=m, count=n)
                    for (c, s, m), n in sorted(methods.items())],
        'switch2_or_stub_calls': [dict(category=c, source=s, method=m, commands=list(ids), stubbed=stub, count=n)
                                 for (c, s, m, ids, stub), n in sorted(commands.items())],
        'limits': ['Only calls logged within this time window are represented.',
                   'A placeholder response is evidence of a call, not proof of its protocol semantics.',
                   'Input/output payloads and full log messages are deliberately omitted.'],
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log', type=Path)
    parser.add_argument('--seconds', type=float, default=60)
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    if args.seconds <= 0:
        parser.error('--seconds must be positive')
    report = audit(args.log, args.seconds)
    args.out.write_text(json.dumps(report, indent=2) + '\n')
    print(f"{report['events']} events, {len(report['methods'])} distinct methods; report: {args.out}")


if __name__ == '__main__':
    main()
