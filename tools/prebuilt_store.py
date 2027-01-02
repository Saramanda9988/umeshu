#!/usr/bin/env python3
"""Immutable GHCR OCI prebuilt component store for Umeshu.

Computes deterministic content-addressed tags for upstream/runtime components
and pushes/pulls verified tar archives as OCI artifacts on GitHub Container
Registry (or a local ``file://`` directory store for offline tests).

No third-party Python dependencies are required (stdlib + system ``tar``).
"""

from __future__ import annotations

import argparse
import base64
from concurrent.futures import ThreadPoolExecutor, as_completed
from dataclasses import dataclass
from datetime import datetime, timezone
import hashlib
import http.client
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time
import tomllib
from typing import Any
import urllib.error
import urllib.parse
import urllib.request

ROOT = Path(__file__).resolve().parents[1]
VERSIONS_PATH = ROOT / "upstream/versions.toml"

DEFAULT_REGISTRY = "ghcr.io"
DEFAULT_OWNER = "saramanda9988"
DEFAULT_PACKAGE = "umeshu-prebuilt"
DEFAULT_ANDROID_NDK = "27.2.12479018"
DEFAULT_LLVM_MINGW_TAG = "20261117"
DEFAULT_MACOS_DEPLOYMENT_TARGET = "26.4"

OCI_MANIFEST_MEDIA_TYPE = "application/vnd.oci.image.manifest.v1+json"
CONFIG_MEDIA_TYPE = "application/vnd.umeshu.prebuilt.config.v1+json"
LAYER_GZIP_MEDIA_TYPE = "application/vnd.umeshu.prebuilt.archive.v1+tar+gzip"
LAYER_ZSTD_MEDIA_TYPE = "application/vnd.umeshu.prebuilt.archive.v1+tar+zstd"

# GHCR enforces a 4.00 MiB maximum body size per chunked PATCH upload.
UPLOAD_CHUNK_BYTES = 3 * 1024 * 1024  # 3 MiB chunked PATCH for large blobs
HTTP_TIMEOUT_SECONDS = 120
MAX_RETRIES = 4


@dataclass(frozen=True)
class ComponentSpec:
    name: str
    platform: str  # "android" | "macos" | "shared"
    tier: str  # "tier1-reusable" | "tier2-abi-coupled"
    schema: int
    submodules: tuple[str, ...] = ()
    version_keys: tuple[str, ...] = ()
    env_params: tuple[str, ...] = ()
    globs: tuple[str, ...] = ()
    description: str = ""


