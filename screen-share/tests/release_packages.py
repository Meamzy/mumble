"""Load and verify the split Windows packages used by the local smoke test."""

import hashlib
from io import BytesIO
import json
from zipfile import ZipFile


BINARIES = {
    'client': ('mumble.exe', 'renamenoise.dll', 'speexdsp.dll'),
    'server': ('mumble-server.exe',),
}



STOCK_CLIENT_HASHES = {
    'mumble.exe': '3f43b55dd220b03ede3bc55a3ef060750906070c191e9abd3aa36563bac8de71',
    'renamenoise.dll': '9a7c4ba8e208a8600e6c80299fe055c1351ff53d3ee81df380d7953fbebf7638',
    'speexdsp.dll': '5cc7d191a65900fda95fd5719a46f3f636bd74b774d391e11c294b52cb31052e',
}


def read_stock_client(path):
    if path.name.lower() != 'mumble.exe':
        raise ValueError(f'Expected the official Mumble 1.5.939 x64 client executable: {path}')
    binaries = {}
    for filename, expected in STOCK_CLIENT_HASHES.items():
        binary_path = path if filename == 'mumble.exe' else path.with_name(filename)
        binary = binary_path.read_bytes()
        if hashlib.sha256(binary).hexdigest() != expected:
            raise ValueError(f'File does not match the official Mumble 1.5.939 x64 client: {binary_path}')
        binaries[filename] = binary
    return binaries


def read_windows_package(path, component, release):
    """Return only the verified manifest and executable files for this component."""
    platform = 'windows-x64'
    name = f"Mumble-Screen-Share-{component.title()}-{release['version']}-{platform}"
    if path.name != f'{name}.zip':
        raise ValueError(f'Expected a {name}.zip package, got {path.name}')
    data = path.read_bytes()
    digest = hashlib.sha256(data).hexdigest()
    checksum = path.with_suffix('.zip.sha256').read_text(encoding='ascii').split()
    if checksum != [digest, path.name]:
        raise ValueError(f'Archive does not match the SHA-256 file: {path}')

    filenames = ('version.json', *BINARIES[component])
    with ZipFile(BytesIO(data)) as archive:
        members = archive.namelist()
        if any(members.count(f'{name}/{file}') != 1 for file in filenames):
            raise ValueError(f'Package is missing required files or contains duplicate entries: {path}')
        manifest_data = archive.read(f'{name}/version.json')
        manifest = json.loads(manifest_data)
        metadata = {**release, 'platform': platform, 'component': component}
        if not isinstance(manifest, dict) or any(manifest.get(key) != value for key, value in metadata.items()):
            raise ValueError(f'Package manifest does not match the expected release and component: {path}')
        expected = manifest.get('files')
        if not isinstance(expected, dict) or set(expected) != set(BINARIES[component]):
            raise ValueError(f'Package manifest does not list the required binaries: {path}')
        binaries = {file: archive.read(f'{name}/{file}') for file in BINARIES[component]}
    if any(hashlib.sha256(binary).hexdigest().upper() != expected[file] for file, binary in binaries.items()):
        raise ValueError(f'A package binary does not match the manifest: {path}')
    return {'version.json': manifest_data, **binaries}
