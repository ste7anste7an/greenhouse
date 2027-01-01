#!/usr/bin/env python3
"""Rotate the Greenhouse firmware login and sync both gateway OTA passwords."""

import argparse
import base64
from getpass import getpass
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import stat
import subprocess
import sys
import tempfile
import time
from urllib.error import HTTPError, URLError
from urllib.request import HTTPRedirectHandler, Request, build_opener

HOST = 'stefan@pt.ste7an.nl'
ROOT = 'https://firmware.ste7an.nl/greenhouse/'
USER = 'admin'
NGINX = 'nginx_fw'
TUNNEL = 'greenhouse-relay-1'
CATALOGS = {
    'house': ('', {'T190 ': ('t190-gateway', 'heltec-t190-wifi-gateway')}),
    'relay': ('/relay', {'C6L ': ('c6l-relay', 'm5stack-unit-c6l-ble-relay'),
                         'T190 ': ('t190-relay', 'heltec-t190-ble-relay')}),
}
PROBE = '''
from html.parser import HTMLParser
import json
import sys
from urllib.error import HTTPError
from urllib.parse import urlencode
from urllib.request import build_opener, HTTPRedirectHandler, Request

class NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, *args, **kwargs):
        return None

class Form(HTMLParser):
    token = None
    def handle_starttag(self, tag, attributes):
        fields = dict(attributes)
        if tag == 'input' and fields.get('name') == 'csrf':
            self.token = fields.get('value')

payload = json.load(sys.stdin)
root = 'http://127.0.0.1:8080' + payload['prefix'] + '/firmware/online'
opener = build_opener(NoRedirect)
try:
    if payload['op'] == 'status':
        with opener.open(root + '/status', timeout=18) as response:
            print(json.dumps(json.load(response)))
    else:
        with opener.open(root, timeout=18) as response:
            form = Form()
            form.feed(response.read().decode())
        if not form.token:
            raise RuntimeError('Missing updater CSRF token.')
        if payload['op'] == 'csrf':
            print(json.dumps({'csrf': form.token}))
        else:
            body = {key: payload[key] for key in ('file', 'user', 'password')}
            body['csrf'] = form.token
            request = Request(root, data=urlencode(body).encode(),
                              headers={'Content-Type': 'application/x-www-form-urlencoded',
                                       'Origin': 'https://greenhouse.ste7an.nl'})
            try:
                with opener.open(request, timeout=18) as response:
                    print(json.dumps({'http': response.status}))
            except HTTPError as error:
                print(json.dumps({'http': error.code, 'csrf': form.token}))
except HTTPError as error:
    print(json.dumps({'http': error.code}))
'''

def log(message):
    print(message, flush=True)

def docker(*arguments, data=None, timeout=40):
    result = subprocess.run(['docker', *arguments], input=data, capture_output=True, timeout=timeout)
    if result.returncode:
        raise RuntimeError(f'Docker {arguments[0]} failed with status {result.returncode}.')
    return result.stdout

def board(prefix, op, **fields):
    payload = json.dumps(dict(prefix=prefix, op=op, **fields)).encode()
    return json.loads(docker('exec', '-i', TUNNEL, 'python', '-c', PROBE, data=payload, timeout=25))

class RejectRedirect(HTTPRedirectHandler):
    def redirect_request(self, *args, **kwargs):
        return None

firmware_opener = build_opener(RejectRedirect)

def firmware_request(filename, password=None):
    headers = {}
    if password is not None:
        token = base64.b64encode((USER + ':' + password).encode()).decode()
        headers['Authorization'] = 'Basic ' + token
    try:
        with firmware_opener.open(Request(ROOT + filename, headers=headers), timeout=12) as result:
            return result.status, result.read(4097)
    except HTTPError as error:
        return error.code, b''

def replace_file(path, data, original_stat):
    with tempfile.NamedTemporaryFile(dir=path.parent, prefix='.greenhouse-auth-', delete=False) as handle:
        temporary = Path(handle.name)
        try:
            handle.write(data)
            handle.close()
            if temporary.stat().st_gid != original_stat.st_gid:
                os.chown(temporary, -1, original_stat.st_gid)
            temporary.chmod(stat.S_IMODE(original_stat.st_mode))
            temporary.replace(path)
        finally:
            temporary.unlink(missing_ok=True)

def verify_firmware_login(password):
    check_file = 't190-gateway/index.json'
    if firmware_request(check_file)[0] != 401:
        raise RuntimeError('The firmware site did not issue its normal password challenge.')
    if firmware_request(check_file, password)[0] != 200:
        raise RuntimeError('The password did not unlock the protected firmware catalog.')


