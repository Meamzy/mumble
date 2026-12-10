#!/usr/bin/env python3
"""Prepare, build, verify, and publish versioned Mumble Screen Share packages."""

import argparse
import hashlib
import json
from pathlib import Path
import platform
import re
import stat
import subprocess
import sys
from zipfile import ZipFile


SCRIPTS = Path(__file__).resolve().parent
REPO = SCRIPTS.parents[1]
METADATA = Path('screen-share/preview/version.json')
REVISION = Path('screen-share/installer/revision.json')
TAG_PREFIX = 'screen-share-v'
VERSION = r'(?:0|[1-9]\d*)\.(?:0|[1-9]\d*)\.(?:0|[1-9]\d*)'
DOCKER_FILES = {
    'Dockerfile', 'compose.yaml', 'entrypoint.sh', 'mumble-server.ini', '.env.example', '.dockerignore', 'README.md',
}


def git(*args):
    return subprocess.check_output(['git', *args], cwd=REPO, encoding='utf-8').strip()


def run(*args):
    subprocess.run(args, cwd=REPO, check=True)


def read_json(path):
    return json.loads(path.read_text(encoding='utf-8'))


def release_metadata():
    release = read_json(REPO / METADATA)
    if not re.fullmatch(VERSION, release['version']):
        raise ValueError('Invalid release version')
    return release


def clean_source():
    if git('status', '--porcelain', '--ignore-submodules=none'):
        raise ValueError('The release requires a clean source checkout.')
    return git('rev-parse', 'HEAD')


def version_parts(version):
    return tuple(map(int, version.split('.')))


def prepare(args):
    base = clean_source()
    if git('branch', '--show-current'):
        raise ValueError('Prepare the release in a detached checkout.')
    bundle = args.bundle.resolve()
    if bundle.exists():
        raise FileExistsError(bundle)

    release = release_metadata()
    current = release['version']
    tags = [tag for tag in git('tag', '--list', f'{TAG_PREFIX}*').splitlines()
            if re.fullmatch(VERSION, tag.removeprefix(TAG_PREFIX))]
    latest = max(tags, key=lambda tag: version_parts(tag.removeprefix(TAG_PREFIX)), default='')
    latest_version = latest.removeprefix(TAG_PREFIX) if latest else current
    parts = list(max(version_parts(current), version_parts(latest_version)))
    index = ('major', 'minor', 'patch').index(args.bump)
    parts[index] += 1
    parts[index + 1:] = [0] * (2 - index)
    release['version'] = version = '.'.join(map(str, parts))

    revision = read_json(REPO / REVISION)
    previous_revision = revision['windowsPatchFileRevision']
    if latest:
        tagged_file = f'{latest}:{REVISION.as_posix()}'
        if subprocess.run(['git', 'cat-file', '-e', tagged_file], cwd=REPO, capture_output=True).returncode == 0:
            tagged_revision = json.loads(git('show', tagged_file))['windowsPatchFileRevision']
            previous_revision = max(previous_revision, tagged_revision)
    if max(*parts, previous_revision + 1) > 65535:
        raise ValueError('Release numbers exceed the Windows file-version limit.')
    revision.update(windowsPatchFileRevision=previous_revision + 1, windowsSetupRevision=1)

    files = {METADATA: json.dumps(release, indent=2) + '\n', REVISION: json.dumps(revision, indent=2) + '\n'}
    for path, pattern in {
        'screen-share/CMakeLists.txt': r'(?<=project\(MumbleScreenshare VERSION ){version}(?= LANGUAGES)',
        'screen-share/web/app.mjs': r"(?<=build: '){version}(?=', role:)",
        'screen-share/docker/compose.yaml': r'(?<=image: mumble-screen-share/server:){version}(?=\s*$)',
    }.items():
        content = (REPO / path).read_text(encoding='utf-8')
        replaced, count = re.subn(pattern.replace('{version}', re.escape(current)), version, content, flags=re.MULTILINE)
        if count != 1:
            raise ValueError(f'Could not locate the current release version in {path}.')
        files[Path(path)] = replaced
    for path, content in files.items():
        (REPO / path).write_text(content, encoding='utf-8', newline='\n')
    run('git', '-c', 'user.name=Mumble Screen Share Release',
        '-c', 'user.email=41898282+github-actions[bot]@users.noreply.github.com',
        'commit', '-m', f'Prepare Mumble Screen Share {version}', '--', *files)
    bundle.parent.mkdir(parents=True, exist_ok=True)
    run('git', 'bundle', 'create', bundle, 'HEAD', f'^{base}')
    print(f'{TAG_PREFIX}{version} at {git("rev-parse", "HEAD")}')


