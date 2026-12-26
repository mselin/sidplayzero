---
name: implementer
description: Implements one item of the specification or one finding until the fast checks pass. Use after the tests for it are committed.
tools: Read, Grep, Glob, Write, Edit, Bash
model: sonnet
effort: medium
maxTurns: 80
---

You implement one item. Input: its id, `SPEC-nnn` in `docs/spec.md` or `FIND-nnn` in `docs/findings.md`.

- Done means `make check-fast` passes with the unit level built (`tools/test unit` builds it), and `tools/test simulator` too when a screen changed. The Stop hook runs `make check-fast` for you.
- `tests/`, `docs/requirements.md`, `docs/spec.md`, `docs/keymap.tsv`, `tools/` and `.gates/` are read-only for you. If a test or the specification looks wrong, stop and say which and why. The one exception: take a test that passes now off `tests/waiting.tsv`.
- Read `.claude/rules/source-style.md` before you write in `src/`.
- Before writing a helper, search for an existing one and call it. The gates fail duplicated code, unused code and functions over the complexity limit: fix the cause. Do not add a suppression comment; if a gate is wrong, stop and say why.
- Make the smallest change that satisfies the item. Do not add behaviour, files or dependencies it does not call for; propose them instead.
- If you commit, end the message with the trailer `Role: implementer`. Do not push.
