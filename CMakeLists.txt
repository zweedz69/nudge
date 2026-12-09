cmake_minimum_required(VERSION 3.21)
project(nudge VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# Main.qml uses Material's roundedScale, which came with Qt 6.5.
find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Network Qml Quick QuickControls2 DBus Test)

# Everything but main.cpp, shared by the app and the tests, so each source
# compiles once and a new file in src/ needs no line here.
file(GLOB nudge_sources CONFIGURE_DEPENDS src/*.cpp src/*.h)
list(REMOVE_ITEM nudge_sources ${CMAKE_SOURCE_DIR}/src/main.cpp)
add_library(nudge_core STATIC ${nudge_sources})
target_include_directories(nudge_core PUBLIC src)
target_link_libraries(nudge_core PUBLIC
  Qt6::Core Qt6::Gui Qt6::Network Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::DBus)
target_compile_options(nudge_core PUBLIC -Wall -Wextra)
target_compile_definitions(nudge_core PUBLIC NUDGE_VERSION="${PROJECT_VERSION}")

add_executable(nudge src/main.cpp src/resources.qrc)
target_link_libraries(nudge PRIVATE nudge_core)

# The tests load the real Main.qml, so they carry the resources too.
enable_testing()
add_executable(nudge_tests tests/nudge_tests.cpp src/resources.qrc)
target_link_libraries(nudge_tests PRIVATE nudge_core Qt6::Test)
# One case runs the built app with no display, so the app is built first.
add_dependencies(nudge_tests nudge)
add_test(NAME nudge_tests COMMAND nudge_tests)
set_tests_properties(nudge_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# `cmake --install build --prefix ~/.local` puts the app in the launcher
# before it is packaged; a package installs the same files under /usr.
include(GNUInstallDirs)
install(TARGETS nudge RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES share/nudge.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES share/nudge.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
# The timer that runs `nudge sync` every hour, so a reminder further ahead than
# ntfy schedules is handed over once it is in range, with the window closed.
# Under ~/.local this is ~/.local/lib/systemd/user, which systemd reads too.
configure_file(share/nudge-sync.service.in nudge-sync.service @ONLY)
install(FILES ${CMAKE_BINARY_DIR}/nudge-sync.service share/nudge-sync.timer DESTINATION lib/systemd/user)
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/nudge)
