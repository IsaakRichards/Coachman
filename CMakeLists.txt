cmake_minimum_required(VERSION 3.6)
project(coachman VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# The protocol core and its tests build on any Linux PC.
# The Sailfish app needs the Sailfish SDK (Qt 5, Silica, GStreamer).
option(COACHMAN_BUILD_APP "Build the Sailfish OS app" OFF)
option(COACHMAN_BUILD_TESTS "Build the protocol tests" ON)
option(COACHMAN_BUILD_TOOLS "Build the PC tools (fake head unit, phone CLI)" ON)

find_package(OpenSSL REQUIRED)

add_library(coachman-core STATIC
    core/src/Frame.cpp
    core/src/H264.cpp
    core/src/Messages.cpp
    core/src/PhoneSession.cpp
    core/src/Protobuf.cpp
    core/src/Tls.cpp
    core/src/WirelessBootstrap.cpp
)
target_include_directories(coachman-core PUBLIC core/include)
target_link_libraries(coachman-core PUBLIC OpenSSL::SSL OpenSSL::Crypto)
set_target_properties(coachman-core PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(coachman-core PRIVATE -Wall -Wextra)
endif()

if(COACHMAN_BUILD_TESTS OR COACHMAN_BUILD_TOOLS)
    add_library(coachman-fakehu-lib STATIC tools/fakehu/FakeHeadUnit.cpp)
    target_include_directories(coachman-fakehu-lib PUBLIC tools/fakehu)
    target_link_libraries(coachman-fakehu-lib PUBLIC coachman-core)
endif()

if(COACHMAN_BUILD_TOOLS)
    add_executable(coachman-fakehu tools/fakehu/main.cpp)
    target_link_libraries(coachman-fakehu PRIVATE coachman-fakehu-lib)
    add_executable(coachman-phone tools/phone/main.cpp)
    target_link_libraries(coachman-phone PRIVATE coachman-core)
endif()

if(COACHMAN_BUILD_TESTS)
    enable_testing()
    add_executable(coachman-tests tests/test_core.cpp)
    target_link_libraries(coachman-tests PRIVATE coachman-fakehu-lib)
    add_test(NAME coachman-tests COMMAND coachman-tests)
endif()

if(COACHMAN_BUILD_APP)
    add_subdirectory(app)
endif()
