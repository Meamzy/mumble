"""Verify official publisher signature, then extract Burn/MSI data without installing.

Run only under the existing Windows command sandbox. No installer is executed;
Windows Installer is used solely as an in-process read-only database reader.
"""
import ctypes
from ctypes import wintypes
import hashlib
import json
from pathlib import Path
import struct
import subprocess

ROOT = Path(__file__).resolve().parents[1]
EXPECTED = '6a028fbf36bb35713c38864c5dfcf1e76a4eb81bd49b02746deab3dad66719bf'
SIGNER = 'F62408DEFB8603FBF45B02244FDC47DD5D6A6D14'

def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

def msys(path):
    value = path.as_posix()
    return '/' + value[0].lower() + value[2:]

def extract_server(work):
    if 'codexsandbox' not in subprocess.check_output(['whoami'], text=True).lower():
        raise RuntimeError('Package extraction must run in the command sandbox')
    downloads = ROOT / '.deps' / 'downloads'
    package = downloads / 'mumble_server-1.5.939.x64.exe'
    key = downloads / 'mumble-auto-build-2026.asc'
    signature = downloads / 'mumble_server-1.5.939.x64.exe.sig'
    assert sha(package) == EXPECTED, 'Server package hash mismatch'
    assert sha(key) == '08d1e95e29b18836ee9fc744f424258181eb853b0feecf8eab58eff8574df31b'
    assert sha(signature) == 'e8d748e8d04b153dbfb47fa32c9817defb810f5cb7259c7a3e7966617719f173'
    keyring = work / 'gpg'; keyring.mkdir()
    gpg = [r'C:\Program Files\Git\usr\bin\gpg.exe', '--no-options', '--homedir', msys(keyring), '--batch', '--no-auto-key-retrieve']
    imported = subprocess.run(gpg + ['--import', msys(key)], capture_output=True, text=True)
    if imported.returncode: raise RuntimeError(imported.stderr)
    verified = subprocess.run(gpg + ['--status-fd', '1', '--verify', msys(signature), msys(package)],
                              check=True, capture_output=True, text=True)
    (work / 'publisher-verification.log').write_text(verified.stdout + verified.stderr)
    assert f'[GNUPG:] VALIDSIG {SIGNER} ' in verified.stdout, 'Unexpected package publisher'
    print(f'PASS: official server SHA256 and GPG publisher {SIGNER}', flush=True)
    data = package.read_bytes()
    cabinets = work / 'package-data'; cabinets.mkdir()
    offset = 0
    extracted_msi = None
    while True:
        offset = data.find(b'MSCF\0\0\0\0', offset)
        if offset < 0: break
        size = struct.unpack_from('<I', data, offset + 8)[0]
        if size < 36 or offset + size > len(data):
            offset += 8; continue
        cabinet = cabinets / f'{offset}.cab'
        cabinet.write_bytes(data[offset:offset+size])
        target = cabinets / str(offset); target.mkdir()
        result = subprocess.run([r'C:\Windows\System32\expand.exe', '-F:*', str(cabinet), str(target)], capture_output=True, text=True)
        if result.returncode == 0:
            for entry in target.iterdir():
                if entry.is_file() and entry.read_bytes()[:8] == bytes.fromhex('d0cf11e0a1b11ae1'):
                    extracted_msi = entry
        offset += size
    if not extracted_msi: raise RuntimeError('No MSI database found in the verified package')
    msi = ctypes.WinDLL('msi')
    handle = wintypes.UINT()
    msi.MsiOpenDatabaseW.argtypes = [wintypes.LPCWSTR, wintypes.LPCWSTR, ctypes.POINTER(wintypes.UINT)]
    result = msi.MsiOpenDatabaseW(str(extracted_msi), None, ctypes.byref(handle))
    if result: raise RuntimeError(f'Read-only MSI open failed: {result}')
    msi.MsiDatabaseOpenViewW.argtypes = [wintypes.UINT, wintypes.LPCWSTR, ctypes.POINTER(wintypes.UINT)]
    msi.MsiRecordGetStringW.argtypes = [wintypes.UINT, wintypes.UINT, wintypes.LPWSTR, ctypes.POINTER(wintypes.DWORD)]
    def rows(query):
        view = wintypes.UINT()
        code = msi.MsiDatabaseOpenViewW(handle, query, ctypes.byref(view))
        if code: raise RuntimeError(f'MSI query failed {code}: {query}')
        try:
            if msi.MsiViewExecute(view, 0): raise RuntimeError('MSI execute failed')
            while True:
                row = wintypes.UINT()
                code = msi.MsiViewFetch(view, ctypes.byref(row))
                if code == 259: break
                if code: raise RuntimeError(f'MSI fetch failed {code}')
                try: yield row
                finally: msi.MsiCloseHandle(row)
        finally: msi.MsiCloseHandle(view)
    def value(row, column):
        buffer = ctypes.create_unicode_buffer(32768); size = wintypes.DWORD(len(buffer))
        if msi.MsiRecordGetStringW(row, column, buffer, ctypes.byref(size)): raise RuntimeError('MSI text read failed')
        return buffer.value
    try:
        file_id = next(value(row, 1) for row in rows('SELECT `File`, `FileName` FROM `File`')
                       if value(row, 2).split('|')[-1].lower() == 'mumble-server.exe')
        cabinet_name = next(value(row, 1)[1:] for row in rows('SELECT `Cabinet` FROM `Media`') if value(row, 1).startswith('#'))
        embedded = cabinets / 'server.cab'
        for row in rows("SELECT `Data` FROM `_Streams` WHERE `Name` = '" + cabinet_name + "'"):
            with embedded.open('wb') as output:
                while True:
                    buffer = ctypes.create_string_buffer(65536); count = wintypes.DWORD(len(buffer))
                    code = msi.MsiRecordReadStream(row, 1, buffer, ctypes.byref(count))
                    if code: raise RuntimeError(f'MSI stream read failed {code}')
                    if not count.value: break
                    output.write(buffer.raw[:count.value])
    finally: msi.MsiCloseHandle(handle)
    target = work / 'server'; target.mkdir()
    subprocess.run([r'C:\Windows\System32\expand.exe', '-F:' + file_id, str(embedded), str(target)], check=True, capture_output=True)
    server = target / 'mumble-server.exe'
    (target / file_id).rename(server)
    (work / 'server-provenance.json').write_text(json.dumps({'packageSHA256': EXPECTED, 'GPGFingerprint': SIGNER, 'serverSHA256': sha(server)}, indent=2))
    return server
