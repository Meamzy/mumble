"""Set up a desktop session or validate native screen sharing over loopback."""
import base64
import ctypes
from ctypes import wintypes
import hashlib
import json
import os
from pathlib import Path
import shutil
import socket
import sqlite3
import subprocess
import time
import urllib.request
import uuid
from cdp_client import CDP
from mumble_native_smoke import plugin_window, dismiss_startup_dialogs, USER32
from release_packages import read_stock_client, read_windows_package
from server_package import extract_server

ROOT = Path(__file__).resolve().parents[1]
OPENSSL = r'C:\Program Files\Git\usr\bin\openssl.exe'
USER32.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]

def docked_panel(pid):
    callback = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    roots, panels = [], []
    @callback
    def top(window, _):
        owner = wintypes.DWORD()
        USER32.GetWindowThreadProcessId(window, ctypes.byref(owner))
        if owner.value == pid:
            roots.append(window)
        return True
    @callback
    def child(window, _):
        name = ctypes.create_unicode_buffer(256)
        USER32.GetClassNameW(window, name, len(name))
        if name.value == 'MumbleScreensharePluginV1':
            panels.append(window)
        return True
    USER32.EnumWindows(top, 0)
    for window in roots:
        USER32.EnumChildWindows(window, child, 0)
    return panels[0] if panels else None

def capture_source_window(pid):
    callback = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    windows = []

    @callback
    def top(window, _):
        owner = wintypes.DWORD()
        USER32.GetWindowThreadProcessId(window, ctypes.byref(owner))
        if owner.value == pid:
            name = ctypes.create_unicode_buffer(256)
            USER32.GetClassNameW(window, name, len(name))
            if name.value == 'MumbleCaptureTest': windows.append(window)
        return True

    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        USER32.EnumWindows(top, 0)
        if windows:
            assert len(windows) == 1, 'Expected one native capture fixture window'
            return windows[0]
        time.sleep(.05)
    raise AssertionError('The native capture fixture window did not appear')


CAPTURE_EDGES = """(() => {
    const video = document.querySelector('#remote');
    const width = video.videoWidth, height = video.videoHeight;
    if (width < 64 || height < 64) return null;
    const canvas = new OffscreenCanvas(width, height);
    const context = canvas.getContext('2d', { willReadFrequently: true });
    context.drawImage(video, 0, 0);
    const pixel = (x, y) => Array.from(context.getImageData(x, y, 1, 1).data.slice(0, 3));
    return { width, height,
        top: pixel(Math.floor(width / 4), 0),
        right: pixel(width - 1, Math.floor(height / 4)),
        bottom: pixel(Math.floor(width / 4), height - 1),
        left: pixel(0, Math.floor(height / 4)) };
})()"""


def check_capture_edges(page, source_window, fullscreen=False):
    expected = ((225, 45, 202) if fullscreen else (231, 40, 35),
                (34, 208, 74), (43, 74, 233), (228, 202, 39))
    deadline = time.monotonic() + 10
    sample = None
    while time.monotonic() < deadline:
        sample = page.evaluate(CAPTURE_EDGES)
        if sample and all(max(abs(a - b) for a, b in zip(sample[edge], color)) < 45
                          for edge, color in zip(('top', 'right', 'bottom', 'left'), expected)):
            bounds = wintypes.RECT()
            assert USER32.GetClientRect(source_window, ctypes.byref(bounds)), 'Cannot measure capture source client area'
            source_aspect = bounds.right / bounds.bottom
            captured_aspect = sample['width'] / sample['height']
            assert abs(captured_aspect / source_aspect - 1) <= .005, (sample, bounds.right, bounds.bottom)
            return sample
        time.sleep(.25)
    raise AssertionError(f'Native content does not reach every decoded frame edge: {sample}')


def cover_capture_window(window):
    bounds = wintypes.RECT()
    assert USER32.GetWindowRect(window, ctypes.byref(bounds))
    create_window = USER32.CreateWindowExW
    create_window.argtypes = [wintypes.DWORD, wintypes.LPCWSTR, wintypes.LPCWSTR, wintypes.DWORD,
                              ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, wintypes.HWND,
                              wintypes.HMENU, wintypes.HINSTANCE, wintypes.LPVOID]
    create_window.restype = wintypes.HWND
    # A black, non-activating top-level window covering the actual source.
    cover = create_window(0x08000088, 'STATIC', None, 0x90000004, bounds.left, bounds.top,
                          bounds.right - bounds.left, bounds.bottom - bounds.top, None, None, None, None)
    if not cover:
        raise ctypes.WinError()
    USER32.UpdateWindow(wintypes.HWND(cover))
    return cover


def wait_for_fullscreen_source(window):
    class MonitorInfo(ctypes.Structure):
        _fields_ = [('size', wintypes.DWORD), ('monitor', wintypes.RECT),
                    ('work', wintypes.RECT), ('flags', wintypes.DWORD)]

    USER32.MonitorFromWindow.argtypes = [wintypes.HWND, wintypes.DWORD]
    USER32.MonitorFromWindow.restype = wintypes.HANDLE
    USER32.GetMonitorInfoW.argtypes = [wintypes.HANDLE, ctypes.POINTER(MonitorInfo)]
    monitor = MonitorInfo(ctypes.sizeof(MonitorInfo))
    assert USER32.GetMonitorInfoW(USER32.MonitorFromWindow(window, 2), ctypes.byref(monitor))
    expected = (monitor.monitor.left, monitor.monitor.top, monitor.monitor.right, monitor.monitor.bottom)
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        bounds = wintypes.RECT()
        assert USER32.GetWindowRect(window, ctypes.byref(bounds)), 'Cannot measure capture source window'
        actual = (bounds.left, bounds.top, bounds.right, bounds.bottom)
        if actual == expected and not USER32.GetWindowLongW(window, -16) & 0x00C40000:
            return actual
        time.sleep(.1)
    raise AssertionError(f'Capture source did not enter borderless fullscreen: {actual}, monitor: {expected}')


def native_user_labels(pid, click_toolbar=False):
    toolbar = 'true' if click_toolbar else 'false'
    script = f'''
    [Console]::OutputEncoding = [System.Text.Encoding]::UTF8
    Add-Type -AssemblyName UIAutomationClient,UIAutomationTypes
    $root = [System.Windows.Automation.AutomationElement]::RootElement
    $children = [System.Windows.Automation.TreeScope]::Children
    $descendants = [System.Windows.Automation.TreeScope]::Descendants
    $byProcess = [System.Windows.Automation.PropertyCondition]::new(
        [System.Windows.Automation.AutomationElement]::ProcessIdProperty, {pid})
    $byName = [System.Windows.Automation.Condition]::TrueCondition
    foreach ($window in $root.FindAll($children, $byProcess)) {{
        foreach ($element in $window.FindAll($descendants, $byName)) {{
            if (${toolbar} -and $element.Current.Name -eq 'Share Screen') {{
                $pattern = $null
                if ($element.TryGetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern, [ref]$pattern)) {{
                    $pattern.Invoke()
                    return
                }}
                if ($element.TryGetCurrentPattern([System.Windows.Automation.TogglePattern]::Pattern, [ref]$pattern)) {{
                    $pattern.Toggle()
                    return
                }}
            }}
            if (!$element.Current.IsOffscreen -and $element.Current.Name -match 'Alice|Bob|^Share Screen$|^Поделиться экраном$') {{
                $element.Current.Name
            }}
        }}
    }}
    '''
    return subprocess.check_output(['powershell.exe', '-NoProfile', '-Command', script],
                                   encoding='utf-8', timeout=12).splitlines()


def certificate(directory, name):
    key, cert, identity = (directory / (name + suffix) for suffix in ('.key', '.pem', '.p12'))
    subprocess.run([OPENSSL, 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '2',
                    '-subj', '/CN=' + name, '-keyout', str(key), '-out', str(cert)], check=True, capture_output=True)
    subprocess.run([OPENSSL, 'pkcs12', '-export', '-out', str(identity), '-inkey', str(key),
                    '-in', str(cert), '-passout', 'pass:'], check=True, capture_output=True)
    der = subprocess.check_output([OPENSSL, 'x509', '-in', str(cert), '-outform', 'DER'])
    return key, cert, identity, hashlib.sha1(der).hexdigest()

def free_port(preferred=0):
    with socket.socket() as sock:
        try: sock.bind(('127.0.0.1', preferred))
        except OSError: sock.bind(('127.0.0.1', 0))
        return sock.getsockname()[1]

def create_session_directory(build, version, desktop):
    base = build / 'sessions'
    if desktop:
        parent = base / 'desktop'
        parent.mkdir(parents=True, exist_ok=True)
        work = parent / version
        try:
            work.mkdir()
            return work
        except FileExistsError:
            pass
    else:
        parent = base / 'validation' / version
        parent.mkdir(parents=True, exist_ok=True)
    stamp = time.strftime('%Y%m%d-%H%M%S')
    suffix = f'{stamp}-{uuid.uuid4().hex[:8]}'
    work = parent / (f'{version}-{suffix}' if desktop else suffix)
    work.mkdir()
    return work