COMPONENTS: dict[str, ComponentSpec] = {
    # --- Shared (Android + macOS) ---
    "wine-prefix-template": ComponentSpec(
        name="wine-prefix-template",
        platform="shared",
        tier="tier2-abi-coupled",
        schema=1,
        submodules=("upstream/wine",),
        env_params=("llvm_mingw_tag",),
        globs=("tools/wine_prune.py", "tools/build_prefix_template.py"),
        description="Shared sanitized ARM64 Wine prefix template",
    ),
    # --- Android Tier 1 (low-coupling reusable) ---
    "cnc-ddraw-x86": ComponentSpec(
        name="cnc-ddraw-x86",
        platform="android",
        tier="tier1-reusable",
        schema=1,
        version_keys=("cnc-ddraw",),
        globs=("upstream/cnc-ddraw/patches/**", "tools/build_android.py"),
        description="Pinned cnc-ddraw x86 DirectDraw DLL",
    ),
    "turnip-arm64": ComponentSpec(
        name="turnip-arm64",
        platform="android",
        tier="tier1-reusable",
        schema=4,
        submodules=("upstream/mesa",),
        env_params=("android_ndk",),
        globs=("tools/build_android.py",),
        description="Mesa Turnip Adreno Vulkan driver (arm64-v8a)",
    ),
    "zink-arm64": ComponentSpec(
        name="zink-arm64",
        platform="android",
        tier="tier1-reusable",
        schema=2,
        submodules=("upstream/mesa",),
        env_params=("android_ndk",),
        globs=("tools/build_android.py",),
        description="Mesa Zink OpenGL-on-Vulkan runtime (arm64-v8a)",
    ),
    "dxvk-pe-x32": ComponentSpec(
        name="dxvk-pe-x32",
        platform="android",
        tier="tier1-reusable",
        schema=3,
        version_keys=("dxvk",),
        globs=(
            "upstream/dxvk/patches/**",
            "crates/umeshu-dxvk/pe/**",
            "crates/umeshu-dxvk/include/**",
            "tools/build_android.py",
        ),
        description="DXVK x32 PE DLLs",
    ),
    "dxvk-pe-x64": ComponentSpec(
        name="dxvk-pe-x64",
        platform="android",
        tier="tier1-reusable",
        schema=3,
        version_keys=("dxvk",),
        globs=(
            "upstream/dxvk/patches/**",
            "crates/umeshu-dxvk/pe/**",
            "crates/umeshu-dxvk/include/**",
            "tools/build_android.py",
        ),
        description="DXVK x64 PE DLLs",
    ),
    "dxvk-pe-arm64ec": ComponentSpec(
        name="dxvk-pe-arm64ec",
        platform="android",
        tier="tier1-reusable",
        schema=3,
        version_keys=("dxvk",),
        env_params=("llvm_mingw_tag",),
        globs=(
            "upstream/dxvk/patches/**",
            "crates/umeshu-dxvk/pe/**",
            "crates/umeshu-dxvk/include/**",
            "tools/build_android.py",
        ),
        description="DXVK ARM64EC PE DLLs",
    ),
    # --- Android Tier 2 (ABI-coupled) ---
    "dxvk-native-arm64": ComponentSpec(
        name="dxvk-native-arm64",
        platform="android",
        tier="tier2-abi-coupled",
        schema=2,
        version_keys=("dxvk",),
        env_params=("android_ndk",),
        globs=(
            "upstream/dxvk/patches/**",
            "crates/umeshu-dxvk/**",
            "crates/umeshu-guest/include/**",
            "crates/umeshu-protocol/include/**",
            "tools/build_android.py",
        ),
        description="ARM64 native DXVK backend and x86 PE proxies",
    ),
    "fex-pe-arm64": ComponentSpec(
        name="fex-pe-arm64",
        platform="android",
        tier="tier2-abi-coupled",
        schema=2,
        version_keys=("fex",),
        env_params=("llvm_mingw_tag",),
        globs=(
            "upstream/fex/patches/**",
            "crates/umeshu-guest/include/**",
            "tools/build_android.py",
        ),
        description="Android FEX WoW64 & ARM64EC PE DLLs",
    ),
    "wine-android-arm64": ComponentSpec(
        name="wine-android-arm64",
        platform="android",
        tier="tier2-abi-coupled",
        schema=1,
        submodules=("upstream/wine",),
        version_keys=("freetype", "ffmpeg"),
        env_params=("android_ndk", "llvm_mingw_tag"),
        globs=(
            "upstream/versions.toml",
            "crates/umeshu-guest/include/umeshu_guest.h",
            "crates/umeshu-protocol/include/**",
            "upstream/freetype/patches/**",
            "upstream/ffmpeg/patches/**",
            "tools/wine_prune.py",
            "tools/build_android.py",
            "tools/ffmpeg_config.py",
        ),
        description="Android Bionic Wine (arm64-v8a Unix libs + pruned PE archive)",
    ),
    # --- macOS Tier 1 (low-coupling reusable) ---
    "macos-winemetalgl": ComponentSpec(
        name="macos-winemetalgl",
        platform="macos",
        tier="tier1-reusable",
        schema=1,
        submodules=("upstream/winemetalgl",),
        env_params=("macos_deployment_target",),
        globs=("tools/build_macos.py", "upstream/versions.toml"),
        description="macOS ARM64 WineMetalGL native OpenGL core",
    ),
    "macos-ffmpeg": ComponentSpec(
        name="macos-ffmpeg",
        platform="macos",
        tier="tier1-reusable",
        schema=1,
        version_keys=("ffmpeg",),
        env_params=("macos_deployment_target",),
        globs=("upstream/ffmpeg/patches/**", "tools/ffmpeg_config.py", "tools/build_macos.py"),
        description="macOS ARM64 pinned FFmpeg libraries and headers",
    ),
    # --- macOS Tier 2 (ABI-coupled) ---
    "macos-fex-pe": ComponentSpec(
        name="macos-fex-pe",
        platform="macos",
        tier="tier2-abi-coupled",
        schema=1,
        version_keys=("fex",),
        env_params=("llvm_mingw_tag",),
        globs=(
            "upstream/fex/patches/**",
            "crates/umeshu-guest/include/**",
            "crates/umeshu-guest/tests/vectors/**",
            "tests/fex-guest/**",
            "tools/build_android.py",
            "tools/build_macos.py",
        ),
        description="macOS FEX WoW64 & ARM64EC PE DLLs (verified with fex-guest)",
    ),
    "macos-wine": ComponentSpec(
        name="macos-wine",
        platform="macos",
        tier="tier2-abi-coupled",
        schema=3,
        submodules=("upstream/wine", "upstream/winemetalgl"),
        version_keys=("freetype", "ffmpeg"),
        env_params=("macos_deployment_target", "llvm_mingw_tag"),
        globs=(
            "upstream/versions.toml",
            "crates/umeshu-guest/include/umeshu_guest.h",
            "crates/umeshu-protocol/include/**",
            "upstream/freetype/patches/**",
            "upstream/ffmpeg/patches/**",
            "tools/wine_prune.py",
            "tools/build_macos.py",
            "tools/ffmpeg_config.py",
        ),
        description="macOS Apple Silicon native Wine runtime with embedded FFmpeg",
    ),
    "macos-dxmt": ComponentSpec(
        name="macos-dxmt",
        platform="macos",
        tier="tier2-abi-coupled",
        schema=2,
        submodules=("upstream/dxmt", "upstream/wine"),
        version_keys=("zstd",),
        env_params=("macos_deployment_target", "llvm_mingw_tag"),
        globs=(
            "crates/umeshu-dxmt/**",
            "crates/umeshu-guest/include/**",
            "crates/umeshu-display/cpp/*.hpp",
            "crates/umeshu-protocol/include/**",
            "tools/build_macos.py",
            "tools/dxmt_airconv.py",
            "upstream/versions.toml",
        ),
        description="macOS native DXMT, x86 proxies, x32/ARM64EC/x64 PE DLLs and WineMetal",
    ),
}


class PrebuiltStoreError(RuntimeError):
    """Raised when an OCI or local prebuilt store operation fails."""


def default_repository() -> str:
    env_repo = os.environ.get("UMESHU_PREBUILT_REPO", "").strip()
    if env_repo:
        return env_repo.lower()
    gh_repo = os.environ.get("GITHUB_REPOSITORY", "").strip()
    if "/" in gh_repo:
        owner = gh_repo.split("/", 1)[0].lower()
        return f"{owner}/{DEFAULT_PACKAGE}"
    return f"{DEFAULT_OWNER}/{DEFAULT_PACKAGE}"


