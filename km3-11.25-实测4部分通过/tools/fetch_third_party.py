#!/usr/bin/env python3
"""Restore fixed Skydroid snapshots; preview by default, never run upstream code.

Run with python3 -I. Indexes are immutable inputs, independent of the destination.
An exported tree without .git can prove content-index consistency, not Git HEAD.
"""

import argparse
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import posixpath
import re
import signal
import stat
import subprocess
import sys
import tempfile
from urllib.parse import unquote, urlsplit


NAMES = ("rcsdk-demo", "fpv-player-demo", "g11", "SkydroidDemo")
DEFAULT_ROOT = Path(__file__).resolve().parents[1] / "third_party" / "skydroid"
HEX40 = re.compile(r"[0-9a-f]{40}\Z")


class FetchError(Exception):
    """A refused index, destination, or upstream operation."""


def safe_path(value):
    if (not isinstance(value, str) or not value or "\\" in value
            or any(ord(c) < 32 or ord(c) == 127 for c in value)
            or value.startswith("/")
            or any(p in ("", ".", "..", ".git", "harness") for p in value.split("/"))):
        raise FetchError("unsafe relative path in index")
    return value


def checked_root(value):
    # Inspect lexical ancestors without resolving or traversing symlink roots.
    root = Path(os.path.abspath(value))
    if "harness" in root.parts:
        raise FetchError("harness paths are forbidden")
    for ancestor in reversed((root,) + tuple(root.parents)):
        if ancestor.is_symlink():
            raise FetchError("symlink in root path: " + str(ancestor))
        if ancestor.exists() and not ancestor.is_dir():
            raise FetchError("non-directory root ancestor: " + str(ancestor))
    return root


def unique_object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise FetchError("duplicate JSON key: " + key)
        result[key] = value
    return result


def safe_url(value, local_indexes):
    if not isinstance(value, str) or any(c.isspace() or ord(c) < 32 for c in value):
        raise FetchError("unsafe upstream URL")
    url = urlsplit(value)
    if url.username is not None or url.password is not None or url.query or url.fragment:
        raise FetchError("credentials, queries and fragments are forbidden in upstream URLs")
    if (url.scheme == "https" and url.hostname and re.fullmatch(r"[A-Za-z0-9.-]+", url.hostname)
            and url.port in (None, 443)):
        safe_path(unquote(url.path).lstrip("/"))
    elif local_indexes and url.scheme == "file" and not url.netloc:
        checked_root(unquote(url.path))
        if not url.path.startswith("/"):
            raise FetchError("local upstream URL must be absolute")
    else:
        raise FetchError("upstream URL must use HTTPS (file:// only with --index-root)")
    return value


def symlink_target(path, target):
    if (not isinstance(target, str) or not target or target.startswith("/")
            or "\\" in target or any(ord(c) < 32 or ord(c) == 127 for c in target)):
        raise FetchError("unsafe symlink target: " + path)
    resolved = posixpath.normpath(posixpath.join(posixpath.dirname(path), target))
    safe_path(resolved)
    return target


def load_indexes(root, local_indexes=False):
    for filename in ("sources.json", "SHA256SUMS"):
        if (root / filename).is_symlink() or not (root / filename).is_file():
            raise FetchError("index must be a regular file: " + filename)
    data = json.loads((root / "sources.json").read_text(encoding="utf-8"),
                      object_pairs_hook=unique_object)
    if not isinstance(data, dict) or type(data.get("schema")) is not int or data["schema"] != 1:
        raise FetchError("sources.json must use schema 1")
    entries = data.get("snapshots")
    if not isinstance(entries, list) or len(entries) != len(NAMES):
        raise FetchError("sources.json must describe exactly the four known snapshots")
    snapshots = {}
    for entry in entries:
        if not isinstance(entry, dict) or entry.get("name") not in NAMES:
            raise FetchError("unknown snapshot name")
        name = entry["name"]
        if name in snapshots:
            raise FetchError("duplicate snapshot: " + name)
        for field in ("commit", "git_tree"):
            if not isinstance(entry.get(field), str) or not HEX40.fullmatch(entry[field]):
                raise FetchError("invalid fixed " + field + ": " + name)
        safe_url(entry.get("url"), local_indexes)
        for field in ("regular_files", "regular_bytes", "tracked_entries"):
            if type(entry.get(field)) is not int or entry[field] < 0:
                raise FetchError("invalid " + field + ": " + name)
        if entry.get("submodules") != [] or entry.get("unresolved_lfs_pointers") != []:
            raise FetchError("submodules and unresolved LFS pointers are unsupported: " + name)
        if not isinstance(entry.get("symlinks"), list):
            raise FetchError("invalid symlink metadata: " + name)
        links = {}
        for link in entry["symlinks"]:
            if not isinstance(link, dict) or set(link) != {"path", "target"}:
                raise FetchError("invalid symlink metadata: " + name)
            path = safe_path(link["path"])
            if path in links:
                raise FetchError("duplicate symlink: " + name)
            links[path] = symlink_target(path, link["target"])
        snapshots[name] = {**entry, "links": links, "hashes": {}}
    for number, line in enumerate((root / "SHA256SUMS").read_text(encoding="utf-8").splitlines(), 1):
        match = re.fullmatch(r"([0-9a-f]{64}) [ *](.+)", line)
        if not match:
            raise FetchError("malformed SHA256SUMS line " + str(number))
        path = safe_path(match[2])
        name, separator, relative = path.partition("/")
        if name not in snapshots or not separator:
            raise FetchError("unknown SHA256SUMS snapshot")
        hashes = snapshots[name]["hashes"]
        if relative in hashes:
            raise FetchError("duplicate SHA256SUMS path: " + path)
        hashes[relative] = match[1]
    for name, entry in snapshots.items():
        hashes, links = entry["hashes"], entry["links"]
        if set(hashes) & set(links):
            raise FetchError("symlink cannot be a regular-file hash: " + name)
        if len(hashes) != entry["regular_files"] or len(hashes) + len(links) != entry["tracked_entries"]:
            raise FetchError("incomplete file coverage in indexes: " + name)
        paths = set(hashes) | set(links)
        for path in paths:
            if any(str(parent) in paths for parent in PurePosixPath(path).parents if str(parent) != "."):
                raise FetchError("file/directory conflict in index: " + name)
    return snapshots


