cmake_minimum_required(VERSION 3.16)
project(cplus_gtk4_editor LANGUAGES C)

# The GTK4 + GtkSourceView shim is ordinary C. The C+ application is compiled
# and linked by `c+` afterwards, exactly as the rest of the repository builds
# its C+ programs.
#
# Verified on macOS (Homebrew gtk4 4.24.2 + gtksourceview5 5.22.1). The Linux
# and Windows branches are written to be portable but are not verified in this
# change.

set(CPLUS_GTK4_MIN_VERSION 4.10)         # GtkFileDialog and the GTK4 API used
set(CPLUS_GTKSOURCEVIEW_MIN_VERSION 5.2) # GtkSourceView language format 2.0

# --- Locate GTK4 and GtkSourceView -------------------------------------------
# Preferred: pkg-config (Homebrew, Linux distributions, MSYS2).
# Fallback: headers and libraries under CPLUS_GTK4_ROOT / GTKSOURCEVIEW_ROOT for
# toolchains without pkg-config, such as gvsbuild with MSVC.

find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(GTK4 QUIET IMPORTED_TARGET
        "gtk4>=${CPLUS_GTK4_MIN_VERSION}")
    pkg_check_modules(GTKSOURCEVIEW QUIET IMPORTED_TARGET
        "gtksourceview-5>=${CPLUS_GTKSOURCEVIEW_MIN_VERSION}")
endif()

if(NOT GTK4_FOUND)
    find_path(GTK4_INCLUDE_DIR NAMES gtk/gtk.h
        HINTS "${CPLUS_GTK4_ROOT}" "${GTK4_ROOT}" "$ENV{GTK4_ROOT}"
        PATH_SUFFIXES include include/gtk-4.0)
    find_library(GTK4_LIBRARY NAMES gtk-4 gtk4 libgtk-4
        HINTS "${CPLUS_GTK4_ROOT}" "${GTK4_ROOT}" "$ENV{GTK4_ROOT}"
        PATH_SUFFIXES lib lib64)
    if(GTK4_INCLUDE_DIR AND GTK4_LIBRARY)
        set(GTK4_FOUND TRUE)
        # gtk/gtk.h pulls in GLib, Pango, Cairo, GdkPixbuf and Graphene; pick
        # up the companion include directories that share the prefix.
        set(GTK4_INCLUDE_DIRS "${GTK4_INCLUDE_DIR}")
        get_filename_component(_gtk_include_root "${GTK4_INCLUDE_DIR}" DIRECTORY)
        foreach(_sub IN ITEMS glib-2.0 gobject-introspection-1.0
                gdk-pixbuf-2.0 pango-1.0 cairo graphene-1.0 harfbuzz freetype2)
            if(EXISTS "${_gtk_include_root}/${_sub}")
                list(APPEND GTK4_INCLUDE_DIRS "${_gtk_include_root}/${_sub}")
            endif()
        endforeach()
        get_filename_component(_gtk_lib_root "${GTK4_LIBRARY}" DIRECTORY)
        foreach(_lib_sub IN ITEMS glib-2.0 graphene-1.0 harfbuzz)
            if(EXISTS "${_gtk_lib_root}/${_lib_sub}/include")
                list(APPEND GTK4_INCLUDE_DIRS "${_gtk_lib_root}/${_lib_sub}/include")
            endif()
        endforeach()
        # Without pkg-config nothing lists GTK4's transitive libraries, so
        # collect the shared libraries that live in the same prefix.
        set(GTK4_LIBRARIES "${GTK4_LIBRARY}")
        foreach(_dep IN ITEMS gobject-2.0 glib-2.0 gio-2.0 gmodule-2.0
                gdk_pixbuf-2.0 pango-1.0 pangocairo-1.0 cairo-gobject cairo
                graphene-1.0 harfbuzz)
            find_library(_GTK4_DEP_${_dep} NAMES ${_dep} lib${_dep}
                HINTS "${CPLUS_GTK4_ROOT}" "${GTK4_ROOT}" "$ENV{GTK4_ROOT}"
                PATH_SUFFIXES lib lib64)
            if(_GTK4_DEP_${_dep})
                list(APPEND GTK4_LIBRARIES "${_GTK4_DEP_${_dep}}")
            endif()
        endforeach()
    endif()
endif()