def default_source_url() -> str:
    gh_repo = os.environ.get("GITHUB_REPOSITORY", "").strip()
    if "/" in gh_repo:
        return f"https://github.com/{gh_repo}"
    return f"https://github.com/{DEFAULT_OWNER}/umeshu"


def _sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def gitlink_rev(root: Path, submodule_path: str) -> str:
    """Resolve the pinned submodule commit from the repository tree (works with submodules=false)."""
    result = subprocess.run(
        ["git", "-C", str(root), "rev-parse", f"HEAD:{submodule_path}"],
        capture_output=True,
        text=True,
    )
    if result.returncode == 0 and result.stdout.strip():
        return result.stdout.strip()
    sub = root / submodule_path
    if (sub / ".git").exists():
        alt = subprocess.run(
            ["git", "-C", str(sub), "rev-parse", "HEAD"],
            capture_output=True,
            text=True,
            check=True,
        )
        return alt.stdout.strip()
    raise PrebuiltStoreError(f"Unable to resolve submodule revision for {submodule_path}: {result.stderr.strip()}")


def expand_globs(root: Path, patterns: tuple[str, ...]) -> list[Path]:
    root_resolved = root.resolve()
    matched: set[Path] = set()
    for pattern in patterns:
        if pattern.endswith("/**"):
            # Python <=3.12 Path.glob("dir/**") only yields directories, not files.
            # Walk recursively via rglob("*") so hashing is identical across Python 3.11-3.14+.
            base = root_resolved / pattern[:-3]
            if base.is_dir():
                for path in base.rglob("*"):
                    if path.is_file():
                        matched.add(path.resolve())
        else:
            for path in root_resolved.glob(pattern):
                if path.is_file():
                    matched.add(path.resolve())
    return sorted(matched, key=lambda p: p.relative_to(root_resolved).as_posix())


def resolve_component(
    name: str,
    *,
    root: Path = ROOT,
    android_ndk: str = DEFAULT_ANDROID_NDK,
    llvm_mingw_tag: str = DEFAULT_LLVM_MINGW_TAG,
    macos_deployment_target: str = DEFAULT_MACOS_DEPLOYMENT_TARGET,
) -> dict[str, Any]:
    if name not in COMPONENTS:
        raise PrebuiltStoreError(f"Unknown prebuilt component: {name!r}")
    spec = COMPONENTS[name]
    root_resolved = root.resolve()
    versions = tomllib.loads((root_resolved / "upstream/versions.toml").read_text(encoding="utf-8"))

    env_values = {
        "android_ndk": android_ndk or DEFAULT_ANDROID_NDK,
        "llvm_mingw_tag": llvm_mingw_tag or DEFAULT_LLVM_MINGW_TAG,
        "macos_deployment_target": macos_deployment_target or DEFAULT_MACOS_DEPLOYMENT_TARGET,
    }

    inputs: dict[str, Any] = {
        "component": spec.name,
        "platform": spec.platform,
        "tier": spec.tier,
        "schema": spec.schema,
        "env": {k: env_values[k] for k in spec.env_params},
        "submodules": {sub: gitlink_rev(root_resolved, sub) for sub in spec.submodules},
        "versions": {
            vk: {
                "version": versions[vk].get("version", ""),
                "rev": versions[vk].get("rev", ""),
                "sha256": versions[vk].get("sha256", ""),
            }
            for vk in spec.version_keys
        },
        "files": {},
    }

    for file_path in expand_globs(root_resolved, spec.globs):
        rel = file_path.relative_to(root_resolved).as_posix()
        inputs["files"][rel] = _sha256_file(file_path)

    canonical = json.dumps(inputs, sort_keys=True, separators=(",", ":")).encode("utf-8")
    digest = _sha256_bytes(canonical)
    tag = f"{spec.name}-v{spec.schema}-{digest[:16]}"
    return {
        "component": spec.name,
        "platform": spec.platform,
        "tier": spec.tier,
        "schema": spec.schema,
        "tag": tag,
        "digest": digest,
        "inputs": inputs,
    }


def _pack_tar_gz(src: Path, archive_path: Path) -> None:
    if not src.exists():
        raise PrebuiltStoreError(f"Source path does not exist: {src}")
    env = os.environ.copy()
    # Prevent AppleDouble ._* metadata files on macOS.
    env["COPYFILE_DISABLE"] = "1"
    if src.is_dir():
        cmd = ["tar", "-czf", str(archive_path), "-C", str(src), "."]
    else:
        cmd = ["tar", "-czf", str(archive_path), "-C", str(src.parent), src.name]
    subprocess.run(cmd, env=env, check=True)


def _validate_tar_members(archive_path: Path, compression: str) -> None:
    mode = "r:gz" if compression == "gzip" else "r:*"
    with tarfile.open(archive_path, mode) as tf:
        for member in tf.getmembers():
            rel = Path(member.name)
            if rel.is_absolute() or ".." in rel.parts:
                raise PrebuiltStoreError(f"Unsafe archive member path: {member.name!r}")
            if member.issym():
                link = Path(member.linkname)
                if link.is_absolute():
                    raise PrebuiltStoreError(f"Absolute symlink not allowed in prebuilt archive: {member.name!r} -> {member.linkname!r}")
                # Ensure symlink stays inside the virtual archive root.
                if os.path.normpath(os.path.join(rel.parent.as_posix(), member.linkname)).startswith(".."):
                    raise PrebuiltStoreError(
                        f"Escaping symlink in prebuilt archive: {member.name!r} -> {member.linkname!r}"
                    )
            elif member.islnk():
                if Path(member.linkname).is_absolute() or ".." in Path(member.linkname).parts:
                    raise PrebuiltStoreError(f"Unsafe hardlink in prebuilt archive: {member.name!r} -> {member.linkname!r}")


