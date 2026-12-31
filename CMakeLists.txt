cmake_minimum_required(VERSION 3.6)
project(coachman VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# The protocol core and its tests build on any Linux PC.
# The Sailfish app needs the Sailfish SDK (Qt 5, Silica, GStreamer).
set(COACHMAN_VERSION "${PROJECT_VERSION}-dev" CACHE STRING "Version shown in the log")
option(COACHMAN_BUILD_APP "Build the Sailfish OS app" OFF)
option(COACHMAN_BUILD_TESTS "Build the protocol tests" ON)
option(COACHMAN_BUILD_TOOLS "Build the PC tools (fake head units over TCP and USB, phone CLI)" ON)
# Off while wired Android Auto is being made to work; the code stays built and tested.
option(COACHMAN_WIRELESS "Offer wireless Android Auto in the app" OFF)
option(COACHMAN_BUILD_USBD "Build coachman-usbd, the phone's root helper for wired Android Auto" ON)

find_package(OpenSSL REQUIRED)

add_library(coachman-core STATIC
    core/src/Aoa.cpp
    core/src/AudioStreamer.cpp
    core/src/Frame.cpp
    core/src/H264.cpp
    core/src/Messages.cpp
    core/src/PhoneSession.cpp
    core/src/Protobuf.cpp
    core/src/SpeechPlayer.cpp
    core/src/Tls.cpp
    core/src/VoiceRecorder.cpp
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

find_package(Threads REQUIRED)

# The H.264 encoder: tools/fetch-openh264.sh gets its source. The app needs it.
if(EXISTS ${CMAKE_SOURCE_DIR}/third_party/openh264/codec)
    include(cmake/openh264.cmake)
    add_library(coachman-encoder STATIC video/H264Encoder.cpp)
    target_include_directories(coachman-encoder PUBLIC video)
    target_link_libraries(coachman-encoder PUBLIC coachman-core PRIVATE coachman-openh264)
    set_target_properties(coachman-encoder PROPERTIES POSITION_INDEPENDENT_CODE ON)
elseif(COACHMAN_BUILD_APP)
    message(FATAL_ERROR "Run tools/fetch-openh264.sh first: the app needs the H.264 encoder")
endif()

# The voice for directions: tools/fetch-flite.sh gets its source. The app needs it.
if(EXISTS ${CMAKE_SOURCE_DIR}/third_party/flite/src)
    include(cmake/flite.cmake)
    set(VOICE_SOURCES voice/Voice.cpp)
    set(HAVE_PIPER OFF)
    if(EXISTS ${CMAKE_SOURCE_DIR}/third_party/piper/lib)
        set(HAVE_PIPER ON)
        list(APPEND VOICE_SOURCES voice/Piper.cpp)
    endif()
    add_library(coachman-voice STATIC ${VOICE_SOURCES})
    target_include_directories(coachman-voice PUBLIC voice)
    target_link_libraries(coachman-voice PUBLIC coachman-core PRIVATE coachman-flite)
    if(HAVE_PIPER)
        include(cmake/piper.cmake)
        target_compile_definitions(coachman-voice PRIVATE COACHMAN_PIPER
            PIPER_DIR="/usr/share/harbour-coachman/piper")
        target_include_directories(coachman-voice PRIVATE ${PIPER}/include)
        target_link_libraries(coachman-voice PUBLIC ${PIPER_SO})
    endif()
    set_target_properties(coachman-voice PROPERTIES POSITION_INDEPENDENT_CODE ON)
elseif(COACHMAN_BUILD_APP)
    message(FATAL_ERROR "Run tools/fetch-flite.sh first: the app needs the voice")
endif()

# The picture for the car's screen; its tests need Qt on the PC, and are skipped without.
find_package(Qt5 QUIET COMPONENTS Core Gui Network DBus)
if(Qt5_FOUND)
    add_library(coachman-map STATIC map/Route.cpp map/VectorTile.cpp map/GroundPainter.cpp
                map/TileStore.cpp map/TileStore.h map/MapView.cpp map/MapView.h map/Navigator.cpp map/Navigator.h
                map/Guidance.cpp map/Guidance.h map/VoiceQuery.cpp map/GoogleTraffic.cpp map/GoogleTraffic.h
                map/Cameras.cpp map/Cameras.h map/Task.h)
    target_include_directories(coachman-map PUBLIC map)
    target_link_libraries(coachman-map PUBLIC coachman-core Qt5::Core Qt5::Gui Qt5::Network)
    set_target_properties(coachman-map PROPERTIES AUTOMOC ON POSITION_INDEPENDENT_CODE ON)
    add_library(coachman-carui STATIC carui/CarScreen.cpp carui/CarScreen.h)
    target_include_directories(coachman-carui PUBLIC carui)
    target_link_libraries(coachman-carui PUBLIC coachman-map Qt5::Core Qt5::Gui)
    set_target_properties(coachman-carui PROPERTIES AUTOMOC ON POSITION_INDEPENDENT_CODE ON)
endif()

if(COACHMAN_BUILD_USBD OR COACHMAN_BUILD_TESTS)
    add_library(coachman-relay STATIC tools/usbd/Relay.cpp tools/usbd/Gadget.cpp tools/usbd/AppRunner.cpp
                tools/usbd/MobileNet.cpp)
    target_include_directories(coachman-relay PUBLIC tools/usbd)
    target_link_libraries(coachman-relay PUBLIC coachman-core Threads::Threads)
endif()

if(COACHMAN_BUILD_USBD)
    add_executable(coachman-usbd tools/usbd/main.cpp)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(SQLITE REQUIRED IMPORTED_TARGET sqlite3) # read the contacts database
    target_link_libraries(coachman-usbd PRIVATE coachman-core coachman-relay PkgConfig::SQLITE)
    install(TARGETS coachman-usbd RUNTIME DESTINATION libexec/harbour-coachman)
endif()

if(COACHMAN_BUILD_TOOLS)
    add_executable(coachman-usbhost tools/usbhost/main.cpp)
    target_link_libraries(coachman-usbhost PRIVATE coachman-fakehu-lib Threads::Threads)
    add_executable(coachman-fakehu tools/fakehu/main.cpp)
    target_link_libraries(coachman-fakehu PRIVATE coachman-fakehu-lib)
    add_executable(coachman-phone tools/phone/main.cpp)
    target_link_libraries(coachman-phone PRIVATE coachman-core)
endif()

if(COACHMAN_BUILD_TESTS)
    enable_testing()
    add_executable(coachman-tests tests/test_core.cpp)
    target_link_libraries(coachman-tests PRIVATE coachman-fakehu-lib coachman-relay)
    add_test(NAME coachman-tests COMMAND coachman-tests)
    if(TARGET coachman-encoder)
        add_executable(coachman-encoder-test tests/test_encoder.cpp)
        target_link_libraries(coachman-encoder-test PRIVATE coachman-encoder)
        add_test(NAME coachman-encoder-test COMMAND coachman-encoder-test encoded.h264)
    endif()
    # Needs a PulseAudio to try it on.
    find_package(PkgConfig QUIET)
    if(PKG_CONFIG_FOUND)
        pkg_check_modules(PULSE QUIET IMPORTED_TARGET libpulse)
    endif()
    find_program(PULSEAUDIO_BIN pulseaudio)
    if(Qt5_FOUND AND PULSE_FOUND AND PULSEAUDIO_BIN)
        add_executable(coachman-sound-test tests/test_sound.cpp app/src/CarSound.cpp app/src/CarSound.h)
        target_include_directories(coachman-sound-test PRIVATE app/src)
        target_link_libraries(coachman-sound-test PRIVATE Qt5::Core Qt5::DBus PkgConfig::PULSE)
        set_target_properties(coachman-sound-test PROPERTIES AUTOMOC ON)
        add_test(NAME coachman-sound-test
                 COMMAND sh ${CMAKE_SOURCE_DIR}/tests/with-pulseaudio.sh $<TARGET_FILE:coachman-sound-test>)
        set_tests_properties(coachman-sound-test PROPERTIES ENVIRONMENT "ASAN_OPTIONS=detect_leaks=0")
    endif()
    if(TARGET coachman-voice)
        add_executable(coachman-voice-test tests/test_voice.cpp)
        target_link_libraries(coachman-voice-test PRIVATE coachman-voice)
        add_test(NAME coachman-voice-test COMMAND coachman-voice-test)
    endif()
    if(TARGET coachman-encoder AND TARGET coachman-carui)
        add_executable(coachman-carui-test tests/test_carui.cpp app/src/VideoSource.cpp app/src/VideoSource.h
                       app/src/MediaPlayer.cpp app/src/MediaPlayer.h app/src/AndroidApp.cpp
                       app/src/AppScreen.cpp app/src/AppScreen.h)
        target_include_directories(coachman-carui-test PRIVATE app/src)
        target_link_libraries(coachman-carui-test PRIVATE coachman-encoder coachman-carui Qt5::Network Qt5::DBus)
        set_target_properties(coachman-carui-test PROPERTIES AUTOMOC ON)
        add_executable(coachman-map-test tests/test_map.cpp)
        target_link_libraries(coachman-map-test PRIVATE coachman-carui)
        set_target_properties(coachman-map-test PROPERTIES AUTOMOC ON)
        add_executable(coachman-voicesearch-test tests/test_voicesearch.cpp app/src/VoiceSearch.cpp app/src/VoiceSearch.h)
        target_include_directories(coachman-voicesearch-test PRIVATE app/src)
        target_link_libraries(coachman-voicesearch-test PRIVATE coachman-carui Qt5::DBus)
        set_target_properties(coachman-voicesearch-test PROPERTIES AUTOMOC ON)
        add_test(NAME coachman-voicesearch-test
                 COMMAND dbus-run-session -- $<TARGET_FILE:coachman-voicesearch-test> screens)
        set_tests_properties(coachman-voicesearch-test PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen;ASAN_OPTIONS=detect_leaks=0")
        add_test(NAME coachman-map-test COMMAND coachman-map-test ${CMAKE_SOURCE_DIR}/tests/data screens)
        set_tests_properties(coachman-map-test PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen;ASAN_OPTIONS=detect_leaks=0")
        add_test(NAME coachman-carui-test COMMAND dbus-run-session -- $<TARGET_FILE:coachman-carui-test> screens)
        set_tests_properties(coachman-carui-test PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen;ASAN_OPTIONS=detect_leaks=0")
    endif()
endif()

if(COACHMAN_BUILD_APP)
    add_subdirectory(app)
endif()
