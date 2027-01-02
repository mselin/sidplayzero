# Handover

The working state of the project, so that any session can carry on from here. How to keep it is in
[`HANDOVER-PROTOCOL.md`](HANDOVER-PROTOCOL.md). Where a summary and this file disagree, this file wins.

## Task

> Check the agentic coding guidelines from mselin profile repo, or mselin.github.io repo:
> https://mselin.github.io/docs/agentic-coding.zip
> Take into use and use literate programming style.
> Rewrite current implementation in steps

The owner's answers of 25 December 2026: refactor in place, one module for each pull request, behaviour
unchanged; and literate source, in which the `.cpp` and `.h` files are the documents, with no tangle step.

## Plan

Every step is a pull request that the owner merges. The check of each: the unit, simulator and integration
levels give the same counts as `main`, with no test changed. Steps 3 to 9 wait until the owner has seen step 2.

1. The guardrails: the kit fitted to this repository. **Done**: PR #18 merged (`ff92352`).
2. The pilot: the player, `src/core/player*.cpp`. **Done**: PR #17 merged (`b931640`).
3. Sound: `software_backend`, `engine_choice`, `queue`, `shuffle`, `tune`, `volume`; in `src/platform`, the engine and
   the sound output. **Done**: PRs #25 and #26 (`f87d902`). `software_backend` stays one file, since
   `tests/unit/test_play_structure.py` names its files.
4. The collection: `listing`, `collection`, then `index`, `search`, `browser_model`, `stil`. **Done**. The first two:
   PR #27 (`1cf9862`); `listing` is now `listing_build` and `listing`, with the layout in `listing_file.h`.
   The other four: PR #29 (`5d4d1bd`); `index` is now `index`, `index_file` and `search_text`.
