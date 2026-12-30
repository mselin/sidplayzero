// SPDX-License-Identifier: GPL-3.0-or-later
// SPEC-201, FIND-042: what a worker of the app (src/app/workers.h) still does once the app is asked to leave. The
// first job is held until everything else has been posted, so the order does not hang on how fast the threads are.
#include <functional>
#include <future>
#include <string>

#include "app/workers.h"
#include "doctest.h"

TEST_CASE("SPEC-201 a worker told to start only the kept jobs ends the one that runs and runs the kept ones, and no other") {
    std::string ran;   // touched by the worker alone until `done` is there
    std::promise<void> running, go_on, done;
    std::shared_future<void> may_go_on = go_on.get_future().share();
    spz::app::Worker worker("test");
    const auto note = [&ran](char name) { return std::function<void()>([&ran, name] { ran += name; }); };

    worker.post([&ran, &running, may_go_on] {
        running.set_value();
        may_go_on.wait();
        ran += 'a';
    });
    running.get_future().wait();
    worker.post(note('x'));
    worker.kept()->post(note('b'));
    worker.post_first(note('y'));

    worker.only_kept_jobs();
    worker.post(note('z'));
    worker.post_first(note('w'));
    worker.kept()->post([&ran, &done] {
        ran += 'c';
        done.set_value();
    });
    go_on.set_value();
    done.get_future().wait();
    CHECK(ran == "abc");

    worker.stop();
    CHECK(ran == "abc");
}
