"""Build and check a one-file setup for the stock Mumble 1.5.939 x64 client."""

import argparse
from contextlib import contextmanager
import ctypes
from ctypes import wintypes
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import uuid


FEATURE = Path(__file__).resolve().parents[1]
VERSION = json.loads((FEATURE / 'preview' / 'version.json').read_text(encoding='utf-8'))
REVISIONS = json.loads((FEATURE / 'installer' / 'revision.json').read_text(encoding='utf-8'))
PRODUCT = '{6DCC4BB9-39E4-4030-84A3-C71EAD7DB7C4}'
STOCK_MSI = 'c3f3f7d4730b05a237f0b96b3f069cc5655ed4481c7b601c06ba1dcf33a983c2'
FILES = {
    'mumble.exe': ('{6DCC4BB9-39E4-4030-84A3-C71E943C3A9B}',
                   '3f43b55dd220b03ede3bc55a3ef060750906070c191e9abd3aa36563bac8de71'),
    'renamenoise.dll': ('{6DCC4BB9-39E4-4030-84A3-C71E6E477082}',
                        '9a7c4ba8e208a8600e6c80299fe055c1351ff53d3ee81df380d7953fbebf7638'),
    'speexdsp.dll': ('{6DCC4BB9-39E4-4030-84A3-C71E1B89447D}',
                     '5cc7d191a65900fda95fd5719a46f3f636bd74b774d391e11c294b52cb31052e'),
}
# Identity and installed files from the verified 0.9.12 one-file setup.
PREVIOUS_PATCH = '{9BD999FC-C93F-5792-B107-5D66F96E7843}'
PREVIOUS_HASHES = {
    'mumble.exe': 'b630d342f5330a72317d1738579c2a63d06b7098d3d547012379ed2eae4bfd50',
    'renamenoise.dll': '5cbf8f922d613896dcfeb586afe78f248ba2eb39c25040f77f77aae5e738a5fe',
    'speexdsp.dll': '24b682710253142af024334e31ea99b79dda17ca61330bbf14a5bfea787d35b0',
}
CLIENT = Path('ProgramFiles64Folder/Mumble/client')
WINDOWS = Path(os.environ['SystemRoot'])
SYSTEM = WINDOWS / 'System32'
MSI = ctypes.WinDLL(str(SYSTEM / 'msi.dll'))
MSI.MsiOpenDatabaseW.argtypes = [wintypes.LPCWSTR, ctypes.c_void_p, ctypes.POINTER(wintypes.UINT)]
MSI.MsiRecordGetStringW.argtypes = [wintypes.UINT, wintypes.UINT, wintypes.LPWSTR,
                                    ctypes.POINTER(wintypes.DWORD)]