def publish_session(build, work, desktop):
    pointers = ('desktop-session.txt', 'current-demo.txt') if desktop else ('validation-session.txt',)
    for name in pointers:
        target = build / name
        temporary = target.with_suffix(f'.{uuid.uuid4().hex}.tmp')
        temporary.write_text(str(work), encoding='utf-8')
        temporary.replace(target)


def write_client_launcher(work, package, name, version, port):
    client = os.path.relpath(package / 'mumble.exe', work).replace('%', '%%')
    (work / f'Launch {name}.cmd').write_text(
        '@echo off\n'
        'setlocal DisableDelayedExpansion\n'
        f'set "WEBVIEW2_USER_DATA_FOLDER=%~dp0{name}\\WebView2"\n'
        'set "WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS=--allow-loopback-in-peer-connection"\n'
        'set "MUMBLE_SCREENSHARE_DEVTOOLS="\n'
        f'set "MUMBLE_SCREENSHARE_TRACE_FILE=%~dp0{name}\\screen-share.log"\n'
        f'start "" "%~dp0{client}" --multiple --config "%~dp0{name}\\mumble.json" '
        f'--default-certificate-dir "%~dp0{name}" '
        f'--window-title-ext "Screen Share {version} - {name}" "mumble://{name}@127.0.0.1:{port}/"\n',
        encoding='ascii', newline='\r\n')


def write_client_profile(profile, name, port, digest, *, deaf, plugins=None):
    _, _, identity_file, _ = certificate(profile, name)
    database = profile / 'mumble.sqlite'
    with sqlite3.connect(database) as db:
        db.execute('CREATE TABLE cert (id INTEGER PRIMARY KEY AUTOINCREMENT, hostname TEXT, port INTEGER, digest TEXT)')
        db.execute('CREATE UNIQUE INDEX cert_host_port ON cert (hostname,port)')
        db.execute('INSERT INTO cert(hostname,port,digest) VALUES (?,?,?)', ('127.0.0.1', port, digest))
    config = profile / 'mumble.json'
    config.write_text(json.dumps({
        'settings_version': 1, 'mumble_has_quit_normally': True,
        'certificate': base64.b64encode(identity_file.read_bytes()).decode(),
        'misc': {'database_location': database.as_posix(), 'audio_wizard_has_been_shown': True},
        'audio': {'mute': True, 'deaf': deaf, 'mute_cue_popup_shown': True, 'play_mute_cue': False},
        'update': {'check_for_updates': False, 'check_for_plugin_updates': False, 'auto_update_plugins': False},
        'ui': {'send_usage_statistics': False},
        'plugins': plugins if plugins is not None else {}}))
    return config

def connect_page(port):
    deadline = time.monotonic() + 40
    while time.monotonic() < deadline:
        try:
            with urllib.request.urlopen(f'http://127.0.0.1:{port}/json/version', timeout=1) as response:
                version = json.load(response)
            browser = CDP(version['webSocketDebuggerUrl'])
            targets = browser.call('Target.getTargets', page=False)['targetInfos']
            target = next((t for t in targets if 'mumble-share.localhost/index.html' in t['url']), None)
            if target:
                browser.attach(target['targetId'])
                browser.wait("!!document.querySelector('#share')")
                return browser
            browser.close()
        except (OSError, EOFError, ConnectionError): pass
        time.sleep(.2)
    raise AssertionError(f'No embedded plugin page on port {port}')


def verify_russian_client(package, work, port, digest, launch):
    profile = work / 'Russian'
    profile.mkdir()
    config = write_client_profile(profile, 'Russian', port, digest, deaf=True)
    debug_port = free_port()
    environment = dict(os.environ, WEBVIEW2_USER_DATA_FOLDER=str(profile / 'WebView2'),
                       MUMBLE_SCREENSHARE_TRACE_FILE=str(profile / 'plugin-trace.log'),
                       WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS=(
                           f'--remote-debugging-port={debug_port} --remote-debugging-address=127.0.0.1 '
                           '--single-process --in-process-gpu --mute-audio'))
    client = launch([str(package / 'mumble.exe'), '--multiple', '--config', str(config),
                     '--default-certificate-dir', str(profile), '--locale', 'ru_RU',
                     f'mumble://Russian@127.0.0.1:{port}/'], profile, environment)
    dismiss_startup_dialogs(client.pid)
    page = connect_page(debug_port)
    try:
        page.wait("document.documentElement.lang === 'ru' && !document.querySelector('#share').disabled")
        for selector, expected in {
            '#share': 'Поделиться экраном',
            'label[for=resolution]': 'Разрешение',
            'label[for=framerate]': 'Частота кадров',
        }.items():
            assert page.evaluate(f'document.querySelector({json.dumps(selector)}).textContent.trim()') == expected
        assert page.evaluate("document.querySelector('#details').title") == 'Сведения о подключении'
        labels = native_user_labels(client.pid)
        assert 'Поделиться экраном' in labels, labels
        (work / 'russian-ui.json').write_text(json.dumps({'locale': 'ru', 'nativeToolbar': True, 'embeddedPane': True}))
        print('PASS: Mumble’s Russian locale localizes the native toolbar and embedded screen share', flush=True)
    finally:
        page.close()
        if client.poll() is None: client.terminate()
        client.wait(timeout=10)

def position_client(process, name, column):
    width, height = USER32.GetSystemMetrics(0), USER32.GetSystemMetrics(1)
    half = width // 2
    hwnd = plugin_window(process.pid)
    if hwnd:
        USER32.SetWindowTextW(hwnd, f'Mumble screen share - {name} (local demo)')
        USER32.MoveWindow(hwnd, column * half + 10, 360, half - 20, height - 420, True)
    callback_type = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    @callback_type
    def callback(window, _):
        pid = wintypes.DWORD(); USER32.GetWindowThreadProcessId(window, ctypes.byref(pid))
        if pid.value == process.pid and window != hwnd and USER32.IsWindowVisible(window):
            title = ctypes.create_unicode_buffer(512); USER32.GetWindowTextW(window, title, 512)
            if 'Mumble' in title.value:
                USER32.MoveWindow(window, column * half + 10, 10, half - 20, 340, True)
        return True
    USER32.EnumWindows(callback, 0)

def publisher_sample(page):
    return page.evaluate("""(async () => {
        const peer = window.__demoPCs.find(pc => pc.connectionState === 'connected');
        const stats = await peer.getStats();
        const video = [...stats.values()].find(s => s.type === 'outbound-rtp' && s.kind === 'video' && s.framesEncoded > 0);
        const source = stats.get(video.mediaSourceId);
        return { captured: window.__captureCadence.frames, captureGapsOver50Ms: window.__captureCadence.gaps,
            supplied: source?.frames ?? null, encoded: video.framesEncoded, sent: video.framesSent,
            nacks: video.nackCount ?? 0, retransmitted: video.retransmittedPacketsSent ?? 0,
            qualityLimitation: video.qualityLimitationReason ?? null };
    })()""")


def playback_sample(page):
    return page.evaluate("""(async () => {
        const peer = [...window.__demoPCs].reverse().find(pc => pc.connectionState === 'connected');
        const report = [...(await peer.getStats()).values()].find(s => s.type === 'inbound-rtp' && s.kind === 'video' && s.framesDecoded > 0);
        const quality = document.querySelector('#remote').getVideoPlaybackQuality();
        return { decoded: report.framesDecoded, total: quality.totalVideoFrames, dropped: quality.droppedVideoFrames,
            freezes: report.freezeCount ?? 0, bytes: report.bytesReceived, width: report.frameWidth, height: report.frameHeight,
            received: report.framesReceived, lostPackets: report.packetsLost,
            nacks: report.nackCount ?? 0, keyframeRequests: report.pliCount ?? 0,
            gapsOver50Ms: window.__playoutCadence.gaps };
    })()""")


def measure_playback(publisher, viewers, seconds=15):
    for _, page in viewers:
        page.evaluate("""(() => {
            const video = document.querySelector('#remote');
            if (window.__playoutCadence) return;
            const cadence = window.__playoutCadence = { gaps: 0 };
            let last;
            const count = (_, frame) => {
                if (last !== undefined && frame.presentationTime - last > 50) ++cadence.gaps;
                last = frame.presentationTime;
                video.requestVideoFrameCallback(count);
            };
            video.requestVideoFrameCallback(count);
        })()""")
    start_publisher = publisher_sample(publisher)
    before = [playback_sample(page) for _, page in viewers]
    started = time.monotonic()
    time.sleep(seconds)
    elapsed = time.monotonic() - started
    after = [playback_sample(page) for _, page in viewers]
    end_publisher = publisher_sample(publisher)
    publisher_timing = {
        key: round((end_publisher[key] - start_publisher[key]) / elapsed, 2)
        if start_publisher[key] is not None and end_publisher[key] is not None else None
        for key in ('captured', 'supplied', 'encoded', 'sent')}
    for key in ('nacks', 'retransmitted', 'captureGapsOver50Ms'):
        publisher_timing[key] = end_publisher[key] - start_publisher[key]
    publisher_timing['qualityLimitation'] = end_publisher['qualityLimitation']
    result = []
    for (name, _), start, end in zip(viewers, before, after):
        rendered = end['total'] - start['total']
        dropped = end['dropped'] - start['dropped']
        result.append({'viewer': name, 'seconds': round(elapsed, 2),
                       'resolution': [end['width'], end['height']],
                       'decodedFps': round((end['decoded'] - start['decoded']) / elapsed, 2),
                       'videoMbps': round((end['bytes'] - start['bytes']) * 8 / elapsed / 1e6, 3),
                       'renderedFrames': rendered - dropped, 'droppedFrames': dropped,
                       'freezes': end['freezes'] - start['freezes'],
                       'receivedFps': round((end['received'] - start['received']) / elapsed, 2),
                       'lostPackets': end['lostPackets'] - start['lostPackets'],
                       'nacks': end['nacks'] - start['nacks'],
                       'keyframeRequests': end['keyframeRequests'] - start['keyframeRequests'],
                       'gapsOver50Ms': end['gapsOver50Ms'] - start['gapsOver50Ms']})
    return {'targetFps': 30, 'publisher': publisher_timing, 'viewers': result}


