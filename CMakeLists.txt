cmake_minimum_required(VERSION 3.16.0)
project(clementine)

include(CheckCXXCompilerFlag)
include(FindPkgConfig)
include(cmake/C++11Compat.cmake)
include(cmake/Summary.cmake)
include(cmake/Version.cmake)
include(cmake/Deb.cmake)
include(cmake/OptionalSource.cmake)
include(cmake/Format.cmake)
set(CMAKE_MODULE_PATH ${CMAKE_SOURCE_DIR}/cmake)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON CACHE INTERNAL "")

set(CMAKE_CXX_STANDARD 20)

# Every test executable links clementine_lib. Statically, each one carries a
# whole copy of it, which is fine normally but runs to hundreds of megabytes a
# test with sanitizers on. Shared, the tests share one copy. Only for builds
# that run from the build tree: nothing installs the library.
option(CLEMENTINE_LIB_SHARED "Build clementine_lib as a shared library" OFF)
if (CLEMENTINE_LIB_SHARED)
  set(CLEMENTINE_LIB_TYPE SHARED)
  # The static libraries it takes in go into it too.
  set(CMAKE_POSITION_INDEPENDENT_CODE ON)
else ()
  set(CLEMENTINE_LIB_TYPE STATIC)
endif ()

if (CMAKE_CXX_COMPILER MATCHES ".*clang")
  set(CMAKE_COMPILER_IS_CLANGXX 1)
  set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wno-uninitialized")
  if (APPLE)
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} --stdlib=libc++")
  endif ()
endif ()

find_program(CCACHE_EXECUTABLE NAMES ccache)
if (CCACHE_EXECUTABLE)
  message(STATUS "ccache found: will be used for compilation and linkage")
  SET_PROPERTY(GLOBAL PROPERTY RULE_LAUNCH_COMPILE ${CCACHE_EXECUTABLE})
  SET_PROPERTY(GLOBAL PROPERTY RULE_LAUNCH_LINK ${CCACHE_EXECUTABLE})
endif ()

if (${CMAKE_SYSTEM_NAME} STREQUAL "Linux")
  set(LINUX ON)
endif()
if (${CMAKE_SYSTEM_NAME} STREQUAL "FreeBSD")
  set(FREEBSD ON)
endif()

set(OpenGL_GL_PREFERENCE LEGACY)
find_package(OpenGL)
if(OPENGL_FOUND)
  set(HAVE_OPENGL ON)
endif(OPENGL_FOUND)
find_package(Boost REQUIRED)
find_package(Gettext REQUIRED)
find_package(PkgConfig REQUIRED)
list(APPEND CMAKE_PREFIX_PATH /opt/homebrew)
find_package(protobuf CONFIG)
if(NOT protobuf_FOUND)
  find_package(Protobuf REQUIRED)
endif()
find_package(FFTW3)
find_package(ALSA)
if (NOT APPLE)
  find_package(X11)
endif()
if(X11_FOUND)
  set(HAVE_X11 ON)
endif()

find_library(PROTOBUF_STATIC_LIBRARY libprotobuf.a libprotobuf)

pkg_check_modules(CDIO libcdio)
pkg_check_modules(CHROMAPRINT REQUIRED libchromaprint)
pkg_check_modules(GIO gio-2.0)
pkg_check_modules(GLIB REQUIRED glib-2.0)
pkg_check_modules(GOBJECT REQUIRED gobject-2.0)
pkg_check_modules(GSTREAMER REQUIRED gstreamer-1.0)
pkg_check_modules(GSTREAMER_APP REQUIRED gstreamer-app-1.0)
pkg_check_modules(GSTREAMER_AUDIO REQUIRED gstreamer-audio-1.0)
pkg_check_modules(GSTREAMER_BASE REQUIRED gstreamer-base-1.0)
pkg_check_modules(GSTREAMER_TAG REQUIRED gstreamer-tag-1.0)
pkg_check_modules(GSTREAMER_PBUTILS REQUIRED gstreamer-pbutils-1.0)
pkg_check_modules(LIBGPOD libgpod-1.0>=0.7.92)
pkg_check_modules(LIBMTP libmtp>=1.0)
pkg_check_modules(LIBMYGPO_QT5 libmygpo-qt5>=1.0.9)
pkg_check_modules(LIBPULSE libpulse)
pkg_check_modules(LIBXML libxml-2.0)
pkg_check_modules(TAGLIB taglib)

