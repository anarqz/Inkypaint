#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the inkypaint contributors

"""Publish the verified release workspace to Forgejo."""

import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import time
import urllib.error
import urllib.parse
import urllib.request


def digest(stream):
    # by hand, not hashlib.file_digest: the Linux package builds in Ubuntu 22.04, whose Python is 3.10
    sha = hashlib.sha256()
    for chunk in iter(lambda: stream.read(1 << 20), b""):
        sha.update(chunk)
    return sha.hexdigest()


# Cloudflare, in front of FORGEJO_URL, answers Python's own User-Agent (Python-urllib) with 403, error 1010
USER_AGENT = "inkypaint-release"


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, request, fp, code, msg, headers, newurl):
        return None


class Forgejo:
    def __init__(self, origin, owner, repo, token):
        parts = urllib.parse.urlsplit(origin)
        if (parts.scheme != "https" or not parts.hostname or parts.username
                or parts.password or parts.path not in ("", "/") or parts.query or parts.fragment):
            raise ValueError("FORGEJO_URL must be an HTTPS origin")
        if not all(re.fullmatch(r"[A-Za-z0-9_.-]+", item) for item in (owner, repo)):
            raise ValueError("invalid Forgejo repository")
        if not re.fullmatch(r"[A-Za-z0-9_-]+", token):
            raise ValueError("invalid Forgejo credential")
        self.origin = origin.rstrip("/")
        self.web = f"{self.origin}/{owner}/{repo}"
        self.endpoint = f"{self.origin}/api/v1/repos/{owner}/{repo}"
        # Uploads may go to another name of the same server: a proxy in front of FORGEJO_URL can limit the size of a
        # request (Cloudflare's is 100 MB), and the packages are larger. The download links stay on FORGEJO_URL.
        uploads = os.environ.get("FORGEJO_UPLOAD_URL", "").rstrip("/")
        if uploads:
            parts = urllib.parse.urlsplit(uploads)
            if (parts.scheme != "https" or not parts.hostname or parts.username or parts.password
                    or parts.path or parts.query or parts.fragment):
                raise ValueError("FORGEJO_UPLOAD_URL must be an HTTPS origin")
        self.upload_endpoint = f"{uploads or self.origin}/api/v1/repos/{owner}/{repo}"
        self.token = token
        self.client = urllib.request.build_opener(NoRedirect())

    def api(self, path, method="GET", payload=None, missing=False):
        request = urllib.request.Request(
            self.endpoint + path, method=method,
            data=json.dumps(payload).encode() if payload is not None else None,
            headers={"Authorization": f"token {self.token}", "Content-Type": "application/json",
                     "User-Agent": USER_AGENT},
        )
        try:
            with self.client.open(request, timeout=45) as response:
                data = response.read()
                return json.loads(data) if data else None
        except urllib.error.HTTPError as error:
            if missing and error.code == 404:
                return None
            raise ValueError(f"Forgejo {method} {path} returned HTTP {error.code}") from None

    def upload(self, release, file):
        query = urllib.parse.urlencode({"name": file.name})
        url = f"{self.upload_endpoint}{release}/assets?{query}"
        output = subprocess.check_output(
            ["curl", "--fail", "--silent", "--show-error", "--max-time", "600",
             "--config", "-", "--form", f"attachment=@{file}", url],
            input=f'header = "Authorization: token {self.token}"\n', text=True,
        )
        asset = json.loads(output)
        if asset["name"] != file.name or asset["size"] != file.stat().st_size:
            raise ValueError(f"Forgejo returned unexpected metadata for {file.name}")

    def asset_digest(self, asset):
        url = asset["browser_download_url"]
        if not url.startswith(self.origin + "/"):
            raise ValueError("unexpected Forgejo attachment origin")
        try:
            # These are public releases. Do not send credentials to asset download URLs.
            with urllib.request.urlopen(urllib.request.Request(url, headers={"User-Agent": USER_AGENT}),
                                        timeout=120) as response:
                return digest(response)
        except urllib.error.HTTPError as error:
            if error.code in (401, 403, 404):
                return None
            raise ValueError(f"attachment download returned HTTP {error.code}") from None


