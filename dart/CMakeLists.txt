cmake_minimum_required(VERSION 3.22)
project(puredart VERSION 0.1.0 LANGUAGES C CXX)

option(PUREDART_BUILD_TESTS "Build puredart host unit tests" ${PROJECT_IS_TOP_LEVEL})
option(PUREDART_ENABLE_RUNTIME_HOOKS "Build the Dart AOT hook adapter" ON)

if(PUREDART_ENABLE_RUNTIME_HOOKS)
    set(PUREDART_HOOK_CAPACITY 64 CACHE STRING "Number of Dart AOT hooks (1–128)")
    if(NOT PUREDART_HOOK_CAPACITY MATCHES "^[1-9][0-9]?[0-9]?$" OR PUREDART_HOOK_CAPACITY GREATER 128)
        message(FATAL_ERROR "PUREDART_HOOK_CAPACITY must be an integer from 1 to 128")
    endif()
    set(PUREDART_HOOK_SLOT_LIST "")
    math(EXPR PUREDART_LAST_SLOT "${PUREDART_HOOK_CAPACITY} - 1")
    foreach(slot RANGE ${PUREDART_LAST_SLOT})
        string(APPEND PUREDART_HOOK_SLOT_LIST "PUREDART_HOOK_SLOT(${slot})\n")
    endforeach()
    configure_file(src/hook_slots.inc.in generated/hook_slots.inc @ONLY)
endif()

set(PUREDART_SOURCES
    src/collections.cpp
    src/fields.cpp
    src/meta.cpp
    src/vm.cpp
)

if(PUREDART_ENABLE_RUNTIME_HOOKS)
    list(APPEND PUREDART_SOURCES
        src/bootstrap.cpp
        src/hook.cpp
        src/puredart.cpp
    )
endif()

if(ANDROID AND PUREDART_ENABLE_RUNTIME_HOOKS AND
   CMAKE_ANDROID_ARCH_ABI STREQUAL "arm64-v8a")
    enable_language(ASM)
    list(APPEND PUREDART_SOURCES src/hook_arm64.S)
endif()

if(PUREDART_ENABLE_RUNTIME_HOOKS AND NOT TARGET purenative::core)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../native"
                     "${CMAKE_CURRENT_BINARY_DIR}/native")
endif()

# Include dependency tests in discovery when dart/ is the top-level project.
if(NOT ANDROID AND (PUREDART_BUILD_TESTS OR PURENATIVE_BUILD_TESTS))
    enable_testing()
endif()

add_library(puredart_core STATIC ${PUREDART_SOURCES})
add_library(puredart::core ALIAS puredart_core)