5. Getting HVSC: `fetcher`, `job`, `curl_http`, then `hvsc_setup`, `complete_download`, `download_resume`, `releases`.
   **Done**.
   The first three are merged (PR #30); the fetching of one tune is now `fetch_tune`. The other four:
   PR #33 (`d0e93d4`); with them came `hvsc_files.cpp`, `setup_steps`, `archive_check`, `install_marker`,
   `collection_move` and `changed_paths`.
6. What is kept: done. `safe_file`, `real_files`, settings, state and `keep_start` with PR #35; playlists, importers and
   favourites with PR #37, where the importers became `import_readers`, `import_match` and
   `json_names`, and the lines of a list `playlist_lines`.
7. Keys, texts and the small helpers: the rest of `src/core` and `src/platform`.
8. The screens: `src/ui`.
9. The composition: `src/app`, then `src/app/hooks`.

Beside these steps, asked for on 26 December 2026: "add grype vulnerability checks, syft sbom. And dependency
upgrades with cool down periods" (PR #19, merged as `ccb673d`; the list of upgrades is issue #21): `tools/deps.py`, `.grype.yaml`, the workflow
"Dependencies", and cooldowns for Dependabot. Moving a pin is left to the owner, by a finding.

## Established

The project and its documents:
- SidPlayZero is a SID player for the M5Stack CardputerZero: a native LVGL 9.5 app on Debian 13 arm64,
  playing with libsidplayfp 3.1.2 and libresidfp 1.3.0, built in statically from pinned archives
  (`cmake/pins.cmake`).
- It is built spec-first in five gated phases (`CONTRIBUTING.md`, "Five phases"). The documents are:
  - the requirements: `docs/requirements.md`;
  - the design: `docs/spec.md`, with the key map `docs/keymap.tsv` as part of it;
  - the spec's independent review: `docs/spec-review.md`;
  - the test framework: `docs/test-framework-tasks.md`;
  - the device sitting: `docs/device-checklist.md`;
  - findings: `docs/findings.md`.
- The roadmap is the phase table in `CONTRIBUTING.md`; there is no separate roadmap file.

Where each phase stands:
- Phases 1 to 4 have passed their gates (25 and 26 November 2026).
- Phase 5 (the app) is built and merged: PRs #7 to #11, the last merge being `f261aec`.
- What is left of Phase 5's gate is the owner's sitting with the app on the device.
- Phase 3's device-level proof (`tools/device-run.sh --prove`) ran on the device on 27 November 2026, in
  order: 1 check passed, 1 failed as intended, 0 not in order.

Findings and test state:
- Findings: up to FIND-045. FIND-033 (memory: what the budget counts, further cuts) and FIND-037 (detail
  line: present tunes, key script, the rest) are open for the owner. Open: FIND-007 (USBSID-Pico: GPL-2-only
  driver files, part `usbsid` kept out), FIND-035 (two budgets not measured) and FIND-036 (step 5's answer
  against the app's record); `docs/findings.md`, "Open".
- The sitting of 28 November 2026 (`sidplayzero-device-20261128-123755.txt`) met every budget it measured
  but memory (`peak_memory_kb = 80824`, 64 MB) and the detail line (`detail_ms_max = 341`, 200 ms).
- FIND-025 to FIND-031 were decided or confirmed by the owner on 26 and 27 November 2026.
- `tests/waiting.tsv` lists no test: every test of the specification passes (checked with `grep -v "^#"
  tests/waiting.tsv`).
- 20 reference images are approved (`tests/golden/`). Five of them are the store's screenshots
  (`packaging/store/`, `app-builder.json`).

Engine speed and SPEC-072's threshold:
- On the device, the speed factors were 1.12 (reSIDfp) and 6.62 (sidlite), from the device results of
  `--prove`.
- SPEC-072's threshold is still the proposal 2.5 (`src/core/spz/engine_choice.h:24`), so `auto` will choose
  sidlite for every tune on this device.
- The sitting of 28 November gave 1.08 and 6.37, sidlite for all four benchmark tunes at 15.8 % to 22.0 %
  load and no underruns: the threshold, SPEC-004's `auto` and REQ-050's 60 % are confirmed (FIND-032).

Rules for working here:
- Merge only on the owner's word, and only when "All checks passed" is green. This repository has no
  "merge when green" rule of its own (unlike `mselin/mselin` and `mselin/mselin.github.io`).
- Never push to `main`.
- Nothing is published to the store by a script.
- No host name, user name or address of the owner's device in the repository: `tools/check_repo.py` and the
  `PRIVATE_TERMS` secret enforce it.
- CI builds with warnings as errors (`SIDPLAYZERO_WERROR=ON`, `.github/workflows/ci.yml:18`). Local runs
  should set it too: `SIDPLAYZERO_WERROR=ON tools/test unit`.
- `docs/requirements.md` and `docs/spec.md` change only through a finding. A change to what the app does needs
  the owner's approval.

## Changes

- sidplayzero, PRs #12, #13 and #14 merged (`78cc287` on main).
- sidplayzero, PRs #15 (`722e8f9`) and #16 (`7a43e1b`) merged.
- sidplayzero, PR #17 (`b931640`), step 2. One file of 1057 lines became four chapters.

## Verification

- Step 2, `tools/test unit` with WERROR: 2174 tests, 1915 passed, 0 not in order, the same as `main`.
- Step 2, `tools/test simulator`: 594 tests, 498 passed, 0 not in order; `tools/test integration`: 326 tests,
  324 passed, 0 not in order, once `7z` was installed; the first run had 20 not in order for want of it.
- `tools/test unit` with WERROR on the merged tree: 2174 tests, 1915 passed, 0 not in order.
- `tools/test simulator` with WERROR on the merged tree: 594 tests, 498 passed, 96 skipped, 0 not in order.
- On `save-worker` alone (agent): `tools/test integration` (TSan) 326 tests, 0 not in order.
- On `mem2` alone (agent): `tools/test fuzz` 13 passed, `index_fuzz` included.
- Step 4, `listing` and `collection`, with WERROR: unit 2180 tests, 1921 passed; simulator 594, 498 passed;
  integration 329, 327 passed; 0 not in order. `listing.bin` and every answer are the same as `main`'s for a made-up
  database of 58,340 tunes and 3,000 damaged files. The first simulator run had one failure, the race of FIND-042.
- Step 4, the other four, with WERROR: the same counts, 0 not in order. `index.bin`, searches, the browser's model and
  the STIL notes are the same as `main`'s on a made-up collection of some 13,000 tunes and 40,000 damaged index files.
- Step 5, `fetcher`, `job` and `curl_http`, with WERROR: unit 1921 passed, simulator 498 passed, 0 not in order.
  Integration, run twice: 326 of 327 passed each time, with another test failing each time, by the second race under
  "Next". The fetcher and the HTTP client do as `main`'s do, over random events and 518 requests of a local server.
- FIND-042's change, with WERROR: unit 1921, simulator 500, integration 328 passed, 0 not in order.
- Step 5's other four, with WERROR: unit 1921, simulator 498, integration 327 passed, 0 not in order, before `main` with
  FIND-042's change was merged in. They do as `main`'s do in 55,805 scenarios (each file operation failing, a stop or
  a kill at each event), with the same log and the same files left; sanitizers clean.
- FIND-043's change, with WERROR: unit 1925, simulator 500, integration 328 passed, 0 not in order.
- Step 6's first half, with WERROR: unit 1925, simulator 500, integration 328 passed, 0 not in order. It does as `main`
  does over 4.5 million logged events (random files, failing operations, a real file system); sanitizers clean.
- FIND-044's change, with WERROR: unit 1934, simulator 500, integration 328 passed, 0 not in order.
- Step 6's second half, with WERROR: unit 1934, simulator 500, integration 328 passed, 0 not in order. It does as `main`
  does over 4.9 million logged events (random lists in every format, failing saves, fetches); sanitizers clean.
- FIND-045's change, with WERROR: unit 1936, simulator 500, integration 328 passed, 0 not in order.
- Not yet measured on the device: the memory peak (about 43 MB estimated) and the detail line.

## Dead ends

Things tried earlier in this project, so that nobody tries them again:
- Resuming a stopped subagent that ran on a model whose usage limit was hit only fails again. Start a fresh
  agent on the files the first one left.
- `cmake --workflow --preset cp0-cross-package` stops at `cmake/package.cmake:6` without
  `SIDPLAYZERO_MAINTAINER`; sitting packages use the test maintainer above, never the owner's address.
- Running `tools/test unit` and `tools/test simulator` at once in one worktree breaks the simulator run, since
  the unit level regenerates `tests/fixtures`.
- `git reset --hard` is refused in agents' worktrees; `git merge --ff-only origin/BRANCH` on a clean worktree
  gives the same result.
- On GitHub's runner the package level can fail with "arm64 emulation … not installed". That is the runner,
  not the change; one rerun of the job has passed it.

## Next

Step 7 of the plan: keys, texts and the small helpers.

FIND-043 is mended: the complete download moves nothing until its marker names step 7. FIND-044
is mended: a faulty `settings.ini` is not written over before it is copied. FIND-045 is mended: a playlist whose
file has more than 20,000 entries is not changed.

Two races that failed a test now and then are mended. At exit a worker could still start a job that waited: FIND-042,
`Worker::only_kept_jobs`; with a 30 ms pause in the gap, `keep_exit_drops_work.script` failed 12 of 12 before and
passes 40 of 40 now. And a script could go on before the app's start was done: `App::settled()` now looks at the
workers before the messages (PR #31); 13 of 6,857 starts failed before, under load, and none of 14,504 after.

miniaudio is now 0.11.26 (FIND-040): the next sitting on the device has to say
that sound still comes out and comes back after an output is lost, before FIND-040 is closed.

FIND-041, the hang when the sound server stops, is mended (PR #23, `025ca9d`).

Waiting for the owner:

- the repository secret `PRIVATE_TERMS`, which is not set: CI's log says so, and no name is looked for.

Still owed, and independent of the rewrite: the owner's second sitting with the package from
`722e8f9`: collection moved aside, then
`./device-run.sh --only 4,5,8 sidplayzero_0.1.0-1_arm64.deb`. With the results, write findings (SPEC-243),
close FIND-033, FIND-035, FIND-036 and FIND-037 as the results allow, and close the Phase 5 gate.
FIND-007 waits for the USBSID-Pico.

## Subagent files

None. The work of earlier agents is merged, and their scratch files are gone.
