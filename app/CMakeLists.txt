find_package(Qt5 REQUIRED COMPONENTS Core Gui Qml Quick Network DBus)
find_package(PkgConfig REQUIRED)
pkg_check_modules(SAILFISHAPP REQUIRED IMPORTED_TARGET sailfishapp)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0 gstreamer-video-1.0)

set(CMAKE_AUTOMOC ON)
set(CMAKE_INCLUDE_CURRENT_DIR ON)

add_executable(harbour-coachman
    src/main.cpp
    src/Controller.cpp
    src/BluetoothLink.cpp
    src/VideoSource.cpp
    src/WifiJoiner.cpp
    src/UsbLink.cpp
)
target_link_libraries(harbour-coachman PRIVATE
    coachman-core
    Qt5::Core Qt5::Gui Qt5::Qml Qt5::Quick Qt5::Network Qt5::DBus
    PkgConfig::SAILFISHAPP PkgConfig::GST
)

install(TARGETS harbour-coachman RUNTIME DESTINATION bin)
install(FILES ${CMAKE_SOURCE_DIR}/rpm/coachman-usbd.service DESTINATION lib/systemd/system)
install(DIRECTORY qml DESTINATION share/harbour-coachman)
install(FILES ${CMAKE_SOURCE_DIR}/harbour-coachman.desktop DESTINATION share/applications)
foreach(size 86x86 108x108 128x128 172x172)
    install(FILES ${CMAKE_SOURCE_DIR}/icons/${size}/harbour-coachman.png
            DESTINATION share/icons/hicolor/${size}/apps)
endforeach()
