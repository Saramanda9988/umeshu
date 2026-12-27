"""Inspect pinned upstream checkouts and prepare clean or patched sources."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
import tomllib
from urllib.error import HTTPError, URLError
from urllib.request import urlopen

ROOT = Path(__file__).resolve().parents[1]
UPSTREAM = ROOT / "upstream"
FALLBACK_MIRRORS = {}


def load_versions():
    with (UPSTREAM / "versions.toml").open("rb") as manifest:
        return tomllib.load(manifest)


def git(repo, *args, check=True, timeout=None):
    # A status query must not rewrite the upstream index to refresh its timestamps.
    try:
        result = subprocess.run(["git", "--no-optional-locks", "-C", repo, *args],
                                capture_output=True, text=True, errors="replace",
                                timeout=timeout)
    except subprocess.TimeoutExpired as exc:
        raise RuntimeError(f"{repo.name}: git {args[0]} timed out after {timeout}s") from exc
    if check and result.returncode:
        raise RuntimeError(f"{repo.name}: git {args[0]}: {result.stderr.strip()}")
    return result


def patches(name):
    return sorted((UPSTREAM / name / "patches").glob("*.patch"))


def submodule_pin(rel_path):
    result = git(ROOT, "ls-files", "--stage", "--", rel_path, check=False)
    if result.returncode != 0:
        return None
    for line in result.stdout.splitlines():
        parts = line.split()
        if len(parts) >= 2 and parts[0] == "160000":
            return parts[1]
    return None


def pinned_files(component):
    yield component["url"], component["sha256"]
    if "notice_url" in component:
        yield component["notice_url"], component["notice_sha256"]


def files_match(directory, component):
    for url, digest in pinned_files(component):
        path = directory / url.rsplit("/", 1)[1]
        if path.is_symlink() or not path.is_file():
            return False
        with path.open("rb") as stream:
            if hashlib.file_digest(stream, "sha256").hexdigest() != digest:
                return False
    return True


def download_with_retry(url, output_path, attempts=5):
    last_error = None
    for attempt in range(1, attempts + 1):
        try:
            with urlopen(url, timeout=90) as response, output_path.open("wb") as output:
                shutil.copyfileobj(response, output)
            return
        except (HTTPError, URLError, OSError) as exc:
            last_error = exc
            if isinstance(exc, HTTPError) and 400 <= exc.code < 500 and exc.code != 429:
                raise
            if attempt < attempts:
                delay = min(30, 2 ** attempt)
                print(
                    f"fetch {url} failed (attempt {attempt}/{attempts}: {exc}); retrying in {delay}s",
                    file=sys.stderr,
                )
                time.sleep(delay)
    raise last_error


def fetch_files(name, component):
    destination = UPSTREAM / "src" / name
    if destination.is_symlink() or destination.exists():
        if destination.is_symlink() or not files_match(destination, component):
            raise RuntimeError(f"{name}: existing files differ from pin in {destination}")
    else:
        destination.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix=".fetch-", dir=destination.parent) as scratch:
            staged = Path(scratch) / name
            staged.mkdir()
            for url, _ in pinned_files(component):
                download_with_retry(url, staged / url.rsplit("/", 1)[1])
            if not files_match(staged, component):
                raise RuntimeError(f"{name}: SHA-256 mismatch")
            try:
                staged.rename(destination)
            except OSError:
                if destination.is_symlink() or not files_match(destination, component):
                    raise
    print(f"{name}: {destination} @ {component['sha256']}")


def inspect(name, component):
    if "submodule" in component:
        rel = component["submodule"]
        repo = ROOT / rel
        rev = submodule_pin(rel)
        row = dict(name=name, version=component.get("version"), rev=rev, state="missing",
                   head=None, matches_pin=None, dirty=None, patches=0)
        if not (repo / ".git").exists():
            return row
        try:
            top = Path(git(repo, "rev-parse", "--show-toplevel").stdout.strip())
            if top.resolve() != repo.resolve():
                raise RuntimeError(f"unexpected submodule root {top}")
            head = git(repo, "rev-parse", "--verify", "HEAD^{commit}").stdout.strip()
            status = git(repo, "status", "--porcelain=v1", "--untracked-files=normal",
                         "--ignore-submodules=none").stdout
            row.update(state="submodule", head=head, matches_pin=(rev is not None and head == rev),
                       dirty=bool(status))
        except RuntimeError as exc:
            row.update(state="invalid", error=str(exc))
        return row
    repo = UPSTREAM / "src" / name
    rev = component.get("rev")
    row = dict(name=name, version=component.get("version"), rev=rev, state="missing",
               head=None, matches_pin=None, dirty=None, patches=len(patches(name)))
    if not repo.exists() and not repo.is_symlink():
        return row
    if "sha256" in component:
        matches = not repo.is_symlink() and files_match(repo, component)
        row.update(state="files", matches_pin=matches, dirty=not matches)
        return row
    # Without this guard git would silently inspect the enclosing Umeshu checkout.
    if repo.is_symlink() or not (repo / ".git").exists():
        row.update(state="invalid", error="expected a Git checkout at this path")
        return row
    try:
        top = Path(git(repo, "rev-parse", "--show-toplevel").stdout.strip())
        if top.resolve() != repo.resolve():
            raise RuntimeError(f"unexpected checkout root {top}")
        head = git(repo, "rev-parse", "--verify", "HEAD^{commit}").stdout.strip()
        status = git(repo, "status", "--porcelain=v1", "--untracked-files=normal",
                     "--ignore-submodules=none").stdout
        row.update(state="checkout", head=head, matches_pin=head == rev, dirty=bool(status))
    except RuntimeError as exc:
        row.update(state="invalid", error=str(exc))
    return row


def table(rows):
    def cell(value):
        if value is None or value == "":
            return "-"
        return ("yes" if value else "no") if isinstance(value, bool) else str(value)

    keys = ("name", "version", "rev", "state", "matches_pin", "dirty", "patches")
    lines = [keys] + [[cell(row[key]) for key in keys] for row in rows]
    widths = [max(map(len, column)) for column in zip(*lines)]
    for line in lines:
        print("  ".join(value.ljust(width) for value, width in zip(line, widths)).rstrip())
    for row in rows:
        if "error" in row:
            print(f"{row['name']}: {row['error']}")


def fallback_remotes(remote):
    return FALLBACK_MIRRORS.get(str(remote), ())


def fetch_commit(repo, remote, rev, fallbacks=()):
    remote_str = str(remote)
    candidates = [remote_str, *fallbacks]
    last_error = None
    for index, candidate in enumerate(candidates):
        is_http = candidate.startswith(("http://", "https://"))
        has_more = index + 1 < len(candidates)
        cmd = []
        if is_http:
            # Fail fast on stalled HTTP endpoints (e.g. freedesktop GitLab outages)
            # so CI can immediately fall back to a mirror instead of hanging.
            low_speed_time = "25" if has_more else "60"
            cmd.extend(["-c", "http.lowSpeedLimit=1000", "-c", f"http.lowSpeedTime={low_speed_time}"])
        cmd.extend(["fetch", "--no-tags", "--depth=1", candidate, rev])
        timeout = 90 if (is_http and has_more) else None
        try:
            git(repo, *cmd, timeout=timeout)
            return
        except RuntimeError as exc:
            last_error = exc
            if has_more:
                print(
                    f"{repo.name}: fetch from {candidate} failed ({exc}); "
                    f"falling back to {candidates[index + 1]}",
                    file=sys.stderr,
                )
    raise last_error


def checkout(repo, remote, rev, fallbacks=()):
    if git(repo, "cat-file", "-e", rev + "^{commit}", check=False).returncode:
        fetch_commit(repo, remote, rev, fallbacks=fallbacks)
    git(repo, "checkout", "--no-overwrite-ignore", "--detach", rev)
    if git(repo, "rev-parse", "HEAD").stdout.strip() != rev:
        raise RuntimeError(f"{repo.name}: checkout did not resolve to pinned commit {rev}")


def prepare_tree(destination, remote, rev, series=()):
    # Publish only a complete checkout. A broken patch never leaves half a series behind.
    destination.parent.mkdir(parents=True, exist_ok=True)
    if destination.is_symlink():
        raise RuntimeError(f"refusing to publish a checkout through {destination}")
    with tempfile.TemporaryDirectory(prefix=".fetch-", dir=destination.parent) as scratch:
        repo = Path(scratch) / destination.name
        repo.mkdir()
        git(repo, "init", "--quiet")
        git(repo, "remote", "add", "origin", str(remote))
        checkout(repo, str(remote), rev, fallbacks=fallback_remotes(remote))
        for patch in series:
            git(repo, "apply", "--index", "--check", patch)
            git(repo, "apply", "--index", patch)
        if destination.exists():
            # A retry may reuse exactly the published patch series, including its index.
            if (series and (destination / ".git").is_dir()
                    and git(destination, "rev-parse", "HEAD").stdout.strip() == rev
                    and git(destination, "write-tree").stdout == git(repo, "write-tree").stdout
                    and git(destination, "diff", "--quiet", check=False).returncode == 0
                    and not git(destination, "ls-files", "--others", "--exclude-standard").stdout):
                return
            raise RuntimeError(f"existing checkout differs; move {destination} aside before rebuilding")
        repo.rename(destination)


def fetch(name, component, apply_patches):
    if "submodule" in component:
        rel = component["submodule"]
        repo = ROOT / rel
        row = inspect(name, component)
        if row["state"] == "invalid" or (row["state"] == "submodule" and row["dirty"]):
            raise RuntimeError(f"{name}: refusing to change dirty or invalid submodule {repo}")
        if row["state"] != "submodule" or not row["matches_pin"]:
            shallow = git(ROOT, "submodule", "update", "--init", "--depth", "1", "--", rel, check=False)
            if shallow.returncode != 0:
                git(ROOT, "submodule", "update", "--init", "--", rel)
        row = inspect(name, component)
        if row["state"] != "submodule" or not row["matches_pin"] or row["dirty"]:
            raise RuntimeError(f"{name}: expected a clean submodule checkout at {row['rev']}")
        print(f"{name}: {repo} @ {row['head']} (submodule)")
        return
    if "sha256" in component:
        return fetch_files(name, component)
    rev = component.get("rev")
    if not rev or len(rev) != 40 or any(c not in "0123456789abcdef" for c in rev):
        raise RuntimeError(f"{name}: expected a pinned full commit ID")
    repo = UPSTREAM / "src" / name
    row = inspect(name, component)
    if row["state"] == "missing":
        prepare_tree(repo, component["url"], rev)
    elif row["state"] != "checkout" or row["dirty"]:
        raise RuntimeError(f"{name}: refusing to change dirty or invalid checkout {repo}")
    elif not row["matches_pin"]:
        checkout(repo, component["url"], rev, fallbacks=fallback_remotes(component["url"]))
    row = inspect(name, component)
    if not row["matches_pin"] or row["dirty"]:
        raise RuntimeError(f"{name}: expected a clean checkout of {rev}")
    print(f"{name}: {repo} @ {rev}")
    series = patches(name) if apply_patches else []
    if series:
        destination = ROOT / "target" / "upstream-patched" / name
        prepare_tree(destination, repo, rev, series)
        print(f"{name}: applied {len(series)} patch(es) in {destination}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    status = commands.add_parser("status", help="list components, pins and checkout state")
    status.add_argument("--json", action="store_true")
    commands.add_parser("verify-pins", help="check existing checkouts; absent checkouts are optional")
    get = commands.add_parser("fetch", help="fetch pinned components (never reset local edits)")
    get.add_argument("--component", metavar="NAME", help="fetch only this component")
    get.add_argument("--apply-patches", action="store_true",
                     help="apply sorted patches in target/upstream-patched/NAME, not upstream/src")
    args = parser.parse_args()
    try:
        versions = load_versions()
        if args.command == "fetch":
            if args.component and args.component not in versions:
                parser.error(f"unknown component: {args.component}")
            for name in [args.component] if args.component else versions:
                if not args.component and not (
                    versions[name].get("rev") or versions[name].get("sha256") or versions[name].get("submodule")
                ):
                    print(f"{name}: skipped (not pinned)")
                    continue
                fetch(name, versions[name], args.apply_patches)
            return 0
        rows = [inspect(name, item) for name, item in versions.items()]
        if args.command == "status" and args.json:
            print(json.dumps(rows, indent=2))
        else:
            table(rows)
        if args.command == "verify-pins":
            return int(any(row["state"] != "missing" and (not row["matches_pin"] or row["dirty"])
                           for row in rows))
        return 0
    except (OSError, RuntimeError, tomllib.TOMLDecodeError) as exc:
        parser.exit(1, f"{parser.prog}: {exc}\n")


if __name__ == "__main__":
    raise SystemExit(main())
