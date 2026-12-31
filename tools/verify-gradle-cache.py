"""Audits the Gradle cache that the Android build fills (ROADMAP 14.0, docs/DEPENDENCIES.md).

Qt for Android's Java parts and androiddeployqt's APK build resolve Maven artifacts (the Android
Gradle Plugin and its dependency tree) into GRADLE_USER_HOME. Gradle does not check repository
checksums by default, so this script does, for every cached file:

  1. the file's SHA-1 equals the SHA-1 directory Gradle stored it under (cache integrity), and
  2. that SHA-1 equals the .sha1 the repository publishes next to the artifact, fetched over
     HTTPS from the only repositories the builds allow: Google Maven, Maven Central and the
     Gradle plugin portal.

Responses are data: a checksum must be exactly 40 hex digits, anything else counts as a failure.
Standard library only. Run:  python -I tools/verify-gradle-cache.py [--gradle-home C:/dev/gradle]
                                     [--manifest out.txt]   (writes "sha256  group:module:version/file")
Exit code: 0 all verified, 1 a mismatch or an artifact no repository vouches for, 2 usage error.
"""

import argparse
import concurrent.futures
import hashlib
import json
import os
import re
import sys
import urllib.error
import urllib.request

REPOSITORIES = (
    "https://dl.google.com/dl/android/maven2",
    "https://repo.maven.apache.org/maven2",
    "https://plugins.gradle.org/m2",
)
HEX40 = re.compile(r"^[0-9a-f]{40}$")


def file_digest(path, algorithm):
    """Returns the hex digest of a file."""
    digest = hashlib.new(algorithm)
    with open(path, "rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def published_sha1(group, module, version, name):
    """Returns (repository, sha1) from the first repository that publishes a .sha1, else (None, None)."""
    relative = "/".join(group.split(".") + [module, version, name]) + ".sha1"
    for repository in REPOSITORIES:
        try:
            with urllib.request.urlopen(f"{repository}/{relative}", timeout=30) as response:
                text = response.read(200).decode("ascii", "replace").strip().split()[0].lower() if response.status == 200 else ""
        except (urllib.error.URLError, TimeoutError, IndexError):
            continue
        if HEX40.match(text):
            return repository, text
    return None, None


SAFE_FILE_NAME = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._+-]*$")


def published_file_name(path, name):
    """Returns the repository file name of a cached artifact whose cache name differs, else None.

    Gradle caches a file under the name its Gradle Module Metadata gives it, which can differ from
    the published file (androidx.lifecycle:lifecycle-runtime-android:2.8.0 publishes
    lifecycle-runtime-android-2.8.0.aar as "lifecycle-runtime-release.aar"). The .module cached for
    the same version maps one to the other. Its contents are data: only a plain file name is
    accepted as the "url".
    """
    version_dir = os.path.dirname(os.path.dirname(path))
    for stored_sha1 in os.listdir(version_dir):
        for candidate in os.listdir(os.path.join(version_dir, stored_sha1)):
            if not candidate.endswith(".module"):
                continue
            try:
                with open(os.path.join(version_dir, stored_sha1, candidate), encoding="utf-8") as handle:
                    metadata = json.load(handle)
                for variant in metadata.get("variants", []):
                    for item in variant.get("files", []):
                        url = item.get("url")
                        if item.get("name") == name and isinstance(url, str) and SAFE_FILE_NAME.match(url) and url != name:
                            return url
            except (OSError, ValueError, AttributeError, TypeError):
                continue
    return None


def check(entry):
    """Verifies one cached file; returns (entry, status, detail)."""
    group, module, version, stored_sha1, name, path = entry
    actual = file_digest(path, "sha1").rjust(40, "0")
    if actual.lstrip("0") != stored_sha1.lstrip("0"):
        return entry, "CORRUPT", f"cache dir says {stored_sha1}, file is {actual}"
    repository, expected = published_sha1(group, module, version, name)
    if expected is None:
        published = published_file_name(path, name)
        if published:
            repository, expected = published_sha1(group, module, version, published)
    if expected is None:
        return entry, "UNVOUCHED", "no repository publishes a .sha1"
    if expected != actual:
        return entry, "MISMATCH", f"{repository} says {expected}, file is {actual}"
    return entry, "OK", repository


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--gradle-home", default=os.environ.get("GRADLE_USER_HOME", "C:/dev/gradle"))
    parser.add_argument("--manifest")
    args = parser.parse_args()
    root = os.path.join(args.gradle_home, "caches", "modules-2", "files-2.1")
    if not os.path.isdir(root):
        print(f"no Gradle module cache at {root}")
        return 2
    entries = []
    for group in sorted(os.listdir(root)):
        for module in sorted(os.listdir(os.path.join(root, group))):
            for version in sorted(os.listdir(os.path.join(root, group, module))):
                version_dir = os.path.join(root, group, module, version)
                for stored_sha1 in sorted(os.listdir(version_dir)):
                    for name in sorted(os.listdir(os.path.join(version_dir, stored_sha1))):
                        entries.append((group, module, version, stored_sha1, name, os.path.join(version_dir, stored_sha1, name)))
    counts = {}
    failures = []
    by_repository = {}
    with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
        for entry, status, detail in pool.map(check, entries):
            counts[status] = counts.get(status, 0) + 1
            if status == "OK":
                by_repository[detail] = by_repository.get(detail, 0) + 1
            else:
                failures.append(f"{status:9} {entry[0]}:{entry[1]}:{entry[2]}/{entry[4]}  {detail}")
    modules = {(e[0], e[1], e[2]) for e in entries}
    print(f"{len(entries)} files in {len(modules)} module versions: " + ", ".join(f"{k} {v}" for k, v in sorted(counts.items())))
    for repository, count in sorted(by_repository.items()):
        print(f"  {count:4} verified against {repository}")
    for line in failures:
        print("  " + line)
    if args.manifest:
        with open(args.manifest, "w", encoding="utf-8", newline="\n") as out:
            for group, module, version, _, name, path in entries:
                out.write(f"{file_digest(path, 'sha256')}  {group}:{module}:{version}/{name}\n")
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())
