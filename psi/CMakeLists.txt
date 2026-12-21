set(SOURCES
    src/psi/logger/LogServer.cpp
    src/psi/logger/LoggerProxy.cpp
    src/psi/logger/LoggerSingleton.cpp
    src/psi/logger/ThreadMap.cpp
)

set(target_lib "psi-logger")

add_library(${target_lib} STATIC ${SOURCES})
add_library(psi::logger ALIAS ${target_lib})

target_include_directories(${target_lib}
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

psi_config_target(${target_lib})

# The server: psi-logger-server [--file <path>]
set(target_server "psi-logger-server")
add_executable(${target_server} src/psi/logger/server/EntryPoint.cpp)
psi_config_target(${target_server})
psi_link(${target_server} ${target_lib})

set(TEST_SRC
    tests/LogServerTests.cpp
    tests/LoggerProxyTests.cpp
    tests/LoggerSingletonTests.cpp
)
psi_make_tests("Logger" "${TEST_SRC}" "psi-logger")
if(${PSI_BUILD_TESTS})
    # a program that logs: the tests of the server start several of them at once
    add_executable(psi-logger-test-writer tests/LogWriterMain.cpp)
    psi_config_target(psi-logger-test-writer)
    psi_link(psi-logger-test-writer ${target_lib})
    add_dependencies(PSI_TEST_Logger psi-logger-test-writer)
endif()

set(EXAMPLE_SRC_1.0 examples/1_Simple_Logger/EntryPoint.cpp)
psi_make_examples("1_Simple_Logger" "${EXAMPLE_SRC_1.0}" "psi-logger")
set(EXAMPLE_SRC_2.0 examples/2_Benchmark/EntryPoint.cpp)
psi_make_examples("2_Logger_Benchmark" "${EXAMPLE_SRC_2.0}" "psi-logger")
