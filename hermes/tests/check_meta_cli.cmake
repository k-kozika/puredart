file(MAKE_DIRECTORY "${WORK}")
set(header "${WORK}/counter_meta.h")
execute_process(COMMAND "${TOOL}" "${FIXTURE}" --emit "${header}"
    --function-name update --alias updater --string-value +1 --alias title
    RESULT_VARIABLE status ERROR_VARIABLE error)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "metadata emission failed: ${error}")
endif()
file(SHA256 "${header}" expected)
foreach(mode IN ITEMS reserved duplicate missing)
    if(mode STREQUAL "reserved")
        set(arguments --function 1 --alias bytes)
    elseif(mode STREQUAL "duplicate")
        set(arguments --function-name update --alias same --string-value +1 --alias same)
    else()
        set(arguments --function-name MissingFunction --alias missing)
    endif()
    execute_process(COMMAND "${TOOL}" "${FIXTURE}" --emit "${header}" ${arguments}
        RESULT_VARIABLE status OUTPUT_QUIET ERROR_QUIET)
    file(SHA256 "${header}" actual)
    if(status EQUAL 0 OR NOT expected STREQUAL actual)
        message(FATAL_ERROR "${mode} must fail without truncating existing metadata")
    endif()
endforeach()
foreach(reserved_alias IN ITEMS class return and co_await __reserved _Reserved)
    execute_process(COMMAND "${TOOL}" "${FIXTURE}" --emit "${header}"
        --function 1 --alias ${reserved_alias}
        RESULT_VARIABLE status OUTPUT_QUIET ERROR_QUIET)
    file(SHA256 "${header}" actual)
    if(status EQUAL 0 OR NOT expected STREQUAL actual)
        message(FATAL_ERROR "C++ reserved alias ${reserved_alias} must fail without truncating existing metadata")
    endif()
endforeach()
file(SIZE "${FIXTURE}" size)
execute_process(COMMAND "${CXX}" -std=c++17 "-I${INCLUDE}" "-I${WORK}"
    "-DEXPECTED_BYTES=${size}" -fsyntax-only "${CMAKE_CURRENT_LIST_DIR}/meta_consumer.cpp"
    RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE error)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "generated metadata cannot compile: ${out}\n${error}")
endif()
set(metadata_header "${WORK}/meta_only.h")
execute_process(COMMAND "${TOOL}" "${FIXTURE}" --emit-metadata "${metadata_header}"
    --function-name update --alias updater --string-value +1 --alias title
    RESULT_VARIABLE status ERROR_VARIABLE error)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "metadata-only emission failed: ${error}")
endif()
file(SHA256 "${metadata_header}" metadata_expected)
foreach(reserved IN ITEMS metadata digest offsets sizes returns properties functions
        strings string_data class return __reserved _Reserved)
    execute_process(COMMAND "${TOOL}" "${FIXTURE}" --emit-metadata "${metadata_header}"
        --function-name update --alias updater --string-value +1 --alias ${reserved}
        RESULT_VARIABLE status OUTPUT_QUIET ERROR_QUIET)
    file(SHA256 "${metadata_header}" metadata_actual)
    if(status EQUAL 0 OR NOT metadata_expected STREQUAL metadata_actual)
        message(FATAL_ERROR "metadata alias ${reserved} must fail without truncating existing metadata")
    endif()
endforeach()
set(unicode_header "${WORK}/unicode_meta.h")
execute_process(COMMAND "${TOOL}" "${FIXTURE}" --emit-metadata "${unicode_header}"
    --function-name update --alias updater --string-value "🐘日本" --alias unicode
    RESULT_VARIABLE status ERROR_VARIABLE error)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "unicode metadata emission failed: ${error}")
endif()
execute_process(COMMAND "${CXX}" -std=c++17 "-I${INCLUDE}" "-I${WORK}"
    "${CMAKE_CURRENT_LIST_DIR}/unicode_consumer.cpp"
    "${LIBRARY}" -o "${WORK}/unicode_consumer"
    RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE error)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "generated unicode metadata cannot compile: ${out}\n${error}")
endif()
execute_process(COMMAND "${WORK}/unicode_consumer" RESULT_VARIABLE status)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "generated unicode metadata does not preserve UTF-8 bytes")
endif()
file(READ "${metadata_header}" metadata_text)
string(FIND "${metadata_text}" "uint8_t bytes" embedded)
if(NOT embedded EQUAL -1)
    message(FATAL_ERROR "metadata-only header must not embed the HBC bytes")
endif()
execute_process(COMMAND "${CXX}" -std=c++17 "-I${INCLUDE}" "-I${WORK}"
    "${CMAKE_CURRENT_LIST_DIR}/metadata_consumer.cpp"
    "${LIBRARY}" -o "${WORK}/metadata_consumer"
    RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE error)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "generated metadata-only header cannot compile: ${out}\n${error}")
endif()
execute_process(COMMAND "${WORK}/metadata_consumer" RESULT_VARIABLE status)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "metadata-only consumer failed")
endif()
set(property_header "${WORK}/meta_properties.h")
execute_process(COMMAND "${TOOL}" "${FIXTURE}" --emit-metadata "${property_header}"
    --properties --function-name update --alias updater
    RESULT_VARIABLE status ERROR_VARIABLE error)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "metadata property emission failed: ${error}")
endif()
file(READ "${property_header}" property_text)
string(FIND "${property_text}" "m.properties_complete = 1" complete)
if(complete EQUAL -1)
    message(FATAL_ERROR "property metadata header must mark the layout complete")
endif()
