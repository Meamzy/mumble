#!/usr/bin/env python3
"""Package the Windows client and server as independent downloads."""

import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import tempfile
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo


def checksum(data):
    return hashlib.sha256(data).hexdigest()


def write_package(releases, release, component, binaries, documents):
    version = release['version']
    platform = 'windows-x64'
    name = f'Mumble-Screen-Share-{component.title()}-{version}-{platform}'
    manifest = {
        **release,
        'component': component,
        'platform': platform,
        'files': {filename: checksum(data).upper() for filename, data in binaries.items()},
    }
    entries = {**binaries, **{filename: source.read_bytes() for filename, source in documents.items()}}
    entries['version.json'] = (json.dumps(manifest, indent=2) + '\n').encode('utf-8')

    releases.mkdir(parents=True, exist_ok=True)
    archive = releases / f'{name}.zip'
    checksum_path = archive.with_suffix('.zip.sha256')
    if archive.exists() or checksum_path.exists():
        raise FileExistsError(f'Package already exists: {archive}')
    prefix = f'{name}/'
    with tempfile.NamedTemporaryFile(dir=releases, suffix='.zip', delete=False) as pending:
        candidate = Path(pending.name)
    digest_file = candidate.with_suffix('.zip.sha256')
    try:
        with ZipFile(candidate, 'w') as package:
            for filename, data in entries.items():
                entry = ZipInfo(prefix + filename)
                entry.compress_type = ZIP_DEFLATED
                package.writestr(entry, data, compresslevel=6)
        with ZipFile(candidate) as package:
            if package.testzip() is not None or any(
                checksum(package.read(prefix + filename)).upper() != digest
                for filename, digest in manifest['files'].items()
            ):
                raise ValueError(f'{component} archive verification failed')
        digest = checksum(candidate.read_bytes())
        digest_file.write_text(f'{digest}  {archive.name}\n', encoding='ascii', newline='\n')
        candidate.replace(archive)
        digest_file.replace(checksum_path)
    finally:
        candidate.unlink(missing_ok=True)
        digest_file.unlink(missing_ok=True)
    print(f'{archive}\nSHA-256 {digest}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--client-dir', type=Path)
    parser.add_argument('--server-dir', type=Path)
    parser.add_argument('--deps-root', type=Path, help='verified WebView2 SDK directory for the client')
    parser.add_argument('--media-source', type=Path, help='libdatachannel source directory for server licenses')
    parser.add_argument('--output-dir', type=Path, help='override the default releases directory')
    args = parser.parse_args()
    if args.client_dir is None and args.server_dir is None:
        parser.error('specify --client-dir, --server-dir, or both')
    if args.client_dir is not None and args.deps_root is None:
        parser.error('--client-dir requires --deps-root')
    if args.server_dir is not None and args.media_source is None:
        parser.error('--server-dir requires --media-source')

    feature = Path(__file__).resolve().parents[1]
    repo = feature.parent
    release = json.loads((feature / 'preview/version.json').read_text(encoding='utf-8'))
    if not re.fullmatch(r'\d+\.\d+\.\d+', release['version']):
        raise ValueError('Invalid release version')
    git = ['git', '-C', str(repo)]
    release['sourceCommit'] = subprocess.check_output(git + ['rev-parse', 'HEAD'], text=True).strip()
    release['sourceTreeDirty'] = bool(subprocess.check_output(git + ['status', '--porcelain'], text=True).strip())

    notices = {
        'licenses/Mumble.txt': repo / 'LICENSE',
        'licenses/nlohmann-json.txt': repo / '3rdparty/nlohmann_json/LICENSE.MIT',
        'licenses/GSL.txt': repo / '3rdparty/gsl/LICENSE',
        **{f'licenses/upstream/{path.name}': path for path in sorted((repo / '3rdPartyLicenses').glob('*.txt'))},
    }
    releases = args.output_dir if args.output_dir is not None else repo / 'releases'
    if args.client_dir is not None:
        receipt = json.loads((args.deps_root / 'verification.json').read_text(encoding='utf-8'))
        sdk = receipt['webview2Directory']
        if receipt['webview2SignatureVerified'] is not True or not re.fullmatch(r'webview2-1\.0\.3296\.44-[a-f0-9]+', sdk):
            raise ValueError('Expected the verified WebView2 SDK')
        binaries = {
            name: (args.client_dir / name).read_bytes()
            for name in ('mumble.exe', 'renamenoise.dll', 'speexdsp.dll')
        }
        write_package(releases, release, 'client', binaries, {
            **notices,
            'README.md': feature / 'release/CLIENT.md',
            'licenses/WebView2.txt': args.deps_root / sdk / 'LICENSE.txt',
            'licenses/Renamenoise.txt': repo / '3rdparty/renamenoise/COPYING',
            'licenses/SpeexDSP.txt': repo / '3rdparty/speexdsp/COPYING',
        })

    if args.server_dir is not None:
        media = args.media_source
        binaries = {'mumble-server.exe': (args.server_dir / 'mumble-server.exe').read_bytes()}
        write_package(releases, release, 'server', binaries, {
            **notices,
            'README.md': feature / 'release/SERVER.md',
            'screen-share-local.ini': feature / 'release/screen-share-local.ini',
            'licenses/libdatachannel.txt': media / 'LICENSE',
            'licenses/libjuice.txt': media / 'deps/libjuice/LICENSE',
            'licenses/libsrtp.txt': media / 'deps/libsrtp/LICENSE',
            'licenses/usrsctp.txt': media / 'deps/usrsctp/LICENSE.md',
            'licenses/plog.txt': media / 'deps/plog/LICENSE',
        })


if __name__ == '__main__':
    main()
