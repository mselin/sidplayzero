#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""What the app is built from: its bill of materials, its known vulnerabilities, and its upgrades.

  tools/deps.py sbom [--deb FILE]   writes dist/sbom/: what is built into the app, what this repository uses
                                    and, with --deb, what syft finds in the package
  tools/deps.py scan                makes those, and has grype look for known vulnerabilities in them
  tools/deps.py outdated            the newer releases that are past their cooldown, and those still in it

syft finds packages by the files a package manager leaves behind. The app's libraries come as source
archives and are linked in, which leaves none, so syft alone would report an app with no libraries. Their
list is therefore made here, from cmake/pins.cmake, the same file the build takes them from.

A new release is left alone for COOLDOWN_DAYS. Most releases that are broken, or that somebody has tampered
with, are found out and withdrawn within days, and this project loses nothing by waiting. A release that
fixes a vulnerability the app is exposed to is the exception: a person then decides not to wait.

Nothing here changes a pin. The specification names the versions of the engine and of the sound library, so
moving one of those is a finding (CONTRIBUTING.md, "Findings flow backwards").

Exit status: 0 nothing to do, 1 a vulnerability, or an upgrade that is due, 2 it could not be found out.
"""

import argparse
import json
import os
import re
import subprocess
import sys
import tarfile
import tempfile
import traceback
import urllib.request
from dataclasses import dataclass
from datetime import datetime, timedelta, timezone
from pathlib import Path

from testing import pins
from testing.common import CACHE, ROOT

COOLDOWN_DAYS = 14
OUT = ROOT / "dist" / "sbom"
VERSION = re.compile(r"\d+(?:[._]\d+){1,2}")


@dataclass
class Dependency:
    """One thing cmake/pins.cmake pins to a release. `licence` is set for what is built into the app.
    `cpe` is the name the national vulnerability database knows it by, as vendor:product. `debian` is the
    name of Debian's package of it, for what only Debian's security data covers."""
    repo: str
    licence: str = ""
    cpe: str = ""
    debian: str = ""


DEPENDENCIES = {
    "libsidplayfp": Dependency("libsidplayfp/libsidplayfp", "GPL-2.0-or-later", debian="libsidplayfp"),
    "libresidfp": Dependency("libsidplayfp/libresidfp", "GPL-2.0-or-later", debian="libresidfp"),
    "miniaudio": Dependency("mackron/miniaudio", "MIT-0", cpe="mackron:miniaudio"),
    "lvgl": Dependency("lvgl/lvgl", "MIT", cpe="lvgl:lvgl"),
    "dejavu_fonts": Dependency("dejavu-fonts/dejavu-fonts", "Bitstream-Vera"),
    "sidplayfp": Dependency("libsidplayfp/sidplayfp"),
    "doctest": Dependency("doctest/doctest"),
    "syft": Dependency("anchore/syft"),
    "grype": Dependency("anchore/grype"),
}

# Pins with no releases to follow: the device's sysroot has to match the image on the device, and the store's
# two checks are taken at a commit.
NOT_FOLLOWED = {"sysroot", "install_path_policy", "store_meta_policy"}


def version_of(text):
    """The version in a tag or an address, as numbers: "v3.1.2" and "version_2_37" are (3, 1, 2) and (2, 37)."""
    found = VERSION.search(text)
    return tuple(int(part) for part in re.split(r"[._]", found.group())) if found else ()


def text_of(version):
    return ".".join(str(part) for part in version)


def pinned_versions():
    versions = {name: version_of(pin.url.rsplit("/", 2)[1]) for name, pin in pins.load().items()
                if name not in NOT_FOLLOWED}
    versions["lvgl"] = version_of(pins.settings()["SPZ_LVGL_TAG"])
    doctest = (ROOT / "third_party" / "doctest" / "doctest.h").read_text(encoding="utf-8")
    parts = re.findall(r"#define DOCTEST_VERSION_(?:MAJOR|MINOR|PATCH) (\d+)", doctest)
    versions["doctest"] = tuple(int(part) for part in parts)
    return versions


# ---- The bill of materials -------------------------------------------------------------------------------

def app_sbom(versions, app_version):
    """What is built into the app, in CycloneDX. Tools and tests are not in it: they do not reach the device."""
    components = []
    for name, dependency in DEPENDENCIES.items():
        if not dependency.licence:
            continue
        version = text_of(versions[name])
        component = {"type": "library", "bom-ref": name, "name": name, "version": version,
                     "licenses": [{"license": {"id": dependency.licence}}],
                     "purl": f"pkg:github/{dependency.repo}@{version}"}
        if dependency.cpe:
            component["cpe"] = f"cpe:2.3:a:{dependency.cpe}:{version}:*:*:*:*:*:*:*"
        components.append(component)
    app = {"type": "application", "bom-ref": "sidplayzero", "name": "sidplayzero", "version": app_version,
           "licenses": [{"license": {"id": "GPL-3.0-or-later"}}]}
    return {"bomFormat": "CycloneDX", "specVersion": "1.6", "version": 1, "metadata": {"component": app},
            "components": components,
            "dependencies": [{"ref": "sidplayzero", "dependsOn": [c["bom-ref"] for c in components]}]}


def tool(name):
    """The path of syft or grype, unpacked from its pinned archive."""
    archive = pins.fetch(name)
    program = CACHE / "tools" / archive.name.removesuffix(".tar.gz") / name
    if not program.exists():
        program.parent.mkdir(parents=True, exist_ok=True)
        with tarfile.open(archive) as packed:
            packed.extract(name, program.parent, filter="data")
    return program


def run_tool(name, *arguments):
    # Neither is to look for a newer version of itself: cmake/pins.cmake says which one runs.
    env = {**os.environ, f"{name.upper()}_CHECK_FOR_APP_UPDATE": "false"}
    done = subprocess.run([str(tool(name)), *map(str, arguments)], cwd=ROOT, env=env, stdout=subprocess.PIPE, text=True)
    if done.returncode != 0:
        raise RuntimeError(f"{name} ended with status {done.returncode}")
    return done.stdout


def write_sboms(deb=None):
    OUT.mkdir(parents=True, exist_ok=True)
    app_version = json.loads((ROOT / "app-builder.json").read_text(encoding="utf-8"))["version"]
    app = OUT / "app.cdx.json"
    app.write_text(json.dumps(app_sbom(pinned_versions(), app_version), indent=2) + "\n", encoding="utf-8")
    written = [app, OUT / "repository.cdx.json"]
    run_tool("syft", "scan", "dir:.", "-q", "-o", f"cyclonedx-json={written[1]}",
             "--exclude", "./.cache/**", "--exclude", "./build/**", "--exclude", "./dist/**")
    if deb:
        written.append(OUT / "package.cdx.json")
        run_tool("syft", "scan", f"file:{deb}", "-q", "-o", f"cyclonedx-json={written[2]}")
    return written


# ---- Known vulnerabilities -------------------------------------------------------------------------------

def debian_names(versions):
    """The libraries under Debian's names, for grype alone: the engine is in no other data that it reads.
    Debian unstable is asked, because its answers give the version with the fix; a stable release's say only
    whether that release has it."""
    return [{"type": "library", "bom-ref": name, "name": dependency.debian, "version": text_of(versions[name]),
             "purl": f"pkg:deb/debian/{dependency.debian}@{text_of(versions[name])}?distro=debian-unstable"}
            for name, dependency in DEPENDENCIES.items() if dependency.debian and dependency.licence]


def matches_in(sbom):
    report = json.loads(run_tool("grype", f"sbom:{sbom}", "-q", "-o", "json"))
    return [(m["artifact"]["name"], m["artifact"]["version"], m["vulnerability"]["id"],
             m["vulnerability"]["severity"], ", ".join(m["vulnerability"]["fix"]["versions"]) or "none known")
            for m in report["matches"]]


def scan():
    """Any match fails. What the app is not exposed to is in .grype.yaml, each with its reason."""
    app, repository = write_sboms()
    with tempfile.TemporaryDirectory() as folder:
        names = Path(folder) / "debian.cdx.json"
        names.write_text(json.dumps({"bomFormat": "CycloneDX", "specVersion": "1.6", "version": 1,
                                     "components": debian_names(pinned_versions())}), encoding="utf-8")
        found = sorted(set(matches_in(app) + matches_in(names) + matches_in(repository)))
    for name, version, vulnerability, severity, fixed in found:
        print(f"{name} {version}: {vulnerability}, {severity}; fixed in: {fixed}")
    print(f"{len(found)} known vulnerabilities, apart from those .grype.yaml gives a reason for")
    return 1 if found else 0


# ---- Upgrades --------------------------------------------------------------------------------------------

def github(path):
    headers = {"Accept": "application/vnd.github+json", "User-Agent": "sidplayzero-deps"}
    if os.environ.get("GITHUB_TOKEN"):
        headers["Authorization"] = "Bearer " + os.environ["GITHUB_TOKEN"]
    with urllib.request.urlopen(urllib.request.Request("https://api.github.com/" + path, headers=headers),
                                timeout=30) as answer:
        return json.load(answer)


def releases_of(repo, ask=github):
    """Each release's version and when it was published. GitHub sets that date itself. A project that only tags
    has none, and then the tagged commit's date has to do, though whoever made the commit chose it."""
    found = [(version_of(r["tag_name"]), r["published_at"]) for r in ask(f"repos/{repo}/releases?per_page=30")
             if not r["draft"] and not r["prerelease"]]
    if not found:
        tags = [t for t in ask(f"repos/{repo}/tags?per_page=5") if version_of(t["name"])]
        found = [(version_of(t["name"]),
                  ask(f"repos/{repo}/commits/{t['commit']['sha']}")["commit"]["committer"]["date"]) for t in tags]
    return [(version, datetime.fromisoformat(date)) for version, date in found if version]


