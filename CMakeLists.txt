cmake_minimum_required(VERSION 3.16)
set(MOSAICO_UTILS_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../submodule/esp-mosaico-utils")
set(MOSAICO_BSP_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../submodule/esp-mosaico-bsp")
if(NOT SDKCONFIG)
    set(SDKCONFIG "${CMAKE_BINARY_DIR}/sdkconfig")
endif()
if(NOT SDKCONFIG_DEFAULTS)
    set(SDKCONFIG_DEFAULTS "sdkconfig.defaults;sdkconfig.application.defaults")
endif()
include("${MOSAICO_UTILS_ROOT}/mosaico-tools/cmake/gsp_compiler.cmake")
list(APPEND EXTRA_COMPONENT_DIRS
    "${MOSAICO_UTILS_ROOT}/mosaico-tools/components/esp_mosaico_app_recovery"
    "${MOSAICO_UTILS_ROOT}/mosaico-tools/components/esp_mosaico_gsp_bundle"
    "${MOSAICO_UTILS_ROOT}/mosaico-tools/components/esp_mosaico_gsp_iris")
include("${MOSAICO_UTILS_ROOT}/mosaico-tools/cmake/mosaico_idf_project.cmake")

if(CMAKE_CXX_COMPILER MATCHES "riscv32-esp-elf")
    set(_riscv_toolchain_cxx "${CMAKE_CXX_COMPILER}")
else()
    find_program(_riscv_toolchain_cxx NAMES riscv32-esp-elf-g++)
endif()

if(_riscv_toolchain_cxx)
    get_filename_component(_riscv_toolchain_bin "${_riscv_toolchain_cxx}" DIRECTORY)
    get_filename_component(_riscv_toolchain_root "${_riscv_toolchain_bin}" DIRECTORY)
    execute_process(
        COMMAND "${_riscv_toolchain_cxx}" -dumpversion
        OUTPUT_VARIABLE _riscv_toolchain_version
        OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE _riscv_toolchain_version_result)
    if(_riscv_toolchain_version_result EQUAL 0)
        set(_picolibc_cxx_fallback
            "${_riscv_toolchain_root}/picolibc/riscv32-esp-elf/include/c++/${_riscv_toolchain_version}/riscv32-esp-elf")
        if(EXISTS "${_picolibc_cxx_fallback}/bits/error_constants.h")
            # Keep ABI-specific headers first; this supplies only missing generic headers.
            idf_build_set_property(CXX_COMPILE_OPTIONS
                "-idirafter;${_picolibc_cxx_fallback}" APPEND)
            message(STATUS "Using Picolibc generic C++ headers as a fallback")
        endif()
    endif()
endif()

project(Moon_Watch VERSION 1.0.0)
include("${MOSAICO_UTILS_ROOT}/mosaico-tools/cmake/system_update.cmake")
