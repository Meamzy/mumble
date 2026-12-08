"""Small standard-library test-only CDP WebSocket client with proxy support.
Only loopback WebView2 endpoints are accepted. No dependency is downloaded.
"""
import base64
import hashlib
import http.client
import json
import os
import struct
import time
import urllib.parse
import urllib.request

class CDP:
    def __init__(self, endpoint):
        target = urllib.parse.urlsplit(endpoint)
        if target.scheme != 'ws' or target.hostname not in ('127.0.0.1', 'localhost'):
            raise ValueError('Only a local test WebView2 endpoint is allowed')
        proxy = urllib.request.getproxies().get('http')
        if urllib.request.proxy_bypass(target.hostname):
            proxy = None
        proxy_url = urllib.parse.urlsplit(proxy) if proxy else None
        host, port = (proxy_url.hostname, proxy_url.port) if proxy_url else (target.hostname, target.port)
        self.connection = http.client.HTTPConnection(host, port, timeout=20)
        path = target.path or '/'
        if target.query: path += '?' + target.query
        address = f'{target.hostname}:{target.port}'
        request_target = path
        key = base64.b64encode(os.urandom(16)).decode()
        headers = {'Host': address, 'Connection': 'Upgrade', 'Upgrade': 'websocket',
                   'Sec-WebSocket-Version': '13', 'Sec-WebSocket-Key': key}
        if proxy_url and proxy_url.username:
            credentials = f'{urllib.parse.unquote(proxy_url.username)}:{urllib.parse.unquote(proxy_url.password or "")}'
            headers['Proxy-Authorization'] = 'Basic ' + base64.b64encode(credentials.encode()).decode()
        if proxy_url:
            # Use a permitted CONNECT tunnel so the proxy doesn't have to parse
            # or implement WebSocket upgrades itself. Destination remains loopback.
            tunnel_headers = {}
            if 'Proxy-Authorization' in headers:
                tunnel_headers['Proxy-Authorization'] = headers.pop('Proxy-Authorization')
            self.connection.set_tunnel(target.hostname, target.port, headers=tunnel_headers)
        self.connection.request('GET', request_target, headers=headers)
        self.response = self.connection.getresponse()
        if self.response.status != 101:
            raise RuntimeError(f'Local WebSocket upgrade failed: HTTP {self.response.status}')
        expected = base64.b64encode(hashlib.sha1((key + '258EAFA5-E914-47DA-95CA-C5AB0DC85B11').encode()).digest()).decode()
        if self.response.getheader('Sec-WebSocket-Accept') != expected:
            raise RuntimeError('Invalid WebSocket handshake')
        self.reader = self.response.fp
        self.next_id = 0
        self.session = None

    def read_exact(self, size):
        result = bytearray()
        while len(result) < size:
            data = self.reader.read(size - len(result))
            if not data: raise EOFError('Local test WebSocket closed')
            result.extend(data)
        return bytes(result)

    def send_frame(self, data, opcode=1):
        mask = os.urandom(4)
        length = len(data)
        header = bytes([0x80 | opcode])
        if length < 126: header += bytes([0x80 | length])
        elif length < 65536: header += bytes([0x80 | 126]) + struct.pack('!H', length)
        else: header += bytes([0x80 | 127]) + struct.pack('!Q', length)
        masked = bytes(value ^ mask[i % 4] for i, value in enumerate(data))
        self.connection.sock.sendall(header + mask + masked)

    def receive(self):
        message = bytearray()
        while True:
            first, second = self.read_exact(2)
            opcode, final = first & 15, first & 0x80
            length = second & 127
            if length == 126: length = struct.unpack('!H', self.read_exact(2))[0]
            elif length == 127: length = struct.unpack('!Q', self.read_exact(8))[0]
            if length > 16 * 1024 * 1024: raise ValueError('Oversized test WebSocket frame')
            mask = self.read_exact(4) if second & 128 else None
            data = self.read_exact(length)
            if mask: data = bytes(value ^ mask[i % 4] for i, value in enumerate(data))
            if opcode == 8: raise EOFError('Local test WebSocket closed')
            if opcode == 9: self.send_frame(data, 10); continue
            if opcode == 10: continue
            if opcode not in (0, 1): raise ValueError('Unexpected WebSocket frame')
            message.extend(data)
            if len(message) > 16 * 1024 * 1024: raise ValueError('Oversized test WebSocket message')
            if final: return json.loads(message)

    def call(self, method, params=None, page=True):
        self.next_id += 1
        command = {'id': self.next_id, 'method': method, 'params': params or {}}
        if page and self.session: command['sessionId'] = self.session
        self.send_frame(json.dumps(command).encode())
        while True:
            response = self.receive()
            if response.get('id') == self.next_id:
                if 'error' in response: raise RuntimeError(response['error'])
                return response.get('result', {})

    def attach(self, target_id):
        self.session = self.call('Target.attachToTarget', {'targetId': target_id, 'flatten': True}, page=False)['sessionId']

    def evaluate(self, expression, gesture=False):
        result = self.call('Runtime.evaluate', {'expression': expression, 'returnByValue': True,
                                               'awaitPromise': True, 'userGesture': gesture})
        if 'exceptionDetails' in result: raise RuntimeError(result['exceptionDetails'])
        return result.get('result', {}).get('value')

    def wait(self, expression, timeout=20):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if self.evaluate(expression): return
            time.sleep(.15)
        raise AssertionError(f'Native page condition timed out: {expression}')

    def click(self, selector):
        target = self.evaluate('''(() => { const element = document.querySelector(%s);
            if (!element || element.disabled) throw new Error('Test control unavailable');
            const r = element.getBoundingClientRect(); return {x:r.x+r.width/2,y:r.y+r.height/2}; })()''' % json.dumps(selector))
        self.call('Input.dispatchMouseEvent', {'type':'mousePressed','button':'left','clickCount':1, **target})
        self.call('Input.dispatchMouseEvent', {'type':'mouseReleased','button':'left','clickCount':1, **target})

    def close(self):
        self.connection.close()
