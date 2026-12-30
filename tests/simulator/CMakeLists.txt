# SPDX-License-Identifier: GPL-3.0-or-later
#
# C++ tests of the simulator level (SPEC-253, TF-046): for what a script cannot ask, such as whether a
# font has a glyph, or in which order a worker of the app takes its jobs. They link `ui` and LVGL and draw into
# memory; of `app` they take the workers alone.
file(GLOB _sim_sources CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp"
    "${CMAKE_SOURCE_DIR}/tests/framework/sim/*.cpp")

add_executable(spz_sim_tests ${_sim_sources} "${CMAKE_SOURCE_DIR}/src/app/workers.cpp")
target_include_directories(spz_sim_tests PRIVATE "${CMAKE_SOURCE_DIR}/third_party/doctest")
target_link_libraries(spz_sim_tests PRIVATE spz_ui spz_platform)
target_compile_options(spz_sim_tests PRIVATE ${SPZ_WARNINGS})

# TF-055: a program with a deliberate data race, built only for the proof that ThreadSanitizer is at work.
option(SIDPLAYZERO_BUILD_RACE_CANARY "Build the data-race canary of the integration level" OFF)
if(SIDPLAYZERO_BUILD_RACE_CANARY)
    add_executable(spz_race_canary "${CMAKE_SOURCE_DIR}/tests/framework/race/race_canary.cpp")
    find_package(Threads REQUIRED)
    target_link_libraries(spz_race_canary PRIVATE Threads::Threads)
endif()
