find_package(Qt5 REQUIRED COMPONENTS Core Gui Qml Quick Network DBus Positioning LinguistTools)
find_package(PkgConfig REQUIRED)
pkg_check_modules(SAILFISHAPP REQUIRED IMPORTED_TARGET sailfishapp)
pkg_check_modules(PULSE REQUIRED IMPORTED_TARGET libpulse libpulse-simple)

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_INCLUDE_CURRENT_DIR ON)

add_executable(harbour-coachman
    src/main.cpp
    src/Controller.cpp
    src/BluetoothLink.cpp
    src/CarSound.cpp
    src/PhoneSpeaker.cpp
    src/ScreenPreview.cpp
    src/MediaPlayer.cpp
    src/AndroidApp.cpp
    src/AppScreen.cpp
    src/VideoSource.cpp
    src/VoiceSearch.cpp
    src/VoiceStore.cpp
    src/Telephony.cpp
    src/WifiJoiner.cpp
    src/UsbLink.cpp
    certificates.qrc
)
target_compile_definitions(harbour-coachman PRIVATE
    COACHMAN_VERSION="${COACHMAN_VERSION}"
    COACHMAN_WIRELESS=$<BOOL:${COACHMAN_WIRELESS}>
)
target_link_libraries(harbour-coachman PRIVATE
    coachman-core
    coachman-encoder
    coachman-carui
    coachman-voice
    Qt5::Core Qt5::Gui Qt5::Qml Qt5::Quick Qt5::Network Qt5::DBus Qt5::Positioning
    PkgConfig::SAILFISHAPP
    PkgConfig::PULSE
)

install(TARGETS harbour-coachman RUNTIME DESTINATION bin)

# Neural-voice runtime (aarch64 only; see tools/fetch-piper.sh). Ship the prebuilt
# sherpa-onnx library, espeak-ng-data and tokens.txt — but no voice model, which the
# app downloads — and point the binary's RPATH at the bundled library.
if(EXISTS ${CMAKE_SOURCE_DIR}/third_party/piper/lib)
    set_target_properties(harbour-coachman PROPERTIES
        INSTALL_RPATH "/usr/share/harbour-coachman/piper/lib"
        BUILD_WITH_INSTALL_RPATH ON)
    install(DIRECTORY ${CMAKE_SOURCE_DIR}/third_party/piper/lib
            DESTINATION share/harbour-coachman/piper
            FILES_MATCHING PATTERN "*.so*")
    install(DIRECTORY ${CMAKE_SOURCE_DIR}/third_party/piper/espeak-ng-data
            DESTINATION share/harbour-coachman/piper)
    # The voice models are not bundled; the app downloads them (Settings -> Voices).
    # Only the shared runtime ships: the library, espeak-ng-data and tokens.txt.
    install(FILES ${CMAKE_SOURCE_DIR}/third_party/piper/tokens.txt
            DESTINATION share/harbour-coachman/piper)
endif()
install(FILES ${CMAKE_SOURCE_DIR}/rpm/coachman-usbd.service DESTINATION lib/systemd/system)
install(FILES ${CMAKE_SOURCE_DIR}/third_party/openh264/LICENSE DESTINATION share/harbour-coachman
        RENAME LICENSE.openh264)
install(FILES ${CMAKE_SOURCE_DIR}/third_party/flite/COPYING DESTINATION share/harbour-coachman
        RENAME LICENSE.flite)
# Runs in Android, for Android apps on the car's screen; tools/androidapp/build.sh makes it.
# Without it the app builds all the same, and offers no such page.
install(FILES ${CMAKE_SOURCE_DIR}/tools/androidapp/appstream.dex DESTINATION share/harbour-coachman OPTIONAL)
install(DIRECTORY qml DESTINATION share/harbour-coachman)

# Translations: compile every translations/harbour-coachman-<lang>.ts to .qm and
# install them. translations/harbour-coachman.ts is the lupdate source template.
file(GLOB TS_FILES ${CMAKE_SOURCE_DIR}/translations/harbour-coachman-*.ts)
if(TS_FILES)
    qt5_add_translation(QM_FILES ${TS_FILES})
    add_custom_target(coachman-translations ALL DEPENDS ${QM_FILES})
    install(FILES ${QM_FILES} DESTINATION share/harbour-coachman/translations)
endif()
install(FILES ${CMAKE_SOURCE_DIR}/harbour-coachman.desktop DESTINATION share/applications)
foreach(size 86x86 108x108 128x128 172x172)
    install(FILES ${CMAKE_SOURCE_DIR}/icons/${size}/harbour-coachman.png
            DESTINATION share/icons/hicolor/${size}/apps)
endforeach()