def _unpack_tar(archive_path: Path, out: Path, media_type: str) -> None:
    if media_type == LAYER_GZIP_MEDIA_TYPE:
        compression = "gzip"
        flag = "-xzf"
    elif media_type == LAYER_ZSTD_MEDIA_TYPE:
        compression = "zstd"
        flag = "--zstd"
    else:
        raise PrebuiltStoreError(f"Unsupported prebuilt layer mediaType: {media_type!r}")

    if compression == "gzip":
        _validate_tar_members(archive_path, "gzip")

    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=out.parent, prefix=".prebuilt-extract-") as tmp:
        stage = Path(tmp) / "stage"
        stage.mkdir(parents=True, exist_ok=True)
        if compression == "gzip":
            cmd = ["tar", flag, str(archive_path), "-C", str(stage)]
        else:
            cmd = ["tar", "--zstd", "-xf", str(archive_path), "-C", str(stage)]
        subprocess.run(cmd, check=True)
        if out.exists():
            if out.is_dir() and not out.is_symlink():
                shutil.rmtree(out)
            else:
                out.unlink()
        shutil.move(str(stage), str(out))


class _StripAuthOnCrossHostRedirect(urllib.request.HTTPRedirectHandler):
    """Strip Authorization header when redirected to a different host (e.g. GHCR -> Azure Blob CDN)."""

    def redirect_request(self, req, fp, code, msg, headers, newurl):
        new_req = super().redirect_request(req, fp, code, msg, headers, newurl)
        if new_req is None:
            return None
        old_host = urllib.parse.urlparse(req.full_url).netloc.lower()
        new_host = urllib.parse.urlparse(new_req.full_url).netloc.lower()
        if old_host != new_host:
            new_req.remove_header("Authorization")
            new_req.remove_header("authorization")
        return new_req


class FileBackend:
    """Local filesystem OCI-like store for hermetic tests and local caching."""

    def __init__(self, root: Path, repository: str) -> None:
        self.base = root / repository
        self.blobs = self.base / "blobs"
        self.manifests = self.base / "manifests"

    def exists(self, tag: str) -> str | None:
        manifest_path = self.manifests / f"{tag}.json"
        if not manifest_path.is_file():
            return None
        return "sha256:" + _sha256_file(manifest_path)

    def get_manifest_and_config(self, tag: str) -> tuple[dict[str, Any], dict[str, Any], str]:
        manifest_path = self.manifests / f"{tag}.json"
        if not manifest_path.is_file():
            raise PrebuiltStoreError(f"Prebuilt tag not found in local store: {tag}")
        raw = manifest_path.read_bytes()
        manifest = json.loads(raw.decode("utf-8"))
        cfg_digest = manifest["config"]["digest"]
        cfg_bytes = (self.blobs / cfg_digest.replace(":", "_")).read_bytes()
        if "sha256:" + _sha256_bytes(cfg_bytes) != cfg_digest:
            raise PrebuiltStoreError(f"Config digest mismatch for {tag}")
        return manifest, json.loads(cfg_bytes.decode("utf-8")), "sha256:" + _sha256_bytes(raw)

    def pull_blob(self, digest: str, dest: Path) -> None:
        src = self.blobs / digest.replace(":", "_")
        if not src.is_file():
            raise PrebuiltStoreError(f"Missing blob {digest}")
        shutil.copy2(src, dest)
        actual = "sha256:" + _sha256_file(dest)
        if actual != digest:
            raise PrebuiltStoreError(f"Blob digest mismatch: expected {digest}, got {actual}")

    def push(self, tag: str, config_bytes: bytes, archive_path: Path, annotations: dict[str, str]) -> str:
        self.blobs.mkdir(parents=True, exist_ok=True)
        self.manifests.mkdir(parents=True, exist_ok=True)
        cfg_digest = "sha256:" + _sha256_bytes(config_bytes)
        (self.blobs / cfg_digest.replace(":", "_")).write_bytes(config_bytes)

        layer_digest = "sha256:" + _sha256_file(archive_path)
        shutil.copy2(archive_path, self.blobs / layer_digest.replace(":", "_"))

        manifest = {
            "schemaVersion": 2,
            "mediaType": OCI_MANIFEST_MEDIA_TYPE,
            "config": {
                "mediaType": CONFIG_MEDIA_TYPE,
                "size": len(config_bytes),
                "digest": cfg_digest,
            },
            "layers": [
                {
                    "mediaType": LAYER_GZIP_MEDIA_TYPE,
                    "size": archive_path.stat().st_size,
                    "digest": layer_digest,
                    "annotations": {"org.opencontainers.image.title": "payload.tar.gz"},
                }
            ],
            "annotations": annotations,
        }
        manifest_bytes = json.dumps(manifest, indent=2, sort_keys=True).encode("utf-8")
        (self.manifests / f"{tag}.json").write_bytes(manifest_bytes)
        return "sha256:" + _sha256_bytes(manifest_bytes)