def ensure_tag(forge, tag, commit, must_exist):
    tag_path = "/tags/" + urllib.parse.quote(tag, safe="")
    for attempt in range(13):
        existing = forge.api(tag_path, missing=True)
        if existing:
            if existing["commit"]["sha"] != commit:
                raise ValueError(f"Forgejo tag {tag} points to a different commit")
            return
        if not must_exist and forge.api("/git/commits/" + commit, missing=True):
            forge.api("/tags", "POST", {"tag_name": tag, "target": commit})
            must_exist = True
            continue
        if attempt < 12:
            time.sleep(5)
    raise ValueError(f"Forgejo did not expose {tag} at the built commit within 60 seconds")


def assets_by_name(release):
    result = {asset["name"]: asset for asset in release["assets"]}
    if len(result) != len(release["assets"]):
        raise ValueError("Forgejo release has duplicate attachment names")
    return result


def release_notes(tag, commit, web):
    """The release text and the full changes file. The text has one line for each commit of this repository since
    the last release (the first parent only, so a merge of upstream is one line). The file has every commit with its
    whole message, the commits of upstream too."""
    notes = Path(".github/release-notes.md").read_text().replace("@VERSION@", tag).rstrip()
    tags = subprocess.check_output(
        ["git", "tag", "--list", "v*", "--sort=-version:refname"], text=True,
    ).splitlines()
    previous = next((name for name in tags if name != tag and "-" not in name), None)
    revision = [f"{previous}..{commit}"] if previous else ["-n", "40", commit]
    log = subprocess.check_output(
        ["git", "log", "--reverse", "--no-merges",
         "--format=- **%s** (%h)%n%n%w(0,2,2)%b%n", *revision], text=True,
    )
    changes = "\n".join(line for line in log.splitlines()
                        if not re.match(r"^ *(Co-Authored-By|Claude-Session):", line, re.I))
    heading = f"Every commit since {previous}:\n\n" if previous else ""
    full = f"{notes}\n\n## What changed\n\n{heading}{changes}\n"
    lines = subprocess.check_output(
        ["git", "log", "--reverse", "--first-parent", f"--format=- %s ([%h]({web}/commit/%H))", *revision],
        text=True,
    ).rstrip()
    where = f"[{previous}...{tag}]({web}/compare/{previous}...{tag})" if previous else f"[the commits]({web}/commits/tag/{tag})"
    short = (f"{notes}\n\n## What changed\n\n{lines}\n\nThe full message of every commit, upstream's included, is in "
             f"**CHANGES-{tag}.md** below, and on Forgejo: {where}.\n")
    return short, full


