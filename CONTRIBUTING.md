# Working on SidPlayZero

How this project is worked on: the order things are done in, the rules that hold throughout, and how to run
the tests and checks. What the app is and how to use it is in the [README](README.md).

## Five phases, each with a gate

The app is built from its documents. Each phase ends at a gate, and the next does not start until that gate
has passed.

| # | Phase | What it produces | Gate | State |
|---|---|---|---|---|
| 1 | Requirements | [`docs/requirements.md`](docs/requirements.md) | The owner approves | Approved 25 November 2026 |
| 2 | Specification | [`docs/spec.md`](docs/spec.md), and an independent review of it, [`docs/spec-review.md`](docs/spec-review.md) | Every review item closed; then the owner approves | Approved 25 November 2026 |
| 3 | Test framework | [`docs/test-framework-tasks.md`](docs/test-framework-tasks.md), then the framework | Every level runs one passing and one deliberately failing test with one command | Gate passed: built and merged 25 November 2026; the device level's proof ran on the device 27 November 2026, in order |
| 4 | Tests | `tests/`, each test tracing to the specification | Every item has a test; the tests fail for the right reasons against stubs | Gate passed 26 November 2026: the tests merged, and FIND-016 to FIND-024 accepted by the owner and carried into the specification |
| 5 | Implementation | `src/` | All tests pass on the host and in the simulator; the device checklist passes | Built and merged 26 to 27 November 2026: every host and simulator test passes, and the waiting list is empty; FIND-025 to FIND-031 decided or confirmed by the owner; the screens' images approved 26 November 2026; code-quality and security reviews done and fixed. The owner's full device sitting is owed, and with it the confirmation of SPEC-072's engine threshold |

## Rules that hold throughout

- **Findings flow backwards.** When a later phase finds that an earlier document is wrong or incomplete, the
  problem is not patched where it was found. It is logged in [`docs/findings.md`](docs/findings.md), resolved
  in the earliest document that can settle it, and carried forward from there one phase at a time. A change
  to a requirement, or to what the specification has the app do, needs the owner's approval again.
- **Every change is a pull request.** Nothing is pushed to `main`. A pull request is merged only when its
  one required check, "All checks passed", is green.
- **Nothing is published by a script.** No workflow or script logs in to the CardputerZero store or publishes
  to it. That is done by hand, when the owner asks.
- **No music, and nothing private.** No tunes of HVSC or anyone else, no C64 ROMs, and no host name, user
  name or network address of anybody's device are ever in the repository or the package. The checks below
  enforce it.
- **The device needs its owner.** Anything that runs on the device is one script and a short checklist,
  done in one sitting with the owner present: [`docs/device-checklist.md`](docs/device-checklist.md).

## The tests

One command for each level (`docs/spec.md`, SPEC-250). Each ends with status 0 only if everything it ran was
in order, names what was not, and stops with a list if a program it needs is not installed.

```bash
tools/test unit
```

```bash
tools/test simulator
```

```bash
tools/test integration
```

```bash
tools/test fuzz
```

```bash
tools/test package
```

`tools/test host` runs the unit, integration, fuzz and package levels in turn. `tools/test device` builds the
package and says what to copy to a CardputerZero and what to run there.

| Level | What it runs | Needs, on Debian or Ubuntu, besides `cmake` 3.31 or newer, `ninja-build`, `g++`, `python3`, `git`, `make` and `libcurl4-openssl-dev` |
|---|---|---|
| unit | `core` against fakes, in three builds; the framework's own tests; the repository's checks | Nothing more |
| simulator | The program drawing its screens with no display, driven by scripts | `libsdl2-dev`, `xvfb` |
| integration | The pinned engine and reference player, the real program, a local server, a real `7z`, a real sound server, ThreadSanitizer | `libsdl2-dev`, `xvfb`, `7zip`, `pulseaudio`, `pkg-config`, `curl`, `openssl` |
| fuzz | The fuzz targets, 15 s each, the engine's among them | `clang`, `libclang-rt-dev` |
| package | The `.deb` for the device and every check on it, with an install in an emulated Debian arm64 container | `g++-aarch64-linux-gnu`, `qemu-user-static` (`qemu-user-binfmt` on newer releases), `docker`, `pkg-config`, `make`, `curl` |

Each level has a test that is built to fail, left out of a normal run. `tools/test prove` runs each level
with that test put in, and succeeds only if exactly that test is reported:

```bash
tools/test prove
```

Tests are written before the code they test. A test that cannot pass yet is listed in
[`tests/waiting.tsv`](tests/waiting.tsv) with the failure expected of it; it counts as in order while it
fails that way, and as a fault as soon as it passes or fails differently.

The build fetches a few things from outside, each pinned by version and checksum in
[`cmake/pins.cmake`](cmake/pins.cmake), into `.cache/`. The package level's first run fetches the device's
sysroot, 435 MB.

## The repository's own checks

```bash
python3 tools/check_repo.py
```

