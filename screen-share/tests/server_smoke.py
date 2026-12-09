#!/usr/bin/env python3
"""Check an exact Linux server binary using only disposable loopback traffic."""

import argparse
import importlib
import json
import os
from pathlib import Path
import secrets
import socket
import ssl
import struct
import subprocess
import sys
import tempfile
import time

FRAME = struct.Struct('!HI')
RELAY_DATA_ID = 'org.mumble.screenshare.relay.v1'


def send_frame(tls, kind, message):
    body = message.SerializeToString()
    tls.sendall(FRAME.pack(kind, len(body)) + body)


def receive_frames(wire):
    for _ in range(64):
        header = wire.read(FRAME.size)
        if len(header) != FRAME.size:
            return
        kind, size = FRAME.unpack(header)
        if size > 1_048_576:
            raise RuntimeError('Unexpected Mumble frame size')
        body = wire.read(size)
        if len(body) != size:
            return
        yield kind, body


def check_relay(tls, wire, messages, session):
    request_id = secrets.token_hex(12)
    request = messages.PluginDataTransmission(
        dataID=RELAY_DATA_ID, data=json.dumps({'id': request_id, 'mode': 'watch'}).encode('ascii'),
    )
    send_frame(tls, 26, request)
    for kind, body in receive_frames(wire):
        if kind != 26:
            continue
        response = messages.PluginDataTransmission.FromString(body)
        if response.dataID != RELAY_DATA_ID or response.senderSession != session:
            continue
        reply = json.loads(response.data)
        if reply.get('id') == request_id and reply.get('type') == 'error' and reply.get('error') == (
            'Screen sharing is disabled or its server media settings are invalid.'
        ):
            return
        raise RuntimeError('Unexpected screen-share relay reply')
    raise RuntimeError('No screen-share relay reply')


def authenticate(port, context, messages, password, *, verify_relay=False):
    with socket.create_connection(('127.0.0.1', port), timeout=3) as tcp:
        with context.wrap_socket(tcp, server_hostname='127.0.0.1') as tls, tls.makefile('rb') as wire:
            requests = (
                (0, messages.Version(version_v2=(1 << 48) | (5 << 32) | (939 << 16))),
                (2, messages.Authenticate(username='Smoke', password=password, opus=True)),
            )
            for kind, message in requests:
                send_frame(tls, kind, message)
            for kind, body in receive_frames(wire):
                if kind in (4, 5):  # Reject or ServerSync
                    if verify_relay and kind == 5:
                        session = messages.ServerSync.FromString(body).session
                        check_relay(tls, wire, messages, session)
                    return kind
            raise RuntimeError('No Mumble authentication result')


def smoke(binary):
    proto = Path(__file__).resolve().parents[2] / 'src/Mumble.proto'
    with tempfile.TemporaryDirectory(prefix='mumble-smoke-') as name:
        work = Path(name)
        subprocess.run(['protoc', '-I', str(proto.parent), '--python_out', name, str(proto)], check=True)
        sys.path.insert(0, name)
        try:
            messages = importlib.import_module('Mumble_pb2')
        finally:
            sys.path.pop(0)
        subprocess.run([
            'openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '1',
            '-subj', '/CN=127.0.0.1', '-addext', 'subjectAltName=IP:127.0.0.1',
            '-keyout', str(work / 'key.pem'), '-out', str(work / 'cert.pem'),
        ], check=True, capture_output=True)
        with socket.socket() as reserve:
            reserve.bind(('127.0.0.1', 0))
            port = reserve.getsockname()[1]
        password = secrets.token_hex(24)
        (work / 'server.ini').write_text(
            f'host=127.0.0.1\nport={port}\nserverpassword={password}\nusers=4\n'
            'bonjour=false\nice=\ndbus=\ndatabase=smoke.sqlite\nsslCert=cert.pem\nsslKey=key.pem\n',
            encoding='ascii',
        )
        environ = {key: value for key, value in os.environ.items() if not key.startswith('MUMBLE_SCREEN_SHARE_')}
        context = ssl.create_default_context(cafile=str(work / 'cert.pem'))
        context.minimum_version = ssl.TLSVersion.TLSv1_2
        log_path = work / 'server.log'
        with log_path.open('wb') as log:
            server = subprocess.Popen([str(binary), '-fg', '-ini', str(work / 'server.ini')], cwd=work,
                                      env=environ, stdout=log, stderr=subprocess.STDOUT)
            try:
                for _ in range(50):
                    if server.poll() is not None:
                        raise RuntimeError('Server exited during startup')
                    try:
                        with socket.create_connection(('127.0.0.1', port), timeout=.2):
                            break
                    except OSError:
                        time.sleep(.2)
                else:
                    raise RuntimeError('Server did not start listening on loopback')
                if authenticate(port, context, messages, 'wrong') != 4:
                    raise RuntimeError('Server admitted an incorrect password')
                if authenticate(port, context, messages, password, verify_relay=True) != 5:
                    raise RuntimeError('Server did not admit the test client')
            except Exception:
                print(log_path.read_text(encoding='utf-8', errors='replace'), file=sys.stderr)
                raise
            finally:
                server.terminate()
                try:
                    server.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    server.kill()
                    server.wait(timeout=5)
    print('PASS: native startup, certificate-verified TLS, Mumble login, and relay signaling')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('server', type=Path)
    smoke(parser.parse_args().server.resolve(strict=True))
