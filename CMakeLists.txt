cmake_minimum_required(VERSION 3.21)

project(Cieto VERSION 0.5.0 LANGUAGES C)

include(GNUInstallDirs)

if(NOT CMAKE_C_COMPILER_ID MATCHES "GNU")
    message(FATAL_ERROR
        "Cieto requires GCC because it uses GNU C extensions. "
        "Configure CMake with a GCC-based toolchain or preset."
    )
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)

file(GLOB_RECURSE CORE_SRC CONFIGURE_DEPENDS "src/core/*.c")
file(GLOB_RECURSE VM_SRC CONFIGURE_DEPENDS "src/vm/*.c")
file(GLOB_RECURSE COMPILER_SRC CONFIGURE_DEPENDS "src/compiler/*.c")
file(GLOB_RECURSE STD_SRC CONFIGURE_DEPENDS "src/std/*.c")
file(GLOB_RECURSE CMD_SRC CONFIGURE_DEPENDS "src/cmd/*.c")

set(CIETO_INTERNAL_INCLUDE_DIRS
    src/cmd
    src/core
    src/vm
    src/compiler
    src/std
    vendor/xxhash
)

set(CIETO_API_SRC
    src/api/cieto.c
)

set(CIETO_RUNTIME_SRC
    ${CIETO_API_SRC}
    ${CORE_SRC}
    ${VM_SRC}
    ${COMPILER_SRC}
    ${STD_SRC}
)

add_compile_options(
    $<$<CONFIG:Debug>:-g>
    $<$<CONFIG:Debug>:-O0>
    $<$<CONFIG:Release>:-O3>
)

add_library(libcieto STATIC
    ${CIETO_RUNTIME_SRC}
)

# Include only the xxHash routines used by strings and tables in the static library.
target_compile_definitions(libcieto PRIVATE XXH_INLINE_ALL)

target_include_directories(libcieto
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    PRIVATE
        ${CIETO_INTERNAL_INCLUDE_DIRS}
)

set_target_properties(libcieto PROPERTIES
    OUTPUT_NAME cieto
)

target_link_libraries(libcieto
    PRIVATE
        m
)

if(NOT WIN32)
    find_package(Threads REQUIRED)
    target_link_libraries(libcieto PRIVATE Threads::Threads)
endif()

add_executable(cieto
    ${CMD_SRC}
)

target_include_directories(cieto
    PRIVATE
        ${CIETO_INTERNAL_INCLUDE_DIRS}
)

target_link_libraries(cieto
    PRIVATE
        libcieto
)

if(NOT WIN32)
    add_library(linenoise_lib STATIC
        vendor/linenoise/linenoise.c
    )

    target_include_directories(linenoise_lib
        PUBLIC
            vendor/linenoise
    )

    target_compile_definitions(cieto
        PRIVATE
            USE_LINENOISE
    )

    target_link_libraries(cieto
        PRIVATE
            linenoise_lib
    )
endif()

add_executable(cieto_embed_basic
    examples/embedding/basic.c
)

target_link_libraries(cieto_embed_basic
    PRIVATE
        libcieto
)

add_executable(cieto_embed_exit_policy
    tests/embedding_exit_policy.c
)

target_link_libraries(cieto_embed_exit_policy
    PRIVATE
        libcieto
)

add_executable(cieto_embed_native_function
    tests/embedding_native_function.c
)

target_link_libraries(cieto_embed_native_function
    PRIVATE
        libcieto
)

add_executable(cieto_embed_output_callback
    tests/embedding_output_callback.c
)

target_link_libraries(cieto_embed_output_callback
    PRIVATE
        libcieto
)

add_executable(cieto_embed_call_script
    tests/embedding_call_script.c
)

target_link_libraries(cieto_embed_call_script
    PRIVATE
        libcieto
)

add_executable(cieto_frontend_tests
    tests/frontend.c
)

target_include_directories(cieto_frontend_tests
    PRIVATE
        ${CIETO_INTERNAL_INCLUDE_DIRS}
)

