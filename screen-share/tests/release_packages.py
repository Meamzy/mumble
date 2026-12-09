"""Load and verify the split Windows packages used by the local smoke test."""

import hashlib
from io import BytesIO
import json
from zipfile import ZipFile


BINARIES = {
    'client': ('mumble.exe', 'renamenoise.dll', 'speexdsp.dll'),
    'server': ('mumble-server.exe',),
}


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
