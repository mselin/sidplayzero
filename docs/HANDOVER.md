# Handover

The working state of the project, so that any session can carry on from here. How to keep it is in
[`HANDOVER-PROTOCOL.md`](HANDOVER-PROTOCOL.md). Where a summary and this file disagree, this file wins.

## Task

count VmHWM, approve the SPEC-022 change

(The owner's answers of 28 November 2026 to FIND-033 and FIND-037: the memory budget counts the high-water
mark, as measured; the state save may leave the quick worker, a change to SPEC-022.)

## Plan

1. Write the decisions into FIND-033 and FIND-037, and SPEC-022's new thread into `docs/spec.md`. Check:
   `check_repo.py` OK. **Done** (`8cf6774`).
2. Memory (agent, worktree `wt-mem2`): cuts that change no behaviour, a smaller `IndexRecord` and updating in
   place in `reconcile`. Check: index unit tests pass; host peak measured as in `handover-memory.md`. **Done**: merged (`db6b7c5`);
   host peak 70.8 to 48.2 MB, about 43 MB estimated on the device; unit 0 not in order, fuzz passes.
3. Save worker (agent, worktree `wt-save`): saving state and settings on a thread of its own; a simulator
   test that holds the save and wants a present tune's line within 200 ms; the key script rests on present
   tunes (SPEC-240). Check: the test fails without the change and passes with it. **Done**: merged (`b1eaccb`); host
   `detail_ms_max` with slowed fsync 211 to 171 ms on present tunes; TSan integration level clean.
4. Merge both, `tools/test unit`, then `tools/test simulator`, with WERROR. Check: "0 not in order". **Done** (see Verification).
5. Open the PR; merge on the owner's word. Then a package for the second sitting. **Done**: PR #15 merged
   (`722e8f9`); the package was built from `722e8f9` and sent to the owner.

Decided by the owner: SPEC-240's 200 ms for the detail line includes SPEC-046's rest of 150 ms (written in
SPEC-240 and FIND-037).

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
- Findings: up to FIND-039. FIND-033 (memory: what the budget counts, further cuts) and FIND-037 (detail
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
- sidplayzero, PR #15 (`find-033-037`) merged as `722e8f9`: this task.

## Verification

- `tools/test unit` with WERROR on the merged tree: 2174 tests, 1915 passed, 0 not in order.
- `tools/test simulator` with WERROR on the merged tree: 594 tests, 498 passed, 96 skipped, 0 not in order.
- On `save-worker` alone (agent): `tools/test integration` (TSan) 326 tests, 0 not in order.
- On `mem2` alone (agent): `tools/test fuzz` 13 passed, `index_fuzz` included.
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

The owner's second sitting with the package from `722e8f9`: collection moved aside, then
`./device-run.sh --only 4,5,8 sidplayzero_0.1.0-1_arm64.deb`. With the results, write findings (SPEC-243),
close FIND-033, FIND-035, FIND-036 and FIND-037 as the results allow, and close the Phase 5 gate.
FIND-007 waits for the USBSID-Pico.

## Subagent files

- scratchpad `handover-mem2.md`: memory cuts, worktree `wt-mem2`, branch `mem2`; done, merged (`db6b7c5`).
- scratchpad `handover-save.md`: the save worker, worktree `wt-save`, branch `save-worker`; done, merged (`b1eaccb`).
