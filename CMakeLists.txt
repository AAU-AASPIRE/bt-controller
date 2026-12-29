cmake_minimum_required(VERSION 3.22.1)
project(bt_controller C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Optimized unless asked otherwise: without a build type CMake passes no -O at all.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Debug, Release, RelWithDebInfo or MinSizeRel" FORCE)
endif()

find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
find_package(yaml-cpp REQUIRED)
find_package(fmt REQUIRED)
find_package(magic_enum REQUIRED)
find_package(behaviortree_cpp REQUIRED)
pkg_check_modules(UUID REQUIRED uuid)
find_package(CURL REQUIRED)
# The scheduler's CP-SAT (plan 4.14 step 8): Google's prebuilt C++ archive, its bundled abseil and protobuf with it.
find_package(ortools CONFIG REQUIRED)

add_library(bt_controller_common STATIC
    src/utils.cpp
    src/timing.cpp
    src/http.cpp
    src/controller_config.cpp
    src/backends/aas/aas_client.cpp
    src/backends/simulated_line.cpp
    src/bt/bt_log.cpp
    src/backends/controller_rest_api.cpp
    src/BehaviorTreeController_PackML.cpp
    src/BehaviorTreeController_equipment.cpp
    src/BehaviorTreeController_metrics.cpp
    src/BehaviorTreeController_reschedule.cpp
    src/BehaviorTreeController_units.cpp
    src/BehaviorTreeController_freeing.cpp
    src/BehaviorTreeController_keeping.cpp
    src/state/state_store.cpp
    src/exec/aas_invoker.cpp
    src/exec/call.cpp
    src/exec/call_cycle.cpp
    src/exec/capability.cpp
    src/exec/journal.cpp
    src/exec/open_calls.cpp
    src/exec/graph.cpp
    src/exec/reading.cpp
    src/exec/line_reader.cpp
    src/exec/claim.cpp
    src/exec/compile.cpp
    src/exec/scheduling.cpp
    src/exec/use.cpp
    src/exec/units.cpp
    src/bt/nodes.cpp
    src/bt/templates.cpp
    src/bt/turns.cpp
    src/bt/batch.cpp
    src/bt/run_metrics.cpp
    src/bt/tree_view.cpp
    src/trace/trace.cpp
    src/schedule/construct.cpp
    src/schedule/schedule.cpp
)

target_include_directories(bt_controller_common
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/cpp-httplib
        ${YAML_CPP_INCLUDE_DIRS}
    PRIVATE
        ${UUID_INCLUDE_DIRS}
)

# Warnings on the controller's own code (not on the third-party headers, included as SYSTEM where possible).
target_compile_options(bt_controller_common PRIVATE -Wall -Wextra -Wno-unused-parameter)
option(BT_CONTROLLER_WERROR "Treat the controller's warnings as errors (the dockerfile's test stage)" OFF)
if(BT_CONTROLLER_WERROR)
    target_compile_options(bt_controller_common PRIVATE -Werror)
endif()

target_link_libraries(bt_controller_common
    PUBLIC
        BT::behaviortree_cpp
        Threads::Threads
        ${YAML_CPP_LIBRARIES}
        fmt::fmt
        magic_enum::magic_enum
        ${UUID_LIBRARIES}
    PRIVATE
        CURL::libcurl
        ortools::ortools
)

add_executable(bt_controller
    src/BehaviorTreeController.cpp
)

target_include_directories(bt_controller
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/cpp-httplib
)

target_link_libraries(bt_controller
    PRIVATE
    bt_controller_common
)

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
option(BT_CONTROLLER_BUILD_TESTS "Build BT_Controller unit tests" OFF)
if(BT_CONTROLLER_BUILD_TESTS)
    find_package(GTest REQUIRED)
    enable_testing()
    add_executable(test_utils
        tests/test_utils.cpp
    )
    target_link_libraries(test_utils
        PRIVATE
            bt_controller_common
            GTest::gtest
            GTest::gtest_main
    )
    add_test(NAME test_utils COMMAND test_utils)

    foreach(test test_call test_state_store test_aas_invoker test_call_cycle test_nodes test_capability test_aas_client test_batch test_batch_module test_journal test_trace test_timing test_simulated_line test_schedule test_graph test_claim test_compile test_use test_dismissing test_scheduling test_units test_tree_view)
        add_executable(${test} tests/${test}.cpp)
        target_link_libraries(${test} PRIVATE bt_controller_common GTest::gtest GTest::gtest_main)
        add_test(NAME ${test} COMMAND ${test})
        target_compile_definitions(${test} PRIVATE FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
    endforeach()
endif()