if(NOT GTKSOURCEVIEW_FOUND)
    find_path(GTKSOURCEVIEW_INCLUDE_DIR NAMES gtksourceview/gtksource.h
        HINTS "${CPLUS_GTK4_ROOT}" "${GTKSOURCEVIEW_ROOT}"
              "$ENV{GTK4_ROOT}" "$ENV{GTKSOURCEVIEW_ROOT}"
        PATH_SUFFIXES include include/gtksourceview-5)
    find_library(GTKSOURCEVIEW_LIBRARY NAMES gtksourceview-5 gtksourceview5 libgtksourceview-5
        HINTS "${CPLUS_GTK4_ROOT}" "${GTKSOURCEVIEW_ROOT}"
              "$ENV{GTK4_ROOT}" "$ENV{GTKSOURCEVIEW_ROOT}"
        PATH_SUFFIXES lib lib64)
    if(GTKSOURCEVIEW_INCLUDE_DIR AND GTKSOURCEVIEW_LIBRARY)
        set(GTKSOURCEVIEW_FOUND TRUE)
    endif()
endif()

if(NOT GTK4_FOUND OR NOT GTKSOURCEVIEW_FOUND)
    set(_missing "")
    if(NOT GTK4_FOUND)
        list(APPEND _missing "GTK4 >= ${CPLUS_GTK4_MIN_VERSION} (pkg-config module 'gtk4')")
    endif()
    if(NOT GTKSOURCEVIEW_FOUND)
        list(APPEND _missing "GtkSourceView 5 >= ${CPLUS_GTKSOURCEVIEW_MIN_VERSION} (pkg-config module 'gtksourceview-5')")
    endif()
    string(REPLACE ";" "\n  - " _missing_text "${_missing}")
    message(FATAL_ERROR
        "Cannot build examples/gtk4_editor; missing:\n  - ${_missing_text}\n"
        "Install the package and re-run CMake:\n"
        "  macOS (Homebrew):  brew install gtk4 gtksourceview5\n"
        "  Debian/Ubuntu:     sudo apt install libgtk-4-dev libgtksourceview-5-dev\n"
        "  Fedora:            sudo dnf install gtk4-devel gtksourceview5-devel\n"
        "  MSYS2 (MinGW):     pacman -S mingw-w64-x86_64-gtk4 mingw-w64-x86_64-gtksourceview5\n"
        "For a GTK4 install without pkg-config (for example gvsbuild with MSVC), pass\n"
        "  -DCPLUS_GTK4_ROOT=<GTK4 install prefix> (and -DGTKSOURCEVIEW_ROOT=<prefix> if separate).")
endif()

if(NOT TARGET PkgConfig::GTK4)
    add_library(GTK4::gtk4 INTERFACE IMPORTED)
    set_target_properties(GTK4::gtk4 PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${GTK4_INCLUDE_DIRS}"
        INTERFACE_LINK_LIBRARIES "${GTK4_LIBRARIES}")
    set(_gtk4_target GTK4::gtk4)
else()
    set(_gtk4_target PkgConfig::GTK4)
endif()
if(NOT TARGET PkgConfig::GTKSOURCEVIEW)
    add_library(GTKSOURCEVIEW::gtksourceview INTERFACE IMPORTED)
    set_target_properties(GTKSOURCEVIEW::gtksourceview PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${GTKSOURCEVIEW_INCLUDE_DIR}"
        INTERFACE_LINK_LIBRARIES "${GTKSOURCEVIEW_LIBRARY}")
    set(_gtksourceview_target GTKSOURCEVIEW::gtksourceview)
else()
    set(_gtksourceview_target PkgConfig::GTKSOURCEVIEW)
endif()

# --- Locate the C+ compiler ---------------------------------------------------

find_program(CPLUS_EXECUTABLE
    NAMES c+ cplus
    HINTS "${CMAKE_CURRENT_SOURCE_DIR}/../../build" "${CMAKE_CURRENT_SOURCE_DIR}/../../build/bin")
if(NOT CPLUS_EXECUTABLE)
    message(FATAL_ERROR
        "The c+ compiler was not found.\n"
        "Build it in this repository first (cmake -S . -B build && cmake --build build --target c+ -j 2)\n"
        "or configure with -DCPLUS_EXECUTABLE=/path/to/c+.")
endif()

# --- Build the shim and the C+ application ------------------------------------

add_library(cplus_gtk4 STATIC gtk4_ui.c)
target_compile_features(cplus_gtk4 PUBLIC c_std_11)
target_compile_options(cplus_gtk4 PRIVATE
    "$<$<C_COMPILER_ID:GNU,Clang,AppleClang>:-Wall;-Wextra>")
