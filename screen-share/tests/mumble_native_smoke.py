"""Run native loopback validation, prepare a desktop demo, or test the standalone DLL."""
import argparse
import ctypes
import base64
from ctypes import wintypes
import hashlib
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import time
import urllib.request
import uuid
from cdp_client import CDP

ROOT = Path(__file__).resolve().parents[1]
USER32 = ctypes.windll.user32

def plugin_window(pid):
    found = []
    callback_type = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    @callback_type
    def callback(hwnd, _):
        owner = wintypes.DWORD()
        USER32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        name = ctypes.create_unicode_buffer(256)
        USER32.GetClassNameW(hwnd, name, 256)
        if owner.value == pid and name.value == 'MumbleScreensharePluginV1':
            found.append(hwnd)
        return True
    USER32.EnumWindows(callback, 0)
    return found[0] if found else None

def dismiss_startup_dialogs(pid):
    callback_type = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    @callback_type
    def callback(hwnd, _):
        owner = wintypes.DWORD()
        USER32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if owner.value == pid:
            title = ctypes.create_unicode_buffer(512)
            USER32.GetWindowTextW(hwnd, title, 512)
            if any(word in title.value.lower() for word in ['mumble server connect', 'connect to server', 'certificate wizard', 'certificate management']):
                USER32.PostMessageW(hwnd, 0x0010, 0, 0)
        return True
    USER32.EnumWindows(callback, 0)