def constrain_media_paths(page, media_port, unreachable_port):
    # Keep real browser ICE and DTLS. The server sees only a dead advertised
    # endpoint for each client and must learn the live route from client probes.
    page.evaluate("""(({ mediaPort, unreachablePort }) => {
        const Original = window.RTCPeerConnection;
        const localDescription = Object.getOwnPropertyDescriptor(Original.prototype, 'localDescription').get;
        const candidate = /^a=candidate:/;
        function validateServerCandidate(line) {
            const fields = line.trim().split(/\\s+/);
            if (fields[2]?.toLowerCase() !== 'udp' || fields[4] !== '127.0.0.1' || Number(fields[5]) !== mediaPort)
                throw new Error('Rejected a media route that bypasses the test server');
        }
        window.__routeChecks = { redactedOffers: 0, serverAnswers: 0 };
        window.RTCPeerConnection = function (...args) {
            const peer = new Original(...args);
            Object.defineProperty(peer, 'localDescription', { get() {
                const description = localDescription.call(peer);
                if (!description) return null;
                let replaced = false;
                const sdp = description.sdp.split(/\\r?\\n/).flatMap(line => {
                    if (candidate.test(line)) {
                        if (replaced) return [];
                        replaced = true;
                        return [`a=candidate:1 1 UDP 2130706431 127.0.0.1 ${unreachablePort} typ host`];
                    }
                    if (line.startsWith('c=IN ')) return ['c=IN IP4 0.0.0.0'];
                    if (line.startsWith('m=')) return [line.replace(/^(m=\\w+ )\\d+ /, (_, prefix) => prefix + '9 ')];
                    if (line.startsWith('a=rtcp:')) return ['a=rtcp:9 IN IP4 0.0.0.0'];
                    return [line];
                }).join('\\r\\n');
                if (replaced) window.__routeChecks.redactedOffers++;
                return { type: description.type, sdp };
            }});
            const setRemote = peer.setRemoteDescription.bind(peer);
            peer.setRemoteDescription = description => {
                const candidates = description.sdp.split(/\\r?\\n/).filter(line => candidate.test(line));
                if (!candidates.length) throw new Error('The media server did not advertise a route');
                candidates.forEach(validateServerCandidate);
                window.__routeChecks.serverAnswers++;
                return setRemote(description);
            };
            const addIce = peer.addIceCandidate.bind(peer);
            peer.addIceCandidate = value => {
                if (value?.candidate) validateServerCandidate('a=' + value.candidate);
                return addIce(value);
            };
            return peer;
        };
        window.RTCPeerConnection.prototype = Original.prototype;
    })""" + f'({json.dumps({"mediaPort": media_port, "unreachablePort": unreachable_port})})')


def verify_concurrent_streams(pages, media_port, unreachable_port):
    alice, bob, carol, david = pages[:4]
    # Alice is sharing the fixture and Bob is watching. The other publishers
    # use independent generated canvases so they never need an OS picker.
    for page, color in zip((bob, carol, david), ('#c83c3c', '#348c55', '#335bc1')):
        if not page.evaluate('!!window.__routeChecks'):
            constrain_media_paths(page, media_port, unreachable_port)
        page.evaluate("""(color => {
            navigator.mediaDevices.getDisplayMedia = async () => {
                const canvas = document.createElement('canvas');
                canvas.width = 854; canvas.height = 480;
                const draw = canvas.getContext('2d');
                const stream = canvas.captureStream(0);
                const track = stream.getVideoTracks()[0];
                const settings = track.getSettings.bind(track);
                track.getSettings = () => ({ ...settings(), displaySurface: 'monitor' });
                let frame = 0;
                const timer = setInterval(() => {
                    if (track.readyState !== 'live') { clearInterval(timer); return; }
                    draw.fillStyle = color; draw.fillRect(0, 0, 854, 480);
                    draw.fillStyle = 'white'; draw.fillRect((frame++ * 7) % 754, 210, 100, 60);
                    track.requestFrame();
                }, 50);
                return stream;
            };
            document.querySelector('#sound').value = 'off';
            document.querySelector('#resolution').value = '480';
            document.querySelector('#share').click();
        })(""" + json.dumps(color) + ')', gesture=True)
        page.wait("document.querySelector('#status').textContent === 'Sharing through the Mumble server.'")
    for name in ('Bob', 'Carol', 'David'):
        button = """[...document.querySelectorAll('#people tr')].find(row =>
            row.querySelector('strong').textContent === %s)?.querySelector('button')""" % json.dumps(name)
        alice.wait(f"{button}?.textContent === 'Watch' && !({button}).hidden", timeout=30)
        alice.evaluate(f"({button}).click()", gesture=True)
    videos = """[...document.querySelectorAll('.watch-pane video')].filter(video => video.videoWidth && video.currentTime > 0)"""
    alice.wait(f"({videos}).length === 3", timeout=30)
    assert bob.evaluate("document.querySelector('#remote').videoWidth >= 640"), 'Bob lost playback while sharing'
    alice.evaluate("""[...document.querySelectorAll('.watch-pane')].find(pane =>
        pane.querySelector('h2').textContent === 'Bob').querySelector('[data-part=unwatch]').click()""", gesture=True)
    alice.wait(f"({videos}).length === 2")
    assert bob.evaluate("document.querySelector('#remote').videoWidth >= 640"), 'Stopping Bob’s tile stopped Alice’s publication'
    alice.evaluate("document.querySelector('#stop').click()", gesture=True)
    bob.wait("document.querySelector('#watch-section').hidden")
    alice.wait(f"document.querySelector('#preview-section').hidden && ({videos}).length === 2")
    print('PASS: four concurrent publishes, three watches while sharing, and independent stop controls', flush=True)