class OciRegistryBackend:
    """Minimal OCI Distribution v1.1 client tailored for GHCR."""

    def __init__(
        self,
        registry: str,
        repository: str,
        *,
        token: str | None = None,
        scheme: str = "https",
    ) -> None:
        self.registry = registry.rstrip("/")
        self.repository = repository.strip("/")
        self.token = token
        self.scheme = scheme
        self._bearer_cache: dict[str, str] = {}
        self._opener = urllib.request.build_opener(_StripAuthOnCrossHostRedirect())

    @property
    def base_url(self) -> str:
        return f"{self.scheme}://{self.registry}"

    def _retry(self, fn):
        last_err: Exception | None = None
        for attempt in range(MAX_RETRIES):
            try:
                return fn()
            except urllib.error.HTTPError as err:
                if err.code in (429, 500, 502, 503, 504) and attempt + 1 < MAX_RETRIES:
                    time.sleep(min(2 ** attempt, 8))
                    last_err = err
                    continue
                raise
            except (urllib.error.URLError, http.client.HTTPException, TimeoutError, OSError) as err:
                if attempt + 1 < MAX_RETRIES:
                    time.sleep(min(2 ** attempt, 8))
                    last_err = err
                    continue
                raise
        assert last_err is not None
        raise last_err

    def _bearer_token(self, actions: str) -> str | None:
        if actions in self._bearer_cache:
            return self._bearer_cache[actions]
        # Exchange credential via /token endpoint (GHCR / Docker Registry Bearer auth).
        scope = f"repository:{self.repository}:{actions}"
        query = urllib.parse.urlencode({"service": self.registry, "scope": scope})
        url = f"{self.base_url}/token?{query}"
        headers: dict[str, str] = {"Accept": "application/json"}
        if self.token:
            basic = base64.b64encode(f"x-access-token:{self.token}".encode("utf-8")).decode("ascii")
            headers["Authorization"] = f"Basic {basic}"
        req = urllib.request.Request(url, headers=headers, method="GET")
        try:
            with self._retry(lambda: self._opener.open(req, timeout=HTTP_TIMEOUT_SECONDS)) as resp:
                data = json.loads(resp.read().decode("utf-8"))
        except urllib.error.HTTPError as err:
            code = err.code
            err.close()
            if code == 404:
                # Some custom/test registries don't use /token and accept direct Bearer/anonymous.
                return self.token
            raise PrebuiltStoreError(
                f"Failed to acquire OCI token for {self.repository} ({actions}): HTTP {code}"
            ) from err
        tok = data.get("token") or data.get("access_token")
        if not tok:
            raise PrebuiltStoreError(f"OCI token response missing token field for {self.repository}")
        self._bearer_cache[actions] = tok
        return tok

    def _auth_headers(self, actions: str, extra: dict[str, str] | None = None) -> dict[str, str]:
        headers = dict(extra or {})
        tok = self._bearer_token(actions)
        if tok:
            headers["Authorization"] = f"Bearer {tok}"
        return headers

    def exists(self, tag: str) -> str | None:
        url = f"{self.base_url}/v2/{self.repository}/manifests/{tag}"
        try:
            headers = self._auth_headers("pull", {"Accept": OCI_MANIFEST_MEDIA_TYPE})
        except PrebuiltStoreError:
            # Brand-new private/uncreated GHCR package without pull token yet -> treat as miss.
            return None
        req = urllib.request.Request(url, headers=headers, method="HEAD")
        try:
            with self._retry(lambda: self._opener.open(req, timeout=HTTP_TIMEOUT_SECONDS)) as resp:
                digest = resp.headers.get("Docker-Content-Digest")
                return digest or "present"
        except urllib.error.HTTPError as err:
            code = err.code
            err.close()
            if code in (401, 403, 404):
                return None
            raise PrebuiltStoreError(f"Failed checking {self.repository}:{tag}: HTTP {code}") from err

    def get_manifest_and_config(self, tag: str) -> tuple[dict[str, Any], dict[str, Any], str]:
        url = f"{self.base_url}/v2/{self.repository}/manifests/{tag}"
        headers = self._auth_headers("pull", {"Accept": OCI_MANIFEST_MEDIA_TYPE})
        req = urllib.request.Request(url, headers=headers, method="GET")
        try:
            with self._retry(lambda: self._opener.open(req, timeout=HTTP_TIMEOUT_SECONDS)) as resp:
                raw = resp.read()
                digest = resp.headers.get("Docker-Content-Digest") or ("sha256:" + _sha256_bytes(raw))
        except urllib.error.HTTPError as err:
            raise PrebuiltStoreError(f"Failed pulling manifest {self.repository}:{tag}: HTTP {err.code}") from err
        manifest = json.loads(raw.decode("utf-8"))
        cfg_digest = manifest["config"]["digest"]
        with tempfile.NamedTemporaryFile(delete=False) as tf:
            tmp_cfg = Path(tf.name)
        try:
            self.pull_blob(cfg_digest, tmp_cfg)
            config = json.loads(tmp_cfg.read_text(encoding="utf-8"))
        finally:
            tmp_cfg.unlink(missing_ok=True)
        return manifest, config, digest

    def pull_blob(self, digest: str, dest: Path) -> None:
        url = f"{self.base_url}/v2/{self.repository}/blobs/{digest}"
        headers = self._auth_headers("pull")
        req = urllib.request.Request(url, headers=headers, method="GET")

        def _download() -> str:
            hasher = hashlib.sha256()
            with self._opener.open(req, timeout=HTTP_TIMEOUT_SECONDS) as resp, dest.open("wb") as out_fh:
                while True:
                    chunk = resp.read(1024 * 1024)
                    if not chunk:
                        break
                    hasher.update(chunk)
                    out_fh.write(chunk)
            return "sha256:" + hasher.hexdigest()

        try:
            actual = self._retry(_download)
        except urllib.error.HTTPError as err:
            raise PrebuiltStoreError(f"Failed downloading blob {digest}: HTTP {err.code}") from err
        if actual != digest:
            dest.unlink(missing_ok=True)
            raise PrebuiltStoreError(f"Downloaded blob digest mismatch: expected {digest}, got {actual}")

    def _blob_exists(self, digest: str) -> bool:
        url = f"{self.base_url}/v2/{self.repository}/blobs/{digest}"
        headers = self._auth_headers("pull,push")
        req = urllib.request.Request(url, headers=headers, method="HEAD")
        try:
            with self._retry(lambda: self._opener.open(req, timeout=HTTP_TIMEOUT_SECONDS)):
                return True
        except urllib.error.HTTPError as err:
            code = err.code
            err.close()
            if code == 404:
                return False
            raise

    def _http_request_raw(
        self,
        method: str,
        url: str,
        *,
        headers: dict[str, str],
        body: bytes = b"",
    ) -> tuple[int, dict[str, str], bytes]:
        parsed = urllib.parse.urlparse(url)
        conn_cls = http.client.HTTPSConnection if parsed.scheme == "https" else http.client.HTTPConnection
        path = parsed.path or "/"
        if parsed.query:
            path += "?" + parsed.query

        def _once() -> tuple[int, dict[str, str], bytes]:
            conn = conn_cls(parsed.netloc, timeout=HTTP_TIMEOUT_SECONDS)
            try:
                req_headers = dict(headers)
                req_headers["Content-Length"] = str(len(body))
                conn.request(method, path, body=body, headers=req_headers)
                resp = conn.getresponse()
                resp_body = resp.read()
                resp_headers = {k.lower(): v for k, v in resp.getheaders()}
                if resp.status in (429, 500, 502, 503, 504):
                    raise urllib.error.HTTPError(url, resp.status, resp.reason, resp.headers, None)
                return resp.status, resp_headers, resp_body
            finally:
                conn.close()

        return self._retry(_once)

    def _upload_blob(self, digest: str, size: int, path_or_bytes: Path | bytes) -> None:
        if self._blob_exists(digest):
            return
        init_url = f"{self.base_url}/v2/{self.repository}/blobs/uploads/"
        status, resp_headers, resp_body = self._http_request_raw(
            "POST", init_url, headers=self._auth_headers("pull,push")
        )
        if status not in (201, 202):
            raise PrebuiltStoreError(
                f"Failed to initiate blob upload for {digest}: HTTP {status} {resp_body.decode('utf-8', 'replace')}"
            )
        location = urllib.parse.urljoin(self.base_url, resp_headers["location"])

        if isinstance(path_or_bytes, bytes) or size <= UPLOAD_CHUNK_BYTES:
            data = path_or_bytes if isinstance(path_or_bytes, bytes) else path_or_bytes.read_bytes()
            sep = "&" if "?" in location else "?"
            put_url = f"{location}{sep}{urllib.parse.urlencode({'digest': digest})}"
            status, _, resp_body = self._http_request_raw(
                "PUT",
                put_url,
                headers=self._auth_headers("pull,push", {"Content-Type": "application/octet-stream"}),
                body=data,
            )
            if status not in (200, 201):
                raise PrebuiltStoreError(
                    f"Monolithic blob upload failed for {digest}: HTTP {status} {resp_body.decode('utf-8', 'replace')}"
                )
            return

        # Stream in 32 MiB chunks using PATCH + final empty PUT.
        offset = 0
        with path_or_bytes.open("rb") as fh:
            while offset < size:
                chunk = fh.read(UPLOAD_CHUNK_BYTES)
                if not chunk:
                    break
                end = offset + len(chunk) - 1
                status, patch_headers, resp_body = self._http_request_raw(
                    "PATCH",
                    location,
                    headers=self._auth_headers(
                        "pull,push",
                        {
                            "Content-Type": "application/octet-stream",
                            "Content-Range": f"{offset}-{end}",
                        },
                    ),
                    body=chunk,
                )
                if status not in (202, 204):
                    raise PrebuiltStoreError(
                        f"Chunked blob upload PATCH failed at {offset}-{end}: HTTP {status} "
                        f"{resp_body.decode('utf-8', 'replace')}"
                    )
                if "location" in patch_headers:
                    location = urllib.parse.urljoin(self.base_url, patch_headers["location"])
                offset += len(chunk)

        sep = "&" if "?" in location else "?"
        put_url = f"{location}{sep}{urllib.parse.urlencode({'digest': digest})}"
        status, _, resp_body = self._http_request_raw(
            "PUT",
            put_url,
            headers=self._auth_headers("pull,push", {"Content-Type": "application/octet-stream"}),
            body=b"",
        )
        if status not in (200, 201):
            raise PrebuiltStoreError(
                f"Finalizing chunked blob upload failed for {digest}: HTTP {status} "
                f"{resp_body.decode('utf-8', 'replace')}"
            )

    def push(self, tag: str, config_bytes: bytes, archive_path: Path, annotations: dict[str, str]) -> str:
        cfg_digest = "sha256:" + _sha256_bytes(config_bytes)
        layer_digest = "sha256:" + _sha256_file(archive_path)
        layer_size = archive_path.stat().st_size

        self._upload_blob(cfg_digest, len(config_bytes), config_bytes)
        self._upload_blob(layer_digest, layer_size, archive_path)

        manifest = {
            "schemaVersion": 2,
            "mediaType": OCI_MANIFEST_MEDIA_TYPE,
            "config": {
                "mediaType": CONFIG_MEDIA_TYPE,
                "size": len(config_bytes),
                "digest": cfg_digest,
            },
            "layers": [
                {
                    "mediaType": LAYER_GZIP_MEDIA_TYPE,
                    "size": layer_size,
                    "digest": layer_digest,
                    "annotations": {"org.opencontainers.image.title": "payload.tar.gz"},
                }
            ],
            "annotations": annotations,
        }
        manifest_bytes = json.dumps(manifest, indent=2, sort_keys=True).encode("utf-8")
        put_url = f"{self.base_url}/v2/{self.repository}/manifests/{tag}"
        status, resp_headers, resp_body = self._http_request_raw(
            "PUT",
            put_url,
            headers=self._auth_headers("pull,push", {"Content-Type": OCI_MANIFEST_MEDIA_TYPE}),
            body=manifest_bytes,
        )
        if status not in (200, 201):
            raise PrebuiltStoreError(
                f"Failed pushing manifest {self.repository}:{tag}: HTTP {status} {resp_body.decode('utf-8', 'replace')}"
            )
        return resp_headers.get("docker-content-digest") or ("sha256:" + _sha256_bytes(manifest_bytes))


