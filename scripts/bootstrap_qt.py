"""Install verified official Qt desktop archives into an isolated prefix."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


def verify(path, entry):
    digest = hashlib.sha256()
    with path.open("rb") as src:
        for chunk in iter(lambda: src.read(1024 * 1024), b""):
            digest.update(chunk)
    if path.stat().st_size != entry["size"] or digest.hexdigest() != entry["sha256"]:
        raise SystemExit(f"Qt archive size or SHA-256 mismatch: {path}")


def archive(entry, cache, offline):
    url = entry["url"]
    path = cache / url.rsplit("/", 1)[1]
    if path.is_file():
        verify(path, entry)
    elif offline:
        raise SystemExit(f"Missing offline Qt archive: {path}")
    else:
        cache.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=cache) as tmp:
            download = Path(tmp) / path.name
            subprocess.run(["curl", "-fsSL", "--retry", "3", "--proto", "=https",
                            "-o", str(download), url], check=True)
            verify(download, entry)
            download.replace(path)
    return path


def extract(path, dest):
    dest.mkdir(parents=True, exist_ok=True)
    seven_zip = shutil.which("7zz") or shutil.which("7z")
    if seven_zip:
        cmd = [seven_zip, "x", "-y", f"-o{dest}", str(path)]
    else:
        cmd = [shutil.which("bsdtar") or "tar", "-xf", str(path), "-C", str(dest)]
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL)


def check(prefix, version):
    cmake = prefix / "lib/cmake"
    config = cmake / "Qt6/Qt6ConfigVersionImpl.cmake"
    if not config.is_file() or f'set(PACKAGE_VERSION "{version}")' not in config.read_text():
        raise SystemExit(f"Expected Qt {version} in {prefix}")
    for module in ("Qt6Core", "Qt6Quick", "Qt6Qml", "Qt6QuickControls2", "Qt6Svg"):
        if not (cmake / module / f"{module}Config.cmake").is_file():
            raise SystemExit(f"Missing {module} in {prefix}")


def install(target, lock, args):
    kit = lock["kits"]["macos" if target.startswith("macos-") else target]
    prefix = args.root.resolve() / target
    receipt = ".qt-kit.json"
    if prefix.exists():
        stamp = prefix / receipt
        if not stamp.is_file() or json.loads(stamp.read_text()) != kit:
            raise SystemExit(f"Unrecognized Qt kit, choose a fresh --root: {prefix}")
        check(prefix, lock["version"])
        return prefix
    prefix.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=prefix.parent) as tmp:
        stage = Path(tmp) / "qt"
        for module, entry in kit.items():
            path = archive(entry, args.cache.resolve(), args.offline)
            extract(path, stage / "lib" if module == "icu" else stage)
        check(stage, lock["version"])
        (stage / receipt).write_text(json.dumps(kit, indent=2) + "\n")
        stage.rename(prefix)
    return prefix


def main():
    lock = json.loads(Path(__file__).with_name("qt.lock.json").read_text())
    parser = argparse.ArgumentParser(description=__doc__)
    targets = [t for t in lock["kits"] if t != "macos"] + ["macos-x64", "macos-arm64"]
    parser.add_argument("target", choices=targets)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--cache", type=Path, required=True)
    parser.add_argument("--offline", action="store_true")
    parser.add_argument("--github-env", action="store_true")
    args = parser.parse_args()
    env = {"QT_PREFIX": install(args.target, lock, args)}
    if args.target == "windows-arm64":
        env["QT_HOST"] = install("windows-x64", lock, args)
    lines = "".join(f"{key}={value}\n" for key, value in env.items())
    print(lines, end="")
    if args.github_env:
        with open(os.environ["GITHUB_ENV"], "a", encoding="utf-8") as output:
            output.write(lines)


if __name__ == "__main__":
    main()