def publish(forge, tag, commit, workspace, must_exist=False):
    # INKY_PACKAGES names the platforms this run built (all three when it is unset), as a CI with fewer machines
    # publishes fewer packages
    packages = {
        "linux": [f"inkypaint-{tag}-linux-x86_64.tar.gz"],
        "windows": [f"inkypaint-{tag}-windows-x86_64.zip", f"inkypaint-{tag}-windows-x86_64-setup.exe"],
        "macos": [f"inkypaint-{tag}-macos-arm64.zip"],
    }
    wanted = os.environ.get("INKY_PACKAGES", "linux,windows,macos").split(",")
    if not wanted or any(name not in packages for name in wanted):
        raise ValueError("INKY_PACKAGES must name linux, windows or macos")
    files = [workspace / name / file for name in wanted for file in packages[name]]
    short, full = release_notes(tag, commit, forge.web)
    changes = workspace / f"CHANGES-{tag}.md"
    changes.write_text(full)
    files.append(changes)
    hashes = {}
    for file in files:
        if not file.is_file() or file.stat().st_size == 0:
            raise ValueError(f"missing package: {file.name}")
        with file.open("rb") as stream:
            hashes[file.name] = digest(stream)

    ensure_tag(forge, tag, commit, must_exist)
    path = "/releases/tags/" + urllib.parse.quote(tag, safe="")
    release = forge.api(path, missing=True)
    if release is None:
        release = forge.api("/releases", "POST", {
            "tag_name": tag, "target_commitish": commit, "name": f"inkypaint {tag}",
            "body": short, "draft": True, "prerelease": "-" in tag,
        })
    release_id = release["id"]
    if type(release_id) is not int or release_id <= 0 or release["tag_name"] != tag:
        raise ValueError("unexpected Forgejo release identity")
    release_path = f"/releases/{release_id}"
    existing = assets_by_name(release)
    checksum = workspace / "SHA256SUMS"
    checksum.write_text("".join(f"{value}  {name}\n" for name, value in sorted(hashes.items())))
    files.append(checksum)
    with checksum.open("rb") as stream:
        hashes[checksum.name] = digest(stream)

    if not release["draft"]:
        if all(file.name in existing and forge.asset_digest(existing[file.name]) == hashes[file.name]
               for file in files):
            print(f"{tag} is already published with matching assets")
            return
        raise ValueError("published release differs; use a new tag to avoid a partial replacement")
    if existing.keys() - hashes.keys():
        raise ValueError("draft contains assets from another publisher; leaving it intact")

    for file in files:
        asset = existing.get(file.name)
        if asset and asset["size"] == file.stat().st_size and forge.asset_digest(asset) == hashes[file.name]:
            continue
        if asset:
            asset_id = asset["id"]
            if type(asset_id) is not int or asset_id <= 0:
                raise ValueError("invalid Forgejo attachment ID")
            forge.api(f"{release_path}/assets/{asset_id}", "DELETE")
        forge.upload(release_path, file)

    uploaded = assets_by_name(forge.api(release_path))
    if {name: asset["size"] for name, asset in uploaded.items()} != {
        file.name: file.stat().st_size for file in files
    }:
        raise ValueError("Forgejo draft attachment list does not match the workspace")
    ensure_tag(forge, tag, commit, must_exist=True)
    published = forge.api(release_path, "PATCH", {"draft": False})
    if published["draft"] or published["tag_name"] != tag:
        raise ValueError("Forgejo did not publish the expected release")
    print(f"Published {tag} with {len(files)} attachments")


def append(forge, tag, workspace, wait=5400):
    """Add this run's packages to the release of tag that another run published (the macOS machine adds its zip
    beside the Linux and Windows packages). It waits up to wait seconds for that release, uploads each package that
    is not there yet, and merges their hashes into SHA256SUMS."""
    wanted = os.environ.get("INKY_PACKAGES", "macos").split(",")
    names = {"linux": [f"inkypaint-{tag}-linux-x86_64.tar.gz"],
             "windows": [f"inkypaint-{tag}-windows-x86_64.zip", f"inkypaint-{tag}-windows-x86_64-setup.exe"],
             "macos": [f"inkypaint-{tag}-macos-arm64.zip"]}
    if any(name not in names for name in wanted):
        raise ValueError("INKY_PACKAGES must name linux, windows or macos")
    files = [workspace / name / file for name in wanted for file in names[name]]
    hashes = {}
    for file in files:
        if not file.is_file() or file.stat().st_size == 0:
            raise ValueError(f"missing package: {file.name}")
        with file.open("rb") as stream:
            hashes[file.name] = digest(stream)

    path = "/releases/tags/" + urllib.parse.quote(tag, safe="")
    deadline = time.monotonic() + wait
    while True:
        release = forge.api(path, missing=True)
        if release and not release["draft"]:
            break
        if time.monotonic() > deadline:
            raise ValueError(f"no published release {tag} to add to")
        print(f"waiting for the release {tag}")
        time.sleep(60)
    release_path = f"/releases/{release['id']}"
    existing = assets_by_name(release)
    for file in files:
        asset = existing.get(file.name)
        if asset:
            if forge.asset_digest(asset) != hashes[file.name]:
                raise ValueError(f"{file.name} is already on the release with other contents")
            continue
        forge.upload(release_path, file)

    sums = {}
    old = existing.get("SHA256SUMS")
    if old:
        with urllib.request.urlopen(old["browser_download_url"], timeout=60) as response:
            for line in response.read().decode().splitlines():
                value, _, name = line.partition("  ")
                if name:
                    sums[name] = value
    if all(sums.get(name) == value for name, value in hashes.items()):
        print(f"{tag} already lists {', '.join(hashes)}")
        return
    sums.update(hashes)
    checksum = workspace / "SHA256SUMS"
    checksum.write_text("".join(f"{value}  {name}\n" for name, value in sorted(sums.items())))
    if old:
        forge.api(f"{release_path}/assets/{old['id']}", "DELETE")
    forge.upload(release_path, checksum)
    print(f"Added {', '.join(hashes)} to {tag}")


