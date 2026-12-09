#!/usr/bin/env python3
"""Package the Debian server binary and Docker build files in one flat deployment ZIP."""

import argparse
from hashlib import sha256
import json
from pathlib import Path, PurePosixPath
import re
import subprocess
import tarfile
import tempfile
from zipfile import ZIP_DEFLATED, ZipFile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('debian_package', type=Path)
    parser.add_argument('--output-dir', type=Path, help='override the default releases directory')
    parser.add_argument('--reuse-native-version', help='reuse a verified Debian build when its source is unchanged')
    args = parser.parse_args()
    feature = Path(__file__).resolve().parents[1]
    release = json.loads((feature / 'preview/version.json').read_text(encoding='utf-8'))
    version = release['version']
    native_version = args.reuse_native_version or version
    if not all(re.fullmatch(r'\d+\.\d+\.\d+', value) for value in (version, native_version)):
        raise ValueError('Invalid release version')

    binary = args.debian_package.resolve(strict=True)
    package_name = f'Mumble-Screen-Share-Server-{native_version}-debian-12-amd64'
    checksum = binary.with_suffix('.gz.sha256')
    expected = checksum.read_text(encoding='ascii').split()
    archive_digest = sha256(binary.read_bytes()).hexdigest()
    if binary.name != f'{package_name}.tar.gz' or expected != [archive_digest, binary.name]:
        raise ValueError('Expected the verified Debian amd64 server archive')

    entries = {}
    with tarfile.open(binary, 'r:gz') as package:
        for member in package:
            parts = PurePosixPath(member.name).parts
            if len(parts) < 2 or parts[0] != package_name or '..' in parts or not member.isfile():
                raise ValueError(f'Unexpected Debian archive entry: {member.name}')
            if parts[1] == 'licenses' or parts[1:] in [('mumble-server',), ('version.json',)]:
                file = '/'.join(parts[1:])
                if file in entries:
                    raise ValueError(f'Duplicate Debian archive entry: {file}')
                with package.extractfile(member) as content:
                    entries[file] = content.read()

    manifest = json.loads(entries['version.json'])
    native_metadata = {**release, 'version': native_version, 'platform': 'debian-12-amd64', 'component': 'server'}
    if any(manifest.get(key) != value for key, value in native_metadata.items()):
        raise ValueError('Unexpected server build metadata')
    if sha256(entries['mumble-server']).hexdigest() != manifest['files']['mumble-server']:
        raise ValueError('The server binary differs from its manifest')
    if native_version != version:
        source = manifest.get('sourceCommit', '')
        if not re.fullmatch(r'[0-9a-f]{40}', source) or manifest.get('sourceTreeDirty', False):
            raise ValueError('The previous build needs a clean source revision')
        inputs = ['CMakeLists.txt', 'cmake', 'src', '3rdparty', '.gitmodules']
        subprocess.run(['git', '-C', str(feature.parent), 'diff', '--quiet', '--ignore-submodules=none',
                        source, '--', *inputs], check=True)
        manifest.update(version=version, nativeBuildVersion=native_version, nativeArchiveSHA256=archive_digest)
        entries['version.json'] = (json.dumps(manifest, indent=2) + '\n').encode('utf-8')
    checksums = ''.join(f'{sha256(data).hexdigest()}  {name}\n' for name, data in sorted(entries.items()))
    docker = feature / 'docker'
    config_files = ('Dockerfile', 'compose.yaml', 'entrypoint.sh', 'mumble-server.ini', '.env.example', '.dockerignore', 'README.md')
    contents = {
        **{name: (docker / name).read_bytes() for name in config_files},
        **{f'server/{name}': data for name, data in entries.items()},
        'server/SHA256SUMS': checksums.encode('ascii'),
    }

    releases = args.output_dir if args.output_dir is not None else feature.parent / 'releases'
    releases.mkdir(parents=True, exist_ok=True)
    archive = releases / f'Mumble-Screen-Share-Server-{version}-docker-amd64.zip'
    digest_file = archive.with_suffix('.zip.sha256')
    if archive.exists() or digest_file.exists():
        raise FileExistsError(f'Archive the existing {archive.name} before rebuilding it')
    with tempfile.TemporaryDirectory(dir=releases) as work:
        candidate = Path(work) / archive.name
        with ZipFile(candidate, 'w', compression=ZIP_DEFLATED, compresslevel=5) as package:
            for name, data in sorted(contents.items()):
                package.writestr(name, data)
        with ZipFile(candidate) as package:
            if set(package.namelist()) != contents.keys() or package.testzip() is not None:
                raise ValueError('Docker ZIP verification failed')
        digest = sha256(candidate.read_bytes()).hexdigest()
        candidate.replace(archive)
        digest_file.write_text(f'{digest}  {archive.name}\n', encoding='ascii', newline='\n')
    print(archive)


if __name__ == '__main__':
    main()
