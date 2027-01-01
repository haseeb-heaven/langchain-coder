cmake_minimum_required(VERSION 3.16)
project(cplus_gtk4_editor LANGUAGES C)

# The GTK4 + GtkSourceView shim is ordinary C. The C+ application is compiled
# and linked by `c+` afterwards, exactly as the rest of the repository builds
# its C+ programs.

find_package(PkgConfig REQUIRED)
pkg_check_modules(GTK4 REQUIRED IMPORTED_TARGET gtk4>=4.10)
pkg_check_modules(GTKSOURCEVIEW REQUIRED IMPORTED_TARGET gtksourceview-5>=5.2)

find_program(CPLUS_EXECUTABLE
    NAMES c+ cplus
    HINTS "${CMAKE_CURRENT_SOURCE_DIR}/../../build" "${CMAKE_CURRENT_SOURCE_DIR}/../../build/bin"
    REQUIRED)

add_library(cplus_gtk4 STATIC gtk4_ui.c)
target_compile_features(cplus_gtk4 PUBLIC c_std_11)
target_compile_options(cplus_gtk4 PRIVATE -Wall -Wextra)
target_link_libraries(cplus_gtk4 PUBLIC PkgConfig::GTK4 PkgConfig::GTKSOURCEVIEW)

# `c+` drives the final link, so pass the GTK libraries as raw flags.
set(GTK_LINK_DIRS ${GTK4_LIBRARY_DIRS} ${GTKSOURCEVIEW_LIBRARY_DIRS})
list(REMOVE_DUPLICATES GTK_LINK_DIRS)
set(GTK_LINK_LIBS ${GTK4_LIBRARIES} ${GTKSOURCEVIEW_LIBRARIES})
list(REMOVE_DUPLICATES GTK_LINK_LIBS)
set(GTK_LINK_FLAGS "")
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
add_custom_command(TARGET gtk4_editor_app POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/lang-specs"
            "${CMAKE_CURRENT_BINARY_DIR}/lang-specs")

add_executable(shim_check shim_check.c)
target_compile_features(shim_check PRIVATE c_std_11)
target_compile_options(shim_check PRIVATE -Wall -Wextra)
target_link_libraries(shim_check PRIVATE cplus_gtk4)

enable_testing()
add_test(NAME gtk4_editor_smoke
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/smoke.sh" "${EDITOR_BIN}" "${CMAKE_CURRENT_BINARY_DIR}"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME gtk4_shim_lifecycle
    COMMAND shim_check "${CMAKE_CURRENT_SOURCE_DIR}/lang-specs" "${CMAKE_CURRENT_BINARY_DIR}"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