PACKAGES = {
    "linux": ["inkypaint-{tag}-linux-x86_64.tar.gz"],
    "windows": ["inkypaint-{tag}-windows-x86_64.zip", "inkypaint-{tag}-windows-x86_64-setup.exe"],
    "macos": ["inkypaint-{tag}-macos-arm64.zip"],
}


def find_release(forge, tag):
    """The release of tag, a draft too: the list shows drafts to a token that can write releases, and the tag lookup
    of the API leaves them out."""
    page = 1
    while True:
        batch = forge.api(f"/releases?limit=50&page={page}") or []
        for release in batch:
            if release["tag_name"] == tag:
                return release
        if len(batch) < 50:
            return None
        page += 1


def step_draft(forge, tag, commit, workspace):
    """Make the draft release of tag with its notes and its CHANGES file, before any package builds. A run that is
    repeated finds the draft (or the published release) and changes nothing."""
    # a run by hand for a commit without a tag makes the tag (INKY_CREATE_TAG=1)
    ensure_tag(forge, tag, commit, must_exist=os.environ.get("INKY_CREATE_TAG") != "1")
    release = find_release(forge, tag)
    if release and not release["draft"]:
        print(f"{tag} is already published")
        return
    short, full = release_notes(tag, commit, forge.web)
    if release is None:
        release = forge.api("/releases", "POST", {
            "tag_name": tag, "target_commitish": commit, "name": f"inkypaint {tag}",
            "body": short, "draft": True, "prerelease": "-" in tag,
        })
    changes = workspace / f"CHANGES-{tag}.md"
    changes.write_text(full)
    if changes.name not in assets_by_name(release):
        forge.upload(f"/releases/{release['id']}", changes)
    print(f"draft {tag} ready")


def step_upload(forge, tag, platform, folder):
    """Upload the packages of one platform to the draft of tag, and print their hashes as SHA256SUMS lines (the
    finalize step collects them). An asset of the same size and name stays; another one is replaced."""
    if platform not in PACKAGES:
        raise ValueError("the platform must be linux, windows or macos")
    release = find_release(forge, tag)
    if release is None:
        raise ValueError(f"no draft release {tag}; the draft step must run first")
    existing = assets_by_name(release)
    lines = []
    for name in (pattern.format(tag=tag) for pattern in PACKAGES[platform]):
        file = folder / name
        if not file.is_file() or file.stat().st_size == 0:
            raise ValueError(f"missing package: {name}")
        with file.open("rb") as stream:
            lines.append(f"{digest(stream)}  {name}")
        asset = existing.get(name)
        if asset and asset["size"] == file.stat().st_size:
            continue
        if not release["draft"]:
            raise ValueError(f"{tag} is published and {name} differs; use a new tag")
        if asset:
            forge.api(f"/releases/{release['id']}/assets/{asset['id']}", "DELETE")
        forge.upload(f"/releases/{release['id']}", file)
    print("\n".join(lines))