target_compile_features(puredart_core PUBLIC cxx_std_17)
target_include_directories(puredart_core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/third_party/blutter/blutter/src>
        $<INSTALL_INTERFACE:include>
)
set_target_properties(puredart_core PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

if(PUREDART_ENABLE_RUNTIME_HOOKS)
    target_link_libraries(puredart_core PRIVATE purenative::core)
    target_include_directories(puredart_core PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
endif()

if(ANDROID)
    if(NOT CMAKE_ANDROID_ARCH_ABI STREQUAL "arm64-v8a")
        message(STATUS "puredart: runtime hooks are disabled for ${CMAKE_ANDROID_ARCH_ABI}")
    endif()
    target_link_libraries(puredart_core PRIVATE android dl log)
    if(CMAKE_ANDROID_ARCH_ABI STREQUAL "arm64-v8a")
        # Dart AOT does not maintain Android's x18 shadow-call-stack register.
        # Propagate the opt-out because std::function's callback invoker is
        # instantiated in the consuming target, not in puredart_core.
        target_compile_options(puredart_core
            PUBLIC -fno-sanitize=shadow-call-stack -mbranch-protection=standard)
    endif()
endif()

include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/puredart.cmake)

if(PUREDART_BUILD_TESTS AND NOT ANDROID)
    find_package(Threads REQUIRED)
    if(PUREDART_ENABLE_RUNTIME_HOOKS)
        target_compile_definitions(puredart_core PRIVATE PUREDART_TESTING)
    endif()
    add_executable(puredart_tests tests/meta_fixture.cpp tests/puredart_tests.cpp)
    if(PUREDART_ENABLE_RUNTIME_HOOKS)
        target_compile_definitions(puredart_tests PRIVATE PUREDART_TESTING)
        target_include_directories(puredart_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    endif()
    target_link_libraries(puredart_tests PRIVATE puredart::core Threads::Threads)
    add_test(NAME puredart_tests COMMAND puredart_tests)
    add_executable(puredart_field_tests tests/meta_fixture.cpp tests/field_tests.cpp)
    target_link_libraries(puredart_field_tests PRIVATE puredart::core)
    add_test(NAME puredart_field_tests COMMAND puredart_field_tests)
    add_executable(puredart_collection_tests tests/meta_fixture.cpp tests/collection_tests.cpp)
    target_link_libraries(puredart_collection_tests PRIVATE puredart::core)
    add_test(NAME puredart_collection_tests COMMAND puredart_collection_tests)
    add_executable(puredart_stale_metadata tests/meta_fixture.cpp tests/stale_metadata.cpp)
    target_compile_definitions(puredart_stale_metadata PRIVATE PURE_TEST_STALE_METADATA)
    target_link_libraries(puredart_stale_metadata PRIVATE puredart::core)
    add_test(NAME puredart_stale_metadata COMMAND puredart_stale_metadata)

    add_executable(puredart_layout_generator tests/layout_generator.cpp)
    target_compile_features(puredart_layout_generator PRIVATE cxx_std_20)
    set(generated_layout_dir "${CMAKE_CURRENT_BINARY_DIR}/generated-layout")
    set(generated_layout_header "${generated_layout_dir}/puredart_layout.h")
    add_custom_command(
        OUTPUT "${generated_layout_header}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${generated_layout_dir}"
        COMMAND $<TARGET_FILE:puredart_layout_generator> "${generated_layout_header}"
        DEPENDS puredart_layout_generator tests/layout_generator.cpp
                tools/blutter/layout_writer.inc)
    add_custom_target(puredart_generated_layout_header
        DEPENDS "${generated_layout_header}")
    add_executable(puredart_generated_layout_tests
        tests/meta_fixture.cpp tests/layout_consumer.cpp)
    add_dependencies(puredart_generated_layout_tests puredart_generated_layout_header)
    target_include_directories(puredart_generated_layout_tests PRIVATE "${generated_layout_dir}")
    target_link_libraries(puredart_generated_layout_tests PRIVATE puredart::core)
    add_test(NAME puredart_generated_layout_tests COMMAND puredart_generated_layout_tests)

    add_test(NAME puredart_consumer_builds
        COMMAND ${CMAKE_COMMAND}
            "-DREPOSITORY=${CMAKE_CURRENT_SOURCE_DIR}/.."
            "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/consumer-builds"
            "-DGENERATOR=${CMAKE_GENERATOR}"
            "-DCXX=${CMAKE_CXX_COMPILER}"
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_consumers.cmake)

    find_program(PUREDART_CLANG NAMES clang)
    find_program(PUREDART_LLVM_READELF NAMES llvm-readelf)
    find_program(PUREDART_LLVM_OBJDUMP NAMES llvm-objdump)
    if(PUREDART_ENABLE_RUNTIME_HOOKS AND PUREDART_CLANG AND PUREDART_LLVM_READELF AND PUREDART_LLVM_OBJDUMP)
        add_test(NAME puredart_arm64_cfi
            COMMAND ${CMAKE_COMMAND}
                -DCLANG=${PUREDART_CLANG}
                -DLLVM_READELF=${PUREDART_LLVM_READELF}
                -DLLVM_OBJDUMP=${PUREDART_LLVM_OBJDUMP}
                -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/src/hook_arm64.S
                -DINCLUDE=${CMAKE_CURRENT_BINARY_DIR}/generated
                -DCAPACITY=${PUREDART_HOOK_CAPACITY}
                -DOBJECT=${CMAKE_CURRENT_BINARY_DIR}/hook_arm64_cfi_test.o
                -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_arm64_cfi.cmake)
        add_test(NAME puredart_arm64_scs_guard
            COMMAND ${CMAKE_COMMAND}
                -DCLANG=${PUREDART_CLANG}
                -DINCLUDE=${CMAKE_CURRENT_SOURCE_DIR}/include
                -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_arm64_scs_guard.cmake)
    endif()
endif()

option(PUREDART_BUILD_DEVICE_TESTS "Build the Android ARM64 runtime test executable" OFF)
if(PUREDART_BUILD_DEVICE_TESTS)
    if(NOT ANDROID OR NOT CMAKE_ANDROID_ARCH_ABI STREQUAL "arm64-v8a" OR
       NOT PUREDART_ENABLE_RUNTIME_HOOKS)
        message(FATAL_ERROR "Device tests require Android ARM64 runtime hooks")
    endif()
    add_executable(puredart_arm64_runtime_tests tests/arm64_runtime_tests.cpp
        tests/arm64_runtime_targets.S tests/meta_fixture.cpp)
    target_link_libraries(puredart_arm64_runtime_tests PRIVATE puredart::core purenative::core)
    target_compile_options(puredart_arm64_runtime_tests PRIVATE -mbranch-protection=standard)
    add_executable(puredart_arm64_field_tests tests/meta_fixture.cpp tests/field_tests.cpp)
    target_link_libraries(puredart_arm64_field_tests PRIVATE puredart::core)
    add_executable(puredart_arm64_collection_tests
        tests/meta_fixture.cpp tests/collection_tests.cpp)
    target_link_libraries(puredart_arm64_collection_tests PRIVATE puredart::core)
endif()