def rotate(pass_hash, password):
    nginx = json.loads(docker('inspect', NGINX))[0]
    mounts = [mount for mount in nginx['Mounts'] if mount['Destination'] == '/etc/nginx/greenhouse.htpasswd']
    if len(mounts) != 1 or mounts[0]['Type'] != 'bind':
        raise RuntimeError('The firmware server has an unexpected password-file mount.')
    path = Path(mounts[0]['Source'])
    if path.is_symlink() or not path.is_file() or path.stat().st_uid != os.getuid():
        raise RuntimeError('The mounted password file is not a regular file owned by the VPS account.')
    check_file = 't190-gateway/index.json'
    if firmware_request(check_file)[0] != 401:
        raise RuntimeError('The firmware site did not issue its normal password challenge.')
    original = path.read_bytes()
    if docker('exec', NGINX, 'cat', '/etc/nginx/greenhouse.htpasswd') != original:
        raise RuntimeError('The live firmware password file differs from its host copy.')
    pattern = rb'(?m)^(?:admin|greenhouse-update):[^\r\n]*'
    changed, count = re.subn(pattern, lambda _: USER.encode() + b':' + pass_hash, original)
    if count != 1:
        raise RuntimeError('Expected exactly one admin or legacy greenhouse-update account.')
    previous_stat = path.stat()
    docker('exec', NGINX, 'nginx', '-t')
    replace_file(path, changed, previous_stat)
    try:
        docker('restart', NGINX, timeout=40)
        if docker('exec', NGINX, 'cat', '/etc/nginx/greenhouse.htpasswd') != changed:
            raise RuntimeError('Nginx did not load the updated password file.')
        for _ in range(10):
            try:
                verify_firmware_login(password)
                break
            except (RuntimeError, URLError, TimeoutError):
                pass
            time.sleep(2)
        else:
            raise RuntimeError('The new password did not unlock the protected firmware catalog.')
    except Exception:
        replace_file(path, original, previous_stat)
        docker('restart', NGINX, timeout=40)
        if docker('exec', NGINX, 'cat', '/etc/nginx/greenhouse.htpasswd') != original:
            raise RuntimeError('Could not verify the restored firmware credentials.')
        raise RuntimeError('The new login failed verification. The previous firmware login was restored.')
    log('Firmware site: new password verified over HTTPS.')

def synchronize(role, password):
    prefix, choices = CATALOGS[role]
    status = board(prefix, 'status')
    if role == 'relay' and status.get('http') == 503:
        log('relay: waiting for maintenance Wi-Fi so the local OTA password can be synchronized.')
        deadline = time.monotonic() + 120
        while status.get('http') == 503 and time.monotonic() < deadline:
            time.sleep(5)
            status = board(prefix, 'status')
    version = status.get('version')
    if not version:
        log(f'{role}: device unreachable (HTTP {status.get("http", "unknown")}).')
        return False
    if status.get('phase') not in ('idle', 'failed'):
        log(f'{role}: an update is already running.')
        return False
    choice = next((entry for name, entry in choices.items() if re.fullmatch(re.escape(name) + r'v\d+(?:\.\d+)*', version)), None)
    if choice is None:
        log(f'{role}: running version has no matching supported catalog.')
        return False
    directory, target = choice
    code, manifest = firmware_request(directory + '/index.json', password)
    if code != 200 or len(manifest) > 4096:
        log(f'{role}: published catalog unavailable (HTTP {code}).')
        return False
    catalog = json.loads(manifest)
    if catalog.get('schema') != 1 or catalog.get('target') != target:
        log(f'{role}: catalog identity did not match the device.')
        return False
    release_version = version.split(' ', 1)[1]
    releases = [item for item in catalog['releases'] if item['version'] in (version, release_version)]
    if len(releases) != 1:
        log(f'{role}: no unique image for the installed version {version}.')
        return False
    filename = releases[0]['file']
    if not re.fullmatch(r'[A-Za-z0-9_-][A-Za-z0-9._-]{0,43}\.bin', filename) or '..' in filename:
        log(f'{role}: published filename was invalid.')
        return False
    log(f'{role}: reinstalling {version} to save the new OTA password.')
    result = board(prefix, 'install', file=filename, user=USER, password=password)
    if result.get('http') != 303 or not result.get('csrf'):
        log(f'{role}: updater did not accept the request (HTTP {result.get("http", "unknown")}).')
        return False
    before = result['csrf']
    saw_update = False
    deadline = time.monotonic() + 180
    while time.monotonic() < deadline:
        time.sleep(0.7)
        try:
            status = board(prefix, 'status')
            phase = status.get('phase')
            saw_update |= phase in ('downloading', 'verifying', 'restarting')
            if phase == 'failed':
                log(f'{role}: update failed ({status.get("message", "unknown reason")}).')
                return False
            if phase == 'idle' and board(prefix, 'csrf').get('csrf') not in (None, before):
                if status.get('version') != version:
                    log(f'{role}: the gateway rebooted into an unexpected version.')
                    return False
                if not saw_update:
                    log(f'{role}: the device rebooted before the update could be confirmed.')
                    return False
                log(f'{role}: {version} reinstalled and reconnected.')
                return True
        except (RuntimeError, subprocess.TimeoutExpired, ValueError):
            continue
    log(f'{role}: timed out waiting for the update to finish.')
    return False