def step_finalize(forge, tag, sums_file, platforms):
    """Check that the draft of tag has every package of platforms and its CHANGES file, add SHA256SUMS from the hashes
    that the upload steps printed, publish it, and check each published file against its hash."""
    release = find_release(forge, tag)
    if release is None:
        raise ValueError(f"no release {tag}")
    sums = {}
    for line in sums_file.read_text().splitlines():
        value, _, name = line.strip().partition("  ")
        if re.fullmatch(r"[0-9a-f]{64}", value) and name:
            sums[name] = value
    wanted = [pattern.format(tag=tag) for platform in platforms for pattern in PACKAGES[platform]]
    missing = [name for name in wanted if name not in sums]
    if missing:
        raise ValueError(f"no hash for {', '.join(missing)}")
    existing = assets_by_name(release)
    absent = [name for name in wanted + [f"CHANGES-{tag}.md"] if name not in existing]
    if absent:
        raise ValueError(f"the release has no {', '.join(absent)}")
    path = f"/releases/{release['id']}"
    if release["draft"]:
        checksum = sums_file.parent / "SHA256SUMS"
        checksum.write_text("".join(f"{sums[name]}  {name}\n" for name in sorted(wanted)))
        old = existing.get("SHA256SUMS")
        if old:
            forge.api(f"{path}/assets/{old['id']}", "DELETE")
        forge.upload(path, checksum)
        published = forge.api(path, "PATCH", {"draft": False})
        if published["draft"]:
            raise ValueError("Forgejo did not publish the release")
        release = forge.api(path)
    bad = [name for name, asset in assets_by_name(release).items()
           if name in sums and forge.asset_digest(asset) != sums[name]]
    if bad:
        raise ValueError(f"published files differ from the built ones: {', '.join(bad)}")
    print(f"Published {tag} with {len(wanted)} packages")


def prune(forge):
    """Keep the newest release and the newest prerelease, and delete the other published releases with their
    attachments. Drafts and git tags stay."""
    releases, page = [], 1
    while True:
        batch = forge.api(f"/releases?limit=50&page={page}") or []
        releases += batch
        if len(batch) < 50:
            break
        page += 1
    published = sorted((r for r in releases if not r["draft"]), key=lambda r: r["created_at"], reverse=True)
    keep = {next((r["id"] for r in published if r["prerelease"] == pre), None) for pre in (False, True)}
    for release in published:
        if release["id"] not in keep:
            forge.api(f"/releases/{release['id']}", "DELETE")
            print(f"Deleted the old release {release['tag_name']}")


def main():
    tag = os.environ["INKY_VERSION"]
    if len(sys.argv) > 1 and sys.argv[1] in ("draft", "upload", "finalize"):
        # the steps of a release that builds its platforms in separate jobs (.github/workflows/release.yml)
        if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,95}", tag):
            raise ValueError("invalid release tag")
        forge = Forgejo(*(os.environ[key] for key in (
            "FORGEJO_URL", "FORGEJO_OWNER", "FORGEJO_REPO", "FORGEJO_TOKEN",
        )))
        step = sys.argv[1]
        if step == "draft":
            commit = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()
            step_draft(forge, tag, commit, Path(sys.argv[2]))
        elif step == "upload":
            step_upload(forge, tag, sys.argv[2], Path(sys.argv[3]))
        else:
            step_finalize(forge, tag, Path(sys.argv[2]), sys.argv[3].split(","))
            prune(forge)
        return
    commit = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()
    if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,95}", tag):
        raise ValueError("invalid release tag")
    if commit != os.environ.get("CIRCLE_SHA1", os.environ.get("CM_COMMIT")) or not re.fullmatch(r"[0-9a-f]{40}", commit):
        raise ValueError("checkout does not match the CI revision")
    forge = Forgejo(*(os.environ[key] for key in (
        "FORGEJO_URL", "FORGEJO_OWNER", "FORGEJO_REPO", "FORGEJO_TOKEN",
    )))
    if os.environ.get("INKY_APPEND") == "1":
        append(forge, tag, Path(sys.argv[1]))
        return
    publish(forge, tag, commit, Path(sys.argv[1]),
            must_exist=bool(os.environ.get("CIRCLE_TAG") or os.environ.get("CM_TAG")) or tag.startswith("v"))
    prune(forge)


if __name__ == "__main__":
    try:
        main()
    except subprocess.CalledProcessError as error:
        sys.exit(f"Release command failed with exit code {error.returncode}")
    except (KeyError, OSError, ValueError) as error:
        sys.exit(f"Release failed: {error}")
