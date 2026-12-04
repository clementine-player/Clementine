# Builds Qt's cocoa platform plugin (libqcocoa.dylib) against an installed
# Qt, with the plugin's own CMakeLists.txt from the qtbase sources, the way
# Homebrew builds its other Qt module formulae against installed qtbase.
# dist/macos/build_qt_plugins.sh runs it.
cmake_minimum_required(VERSION 3.21)

if(NOT QT_VERSION OR NOT QTBASE_SOURCE_DIR)
  message(FATAL_ERROR "Set QT_VERSION and QTBASE_SOURCE_DIR")
endif()

project(QtPatchedPlugins VERSION "${QT_VERSION}" LANGUAGES CXX C OBJC OBJCXX)

# The installed Qt already defines an imported target for each plugin it
# ships, which would clash with the plugin built here.
set(QT_SKIP_AUTO_PLUGIN_INCLUSION ON)
find_package(Qt6 "${QT_VERSION}" EXACT CONFIG REQUIRED
             COMPONENTS BuildInternals Core CorePrivate Gui GuiPrivate)

qt_build_repo_begin()
add_subdirectory("${QTBASE_SOURCE_DIR}/src/plugins/platforms/cocoa"
                 "${CMAKE_CURRENT_BINARY_DIR}/cocoa")
qt_build_repo_end()
