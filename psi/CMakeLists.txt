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

# The same library built for the other configurations of psi-shared (ipc_config.h): the logger
# is a client of an IPC service, so it has to be compiled for the configuration of the program
# it is linked into. A program that links psi-shared-32k links psi-logger-32k, and so on.
function(psi_logger_config_library name definition shared)
    add_library(${name} STATIC ${SOURCES})
    target_include_directories(${name}
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:include>
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_compile_definitions(${name} PUBLIC ${definition})
    psi_config_target(${name})
    set(_deps ${PSI_MODULE_DEPS})
    list(TRANSFORM _deps REPLACE "^psi-shared$" "${shared}")
    psi_link(${name} ${_deps})
    set_property(GLOBAL APPEND PROPERTY PSI_META_EXTRA_EXPORT_LIBS ${name})
endfunction()

psi_logger_config_library(psi-logger-32k PSI_IPC_CONFIG_32K psi-shared-32k)
add_library(psi::logger-32k ALIAS psi-logger-32k)
psi_logger_config_library(psi-logger-1m PSI_IPC_CONFIG_1M psi-shared-1m)
add_library(psi::logger-1m ALIAS psi-logger-1m)

set(TEST_SRC
    tests/LogServerTests.cpp
    tests/LoggerProxyTests.cpp
    tests/LoggerSingletonTests.cpp
)

# For every configuration: the server (psi-logger-server[-32k|-1m] [--file <path>]) and the tests.
foreach(_config "" "-32k" "-1m")
    set(_lib "psi-logger${_config}")
    string(TOUPPER "${_config}" _test_suffix)
    string(REPLACE "-" "_" _test_suffix "${_test_suffix}")

    set(_server "psi-logger-server${_config}")
    add_executable(${_server} src/psi/logger/server/EntryPoint.cpp)
    psi_config_target(${_server})
    psi_link(${_server} ${_lib})
    # a program for the users of the libraries: psi-meta puts it into its export
    set_property(GLOBAL APPEND PROPERTY PSI_META_EXPORT_PROGRAMS ${_server})

    psi_make_tests("Logger${_test_suffix}" "${TEST_SRC}" "${_lib}")
    if(${PSI_BUILD_TESTS})
        # a program that logs: the tests of the server start several of them at once
        set(_writer "psi-logger-test-writer${_config}")
        add_executable(${_writer} tests/LogWriterMain.cpp)
        psi_config_target(${_writer})
        psi_link(${_writer} ${_lib})
        add_dependencies(PSI_TEST_Logger${_test_suffix} ${_writer})
        target_compile_definitions(PSI_TEST_Logger${_test_suffix} PRIVATE PSI_LOGGER_TEST_WRITER="${_writer}")
    endif()
endforeach()

set(EXAMPLE_SRC_1.0 examples/1_Simple_Logger/EntryPoint.cpp)
psi_make_examples("1_Simple_Logger" "${EXAMPLE_SRC_1.0}" "psi-logger")
set(EXAMPLE_SRC_2.0 examples/2_Benchmark/EntryPoint.cpp)
psi_make_examples("2_Logger_Benchmark" "${EXAMPLE_SRC_2.0}" "psi-logger")
