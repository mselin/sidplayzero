// SPDX-License-Identifier: GPL-3.0-or-later
// Fetching one tune (SPEC-141): the work of the fetch worker, for the fetcher, which decides what is fetched and when.
#pragma once

#include <atomic>
#include <string>

#include "spz/fetcher.h"

namespace spz::hvsc_detail {

// What a fetch came to.
struct FetchOutcome {
    bool cancelled = false;
    bool requested = false;   // a request was made of the server
    bool arrived = false;     // a new file is at the tune's path
    std::string message;      // "" when the file can be played; else a message of SPEC-069's table
};

// Fetches the tune at an HVSC path, unless it is on the device already. It looks at `cancel` before the request and
// all through it.
FetchOutcome fetch_tune(const FetcherParts& parts, const std::string& path, const std::atomic<bool>& cancel);

}  // namespace spz::hvsc_detail
