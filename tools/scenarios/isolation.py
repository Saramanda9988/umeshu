"""Isolated writable game copy, prefix management, save seeds, and original game_dir integrity verification."""

from __future__ import annotations

import hashlib
import os
import shutil
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Any


def _sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        while True:
            chunk = fh.read(65536)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


@dataclass(frozen=True)
class FileFingerprint:
    size: int
    sha256: str
    is_symlink: bool = False
    link_target: str | None = None

    def to_dict(self) -> dict[str, Any]:
        out: dict[str, Any] = {"size": self.size, "sha256": self.sha256}
        if self.is_symlink:
            out["is_symlink"] = True
            out["link_target"] = self.link_target
        return out


def snapshot_directory(root: Path) -> dict[str, FileFingerprint]:
    """Capture a deterministic manifest (relative path -> size + SHA-256) of a directory tree."""
    manifest: dict[str, FileFingerprint] = {}
    if not root.exists():
        return manifest
    root = root.resolve()
    for dirpath, dirnames, filenames in os.walk(root, followlinks=False):
        dirnames.sort()
        filenames.sort()
        base = Path(dirpath)
        for name in filenames + [d for d in dirnames if (base / d).is_symlink()]:
            p = base / name
            rel = p.relative_to(root).as_posix()
            if p.is_symlink():
                target = os.readlink(p)
                manifest[rel] = FileFingerprint(
                    size=len(target.encode("utf-8")),
                    sha256=hashlib.sha256(target.encode("utf-8")).hexdigest(),
                    is_symlink=True,
                    link_target=target,
                )
            elif p.is_file():
                st = p.stat()
                manifest[rel] = FileFingerprint(size=st.st_size, sha256=_sha256_file(p))
    return manifest


def manifest_digest(manifest: dict[str, FileFingerprint]) -> str:
    """Compute a single deterministic SHA-256 digest representing an entire directory manifest."""
    h = hashlib.sha256()
    for rel in sorted(manifest):
        fp = manifest[rel]
        h.update(f"{rel}\t{fp.size}\t{fp.sha256}\t{int(fp.is_symlink)}\n".encode("utf-8"))
    return h.hexdigest()


def diff_manifests(
    before: dict[str, FileFingerprint],
    after: dict[str, FileFingerprint],
) -> dict[str, Any]:
    before_keys = set(before.keys())
    after_keys = set(after.keys())
    added = sorted(after_keys - before_keys)
    removed = sorted(before_keys - after_keys)
    modified = sorted(k for k in (before_keys & after_keys) if before[k] != after[k])
    return {
        "ok": not (added or removed or modified),
        "added": added,
        "removed": removed,
        "modified": modified,
        "before_file_count": len(before),
        "after_file_count": len(after),
        "before_digest": manifest_digest(before),
        "after_digest": manifest_digest(after),
    }


def _copy_tree_isolated(src: Path, dst: Path) -> str:
    """Create a writable isolated copy of `src` at `dst` (APFS CoW clone or deep copy; NEVER hard links)."""
    if dst.exists() or dst.is_symlink():
        raise FileExistsError(dst)
    dst.parent.mkdir(parents=True, exist_ok=True)
    if not src.exists():
        dst.mkdir(parents=True, exist_ok=True)
        return "empty_virtual"

    # Try macOS APFS copy-on-write clone (`cp -cR`) first for large visual novels.
    if sys.platform == "darwin":
        res = subprocess.run(
            ["cp", "-cR", str(src), str(dst)],
            capture_output=True,
            text=True,
        )
        if res.returncode == 0 and dst.is_dir():
            return "apfs_cow_clone"
        if dst.exists():
            shutil.rmtree(dst)

    shutil.copytree(src, dst, symlinks=False, copy_function=shutil.copy2)
    return "deep_copy"


def _verify_no_hardlinks(src: Path, dst: Path) -> None:
    """Ensure no copied regular file shares an inode with the source (hard links are forbidden)."""
    if not src.exists() or not dst.exists():
        return
    src = src.resolve()
    dst = dst.resolve()
    for dirpath, _dirnames, filenames in os.walk(dst):
        for name in filenames:
            dst_file = Path(dirpath) / name
            if not dst_file.is_file() or dst_file.is_symlink():
                continue
            rel = dst_file.relative_to(dst)
            src_file = src / rel
            if src_file.is_file() and not src_file.is_symlink():
                st_s = src_file.stat()
                st_d = dst_file.stat()
                if st_s.st_dev == st_d.st_dev and st_s.st_ino == st_d.st_ino:
                    raise RuntimeError(
                        f"Isolated copy violation: {dst_file} shares inode with original {src_file}"
                    )