def make_backend(registry: str, repository: str, token: str | None) -> FileBackend | OciRegistryBackend:
    if registry.startswith("file://"):
        return FileBackend(Path(registry.removeprefix("file://")), repository)
    scheme = "https"
    host = registry
    if host.startswith("http://"):
        scheme = "http"
        host = host.removeprefix("http://")
    elif host.startswith("https://"):
        host = host.removeprefix("https://")
    return OciRegistryBackend(host, repository, token=token, scheme=scheme)


def _ident(name: str) -> str:
    return name.replace("-", "_")


def _resolve_params(args: argparse.Namespace) -> dict[str, Any]:
    return {
        "root": args.root,
        "android_ndk": args.android_ndk,
        "llvm_mingw_tag": args.llvm_mingw_tag,
        "macos_deployment_target": args.macos_deployment_target,
    }


def cmd_resolve(args: argparse.Namespace) -> int:
    selected = []
    if args.component:
        selected = [args.component]
    else:
        for name, spec in COMPONENTS.items():
            if args.platform == "all" or spec.platform == args.platform:
                selected.append(name)

    resolved: dict[str, dict[str, Any]] = {}
    params = _resolve_params(args)
    for name in selected:
        resolved[name] = resolve_component(name, **params)

    if args.check:
        backend = make_backend(args.registry, args.repo, args.token)

        def _check_one(name: str) -> tuple[str, str | None]:
            return name, backend.exists(resolved[name]["tag"])

        with ThreadPoolExecutor(max_workers=min(8, max(1, len(selected)))) as pool:
            futures = [pool.submit(_check_one, name) for name in selected]
            for fut in as_completed(futures):
                name, digest = fut.result()
                resolved[name]["exists"] = digest is not None
                resolved[name]["manifest_digest"] = digest or ""

    if args.github_output:
        out_path = Path(args.github_output)
        with out_path.open("a", encoding="utf-8") as fh:
            for name in selected:
                info = resolved[name]
                ident = _ident(name)
                fh.write(f"tag_{ident}={info['tag']}\n")
                if args.check:
                    fh.write(f"hit_{ident}={'true' if info['exists'] else 'false'}\n")
            compact = {
                name: {
                    "tag": info["tag"],
                    "platform": info["platform"],
                    "tier": info["tier"],
                    **({"exists": info["exists"]} if args.check else {}),
                }
                for name, info in resolved.items()
            }
            fh.write(f"prebuilt_summary={json.dumps(compact, sort_keys=True, separators=(',', ':'))}\n")

    if args.json:
        print(json.dumps(resolved, indent=2, sort_keys=True))
    else:
        for name in selected:
            info = resolved[name]
            status = ""
            if args.check:
                status = " [HIT]" if info["exists"] else " [MISS]"
            print(f"{name:24s} {info['tag']}{status}")
    return 0


