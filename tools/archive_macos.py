"""Compress an already verified Umeshu desktop bundle and prove it survives extraction."""

import argparse
import gzip
import hashlib
import json
import lzma
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import tarfile
import tempfile

import build_macos

FORMATS = ("xz", "zst", "gz")
WINDOW = 1 << 27  # 128 MiB lets the compressor reuse distant Wine and DXMT code.


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def inventory(root):
    """Compare contents and permissions without following framework or Wine symlinks."""
    entries = {}
    for path in [root, *root.rglob("*")]:
        mode = path.lstat().st_mode
        if stat.S_ISLNK(mode):
            target = os.readlink(path)
            if os.path.isabs(target) or not path.resolve(strict=True).is_relative_to(root):
                raise ValueError(f"External bundle link: {path} -> {target}")
            value = target
        elif stat.S_ISREG(mode):
            value = sha256(path)
        elif stat.S_ISDIR(mode):
            value = None
        else:
            raise ValueError(f"Unsupported bundle entry: {path}")
        entries[path.relative_to(root.parent)] = (mode, value)
    return entries


def write_tar(bundle, entries, destination):
    # Keep matching PE filenames near each other, even in large multi-arch bundles.
    # Directories precede files and symlinks come last.
    def order(path):
        mode = entries[path][0]
        if stat.S_ISDIR(mode):
            return (0, "", path)
        return (2 if stat.S_ISLNK(mode) else 1, path.name, path)

    def clean_owner(info):
        info.uid = info.gid = 0
        info.uname = info.gname = ""
        info.mtime = int(info.mtime)
        return info

    with tarfile.open(destination, "w", format=tarfile.PAX_FORMAT) as archive:
        for rel in sorted(entries, key=order):
            archive.add(bundle.parent / rel, arcname=rel.as_posix(), recursive=False, filter=clean_owner)


def compress(raw, archive, fmt):
    if fmt == "xz":
        # One LZMA2 stream. A small fixture needs a much smaller dictionary.
        size = min(WINDOW, max(1 << 20, raw.stat().st_size))
        filters = [{"id": lzma.FILTER_LZMA2, "preset": 6, "dict_size": size}]
        with raw.open("rb") as src, lzma.open(archive, "wb", filters=filters) as dst:
            shutil.copyfileobj(src, dst, 1 << 20)
    elif fmt == "zst":
        subprocess.run(["zstd", "-q", "-19", "--long=27", "-T2", "--check", raw, "-o", archive], check=True)
    elif fmt == "gz":
        with raw.open("rb") as src, gzip.open(archive, "wb", compresslevel=6) as dst:
            shutil.copyfileobj(src, dst, 1 << 20)
    else:
        raise ValueError(f"Unknown desktop format: {fmt}")


def verify(archive, fmt, expected, work):
    """Exercise the actual system extractor, then validate every file in the restored package."""
    restored = work / "restored"
    restored.mkdir()
    if fmt == "zst":
        raw = work / "decoded.tar"
        subprocess.run(["zstd", "-q", "-d", "--long=27", archive, "-o", raw], check=True)
        archive = raw
    # Deliberately exclude Homebrew and local utilities for Finder-compatible formats.
    env = {**os.environ, "PATH": "/usr/bin:/bin:/usr/sbin:/sbin"}
    subprocess.run(["/usr/bin/tar", "-xpf", archive, "-C", restored], check=True, env=env)
    bundle = restored / build_macos.BUNDLE
    if list(restored.iterdir()) != [bundle] or not bundle.is_dir() or bundle.is_symlink():
        raise RuntimeError("Invalid desktop archive root")
    actual = inventory(bundle)
    if actual != expected:
        changed = sorted(k for k in actual.keys() | expected.keys() if actual.get(k) != expected.get(k))
        raise RuntimeError(f"Desktop archive changed {len(changed)} entries, first: {changed[0]}")
    build_macos.verify_bundle_codesign(bundle, expected_formal=build_macos.is_formal_codesign_identity())
    # Ad-hoc signatures have no team identity. Check each image, including loose
    # dylibs outside the signed app and framework directories.
    if sys.platform == "darwin":
        for rel in actual:
            image = restored / rel
            if build_macos._is_macho_file(image):
                subprocess.run(["/usr/bin/codesign", "--verify", "--strict", image], check=True)


def pack(bundle, destination, fmt):
    if bundle.is_symlink() or bundle.name != build_macos.BUNDLE or not bundle.is_dir():
        raise ValueError(f"Expected a {build_macos.BUNDLE} directory: {bundle}")
    bundle = bundle.resolve()
    if destination.resolve().is_relative_to(bundle) or not destination.name.endswith(f".tar.{fmt}"):
        raise ValueError(f"Expected an external .tar.{fmt} output file: {destination}")
    entries = inventory(bundle)
    manifest = json.loads((bundle / "manifest.json").read_text(encoding="utf-8"))
    if manifest.get("target") != build_macos.MACOS_TARGET:
        raise ValueError("Manifest target does not match the macOS bundle")
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=destination.parent) as tmp:
        work = Path(tmp)
        raw = work / "payload.tar"
        archive = work / destination.name
        write_tar(bundle, entries, raw)
        compress(raw, archive, fmt)
        verify(archive, fmt, entries, work)
        print(f"Verified {len(entries)} entries, {raw.stat().st_size} -> {archive.stat().st_size} bytes")
        archive.replace(destination)
    print(f"{sha256(destination)}  {destination.name}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bundle", type=Path, default=build_macos.BUILD / build_macos.BUNDLE)
    parser.add_argument("--format", choices=FORMATS, default="xz")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    pack(args.bundle, args.output, args.format)


if __name__ == "__main__":
    main()