find_package(ZLIB REQUIRED)

# The remote encrypts and signs its pushes to Android phones with it. On a Mac,
# use the one Homebrew's Qt links, of the several Homebrew has, so that the app
# doesn't load or bundle two.
if(APPLE AND NOT OPENSSL_ROOT_DIR)
  execute_process(
    COMMAND sh -c "brew --prefix $(brew deps --direct qtbase | grep '^openssl')"
    OUTPUT_VARIABLE OPENSSL_ROOT_DIR
    OUTPUT_STRIP_TRAILING_WHITESPACE)
endif()
find_package(OpenSSL 3.0 REQUIRED COMPONENTS Crypto)

find_path(SPARSEHASH_INCLUDE_DIRS google/sparsetable)

# QT
set(QT_MIN_VERSION 6.2.0)
find_package(Qt6 ${QT_MIN_VERSION} REQUIRED COMPONENTS Core Concurrent Widgets Network Sql Xml OpenGL OpenGLWidgets Test Core5Compat)
if(HAVE_X11)
  find_package(Qt6DBus ${QT_MIN_VERSION})
endif()

set(QT_LIBRARIES Qt6::Core Qt6::Concurrent Qt6::Widgets Qt6::Network Qt6::Sql Qt6::Xml Qt6::OpenGL Qt6::OpenGLWidgets Qt6::Core5Compat)

if(Qt6DBus_FOUND)
  set(QT_LIBRARIES ${QT_LIBRARIES} Qt6::DBus)
  get_target_property(QT_DBUSXML2CPP_EXECUTABLE Qt6::qdbusxml2cpp LOCATION)
endif()

find_package(Qt6LinguistTools CONFIG)
if (Qt6LinguistTools_FOUND)
  set(QT_LCONVERT_EXECUTABLE Qt6::lconvert)
endif()


# Only use system taglib if it's greater than 1.11.1
# There is a bug in version 1.11.1 corrupting Ogg files, see: https://github.com/taglib/taglib/issues/864
# If you decide to use the systems taglib, make sure it has been patched with the following commit:
# https://github.com/taglib/taglib/commit/9336c82da3a04552168f208cd7a5fa4646701ea4
# The current taglib in 3rdparty also has the following features used by Clementine:
# - Audio file detection by content.
#
if (TAGLIB_VERSION VERSION_GREATER 1.11.1)
  option(USE_SYSTEM_TAGLIB "Use system taglib" ON)
else()
  option(USE_SYSTEM_TAGLIB "Use system taglib" OFF)
endif()

