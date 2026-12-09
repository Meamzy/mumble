#!/usr/bin/env python3
"""Package the Debian server binary and Docker build files in one flat deployment ZIP."""

import argparse
from hashlib import sha256
import json
from pathlib import Path, PurePosixPath
import re
import tarfile
import tempfile
from zipfile import ZIP_DEFLATED, ZipFile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('debian_package', type=Path)
    parser.add_argument('--output-dir', type=Path, help='override the default releases directory')
    args = parser.parse_args()
    feature = Path(__file__).resolve().parents[1]
    version = json.loads((feature / 'preview/version.json').read_text(encoding='utf-8'))['version']
    if not re.fullmatch(r'\d+\.\d+\.\d+', version):
        raise ValueError('Invalid release version')

    binary = args.debian_package.resolve(strict=True)
    package_name = f'Mumble-Screen-Share-Server-{version}-debian-12-amd64'
    checksum = binary.with_suffix('.gz.sha256')
    expected = checksum.read_text(encoding='ascii').split()
    if binary.name != f'{package_name}.tar.gz' or expected != [sha256(binary.read_bytes()).hexdigest(), binary.name]:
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
    if manifest['version'] != version or manifest['platform'] != 'debian-12-amd64':
        raise ValueError('Unexpected server build version or platform')
    if sha256(entries['mumble-server']).hexdigest() != manifest['files']['mumble-server']:
        raise ValueError('The server binary differs from its manifest')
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