def main(preview=False, desktop_clients=False, media_port=64740, verify_locale=False, hold_open=True,
         *, packages=None, capture_fixture=None, stock_client_path=None):
    stock_files = {}
    if preview and not desktop_clients:
        if stock_client_path is None:
            raise ValueError('Integrated validation requires the official stock client path.')
        stock_files = read_stock_client(stock_client_path)
    identity = subprocess.check_output(['whoami'], text=True).strip()
    if 'codexsandbox' not in identity.lower(): raise RuntimeError('Live demo must remain in the command sandbox')
    release = json.loads((ROOT / 'preview' / 'version.json').read_text(encoding='utf-8')) if preview else None
    build = ROOT / 'build'
    package = build / f"{release['name']} {release['version']}" if preview else ROOT / 'dist'
    if packages:
        client_files = read_windows_package(packages[0], 'client', release)
        server_files = read_windows_package(packages[1], 'server', release)
        build = ROOT.parent / 'out' / 'screen-share-validation'
    elif preview:
        manifest_path = package / 'version.json'
        if not manifest_path.is_file():
            raise FileNotFoundError('Pass the split Windows ZIPs with --client-package and --server-package.')
        manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
        files = manifest['files']
        required = {'mumble.exe', 'mumble-server.exe', 'renamenoise.dll', 'speexdsp.dll'}
        if not required.issubset(files):
            raise RuntimeError('Preview manifest is missing required binaries')
        for name, expected in files.items():
            if Path(name).name != name or hashlib.sha256((package / name).read_bytes()).hexdigest().upper() != expected:
                raise RuntimeError(f'Preview binary does not match version.json: {name}')
    if not desktop_clients:
        fixtures = ROOT / 'build' / 'validation' if preview else ROOT / 'build'
        capture_fixture = (capture_fixture or fixtures / 'Release' / 'capture_window.exe').resolve()
        if not capture_fixture.is_file():
            raise FileNotFoundError(f'Capture fixture is missing: {capture_fixture}')
    work = create_session_directory(build, release['version'] if preview else 'standalone-plugin', desktop_clients)
    if packages:
        package = work / 'client'
        for directory, files in ((package, client_files), (work / 'server', server_files)):
            directory.mkdir()
            for filename, data in files.items():
                (directory / filename).write_bytes(data)
    stock_package = work / 'stock-client'
    if stock_files:
        stock_package.mkdir()
        for filename, data in stock_files.items():
            (stock_package / filename).write_bytes(data)
    if not desktop_clients:
        publish_session(build, work, desktop=False)
    processes, logs, pages = [], [], []
    blackhole = socket.socket(socket.AF_INET, socket.SOCK_DGRAM) if preview and not desktop_clients else None
    if blackhole: blackhole.bind(('127.0.0.1', 0))
    def launch(arguments, directory, environment=None, log_name='process.log'):
        log = (directory / log_name).open('w', encoding='utf-8'); logs.append(log)
        process = subprocess.Popen(arguments, env=environment, cwd=directory, stdout=log, stderr=log)
        processes.append(process)
        return process
    try:
        if preview:
            server = (work / 'server' if packages else package) / 'mumble-server.exe'
        else:
            server = extract_server(work)
        port = free_port(64739 if hold_open else 0)
        key, cert, _, digest = certificate(work, 'LocalMumbleDemo')
        welcome = ('Share a window from Sharer, then watch it from Viewer.' if desktop_clients
                   else 'Alice shares a sample window. Choose Watch in the Screen share panel.')
        config = work / 'server.ini'
        config.write_text('\n'.join([
            'host=127.0.0.1', f'port={port}', 'users=12', 'bonjour=false', 'ice=',
            'registerName=Mumble Screen Share', 'autobanAttempts=0',
            f'welcometext="{welcome}"',
            f'database={work.as_posix()}/server.sqlite', f'sslCert={cert.as_posix()}',
            f'sslKey={key.as_posix()}', f'logfile={work.as_posix()}/server.log']))
        server_env = dict(os.environ, MUMBLE_SCREEN_SHARE_PORT=str(media_port),
                          MUMBLE_SCREEN_SHARE_BIND_ADDRESS='127.0.0.1',
                          MUMBLE_SCREEN_SHARE_ADVERTISE_ADDRESS='127.0.0.1') if preview else None
        server_process = launch([str(server), '-fg', '-ini', str(config)], work, server_env)
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            if server_process.poll() is not None: raise RuntimeError('Server exited: ' + (work / 'process.log').read_text())
            try:
                with socket.create_connection(('127.0.0.1', port), timeout=.5): break
            except OSError: time.sleep(.2)
        else: raise RuntimeError('Local server did not start listening')
        print(f'LIVE SERVER READY: mumble://Preview@127.0.0.1:{port}/', flush=True)
        (work / 'connection.txt').write_text(f'mumble://Preview@127.0.0.1:{port}/')
        if desktop_clients:
            for name in ('Sharer', 'Viewer'):
                profile = work / name
                profile.mkdir()
                write_client_profile(profile, name, port, digest, deaf=False)
                write_client_launcher(work, package, name, release['version'], port)
            (work / 'Launch Both.cmd').write_text(
                '@echo off\ncall "%~dp0Launch Sharer.cmd"\ncall "%~dp0Launch Viewer.cmd"\n',
                encoding='ascii', newline='\r\n')
            (work / 'processes.json').write_text(json.dumps({'server': server_process.pid}))
            publish_session(build, work, desktop=True)
            print(f'DESKTOP SESSION READY: {work / "Launch Both.cmd"}', flush=True)
            while not (work / 'stop-demo').exists() and server_process.poll() is None:
                time.sleep(.5)
            return
        if verify_locale:
            verify_russian_client(package, work, port, digest, launch)
        source_args = [str(capture_fixture)]
        if preview: source_args.append('--measure-motion')
        source = launch(source_args, work, log_name='capture.log')
        source_title = 'Mumble-Screenshare-Test-Source'
        if preview:
            source_window = capture_source_window(source.pid)
            source_title += '-' + uuid.uuid4().hex[:12]
            assert USER32.SetWindowTextW(wintypes.HWND(source_window), source_title)
            title = ctypes.create_unicode_buffer(128)
            USER32.GetWindowTextW(wintypes.HWND(source_window), title, len(title))
            assert title.value == source_title, 'Cannot verify the exact test capture target'
        clients = []
        stock_client = None
        for name in (['Alice', 'Bob', 'Carol', 'David', 'Stock client'] if preview else ['Alice', 'Bob']):
            profile = work / name; profile.mkdir()
            hashes = set()
            if not preview:
                plugins = profile / 'Plugins'; plugins.mkdir()
                shutil.copy2(package / 'MumbleScreenshare.dll', plugins)
                (plugins / 'MumbleScreenshare').mkdir()
                (plugins / 'MumbleScreenshare' / 'settings.json').write_text(json.dumps({'iceServers': []}))
                dll = (plugins / 'MumbleScreenshare.dll').as_posix()
                hashes = {hashlib.sha1(path.encode()).hexdigest() for path in [dll, dll[0].lower() + dll[1:]]}
            plugins = {h: {'path': dll, 'enabled': name != 'Stock client', 'positional_data_enabled': False,
                           'keyboard_monitoring_allowed': True} for h in hashes}
            client_config = write_client_profile(profile, name, port, digest, deaf=True, plugins=plugins)
            debug_port = free_port()
            environment = os.environ.copy()
            environment['WEBVIEW2_USER_DATA_FOLDER'] = str(profile / 'webview-profile')
            environment['MUMBLE_SCREENSHARE_TRACE_FILE'] = str(profile / 'plugin-trace.log')
            environment['MUMBLE_SCREENSHARE_DEVTOOLS'] = '1'
            audio_option = '--mute-audio ' if preview else '--autoplay-policy=no-user-gesture-required '
            environment['WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS'] = (
                f'--remote-debugging-port={debug_port} --remote-debugging-address=127.0.0.1 '
                f'--single-process --in-process-gpu {audio_option}'
                '--disable-backgrounding-occluded-windows --disable-renderer-backgrounding '
                '--allow-loopback-in-peer-connection --disable-features=WebRtcHideLocalIpsWithMdns '
                f'--auto-select-desktop-capture-source={source_title}')
            executable = str(package / 'mumble.exe') if preview else r'C:\Program Files\Mumble\client\mumble.exe'
            if name == 'Stock client':
                stock_client = launch([str(stock_package / 'mumble.exe'), '--multiple', '--config', str(client_config),
                                       '--default-certificate-dir', str(profile), '--window-title-ext', 'Compatibility check',
                                       f'mumble://Stock@127.0.0.1:{port}/'], profile, environment)
                continue
            client = launch([executable, '--multiple', '--config', str(client_config),
                             '--default-certificate-dir', str(profile), '--window-title-ext', f"Screen Share {release['version']} - {name}" if preview else 'Local demo ' + name,
                             f'mumble://{name}@127.0.0.1:{port}/'], profile, environment)
            clients.append((client, name, debug_port))
        (work / 'processes.json').write_text(json.dumps({'server': server_process.pid,
            'clients': {name: client.pid for client, name, _ in clients}, 'captureSource': source.pid}))
        for index, (client, name, debug_port) in enumerate(clients):
            dismiss_startup_dialogs(client.pid)
            page = connect_page(debug_port); pages.append(page)
            counterpart = 'Bob' if name == 'Alice' else 'Alice'
            page.wait(f"[...document.querySelectorAll('#people strong')].some(x => x.textContent === '{counterpart}')", timeout=35)
            if blackhole: constrain_media_paths(page, media_port, blackhole.getsockname()[1])
            page.evaluate("""(() => { window.__demoPCs = []; const Native = window.RTCPeerConnection;
                window.RTCPeerConnection = function (...args) { const pc = new Native(...args); window.__demoPCs.push(pc); return pc; };
                window.__demoErrors = []; window.addEventListener('error', e => window.__demoErrors.push(e.message));
                window.addEventListener('unhandledrejection', e => window.__demoErrors.push(String(e.reason)));
            })()""")
            if preview:
                panel = docked_panel(client.pid)
                assert panel, f'{name} has no screen sharing panel inside Mumble'
                assert page.evaluate("document.documentElement.classList.contains('native-pane')")
                assert page.evaluate("getComputedStyle(document.querySelector('.channel-pane')).display === 'none'")
            else: position_client(client, name, index)
            print(f'PASS: {name} real client connected, native plugin sees both users', flush=True)
        if preview:
            preview_start = time.monotonic()
            alice_panel = docked_panel(clients[0][0].pid)
            assert not USER32.IsWindowVisible(alice_panel), 'The native pane should start hidden'
            pages[0].evaluate(f"window.__fixtureTrackLabel = 'window:{source_window}:0'")
            pages[0].evaluate("""(() => {
                window.__demoCancelPicker = true;
                const Processor = window.MediaStreamTrackProcessor;
                const cadence = window.__captureCadence = { frames: 0, gaps: 0 };
                window.MediaStreamTrackProcessor = class extends Processor {
                    constructor(options) {
                        super(options);
                        const getReader = this.readable.getReader.bind(this.readable);
                        this.readable.getReader = () => {
                            const reader = getReader();
                            const read = reader.read.bind(reader);
                            let last;
                            reader.read = async () => {
                                const result = await read();
                                if (result.value) {
                                    const timestamp = result.value.timestamp;
                                    ++cadence.frames;
                                    if (last !== undefined && timestamp - last > 50000) ++cadence.gaps;
                                    last = timestamp;
                                }
                                return result;
                            };
                            return reader;
                        };
                    }
                };
                const original = navigator.mediaDevices.getDisplayMedia.bind(navigator.mediaDevices);
                navigator.mediaDevices.getDisplayMedia = async options => {
                    window.__demoCaptureOptions = { audio: options.audio, systemAudio: options.systemAudio,
                        windowAudio: options.windowAudio, activation: navigator.userActivation.isActive };
                    if (window.__demoCancelPicker) {
                        await new Promise((_, reject) => {
                            window.__demoDismissPicker = () => reject(new DOMException('Picker dismissed.', 'NotAllowedError'));
                        });
                    }
                    const audio = new AudioContext();
                    window.__demoCaptureStage = 'requesting fixture video';
                    const display = await original({ ...options, audio: false });
                    const video = display.getVideoTracks()[0];
                    window.__demoSurface = video?.getSettings().displaySurface;
                    if (window.__demoSurface !== 'window' || video.label !== window.__fixtureTrackLabel) {
                        display.getTracks().forEach(track => track.stop());
                        void audio.close();
                        throw new Error('The picker returned a different capture source; stopped before publishing.');
                    }
                    window.__demoCaptureStage = 'starting test audio';
                    await audio.resume();
                    window.__demoCaptureStage = 'fixture video and test audio ready';
                    const oscillator = audio.createOscillator();
                    const gain = audio.createGain();
                    const destination = audio.createMediaStreamDestination();
                    gain.gain.value = 0;
                    oscillator.connect(gain); gain.connect(destination); oscillator.start();
                    display.addTrack(destination.stream.getAudioTracks()[0]);
                    window.__demoTone = () => {
                        const t = audio.currentTime;
                        gain.gain.setValueAtTime(0.06, t);
                        gain.gain.setValueAtTime(0, t + 3);
                    };
                    window.__demoMusic = () => {
                        if (display.getAudioTracks()[0].readyState !== 'live') return;
                        const beat = 0.44;
                        const notes = [60, 67, 64, 72, 57, 64, 60, 67, 53, 60, 57, 64, 55, 62, 59, 67];
                        const buffer = audio.createBuffer(1, Math.round(beat * notes.length * audio.sampleRate), audio.sampleRate);
                        const data = buffer.getChannelData(0);
                        notes.forEach((note, i) => {
                            const start = Math.round(i * beat * audio.sampleRate);
                            const end = Math.min(data.length, start + Math.round(beat * audio.sampleRate));
                            const frequency = 440 * 2 ** ((note - 69) / 12);
                            for (let j = start; j < end; j++) {
                                const t = (j - start) / audio.sampleRate;
                                const envelope = Math.min(1, t / 0.012, (beat - t) / 0.035) * Math.exp(-7 * t);
                                const phase = 2 * Math.PI * frequency * t;
                                data[j] = 0.15 * envelope * (Math.sin(phase) + 0.23 * Math.sin(2 * phase));
                            }
                        });
                        const source = audio.createBufferSource();
                        source.buffer = buffer; source.loop = true;
                        source.connect(destination); source.start();
                    };
                    return display;
                };
            })()""")
            default_limits = pages[0].evaluate("""({
                height: Number(document.querySelector('#resolution').value),
                fps: Number(document.querySelector('#framerate').value),
                audio: document.querySelector('#sound').value
            })""")
            assert default_limits == {'height': 1080, 'fps': 30, 'audio': 'application'}, default_limits
            native_user_labels(clients[0][0].pid, click_toolbar=True)
            pages[0].wait("typeof window.__demoDismissPicker === 'function'", timeout=10)
            assert pages[0].evaluate("window.__demoCaptureOptions.activation")
            assert pages[0].evaluate("""window.__demoCaptureOptions.audio && window.__demoCaptureOptions.systemAudio === 'exclude' &&
                window.__demoCaptureOptions.windowAudio === 'window'""")
            assert not USER32.IsWindowVisible(alice_panel), 'The picker must open before the split'
            pages[0].wait("!document.querySelector('#source-picker').hidden && innerWidth >= 500 && innerHeight >= 280")
            pages[0].evaluate("window.__demoCancelPicker = false; window.__demoDismissPicker()")
            pages[0].wait("!document.querySelector('#share').disabled && document.querySelector('#source-picker').hidden")
            assert not USER32.IsWindowVisible(alice_panel) and pages[0].evaluate("!document.querySelector('#preview').srcObject")
            print('PASS: native Share Screen requests capture with a gesture and cancellation leaves the split closed', flush=True)
            def start_fixture_capture():
                # The modal Windows picker is verified separately on the desktop.
                # The single-process sandbox exercises real capture from a visible pane.
                assert USER32.PostMessageW(wintypes.HWND(alice_panel), 0x8000 + 5, 1, 0)
                pages[0].wait("!document.hidden && innerWidth >= 300", timeout=8)
                pages[0].evaluate("document.querySelector('#share').click()", gesture=True)
            print('Playback verification uses the visible pane and the exact generated fixture.', flush=True)
            # The generated track checks transport, independently of Windows application-audio capture.
            pages[0].evaluate("document.querySelector('#sound').value = 'system'")
            preview_start = time.monotonic()
            start_fixture_capture()
        test_audio = not preview and (ROOT / 'build' / 'audio-demo-mode').exists()
        if not preview:
            audio_mode = 'system' if test_audio else 'off'
            pages[0].evaluate(f"document.querySelector('#sound').value = {json.dumps(audio_mode)}")
            pages[0].evaluate("document.querySelector('#share').click()", gesture=True)
        pages[0].wait("!document.querySelector('#preview-section').hidden", timeout=25)
        if preview:
            pages[0].wait("!document.hidden && innerWidth >= 300", timeout=8)
            assert USER32.IsWindowVisible(alice_panel), 'Selection should reveal the native pane'
            preview_seconds = time.monotonic() - preview_start
            assert pages[0].evaluate("""document.documentElement.classList.contains('sharing') &&
                document.querySelector('#audio-note').hidden &&
                !document.querySelector('#resolution').disabled && !document.querySelector('#framerate').disabled &&
                !document.querySelector('#stop').hidden""")
        native_audio_tracks = pages[0].evaluate("document.querySelector('#preview').srcObject.getAudioTracks().length")
        generated_audio = False
        if test_audio and not native_audio_tracks and (ROOT / 'build' / 'generated-audio-demo-mode').exists():
            # Explicit test source only: exercise native WebView2 audio transport
            # without claiming that the desktop picker captured Windows audio.
            pages[0].evaluate("""(async () => {
                const stream = document.querySelector('#preview').srcObject;
                const audio = new AudioContext(); await audio.resume();
                const oscillator = audio.createOscillator(); oscillator.frequency.value = 440;
                const gain = audio.createGain(); gain.gain.value = 0;
                const destination = audio.createMediaStreamDestination();
                oscillator.connect(gain); gain.connect(destination); oscillator.start();
                const track = destination.stream.getAudioTracks()[0]; stream.addTrack(track);
                window.__demoTone = () => { const t = audio.currentTime; gain.gain.cancelScheduledValues(t);
                    gain.gain.setValueAtTime(0,t); gain.gain.linearRampToValueAtTime(0.06,t+.02);
                    gain.gain.setValueAtTime(0.06,t+.8); gain.gain.linearRampToValueAtTime(0,t+.85); };
                const timer = setInterval(window.__demoTone, 8000);
                const stop = track.stop.bind(track); track.stop = () => { stop(); clearInterval(timer); void audio.close(); };
            })()""", gesture=True)
            generated_audio = True
            pages[0].evaluate("document.querySelector('#status').textContent = 'Generated test audio. Windows source-audio capture is not verified.'")
            print('TEST AUDIO SOURCE: generated 440 Hz tone; this does NOT validate Windows audio capture.', flush=True)
        pages[1].wait("[...document.querySelectorAll('#people button')].some(b=>!b.hidden && !b.disabled && b.textContent === 'Watch')", timeout=35)
        if preview:
            publisher = pages[1].evaluate("""(() => {
                const row = [...document.querySelectorAll('#people tr')].find(r => r.querySelector('strong')?.textContent === 'Alice');
                return Number(row.dataset.peer);
            })()""")
            assert publisher, 'Publisher session ID missing'
            labels = native_user_labels(clients[1][0].pid)
            print(f'NATIVE CHANNEL TREE LABELS: {labels}', flush=True)
            assert any('Alice [Live]' in label for label in labels)
            assert 'Share Screen' in labels, 'The native Share Screen toolbar button is missing'
            watch_start = time.monotonic()
            USER32.PostMessageW(docked_panel(clients[1][0].pid), 0x8000 + 6, publisher, 0)
            pages[1].wait("!document.hidden && innerWidth >= 300", timeout=8)
            generated_audio = True
        else:
            pages[1].evaluate("[...document.querySelectorAll('#people button')].find(b=>!b.hidden && !b.disabled && b.textContent === 'Watch').click()", gesture=True)
        pages[1].wait("document.querySelector('#remote').videoWidth > 0 && document.querySelector('#remote').currentTime > 0", timeout=90)
        if preview:
            watch_seconds = time.monotonic() - watch_start
            print(f'PREVIEW VISIBLE after {preview_seconds:.2f}s; FIRST WATCH FRAME after {watch_seconds:.2f}s', flush=True)
            assert pages[0].evaluate("window.__demoSurface === 'window'")
            assert pages[0].evaluate("""window.__demoCaptureOptions.audio && window.__demoCaptureOptions.systemAudio === 'include' &&
                window.__demoCaptureOptions.windowAudio === 'system'""")
            assert USER32.GetWindowLongW(source_window, -16) & 0x00C40000, 'Initial fixture should have a window frame'
            framed_pixels = check_capture_edges(pages[1], source_window)
            assert 1800 <= framed_pixels['width'] <= 1920 and 1000 <= framed_pixels['height'] <= 1080, framed_pixels
            print('PASS: all client edges reach the decoded frame and the title bar is gone', flush=True)
        assert pages[1].evaluate("!document.querySelector('#remote').controls")
        if generated_audio:
            if preview:
                pages[1].wait("""(() => {
                    const video = document.querySelector('#remote');
                    return video.srcObject?.getAudioTracks().length && !video.paused && !video.muted && video.volume === 0.8;
                })()""", timeout=12)
                print('PASS: first Watch starts unmuted playback without a WebView gesture or volume change', flush=True)
                pages[1].evaluate("""(async () => {
                    const audio = new AudioContext();
                    const track = document.querySelector('#remote').srcObject.getAudioTracks()[0];
                    const input = audio.createMediaStreamSource(new MediaStream([track]));
                    const analyser = audio.createAnalyser();
                    const silent = audio.createGain();
                    silent.gain.value = 0;
                    input.connect(analyser); analyser.connect(silent); silent.connect(audio.destination);
                    await audio.resume();
                    const samples = new Float32Array(analyser.fftSize);
                    window.__demoAudioPeak = () => {
                        analyser.getFloatTimeDomainData(samples);
                        return Math.max(...samples.map(Math.abs));
                    };
                    window.__demoAudioContext = audio;
                })()""", gesture=True)
            pages[0].evaluate('window.__demoTone()')
            pages[1].wait("window.__demoAudioPeak() > 0.005" if preview else """(async () => { for (const pc of window.__demoPCs) for (const s of (await pc.getStats()).values())
                if (s.type === 'inbound-rtp' && s.kind === 'audio' && s.totalAudioEnergy > 0.0001) return true; return false; })()""", timeout=15)
            (work / 'generated-audio-result.json').write_text(json.dumps({'nativeClients':True,'generatedToneDecoded':True,'windowsAudioCaptureVerified':False}))
            print('PASS: native Mumble/WebView2 clients decode non-silent generated test audio', flush=True)
        if preview:
            pages[1].wait("[...document.querySelectorAll('#people strong')].some(x => x.textContent === 'Stock')", timeout=15)
            assert stock_client and stock_client.poll() is None
            print('PASS: hash-verified stock Mumble 1.5.939 x64 joined the relay', flush=True)
            for page in pages[:2]:
                page.wait("""(async mediaPort => {
                    if (window.__demoPCs.length !== 1) return false;
                    const stats = await window.__demoPCs[0].getStats();
                    const transport = [...stats.values()].find(s => s.type === 'transport' && s.selectedCandidatePairId);
                    return stats.get(stats.get(transport?.selectedCandidatePairId)?.remoteCandidateId)?.port === mediaPort;
                })""" + f"({media_port})", timeout=15)
                checks = page.evaluate('window.__routeChecks')
                assert checks['redactedOffers'] > 0 and checks['serverAnswers'] == 1, checks
            print('PASS: relay playback with all client-advertised ICE addresses replaced by an unreachable endpoint', flush=True)
            bob = pages[1]
            root = USER32.GetAncestor(docked_panel(clients[1][0].pid), 2)
            initial = wintypes.RECT(); USER32.GetWindowRect(root, ctypes.byref(initial))
            frame_flags = 0x00C40000  # WS_CAPTION | WS_THICKFRAME
            initial_style = USER32.GetWindowLongW(root, -16)
            bob.evaluate("document.querySelector('#fullscreen').click()", gesture=True)
            bob.wait("document.documentElement.classList.contains('host-fullscreen')")
            bob.wait("Math.abs(innerWidth - screen.width) <= 2 && Math.abs(innerHeight - screen.height) <= 2")
            assert USER32.GetWindowLongW(root, -16) & frame_flags == 0
            assert USER32.GetAncestor(docked_panel(clients[1][0].pid), 2) == root
            client_bounds = wintypes.RECT(); USER32.GetClientRect(root, ctypes.byref(client_bounds))
            assert abs(bob.evaluate('innerWidth * devicePixelRatio') - client_bounds.right) <= 5
            assert abs(bob.evaluate('innerHeight * devicePixelRatio') - client_bounds.bottom) <= 5
            assert bob.evaluate("""(() => {
                const controls = document.querySelector('.live-controls').getBoundingClientRect();
                const stop = document.querySelector('#unwatch').getBoundingClientRect();
                const fullscreen = document.querySelector('#fullscreen').getBoundingClientRect();
                return stop.left < controls.left + controls.width / 4 &&
                    fullscreen.right > controls.right - controls.width / 4;
            })()""")
            bob.wait("document.querySelector('#remote').closest('.watch-pane').classList.contains('controls-idle')", timeout=6)
            assert bob.evaluate("document.querySelector('#remote').getBoundingClientRect().height >= innerHeight - 2")
            bob.evaluate("document.querySelector('#remote').dispatchEvent(new PointerEvent('pointermove', {bubbles:true}))")
            assert bob.evaluate("!document.querySelector('#remote').closest('.watch-pane').classList.contains('controls-idle')")
            bob.evaluate("document.querySelector('#fill').click()", gesture=True)
            assert bob.evaluate("getComputedStyle(document.querySelector('#remote')).objectFit === 'cover'")
            bob.evaluate("document.querySelector('#fill').click()", gesture=True)
            assert bob.evaluate("getComputedStyle(document.querySelector('#remote')).objectFit === 'contain'")
            bob.wait("document.querySelectorAll('#voice-overlay li').length === 5")
            assert bob.evaluate("document.querySelector('#voice-overlay li .overlay-name')?.textContent === 'Alice'")
            assert bob.evaluate("document.querySelector('#voice-overlay li .overlay-sharing') !== null")
            stock_session = bob.evaluate("""Number([...document.querySelectorAll('#people tr')]
                .find(row => row.querySelector('strong')?.textContent === 'Stock').dataset.peer)""")
            trace = (work / 'Bob' / 'plugin-trace.log').read_text().splitlines()
            connection = int(next(line.split()[-1] for line in reversed(trace) if 'Active Mumble connection' in line))
            panel = docked_panel(clients[1][0].pid)
            # Inject a speaking state through the native message handler without opening a microphone.
            USER32.PostMessageW(panel, 0x8000 + 8, (connection << 32) | stock_session, 1)
            bob.wait(f"document.querySelector('#voice-overlay li[data-peer=\"{stock_session}\"][data-voice=talking] img[alt=Talking]')?.complete")
            assert bob.evaluate("document.querySelector('#voice-overlay img[alt=Talking]').naturalWidth > 0")
            USER32.PostMessageW(panel, 0x8000 + 8, (connection << 32) | stock_session, 0)
            bob.wait(f"document.querySelector('#voice-overlay li[data-peer=\"{stock_session}\"][data-voice=passive]') !== null")
            assert bob.evaluate("document.querySelectorAll('#voice-overlay li').length === 5")
            bob.evaluate("document.querySelector('#remote').dispatchEvent(new MouseEvent('contextmenu', {bubbles:true, clientX:220, clientY:120}))", gesture=True)
            bob.wait("!document.querySelector('#volume-menu').hidden")
            bob.evaluate("""(() => { const volume = document.querySelector('#menu-volume');
                volume.value = 25; volume.dispatchEvent(new Event('input'));
            })()""", gesture=True)
            assert bob.evaluate("document.querySelector('#remote').volume === 0.25")
            assert bob.evaluate("document.querySelector('#volume-value').textContent === '25%'")
            bob.evaluate("document.querySelector('#mute').click()", gesture=True)
            assert bob.evaluate("document.querySelector('#remote').muted")
            bob.evaluate("document.querySelector('#voice-deafen').click()", gesture=True)
            bob.wait("document.querySelector('#voice-deafen').textContent === 'Deafen'")
            assert bob.evaluate("document.querySelector('#voice-mute').textContent === 'Unmute mic'")
            bob.evaluate("document.querySelector('#voice-deafen').click()", gesture=True)
            bob.wait("document.querySelector('#voice-deafen').textContent === 'Undeafen'")
            bob.evaluate("document.dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape' }))", gesture=True)
            bob.wait("document.querySelector('#volume-menu').hidden && document.documentElement.classList.contains('host-fullscreen')")
            bob.evaluate("document.dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape' }))", gesture=True)
            bob.wait("!document.documentElement.classList.contains('host-fullscreen')")
            restored = wintypes.RECT(); USER32.GetWindowRect(root, ctypes.byref(restored))
            assert USER32.GetWindowLongW(root, -16) & frame_flags == initial_style & frame_flags
            assert restored.right - restored.left == initial.right - initial.left
            assert restored.bottom - restored.top == initial.bottom - initial.top
            assert bob.evaluate("document.querySelector('#remote').videoWidth > 0")
            print('PASS: borderless fullscreen overlays sharing and speaking, audio controls work, and Escape restores the split', flush=True)
            bob.evaluate("""(() => {
                const devices = navigator.mediaDevices;
                const original = devices.getDisplayMedia;
                const remote = document.querySelector('#remote');
                const picker = window.__watchPicker = {
                    stream: remote.srcObject,
                    restore: () => { devices.getDisplayMedia = original; }
                };
                devices.getDisplayMedia = () => new Promise((_, reject) => {
                    picker.dismiss = () => {
                        picker.framesAtDismiss = remote.getVideoPlaybackQuality().totalVideoFrames;
                        reject(new DOMException('Picker dismissed.', 'NotAllowedError'));
                    };
                });
            })()""")
            try:
                native_user_labels(clients[1][0].pid, click_toolbar=True)
                bob.wait("typeof window.__watchPicker.dismiss === 'function'", timeout=10)
                bob.wait("!document.querySelector('#source-picker').hidden && document.querySelector('#leave-picker').hidden")
                watch_visible = """!document.hidden && !document.querySelector('#watch-section').hidden &&
                    document.querySelector('#remote').srcObject === window.__watchPicker.stream &&
                    !document.querySelector('#preview').srcObject &&
                    window.__demoPCs.length === 1 && window.__demoPCs[0].connectionState === 'connected'"""
                assert USER32.IsWindowVisible(panel) and bob.evaluate(watch_visible)
                bob.evaluate("window.__watchPicker.dismiss()")
                bob.wait("document.querySelector('#status').textContent === 'No source was shared.'")
                bob.wait(watch_visible + """ && document.querySelector('#remote').getVideoPlaybackQuality().totalVideoFrames >
                    window.__watchPicker.framesAtDismiss""", timeout=8)
                assert USER32.IsWindowVisible(panel), 'Dismissing the picker hid the live stream'
            finally:
                bob.evaluate("window.__watchPicker.restore(); delete window.__watchPicker")
            print('PASS: dismissing the toolbar picker while watching keeps the same stream playing in the visible pane', flush=True)
            for height, fps in ((480, 24), (1080, 30)):
                pages[0].evaluate(f"""(() => {{
                    const resolution = document.querySelector('#resolution');
                    const framerate = document.querySelector('#framerate');
                    resolution.value = '{height}';
                    framerate.value = '{fps}';
                    resolution.dispatchEvent(new Event('change'));
                }})()""")
                pages[0].wait(f"""window.__demoPCs[0].getSenders().some(sender =>
                    sender.track?.kind === 'video' && sender.getParameters().encodings[0]?.maxFramerate === {fps})""")
                bob.wait(f"""(() => {{
                    const video = document.querySelector('#remote');
                    return video.videoHeight > {height - 20} && video.videoHeight <= {height}
                        && video.videoWidth <= {round(height * 8 / 9) * 2};
                }})()""")
            assert bob.evaluate("window.__demoPCs.length === 1 && window.__demoPCs[0].connectionState === 'connected'")
            print('PASS: changing the resolution and FPS caps updates the live stream without reconnecting', flush=True)
            pages[0].evaluate('window.__demoMusic()')
            bob.wait("window.__demoAudioPeak() > 0.005")
            single_playback = measure_playback(pages[0], [('Bob', bob)], seconds=10)
            (work / 'playback-solo.json').write_text(json.dumps(single_playback, indent=2))
            print(f'PLAYBACK WITH ONE VIEWER: {single_playback}', flush=True)
            for (client, name, _), page in zip(clients[2:], pages[2:]):
                page.evaluate("localStorage.setItem('mumble-screenshare.volume', JSON.stringify({volume: 0, muted: true}))")
                USER32.PostMessageW(docked_panel(client.pid), 0x8000 + 6, publisher, 0)
                page.wait("document.querySelector('#remote').videoWidth >= 640 && document.querySelector('#remote').currentTime > 0")
                print(f'PASS: {name} joined the active share', flush=True)
            carol = pages[2]
            carol.evaluate("document.querySelector('#unwatch').click()", gesture=True)
            carol.wait("window.__demoPCs.at(-1)?.connectionState === 'closed'")
            USER32.PostMessageW(docked_panel(clients[2][0].pid), 0x8000 + 6, publisher, 0)
            carol.wait("window.__demoPCs.length === 2 && document.querySelector('#remote').videoWidth >= 640 && document.querySelector('#remote').currentTime > 0")
            print('PASS: a viewer leaves and rejoins while other viewers stay connected', flush=True)
            viewers = [(name, page) for (_, name, _), page in zip(clients[1:], pages[1:])]
            routes = {name: page.evaluate('window.__routeChecks')
                      for (_, name, _), page in zip(clients, pages)}
            assert all(route['redactedOffers'] > 0 and route['serverAnswers'] >= 1 for route in routes.values()), routes
            (work / 'network-path.json').write_text(json.dumps({
                'advertisedClientEndpointsReachable': False,
                'acceptedRemoteCandidate': {'address': '127.0.0.1', 'port': media_port},
                'clients': routes, 'loopbackSimulation': True,
            }, indent=2))
            playback_timing = measure_playback(pages[0], viewers)
            (work / 'playback.json').write_text(json.dumps(playback_timing, indent=2))
            playback = playback_timing['viewers']
            print(f'PLAYBACK WITH {len(viewers)} SIMULTANEOUS VIEWERS: {playback_timing}', flush=True)
            assert all(1800 <= sample['resolution'][0] <= 1920 and 1000 <= sample['resolution'][1] <= 1080
                       and sample['decodedFps'] >= 15 and sample['freezes'] <= 1 for sample in playback), playback
            for page in pages[2:]:
                page.evaluate("document.querySelector('#unwatch').click()", gesture=True)
            cover = cover_capture_window(source_window)
            try:
                before_cover = playback_sample(bob)['decoded']
                bob.wait(f"""(async () => {{
                    const stats = await window.__demoPCs.at(-1).getStats();
                    return [...stats.values()].some(s => s.type === 'inbound-rtp' && s.kind === 'video' &&
                        s.framesDecoded >= {before_cover + 10});
                }})()""")
                check_capture_edges(bob, source_window)
                assert bob.evaluate("document.querySelector('#held-picture').hidden")
            finally:
                USER32.DestroyWindow(wintypes.HWND(cover))
            print('PASS: an overlapping window does not replace or suspend the selected source', flush=True)

            assert USER32.ShowWindowAsync(wintypes.HWND(source_window), 6)
            try:
                bob.wait("""!document.querySelector('#held-frame').hidden &&
                    document.querySelector('#source-status').textContent === 'Shared window is minimized'""", timeout=10)
                assert bob.evaluate("""(() => {
                    const frame = document.querySelector('#held-frame');
                    const pixel = frame.getContext('2d').getImageData(frame.width / 2, frame.height / 2, 1, 1).data;
                    return getComputedStyle(frame).filter.includes('blur(') && pixel[2] > 45;
                })()"""), 'The remembered frame should contain the real picture'
                bob.wait("window.__demoAudioPeak() > 0.005")
                assert bob.evaluate("window.__demoPCs.at(-1).connectionState === 'connected'")
            finally:
                USER32.ShowWindowAsync(wintypes.HWND(source_window), 9)
            bob.wait("document.querySelector('#held-picture').hidden && !document.querySelector('#source-status').textContent")
            check_capture_edges(bob, source_window)
            assert bob.evaluate("window.__demoPCs.length === 1 && window.__demoPCs[0].connectionState === 'connected'")
            print('PASS: minimizing holds a blurred frame with live audio, and restoring resumes the same stream', flush=True)

            crash_client, _, crash_port = clients[3]
            trace = work / 'David' / 'plugin-trace.log'
            previous_starts = trace.read_text().count('Web page ready; native bridge active')
            try: pages[3].call('Page.crash')
            except (OSError, EOFError, ConnectionError): pass
            deadline = time.monotonic() + 22
            while time.monotonic() < deadline:
                assert crash_client.poll() is None, 'Closing a WebView renderer exited Mumble'
                if trace.read_text().count('Web page ready; native bridge active') > previous_starts: break
                time.sleep(.2)
            else: raise AssertionError('The screen sharing pane did not recover from a renderer crash')
            pages[3].close()
            pages[3] = connect_page(crash_port)
            pages[3].wait("[...document.querySelectorAll('#people strong')].some(element => element.textContent === 'Alice')")
            assert bob.evaluate("document.querySelector('#remote').videoWidth >= 640")
            print('PASS: Mumble survived a WebView renderer crash and reopened the pane while Bob kept watching', flush=True)
            pages[0].evaluate("document.querySelector('#stop').click()", gesture=True)
            bob.wait("document.querySelector('#watch-section').hidden")
            pages[0].wait("document.hidden && document.querySelector('#preview-section').hidden")
            assert not USER32.IsWindowVisible(docked_panel(clients[0][0].pid)), 'Stopping should close the share split'
            USER32.PostMessageW(source_window, 0x8000 + 21, 1, 0)
            source_bounds = wait_for_fullscreen_source(source_window)
            start_fixture_capture()
            pages[0].wait("!document.querySelector('#preview-section').hidden", timeout=25)
            assert pages[0].evaluate("window.__demoSurface === 'window'")
            bob.wait("""(() => {
                const row = [...document.querySelectorAll('#people tr')].find(row => row.querySelector('strong')?.textContent === 'Alice');
                const button = row?.querySelector('button');
                return button?.textContent === 'Watch' && !button.disabled && !button.hidden;
            })()""", timeout=30)
            USER32.PostMessageW(docked_panel(clients[1][0].pid), 0x8000 + 6, publisher, 0)
            bob.wait("document.querySelector('#remote').videoWidth >= 640 && document.querySelector('#remote').currentTime > 0")
            fullscreen_pixels = check_capture_edges(bob, source_window, fullscreen=True)
            assert 1800 <= fullscreen_pixels['width'] <= 1920 and 1000 <= fullscreen_pixels['height'] <= 1080, fullscreen_pixels
            USER32.PostMessageW(source_window, 0x8000 + 22, 0, 0)
            bob.wait(f"Math.max(...(({CAPTURE_EDGES})?.top ?? [255])) < 120", timeout=8)
            pages[0].evaluate('window.__demoMusic()')
            bob.evaluate("document.querySelector('#fullscreen').click()", gesture=True)
            bob.wait("document.documentElement.classList.contains('host-fullscreen') && Math.abs(innerHeight - screen.height) <= 2")
            bob.wait("document.querySelector('#remote').closest('.watch-pane').classList.contains('controls-idle')", timeout=6)
            fullscreen_image = bob.call('Page.captureScreenshot', {'format':'png'})['data']
            (work / 'Fullscreen.png').write_bytes(base64.b64decode(fullscreen_image))
            bob.evaluate("document.dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape' }))", gesture=True)
            bob.wait("!document.documentElement.classList.contains('host-fullscreen')")
            (work / 'capture-edges.json').write_text(json.dumps({
                'framedWindow': framed_pixels, 'fullscreenWindow': fullscreen_pixels,
                'fullscreenSourceBounds': source_bounds, 'defaultCaptureLimits': default_limits,
            }, indent=2))
            print('PASS: a new share of an already-fullscreen window keeps all four content edges', flush=True)
        else:
            USER32.ShowWindow(plugin_window(clients[1][0].pid), 5)
            USER32.SetForegroundWindow(plugin_window(clients[1][0].pid))
            pages[1].call('Emulation.setFocusEmulationEnabled', {'enabled': True})
            pages[1].click('#fullscreen')
            pages[1].wait("document.documentElement.classList.contains('host-fullscreen')")
            bounds = wintypes.RECT(); USER32.GetWindowRect(plugin_window(clients[1][0].pid), ctypes.byref(bounds))
            assert bounds.right - bounds.left == USER32.GetSystemMetrics(0) and bounds.bottom - bounds.top == USER32.GetSystemMetrics(1)
            pages[1].click('#fullscreen')
            pages[1].wait("!document.documentElement.classList.contains('host-fullscreen')")
        for index, page in enumerate(pages[:2]):
            screenshot = page.call('Page.captureScreenshot', {'format':'png'})['data']
            (work / ('Alice.png' if index == 0 else 'Bob.png')).write_bytes(base64.b64decode(screenshot))
        print(f"PASS: actual window video from Alice to Bob via {'server relay' if preview else 'direct WebRTC'}", flush=True)
        audio_received = preview and generated_audio
        if test_audio:
            tracks = pages[0].evaluate("document.querySelector('#preview').srcObject.getAudioTracks().map(t=>({state:t.readyState,label:t.label}))")
            print(f'NATIVE AUDIO CAPTURE TRACKS: {tracks}', flush=True)
            if tracks:
                # Only our generated source window is captured, never the desktop or microphone.
                callback_type = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
                @callback_type
                def play_tone(hwnd, _):
                    pid = wintypes.DWORD(); USER32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
                    if pid.value == source.pid: USER32.PostMessageW(hwnd, 0x8000 + 20, 0, 0)
                    return True
                if generated_audio: pages[0].evaluate('window.__demoTone()')
                else: USER32.EnumWindows(play_tone, 0)
                deadline = time.monotonic() + 12
                while time.monotonic() < deadline:
                    level = pages[1].evaluate("Number(document.querySelector('#audio-level').value)")
                    if level > 0.001: audio_received = True; break
                    time.sleep(.2)
                print(f'NATIVE CLIENT AUDIO: decoded non-silent signal received={audio_received}; generatedSource={generated_audio}', flush=True)
            else: print('NATIVE AUDIO NOT PASSED: WebView2 did not supply an audio track for the selected window.', flush=True)
        if preview and not hold_open:
            verify_concurrent_streams(pages, media_port, blackhole.getsockname()[1])
        (work / 'result.json').write_text(json.dumps({'multiStreamTested': preview and not hold_open, 'connectedClients': len(clients) + int(preview), 'stockClientJoined': preview, 'serverMediaPort': media_port if preview else None, 'realMumbleSignaling': True, 'realWindowCapture': True, 'videoReceived': True,
                                                     'stockClientSha256': hashlib.sha256(stock_files['mumble.exe']).hexdigest() if stock_files else None,
                                                     'builtInScreenShare': preview, 'previewSeconds': preview_seconds if preview else None,
                                                     'watchSeconds': watch_seconds if preview else None,
                                                     'simultaneousViewersTested': len(playback) if preview else 1,
                                                     'viewerRejoined': preview,
                                                     'browserRecovery': preview,
                                                     'fullscreenRestored': preview, 'liveSampleAudio': preview,
                                                     'serverOnlyIceTested': preview,
                                                     'framedWindowChromeRemoved': preview, 'fullscreenWindowCaptured': preview,
                                                     'coveredWindowCaptured': preview, 'minimizedWindowHeldFrame': preview,
                                                     'mockPickerCanceledBeforePane': preview,
                                                     'nativeWindowsPickerVerified': False,
                                                     'fixtureCaptureStart': 'visible media pane' if preview else 'plugin window',
                                                     'liveCaptureLimits': preview, 'paneClosedOnStop': preview,
                                                     'audioRequested': test_audio or preview, 'nativeAudioCaptured': bool(native_audio_tracks) and not generated_audio,
                                                     'generatedTestAudio': generated_audio, 'decodedAudioReceived': audio_received}))
        if not hold_open:
            print(f'VALIDATION COMPLETE. Results: {work / "result.json"}', flush=True)
            return
        print(f'LIVE DEMO OPEN. Connect: mumble://Preview@127.0.0.1:{port}/\nARTIFACTS: {work}\nTo stop, create: {work / "stop-demo"}', flush=True)
        while not (work / 'stop-demo').exists() and server_process.poll() is None:
            time.sleep(.5)
    except Exception:
        print(f'DEMO FAILED. Logs: {work}', flush=True)
        for index, page in enumerate(pages):
            try:
                diagnostic = page.evaluate("""(() => ({
                    status: document.querySelector('#status').textContent,
                    captureStage: window.__demoCaptureStage,
                    watch: document.querySelector('#watch-status').textContent,
                    audio: document.querySelector('#capture-audio').textContent,
                    errors: window.__demoErrors,
                    pcs: window.__demoPCs?.map(pc => ({state:pc.connectionState, ice:pc.iceConnectionState,
                      localType:pc.localDescription?.type, remoteType:pc.remoteDescription?.type})),
                    fullscreenEnabled: document.fullscreenEnabled, focused: document.hasFocus()
                }))()""")
                (work / f'diagnostics-{index}.json').write_text(json.dumps(diagnostic, indent=2))
                stats = page.evaluate("""(async () => {
                    const reports = await Promise.all((window.__demoPCs || []).map(pc => pc.getStats()));
                    return reports.map(report => [...report.values()]
                        .filter(s => ['media-source', 'inbound-rtp', 'outbound-rtp'].includes(s.type) && s.kind === 'audio'));
                })()""")
                (work / f'audio-stats-{index}.json').write_text(json.dumps(stats, indent=2))
                print(f'CLIENT {index} DIAGNOSTICS: ' + json.dumps(diagnostic), flush=True)
                screenshot = page.call('Page.captureScreenshot', {'format':'png'})['data']
                (work / f'failure-{index}.png').write_bytes(base64.b64decode(screenshot))
            except Exception as diagnostic_error: print(f'Diagnostic read failed: {diagnostic_error}', flush=True)
        raise
    finally:
        if blackhole: blackhole.close()
        for page in pages:
            try: page.close()
            except OSError: pass
        for process in reversed(processes):
            if process.poll() is None: process.terminate()
            process.wait(timeout=10)
        for log in logs: log.close()

if __name__ == '__main__': main()
