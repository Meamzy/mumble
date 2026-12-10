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
LOOPBACK = '127.0.0.1'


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


def relay_request(tls, wire, messages, session, mode, **fields):
    request_id = secrets.token_hex(12)
    request = messages.PluginDataTransmission(
        dataID=RELAY_DATA_ID,
        data=json.dumps(dict(id=request_id, mode=mode, **fields)).encode('ascii'),
    )
    send_frame(tls, 26, request)
    for kind, body in receive_frames(wire):
        if kind != 26:
            continue
        response = messages.PluginDataTransmission.FromString(body)
        if response.dataID != RELAY_DATA_ID or response.senderSession != session:
            continue
        reply = json.loads(response.data)
        if reply.get('id') == request_id:
            return reply
    raise RuntimeError(f'No screen-share relay reply for {mode}')


def publish_offer():
    # The server creates a native ICE answer from the offer. This test never sends media.
    return '\r\n'.join((
        'v=0', f'o=- {secrets.randbits(48)} 0 IN IP4 {LOOPBACK}', 's=-', 't=0 0',
        'a=group:BUNDLE 0', 'm=video 9 UDP/TLS/RTP/SAVPF 96', 'c=IN IP4 0.0.0.0',
        'a=mid:0', 'a=sendonly', 'a=rtcp-mux', 'a=rtpmap:96 VP8/90000',
        f'a=ice-ufrag:{secrets.token_hex(4)}', f'a=ice-pwd:{secrets.token_hex(18)}',
        f"a=fingerprint:sha-256 {secrets.token_bytes(32).hex(':').upper()}",
        'a=setup:actpass', '',
    ))


def check_relay(tls, wire, messages, session, media_endpoint):
    def request(mode, **fields):
        return relay_request(tls, wire, messages, session, mode, **fields)

    if media_endpoint is None:
        reply = request('watch')
        if reply.get('type') != 'error' or reply.get('error') != (
            'Screen sharing is disabled or its server media settings are invalid.'
        ):
            raise RuntimeError('Unexpected disabled screen-share relay reply')
        return

    reply = request('capabilities')
    if reply.get('type') != 'capabilities' or reply.get('maxStreams') != 4:
        raise RuntimeError('The enabled relay did not advertise four screen shares')

    reply = request('publish', sdp=publish_offer())
    if reply.get('type') != 'answer':
        raise RuntimeError('The enabled relay did not answer the smoke-test offer')
    lines = reply['sdp'].splitlines()
    candidates = [line.split() for line in lines if line.startswith('a=candidate:')]
    address, port = media_endpoint
    if 'a=recvonly' not in lines or len(candidates) != 1:
        raise RuntimeError('Unexpected screen-share answer media or candidates')
    candidate = candidates[0]
    if len(candidate) < 8 or candidate[2].lower() != 'udp' or candidate[4:8] != [address, str(port), 'typ', 'host']:
        raise RuntimeError('The relay advertised a different UDP endpoint')


def authenticate(port, context, messages, password, *, verify_relay=False, media_endpoint=None):
    with socket.create_connection((LOOPBACK, port), timeout=3) as tcp:
        with context.wrap_socket(tcp, server_hostname=LOOPBACK) as tls, tls.makefile('rb') as wire:
            requests = (
                (0, messages.Version(version_v2=(1 << 48) | (5 << 32) | (939 << 16))),
                (2, messages.Authenticate(username='Smoke', password=password, opus=True)),
            )
            for kind, message in requests:
                send_frame(tls, kind, message)
            for kind, body in receive_frames(wire):
                if kind in (4, 5):  # Reject or ServerSync
                    if verify_relay and kind == 5:
                        tls.settimeout(10)
                        session = messages.ServerSync.FromString(body).session
                        check_relay(tls, wire, messages, session, media_endpoint)
                    return kind
            raise RuntimeError('No Mumble authentication result')


def run_server(binary, work, context, messages, *, relay_enabled):
    label = 'enabled' if relay_enabled else 'disabled'
    with (
        socket.socket() as voice_tcp,
        socket.socket(type=socket.SOCK_DGRAM) as voice_udp,
        socket.socket(type=socket.SOCK_DGRAM) as media_udp,
    ):
        voice_tcp.bind((LOOPBACK, 0))
        port = voice_tcp.getsockname()[1]
        voice_udp.bind((LOOPBACK, port))
        media_udp.bind((LOOPBACK, 0))
        media_port = media_udp.getsockname()[1]

    password = secrets.token_hex(24)
    config = work / f'{label}.ini'
    config.write_text(
        f'host={LOOPBACK}\nport={port}\nserverpassword={password}\nusers=4\n'
        f'bonjour=false\nice=\ndbus=\ndatabase={label}.sqlite\nsslCert=cert.pem\nsslKey=key.pem\n',
        encoding='ascii',
    )
    environ = {key: value for key, value in os.environ.items() if not key.startswith('MUMBLE_SCREEN_SHARE_')}
    endpoint = None
    if relay_enabled:
        environ.update(
            MUMBLE_SCREEN_SHARE_PORT=str(media_port),
            MUMBLE_SCREEN_SHARE_BIND_ADDRESS=LOOPBACK,
            MUMBLE_SCREEN_SHARE_ADVERTISE_ADDRESS=LOOPBACK,
        )
        endpoint = LOOPBACK, media_port

    log_path = work / f'{label}.log'
    with log_path.open('wb') as log:
        server = subprocess.Popen([str(binary), '-fg', '-ini', str(config)], cwd=work,
                                  env=environ, stdout=log, stderr=subprocess.STDOUT)
        try:
            for _ in range(50):
                if server.poll() is not None:
                    raise RuntimeError('Server exited during startup')
                try:
                    with socket.create_connection((LOOPBACK, port), timeout=.2):
                        break
                except OSError:
                    time.sleep(.2)
            else:
                raise RuntimeError('Server did not start listening on loopback')
            if authenticate(port, context, messages, 'wrong') != 4:
                raise RuntimeError('Server admitted an incorrect password')
            if authenticate(port, context, messages, password, verify_relay=True, media_endpoint=endpoint) != 5:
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
            '-subj', f'/CN={LOOPBACK}', '-addext', f'subjectAltName=IP:{LOOPBACK}',
            '-keyout', str(work / 'key.pem'), '-out', str(work / 'cert.pem'),
        ], check=True, capture_output=True)
        context = ssl.create_default_context(cafile=str(work / 'cert.pem'))
        context.minimum_version = ssl.TLSVersion.TLSv1_2
        run_server(binary, work, context, messages, relay_enabled=False)
        run_server(binary, work, context, messages, relay_enabled=True)
    print('PASS: certificate-verified TLS, Mumble login, disabled relay, and enabled relay capability and UDP answer')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('server', type=Path)
    smoke(parser.parse_args().server.resolve(strict=True))