def newer(current, releases, now, days=COOLDOWN_DAYS):
    """The newest release that is due, and the newest still in its cooldown; None where there is none."""
    after = sorted(r for r in releases if r[0] > current)
    limit = now - timedelta(days=days)
    due = [r for r in after if r[1] <= limit]
    held = [r for r in after if r[1] > limit and (not due or r[0] > due[-1][0])]
    return (due[-1] if due else None), (held[-1] if held else None)


def outdated(ask=github, now=None):
    now = now or datetime.now(timezone.utc)
    any_due = False
    for name, current in pinned_versions().items():
        due, held = newer(current, releases_of(DEPENDENCIES[name].repo, ask), now)
        if due:
            any_due = True
            print(f"- {name} {text_of(current)}: upgrade to {text_of(due[0])}, published {due[1]:%Y-%m-%d}")
        if held:
            print(f"- {name} {text_of(current)}: {text_of(held[0])} waits until "
                  f"{held[1] + timedelta(days=COOLDOWN_DAYS):%Y-%m-%d}")
    return 1 if any_due else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("sbom").add_argument("--deb")
    commands.add_parser("scan")
    commands.add_parser("outdated")
    arguments = parser.parse_args()
    try:
        if arguments.command == "sbom":
            for path in write_sboms(arguments.deb):
                print(path.relative_to(ROOT))
            return 0
        return scan() if arguments.command == "scan" else outdated()
    except (RuntimeError, OSError) as error:
        print(f"tools/deps.py: {error}", file=sys.stderr)
        return 2
    except Exception:  # Python's own status for it is 1, which here means that something was found
        traceback.print_exc()
        return 2


if __name__ == "__main__":
    sys.exit(main())
