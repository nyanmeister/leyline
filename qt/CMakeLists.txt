cmake_minimum_required(VERSION 3.20)
project(leyline-qt VERSION 0.8.11 LANGUAGES CXX)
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

add_library(leyline-shell STATIC
    src/engine.cpp src/journal_format.cpp src/theme.cpp src/completer.cpp src/outline.cpp src/remote_images.cpp src/rows.cpp src/block_editor.cpp
    src/settings.cpp src/window.cpp src/reader.cpp src/search_palette.cpp src/help_overlay.cpp src/tabbar.cpp src/graph_setup.cpp
    src/graph_view.cpp src/graph_overview.cpp src/graph_layout.cpp src/library.cpp src/assets.cpp src/setup_wizard.cpp src/spelling.cpp
    src/advanced_panel.cpp src/favorites.cpp src/keymap.cpp src/platform_probe.cpp src/recycle_dialog.cpp src/tex_math.cpp src/math_preview.cpp)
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
target_link_libraries(leyline-shell PUBLIC Qt6::Widgets Qt6::Network "${BRIDGE_LIB}" ${BRIDGE_SYSTEM_LIBS})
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
add_executable(leyline-lab lab/main.cpp lab/search.cpp src/completer.cpp src/theme.cpp)
target_include_directories(leyline-lab PRIVATE src)
target_link_libraries(leyline-lab PRIVATE Qt6::Widgets)

# Round 2 (2026-10-29): where a page's advanced surface lives — recovery
# snapshots + pre-block/metadata editing. A = modal dialog from a gear; B =
# inline fold under the title. Real theme, no engine (lab/advanced_main.cpp).
add_executable(leyline-advanced-lab lab/advanced_main.cpp src/theme.cpp)
target_include_directories(leyline-advanced-lab PRIVATE src)
target_link_libraries(leyline-advanced-lab PRIVATE Qt6::Widgets)
