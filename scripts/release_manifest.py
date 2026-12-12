"""Check CI package candidates and write release-manifest.json (a CI record, not an asset).

Every archive must match its .sha256, extract safely, pass verify_package and come from
the tagged commit with the tagged version. A platform is published only when its package
can run interactive sessions and that host ran original software (docs/testing.md); the
others stay CI candidates with the reason recorded. The publishable set must equal --require.
Prints only the archives to upload, one per line; GitHub shows each asset's SHA-256.
Publishes nothing itself.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import stat
import sys
import tarfile
import tempfile
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from verify_package import EXECUTION_VALIDATED, MACHINES, verify  # noqa: E402


def sha(path):
    with open(path, 'rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def extract(archive, destination):
    """Extract into destination, refusing absolute paths, '..' and links leaving the package."""
    def safe(name):
        relative = PurePosixPath(name)
        if relative.is_absolute() or '..' in relative.parts:
            raise ValueError('unsafe archive member: ' + name)
        return destination / relative
    if archive.name.endswith('.tar.gz'):
        with tarfile.open(archive) as files:
            for member in files:
                safe(member.name)
            files.extractall(destination, filter='data')
    else:
        with zipfile.ZipFile(archive) as files:
            for item in files.infolist():
                target = safe(item.filename)
                if stat.S_ISLNK(item.external_attr >> 16):
                    link = files.read(item).decode()
                    if PurePosixPath(link).is_absolute() or not (target.parent / link).resolve().is_relative_to(destination.resolve()):
                        raise ValueError('link leaves the package: ' + item.filename)
                    target.parent.mkdir(parents=True, exist_ok=True)
                    os.symlink(link, target)
                elif not item.is_dir():
                    target.parent.mkdir(parents=True, exist_ok=True)
                    target.write_bytes(files.read(item))
                    mode = (item.external_attr >> 16) & 0o777
                    if mode and os.name != 'nt':  # keep the execute bits of the macOS app
                        target.chmod(mode)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('assets', type=Path, help='folder with the downloaded candidates')
    parser.add_argument('--version', required=True)
    parser.add_argument('--commit', required=True)
    parser.add_argument('--require', action='append', default=[], help='platform that must be publishable')
    args = parser.parse_args()
    entries, uploads = [], []
    for platform in MACHINES:
        extension = 'tar.gz' if platform.startswith('linux-') else 'zip'
        name = f'psp-native-{args.version}-{platform}.{extension}'
        archive = args.assets / name
        entry = dict(platform=platform, file=name, compiled_and_tested=False, published=False)
        if not archive.exists():
            entry['reason'] = 'no candidate: the build, tests or package smoke did not pass'
            entries.append(entry)
            continue
        checksum = (args.assets / (name + '.sha256')).read_text(encoding='ascii').split()
        if checksum != [sha(archive), name]:
            raise ValueError('checksum file does not match ' + name)
        with tempfile.TemporaryDirectory() as directory:
            extract(archive, Path(directory))
            manifest = verify(Path(directory) / name.removesuffix('.' + extension))
        if (manifest['version'], manifest['platform'], manifest['source_commit']) != (args.version, platform, args.commit):
            raise ValueError(name + ' was not built from the tagged commit and version')
        if manifest['source_dirty']:
            raise ValueError(name + ' was built from modified sources')
        entry.update(compiled_and_tested=True, sha256=sha(archive), bytes=archive.stat().st_size,
                     qt=manifest['qt_version'], interactive_host=manifest['interactive_host'],
                     execution_validated=manifest['execution_validated'])
        if manifest['interactive_host'] and manifest['execution_validated'] and platform in EXECUTION_VALIDATED:
            entry['published'] = True
            uploads.append(archive)
        elif not manifest['interactive_host']:
            entry['reason'] = 'no native session backend on this platform yet (window, audio, input and video adapters are Windows x64 only)'
        else:
            entry['reason'] = 'no recorded execution of original software on this platform'
        entries.append(entry)
    missing = [p for p in args.require if not any(e['platform'] == p and e['published'] for e in entries)]
    if missing:
        raise ValueError('required platform not publishable: ' + ', '.join(missing))
    unexpected = [e['platform'] for e in entries if e['published'] and e['platform'] not in args.require]
    if unexpected:
        raise ValueError('publishable platform outside the required set: ' + ', '.join(unexpected))
    release = args.assets / 'release-manifest.json'
    release.write_text(json.dumps(dict(format=1, name='psp-native', version=args.version, commit=args.commit,
                                       prerelease='-' in args.version, platforms=entries), indent=1) + '\n',
                       encoding='utf-8', newline='\n')
    for path in uploads:
        print(path)


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, KeyError) as error:
        print('release-manifest: ' + str(error), file=sys.stderr)
        sys.exit(1)