@dataclass
class IsolatedWorkspace:
    """Per-run isolated game copy, prefix root, and control directory with game_dir integrity check."""

    original_game_dir: Path
    work_root: Path
    game_dir: Path
    prefix_root: Path
    control_dir: Path
    copy_mode: str
    before_manifest: dict[str, FileFingerprint]
    identity: tuple[int, int]
    seed_dir: Path | None = None
    seed_digest: str | None = None

    @classmethod
    def create(
        cls,
        original_game_dir: Path,
        work_root: Path,
        *,
        seed_dir: Path | None = None,
        virtual: bool = False,
        virtual_exe: str | None = None,
    ) -> IsolatedWorkspace:
        for source in (original_game_dir, seed_dir):
            if source and work_root.resolve().is_relative_to(source.resolve()):
                raise ValueError("Workspace must be outside game and seed directories")
        before = snapshot_directory(original_game_dir)
        seed_manifest = snapshot_directory(seed_dir) if seed_dir else {}
        if any(fp.is_symlink for files in (before, seed_manifest) for fp in files.values()):
            raise ValueError("Game and seed trees must be self-contained, without symlinks")
        work_root.mkdir(mode=0o700, parents=True, exist_ok=False)
        identity = work_root.lstat()
        game_copy = work_root / "game"
        prefix_root = work_root / "prefix_root"
        control_dir = work_root / "control"
        prefix_root.mkdir(parents=True, exist_ok=True)
        control_dir.mkdir(parents=True, exist_ok=True)

        if original_game_dir.is_dir():
            copy_mode = _copy_tree_isolated(original_game_dir, game_copy)
            _verify_no_hardlinks(original_game_dir, game_copy)
        elif virtual:
            game_copy.mkdir(parents=True, exist_ok=True)
            if virtual_exe:
                if Path(virtual_exe).is_absolute() or ".." in Path(virtual_exe).parts:
                    raise ValueError("Virtual executable must be inside the game copy")
                exe_path = game_copy / virtual_exe
                exe_path.parent.mkdir(parents=True, exist_ok=True)
                exe_path.write_bytes(b"MZ" + b"\x00" * 126)
            copy_mode = "virtual_stub"
        else:
            raise FileNotFoundError(f"Original game_dir does not exist: {original_game_dir}")

        seed_digest: str | None = None
        if seed_dir is not None and seed_dir.is_dir():
            seed_digest = manifest_digest(seed_manifest)
            # Copy seed files into isolated game copy (save/ or game-local files) and/or prefix seed.
            game_seed = seed_dir / "game"
            prefix_seed = seed_dir / "prefix_root"
            if game_seed.is_dir() or prefix_seed.is_dir():
                if game_seed.is_dir():
                    shutil.copytree(game_seed, game_copy, dirs_exist_ok=True)
                if prefix_seed.is_dir():
                    shutil.copytree(prefix_seed, prefix_root, dirs_exist_ok=True)
            else:
                shutil.copytree(seed_dir, game_copy, dirs_exist_ok=True)

        return cls(
            original_game_dir=original_game_dir,
            work_root=work_root,
            game_dir=game_copy,
            prefix_root=prefix_root,
            control_dir=control_dir,
            copy_mode=copy_mode,
            before_manifest=before,
            identity=(identity.st_dev, identity.st_ino),
            seed_dir=seed_dir,
            seed_digest=seed_digest,
        )

    def cleanup(self) -> None:
        info = self.work_root.lstat()
        if self.work_root.is_symlink() or (info.st_dev, info.st_ino) != self.identity:
            raise OSError("Workspace was replaced; refusing to delete it")
        shutil.rmtree(self.work_root)

    def new_control_dir(self, phase_index: int) -> Path:
        """Create a fresh control subdir for a relaunch while preserving `game_dir` and `prefix_root`."""
        sub = self.work_root / f"control-{phase_index}"
        sub.mkdir(mode=0o700, exist_ok=False)
        self.control_dir = sub
        return sub

    def verify_original_unchanged(self) -> dict[str, Any]:
        after = snapshot_directory(self.original_game_dir) if self.original_game_dir.is_dir() else {}
        diff = diff_manifests(self.before_manifest, after)
        diff["copy_mode"] = self.copy_mode
        diff["original_game_dir"] = str(self.original_game_dir)
        diff["isolated_game_dir"] = str(self.game_dir)
        diff["seed_digest"] = self.seed_digest
        return diff
