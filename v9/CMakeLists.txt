cmake_minimum_required(VERSION 3.24...3.31)
project(v9 LANGUAGES C CXX)

find_package(LLVM REQUIRED CONFIG HINTS /opt/homebrew/opt/llvm/lib/cmake/llvm /usr/lib/llvm-23/lib/cmake/llvm)
if(LLVM_VERSION_MAJOR LESS 23)
    message(FATAL_ERROR "v9 requires LLVM 23 or newer, found ${LLVM_PACKAGE_VERSION}")
endif()
message(STATUS "v9 uses LLVM ${LLVM_PACKAGE_VERSION} from ${LLVM_DIR}")
find_package(Clang REQUIRED CONFIG PATHS "${LLVM_DIR}/../clang" NO_DEFAULT_PATH)
find_library(CLANG_CPP_LIBRARY clang-cpp PATHS "${LLVM_LIBRARY_DIR}" NO_DEFAULT_PATH REQUIRED)
file(REAL_PATH "${CLANG_CPP_LIBRARY}" CLANG_CPP_REAL)
get_filename_component(CLANG_CPP_DIRECTORY "${CLANG_CPP_REAL}" DIRECTORY)
execute_process(COMMAND "${LLVM_TOOLS_BINARY_DIR}/clang" -print-resource-dir
                OUTPUT_VARIABLE CLANG_RESOURCES OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
file(REAL_PATH "${CLANG_RESOURCES}/include" CLANG_HEADERS)
file(RELATIVE_PATH CLANG_HEADERS_RELATIVE "${CLANG_CPP_DIRECTORY}" "${CLANG_HEADERS}")
find_library(KVSPACE_LIBRARY kvspace PATHS "${CMAKE_CURRENT_SOURCE_DIR}/../lib" NO_DEFAULT_PATH REQUIRED)
find_library(LAYOUT_LIBRARY kvlanglayout PATHS "${CMAKE_CURRENT_SOURCE_DIR}/../lib" NO_DEFAULT_PATH REQUIRED)
find_library(XVALUE_LIBRARY kvlang_xvalue PATHS "${CMAKE_CURRENT_SOURCE_DIR}/../lib" NO_DEFAULT_PATH REQUIRED)

add_library(v9_publication OBJECT src/publish.cpp)
add_executable(v9 src/main.cpp)
add_library(v9_library SHARED
    src/driver.cpp
    src/kvspace.cpp
    src/compile.cpp
    src/fusion/operations.cpp
    src/fusion/members.cpp
    src/fusion/control_flow.cpp
    src/fusion/loops.cpp
    src/llvm/clang.cpp
    src/llvm/continuations.cpp
    src/llvm/function.cpp
    src/llvm/instructions.cpp
    src/llvm/module.cpp
    src/llvm/machine.cpp
)
foreach(target IN ITEMS v9 v9_library v9_publication)
    target_compile_features(${target} PRIVATE cxx_std_23)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Werror)
    target_include_directories(${target} SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS} ${CLANG_INCLUDE_DIRS})
    target_include_directories(${target} PRIVATE include src "${CMAKE_CURRENT_BINARY_DIR}" ../build/dependencies/include
        ../kvlanglayout/include ../rwkernel ../runtimec3/rwkernellaunch "${KVSPACE_INCLUDE_DIRECTORY}")
endforeach()
target_compile_definitions(v9_library PRIVATE CLANG_HEADERS_RELATIVE="${CLANG_HEADERS_RELATIVE}"
    SYSTEM_ARCHITECTURE="${CMAKE_LIBRARY_ARCHITECTURE}")
file(GLOB_RECURSE compiler_inputs CONFIGURE_DEPENDS include/kvlang/*.h src/*.cpp src/*.hpp ../kvlanglayout/src/*.rs ../build/dependencies/include/kvlangxvalue/*.h)
list(APPEND compiler_inputs "${CMAKE_CURRENT_LIST_FILE}" "${CMAKE_CURRENT_SOURCE_DIR}/../kvlanglayout/Cargo.lock"
     "${CMAKE_CURRENT_SOURCE_DIR}/../kvlanglayout/include/kvlang/layout.h"
     "${CMAKE_CURRENT_SOURCE_DIR}/../runtimec3/rwkernellaunch/architecture.h"
     "${CMAKE_CURRENT_SOURCE_DIR}/../rwkernel/rwkernel_argument.h" "${KVSPACE_INCLUDE_DIRECTORY}/kvspace/kvspace.h")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${compiler_inputs})
set(compiler_identity "${LLVM_PACKAGE_VERSION}/${CMAKE_CXX_COMPILER_VERSION}/${CMAKE_SYSTEM_NAME}/${CMAKE_SYSTEM_VERSION}")
foreach(source IN LISTS compiler_inputs)
    file(SHA256 "${source}" digest)
    string(APPEND compiler_identity "${digest}")
endforeach()
string(SHA256 compiler_digest "${compiler_identity}")
target_compile_definitions(v9_publication PRIVATE V9_COMPILER_DIGEST="${compiler_digest}")
file(GLOB_RECURSE implementations CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../rwkernel/_*.c")
file(GLOB_RECURSE dependencies CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../rwkernel/*.h")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${implementations} ${dependencies} "${CMAKE_CURRENT_SOURCE_DIR}/../bin/rwkernellayout")
execute_process(COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/../bin/rwkernellayout" --digest ${implementations}
                OUTPUT_VARIABLE digests OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
string(REPLACE "\n" ";" digests "${digests}")
foreach(source IN LISTS implementations)
    list(POP_FRONT digests digest)
    string(REGEX REPLACE "(..)" "\\\\x\\1" digest "${digest}")
    file(RELATIVE_PATH relative "${CMAKE_CURRENT_SOURCE_DIR}/../rwkernel" "${source}")
    string(REGEX REPLACE "[.]c$" "" qualified "${relative}")
    string(APPEND entries "    {\"${qualified}\", \"${digest}\"},\n")
endforeach()
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/rwkernel_entries.h" CONTENT "${entries}")
set_target_properties(v9_publication PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(v9 PRIVATE v9_library "${LAYOUT_LIBRARY}")
target_link_libraries(v9_library PRIVATE v9_publication clang-cpp LLVM ${CMAKE_DL_LIBS} "${KVSPACE_LIBRARY}" "${XVALUE_LIBRARY}" "${LAYOUT_LIBRARY}")
if(APPLE)
    target_link_options(v9_library PRIVATE -Wl,-dead_strip -Wl,-dead_strip_dylibs)
endif()
set(loader_path "$<IF:$<PLATFORM_ID:Darwin>,@loader_path,$ORIGIN>")
set_target_properties(v9_library PROPERTIES OUTPUT_NAME v9 INSTALL_RPATH "${loader_path}" VISIBILITY_INLINES_HIDDEN ON)
set_target_properties(v9 PROPERTIES INSTALL_RPATH "${loader_path}/../lib")
install(TARGETS v9 v9_library RUNTIME DESTINATION bin COMPONENT Runtime LIBRARY DESTINATION lib COMPONENT Runtime)
install(FILES include/kvlang/v9.h ../kvlanglayout/include/kvlang/layout.h DESTINATION include/kvlang COMPONENT Development)
