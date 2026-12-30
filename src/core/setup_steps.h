// SPDX-License-Identifier: GPL-3.0-or-later
// SPEC-140's steps 2 to 6, which setting HVSC up and updating its documents (SPEC-148) both run: room, download,
// check, move, list. Private to src/core/{setup_steps,hvsc_setup,releases}.cpp.
#pragma once

#include <string>

#include "spz/files.h"
#include "spz/http.h"
#include "spz/hvsc_setup.h"
#include "spz/job.h"

namespace spz::hvsc_detail {

struct SetupOutcome {
    int failed_step = 0;     // 0: they ended well
    bool stopped = false;    // "Stop": failed_step is the step it was in
    int release = 0;         // the release the new hv_sids.txt names
    Room room;               // for a failure in step 2
};

// Runs the steps on the worker it is called on, reports each to `jobs`, and looks at its stop between steps and in
// the downloads. What was in the root is untouched unless they end well.
SetupOutcome run_setup_steps(Files* files, HttpClient* http, Jobs* jobs, const std::string& url_files,
                             const std::string& root, const std::string& cache);

// On the UI thread: ends the job and tells how it ended, by the notices and the listener.
void tell_setup_outcome(const SetupOutcome& outcome, Jobs* jobs, NoticeSink* notices, HvscListener* listener);

}  // namespace spz::hvsc_detail
