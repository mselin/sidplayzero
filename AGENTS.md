# Notes for coding agents

SidPlayZero is a SID player for the CardputerZero: a native C++ LVGL app, with its test tooling in Python.
These are the owner's working agreements for every agent session here. Claude Code reads this file through
`CLAUDE.md`, Codex reads it directly. How the project is worked on, its tests and its layout are in
[`CONTRIBUTING.md`](CONTRIBUTING.md); where the work stands is in [`docs/HANDOVER.md`](docs/HANDOVER.md).
Read both first.

- **The owner merges.** Every change is a pull request from a branch. Merge one only when the owner has said so,
  for that pull request, and only when "All checks passed" is green. Never push to `main`, and never get round a
  check.
- **Order of testing.** The host tests first, then the simulator, then the device. Nothing runs on the device
  without the owner present.
- **Nothing is published** to the store unless the owner asks for it in that session.
- **Nothing private, and no music.** No tunes of HVSC, no C64 ROMs, and no host name, user name or address of
  anybody's device in the repository.
- **Findings flow backwards.** `docs/requirements.md` and `docs/spec.md` (with `docs/keymap.tsv`) change only
  through a finding in `docs/findings.md`. A change to what the app does needs the owner's approval.
- **The oracle** is those documents and `tests/`. Do not change a test to make it pass. A pull request that
  changes the documents, or the app together with tests that were there, changes `docs/findings.md` too or names
  its finding on a commit: `Finding: FIND-012`. CI checks this (`tools/oracle-guard-ci`).
- **Keep `docs/HANDOVER.md` current**, as [`docs/HANDOVER-PROTOCOL.md`](docs/HANDOVER-PROTOCOL.md) says. Only the
  main session writes it.
- **Checks.** `make check-fast` runs the repository's checks, the unit tests of the plain build if there is one
  here, and the gates. A hook runs it before a session stops. It does not stand for a level: run `make test`
  once at the start, which makes that build, and the levels a change touches before you call it done.
- **Gates.** A change may not add duplicated code, unused code or a function over the complexity limit. Search
  for an existing helper before writing one. A suppression comment needs the owner's approval in
  `.gates/suppressions-approved`.
- Before editing under `src/`, read `.claude/rules/source-style.md`; before editing under `tests/`, read
  `.claude/rules/tests.md`. Claude Code loads these by itself; other agents follow this line.