target_link_libraries(cieto_frontend_tests
    PRIVATE
        libcieto
)

add_executable(cieto_runtime_json_tests
    tests/runtime_json.c
)

target_link_libraries(cieto_runtime_json_tests
    PRIVATE
        libcieto
)

add_executable(cieto_runtime_numeric_tests
    tests/runtime_numeric.c
)

target_link_libraries(cieto_runtime_numeric_tests
    PRIVATE
        libcieto
)

add_executable(cieto_runtime_oop_tests
    tests/runtime_oop.c
)

target_link_libraries(cieto_runtime_oop_tests
    PRIVATE
        libcieto
)

add_executable(cieto_runtime_fs_tests
    tests/runtime_fs.c
)

target_link_libraries(cieto_runtime_fs_tests
    PRIVATE
        libcieto
)

include(CTest)

if(BUILD_TESTING)
    add_executable(cieto_process_stdio_child
        tests/process_stdio_child.c
    )

    add_executable(cieto_process_closed_stdio_parent
        tests/process_closed_stdio_parent.c
    )

    file(GLOB CIETO_SCRIPT_TESTS
        CONFIGURE_DEPENDS
        "${CMAKE_SOURCE_DIR}/tests/test_*.cies"
    )

    foreach(script IN LISTS CIETO_SCRIPT_TESTS)
        get_filename_component(script_name "${script}" NAME_WE)
        string(REGEX REPLACE "^test_" "" script_name "${script_name}")

        set(normal_test "cieto_script_${script_name}")
        set(no_opt_test "${normal_test}_no_opt")

        add_test(
            NAME "${normal_test}"
            COMMAND $<TARGET_FILE:cieto> "${script}"
        )
        add_test(
            NAME "${no_opt_test}"
            COMMAND $<TARGET_FILE:cieto> --no-opt "${script}"
        )

        set_tests_properties("${normal_test}" "${no_opt_test}" PROPERTIES
            ENVIRONMENT
                "CIETO_EXEC=$<TARGET_FILE:cieto>;CIETO_PROCESS_STDIO_CHILD=$<TARGET_FILE:cieto_process_stdio_child>"
            TIMEOUT 60
            WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/tests"
        )
    endforeach()

    # The optimized and unoptimized filesystem tests use the same fixture names.
    foreach(fs_test IN ITEMS cieto_script_std_fs cieto_script_std_fs_no_opt)
        file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/${fs_test}")
        set_tests_properties("${fs_test}" PROPERTIES
            WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/${fs_test}"
        )
    endforeach()

    foreach(no_opt IN ITEMS OFF ON)
        if(no_opt)
            set(stdio_modes_test cieto_process_stdio_modes_behavior_no_opt)
        else()
            set(stdio_modes_test cieto_process_stdio_modes_behavior)
        endif()

        add_test(
            NAME "${stdio_modes_test}"
            COMMAND
                "${CMAKE_COMMAND}"
                "-DCIETO=$<TARGET_FILE:cieto>"
                "-DCHILD=$<TARGET_FILE:cieto_process_stdio_child>"
                "-DSCRIPT=${CMAKE_SOURCE_DIR}/tests/process_stdio_modes_behavior.cies"
                "-DWORKING_DIRECTORY=${CMAKE_SOURCE_DIR}/tests"
                "-DNO_OPT=${no_opt}"
                -P "${CMAKE_SOURCE_DIR}/tests/process_stdio_modes_behavior.cmake"
        )
        set_tests_properties("${stdio_modes_test}" PROPERTIES TIMEOUT 60)
    endforeach()

    add_test(
        NAME cieto_process_closed_stdio
        COMMAND
            $<TARGET_FILE:cieto_process_closed_stdio_parent>
            $<TARGET_FILE:cieto>
            "${CMAKE_SOURCE_DIR}/tests/process_closed_stdio.cies"
            $<TARGET_FILE:cieto_process_stdio_child>
    )
    set_tests_properties(cieto_process_closed_stdio PROPERTIES TIMEOUT 60)

    add_test(
        NAME cieto_dump_no_opt
        COMMAND $<TARGET_FILE:cieto> --no-opt --dump "${CMAKE_SOURCE_DIR}/tests/test_constant_folding.cies"
    )

    add_test(
        NAME cieto_benchmark_smoke
        COMMAND $<TARGET_FILE:cieto> "${CMAKE_SOURCE_DIR}/benchmarks/smoke.cies" --smoke
    )

    add_test(
        NAME cieto_benchmark_smoke_no_opt
        COMMAND $<TARGET_FILE:cieto> --no-opt "${CMAKE_SOURCE_DIR}/benchmarks/smoke.cies" --smoke
    )

    set_tests_properties(cieto_benchmark_smoke cieto_benchmark_smoke_no_opt PROPERTIES
        TIMEOUT 30
    )

    add_test(
        NAME cieto_embedding_basic
        COMMAND $<TARGET_FILE:cieto_embed_basic>
    )

    add_test(
        NAME cieto_embedding_exit_policy
        COMMAND $<TARGET_FILE:cieto_embed_exit_policy>
    )

    add_test(
        NAME cieto_embedding_native_function
        COMMAND $<TARGET_FILE:cieto_embed_native_function>
    )

    add_test(
        NAME cieto_embedding_call_script
        COMMAND $<TARGET_FILE:cieto_embed_call_script>
    )

    add_test(
        NAME cieto_embedding_output_callback
        COMMAND $<TARGET_FILE:cieto_embed_output_callback>
    )

    add_test(
        NAME cieto_frontend
        COMMAND $<TARGET_FILE:cieto_frontend_tests>
    )

    add_test(
        NAME cieto_runtime_fs
        COMMAND $<TARGET_FILE:cieto_runtime_fs_tests>
    )

    add_test(
        NAME cieto_runtime_json
        COMMAND $<TARGET_FILE:cieto_runtime_json_tests>
    )

    add_test(
        NAME cieto_runtime_numeric
        COMMAND $<TARGET_FILE:cieto_runtime_numeric_tests>
    )

    add_test(
        NAME cieto_runtime_oop
        COMMAND $<TARGET_FILE:cieto_runtime_oop_tests>
    )
