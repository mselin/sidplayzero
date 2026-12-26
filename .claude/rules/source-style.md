---
paths:
  - "src/**"
---

# Source style

Judgment rules only. What a compiler, a gate or `tools/check_repo.py` can check is left to them.

## The source is the document

Literate source: the `.cpp` or `.h` file is itself the text, written for the person who reads it. Nothing is
tangled or generated from another file, so a compiler error or a failing test points at the line you edit.

- **A file opens with prose**, after the licence line: what it is, its invariants and its units, and why it is
  built this way, with the alternative that was rejected where there was one. It names the SPEC items it
  implements. A reader who stops there knows whether to read on.
- **Then the code, in the order a reader needs it**, as far as C++ allows: what the file is for before the
  details it rests on. Declare a helper at the top and define it below its caller where that reads better.
- **Sections have headings that are phrases**, saying what the part does: `// Choosing an engine for a tune`,
  not `// Helpers`. A sentence or two under the heading says why the part is there.
- **A long function opens with its approach**: the steps in order, and why they are in that order. If that takes
  more than a few lines, the function is several functions.
- **Cite, do not copy.** Prose gives the id, `SPEC-072` or `FIND-033`, and says what follows from it here. The
  specification's own text stays in `docs/spec.md`, so that it is changed in one place.
- **No comment restates code.** A comment says why: an invariant, a unit, a rejected alternative, an outside
  constraint with a link.
- **An example is a test**, in `tests/`, not a snippet in a comment.

The voice is the one the comments have already: plain, whole sentences, no decoration.
`src/core/engine_choice.cpp` shows it: "A number as the file holds it: the whole value, and nothing after it."

In a header the prose is for the caller: what a type stands for, what always holds of it, the units of its
numbers, which thread may call it. In a `.cpp` it is for whoever changes it. Do not say the same in both.

## The rewrite that is under way

The present code is being brought to this style in place. Its behaviour does not change, and neither do the
tests. If the prose cannot be written because the code does something the specification does not say, that is
a finding: log it, and do not mend it in the same change.

## The rest

- Names: descriptiveness proportional to scope. What a header exports is distinctive enough to search for. Short
  locals are fine.
- One home per kind of helper: the directories in `.gates/helper-dirs`, and `src/core/` for text, paths and files
  (`text`, `path_text`, `safe_file`). Search there before writing a new one.
- `src/core/` uses the C++ library only: no LVGL, no engine, no operating system (SPEC-020).
- Rationale for a change goes in its commit message.