def git_environment():
    env = {key: value for key, value in os.environ.items() if not key.startswith("GIT_")}
    env.update(GIT_OPTIONAL_LOCKS="0", GIT_TERMINAL_PROMPT="0", GIT_CONFIG_NOSYSTEM="1",
               GIT_CONFIG_GLOBAL=os.devnull, GIT_ATTR_NOSYSTEM="1", GIT_LFS_SKIP_SMUDGE="1")
    return env


def redacted_error(raw):
    message = raw.decode("utf-8", errors="replace")
    message = re.sub(r"(https?://)[^/\s@]+@", r"\1[redacted]@", message)
    for key, value in os.environ.items():
        if value and ("proxy" in key.lower() or any(word in key.lower() for word in ("password", "token", "secret"))):
            message = message.replace(value, "[redacted]")
    return " | ".join(message.strip().splitlines()[-3:])[:1200]


def git(root, *args, timeout=180):
    command = ["git", "--no-optional-locks", "-c", "core.hooksPath=" + os.devnull,
               "-c", "core.fsmonitor=false", "-c", "core.untrackedCache=false",
               "-c", "core.autocrlf=false", "-c", "protocol.allow=never",
               "-c", "protocol.https.allow=always", "-c", "protocol.file.allow=always",
               "-C", str(root), *args]
    with subprocess.Popen(command, shell=False, env=git_environment(), stdin=subprocess.DEVNULL,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE, start_new_session=True) as process:
        try:
            stdout, stderr = process.communicate(timeout=timeout)
        except BaseException as error:
            # Kill Git and its transport helpers together; a helper retaining the
            # output pipe must not turn a bounded timeout into an indefinite wait.
            try:
                os.killpg(process.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            process.communicate()
            if isinstance(error, subprocess.TimeoutExpired):
                raise FetchError("git " + args[0] + " timed out after " + str(timeout) + " seconds") from error
            raise
        if process.returncode:
            raise FetchError("git " + args[0] + " failed (exit " + str(process.returncode) + "): "
                             + redacted_error(stderr))
        return stdout


def verify_git(root, entry, timeout):
    if (root / ".git").is_symlink() or not (root / ".git").is_dir():
        raise FetchError(".git must be a private directory: " + entry["name"])
    # A nested Git repository must never be mistaken for a clean parent checkout.
    if git(root, "rev-parse", "--show-toplevel", timeout=timeout).decode().strip() != str(root):
        raise FetchError("unexpected Git worktree root: " + entry["name"])
    if git(root, "rev-parse", "HEAD", timeout=timeout).decode().strip() != entry["commit"]:
        raise FetchError("HEAD differs from fixed commit: " + entry["name"])
    if git(root, "rev-parse", "HEAD^{tree}", timeout=timeout).decode().strip() != entry["git_tree"]:
        raise FetchError("HEAD tree differs from fixed tree: " + entry["name"])
    if git(root, "status", "--porcelain=v1", "-z", "--untracked-files=all", "--ignored=matching",
           "--ignore-submodules=none", timeout=timeout):
        raise FetchError("Git index/worktree is modified or has untracked/ignored content: " + entry["name"])


def noatime_open(path, flags):
    # Avoid changing the original exported snapshots' access times where supported.
    extra = getattr(os, "O_NOATIME", 0)
    try:
        return os.open(path, flags | extra)
    except PermissionError:
        return os.open(path, flags)


def inventory(root):
    result = {}
    directories = set()

    def walk(directory, prefix):
        fd = noatime_open(directory, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
        try:
            with os.scandir(fd) as children:
                for child in children:
                    if not prefix and child.name == ".git":
                        continue
                    path = prefix + child.name
                    safe_path(path)
                    mode = child.stat(follow_symlinks=False).st_mode
                    if stat.S_ISDIR(mode):
                        directories.add(path)
                        walk(directory / child.name, path + "/")
                    elif stat.S_ISREG(mode) or stat.S_ISLNK(mode):
                        result[path] = mode
                    else:
                        raise FetchError("special file in snapshot: " + path)
        finally:
            os.close(fd)
    walk(root, "")
    return result, directories


def verify_content(root, entry):
    actual, directories = inventory(root)
    expected = set(entry["hashes"]) | set(entry["links"])
    if set(actual) != expected:
        missing, extra = expected - set(actual), set(actual) - expected
        raise FetchError("file coverage differs: " + entry["name"] + " (missing=" + str(len(missing))
                         + ", extra=" + str(len(extra)) + ")")
    expected_directories = {str(p) for path in expected for p in PurePosixPath(path).parents if str(p) != "."}
    if directories != expected_directories:
        raise FetchError("extra/empty directories in snapshot: " + entry["name"])
    total_bytes = 0
    objects = {}
    for path, digest in entry["hashes"].items():
        if not stat.S_ISREG(actual[path]):
            raise FetchError("expected regular file: " + path)
        fd = noatime_open(root / path, os.O_RDONLY | os.O_NOFOLLOW)
        with os.fdopen(fd, "rb") as stream:
            metadata = os.fstat(stream.fileno())
            hashed = hashlib.sha256()
            blob = hashlib.sha1(usedforsecurity=False)
            blob.update(b"blob " + str(metadata.st_size).encode("ascii") + b"\0")
            while True:
                block = stream.read(1024 * 1024)
                if not block:
                    break
                total_bytes += len(block)
                hashed.update(block)
                blob.update(block)
        if hashed.hexdigest() != digest:
            raise FetchError("SHA256 mismatch: " + entry["name"] + "/" + path)
        objects[path] = ("100755" if metadata.st_mode & stat.S_IXUSR else "100644", blob.digest())
    for path, target in entry["links"].items():
        if not stat.S_ISLNK(actual[path]) or os.readlink(root / path) != target:
            raise FetchError("symlink mismatch: " + entry["name"] + "/" + path)
        # Check chains too, without following them for hashing or traversal.
        try:
            (root / path).resolve().relative_to(root)
        except (ValueError, RuntimeError) as error:
            raise FetchError("symlink escapes snapshot or loops: " + path) from error
        link_bytes = os.fsencode(target)
        objects[path] = ("120000", hashlib.sha1(b"blob " + str(len(link_bytes)).encode("ascii")
                                               + b"\0" + link_bytes, usedforsecurity=False).digest())
    if total_bytes != entry["regular_bytes"]:
        raise FetchError("regular byte count differs: " + entry["name"])
    if reconstructed_tree(objects) != entry["git_tree"]:
        raise FetchError("content/modes differ from fixed git_tree: " + entry["name"])


def reconstructed_tree(objects):
    """Compute Git tree identity in memory, including executable bits and links.

    This gives exported trees a fixed-tree proof without creating .git or claiming
    that a commit object/HEAD exists. SHA256 remains the independent content check.
    """
    tree = {}
    for path, value in objects.items():
        parent = tree
        components = path.split("/")
        for component in components[:-1]:
            parent = parent.setdefault(component, {})
        parent[components[-1]] = value

    def digest(node):
        records = []
        for name, value in node.items():
            raw_name = os.fsencode(name)
            if isinstance(value, dict):
                mode, oid = "40000", digest(value)
                sort_key = raw_name + b"/"
            else:
                mode, oid = value
                sort_key = raw_name + b"\0"
            records.append((sort_key, mode.encode("ascii") + b" " + raw_name + b"\0" + oid))
        content = b"".join(record for _, record in sorted(records))
        return hashlib.sha1(b"tree " + str(len(content)).encode("ascii") + b"\0" + content,
                            usedforsecurity=False).digest()
    return digest(tree).hex()


def verify_tree_before_checkout(root, entry, timeout):
    if git(root, "rev-parse", "FETCH_HEAD", timeout=timeout).decode().strip() != entry["commit"]:
        raise FetchError("fetched commit differs from fixed commit: " + entry["name"])
    if git(root, "rev-parse", "FETCH_HEAD^{tree}", timeout=timeout).decode().strip() != entry["git_tree"]:
        raise FetchError("fetched tree differs from fixed tree: " + entry["name"])
    paths = set()
    for record in git(root, "ls-tree", "-r", "-z", "FETCH_HEAD", timeout=timeout).split(b"\0"):
        if not record:
            continue
        metadata, raw_path = record.split(b"\t", 1)
        mode, kind, oid = metadata.decode("ascii").split()
        path = safe_path(raw_path.decode("utf-8"))
        if path in paths or kind != "blob":
            raise FetchError("unsupported upstream tree entry: " + path)
        paths.add(path)
        if path in entry["links"]:
            target = git(root, "cat-file", "blob", oid, timeout=timeout).decode("utf-8")
            if mode != "120000" or target != entry["links"][path]:
                raise FetchError("upstream symlink differs from index: " + path)
        elif path not in entry["hashes"] or mode not in ("100644", "100755"):
            raise FetchError("unexpected upstream file or mode: " + path)
    if paths != set(entry["hashes"]) | set(entry["links"]):
        raise FetchError("upstream tree coverage differs from index: " + entry["name"])


def fetch_one(destination, entry, timeout):
    target = destination / entry["name"]
    destination.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".fetch-third-party-", dir=destination) as staging:
        checkout = Path(staging) / "checkout"
        checkout.mkdir()
        git(checkout, "init", "--quiet", "--template=", timeout=timeout)
        git(checkout, "fetch", "--quiet", "--no-tags", "--depth=1", "--", entry["url"], entry["commit"], timeout=timeout)
        verify_tree_before_checkout(checkout, entry, timeout)
        git(checkout, "-c", "core.symlinks=true", "checkout", "--quiet", "--detach", entry["commit"], "--", timeout=timeout)
        verify_git(checkout, entry, timeout)
        verify_content(checkout, entry)
        # Reserve exclusively: never rename over a pre-existing destination.
        try:
            target.mkdir()
        except FileExistsError as error:
            raise FetchError("destination appeared during fetch; refusing overwrite: " + str(target)) from error
        reservation = target.stat()
        try:
            os.rename(checkout, target)
        except BaseException:
            # Remove only our own still-empty reservation, never another tree.
            if target.is_dir() and target.stat().st_ino == reservation.st_ino:
                target.rmdir()
            raise
    print("FETCHED " + entry["name"] + " HEAD=" + entry["commit"] + " tree=" + entry["git_tree"]
          + " SHA256/files/symlinks=verified")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--apply", action="store_true", help="fetch and publish missing snapshots")
    mode.add_argument("--dry-run", action="store_true", help="explicit read-only preview (the default)")
    parser.add_argument("--snapshot", action="append", choices=NAMES, help="select a snapshot; repeat to select several")
    parser.add_argument("--index-root", type=Path, default=DEFAULT_ROOT, help="directory containing the two immutable indexes")
    parser.add_argument("--destination-root", type=Path, default=DEFAULT_ROOT, help="snapshot parent; may be outside the repository")
    parser.add_argument("--timeout", type=int, default=180, help="per-git-command timeout in seconds (1..900)")
    args = parser.parse_args(argv)
    if not 1 <= args.timeout <= 900:
        parser.error("--timeout must be between 1 and 900")
    try:
        index_root = checked_root(args.index_root)
        destination = checked_root(args.destination_root)
        entries = load_indexes(index_root, local_indexes=index_root != DEFAULT_ROOT)
        selected = list(dict.fromkeys(args.snapshot or NAMES))
        missing = []
        # Check every selected existing tree before any apply/network operation.
        for name in selected:
            entry = entries[name]
            target = destination / name
            if os.path.lexists(target):
                if target.is_symlink() or not target.is_dir():
                    raise FetchError("destination must be a real directory: " + str(target))
                has_git = os.path.lexists(target / ".git")
                if has_git:
                    verify_git(target, entry, args.timeout)
                verify_content(target, entry)
                print("SKIP " + name + " " + ("HEAD/tree/content verified" if has_git
                      else "content-index-consistent (exported tree; no Git HEAD claim)") + " pin=" + entry["commit"])
            else:
                missing.append(entry)
                print(("PLAN" if not args.apply else "PENDING") + " " + name + " pin=" + entry["commit"]
                      + " destination=" + str(target))
        if not args.apply:
            print("PREVIEW: no network or writes; use --apply to fetch missing snapshots")
            return 0
        failures = 0
        for entry in missing:
            try:
                fetch_one(destination, entry, args.timeout)
            except (FetchError, OSError, ValueError) as error:
                failures += 1
                print("ERROR " + entry["name"] + ": " + str(error), file=sys.stderr)
        return 1 if failures else 0
    except (FetchError, OSError, ValueError, TypeError) as error:
        print("REFUSED: " + str(error), file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
