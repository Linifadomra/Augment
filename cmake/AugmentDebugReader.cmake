set(AUGMENT_HOST_LLVM_DIR "" CACHE PATH "LLVMConfig.cmake directory of an LLVM 19 for the build machine, used when cross-compiling")

function(augment_debug_reader out_var)
    set(${out_var} "" PARENT_SCOPE)
    if(CMAKE_HOST_WIN32)
        return()
    endif()

    if(CMAKE_CROSSCOMPILING)
        if(NOT AUGMENT_HOST_LLVM_DIR)
            message(STATUS "augment: cross-compiling without AUGMENT_HOST_LLVM_DIR, phase2 reads debug info through the llvm tools")
            return()
        endif()
        set(_llvm_dir "${AUGMENT_HOST_LLVM_DIR}")
    else()
        find_program(_llvm_config NAMES llvm-config-19 llvm-config NO_CACHE)
        if(_llvm_config)
            execute_process(COMMAND "${_llvm_config}" --version OUTPUT_VARIABLE _llvm_version OUTPUT_STRIP_TRAILING_WHITESPACE)
            execute_process(COMMAND "${_llvm_config}" --cmakedir OUTPUT_VARIABLE _llvm_dir OUTPUT_STRIP_TRAILING_WHITESPACE)
        endif()
        if(NOT _llvm_version MATCHES "^19\\." OR NOT EXISTS "${_llvm_dir}/LLVMConfig.cmake")
            message(STATUS "augment: no LLVM 19 development files, phase2 reads debug info through the llvm tools")
            return()
        endif()
    endif()

    set(_src "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../tools/debug_reader")
    set(_build "${CMAKE_CURRENT_BINARY_DIR}/augment_debug_reader")
    set(_exe "${_build}/augment-debug-reader")

    if(NOT TARGET augment_debug_reader)
        set(_host_compiler "")
        if(NOT CMAKE_CROSSCOMPILING)
            set(_host_compiler "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}")
        endif()

        add_custom_command(
            OUTPUT "${_exe}"
            COMMAND ${CMAKE_COMMAND}
                -S "${_src}"
                -B "${_build}"
                -G "${CMAKE_GENERATOR}"
                -DCMAKE_BUILD_TYPE=Release
                "-DLLVM_DIR=${_llvm_dir}"
                ${_host_compiler}
            COMMAND ${CMAKE_COMMAND} --build "${_build}" --config Release
            DEPENDS
                "${_src}/CMakeLists.txt"
                "${_src}/main.cpp"
                "${_src}/pdb.cpp"
                "${_src}/pdb.hpp"
                "${_src}/walk.cpp"
                "${_src}/walk.hpp"
                "${_src}/replay.cpp"
                "${_src}/replay.hpp"
                "${_src}/text_rules.cpp"
                "${_src}/text_rules.hpp"
            COMMENT "augment: building augment-debug-reader"
            VERBATIM
        )
        add_custom_target(augment_debug_reader DEPENDS "${_exe}")
    endif()

    message(STATUS "augment: phase2 reads debug info with ${_exe}")
    set(${out_var} "${_exe}" PARENT_SCOPE)
endfunction()
