# Include from a CMake project after add_subdirectory'ing the repository.
# HERMES_SOURCE is the pinned source root and HERMES_VM is the adapted ELF.
add_library(purehermes_interpreter_vm SHARED IMPORTED)
set_target_properties(purehermes_interpreter_vm PROPERTIES IMPORTED_LOCATION "${HERMES_VM}")

add_library(purehermes_interpreter_device SHARED "${CMAKE_CURRENT_LIST_DIR}/interpreter_device.cpp")
set_target_properties(purehermes_interpreter_device PROPERTIES OUTPUT_NAME test)
target_include_directories(purehermes_interpreter_device PRIVATE
    "${HERMES_SOURCE}/API" "${HERMES_SOURCE}/API/jsi" "${HERMES_SOURCE}/public")
target_link_libraries(purehermes_interpreter_device PRIVATE purehermes::core purehermes_interpreter_vm)
target_link_options(purehermes_interpreter_device PRIVATE -Wl,-z,max-page-size=16384)