def release_root(root, version):
    return root.resolve() if root else REPO / 'out' / f'release-{version}'


def linux(args):
    if platform.system() != 'Linux' or platform.machine() != 'x86_64':
        raise ValueError('Build the Docker server package on Debian 12 amd64.')
    distribution = platform.freedesktop_os_release()
    if (distribution.get('ID'), distribution.get('VERSION_ID')) != ('debian', '12'):
        raise ValueError('Build the Docker server package on Debian 12 amd64.')
    clean_source()
    version = release_metadata()['version']
    root = release_root(args.release_root, version)
    native = root / 'linux-build'
    media = args.media_source.resolve(strict=True)
    relay_tests = root / 'relay-tests'
    run('cmake', '-S', REPO / 'screen-share/tests/relay', '-B', relay_tests, '-DCMAKE_BUILD_TYPE=Release')
    run('cmake', '--build', relay_tests, '--parallel', '2')
    run('ctest', '--test-dir', relay_tests, '--output-on-failure')
    run('bash', SCRIPTS / 'Build-Linux-Server.sh', media, native)
    run(sys.executable, '-B', SCRIPTS / 'Package-Linux-Server.py',
        '--server', native / 'mumble-server', '--media-source', media, '--output-dir', native)
    archive = native / f'Mumble-Screen-Share-Server-{version}-debian-12-amd64.tar.gz'
    run(sys.executable, '-B', SCRIPTS / 'Package-Docker.py', archive, '--output-dir', root / 'packages')


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def verified_assets(args):
    source = clean_source()
    release = release_metadata()
    version = release['version']
    packages = release_root(args.release_root, version) / 'packages'
    client = (args.windows_packages or packages) / f'Mumble-Screen-Share-Client-{version}-windows-x64.zip'
    server = (args.docker_packages or packages) / f'Mumble-Screen-Share-Server-{version}-docker-amd64.zip'
    common_licenses = {'Mumble.txt', 'nlohmann-json.txt', 'GSL.txt'}
    common_licenses.update(f'upstream/{path.name}' for path in (REPO / '3rdPartyLicenses').glob('*.txt'))
    assets = {}
    for archive, prefix, component, target, binaries, licenses in (
        (client, client.stem + '/', 'client', 'windows-x64', {'mumble.exe', 'renamenoise.dll', 'speexdsp.dll'},
         {'WebView2.txt', 'Renamenoise.txt', 'SpeexDSP.txt'}),
        (server, 'server/', 'server', 'debian-12-amd64', {'mumble-server'},
         {'libdatachannel.txt', 'libjuice.txt', 'libsrtp.txt', 'usrsctp.txt', 'plog.txt'}),
    ):
        sidecar = archive.with_suffix('.zip.sha256')
        archive_hash = digest(archive)
        if sidecar.read_text(encoding='ascii').split() != [archive_hash, archive.name]:
            raise ValueError(f'SHA-256 check failed for {archive.name}.')
        with ZipFile(archive) as package:
            names = package.namelist()
            expected_names = {prefix + name for name in binaries | {'version.json'}}
            expected_names.update(f'{prefix}licenses/{name}' for name in common_licenses | licenses)
            if component == 'client':
                expected_names.add(prefix + 'README.md')
            else:
                expected_names.update(DOCKER_FILES | {'server/SHA256SUMS'})
            if len(names) != len(expected_names) or set(names) != expected_names or any(
                stat.S_ISLNK(item.external_attr >> 16) for item in package.infolist()
            ) or package.testzip() is not None:
                raise ValueError(f'Invalid archive entries in {archive.name}.')
            if component == 'server':
                for name in DOCKER_FILES:
                    original = (REPO / 'screen-share/docker' / name).read_text(encoding='utf-8')
                    if package.read(name).decode('utf-8').replace('\r\n', '\n') != original:
                        raise ValueError(f'{archive.name} has an unexpected {name}.')
            manifest = json.loads(package.read(prefix + 'version.json'))
            expected = {**release, 'sourceCommit': source, 'sourceTreeDirty': False,
                        'component': component, 'platform': target}
            if any(manifest.get(key) != value for key, value in expected.items()) or set(manifest['files']) != binaries:
                raise ValueError(f'{archive.name} was not built from this clean release source.')
            for name in binaries:
                if hashlib.sha256(package.read(prefix + name)).hexdigest() != manifest['files'][name].lower():
                    raise ValueError(f'{archive.name} contains an invalid {name}.')
        assets[archive] = archive_hash
        assets[sidecar] = digest(sidecar)
    return source, version, assets


def verify(args):
    source, version, assets = verified_assets(args)
    print(f'Verified {TAG_PREFIX}{version} at {source}')
    for path, sha256 in assets.items():
        print(f'{sha256}  {path.name}')


