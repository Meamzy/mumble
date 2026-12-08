#!/usr/bin/env python3
"""Package only the built binaries, release metadata and assigned notices."""

import argparse
import hashlib
import json
from pathlib import Path
import re
import tempfile
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo


def checksum(data):
    return hashlib.sha256(data).hexdigest()


def write_entry(archive, name, data):
    entry = ZipInfo(name)
    entry.compress_type = ZIP_DEFLATED
    archive.writestr(entry, data, compresslevel=6)


def main():
    options = argparse.ArgumentParser(description=__doc__)
    options.add_argument('--client-dir', required=True, type=Path)
    options.add_argument('--server-dir', required=True, type=Path)
    options.add_argument('--deps-root', required=True, type=Path)
    options.add_argument('--media-source', required=True, type=Path)
    args = options.parse_args()

    feature = Path(__file__).resolve().parents[1]
    repo = feature.parent
    manifest = json.loads((feature / 'preview/version.json').read_text(encoding='utf-8'))
    version = manifest['version']
    if not re.fullmatch(r'\d+\.\d+\.\d+', version):
        raise ValueError('Invalid release version')
    receipt = json.loads((args.deps_root / 'verification.json').read_text(encoding='utf-8'))
    sdk = receipt['webview2Directory']
    if not receipt['webview2SignatureVerified'] or not re.fullmatch(r'webview2-1\.0\.3296\.44-[a-f0-9]+', sdk):
        raise ValueError('Expected the verified WebView2 SDK')

    files = {name: args.client_dir / name for name in ('mumble.exe', 'renamenoise.dll', 'speexdsp.dll')}
    files['mumble-server.exe'] = args.server_dir / 'mumble-server.exe'
    binaries = {name: file.read_bytes() for name, file in files.items()}
    manifest['files'] = {name: checksum(data).upper() for name, data in binaries.items()}

    media = args.media_source
    notices = {
        'Mumble.txt': repo / 'LICENSE',
        'nlohmann-json.txt': args.deps_root / 'licenses/nlohmann-json-LICENSE.txt',
        'WebView2.txt': args.deps_root / sdk / 'LICENSE.txt',
        'libdatachannel.txt': media / 'LICENSE',
        'libjuice.txt': media / 'deps/libjuice/LICENSE',
        'libsrtp.txt': media / 'deps/libsrtp/LICENSE',
        'usrsctp.txt': media / 'deps/usrsctp/LICENSE.md',
        'plog.txt': media / 'deps/plog/LICENSE',
    }
    files = {f'licenses/{name}': location for name, location in notices.items()}
    for location in sorted((repo / '3rdPartyLicenses').glob('*.txt')):
        files[f'licenses/upstream/{location.name}'] = location
    for name in ('README.md', 'screen-share-local.ini'):
        files[name] = feature / 'release' / name

    releases = repo / 'releases'
    releases.mkdir(exist_ok=True)
    archive = releases / f'Mumble-Screen-Share-{version}-windows-x64.zip'
    prefix = f'Mumble Screen Share {version}/'
    with tempfile.TemporaryDirectory(dir=releases) as directory:
        candidate = Path(directory) / archive.name
        with ZipFile(candidate, 'w') as package:
            for name, data in binaries.items():
                write_entry(package, prefix + name, data)
            for name, path in files.items():
                write_entry(package, prefix + name, path.read_bytes())
            write_entry(package, prefix + 'version.json', json.dumps(manifest, indent=2).encode())
        with ZipFile(candidate) as package:
            if package.testzip() is not None or any(
                checksum(package.read(prefix + name)).upper() != digest
                for name, digest in manifest['files'].items()
            ):
                raise ValueError('Release archive verification failed')
        digest = checksum(candidate.read_bytes())
        candidate.replace(archive)
        digest_file = Path(directory) / (archive.name + '.sha256')
        digest_file.write_text(f'{digest}  {archive.name}\n', encoding='ascii', newline='\n')
        digest_file.replace(archive.with_suffix('.zip.sha256'))
    print(archive)
    print(f'SHA-256 {digest}')


if __name__ == '__main__':
    main()
