#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the inkypaint contributors
"""Sign in to Grid0+ for the local nxnative experiment."""
import argparse
import base64
import getpass
import http.client
import json
import os
import plistlib
from pathlib import Path
import re
import ssl
import subprocess
import sys
import time
from urllib.parse import urlencode


SERVER = 'login.doughston.dev'
EXPERIMENT_BUNDLE = 'net.grid0.inkypaint.nxnative'
MAX_TOKEN = 8192
MAX_RESPONSE = 1024 * 1024


def sign_in(user, password):
    # Use the public account endpoint, with normal CA and hostname verification.
    # Do not follow redirects or include the server's response body in errors.
    connection = http.client.HTTPSConnection(SERVER, timeout=10, context=ssl.create_default_context())
    try:
        connection.request('POST', '/login', urlencode({'username': user, 'password': password}), {
            'Accept': 'application/json',
            'Content-Type': 'application/x-www-form-urlencoded',
            'User-Agent': 'Inkypaint-nxnative',
        })
        response = connection.getresponse()
        if response.status != 200:
            raise ValueError(f'Grid0+ rejected sign-in (HTTP {response.status})')
        body = response.read(MAX_RESPONSE + 1)
    finally:
        connection.close()
    if len(body) > MAX_RESPONSE:
        raise ValueError('Grid0+ sign-in response is too large')
    try:
        token = json.loads(body)['idToken']
        if not isinstance(token, str) or len(token) >= MAX_TOKEN or not re.fullmatch(
            r'[A-Za-z0-9_-]+\.[A-Za-z0-9_-]+\.[A-Za-z0-9_-]+', token
        ):
            raise ValueError
        payload = token.split('.')[1]
        claims = json.loads(base64.urlsafe_b64decode(payload + '=' * (-len(payload) % 4)))
        account, expires = claims['sub'], claims['exp']
        if not re.fullmatch(r'[a-fA-F0-9]{1,16}', account) or not int(account, 16):
            raise ValueError
        if type(expires) is not int or not time.time() < expires < 2**63:
            raise ValueError
    except (KeyError, TypeError, ValueError) as error:
        raise ValueError('Grid0+ did not return a usable account token') from error
    return account, expires, token


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('user', help='Grid0+ username')
    parser.add_argument('--app', type=Path, help='launch the local Inkypaint nxnative Mac app')
    args = parser.parse_args()
    try:
        executable = None
        if args.app:
            contents = args.app.resolve() / 'Contents'
            info = plistlib.loads((contents / 'Info.plist').read_bytes())
            if (info.get('CFBundleIdentifier') != EXPERIMENT_BUNDLE or
                    info.get('DMTitleID') != '0100C2500FC20000' or info.get('CFBundleExecutable') != 'nxnative'):
                raise ValueError('expected the Inkypaint nxnative Splatoon 3 Mac app')
            executable = contents / 'MacOS/nxnative'
            if not executable.is_file() or not (contents / 'MacOS/dmhost').is_file():
                raise ValueError('the nxnative Mac app is missing its launcher or host')
            fixups = contents / 'Resources/dm/main.fixups.tsv'
            if not fixups.is_file() or '# GRID0_ACCOUNT\t1' not in fixups.read_text().splitlines():
                raise ValueError('build this app with --grid0-mods before launching with Grid0+ sign-in')
        if not sys.stdin.isatty():
            raise ValueError('run this command from a terminal for the password prompt')
        account, expires, token = sign_in(args.user, getpass.getpass('Grid0+ password: '))
        print('Grid0+ sign-in succeeded.', flush=True)
        if executable:
            payload = f'{account}\n{expires}\n{token}\n'.encode('ascii')
            return subprocess.run([executable, '--no-launcher'], input=payload, env=dict(os.environ, INKYPAINT_GRID0_STDIN='1')).returncode
    except (OSError, ValueError, http.client.HTTPException, plistlib.InvalidFileException) as error:
        parser.exit(1, f'{error}\n')
    return 0


if __name__ == '__main__':
    sys.exit(main())
