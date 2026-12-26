# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/deps.py: the bill of materials names what is built in, and a release waits out its cooldown.

Nothing here goes to the network: GitHub's answers are given.
"""

import re
import unittest
from datetime import datetime, timedelta, timezone

from support import ROOT  # support lets tools/ be imported from, so it comes first

import deps
from testing import pins

NOW = datetime(2026, 12, 26, tzinfo=timezone.utc)


def days_ago(days):
    return NOW - timedelta(days=days)


class DepsTest(unittest.TestCase):
    def test_every_pin_is_followed_or_said_not_to_be(self):
        """TF-004 every pin in cmake/pins.cmake is one tools/deps.py follows, or says why it does not"""
        self.assertEqual(set(pins.load()) - deps.NOT_FOLLOWED, set(deps.DEPENDENCIES) - {"lvgl", "doctest"})
        self.assertTrue(all(deps.pinned_versions().values()))

    def test_sbom_names_what_is_built_in(self):
        """SPEC-011 the bill of materials has each library the app is built with, at its pinned version, and no tool"""
        sbom = deps.app_sbom(deps.pinned_versions(), "0.1.0")
        found = {c["name"]: c["version"] for c in sbom["components"]}
        self.assertEqual(set(found), {"libsidplayfp", "libresidfp", "miniaudio", "lvgl", "dejavu_fonts"})
        self.assertIn(f"/v{found['libsidplayfp']}/", pins.load()["libsidplayfp"].url)

    def test_each_exception_is_for_the_pinned_version(self):
        """TF-004 a vulnerability .grype.yaml excuses is excused for the version that is pinned now, and no other"""
        text = (ROOT / ".grype.yaml").read_text(encoding="utf-8")
        excused = re.findall(r"name: (\S+)\n\s+version: (\S+)", text)
        self.assertEqual(len(excused), text.count("- vulnerability:"))
        for name, version in excused:
            self.assertEqual(deps.version_of(version), deps.pinned_versions()[name], name)

    def test_a_release_waits_out_its_cooldown(self):
        """TF-004 a release is due on the day its cooldown ends and not before, and an older one is due meanwhile"""
        releases = [((1, 2, 0), days_ago(14)), ((1, 3, 0), days_ago(13)), ((1, 0, 0), days_ago(400))]
        due, held = deps.newer((1, 1, 0), releases, NOW)
        self.assertEqual((due[0], held[0]), ((1, 2, 0), (1, 3, 0)))
        self.assertEqual(deps.newer((1, 3, 0), releases, NOW), (None, None))

    def test_versions_compare_as_numbers(self):
        """TF-004 version 0.11.26 is newer than 0.9.30, and each project's way of writing one is read"""
        self.assertGreater(deps.version_of("0.11.26"), deps.version_of("v0.9.30"))
        self.assertEqual(deps.version_of("version_2_37"), (2, 37))
        self.assertEqual(deps.version_of("qemu-benchmark-latest"), ())

    def test_drafts_and_prereleases_are_left_out(self):
        """TF-004 a draft or a pre-release is no upgrade, and a project without releases is followed by its tags"""
        release = {"tag_name": "v2.0", "published_at": "2026-01-01T00:00:00Z", "draft": False, "prerelease": True}
        answers = {"repos/a/b/releases?per_page=30": [release],
                   "repos/a/b/tags?per_page=5": [{"name": "v1.5", "commit": {"sha": "abc"}}, {"name": "latest"}],
                   "repos/a/b/commits/abc": {"commit": {"committer": {"date": "2026-02-01T00:00:00Z"}}}}
        self.assertEqual([version for version, _ in deps.releases_of("a/b", answers.get)], [(1, 5)])


if __name__ == "__main__":
    unittest.main()
