cmake_minimum_required(VERSION 3.25)
project(AugmentDebugReader LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(LLVM 19.1 REQUIRED CONFIG)
find_package(Threads REQUIRED)

add_executable(augment-debug-reader
    main.cpp
    pdb.cpp
    walk.cpp
    replay.cpp
    text_rules.cpp
)

set_target_properties(augment-debug-reader PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}>"
)

target_include_directories(augment-debug-reader SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
target_compile_definitions(augment-debug-reader PRIVATE ${LLVM_DEFINITIONS})
if(NOT LLVM_ENABLE_RTTI)
    target_compile_options(augment-debug-reader PRIVATE -fno-rtti)
endif()

if(LLVM_LINK_LLVM_DYLIB)
    target_link_libraries(augment-debug-reader PRIVATE LLVM)
else()
    llvm_map_components_to_libnames(_llvm_libs DebugInfoDWARF DebugInfoPDB DebugInfoCodeView Object Support BinaryFormat)
    target_link_libraries(augment-debug-reader PRIVATE ${_llvm_libs})
endif()
target_link_libraries(augment-debug-reader PRIVATE Threads::Threads)
