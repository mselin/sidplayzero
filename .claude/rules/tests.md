---
paths:
  - "tests/**"
  - "tools/make_fixtures.py"
  - "tools/fixture_makers/**"
---

# Tests

- A test asserts what an item of `docs/spec.md` says, and its name begins with the item's id: `SPEC-072 ...`, or
  `TF-012 ...` for a test of the framework. `tools/check_repo.py` checks the ids.
- The folder is the level: `tests/unit/` (`core` against the fakes in `tests/fakes/`), `tests/simulator/`,
  `tests/integration/`, `tests/fuzz/`, `tests/package/`, and `tests/framework/` for the framework's own tests.
- A test that cannot pass yet goes on `tests/waiting.tsv` with the failure expected of it. Never put one there
  because the code broke it.
- Never weaken an assertion to make a test pass, and never replace an image in `tests/golden/` without the
  owner's approval. If a test contradicts the specification, stop and report it: that is a finding.
- Fixtures are made by `tools/make_fixtures.py` and never collected: no tune and no ROM of anyone's (SPEC-252).
- What several tests share goes in the folder's `*support*` file. Look there first.