def main():
    identity = subprocess.check_output(['whoami'], text=True).strip()
    in_vm = (os.environ.get('MUMBLE_TEST_VM_ROOT') == str(ROOT)
             and identity.lower().endswith('\\wdagutilityaccount'))
    if 'codexsandbox' not in identity.lower() and not in_vm:
        raise RuntimeError('This unsigned plugin test requires Codex sandbox or the prepared Windows Sandbox VM.')
    print(f'SANDBOX: {identity}', flush=True)
    work = ROOT / 'build' / f'mumble-native-{uuid.uuid4().hex[:8]}'
    plugins = work / 'Plugins'
    plugins.mkdir(parents=True)
    shutil.copy2(ROOT / 'dist' / 'MumbleScreenshare.dll', plugins)
    (plugins / 'MumbleScreenshare').mkdir()  # Optional configuration only; UI must load from DLL resources.
    (plugins / 'MumbleScreenshare' / 'settings.json').write_text(json.dumps({'iceServers': []}))
    database = work / 'mumble.sqlite'
    database.touch()
    dll_path = (plugins / 'MumbleScreenshare.dll').as_posix()
    hashes = {hashlib.sha1(path.encode()).hexdigest() for path in [dll_path, dll_path[0].lower() + dll_path[1:]]}
    config = work / 'mumble.json'
    # Avoid a first-run modal certificate wizard. Use a throwaway identity generated
    # inside this sandbox; never read or copy the user's Mumble identity.
    if in_vm:
        shutil.copy2(ROOT / 'tests' / 'sandbox-identity.p12', work / 'identity.p12')
    else:
        openssl = r'C:\Program Files\Git\usr\bin\openssl.exe'
        subprocess.run([openssl, 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '2',
                        '-subj', '/CN=MumbleSandboxTest', '-keyout', str(work / 'identity.key'),
                        '-out', str(work / 'identity.pem')], check=True, capture_output=True)
        subprocess.run([openssl, 'pkcs12', '-export', '-out', str(work / 'identity.p12'),
                        '-inkey', str(work / 'identity.key'), '-in', str(work / 'identity.pem'),
                        '-passout', 'pass:'], check=True, capture_output=True)
    config.write_text(json.dumps({
        'settings_version': 1, 'mumble_has_quit_normally': True,
        'certificate': base64.b64encode((work / 'identity.p12').read_bytes()).decode(),
        'misc': {'database_location': database.as_posix(), 'audio_wizard_has_been_shown': True},
        'audio': {'mute': True, 'deaf': True},
        'update': {'check_for_updates': False, 'check_for_plugin_updates': False, 'auto_update_plugins': False},
        'ui': {'send_usage_statistics': False},
        'plugins': {h: {'path': dll_path, 'enabled': True, 'positional_data_enabled': False,
                       'keyboard_monitoring_allowed': True} for h in hashes}
    }), encoding='utf-8')
    with socket.socket() as sock:
        sock.bind(('127.0.0.1', 0)); port = sock.getsockname()[1]
    environment = os.environ.copy()
    environment['WEBVIEW2_USER_DATA_FOLDER'] = str(work / 'webview-profile')
    environment['MUMBLE_SCREENSHARE_TRACE_FILE'] = str(work / 'plugin-trace.log')
    environment['MUMBLE_SCREENSHARE_DEVTOOLS'] = '1'
    (work / 'run.json').write_text(json.dumps({'port': port}), encoding='utf-8')
    environment['WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS'] = (
        f'--remote-debugging-port={port} --remote-debugging-address=127.0.0.1 '
        '--disable-gpu --enable-logging --v=1 '
        '--autoplay-policy=no-user-gesture-required --allow-loopback-in-peer-connection '
        '--disable-features=WebRtcHideLocalIpsWithMdns '
        '--auto-select-desktop-capture-source=Mumble-Screenshare-Test-Source')
    if not in_vm:
        # Restricted-token WebView2 cannot start its sandboxed GPU subprocess.
        # In-process rendering avoids nested sandbox creation for this test only.
        # The enclosing Codex Windows filesystem/network sandbox remains enforced.
        # Production does not set either of these switches.
        environment['WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS'] += ' --in-process-gpu --single-process'
    environment['CHROME_LOG_FILE'] = str(work / 'webview-runtime.log')
    log = (work / 'mumble.log').open('w', encoding='utf-8')
    source = subprocess.Popen([str(ROOT / 'build' / 'Release' / 'capture_window.exe')])
    client_executable = str(ROOT / 'runtime' / 'Mumble' / 'mumble.exe') if in_vm else r'C:\Program Files\Mumble\client\mumble.exe'
    client_arguments = [client_executable, '--multiple', '--config', str(config),
        '--default-certificate-dir', str(work), '--window-title-ext', 'Sandbox plugin test',
        'mumble://sandbox-test@127.0.0.1:9/']
    if (ROOT / 'build' / 'native-host-mode').exists():
        client_arguments = [str(ROOT / 'build' / 'Release' / 'native_host.exe'), str(plugins / 'MumbleScreenshare.dll')]
        print('HOST MODE: ABI-compatible fixture, not the real Mumble client', flush=True)
    client = subprocess.Popen(client_arguments,
        env=environment, stdout=log, stderr=log)
    last_endpoint_error = None
    try:
        deadline = time.monotonic() + 45
        while time.monotonic() < deadline:
            dismiss_startup_dialogs(client.pid)
            if client.poll() is not None:
                raise AssertionError(f'Mumble exited: {client.returncode}; log: {(work / "mumble.log").read_text()}')
            try:
                with urllib.request.urlopen(f'http://127.0.0.1:{port}/json/version', timeout=1) as response:
                    version = json.load(response)
                    (work / 'devtools-version.json').write_text(json.dumps(version), encoding='utf-8')
                break
            except Exception as error:
                last_endpoint_error = repr(error)
                time.sleep(.25)
        else:
            raise AssertionError(f'No WebView2 target. Endpoint error: {last_endpoint_error}; plugin window: {plugin_window(client.pid)}. Log: {(work / "mumble.log").read_text()}')
        # Give native navigation time to finish independently of automation.
        ready_deadline = time.monotonic() + 15
        while time.monotonic() < ready_deadline:
            trace = (work / 'plugin-trace.log').read_text() if (work / 'plugin-trace.log').exists() else ''
            if 'Web page ready; native bridge active' in trace: break
            dismiss_startup_dialogs(client.pid)
            time.sleep(.2)
        print('NATIVE TRACE: ' + trace[-1500:], flush=True)
        if 'Web page ready; native bridge active' not in trace:
            raise AssertionError(f'Native page did not initialize. Inspect {work / "plugin-trace.log"} and webview-runtime.log.')
        browser = CDP(version['webSocketDebuggerUrl'])
        def find_target(previous=None):
            deadline = time.monotonic() + 20
            while time.monotonic() < deadline:
                targets = browser.call('Target.getTargets', page=False)['targetInfos']
                for target in targets:
                    if 'mumble-share.localhost/index.html' in target['url'] and target['targetId'] != previous:
                        return target['targetId']
                time.sleep(.2)
            raise AssertionError(f'No plugin page: {targets}')
        target = find_target()
        browser.attach(target)
        browser.wait("document.querySelector('#connection')?.textContent === 'Not connected'")
        assert browser.evaluate("document.querySelector('#share').disabled")
        assert browser.evaluate('window.isSecureContext && !!navigator.mediaDevices.getDisplayMedia')
        print('PASS: actual Mumble loads DLL, WebView2 secure origin, native bridge disconnected context', flush=True)
        screenshot = browser.call('Page.captureScreenshot', {'format': 'png'})['data']
        (work / 'plugin-loaded.png').write_bytes(base64.b64decode(screenshot))
        result = browser.evaluate('''(async () => {
            window.__capture = await navigator.mediaDevices.getDisplayMedia({video:true, audio:false});
            return window.__capture.getVideoTracks()[0].getSettings();
        })()''', gesture=True)
        assert isinstance(result, dict) and result.get('displaySurface') == 'window', result
        browser.evaluate('window.__capture.getTracks().forEach(track => track.stop())')
        assert browser.evaluate('window.__capture.getTracks().every(track => track.readyState === "ended")')
        print('PASS: real WebView2 getDisplayMedia captures only the generated window and stops', flush=True)
        hwnd = plugin_window(client.pid)
        assert hwnd
        USER32.PostMessageW(hwnd, 0x0010, 0, 0)
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            try:
                targets = browser.call('Target.getTargets', page=False)['targetInfos']
                if not any(item['targetId'] == target for item in targets): break
            except (EOFError, ConnectionError, OSError):
                # The runtime may exit when its final controller is closed.
                break
            time.sleep(.15)
        else: raise AssertionError('Native close did not destroy the embedded page')
        browser.close()
        USER32.PostMessageW(hwnd, 0x8004, 0, 0x0202)
        deadline = time.monotonic() + 25
        while time.monotonic() < deadline:
            try:
                with urllib.request.urlopen(f'http://127.0.0.1:{port}/json/version', timeout=1) as response:
                    version = json.load(response)
                browser = CDP(version['webSocketDebuggerUrl'])
                break
            except (EOFError, ConnectionError, OSError):
                time.sleep(.2)
        else: raise AssertionError('WebView2 did not restart after native reopen')
        browser.attach(find_target(target))
        browser.wait("document.querySelector('#connection')?.textContent === 'Not connected'")
        print('PASS: native close/reopen creates a fresh working WebView2 controller', flush=True)
        browser.close()
        print(f'ARTIFACTS: {work}', flush=True)
    finally:
        for process in [client, source]:
            if process.poll() is None: process.terminate()
            process.wait(timeout=10)
        log.close()

