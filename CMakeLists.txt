cmake_minimum_required(VERSION 3.21)
project(eurorack LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Gui Network Qml Quick QuickControls2 DBus Multimedia Test)
find_package(PkgConfig REQUIRED)
pkg_check_modules(PIPEWIRE REQUIRED IMPORTED_TARGET libpipewire-0.3)
pkg_check_modules(SNDFILE REQUIRED IMPORTED_TARGET sndfile)

# Everything but main.cpp, shared by the app and the tests, so each source
# compiles once and a new file in src/ needs no line here.
file(GLOB_RECURSE eurorack_sources CONFIGURE_DEPENDS src/*.cpp src/*.h)
list(REMOVE_ITEM eurorack_sources ${CMAKE_SOURCE_DIR}/src/app/main.cpp)
add_library(eurorack_core STATIC ${eurorack_sources})
target_include_directories(eurorack_core PUBLIC
  src src/core src/patch src/modules src/app)
target_link_libraries(eurorack_core PUBLIC
  Qt6::Core Qt6::Gui Qt6::Network Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::DBus Qt6::Multimedia asound PkgConfig::PIPEWIRE PkgConfig::SNDFILE)
target_compile_options(eurorack_core PUBLIC
  -Wall -Wextra -fno-math-errno -fno-trapping-math)

add_executable(eurorack src/app/main.cpp src/resources.qrc)
target_link_libraries(eurorack PRIVATE eurorack_core)
set_target_properties(eurorack PROPERTIES ENABLE_EXPORTS ON)

# First external shared-library plugin pack (eurorack_plugin_manifest_v1).
add_library(eurorack_orchestra MODULE plugins/orchestra/orchestra_plugin.cpp)
target_include_directories(eurorack_orchestra PRIVATE src/core)
target_link_libraries(eurorack_orchestra PRIVATE Qt6::Core)
target_compile_options(eurorack_orchestra PRIVATE
  -Wall -Wextra -fno-math-errno -fno-trapping-math)
set_target_properties(eurorack_orchestra PROPERTIES
  LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins"
)

# The tests load the real Main.qml and external plugins, so they export core symbols too.
enable_testing()
add_executable(eurorack_tests tests/eurorack_tests.cpp src/resources.qrc)
target_link_libraries(eurorack_tests PRIVATE eurorack_core Qt6::Test)
set_target_properties(eurorack_tests PROPERTIES ENABLE_EXPORTS ON)
add_dependencies(eurorack_tests eurorack_orchestra)
add_test(NAME eurorack_tests COMMAND eurorack_tests)
set_tests_properties(eurorack_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# `cmake --install build --prefix ~/.local` puts the app in the launcher
# before it is packaged; a package installs the same files under /usr.
include(GNUInstallDirs)
install(TARGETS eurorack RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(TARGETS eurorack_orchestra LIBRARY DESTINATION ${CMAKE_INSTALL_DATADIR}/eurorack/plugins)
install(FILES share/eurorack.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES share/eurorack.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
# When installing locally into ~/.local on Omarchy, keep the active themed icon
# symlink instead of shadowing ~/.local/state/omarchy/current/icons/eurorack.svg
# with the static fallback file.
install(CODE "
  if(\"\$ENV{DESTDIR}\" STREQUAL \"\" AND EXISTS \"\$ENV{HOME}/.local/state/omarchy/current/icons/eurorack.svg\")
    get_filename_component(_prefix \"\${CMAKE_INSTALL_PREFIX}\" REALPATH)
    get_filename_component(_local \"\$ENV{HOME}/.local\" REALPATH)
    if(_prefix STREQUAL _local)
      file(CREATE_LINK
        \"\$ENV{HOME}/.local/state/omarchy/current/icons/eurorack.svg\"
        \"\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps/eurorack.svg\"
        SYMBOLIC)
    endif()
  endif()
")
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/eurorack)
