
cmake_minimum_required(VERSION 3.13)

# Project name.
project(interchiplet LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
option(BUILD_DISTRIBUTED "Build optional distributed single-stage executable" OFF)

# Third-party library
add_subdirectory(thirdparty/yaml-cpp)
add_subdirectory(thirdparty/CLI11)
add_subdirectory(thirdparty/spdlog)

# Parameter set.
set(EXECUTABLE_OUTPUT_PATH ${PROJECT_SOURCE_DIR}/bin)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${PROJECT_SOURCE_DIR}/lib)
include_directories(includes)

# Import library
# find cppzmq wrapper, installed by make of cppzmq
find_package(Boost REQUIRED COMPONENTS
    system
    filesystem
    program_options
)

# Static library: interchiplet_c
add_library(interchiplet_c STATIC
    srcs/apis_c.cpp)

# Static library: interchiplet_cu
# add_library(interchiplet_cu STATIC
#     srcs/apis_cu.cu)

# Executable: interchiplet
add_executable(interchiplet srcs/interchiplet.cpp
                            srcs/cmd_handler.cpp
                            srcs/hier_sync_tree.cpp
                            srcs/gm_runtime.cpp)
target_include_directories(interchiplet PUBLIC thirdparty/CLI11/include)
target_include_directories(interchiplet PUBLIC thirdparty/spdlog/include)
target_compile_options(interchiplet PUBLIC "-pthread")
target_link_options(interchiplet PUBLIC "-pthread")
target_link_libraries(interchiplet ${Boost_LIBRARIES})
target_link_libraries(interchiplet yaml-cpp::yaml-cpp) # The library or executable that require yaml-cpp library

# =====================================================
# NEW: Distributed multi-machine executable
# =====================================================
# Requires ZeroMQ (libzmq) and cppzmq headers.
#
# Install on Ubuntu/Debian:
#   sudo apt-get install libzmq3-dev
#
# Install cppzmq (header-only):
#   git clone https://github.com/zeromq/cppzmq.git
#   cd cppzmq && mkdir build && cd build
#   cmake .. && sudo make install
# =====================================================

find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(ZMQ QUIET libzmq)
endif()

# Fallback: try find_library
if(NOT ZMQ_FOUND)
    find_library(ZMQ_LIB zmq)
    find_path(ZMQ_INC zmq.hpp)
    if(ZMQ_LIB)
        set(ZMQ_FOUND TRUE)
        set(ZMQ_LIBRARIES ${ZMQ_LIB})
        set(ZMQ_INCLUDE_DIRS ${ZMQ_INC})
    endif()
endif()

find_package(cppzmq QUIET)

find_path(CPPZMQ_INCLUDE_DIR zmq.hpp HINTS ${ZMQ_INCLUDE_DIRS})
if(BUILD_DISTRIBUTED AND (NOT ZMQ_FOUND OR NOT CPPZMQ_INCLUDE_DIR))
    message(FATAL_ERROR "Distributed target requires libzmq and zmq.hpp (Ubuntu: libzmq3-dev; newer releases also cppzmq-dev)")
endif()
if(BUILD_DISTRIBUTED AND ZMQ_FOUND AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/srcs/interchiplet_distributed.cpp")
    message(STATUS "Found ZeroMQ: ${ZMQ_LIBRARIES}")

    add_executable(interchiplet_distributed
        srcs/interchiplet_distributed.cpp
        srcs/cmd_handler.cpp
        srcs/hier_sync_tree.cpp
        srcs/gm_runtime.cpp)

    target_include_directories(interchiplet_distributed PUBLIC thirdparty/CLI11/include)
    target_include_directories(interchiplet_distributed PUBLIC thirdparty/spdlog/include)
    target_compile_definitions(interchiplet_distributed PRIVATE INTERCHIPLET_DISTRIBUTED=1)
    target_compile_options(interchiplet_distributed PUBLIC "-pthread")
    target_link_options(interchiplet_distributed PUBLIC "-pthread")
    target_link_libraries(interchiplet_distributed ${Boost_LIBRARIES})
    target_link_libraries(interchiplet_distributed yaml-cpp::yaml-cpp)

    target_include_directories(interchiplet_distributed PUBLIC ${CPPZMQ_INCLUDE_DIR})
    # Link ZeroMQ
    if(ZMQ_INCLUDE_DIRS)
        target_include_directories(interchiplet_distributed PUBLIC ${ZMQ_INCLUDE_DIRS})
    endif()
    target_link_libraries(interchiplet_distributed ${ZMQ_LIBRARIES})

    # If cppzmq found via cmake, use it; otherwise assume zmq.hpp is in include path
    if(cppzmq_FOUND)
        target_link_libraries(interchiplet_distributed cppzmq)
    endif()

    # C++17 for structured bindings, etc.
    target_compile_features(interchiplet_distributed PUBLIC cxx_std_17)

    message(STATUS "interchiplet_distributed target ENABLED")
else()
    message(STATUS "Optional distributed executable disabled (BUILD_DISTRIBUTED/source/dependencies).")
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(test_gm_runtime ../tests/ae/test_gm_runtime.cpp srcs/gm_runtime.cpp)
    target_include_directories(test_gm_runtime PRIVATE thirdparty/spdlog/include)
    target_compile_options(test_gm_runtime PRIVATE -pthread)
    target_link_libraries(test_gm_runtime PRIVATE pthread)
    add_test(NAME gm_runtime COMMAND test_gm_runtime)
    add_executable(test_tree_locality ../tests/ae/test_tree_locality.cpp srcs/hier_sync_tree.cpp srcs/gm_runtime.cpp)
    target_include_directories(test_tree_locality PRIVATE thirdparty/spdlog/include)
    target_compile_options(test_tree_locality PRIVATE -pthread)
    target_link_libraries(test_tree_locality PRIVATE pthread)
    add_test(NAME tree_locality COMMAND test_tree_locality)
    add_executable(test_delay_order ../tests/ae/test_delay_order.cpp)
    target_include_directories(test_delay_order PRIVATE thirdparty/spdlog/include)
    add_test(NAME delay_order COMMAND test_delay_order)
    set_tests_properties(tree_locality PROPERTIES TIMEOUT 20)
    set_tests_properties(gm_runtime PROPERTIES TIMEOUT 20)
endif()
