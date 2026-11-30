cmake_minimum_required(VERSION 3.22.1)
project(bt_controller C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
find_package(yaml-cpp REQUIRED)
find_package(fmt REQUIRED)
find_package(magic_enum REQUIRED)
find_package(behaviortree_cpp REQUIRED)
pkg_check_modules(UUID REQUIRED uuid)
# PUC Lua 5.2.4, the DMP's dialect (plan D38)
pkg_check_modules(LUA REQUIRED lua5.2)
find_package(CURL REQUIRED)

add_library(bt_controller_common STATIC
    src/utils.cpp
    src/http.cpp
    src/controller_config.cpp
    src/backends/aas/aas_client.cpp
    src/bt/execution_refs.cpp
    src/bt/bt_log.cpp
    src/backends/kg/kg_query_client.cpp
    src/backends/backend_registry.cpp
    src/backends/aas/action_backend.cpp
    src/backends/kg/condition_backend.cpp
    src/backends/controller_rest_api.cpp
    src/BehaviorTreeController_PackML.cpp
    src/BehaviorTreeController_equipment.cpp
    src/BehaviorTreeController_metrics.cpp
    src/bt/actions/execute_action_node.cpp
    src/bt/conditions/fluent_check_node.cpp
    src/lua/sandbox.cpp
    src/lua/translation.cpp
    src/state/state_store.cpp
    src/exec/aas_invoker.cpp
    src/exec/call_cycle.cpp
    src/bt/nodes.cpp
)

target_include_directories(bt_controller_common
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/cpp-httplib
        ${YAML_CPP_INCLUDE_DIRS}
    PRIVATE
        ${UUID_INCLUDE_DIRS}
        ${LUA_INCLUDE_DIRS}
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/sol2/include
)

# Warnings on the controller's own code (not on the third-party headers, included as SYSTEM where possible).
target_compile_options(bt_controller_common PRIVATE -Wall -Wextra -Wno-unused-parameter)
option(BT_CONTROLLER_WERROR "Treat the controller's warnings as errors (the dockerfile's test stage)" OFF)
if(BT_CONTROLLER_WERROR)
    target_compile_options(bt_controller_common PRIVATE -Werror)
endif()

target_link_libraries(bt_controller_common
    PUBLIC
        behaviortree_cpp
        Threads::Threads
        ${YAML_CPP_LIBRARIES}
        fmt::fmt
        magic_enum::magic_enum
        ${UUID_LIBRARIES}
    PRIVATE
        CURL::libcurl
        ${LUA_LIBRARIES}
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
    add_executable(test_execution_refs
        tests/test_execution_refs.cpp
    )
    target_link_libraries(test_execution_refs
        PRIVATE
            bt_controller_common
            GTest::gtest
            GTest::gtest_main
    )
    add_test(NAME test_execution_refs COMMAND test_execution_refs)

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

    foreach(test test_lua_sandbox test_translation test_state_store test_aas_invoker test_call_cycle test_nodes)
        add_executable(${test} tests/${test}.cpp)
        target_link_libraries(${test} PRIVATE bt_controller_common GTest::gtest GTest::gtest_main)
        add_test(NAME ${test} COMMAND ${test})
    endforeach()
endif()