This checks that the requirements, the specification and the findings are well formed (every id used once and
in order, every requirement with a reason, a priority and an acceptance criterion, every specification item
with what it covers, its priority, how it is tested and at which level, every reference pointing at
something that exists), that every requirement is covered by the specification, that the key map is
consistent, that every test names items and parts that exist, that the shell scripts parse, that the
workflow has no job outside its one required check, that nothing names the store's login or publish command,
and that no SID tunes, C64 ROMs, private network addresses, home folder paths or private terms are in the
repository. `python3 tools/check_repo.py --matrix` prints which items cover each requirement. [`.github/workflows/ci.yml`](.github/workflows/ci.yml) runs it on every pull request.

The check also reads an optional `PRIVATE_TERMS` repository secret: host names and the like, one per line,
that must never appear here. A match is reported by file and line only, never by the term.

## The gates and the guards

What holds a change to the rules above, for people and coding agents alike. The rules for agents are in
[`AGENTS.md`](AGENTS.md), and the style of the source in
[`.claude/rules/source-style.md`](.claude/rules/source-style.md).

```bash
make check-fast
```

This runs the repository's checks, the plain build's unit tests if there is a build here, and the gates whose
analyzers are installed. A hook runs it before an agent's session stops. `make help` lists the other targets,
and `make gates-tools` installs the analyzers.

| Gate | A change may not add | Judged by | Limit |
|---|---|---|---|
| Duplication | A copy of code that is in `src/`, `tools/` or the tests' shared files | jscpd | 50 tokens over 5 lines, names and all |
| Complexity | A function over the limit, or one over it already that grows | lizard for `src/`, ruff for Python | 20 for C++, 10 for Python |
| Unused code | A function that nothing calls | cppcheck for `src/`, vulture for Python | |
| Suppressions | A comment that switches one of these or a compiler warning off | `.gates/suppressions-approved`, which the owner keeps | |
| Helpers | A helper file outside the agreed folders | `.gates/helper-dirs` | |

The gates judge only what a change brings in, not the code that was there. CI runs them all, in the job "Gates
and guards", which also checks that a pull request names its finding when it changes `docs/requirements.md`,
`docs/spec.md` or `docs/keymap.tsv`, or changes the app and takes something out of its tests. It does so by
changing `docs/findings.md`, or with a trailer on a commit for a finding that is logged already:

```bash
git commit --trailer "Finding: FIND-012"
```

## Dependencies

Everything the build takes from outside is pinned by version and checksum in `cmake/pins.cmake`.
`tools/deps.py` follows those pins, and the workflow "Dependencies" runs it on every pull request and every week.

```bash
make scan
```

This writes the bill of materials to `dist/sbom/`, with syft and from the pins, and has grype look for known
vulnerabilities in it. Any that is found fails the check. One the app is not exposed to goes into `.grype.yaml`
with its reason, for that version only. The check is not among those "All checks passed" waits for, because a
vulnerability published today must not stop a change that has nothing to do with it.

```bash
make outdated
```

This lists newer releases. Each waits out a cooldown of 14 days before it counts as due, since most releases that
are broken, or tampered with, are found out in that time. The weekly run keeps the list in an issue. Dependabot
proposes the workflow actions and the gates' analyzers with the same cooldown. A release that fixes a
vulnerability the app is exposed to does not wait.

Moving a pin is done by hand. `docs/spec.md` names the versions of the engine, of miniaudio and of LVGL, so moving
one of those is a finding, with the owner's approval.

What this does not cover: the libraries the app uses from the device's own Debian, such as libcurl, which the device
updates; and flaws in the engine that neither the national vulnerability database nor Debian lists.

## What is where

| Path | What it is |
|---|---|
| `docs/` | The requirements, the specification and its key map, the review, the findings, the test-framework tasks, the device checklist |
| `src/core/` | Everything the app does that is not drawing and not the outside world. Uses the C++ library only |
| `src/ui/`, `src/platform/`, `src/app/` | Screens and drawing; the outside world (display, keyboard, and later the engine, sound and network); the program |
| `tests/unit/`, `tests/simulator/`, `tests/integration/`, `tests/fuzz/`, `tests/package/` | The tests of the specification's items, by level |
| `tests/framework/` | The test framework's own tests, and the tests built to fail |
| `tests/fakes/` | What the unit tests give `core` in place of the outside world |
| `tests/waiting.tsv` | The tests that wait for code, each with the failure expected of it |
| `tools/test` | One command for each level of tests |
| `tools/check_repo.py` | The repository's own checks |
| `tools/make_fixtures.py` | Makes the tests' inputs: original tunes of a few bytes each, and documents in HVSC's forms |
| `tools/device-run.sh`, `tools/device-probe.sh`, `tools/engine-bench/` | What runs on the device: the test sitting, a read-only probe of the device's facts, and a benchmark of the two engines |
| `Makefile`, `.gates/`, `tools/gates/` | The names the checks are run by; the gates' settings and scripts |
| `AGENTS.md`, `.claude/`, `.codex/`, `tools/hooks/`, `tools/*-guard-ci`, `tools/blast-radius` | What coding agents load, and what holds them to it; `tools/test-kit` tests it |
| `cmake/`, `CMakePresets.json`, `packaging/` | The build, the pinned downloads, and what goes into the package |
| `.github/` | The workflow that runs the checks, and the repository's protection rules as files GitHub can import |