def cmd_exists(args: argparse.Namespace) -> int:
    info = resolve_component(args.component, **_resolve_params(args))
    tag = args.tag or info["tag"]
    backend = make_backend(args.registry, args.repo, args.token)
    digest = backend.exists(tag)
    if digest is None:
        print(f"MISS {args.repo}:{tag}")
        return 1
    print(f"HIT {args.repo}:{tag} ({digest})")
    return 0


def cmd_push(args: argparse.Namespace) -> int:
    info = resolve_component(args.component, **_resolve_params(args))
    tag = args.tag or info["tag"]
    src = Path(args.src)
    backend = make_backend(args.registry, args.repo, args.token)

    with tempfile.TemporaryDirectory(prefix="prebuilt-push-") as tmp:
        archive_path = Path(tmp) / "payload.tar.gz"
        _pack_tar_gz(src, archive_path)
        archive_sha = _sha256_file(archive_path)
        archive_size = archive_path.stat().st_size

        config = {
            "schema_version": 1,
            "component": info["component"],
            "platform": info["platform"],
            "tier": info["tier"],
            "tag": tag,
            "input_digest": info["digest"],
            "inputs": info["inputs"],
            "archive": {
                "format": "tar.gz",
                "sha256": archive_sha,
                "size_bytes": archive_size,
            },
            "built_at": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
            "git_sha": os.environ.get("GITHUB_SHA", ""),
            "run_id": os.environ.get("GITHUB_RUN_ID", ""),
        }
        config_bytes = json.dumps(config, indent=2, sort_keys=True).encode("utf-8")
        annotations = {
            "org.opencontainers.image.source": default_source_url(),
            "org.opencontainers.image.description": COMPONENTS[args.component].description,
            "io.umeshu.component": info["component"],
            "io.umeshu.platform": info["platform"],
            "io.umeshu.tier": info["tier"],
            "io.umeshu.tag": tag,
            "io.umeshu.input_digest": info["digest"],
        }
        manifest_digest = backend.push(tag, config_bytes, archive_path, annotations)
        print(
            f"Pushed {args.registry}/{args.repo}:{tag} "
            f"({archive_size / (1024 * 1024):.2f} MiB, manifest={manifest_digest})"
        )
    return 0