def update_on_vps():
    import fcntl

    submitted = json.load(sys.stdin)
    password = submitted['password']
    pass_hash = submitted['hash'].encode()
    if pass_hash and not re.fullmatch(rb'\$2[aby]\$12\$[./A-Za-z0-9]{53}', pass_hash):
        raise RuntimeError('The password hash is not in the expected bcrypt format.')

    pending = []
    with (Path.home() / '.greenhouse-firmware-publish.lock').open('a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        if pass_hash:
            rotate(pass_hash, password)
        else:
            verify_firmware_login(password)
            log('Firmware site: existing password verified over HTTPS.')
        for role in CATALOGS:
            try:
                if synchronize(role, password):
                    continue
            except (RuntimeError, ValueError, URLError, TimeoutError, subprocess.TimeoutExpired) as error:
                message = str(error) if isinstance(error, RuntimeError) else type(error).__name__
                log(f'{role}: {message}')
            pending.append(role)

    if pending:
        log('Pending gateway sync: ' + ', '.join(pending) + '. Rerun with --sync-only.')
        return 2
    log('Both gateways completed OTA and reconnected.')
    return 0


def read_password(confirm):
    if not sys.stdin.isatty():
        raise RuntimeError('Run the script from an interactive terminal for hidden password entry.')
    prompt = 'New shared OTA and firmware download password: ' if confirm else 'Current firmware download password: '
    while True:
        password = getpass(prompt)
        if 1 <= len(password.encode()) <= 72 and all(character not in password for character in ('\x00', '\r', '\n')):
            if not confirm or password == getpass('Repeat new shared password: '):
                return password
            print('The entries differ. Try again.')
        else:
            print('Enter a nonempty password of up to 72 UTF-8 bytes.')


def bcrypt_hash(password):
    htpasswd = shutil.which('htpasswd')
    if not htpasswd:
        raise RuntimeError('Install htpasswd to generate the firmware server bcrypt hash.')
    result = subprocess.run([htpasswd, '-niB', '-C', '12', USER], input=(password + '\n').encode(),
                            capture_output=True)
    name, separator, password_hash = result.stdout.strip().partition(b':')
    if result.returncode or name != USER.encode() or not separator:
        raise RuntimeError('htpasswd could not generate the bcrypt hash.')
    return password_hash.decode('ascii')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--host', default=HOST, help='VPS SSH account and hostname')
    parser.add_argument('--control-path', help='Use an already authenticated SSH control socket')
    parser.add_argument('--sync-only', action='store_true', help='Use the existing firmware site password')
    args = parser.parse_args()
    password = read_password(confirm=not args.sync_only)
    password_hash = '' if args.sync_only else bcrypt_hash(password)
    payload = json.dumps({'password': password, 'hash': password_hash}).encode()
    ssh = ['ssh', '-o', 'StrictHostKeyChecking=yes', '-o', 'ConnectTimeout=15']
    if args.control_path:
        ssh += ['-S', args.control_path, '-o', 'BatchMode=yes']
    remote = shlex.join(['python3', '-u', '-c', Path(__file__).read_text(), '--on-vps'])
    return subprocess.run(ssh + ['--', args.host, remote], input=payload).returncode


if __name__ == '__main__':
    try:
        # The local process sends this script as source and passes credentials over SSH stdin.
        operation = update_on_vps if sys.argv[1:] == ['--on-vps'] else main
        sys.exit(operation())
    except (RuntimeError, ValueError, OSError, subprocess.TimeoutExpired) as error:
        log('Stopped: ' + (str(error) if isinstance(error, RuntimeError) else type(error).__name__))
        sys.exit(1)