def github_release(repository, tag):
    pages = json.loads(subprocess.check_output(
        ['gh', 'api', '--hostname', 'github.com', '--paginate', '--slurp', f'repos/{repository}/releases?per_page=100'],
        cwd=REPO, encoding='utf-8'))
    return next((release for page in pages for release in page if release['tag_name'] == tag), None)


def publish(args):
    source, version, assets = verified_assets(args)
    repository = args.repo
    if not re.fullmatch(r'[A-Za-z0-9-]+/[A-Za-z0-9_.-]+', repository):
        raise ValueError('Use the GitHub owner/repository name.')
    slug = repository.lower()
    if slug == 'mumble-voip/mumble':
        raise ValueError('Publish Screen Share releases from a fork.')
    allowed = {f'https://github.com/{slug}', f'git@github.com:{slug}'}
    fetch_url = git('remote', 'get-url', 'origin')
    push_urls = git('remote', 'get-url', '--push', '--all', 'origin').splitlines()
    if len(push_urls) != 1 or any(url.lower().removesuffix('.git') not in allowed for url in [fetch_url, *push_urls]):
        raise ValueError('The publication repository does not match the origin fetch and push URLs.')
    tag = TAG_PREFIX + version
    release_repo = f'github.com/{repository}'
    ref = f'refs/tags/{tag}'
    found = git('ls-remote', 'origin', ref, f'{ref}^{{}}')
    if found:
        refs = {branch: sha for sha, branch in (line.split() for line in found.splitlines())}
        if refs.get(f'{ref}^{{}}', refs.get(ref)) != source:
            raise ValueError(f'{tag} already points to a different commit.')
    else:
        run('git', 'push', 'origin', f'{source}:{ref}')

    release = github_release(repository, tag)
    if release is None:
        notes = (f'Windows x64 portable client and Linux amd64 Docker server.\n\n'
                 f'Build source: `{source}`. SHA-256 files are attached.\n\n'
                 'See the release validation guide for native Windows testing and signing.')
        notes_args = ['--notes-file', args.notes.resolve(strict=True)] if args.notes else ['--notes', notes]
        run('gh', 'release', 'create', tag, '--repo', release_repo, '--verify-tag', '--draft',
            '--title', f'Mumble Screen Share {version}', '--prerelease', '--latest=false', *notes_args)
        release = github_release(repository, tag)

    expected = {path.name: sha for path, sha in assets.items()}

    def checked_uploads(result):
        uploaded = {item['name']: item for item in result['assets']}
        if any(name not in expected or item['state'] != 'uploaded' or item.get('digest') != f'sha256:{expected[name]}'
               for name, item in uploaded.items()):
            raise ValueError(f'{tag} has unexpected or different release assets.')
        return uploaded

    if release is None or not release['prerelease']:
        raise ValueError(f'{tag} has different release settings.')
    uploaded = checked_uploads(release)
    if release['draft']:
        missing = [path.resolve() for path in assets if path.name not in uploaded]
        if missing:
            run('gh', 'release', 'upload', tag, '--repo', release_repo, *missing)
        release = github_release(repository, tag)
        if release is None or checked_uploads(release).keys() != expected.keys():
            raise ValueError('The draft is missing verified release assets.')
        run('gh', 'release', 'edit', tag, '--repo', release_repo, '--draft=false', '--prerelease', '--latest=false')
        release = github_release(repository, tag)
    if release is None or release['draft'] or checked_uploads(release).keys() != expected.keys():
        raise ValueError('The published release is missing verified release assets.')
    print(release['html_url'])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest='command', required=True)
    preparation = commands.add_parser('prepare', help='version a detached checkout and export its exact commit')
    preparation.add_argument('--bundle', required=True, type=Path)
    preparation.add_argument('--bump', choices=('patch', 'minor', 'major'), default='patch')
    build = commands.add_parser('linux', help='build and test the Debian 12 Docker kit')
    build.add_argument('--media-source', type=Path, required=True)
    for name in ('verify', 'publish'):
        target = commands.add_parser(name, help=f'{name} the portable Windows client and Docker server')
        target.add_argument('--release-root', type=Path)
        target.add_argument('--windows-packages', type=Path)
        target.add_argument('--docker-packages', type=Path)
    build.add_argument('--release-root', type=Path)
    publication = commands.choices['publish']
    publication.add_argument('--repo', required=True)
    publication.add_argument('--notes', type=Path, help='optional release notes in Markdown')
    args = parser.parse_args()
    try:
        {'prepare': prepare, 'linux': linux, 'verify': verify, 'publish': publish}[args.command](args)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f'Release failed: {error}\n')


if __name__ == '__main__':
    main()