def cmd_pull(args: argparse.Namespace) -> int:
    info = resolve_component(args.component, **_resolve_params(args))
    tag = args.tag or info["tag"]
    out = Path(args.out)
    backend = make_backend(args.registry, args.repo, args.token)

    manifest, config, manifest_digest = backend.get_manifest_and_config(tag)
    if config.get("component") != args.component:
        raise PrebuiltStoreError(
            f"Component mismatch for {tag}: expected {args.component!r}, got {config.get('component')!r}"
        )
    layers = manifest.get("layers") or []
    if len(layers) != 1:
        raise PrebuiltStoreError(f"Expected 1 layer in {tag}, got {len(layers)}")
    layer = layers[0]
    layer_digest = layer["digest"]
    media_type = layer["mediaType"]

    with tempfile.TemporaryDirectory(prefix="prebuilt-pull-") as tmp:
        archive_path = Path(tmp) / "payload.tar"
        backend.pull_blob(layer_digest, archive_path)
        _unpack_tar(archive_path, out, media_type)

    print(
        f"Pulled {args.registry}/{args.repo}:{tag} -> {out} "
        f"(manifest={manifest_digest}, layer={layer_digest})"
    )
    return 0


def cmd_inspect(args: argparse.Namespace) -> int:
    info = resolve_component(args.component, **_resolve_params(args))
    tag = args.tag or info["tag"]
    backend = make_backend(args.registry, args.repo, args.token)
    manifest, config, manifest_digest = backend.get_manifest_and_config(tag)
    print(
        json.dumps(
            {
                "reference": f"{args.registry}/{args.repo}:{tag}",
                "manifest_digest": manifest_digest,
                "annotations": manifest.get("annotations", {}),
                "config": config,
            },
            indent=2,
            sort_keys=True,
        )
    )
    return 0


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description="Umeshu GHCR OCI prebuilt component store")
    parser.add_argument("--root", type=Path, default=ROOT, help="Repository root directory")
    parser.add_argument(
        "--registry",
        default=os.environ.get("UMESHU_PREBUILT_REGISTRY", DEFAULT_REGISTRY),
        help="OCI registry host (or file:///path for local testing)",
    )
    parser.add_argument(
        "--repo",
        default=default_repository(),
        help="OCI repository name (<owner>/<package>)",
    )
    parser.add_argument(
        "--token",
        default=os.environ.get("UMESHU_PREBUILT_TOKEN") or os.environ.get("GH_TOKEN") or os.environ.get("GITHUB_TOKEN"),
        help="Registry authentication token (defaults to UMESHU_PREBUILT_TOKEN / GH_TOKEN / GITHUB_TOKEN)",
    )
    parser.add_argument(
        "--android-ndk",
        default=os.environ.get("ANDROID_NDK_VERSION", DEFAULT_ANDROID_NDK),
    )
    parser.add_argument(
        "--llvm-mingw-tag",
        default=os.environ.get("LLVM_MINGW_TAG", DEFAULT_LLVM_MINGW_TAG),
    )
    parser.add_argument(
        "--macos-deployment-target",
        default=os.environ.get("MACOSX_DEPLOYMENT_TARGET", DEFAULT_MACOS_DEPLOYMENT_TARGET),
    )

    sub = parser.add_subparsers(dest="command", required=True)

    p_resolve = sub.add_parser("resolve", help="Compute deterministic tags and optionally check GHCR hits")
    p_resolve.add_argument("--platform", choices=("all", "android", "macos", "shared"), default="all")
    p_resolve.add_argument("--component", choices=sorted(COMPONENTS), help="Resolve a single component")
    p_resolve.add_argument("--check", action="store_true", help="Check whether each tag already exists in registry")
    p_resolve.add_argument("--github-output", type=Path, help="Append tag_* and hit_* lines to GITHUB_OUTPUT")
    p_resolve.add_argument("--json", action="store_true", help="Emit full JSON output")
    p_resolve.set_defaults(func=cmd_resolve)

    p_exists = sub.add_parser("exists", help="Check if a prebuilt component tag exists (exit 0=hit, 1=miss)")
    p_exists.add_argument("component", choices=sorted(COMPONENTS))
    p_exists.add_argument("--tag", help="Override computed tag")
    p_exists.set_defaults(func=cmd_exists)

    p_push = sub.add_parser("push", help="Archive and push a prebuilt component directory/file to GHCR")
    p_push.add_argument("component", choices=sorted(COMPONENTS))
    p_push.add_argument("--src", type=Path, required=True, help="Directory or file to package")
    p_push.add_argument("--tag", help="Override computed tag")
    p_push.set_defaults(func=cmd_push)

    p_pull = sub.add_parser("pull", help="Pull, verify SHA-256, and extract a prebuilt component from GHCR")
    p_pull.add_argument("component", choices=sorted(COMPONENTS))
    p_pull.add_argument("--out", type=Path, required=True, help="Destination directory")
    p_pull.add_argument("--tag", help="Override computed tag")
    p_pull.set_defaults(func=cmd_pull)

    p_inspect = sub.add_parser("inspect", help="Inspect OCI provenance metadata for a prebuilt component")
    p_inspect.add_argument("component", choices=sorted(COMPONENTS))
    p_inspect.add_argument("--tag", help="Override computed tag")
    p_inspect.set_defaults(func=cmd_inspect)

    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return args.func(args)
    except PrebuiltStoreError as err:
        print(f"error: {err}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