if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('mode', nargs='?', choices=('desktop', 'validate', 'plugin', 'plugin-demo'))
    parser.add_argument('--media-port', type=int, help='loopback UDP media port for desktop or validate')
    parser.add_argument('--client-package', type=Path, help='Windows client ZIP for desktop or validate')
    parser.add_argument('--server-package', type=Path, help='Windows server ZIP for desktop or validate')
    parser.add_argument('--capture-fixture', type=Path, help='built capture_window.exe for validate')
    parser.add_argument('--stock-client', type=Path, help='official Mumble 1.5.939 x64 mumble.exe for validate')
    args = parser.parse_args()
    mode = args.mode
    if mode is None:
        # Older sandbox runners select the mode by creating one of these files.
        markers = (('desktop-session', 'desktop'), ('screen-share-preview', 'validate'),
                   ('local-demo-mode', 'plugin-demo'))
        mode = next((name for marker, name in markers if (ROOT / 'build' / marker).exists()), 'plugin')
    if args.media_port is not None and (mode not in ('desktop', 'validate') or not 1024 <= args.media_port <= 65535):
        parser.error('--media-port requires desktop or validate mode and a port between 1024 and 65535')
    if (args.client_package is None) != (args.server_package is None):
        parser.error('--client-package and --server-package must be provided together')
    if args.client_package and mode not in ('desktop', 'validate'):
        parser.error('split Windows packages require desktop or validate mode')
    if args.capture_fixture and mode != 'validate':
        parser.error('--capture-fixture requires validate mode')
    if args.client_package and mode == 'validate' and args.capture_fixture is None:
        parser.error('validating split packages requires --capture-fixture')
    if mode == 'validate' and args.stock_client is None:
        parser.error('validate requires --stock-client with an official Mumble 1.5.939 x64 mumble.exe')
    if mode != 'validate' and args.stock_client is not None:
        parser.error('--stock-client requires validate mode')
    if mode == 'plugin':
        main()
    else:
        from mumble_local_demo import main as demo
        demo(preview=mode != 'plugin-demo', desktop_clients=mode == 'desktop',
             media_port=args.media_port or (64741 if args.mode == 'validate' else 64740),
             verify_locale=mode == 'validate',
             hold_open=mode != 'validate' or args.mode is None,
             packages=(args.client_package, args.server_package) if args.client_package else None,
             capture_fixture=args.capture_fixture, stock_client_path=args.stock_client)