target_link_libraries(cplus_gtk4 PUBLIC ${_gtk4_target} ${_gtksourceview_target})

# `c+` drives the final link, so pass the GTK libraries as raw flags. With
# pkg-config that is -L/-l pairs (including transitive libraries); without it
# the absolute library paths found above are passed instead.
set(GTK_LINK_FLAGS "")
set(GTK_LINK_DIRS "")
set(GTK_LINK_LIBS "")
if(TARGET PkgConfig::GTK4)
    list(APPEND GTK_LINK_DIRS ${GTK4_LIBRARY_DIRS})
    list(APPEND GTK_LINK_LIBS ${GTK4_LIBRARIES})
else()
    list(APPEND GTK_LINK_FLAGS ${GTK4_LIBRARIES})
endif()
if(TARGET PkgConfig::GTKSOURCEVIEW)
    list(APPEND GTK_LINK_DIRS ${GTKSOURCEVIEW_LIBRARY_DIRS})
    list(APPEND GTK_LINK_LIBS ${GTKSOURCEVIEW_LIBRARIES})
else()
    list(APPEND GTK_LINK_FLAGS "${GTKSOURCEVIEW_LIBRARY}")
endif()
list(REMOVE_DUPLICATES GTK_LINK_DIRS)
list(REMOVE_DUPLICATES GTK_LINK_LIBS)
foreach(dir IN LISTS GTK_LINK_DIRS)
    list(APPEND GTK_LINK_FLAGS "-L${dir}")
endforeach()
foreach(lib IN LISTS GTK_LINK_LIBS)
    list(APPEND GTK_LINK_FLAGS "-l${lib}")
endforeach()

set(EDITOR_BIN "${CMAKE_CURRENT_BINARY_DIR}/gtk4_editor${CMAKE_EXECUTABLE_SUFFIX}")

add_custom_command(
    OUTPUT "${EDITOR_BIN}"
    COMMAND "${CPLUS_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/main.cp"
            "-I${CMAKE_CURRENT_SOURCE_DIR}"
            -o "${EDITOR_BIN}"
            --
            $<TARGET_OBJECTS:cplus_gtk4>
            ${GTK_LINK_FLAGS}
    DEPENDS main.cp gtk_app.hp gtk4_ui.h gtk4_ui.c cplus_gtk4
    COMMENT "Building the C+ GTK4 editor"
    VERBATIM)

add_custom_target(gtk4_editor_app ALL DEPENDS "${EDITOR_BIN}")
# Copy the language definition beside the binary so the app's default
# `lang-specs` directory resolves when it is started from the build directory.
add_custom_command(TARGET gtk4_editor_app POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/lang-specs"
            "${CMAKE_CURRENT_BINARY_DIR}/lang-specs")

add_executable(shim_check shim_check.c)
target_compile_features(shim_check PRIVATE c_std_11)
target_compile_options(shim_check PRIVATE
    "$<$<C_COMPILER_ID:GNU,Clang,AppleClang>:-Wall;-Wextra>")
target_link_libraries(shim_check PRIVATE cplus_gtk4)

# --- Install -------------------------------------------------------------------
# The binary resolves `lang-specs` relative to the current directory unless the
# language directory is passed as its first argument, so an installed run is
# `<prefix>/bin/gtk4_editor <prefix>/share/cplus/gtk4_editor/lang-specs`.

include(GNUInstallDirs)
install(PROGRAMS "${EDITOR_BIN}" DESTINATION "${CMAKE_INSTALL_BINDIR}")
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/lang-specs/"
        DESTINATION "${CMAKE_INSTALL_DATADIR}/cplus/gtk4_editor/lang-specs")

# --- Tests ---------------------------------------------------------------------

find_program(SH_EXECUTABLE NAMES sh)
if(SH_EXECUTABLE)
    enable_testing()
    add_test(NAME gtk4_editor_smoke
        COMMAND "${SH_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/smoke.sh"
                "${EDITOR_BIN}" "${CMAKE_CURRENT_BINARY_DIR}")
    set_tests_properties(gtk4_editor_smoke PROPERTIES
        FAIL_REGULAR_EXPRESSION "GTK4_POC FAIL")
    add_test(NAME gtk4_shim_lifecycle
        COMMAND shim_check "${CMAKE_CURRENT_SOURCE_DIR}/lang-specs" "${CMAKE_CURRENT_BINARY_DIR}")
    set_tests_properties(gtk4_shim_lifecycle PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
endif()
