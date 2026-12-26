# SPDX-License-Identifier: GPL-3.0-or-later
# What a session, a hook and CI run, by one name each. The checks themselves are defined in tools/test and
# tools/check_repo.py (CONTRIBUTING.md, "The tests"): this file only calls them.
#
#   make check-fast            what a session has to pass before it stops: the repository's checks, the unit
#                              tests' plain build if there is one here already, and the gates. No network
#   make check-full            check-fast, the shell lint, the tests of the guards, every gate, then the host
#                              levels and the simulator, each whole: about what CI runs, and as long
#   make test                  the unit level, whole; builds what is missing
#   make lint-file FILE=path   the quick check for one file, run after each edit
#   make check-shell           shellcheck on the shell scripts
#   make check-kit             the tests of the hooks and guards in tools/
#   make gates                 the gates whose analyzer is installed (part of check-fast)
#   make gates-all             every gate; one whose analyzer is missing fails
#   make gates-report          new functions and similar ones, for a reviewer
#   make gates-tools           install the gates' analyzers, as CI does
#   make sbom                  the bill of materials, in dist/sbom
#   make scan                  look for known vulnerabilities in what the app and this repository use
#   make outdated              newer releases of what the build pins, past their cooldown or still in it

# Every build treats a warning in src/ as an error, as in CI.
export SIDPLAYZERO_WERROR ?= ON

# The unit tests' plain build, and how long check-fast lets it catch up with a change. The Stop hook gives
# the whole of check-fast 300 seconds.
UNIT_PROGRAM := build/unit/tests/unit/spz_unit_tests
UNIT_SECONDS := 200

.PHONY: help check-fast check-full check-kit check-shell check-unit-warm gates-tools lint-file outdated sbom scan test

help:
	@sed -n 's/^#   //p' Makefile

test:
	tools/test unit

# The gates come last: the Stop hook hands an agent the end of this output.
check-fast:
	python3 tools/check_repo.py
	@$(MAKE) --no-print-directory check-unit-warm
	@tools/gates/run fast

# A first build takes minutes, which a hook must not spend: without one the unit tests are left out, and said
# to be. The build that is there catches up with the change, within the time above.
# Only the plain build's C++ tests run: with them all, the level takes three minutes when nothing has changed.
check-unit-warm:
	@if [ ! -x $(UNIT_PROGRAM) ]; then \
		echo "SKIPPED: the unit tests, which are not built here. 'make test' builds and runs them."; \
	else \
		status=0; SIDPLAYZERO_UNIT_QUICK=1 timeout $(UNIT_SECONDS) tools/test unit || status=$$?; \
		if [ $$status = 124 ]; then \
			echo "The unit tests were not done in $(UNIT_SECONDS) s: too much to build. Run 'make test', then try again."; \
		fi; \
		exit $$status; \
	fi

check-shell:
	{ git ls-files -z '*.sh' 'tests/integration/standins/*'; git grep -lzE '^#!.*bash' -- tools .gates; } \
		| sort -zu | xargs -0 shellcheck -x

# The hooks and guards against made-up hook input and throwaway repositories. It takes some seconds, so it is
# not in check-fast.
check-kit:
	tools/test-kit -q

check-full: check-fast check-shell check-kit gates-all
	tools/test host
	tools/test simulator

# The analyzers behind the gates, at the versions they were tested with. Nothing installs them in a session:
# CI runs this, and so can a person. The cppcheck package carries cppcheck 2.22.0.
gates-tools:
	grep '==' tools/gates/requirements.txt | xargs -n 1 pipx install
	npm install --global "jscpd@$$(node -p 'require("./tools/gates/package.json").devDependencies.jscpd')"

# What the app is built from: its bill of materials, its known vulnerabilities, and the upgrades that are due.
# All three go to the network.
sbom:
	tools/deps.py sbom

scan:
	tools/deps.py scan

outdated:
	tools/deps.py outdated

# FILE comes from the environment, where make puts it, and not through make's own expansion.
lint-file:
	@tools/lint-file "$$FILE"

# gates, gates-all and gates-report. Included last, so that `make` alone prints the help.
include tools/gates/gates.mk
