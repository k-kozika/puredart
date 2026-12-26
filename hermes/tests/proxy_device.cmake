# Include from an Android CMake project with the matching Hermes headers and ELF.
add_library(purehermes_proxy_vm SHARED IMPORTED)
set_target_properties(purehermes_proxy_vm PROPERTIES IMPORTED_LOCATION "${HERMES_VM}")

option(PUREHERMES_PROXY_TEST_JNI "Build a JNI library for the public Proxy test" OFF)
set(proxy_test_source "${CMAKE_CURRENT_LIST_DIR}/proxy_device.cpp")
if(PUREHERMES_PROXY_TEST_JNI)
    add_library(purehermes_proxy_device SHARED "${proxy_test_source}")
    target_compile_definitions(purehermes_proxy_device PRIVATE PUREHERMES_PROXY_TEST_JNI)
    set_target_properties(purehermes_proxy_device PROPERTIES OUTPUT_NAME test)
else()
    add_executable(purehermes_proxy_device "${proxy_test_source}")
endif()
target_compile_features(purehermes_proxy_device PRIVATE cxx_std_17)
target_include_directories(purehermes_proxy_device PRIVATE
    ${HERMES_JSI_INCLUDE} "${HERMES_SOURCE}/API" "${HERMES_SOURCE}/API/jsi"
    "${HERMES_SOURCE}/include" "${HERMES_SOURCE}/public")
target_link_libraries(purehermes_proxy_device PRIVATE purehermes_proxy_vm ${HERMES_JSI_LIBRARY})
target_link_options(purehermes_proxy_device PRIVATE -Wl,-z,max-page-size=16384)
