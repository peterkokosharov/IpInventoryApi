cmake_minimum_required(VERSION 3.16)

project(IPInventoryApi LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

include(FetchContent)
set(FETCHCONTENT_QUIET OFF)

# ---------------------------------------------------------------
# Threads
# ---------------------------------------------------------------
find_package(Threads REQUIRED)

# ---------------------------------------------------------------
# Standalone asio: system package first, pinned download as fallback
# ---------------------------------------------------------------
find_path(ASIO_INCLUDE_DIR asio.hpp)
if(NOT ASIO_INCLUDE_DIR)
    FetchContent_Declare(asio
        URL https://github.com/chriskohlhoff/asio/archive/refs/tags/asio-1-28-2.tar.gz
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_MakeAvailable(asio)
    set(ASIO_INCLUDE_DIR "${asio_SOURCE_DIR}/asio/include")
endif()

# ---------------------------------------------------------------
# Crow (header-only, pinned release). Its own CMake is not used
# (SOURCE_SUBDIR points to a directory that does not exist), only
# the headers are added to the include path.
# ---------------------------------------------------------------
FetchContent_Declare(crow
    URL https://github.com/CrowCpp/Crow/archive/refs/tags/v1.2.0.tar.gz
    SOURCE_SUBDIR no-cmake-here
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(crow)

# ---------------------------------------------------------------
# SQLite3
# ---------------------------------------------------------------
find_package(SQLite3 REQUIRED)

# ---------------------------------------------------------------
# Executable
# ---------------------------------------------------------------
file(GLOB SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp")

add_executable(IPInventoryApi ${SOURCES})

target_include_directories(IPInventoryApi SYSTEM PRIVATE
    ${crow_SOURCE_DIR}/include
    ${ASIO_INCLUDE_DIR}
)

target_compile_definitions(IPInventoryApi PRIVATE ASIO_STANDALONE)

target_link_libraries(IPInventoryApi PRIVATE
    SQLite::SQLite3
    Threads::Threads
)

if(WIN32)
    target_link_libraries(IPInventoryApi PRIVATE ws2_32)
endif()

# ---------------------------------------------------------------
# Unit tests (ctest): pure helpers only, no database needed
# ---------------------------------------------------------------
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ip_utils.cpp")
    enable_testing()

    add_executable(test_ip_utils
        tests/test_ip_utils.cpp
        src/ip_utils.cpp
    )
    target_include_directories(test_ip_utils PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    if(WIN32)
        target_link_libraries(test_ip_utils PRIVATE ws2_32)
    endif()
    add_test(NAME ip_utils COMMAND test_ip_utils)
endif()
