cmake_minimum_required(VERSION 3.20)
project(leyline-qt VERSION 0.8.28 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
find_package(Qt6 REQUIRED COMPONENTS Widgets Network)

# The Rust engine, behind the cxx bridge crate, as a static library.
get_filename_component(LEYLINE_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
set(CARGO_TARGET "${LEYLINE_ROOT}/target")
if(WIN32)
    set(BRIDGE_LIB "${CARGO_TARGET}/release/leyline_bridge.lib")
    # What Rust's std needs from the system on MSVC (rustc --print native-static-libs).
    set(BRIDGE_SYSTEM_LIBS ws2_32 userenv bcrypt ntdll advapi32 synchronization)
else()
    set(BRIDGE_LIB "${CARGO_TARGET}/release/libleyline_bridge.a")
    set(BRIDGE_SYSTEM_LIBS sqlite3 pthread dl m)
endif()
set(BRIDGE_HEADER "${CARGO_TARGET}/cxxbridge/leyline-bridge/src/lib.rs.h")
add_custom_target(bridge
    COMMAND cargo build --release --locked --manifest-path "${LEYLINE_ROOT}/bridge/Cargo.toml"
    BYPRODUCTS "${BRIDGE_LIB}" "${BRIDGE_HEADER}"
    WORKING_DIRECTORY "${LEYLINE_ROOT}"
    USES_TERMINAL
    COMMENT "cargo build leyline-bridge")

# Themes: the code that reads them and the ones Leyline ships. A library of its own so
# that the labs, which link no engine, have the same themes as the shell.
add_library(leyline-themes STATIC src/theme.cpp src/theme_file.cpp)
target_include_directories(leyline-themes PUBLIC src)
target_link_libraries(leyline-themes PUBLIC Qt6::Widgets)
# The shipped themes, each a folder as a user's own theme is (theme_file.h; docs/themes.md):
# its theme.ini and its pictures for behind the sidebar. A new folder is picked up at the
# next build; theme.cpp's list of shipped themes gives the picker its order.
file(GLOB LEYLINE_THEME_FILES CONFIGURE_DEPENDS RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}" themes/*/theme.ini themes/*/*.png)
qt_add_resources(leyline-themes "leyline_themes" PREFIX "/themes" BASE "${CMAKE_CURRENT_SOURCE_DIR}/themes" FILES ${LEYLINE_THEME_FILES})
# What each of those folders digests to, as theme.cpp's themeFolderDigest works it out
# for a folder on disk: the SHA-256 of one "<file> <its SHA-256>" line per file, in name
# order. theme.cpp compares it with its record of the themes it wrote into the user's
# themes folder. The files are configure dependencies so that an edited theme is
# digested again; a stale digest would leave a user's untouched copy out of date.
set(LEYLINE_THEME_NAMES "")
foreach(file ${LEYLINE_THEME_FILES})
    get_filename_component(dir "${file}" DIRECTORY)
    get_filename_component(theme "${dir}" NAME)
    list(APPEND LEYLINE_THEME_NAMES "${theme}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${file}")
endforeach()
list(REMOVE_DUPLICATES LEYLINE_THEME_NAMES)
set(LEYLINE_THEME_DIGESTS "")
foreach(theme ${LEYLINE_THEME_NAMES})
    file(GLOB files RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}/themes/${theme}" "themes/${theme}/theme.ini" "themes/${theme}/*.png")
    list(SORT files)
    set(lines "")
    foreach(file ${files})
        file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/themes/${theme}/${file}" hash)
        string(APPEND lines "${file} ${hash}\n")
    endforeach()
    string(SHA256 digest "${lines}")
    string(APPEND LEYLINE_THEME_DIGESTS "    {\"${theme}\", \"${digest}\"},\n")
endforeach()
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/theme_digests.inc" CONTENT "${LEYLINE_THEME_DIGESTS}" @ONLY)
target_include_directories(leyline-themes PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
# The style sheets a theme can name in [chrome].
file(GLOB LEYLINE_SHEET_FILES CONFIGURE_DEPENDS RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}" sheets/*.qss)
qt_add_resources(leyline-themes "leyline_sheets" PREFIX "/sheets" BASE "${CMAKE_CURRENT_SOURCE_DIR}/sheets" FILES ${LEYLINE_SHEET_FILES})

add_library(leyline-shell STATIC
    src/engine.cpp src/journal_format.cpp src/completer.cpp src/outline.cpp src/remote_images.cpp src/rows.cpp src/block_editor.cpp
    src/settings.cpp src/window.cpp src/reader.cpp src/search_palette.cpp src/help_overlay.cpp src/tabbar.cpp src/graph_setup.cpp
    src/graph_view.cpp src/graph_overview.cpp src/graph_canvas.cpp src/library.cpp src/assets.cpp src/setup_wizard.cpp src/spelling.cpp
    src/advanced_panel.cpp src/apng.cpp src/backdrop.cpp src/favorites.cpp src/keymap.cpp src/platform_probe.cpp src/recycle_dialog.cpp src/tex_math.cpp src/math_preview.cpp)
# The setup wizard's banner (generated art, see NOTICE.md), 2x of the 170x336 column it fills.
qt_add_resources(leyline-shell "leyline_setup" PREFIX "/setup" BASE "${CMAKE_CURRENT_SOURCE_DIR}/assets" FILES assets/banner.png)
add_dependencies(leyline-shell bridge)
target_include_directories(leyline-shell PUBLIC src "${CARGO_TARGET}/cxxbridge")
if(WIN32)
    # No system SQLite on Windows. The engine's bundled copy (libsqlite3-sys) is inside the
    # bridge library already; the shell only needs the header that matches it, which the
    # crate ships in the cargo registry.
    file(GLOB SQLITE3_HEADER_DIRS LIST_DIRECTORIES true
        "$ENV{USERPROFILE}/.cargo/registry/src/*/libsqlite3-sys-*/sqlite3")
    list(SORT SQLITE3_HEADER_DIRS COMPARE NATURAL)
    list(GET SQLITE3_HEADER_DIRS -1 SQLITE3_HEADER_DIR)
    if(NOT EXISTS "${SQLITE3_HEADER_DIR}/sqlite3.h")
        message(FATAL_ERROR "sqlite3.h not found under the cargo registry; build the bridge first")
    endif()
    target_include_directories(leyline-shell PUBLIC "${SQLITE3_HEADER_DIR}") # tests include it too
endif()
target_link_libraries(leyline-shell PUBLIC leyline-themes Qt6::Widgets Qt6::Network "${BRIDGE_LIB}" ${BRIDGE_SYSTEM_LIBS})
# Spell-checking (asked 2026-10-23): hunspell when pkg-config finds it, else as a CMake
# package (hunspell >= 1.7.6 installs one; the Windows build uses a static MSVC build
# of it, see the Windows notes); without either the editor underlines nothing and the
# menu offers nothing.
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(HUNSPELL IMPORTED_TARGET hunspell)
endif()
if(HUNSPELL_FOUND)
    target_link_libraries(leyline-shell PUBLIC PkgConfig::HUNSPELL)
    target_compile_definitions(leyline-shell PUBLIC LEYLINE_HUNSPELL=1)
    message(STATUS "Spell-checking: hunspell ${HUNSPELL_VERSION} (pkg-config)")
else()
    find_package(hunspell CONFIG QUIET)
    if(hunspell_FOUND)
        target_link_libraries(leyline-shell PUBLIC hunspell::hunspell)
        target_compile_definitions(leyline-shell PUBLIC LEYLINE_HUNSPELL=1)
        message(STATUS "Spell-checking: hunspell ${hunspell_VERSION} (CMake package at ${hunspell_DIR})")
    else()
        message(STATUS "Spell-checking: none (no hunspell found)")
    endif()
endif()
if(WIN32)
    # Windows has no dictionary directory. The bundled en_US (SCOWL, qt/dictionaries,
    # licence beside it) goes next to the executable, where spelling.cpp looks after
    # the user's own folder; the deploy step ships the same directory in the zip.
    file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/dictionaries" DESTINATION "${CMAKE_BINARY_DIR}")
endif()
add_executable(leyline-qt src/main.cpp)
# The reading font, bundled for platforms without it (Windows has no Source
# Sans 3); main.cpp loads it only when the family is missing. OFL licence
# beside the files.
qt_add_resources(leyline-qt "leyline_fonts" PREFIX "/fonts" BASE "${CMAKE_CURRENT_SOURCE_DIR}/fonts" FILES
    fonts/SourceSans3-Regular.otf fonts/SourceSans3-Bold.otf fonts/SourceSans3-It.otf fonts/SourceSans3-BoldIt.otf)
# The application icon ("Atlas", picked 2026-11-17; see NOTICE.md): main.cpp sets it on
# the application, which covers every window and the task bar on both systems.
qt_add_resources(leyline-qt "leyline_icon" PREFIX "/icons" BASE "${CMAKE_CURRENT_SOURCE_DIR}/assets" FILES assets/leyline.png)
if(WIN32)
    # No console window when launched from Explorer; main.cpp attaches to the
    # parent console for --version and friends when run from a terminal.
    set_target_properties(leyline-qt PROPERTIES WIN32_EXECUTABLE ON)
    # The exe file's own icon, which a window icon set at run time cannot give it.
    enable_language(RC)
    target_sources(leyline-qt PRIVATE assets/leyline.rc)
endif()
target_compile_definitions(leyline-qt PRIVATE LEYLINE_QT_VERSION="${PROJECT_VERSION}")
target_link_libraries(leyline-qt PRIVATE leyline-shell)

option(LEYLINE_BUBBLES_LAB "Build the experimental OpenGL sidebar alongside Leyline" OFF)
if(LEYLINE_BUBBLES_LAB)
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
        message(FATAL_ERROR "The bubbles lab uses Linux XDG paths to isolate its temporary profile")
    endif()
    find_package(Qt6 REQUIRED COMPONENTS OpenGLWidgets OpenGL)
    add_executable(leyline-bubbles-lab EXCLUDE_FROM_ALL lab/bubbles_gl.cpp)
    target_link_libraries(leyline-bubbles-lab PRIVATE leyline-shell Qt6::OpenGLWidgets Qt6::OpenGL)
    qt_add_resources(leyline-bubbles-lab "bubbles" PREFIX "/" FILES lab/bubbles.vert lab/bubbles.frag)
endif()

include(CTest)
if(BUILD_TESTING)
    find_package(Qt6 REQUIRED COMPONENTS Test)
    add_executable(leyline-qt-tests tests/navigation.cpp)
    target_link_libraries(leyline-qt-tests PRIVATE leyline-shell Qt6::Test)
    add_test(NAME navigation COMMAND leyline-qt-tests)
    set_tests_properties(navigation PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_executable(leyline-editing-tests tests/editing.cpp)
    target_link_libraries(leyline-editing-tests PRIVATE leyline-shell Qt6::Test)
    add_test(NAME editing COMMAND leyline-editing-tests)
    set_tests_properties(editing PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    # The freeze soak (tests/soak.sh): long, needs Xvfb, never part of ctest. Linux
    # only: it reads /proc/self/task and uses prctl, and the Windows build has no
    # dirent.h (found 2026-11-01).
    if(NOT WIN32)
        add_executable(leyline-soak tests/soak.cpp)
        target_compile_definitions(leyline-soak PRIVATE LEYLINE_QT_VERSION="${PROJECT_VERSION}")
        target_link_libraries(leyline-soak PRIVATE leyline-shell Qt6::Test)
    endif()
endif()

# The behaviour lab: the same editor widget lettered A/B/C with rival
# behaviours, floated on the owner's desktop for a pick (lab/main.cpp). No
# engine, so a variant change rebuilds in seconds. Not installed.
add_executable(leyline-lab lab/main.cpp lab/search.cpp src/completer.cpp)
target_link_libraries(leyline-lab PRIVATE leyline-themes)

# Round 2 (2026-10-29): where a page's advanced surface lives — recovery
# snapshots + pre-block/metadata editing. A = modal dialog from a gear; B =
# inline fold under the title. Real theme, no engine (lab/advanced_main.cpp).
add_executable(leyline-advanced-lab lab/advanced_main.cpp)
target_link_libraries(leyline-advanced-lab PRIVATE leyline-themes)

# Round 3 (2026-12-11): the page graph. The program's own map (src/graph_canvas.cpp)
# with its layouts lettered, over a real graph's pages and links read from text
# files, with a load test and frame timings (lab/graph_main.cpp).
add_executable(leyline-lab-graph lab/graph_main.cpp src/graph_canvas.cpp)
target_link_libraries(leyline-lab-graph PRIVATE leyline-themes)

# Animated art behind the sidebar (docs/themes.md, "A picture that moves"): lists an
# animated PNG's frames, joins a still and its patches into one, unpacks one and times
# one, through the shell's own reader and player (lab/apngtool.cpp). lab/flame.sh,
# which made Scriptorium's candles, calls it. Not installed.
add_executable(leyline-apngtool lab/apngtool.cpp src/apng.cpp)
target_include_directories(leyline-apngtool PRIVATE src)
target_link_libraries(leyline-apngtool PRIVATE Qt6::Gui)