if (TAGLIB_FOUND AND USE_SYSTEM_TAGLIB)
  if (TAGLIB_VERSION VERSION_GREATER 1.11.1)
    message(STATUS "Using system taglib library")
  else()
    message(WARNING "Using system taglib library. Version 1.11.1 or less has a bug corrupting Ogg files, make sure your systems version has been patched!")
  endif()
  set(CMAKE_REQUIRED_INCLUDES "${TAGLIB_INCLUDE_DIRS}")
  set(CMAKE_REQUIRED_LIBRARIES "${TAGLIB_LIBRARIES}")
  check_cxx_source_compiles("#include <opusfile.h>
      int main() { char *s; TagLib::Ogg::Opus::File opusfile(s); return 0;}" TAGLIB_HAS_OPUS)
  set(CMAKE_REQUIRED_INCLUDES)
  set(CMAKE_REQUIRED_LIBRARIES)
else()
  message(STATUS "Using builtin taglib library")
  set(TAGLIB_VERSION 1.11.1)
  set(TAGLIB_INCLUDE_DIRS "${CMAKE_BINARY_DIR}/3rdparty/taglib/headers/taglib/;${CMAKE_BINARY_DIR}/3rdparty/taglib/headers/")
  set(TAGLIB_LIBRARY_DIRS "")
  set(TAGLIB_LIBRARIES tag)
  set(TAGLIB_HAS_OPUS ON)
  add_subdirectory(3rdparty/utf8-cpp)
  add_subdirectory(3rdparty/taglib)
  add_definitions(-DTAGLIB_STATIC)
endif()

if (APPLE)
  # Sparkle 2, from `clementine-mac-update fetch-sparkle <dir>`
  # (tools/mac-update): pass -DCMAKE_FRAMEWORK_PATH=<dir>.
  find_library(SPARKLE Sparkle)
  # The public half of the EdDSA key that signs the updates in the feed
  # (tools/mac-update/README.md). Without it the app couldn't check any
  # update, so Sparkle stays out of the build until the file exists.
  set(SPARKLE_PUBLIC_KEY_FILE "${CMAKE_SOURCE_DIR}/dist/sparkle_public_key.txt")
  set(SPARKLE_PUBLIC_ED_KEY "")
  if (EXISTS "${SPARKLE_PUBLIC_KEY_FILE}")
    file(READ "${SPARKLE_PUBLIC_KEY_FILE}" SPARKLE_PUBLIC_ED_KEY)
    string(STRIP "${SPARKLE_PUBLIC_ED_KEY}" SPARKLE_PUBLIC_ED_KEY)
    # So a new key reaches Info.plist without configuring by hand.
    set_property(DIRECTORY APPEND PROPERTY
      CMAKE_CONFIGURE_DEPENDS "${SPARKLE_PUBLIC_KEY_FILE}")
  endif ()
  set(SPARKLE_FEED_URL "https://data.clementine-player.org/sparkle2")
endif (APPLE)

find_package(Threads)

# Logging isn't compiled out of release builds, which the Mac and Windows
# packages are: --log-levels and Qt's logging rules choose what's shown.
if(${CMAKE_BUILD_TYPE} MATCHES "Release")
  add_definitions(-DNDEBUG)
endif(${CMAKE_BUILD_TYPE} MATCHES "Release")

# Set up definitions and paths
add_definitions(${QT_DEFINITIONS})
link_directories(${TAGLIB_LIBRARY_DIRS})
link_directories(${GSTREAMER_LIBRARY_DIRS})

# Top level headers and generated headers
include_directories(${PROJECT_SOURCE_DIR}/include)
include_directories(${PROJECT_BINARY_DIR}/include)

include_directories(${Boost_INCLUDE_DIRS})
include_directories(${TAGLIB_INCLUDE_DIRS})
include_directories(${GSTREAMER_INCLUDE_DIRS})
include_directories(${GSTREAMER_APP_INCLUDE_DIRS})
include_directories(${GSTREAMER_AUDIO_INCLUDE_DIRS})
include_directories(${GSTREAMER_BASE_INCLUDE_DIRS})
include_directories(${GSTREAMER_TAG_INCLUDE_DIRS})
include_directories(${GSTREAMER_PBUTILS_INCLUDE_DIRS})
include_directories(${GLIB_INCLUDE_DIRS})
include_directories(${GLIBCONFIG_INCLUDE_DIRS})
include_directories(${LIBXML_INCLUDE_DIRS})

if (WIN32)
  # RC compiler.  A cross GCC toolchain (eg. i686-w64-mingw32-gcc) has a
  # matching prefixed windres; MSYS2 CLANG64 has no GCC and provides LLVM's
  # windres-compatible resource compiler instead.
  if (CMAKE_C_COMPILER MATCHES "gcc")
    string(REPLACE "gcc" "windres" CMAKE_RC_COMPILER_INIT ${CMAKE_C_COMPILER})
  else ()
    set(CMAKE_RC_COMPILER_INIT windres llvm-windres)
  endif ()
  enable_language(RC)
  SET(CMAKE_RC_COMPILE_OBJECT "<CMAKE_RC_COMPILER> -O coff -o <OBJECT> <SOURCE> -I ${CMAKE_SOURCE_DIR}/dist/windows")
endif(WIN32)

add_definitions(-DQT_NO_CAST_TO_ASCII -DQT_STRICT_ITERATORS)

# Translations stuff
find_program(GETTEXT_XGETTEXT_EXECUTABLE xgettext PATHS /target/bin)
if(NOT GETTEXT_XGETTEXT_EXECUTABLE)
  message(FATAL_ERROR "Could not find xgettext executable")
endif(NOT GETTEXT_XGETTEXT_EXECUTABLE)
find_program(GETTEXT_MSGMERGE_EXECUTABLE msgmerge PATHS /target/bin)
if(NOT GETTEXT_MSGMERGE_EXECUTABLE)
  message(FATAL_ERROR "Could not find msgmerge executable")
endif(NOT GETTEXT_MSGMERGE_EXECUTABLE)
find_program(GETTEXT_MSGFMT_EXECUTABLE msgfmt PATHS /target/bin)
if(NOT GETTEXT_MSGFMT_EXECUTABLE)
  message(FATAL_ERROR "Could not find msgfmt executable")
endif(NOT GETTEXT_MSGFMT_EXECUTABLE)

# Optional bits
if(WIN32)
  option(ENABLE_WIN32_CONSOLE "Show the windows console even outside Debug mode" OFF)
endif(WIN32)

find_package(sentry CONFIG QUIET)
optional_component(SENTRY OFF "Crash reporting (Sentry)"
  DEPENDS "sentry-native" sentry_FOUND
)
# Where crash reports go. Empty, the default, builds crash reporting in but
# never starts it, so builds made by anyone else don't send reports to a
# project that has none of their symbols. Clementine's own packages set it to
# Clementine's Sentry project (see SENTRY_DSN in .github/workflows/all.yml).
set(SENTRY_DSN "" CACHE STRING "Sentry DSN that crash reports are sent to")
# The sentry-native release the RPM spec builds crash reporting from, when it's
# given a DSN: Fedora doesn't package sentry-native.
set(SENTRY_NATIVE_VERSION "" CACHE STRING
    "sentry-native release that the RPM spec bundles, with SENTRY_DSN")
if(HAVE_SENTRY)
  # Installed alongside sentry-native by its Crashpad backend.
  find_program(SENTRY_CRASHPAD_HANDLER crashpad_handler
    HINTS "${sentry_DIR}/../../../bin")
  if(NOT SENTRY_CRASHPAD_HANDLER)
    message(FATAL_ERROR "ENABLE_SENTRY needs sentry-native built with SENTRY_BACKEND=crashpad, but crashpad_handler wasn't found")
  endif()
  if(UNIX AND NOT APPLE)
    # A helper only Clementine runs, so it goes in libexec rather than on
    # everyone's PATH.
    include(GNUInstallDirs)
    set(CRASHPAD_HANDLER_INSTALL_DIR "${CMAKE_INSTALL_LIBEXECDIR}/clementine")
    set(INSTALLED_CRASHPAD_HANDLER
      "${CMAKE_INSTALL_FULL_LIBEXECDIR}/clementine/crashpad_handler")
    # The same, from the executable: packages that install into a staging
    # directory rather than with DESTDIR (debian/rules) have a prefix that
    # only exists while they're built.
    file(RELATIVE_PATH RELATIVE_CRASHPAD_HANDLER
      "${CMAKE_INSTALL_FULL_BINDIR}" "${INSTALLED_CRASHPAD_HANDLER}")
  endif()
endif()

optional_component(GOOGLE_DRIVE ON "Google Drive support"
  DEPENDS "Google sparsehash" SPARSEHASH_INCLUDE_DIRS
  DEPENDS "Taglib 1.8" "TAGLIB_VERSION VERSION_GREATER 1.7.999"
)

optional_component(DROPBOX ON "Dropbox support"
  DEPENDS "Google sparsehash" SPARSEHASH_INCLUDE_DIRS
  DEPENDS "Taglib 1.8" "TAGLIB_VERSION VERSION_GREATER 1.7.999"
)

optional_component(SKYDRIVE ON "Skydrive support"
  DEPENDS "Google sparsehash" SPARSEHASH_INCLUDE_DIRS
  DEPENDS "Taglib 1.8" "TAGLIB_VERSION VERSION_GREATER 1.7.999"
)

optional_component(BOX ON "Box support"
  DEPENDS "Google sparsehash" SPARSEHASH_INCLUDE_DIRS
  DEPENDS "Taglib 1.8" "TAGLIB_VERSION VERSION_GREATER 1.7.999"
)

optional_component(SEAFILE ON "Seafile support"
  DEPENDS "Google sparsehash" SPARSEHASH_INCLUDE_DIRS
  DEPENDS "Taglib 1.8" "TAGLIB_VERSION VERSION_GREATER 1.7.999"
)

find_package(OpenSSL 1.1.1 COMPONENTS SSL)
optional_component(REMOTE_CLEMENTINE ON "Remote Clementine library support"
  DEPENDS "OpenSSL 1.1.1" OPENSSL_FOUND
)

optional_component(AUDIOCD ON "Devices: Audio CD support"
  DEPENDS "libcdio" CDIO_FOUND
)

optional_component(LIBGPOD ON "Devices: iPod classic support"
  DEPENDS "libgpod" LIBGPOD_FOUND
)

optional_component(GIO ON "Devices: GIO device backend"
  DEPENDS "libgio" GIO_FOUND
  DEPENDS "Linux or Windows" "NOT APPLE"
)

optional_component(LIBMTP ON "Devices: MTP support"
  DEPENDS "libmtp" LIBMTP_FOUND
)

optional_component(DBUS ON "D-Bus support"
  DEPENDS "Qt6DBus" Qt6DBus_FOUND
)

optional_component(WIIMOTEDEV ON "Wiimote support"
  DEPENDS "D-Bus support" Qt6DBus_FOUND
)

optional_component(UDISKS2 ON "Devices: UDisks2 backend"
  DEPENDS "D-Bus support" Qt6DBus_FOUND
)

optional_component(MOODBAR ON "Moodbar support"
  DEPENDS "fftw3" FFTW3_FOUND
)

optional_component(SPARKLE ON "Sparkle integration"
  DEPENDS "macOS" APPLE
  DEPENDS "Sparkle" SPARKLE
  DEPENDS "dist/sparkle_public_key.txt (tools/mac-update/README.md)" SPARKLE_PUBLIC_ED_KEY
)

optional_component(ALSA ON "ALSA integration"
  DEPENDS "ALSA" ALSA_FOUND
)

optional_component(LIBPULSE ON "Pulse audio integration"
  DEPENDS "libpulse" LIBPULSE_FOUND
)

optional_component(VISUALISATIONS ON "Visualisations"
  DEPENDS "opengl" OPENGL_FOUND
)

optional_component(TRANSLATIONS ON "Translations"
  DEPENDS "gettext" GETTEXT_XGETTEXT_EXECUTABLE
  DEPENDS "Qt6LinguistTools" Qt6LinguistTools_FOUND
)

option(USE_BUNDLE "Bundle macos/windows dependencies" ON)
if (APPLE AND USE_BUNDLE AND NOT USE_BUNDLE_DIR)
  set(USE_BUNDLE_DIR "../PlugIns")
endif()

# Remove GLU and GL from the link line - they're not really required
# and don't exist on my mingw toolchain
list(REMOVE_ITEM QT_LIBRARIES "-lGLU -lGL")

option(USE_SYSTEM_PROJECTM "Use system-installed projectM 4.2 or later instead of the bundled copy" ON)

if(HAVE_VISUALISATIONS)
  if(USE_SYSTEM_PROJECTM)
    # The playlist's preset load event callback (see
    # ProjectMVisualisation::InitProjectM) first appears in projectM 4.2.
    find_package(projectM4 4.2 QUIET)
    find_package(projectM4Playlist 4.2 QUIET)
  endif()

  if(projectM4_FOUND AND projectM4Playlist_FOUND)
    message(STATUS "Using system projectM library")
    set(LIBPROJECTM_LIBRARIES libprojectM::projectM libprojectM::playlist)
  else()
    if(USE_SYSTEM_PROJECTM)
      message(STATUS "System projectM 4.2 or later not found, falling back to bundled copy")
    else()
      message(STATUS "Using bundled projectM library")
    endif()
    # Build the bundled projectM 4.x as a static library
    set(BUILD_SHARED_LIBS OFF)
    set(ENABLE_PLAYLIST ON CACHE BOOL "" FORCE)
    set(ENABLE_SDL_UI OFF CACHE BOOL "" FORCE)
    set(ENABLE_SYSTEM_GLM OFF CACHE BOOL "" FORCE)
    set(ENABLE_SYSTEM_PROJECTM_EVAL OFF CACHE BOOL "" FORCE)
    set(ENABLE_DEBUG_POSTFIX OFF CACHE BOOL "" FORCE)
    set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
    set(BUILD_DOCS OFF CACHE BOOL "" FORCE)
    add_subdirectory(3rdparty/libprojectm)
    set(LIBPROJECTM_LIBRARIES projectM projectM_playlist)
  endif()
endif(HAVE_VISUALISATIONS)


# The database uses Qt's own QSQLITE driver, but registers its FTS tokenizer
# by calling sqlite3_ functions on the driver's connection, so it links the
# same system SQLite that Qt's driver is built against.
find_package(SQLite3 REQUIRED)

# When/if upstream accepts our patches then these options can be used to link
# to system installed qtsingleapplication instead.
option(USE_SYSTEM_QTSINGLEAPPLICATION "Use the system-provided QtSingleApplication library (needs to have clementine patches, but these seem to be in Qt5)" OFF)
if(USE_SYSTEM_QTSINGLEAPPLICATION)
  # Untested under Qt6 - the qt-solutions project never officially adopted a
  # "Qt6Solutions" naming scheme, so a system package matching this may not
  # exist. Defaults to OFF; the vendored 3rdparty/qtsingleapplication below
  # is what's actually used unless a caller opts into this explicitly.
  find_path(QTSINGLEAPPLICATION_INCLUDE_DIRS qtsingleapplication.h PATH_SUFFIXES qt6/QtSolutions REQUIRED)
  find_library(QTSINGLEAPPLICATION_LIBRARIES Qt6Solutions_SingleApplication-2.6 REQUIRED)
  add_library(qtsingleapplication INTERFACE)
  target_link_libraries(qtsingleapplication INTERFACE QTSINGLEAPPLICATION_LIBRARIES)
  target_include_directories(qtsingleapplication INTERFACE QTSINGLEAPPLICATION_INCLUDE_DIRS)
  find_path(QTSINGLECOREAPPLICATION_INCLUDE_DIRS qtsinglecoreapplication.h PATH_SUFFIXES qt6/QtSolutions REQUIRED)
  find_library(QTSINGLECOREAPPLICATION_LIBRARIES Qt6Solutions_SingleCoreApplication-2.6 REQUIRED)
  add_library(qtsinglecoreapplication INTERFACE)
  target_link_libraries(qtsinglecoreapplication INTERFACE QTSINGLECOREAPPLICATION_LIBRARIES)
  target_include_directories(qtsinglecoreapplication INTERFACE QTSINGLECOREAPPLICATION_INCLUDE_DIRS)
else(USE_SYSTEM_QTSINGLEAPPLICATION)
  add_subdirectory(3rdparty/qtsingleapplication)
  set(QTSINGLEAPPLICATION_INCLUDE_DIRS ${CMAKE_CURRENT_SOURCE_DIR}/3rdparty/qtsingleapplication)
  set(QTSINGLEAPPLICATION_LIBRARIES qtsingleapplication)
endif(USE_SYSTEM_QTSINGLEAPPLICATION)

# When/if upstream accepts our or reimplement our patches then these options can be
# used to link to system installed qxt instead.
option(USE_SYSTEM_QXT "Don't set this option unless your system Qxt library has been compiled with the Clementine patches in 3rdparty" OFF)
if (USE_SYSTEM_QXT)
  # Untested under Qt6 - see the equivalent note on USE_SYSTEM_QTSINGLEAPPLICATION.
  find_path(QXTCORE_INCLUDE_DIRS qxtglobal.h PATH_SUFFIXES qt6/QxtCore)
  find_path(QXTGUI_INCLUDE_DIRS qxtglobalshortcut.h PATH_SUFFIXES qt6/QxtWidgets)
  set(QXT_INCLUDE_DIRS ${QXTCORE_INCLUDE_DIRS} ${QXTGUI_INCLUDE_DIRS})
  # We only need its header. We don't need to link to QxtCore.
  find_library(QXT_LIBRARIES QxtWidgets-qt6)
else (USE_SYSTEM_QXT)
  add_definitions(-DQXT_STATIC -DBUILD_QXT_GUI -DBUILD_QXT_CORE)
  set(QXT_INCLUDE_DIRS ${CMAKE_CURRENT_SOURCE_DIR}/3rdparty/qxt)
  set(QXT_LIBRARIES qxt)
  if (NOT APPLE)
    add_subdirectory(3rdparty/qxt)
  endif (NOT APPLE)
endif (USE_SYSTEM_QXT)

# googletest, for the tests. Without it, Clementine builds without them.
find_package(GTest CONFIG)

# Use the system libmygpo-qt5 if a recent enough version was found
if(LIBMYGPO_QT5_FOUND)
  set(MYGPOQT5_LIBRARIES ${LIBMYGPO_QT5_LIBRARIES})
  set(MYGPOQT5_INCLUDE_DIRS ${LIBMYGPO_QT5_INCLUDE_DIRS})
else()
  add_definitions(-DMYGPO_STATIC)
  add_subdirectory(3rdparty/libmygpo-qt5)
  set(MYGPOQT5_LIBRARIES mygpo-qt5)
  set(MYGPOQT5_INCLUDE_DIRS ${CMAKE_CURRENT_SOURCE_DIR}/3rdparty/libmygpo-qt5/src)
endif()

# Qocoa
add_subdirectory(3rdparty/qocoa)

# Cast's message format
add_subdirectory(3rdparty/cast_channel)

# AirPlay pairing's ChaCha20-Poly1305 and big-number arithmetic
add_subdirectory(3rdparty/monocypher)
add_subdirectory(3rdparty/mini-gmp)

# The network remote's pairing QR code
add_subdirectory(3rdparty/qrcodegen)

# Subdirectories
add_subdirectory(src)
if(GTest_FOUND)
  add_subdirectory(tests)
else()
  message(STATUS "googletest not found: not building the tests")
endif()
add_subdirectory(dist)
add_subdirectory(ext/libclementine-common)
add_subdirectory(ext/libclementine-tagreader)
add_subdirectory(ext/clementine-tagreader)
add_subdirectory(ext/libclementine-remote)

option(WITH_DEBIAN OFF)
if(WITH_DEBIAN)
  add_subdirectory(debian)
endif(WITH_DEBIAN)

if(HAVE_MOODBAR)
  add_subdirectory(gst/moodbar)
endif()

# Global configuration
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/include/clementine-config.h.in
               ${CMAKE_CURRENT_BINARY_DIR}/include/clementine-config.h)

# Uninstall support
configure_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/cmake_uninstall.cmake.in"
  "${CMAKE_CURRENT_BINARY_DIR}/cmake_uninstall.cmake"
  IMMEDIATE @ONLY)

add_custom_target(uninstall
  "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_BINARY_DIR}/cmake_uninstall.cmake")

# Show a summary of what we have enabled
summary_show()