endif()

add_custom_target(check
    COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure
    DEPENDS
        cieto
        cieto_embed_basic
        cieto_embed_exit_policy
        cieto_embed_native_function
        cieto_embed_call_script
        cieto_embed_output_callback
        cieto_frontend_tests
        cieto_runtime_fs_tests
        cieto_runtime_json_tests
        cieto_runtime_numeric_tests
        cieto_runtime_oop_tests
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
)

if(BUILD_TESTING)
    add_dependencies(check cieto_process_stdio_child)
    add_dependencies(check cieto_process_closed_stdio_parent)
endif()

install(TARGETS cieto libcieto
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
)

install(FILES include/cieto.h
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

install(FILES README.md LICENSE
    DESTINATION ${CMAKE_INSTALL_DOCDIR}
)

install(FILES docs/manual.md
    DESTINATION ${CMAKE_INSTALL_DOCDIR}/docs
)

install(FILES
    docs/assets/cieto.svg
    docs/assets/cieto-dark.svg
    docs/assets/cieto-horizontal.svg
    docs/assets/cieto-horizontal-dark.svg
    DESTINATION ${CMAKE_INSTALL_DOCDIR}/docs/assets
)

install(DIRECTORY examples/
    DESTINATION ${CMAKE_INSTALL_DOCDIR}/examples
    FILES_MATCHING
        PATTERN "*.cies"
        PATTERN "*.c"
        PATTERN "README.md"
        PATTERN "data/sample.txt"
        PATTERN "external-cmake/CMakeLists.txt"
)

set(CPACK_GENERATOR "ZIP")
set(CPACK_PACKAGE_CHECKSUM "SHA256")
include(CPack)

message(STATUS "Project 'Cieto' configured to use C Compiler: ${CMAKE_C_COMPILER}")
