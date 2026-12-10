#!/usr/bin/env python3
"""Build a test archive for a Debian 12 or Ubuntu 24.04 amd64 server binary."""

import argparse
import gzip
import hashlib
import io
import json
from pathlib import Path
import platform
import re
import struct
import subprocess
import sys
import tarfile
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--server', required=True, type=Path)
    parser.add_argument('--media-source', required=True, type=Path)
    parser.add_argument('--output-dir', type=Path, help='directory for the verified native archive')
    args = parser.parse_args()
    if platform.system() != 'Linux' or platform.machine() != 'x86_64':
        parser.error('run on a native Linux x86-64 build host')
    os_release = platform.freedesktop_os_release()
    distributions = {('debian', '12'): 'debian-12-amd64', ('ubuntu', '24.04'): 'ubuntu-24.04-amd64'}
    target = distributions.get((os_release.get('ID'), os_release.get('VERSION_ID')))
    if target is None:
        parser.error('this package targets Debian 12 or Ubuntu 24.04 amd64')

    feature = Path(__file__).resolve().parents[1]
    repo = feature.parent
    release = json.loads((feature / 'preview/version.json').read_text(encoding='utf-8'))
    version = release['version']
    if not re.fullmatch(r'\d+\.\d+\.\d+', version):
        raise ValueError('Invalid release version')
    media = args.media_source.resolve(strict=True)
    media_git = ['git', '-C', str(media)]
    media_commit = subprocess.check_output(media_git + ['rev-parse', 'HEAD'], text=True).strip()
    if media_commit != release['mediaLibraryCommit']:
        raise ValueError('Expected the pinned libdatachannel source')
    subprocess.run(media_git + ['diff', '--quiet', '--ignore-submodules=none', 'HEAD', '--'], check=True)
    submodules = subprocess.check_output(media_git + ['submodule', 'status', '--recursive'], text=True)
    if re.search(r'^[-+U]', submodules, re.MULTILINE):
        raise ValueError('Initialize the pinned libdatachannel submodules')
    binary = args.server.resolve(strict=True)
    data = binary.read_bytes()
    if data[:6] != b'\x7fELF\x02\x01' or len(data) < 64 or struct.unpack_from('<H', data, 18)[0] != 62:
        raise ValueError('Expected a Linux x86-64 ELF binary')
    libraries = subprocess.check_output(['ldd', str(binary)], text=True)
    if 'not found' in libraries:
        raise ValueError(f'Cannot resolve the server dependencies:\n{libraries}')
    # A distro-labelled archive must not depend on libraries in the build tree.
    for location in re.findall(r'(?:=> |^\s*)(/[^\s]+)', libraries, re.MULTILINE):
        if not location.startswith(('/lib/', '/lib64/', '/usr/lib/')):
            raise ValueError(f'Server library is outside the distribution paths: {location}')
    libraries = re.sub(r'\s+\(0x[0-9a-f]+\)', '', libraries)
    subprocess.run([sys.executable, '-B', str(feature / 'tests/server_smoke.py'), str(binary)], check=True)
    if binary.read_bytes() != data:
        raise ValueError('The binary changed during the smoke test')

    digest = hashlib.sha256(data).hexdigest()
    manifest = {
        **release,
        'platform': target,
        'component': 'server',
        'sourceCommit': subprocess.check_output(['git', '-C', str(repo), 'rev-parse', 'HEAD'], text=True).strip(),
        'sourceTreeDirty': bool(subprocess.check_output(['git', '-C', str(repo), 'status', '--porcelain'], text=True).strip()),
        'files': {'mumble-server': digest},
        'validation': {
            'startupTlsAndMumbleAuth': True, 'relaySignaling': True, 'screenSharePlayback': 'pending manual test',
        },
    }
    documents = {
        'README.md': feature / 'release/SERVER.md',
        'screen-share-local.ini': feature / 'release/screen-share-local.ini',
        'licenses/Mumble.txt': repo / 'LICENSE',
        'licenses/nlohmann-json.txt': repo / '3rdparty/nlohmann_json/LICENSE.MIT',
        'licenses/GSL.txt': repo / '3rdparty/gsl/LICENSE',
        'licenses/libdatachannel.txt': media / 'LICENSE',
        'licenses/libjuice.txt': media / 'deps/libjuice/LICENSE',
        'licenses/libsrtp.txt': media / 'deps/libsrtp/LICENSE',
        'licenses/usrsctp.txt': media / 'deps/usrsctp/LICENSE.md',
        'licenses/plog.txt': media / 'deps/plog/LICENSE',
        **{f'licenses/upstream/{path.name}': path for path in sorted((repo / '3rdPartyLicenses').glob('*.txt'))},
    }
    entries = {
        'mumble-server': data,
        'version.json': (json.dumps(manifest, indent=2) + '\n').encode(),
        'shared-libraries.txt': libraries.encode(),
        **{name: path.read_bytes() for name, path in documents.items()},
    }
    name = f'Mumble-Screen-Share-Server-{version}-{target}'
    output = args.output_dir or repo / 'releases'
    output.mkdir(parents=True, exist_ok=True)
    destination = output / f'{name}.tar.gz'
    digest_file = destination.with_suffix('.gz.sha256')
    if destination.exists() or digest_file.exists():
        raise FileExistsError(f'Package already exists: {destination}')
    with tempfile.TemporaryDirectory(dir=output) as temp:
        candidate = Path(temp) / destination.name
        with candidate.open('wb') as raw, gzip.GzipFile(filename='', fileobj=raw, mode='wb', mtime=0) as compressed:
            with tarfile.open(fileobj=compressed, mode='w') as archive:
                for filename, body in sorted(entries.items()):
                    item = tarfile.TarInfo(f'{name}/{filename}')
                    item.size = len(body)
                    item.mode = 0o755 if filename == 'mumble-server' else 0o644
                    archive.addfile(item, io.BytesIO(body))
        with tarfile.open(candidate, mode='r:gz') as archive:
            if set(archive.getnames()) != {f'{name}/{file}' for file in entries}:
                raise ValueError('Linux archive contents differ from the allowlist')
            packaged = archive.extractfile(f'{name}/mumble-server')
            if packaged is None or hashlib.sha256(packaged.read()).hexdigest() != digest:
                raise ValueError('Linux archive verification failed')
        file_hash = hashlib.sha256(candidate.read_bytes()).hexdigest()
        checksum = candidate.with_suffix('.gz.sha256')
        checksum.write_text(f'{file_hash}  {destination.name}\n', encoding='ascii')
        candidate.replace(destination)
        checksum.replace(digest_file)
    print(destination)


if __name__ == '__main__':
    main()