def sha256(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def checked(result, operation):
    if result:
        raise RuntimeError(f'{operation} failed with Windows Installer error {result}.')


@contextmanager
def database(path, mode=0):
    handle = wintypes.UINT()
    checked(MSI.MsiOpenDatabaseW(str(path), mode, ctypes.byref(handle)), f'Open {path.name}')
    try:
        yield handle
        if mode in (1, 3):
            checked(MSI.MsiDatabaseCommit(handle), f'Save {path.name}')
    finally:
        MSI.MsiCloseHandle(handle)


def sql(db, query, params=(), columns=0, stream=None):
    view = wintypes.UINT()
    checked(MSI.MsiDatabaseOpenViewW(db, query, ctypes.byref(view)), query)
    record = MSI.MsiCreateRecord(len(params)) if params else 0
    try:
        for index, value in enumerate(params, start=1):
            if isinstance(value, int):
                checked(MSI.MsiRecordSetInteger(record, index, value), query)
            elif value is not None:
                checked(MSI.MsiRecordSetStringW(record, index, str(value)), query)
        checked(MSI.MsiViewExecute(view, record), query)
        rows = []
        if stream is not None:
            row = wintypes.UINT()
            checked(MSI.MsiViewFetch(view, ctypes.byref(row)), query)
            try:
                buffer = ctypes.create_string_buffer(65536)
                with stream.open('xb') as target:
                    while True:
                        size = wintypes.DWORD(len(buffer))
                        checked(MSI.MsiRecordReadStream(row, 1, buffer, ctypes.byref(size)), query)
                        if not size.value:
                            break
                        target.write(buffer.raw[:size.value])
            finally:
                MSI.MsiCloseHandle(row)
        if columns:
            row = wintypes.UINT()
            while (result := MSI.MsiViewFetch(view, ctypes.byref(row))) != 259:
                checked(result, query)
                try:
                    values = []
                    for column in range(1, columns + 1):
                        text = ctypes.create_unicode_buffer(1024)
                        size = wintypes.DWORD(len(text))
                        checked(MSI.MsiRecordGetStringW(row, column, text, ctypes.byref(size)), query)
                        values.append(text.value)
                    rows.append(values)
                finally:
                    MSI.MsiCloseHandle(row)
        return rows
    finally:
        if record:
            MSI.MsiCloseHandle(record)
        MSI.MsiCloseHandle(view)


def add_rows(db, table, columns, key, rows):
    schema = ', '.join(f'`{name}` {kind}' for name, kind in columns)
    names = ', '.join(f'`{name}`' for name, _ in columns)
    sql(db, f'CREATE TABLE `{table}` ({schema} PRIMARY KEY {key})')
    for row in rows:
        placeholders = ', '.join('?' for _ in row)
        sql(db, f'INSERT INTO `{table}` ({names}) VALUES ({placeholders})', row)


def guid(namespace, name):
    return '{' + str(uuid.uuid5(uuid.UUID(namespace), name)).upper() + '}'


def verify_publisher(path, publisher):
    powershell = SYSTEM / 'WindowsPowerShell/v1.0/powershell.exe'
    literal = "'" + str(path).replace("'", "''") + "'"
    script = (f'$signature = Get-AuthenticodeSignature -LiteralPath {literal}\n'
              f"if ($signature.Status -ne 'Valid' -or "
              f"$signature.SignerCertificate.Subject -notmatch '^CN={publisher}($|,)') "
              '{ exit 1 }')
    subprocess.run([powershell, '-NoProfile', '-NonInteractive', '-Command', script], check=True)


def administrative_image(source, target, log, patch=None):
    program = SYSTEM / 'msiexec.exe'
    command = f'"{program}" /a "{source}"'
    if patch:
        command += f' /p "{patch}"'
    # Windows Installer needs quotes around the value of a command-line property.
    command += f' TARGETDIR="{target}" /qn /norestart /l*v "{log}"'
    subprocess.run(command, executable=program, check=True, timeout=120)


def copy_payload(upgraded, payload, package_code):
    """Change only the files and metadata that are part of this update."""
    class FileHash(ctypes.Structure):
        _fields_ = [('size', wintypes.DWORD), ('data', ctypes.c_int32 * 4)]

    executable_version = f"{VERSION['upstreamVersion']}.{REVISIONS['windowsPatchFileRevision']}"
    with database(upgraded, 1) as db:
        file_rows = sql(db, 'SELECT `File`, `FileName`, `Version` FROM `File`', columns=3)
        ids = {filename.split('|')[-1].lower(): (key, version) for key, filename, version in file_rows}
        for name in FILES:
            binary = payload / name
            data = binary.read_bytes()
            header = struct.unpack_from('<I', data, 60)[0]
            if data[:2] != b'MZ' or data[header:header + 6] != b'PE\x00\x00\x64\x86':
                raise RuntimeError(f'{binary} must be a Windows x64 binary.')
            key, old_version = ids[name]
            shutil.copyfile(binary, upgraded.parent / CLIENT / name)
            if name == 'mumble.exe':
                version = ctypes.create_unicode_buffer(64)
                size = wintypes.DWORD(len(version))
                checked(MSI.MsiGetFileVersionW(str(binary), version, ctypes.byref(size), None, None), name)
                if version.value != executable_version:
                    raise RuntimeError(f'Build {name} with Windows file version {executable_version}.')
                sql(db, 'UPDATE `File` SET `FileSize` = ?, `Version` = ? WHERE `File` = ?',
                    (len(data), version.value, key))
            else:
                if old_version:
                    raise RuntimeError(f'Expected an unversioned stock {name}.')
                info = FileHash(ctypes.sizeof(FileHash))
                checked(MSI.MsiGetFileHashW(str(binary), 0, ctypes.byref(info)), name)
                sql(db, 'UPDATE `File` SET `FileSize` = ? WHERE `File` = ?', (len(data), key))
                sql(db, 'DELETE FROM `MsiFileHash` WHERE `File_` = ?', (key,))
                sql(db, 'INSERT INTO `MsiFileHash` (`File_`, `Options`, `HashPart1`, `HashPart2`, `HashPart3`, `HashPart4`) '
                    'VALUES (?, ?, ?, ?, ?, ?)', (key, 0, *info.data))
        summary = wintypes.UINT()
        checked(MSI.MsiGetSummaryInformationW(db, None, 1, ctypes.byref(summary)), 'Open MSI summary')
        try:
            # PID_REVNUMBER contains the PackageCode. The product identity stays the same.
            checked(MSI.MsiSummaryInfoSetPropertyW(summary, 9, 30, 0, None, package_code), 'Set PackageCode')
            checked(MSI.MsiSummaryInfoPersist(summary), 'Save MSI summary')
        finally:
            MSI.MsiCloseHandle(summary)


def create_pcp(pcp, stock, upgraded, patch_code):
    display = 'Mumble Screen Share ' + VERSION['version']
    with database(pcp, 3) as db:
        add_rows(db, 'Properties', [('Name', 'CHAR(72) NOT NULL'), ('Value', 'LONGCHAR')], '`Name`', [
            ('PatchGUID', patch_code), ('ListOfTargetProductCodes', PRODUCT),
            ('AllowProductCodeMismatches', '0'), ('AllowProductVersionMajorMismatches', '0'),
            ('IncludeWholeFilesOnly', '1'), ('MinimumRequiredMsiVersion', '300'),
        ])
        add_rows(db, 'ImageFamilies', [('Family', 'CHAR(8) NOT NULL'), ('MediaSrcPropName', 'CHAR(72)'),
                 ('MediaDiskId', 'SHORT'), ('FileSequenceStart', 'SHORT'), ('DiskPrompt', 'LONGCHAR'),
                 ('VolumeLabel', 'CHAR(32)')], '`Family`', [('Mss', 'MssPatchSource', 2, 1000, None, None)])
        add_rows(db, 'UpgradedImages', [('Upgraded', 'CHAR(13) NOT NULL'), ('MsiPath', 'LONGCHAR NOT NULL'),
                 ('PatchMsiPath', 'LONGCHAR'), ('SymbolPaths', 'LONGCHAR'), ('Family', 'CHAR(8) NOT NULL')],
                 '`Upgraded`', [('ScreenShare', upgraded, None, None, 'Mss')])
        add_rows(db, 'TargetImages', [('Target', 'CHAR(13) NOT NULL'), ('MsiPath', 'LONGCHAR NOT NULL'),
                 ('SymbolPaths', 'LONGCHAR'), ('Upgraded', 'CHAR(13) NOT NULL'), ('Order', 'SHORT NOT NULL'),
                 ('ProductValidateFlags', 'CHAR(10)'), ('IgnoreMissingSrcFiles', 'SHORT NOT NULL')],
                 '`Target`', [('Stock', stock, None, 'ScreenShare', 1, None, 0)])
        add_rows(db, 'PatchMetadata', [('Company', 'CHAR(72)'), ('Property', 'CHAR(72) NOT NULL'),
                 ('Value', 'LONGCHAR LOCALIZABLE')], '`Company`, `Property`', [
            (None, 'AllowRemoval', '1'), (None, 'ManufacturerName', 'Mumble Screen Share'),
            (None, 'TargetProductName', 'Mumble'), (None, 'MoreInfoURL', 'https://github.com/Meamzy/mumble'),
            (None, 'DisplayName', display), (None, 'Description', 'Adds integrated screen sharing to Mumble.'),
            (None, 'Classification', 'Update'),
        ])
        add_rows(db, 'PatchSequence', [('PatchFamily', 'CHAR(72) NOT NULL'), ('Target', 'CHAR(38)'),
                 ('Sequence', 'CHAR(32)'), ('Supersede', 'SHORT')], '`PatchFamily`, `Target`',
                 [('MumbleScreenShare', PRODUCT, VERSION['version'], 0)])


def verify_applicable(stock, patch):
    class PatchSequence(ctypes.Structure):
        _fields_ = [('path', wintypes.LPCWSTR), ('kind', wintypes.DWORD),
                    ('order', wintypes.DWORD), ('status', wintypes.UINT)]

    entry = PatchSequence(str(patch), 0, 0xffffffff, 0)
    checked(MSI.MsiDetermineApplicablePatchesW(str(stock), 1, ctypes.byref(entry)), 'Check patch applicability')
    if entry.status or entry.order == 0xffffffff:
        raise RuntimeError(f'The patch is not applicable to the stock MSI ({entry.status}).')


def tree_hashes(path):
    return {entry.relative_to(path): sha256(entry) for entry in path.rglob('*') if entry.is_file()}


def verify_payload(msi, patch, hashes, patch_code):
    with database(msi) as db:
        file_rows = sql(db, 'SELECT `File`, `FileName` FROM `File`', columns=2)
    expected = {}
    for key, filename in file_rows:
        name = filename.split('|')[-1].lower()
        if name in hashes:
            expected[Path(key)] = hashes[name]
    if len(expected) != len(hashes):
        raise RuntimeError('Could not resolve every patch payload file in the stock MSI.')
    cabinet = patch.with_suffix('.cab')
    with database(patch, 32) as db:  # MSIDBOPEN_PATCHFILE, read-only
        metadata = dict(sql(db, 'SELECT `Property`, `Value` FROM `MsiPatchMetadata`', columns=2))
        sequence = sql(db, 'SELECT `ProductCode`, `Sequence` FROM `MsiPatchSequence`', columns=2)
        if metadata.get('AllowRemoval') != '1' or sequence != [[PRODUCT, VERSION['version']]]:
            raise RuntimeError(f'Unexpected removal or sequencing metadata on patch {patch_code}.')
        sql(db, 'SELECT `Data` FROM `_Streams` WHERE `Name` = ?', ('PCW_CAB_Mss',), stream=cabinet)
    expand = SYSTEM / 'expand.exe'
    verify_publisher(expand, 'Microsoft Windows')
    extracted = patch.parent / 'cabinet'
    extracted.mkdir()
    subprocess.run([expand, '-F:*', cabinet, extracted], check=True, capture_output=True)
    if tree_hashes(extracted) != expected:
        raise RuntimeError('The patch cabinet must contain exactly the three rebuilt client binaries.')
    print('Verified patch applicability, removal metadata, and the three embedded files by SHA-256.', flush=True)


def verify_setup(setup, patch):
    """Read the setup's resource as data, without executing the installer."""
    kernel = ctypes.WinDLL(str(SYSTEM / 'kernel32.dll'), use_last_error=True)
    kernel.LoadLibraryExW.argtypes = [wintypes.LPCWSTR, wintypes.HANDLE, wintypes.DWORD]
    kernel.LoadLibraryExW.restype = wintypes.HMODULE
    kernel.FindResourceW.argtypes = [wintypes.HMODULE, ctypes.c_void_p, ctypes.c_void_p]
    kernel.FindResourceW.restype = wintypes.HRSRC
    kernel.LoadResource.argtypes = [wintypes.HMODULE, wintypes.HRSRC]
    kernel.LoadResource.restype = wintypes.HGLOBAL
    kernel.LockResource.argtypes = [wintypes.HGLOBAL]
    kernel.LockResource.restype = ctypes.c_void_p
    kernel.SizeofResource.argtypes = [wintypes.HMODULE, wintypes.HRSRC]
    kernel.SizeofResource.restype = wintypes.DWORD
    kernel.FreeLibrary.argtypes = [wintypes.HMODULE]
    module = kernel.LoadLibraryExW(str(setup), None, 0x02)  # LOAD_LIBRARY_AS_DATAFILE
    if not module:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        resource = kernel.FindResourceW(module, 101, 10)  # RT_RCDATA
        data = kernel.LoadResource(module, resource) if resource else None
        address = kernel.LockResource(data) if data else None
        if not address or ctypes.string_at(address, kernel.SizeofResource(module, resource)) != patch.read_bytes():
            raise RuntimeError('Setup does not contain the verified patch.')
    finally:
        kernel.FreeLibrary(module)
    print('Verified the final setup contains the exact tested MSP resource.', flush=True)


def build_setup(output, patch, patch_code, hashes, cmake, sdk_version, vs_instance):
    source = FEATURE / 'installer'
    config = output / 'PatchPayload.h'
    config.write_text('\n'.join([
        '#pragma once',
        f'constexpr wchar_t title[] = L"Mumble Screen Share {VERSION["version"]}";',
        f'constexpr wchar_t productCode[] = L"{PRODUCT}";',
        f'constexpr wchar_t patchCode[] = L"{patch_code}";',
        f'constexpr wchar_t previousPatchCode[] = L"{PREVIOUS_PATCH}";',
        f'constexpr wchar_t patchHash[] = L"{sha256(patch)}";',
        'struct PayloadFile {',
        '    const wchar_t *name;',
        '    const wchar_t *component;',
        '    const wchar_t *oldHash;',
        '    const wchar_t *newHash;',
        '    const wchar_t *previousHash;',
        '};',
        'constexpr PayloadFile payloadFiles[] = {',
        *[f'    {{ L"{name}", L"{component}", L"{stock_hash}", L"{hashes[name]}", L"{PREVIOUS_HASHES[name]}" }},'
          for name, (component, stock_hash) in FILES.items()],
        '};',
    ]) + '\n', encoding='utf-8')
    build = output / 'setup'
    args = [cmake, '-S', source, '-B', build, '-G', 'Visual Studio 17 2022', '-A', 'x64',
            f'-DCMAKE_SYSTEM_VERSION={sdk_version}', f'-DPATCH_DIRECTORY={output.as_posix()}']
    if vs_instance:
        args.append(f'-DCMAKE_GENERATOR_INSTANCE={vs_instance.resolve(strict=True)}')
    subprocess.run(args, check=True)
    subprocess.run([cmake, '--build', build, '--config', 'Release'], check=True)
    setup = build / 'Release' / 'MumbleScreenShareSetup.exe'
    verify_setup(setup, patch)
    return setup


def build_patch(msi, payload, sdk, cmake, output, vs_instance):
    if sha256(msi) != STOCK_MSI:
        raise RuntimeError('Expected the exact official Mumble 1.5.939 Windows x64 client MSI.')
    verify_publisher(msi, 'SignPath Foundation')
    verify_publisher(sdk / 'MsiMsp.exe', 'Microsoft Corporation')
    verify_publisher(sdk / 'patchwiz.dll', 'Microsoft Corporation')
    verify_publisher(cmake, 'Microsoft 3rd Party Application Component')
    hashes = {name: sha256(payload / name) for name in FILES}
    identity = VERSION['version'] + ':' + ':'.join(hashes.values())
    patch_code = guid(PRODUCT, 'screen-share-patch:' + identity)
    package_code = guid(PRODUCT, 'screen-share-package:' + identity)

    stock, updated, validation = [output / name for name in ('stock', 'updated', 'validation')]
    stock.mkdir()
    administrative_image(msi, stock, output / 'extract.log')
    stock_image = stock / msi.name
    expected = tree_hashes(stock / 'ProgramFiles64Folder')
    for name, (_, digest) in FILES.items():
        if sha256(stock / CLIENT / name) != digest:
            raise RuntimeError(f'Stock administrative extraction did not match {name}.')
        expected[CLIENT.relative_to('ProgramFiles64Folder') / name] = hashes[name]
    shutil.copytree(stock, updated)
    copy_payload(updated / msi.name, payload, package_code)
    pcp = output / 'Patch.pcp'
    patch = output / 'ScreenShare.msp'
    create_pcp(pcp, stock_image, updated / msi.name, patch_code)
    subprocess.run([sdk / 'MsiMsp.exe', '-s', pcp, '-p', patch, '-f', output / 'patch-temp',
                    '-k', '-l', output / 'patch.log'], check=True, cwd=sdk)
    verify_applicable(msi, patch)
    verify_payload(msi, patch, hashes, patch_code)
    shutil.copytree(stock, validation)
    apply_log = output / 'apply.log'
    try:
        administrative_image(validation / msi.name, validation, apply_log, patch)
    except subprocess.CalledProcessError as error:
        log = apply_log.read_bytes().replace(b'\x00', b'')
        if error.returncode != 1625 or b'Elevation prompt disabled for silent installs' not in log:
            raise
        print('Administrative application requires elevation. Only the offline patch checks ran.', flush=True)
    else:
        actual = tree_hashes(validation / 'ProgramFiles64Folder')
        if actual != expected:
            changed = sorted(name for name in expected.keys() | actual.keys() if actual.get(name) != expected.get(name))
            raise RuntimeError(f'Unexpected patched image contents: {changed}')
        print('Verified administrative application and all stock client file hashes.', flush=True)
    return build_setup(output, patch, patch_code, hashes, cmake, sdk.parent.name, vs_instance)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--stock-msi', type=Path, required=True)
    parser.add_argument('--client-build', type=Path, required=True)
    parser.add_argument('--sdk-bin', type=Path, required=True, help='Versioned Windows SDK bin folder')
    parser.add_argument('--cmake', type=Path, required=True, help='CMake from Visual Studio Build Tools')
    parser.add_argument('--vs-instance', type=Path, help='Visual Studio Build Tools installation, if not auto-detected')
    parser.add_argument('--out', type=Path, required=True, help='Directory for the finished setup EXE')
    args = parser.parse_args()
    msi = args.stock_msi.resolve(strict=True)
    payload = args.client_build.resolve(strict=True)
    sdk = args.sdk_bin.resolve(strict=True) / 'x86'
    cmake = args.cmake.resolve(strict=True)
    output = args.out.resolve()
    setup = output / f'Mumble-Screen-Share-Setup-{VERSION["version"]}-windows-x64.exe'
    checksum = setup.with_suffix('.exe.sha256')
    if setup.exists() or checksum.exists():
        raise FileExistsError(f'A setup already exists at {setup}.')

    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='setup-build-', dir=output.parent) as work:
        compiled = build_patch(msi, payload, sdk, cmake, Path(work), args.vs_instance)
        digest = sha256(compiled)
        output.mkdir(exist_ok=True)
        with tempfile.NamedTemporaryFile(dir=output, suffix='.exe', delete=False) as staged:
            candidate = Path(staged.name)
            candidate_checksum = candidate.with_suffix('.exe.sha256')
            try:
                # Create the public-facing files with the destination directory's ACL.
                with compiled.open('rb') as binary:
                    shutil.copyfileobj(binary, staged)
                staged.close()
                if sha256(candidate) != digest:
                    raise RuntimeError('The copied setup failed its SHA-256 check.')
                candidate_checksum.write_text(f'{digest}  {setup.name}\n', encoding='ascii', newline='\n')
                candidate.rename(setup)
                try:
                    candidate_checksum.rename(checksum)
                except OSError:
                    setup.unlink()
                    raise
            finally:
                staged.close()
                candidate.unlink(missing_ok=True)
                candidate_checksum.unlink(missing_ok=True)
    print(f'{digest}  {setup}', flush=True)


if __name__ == '__main__':
    main()
