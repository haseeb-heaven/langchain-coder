cmake_minimum_required(VERSION 3.20)
project(cplus
  VERSION 0.4.0
  DESCRIPTION "C+ : C with modern memory safety, deterministic RAII, and lightweight classes"
  LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "" FORCE)
endif()

# ---------------------------------------------------------------------------
# Locate LLVM + Clang development libraries.
#
# C+ is a thin feature layer over an existing open-source C toolchain.  It
# lowers the small set of C+ additions to plain C and hands that C to the
# host Clang driver, which does parsing, type checking, optimisation, code
# generation and linking.  C itself is never re-implemented.
#
# LLVM/Clang development libraries are linked for the driver's own support
# code (file/path/process helpers).  A *static* LLVM/Clang build is used
# because Homebrew's `libLLVM.dylib` may be a stub and macOS SDK versions do
# not always match the toolchain's min-version.
# ---------------------------------------------------------------------------
# Force static LLVM linkage.  Homebrew's shared libLLVM.dylib may be a stub,
# and the static archives are always complete.
set(LLVM_LINK_LLVM_DYLIB OFF CACHE BOOL "" FORCE)
set(LLVM_BUILD_LLVM_DYLIB OFF CACHE BOOL "" FORCE)
find_package(LLVM REQUIRED CONFIG)
find_package(Clang REQUIRED CONFIG)

# Static library naming is platform-specific: libLLVMCore.a on Unix,
# LLVMCore.lib on Windows (MSVC ABI, including clang-cl).
if(MSVC)
  set(CPLUS_STATIC_PREFIX "")
  set(CPLUS_STATIC_SUFFIX ".lib")
else()
  set(CPLUS_STATIC_PREFIX "lib")
  set(CPLUS_STATIC_SUFFIX ".a")
endif()

# The imported target `LLVM::LLVM` is the shared libLLVM dylib, which on this
# machine is a 0-byte stub and would abort the link.  Every LLVM component
# target transitively depends on it, so we replace it with the static
# component archives.  See docs/ARCHITECTURE.md for the full rationale.
if(TARGET LLVM)
  get_target_property(_llvm_dylib LLVM IMPORTED_LOCATION_RELEASE)
  set(_llvm_usable FALSE)
  if(_llvm_dylib AND EXISTS "${_llvm_dylib}")
    file(SIZE "${_llvm_dylib}" _llvm_size)
    if(_llvm_size GREATER 0)
      set(_llvm_usable TRUE)
    endif()
  endif()
  if(_llvm_usable)
    message(STATUS "libLLVM.dylib is usable: ${_llvm_dylib}")
  else()
    message(STATUS "libLLVM.dylib is missing or empty; using static archives")
    # Build the static component list up-front and re-point LLVM::LLVM.
    execute_process(
      COMMAND ${LLVM_TOOLS_BINARY_DIR}/llvm-config --link-static --libs all
      OUTPUT_VARIABLE LLVM_STATIC_LIBS_RAW
      RESULT_VARIABLE LLVM_CONFIG_RC
      OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT LLVM_CONFIG_RC EQUAL 0)
      message(FATAL_ERROR "llvm-config --link-static --libs all failed")
    endif()
    separate_arguments(LLVM_STATIC_LIBS_LIST NATIVE_COMMAND "${LLVM_STATIC_LIBS_RAW}")
    set(LLVM_STATIC_ARCHIVES "")
    foreach(item ${LLVM_STATIC_LIBS_LIST})
      if(item MATCHES "^-l(.+)$")
        set(comp "${CMAKE_MATCH_1}")
        set(_archive
            "${LLVM_LIBRARY_DIR}/${CPLUS_STATIC_PREFIX}${comp}${CPLUS_STATIC_SUFFIX}")
        if(EXISTS "${_archive}")
          list(APPEND LLVM_STATIC_ARCHIVES "${_archive}")
        endif()
      endif()
    endforeach()
    set(_llvm_core_archive
        "${LLVM_LIBRARY_DIR}/${CPLUS_STATIC_PREFIX}LLVMCore${CPLUS_STATIC_SUFFIX}")
    set_target_properties(LLVM PROPERTIES
      IMPORTED_LOCATION "${_llvm_core_archive}"
      IMPORTED_LOCATION_RELEASE "${_llvm_core_archive}"
      INTERFACE_LINK_LIBRARIES "")
    target_link_libraries(LLVM INTERFACE ${LLVM_STATIC_ARCHIVES})
  endif()
endif()

message(STATUS "Using LLVM ${LLVM_PACKAGE_VERSION} from ${LLVM_DIR}")
message(STATUS "Using Clang from ${Clang_DIR}")

# The in-process AST checker needs Clang's builtin headers (stdarg.h,
# stddef.h, ...). Tooling cannot infer the resource dir from the c+ binary
# path, so resolve it from the Clang installation we link against.
set(CPLUS_CLANG_PROBE "${LLVM_TOOLS_BINARY_DIR}/clang")
if(MSVC AND EXISTS "${LLVM_TOOLS_BINARY_DIR}/clang.exe")
  set(CPLUS_CLANG_PROBE "${LLVM_TOOLS_BINARY_DIR}/clang.exe")
endif()
execute_process(
  COMMAND "${CPLUS_CLANG_PROBE}" -print-resource-dir
  OUTPUT_VARIABLE CPLUS_CLANG_RESOURCE_DIR
  OUTPUT_STRIP_TRAILING_WHITESPACE
  ERROR_QUIET)
if(NOT CPLUS_CLANG_RESOURCE_DIR)
  set(CPLUS_CLANG_RESOURCE_DIR
      "${LLVM_LIBRARY_DIR}/clang/${LLVM_VERSION_MAJOR}")
endif()
message(STATUS "Clang resource dir: ${CPLUS_CLANG_RESOURCE_DIR}")

separate_arguments(LLVM_DEFINITIONS_LIST NATIVE_COMMAND "${LLVM_DEFINITIONS}")

# Build identity reported by `c+ --version --format=json`.
set(CPLUS_BUILD_GIT_SHA "")
find_package(Git QUIET)
if(GIT_FOUND)
  execute_process(
    COMMAND "${GIT_EXECUTABLE}" rev-parse --short=12 HEAD
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    OUTPUT_VARIABLE CPLUS_BUILD_GIT_SHA
    OUTPUT_STRIP_TRAILING_WHITESPACE
    RESULT_VARIABLE CPLUS_GIT_RC
    ERROR_QUIET)
  if(NOT CPLUS_GIT_RC EQUAL 0)
    set(CPLUS_BUILD_GIT_SHA "")
  endif()
endif()
if(CPLUS_BUILD_GIT_SHA)
  set(CPLUS_BUILD_ID "${PROJECT_VERSION}+${CPLUS_BUILD_GIT_SHA}")
else()
  set(CPLUS_BUILD_ID "")
endif()

add_library(cplus_core STATIC
  compiler/Diagnostics.cpp
  compiler/Format.cpp
  compiler/SourceManager.cpp
  compiler/Analysis/OwnershipAnalysis.cpp
  compiler/Analysis/OwnershipSummary.cpp
  compiler/Analysis/ProvenanceAnalysis.cpp
  compiler/Analysis/ConcurrencyAnalysis.cpp
  compiler/Analysis/InterfaceManifest.cpp
  compiler/Sema/SemaCPlus.cpp
  compiler/Sema/CPlusLexer.cpp
  compiler/Sema/CPlusRewriter.cpp
  compiler/Sema/StlTemplateLowering.cpp
  compiler/Sema/RaiiLowering.cpp
  compiler/Sema/StaticBoundsCheck.cpp
  compiler/Sema/NonNullCheck.cpp
  compiler/Sema/SourceLifetimeCheck.cpp
  compiler/Sema/SourceEscapeCheck.cpp
  compiler/Sema/SourceBorrowCheck.cpp
  compiler/Sema/AstSafetyCheck.cpp
  compiler/Sema/TypeChecker.cpp
  compiler/Driver/Driver.cpp)

target_include_directories(cplus_core PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/compiler
  ${CMAKE_CURRENT_SOURCE_DIR}/runtime/include
  ${LLVM_INCLUDE_DIRS}
  ${CLANG_INCLUDE_DIRS})

target_compile_definitions(cplus_core PUBLIC
  ${LLVM_DEFINITIONS_LIST}
  CLANG_CPLUS_LANG_STRING="C+"
  CPLUS_VERSION_STRING="${PROJECT_VERSION}"
  CPLUS_BUILD_GIT_SHA="${CPLUS_BUILD_GIT_SHA}"
  CPLUS_BUILD_ID="${CPLUS_BUILD_ID}")

target_compile_options(cplus_core PRIVATE -fno-rtti)

# Fuzz builds can be instrumented with ASan/UBSan so memory errors inside the
# semantic passes are caught rather than only when they happen to fault.
# Off by default: a normal build is unchanged.  The fuzz CI job configures a
# separate build directory with -DCPLUS_SANITIZE_FUZZ=ON.
option(CPLUS_SANITIZE_FUZZ "Instrument compiler core and fuzz targets with ASan+UBSan" OFF)
if(CPLUS_SANITIZE_FUZZ AND NOT MSVC)
  target_compile_options(cplus_core PUBLIC -fsanitize=address,undefined
                         -fno-omit-frame-pointer -g)
  target_link_options(cplus_core PUBLIC -fsanitize=address,undefined)
endif()

# LLVM is built without RTTI; matching that avoids ODR/UB issues.
if(LLVM_ENABLE_RTTI)
  target_compile_options(cplus_core PRIVATE -frtti)
endif()

# Link every static Clang archive we need.  We link the whole set of Clang
# component libraries because the dependency graph between Clang's static
# archives is not expressible in a single CMake target in a portable way.
# Only static archives: the shared libclang-cpp.dylib would drag in the
# (possibly stub) shared libLLVM.dylib.
file(GLOB CLANG_STATIC_LIBS
  "${CLANG_INSTALL_PREFIX}/lib/${CPLUS_STATIC_PREFIX}clang*${CPLUS_STATIC_SUFFIX}")
list(SORT CLANG_STATIC_LIBS)
set(CLANG_LINK_LIBS "")
foreach(lib ${CLANG_STATIC_LIBS})
  get_filename_component(base "${lib}" NAME_WE)
  string(REGEX REPLACE "^lib" "" base "${base}")
  if(base STREQUAL "clang" OR base STREQUAL "clang-cpp")
    continue()
  endif()
  if(TARGET ${base})
    list(APPEND CLANG_LINK_LIBS "${base}")
  else()
    # An archive without an exported CMake target still has to be linked by
    # its file path so the linker can find it on every platform.
    list(APPEND CLANG_LINK_LIBS "${lib}")
  endif()
endforeach()
# The `clang` and `clang-cpp` CMake targets are shared libraries that pull in
# libLLVM.dylib; drop them so we link purely against the static archives.
list(REMOVE_ITEM CLANG_LINK_LIBS "clang")
list(REMOVE_ITEM CLANG_LINK_LIBS "clang-cpp")

# Every Clang component target lists `LLVM` and/or `$<LINK_ONLY:clang-cpp>` in
# its INTERFACE_LINK_LIBRARIES, which drags in the shared libLLVM.dylib.
# Strip them from the imported targets in the Clang package.
# The Clang package exports the full list of its imported targets.
set(_clang_pkg_targets ${CLANG_EXPORTED_TARGETS})
set(_clang_pkg_targets ${_clang_pkg_targets} clangAPINotes clangSupport
    clangUnifiedSymbolResolution clangCodeGen clangDynamicASTMatchers
    clangAnalysisFlowSensitive clangAnalysisFlowSensitiveModels
    clangAnalysisLifetimeSafety clangStaticAnalyzerCore
    clangStaticAnalyzerCheckers clangStaticAnalyzerFrontend
    clangScalableStaticAnalysisCore clangScalableStaticAnalysisAnalyses
    clangScalableStaticAnalysisFrontend
    clangScalableStaticAnalysisSourceTransformation
    clangScalableStaticAnalysisTool)

foreach(_t ${_clang_pkg_targets})
  if(TARGET ${_t})
    get_target_property(_il ${_t} INTERFACE_LINK_LIBRARIES)
    if(_il)
      set(_cleaned "")
      foreach(_dep ${_il})
        string(REPLACE "$<LINK_ONLY:" "" _d "${_dep}")
        string(REPLACE ">" "" _d "${_d}")
        # "clang" and "clang-cpp" are the shared Clang libraries; they would
        # pull in libLLVM.dylib.  "LLVM" is kept: we have repointed that
        # imported target at the static component archives.
        if(_d STREQUAL "clang" OR _d STREQUAL "clang-cpp")
          continue()
        endif()
        list(APPEND _cleaned "${_dep}")
      endforeach()
      set_target_properties(${_t} PROPERTIES
        INTERFACE_LINK_LIBRARIES "${_cleaned}")
    endif()
  endif()
endforeach()

target_link_libraries(cplus_core PUBLIC
  ${CLANG_LINK_LIBS})

# LLVM's own system dependencies (zlib, zstd, curl, ...) on this platform.
execute_process(
  COMMAND ${LLVM_TOOLS_BINARY_DIR}/llvm-config --link-static --system-libs
  OUTPUT_VARIABLE LLVM_SYSTEM_LIBS_RAW
  RESULT_VARIABLE LLVM_SYS_RC
  OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT LLVM_SYS_RC EQUAL 0)
  message(FATAL_ERROR "llvm-config --link-static --system-libs failed")
endif()
separate_arguments(LLVM_SYSTEM_LIBS_RAW_LIST NATIVE_COMMAND
  "${LLVM_SYSTEM_LIBS_RAW}")
# Resolve bare -l names to real library paths; some (zstd) live outside the
# default linker search path.
set(LLVM_SYSTEM_LIBS_LIST "")
foreach(_sl ${LLVM_SYSTEM_LIBS_RAW_LIST})
  if(_sl MATCHES "^-l(.+)$")
    set(_name "${CMAKE_MATCH_1}")
    if(MSVC)
      find_library(_found_${_name} NAMES ${_name}
        PATHS "${LLVM_LIBRARY_DIR}" NO_DEFAULT_PATH)
    else()
      find_library(_found_${_name} NAMES ${_name}
        PATHS /opt/homebrew/lib /usr/local/lib
        NO_DEFAULT_PATH)
    endif()
    if(_found_${_name})
      list(APPEND LLVM_SYSTEM_LIBS_LIST "${_found_${_name}}")
    else()
      list(APPEND LLVM_SYSTEM_LIBS_LIST "${_sl}")
    endif()
  else()
    list(APPEND LLVM_SYSTEM_LIBS_LIST "${_sl}")
  endif()
endforeach()
if(MSVC)
  # The official clang+llvm Windows archive does not ship libxml2s.lib although
  # llvm-config lists it (llvm/llvm-project#172890), and some llvm-config
  # builds leak the builder's absolute archive paths.  The C+ driver never
  # links the LLVM manifest merger that needs libxml2, so map a leaked path to
  # the same-named library in this LLVM installation when present and drop
  # libxml2 instead of failing at link time on an archive that is not shipped.
  set(_win_system_libs "")
  foreach(_sl ${LLVM_SYSTEM_LIBS_LIST})
    if(_sl MATCHES "^[A-Za-z]:[/\\\\]")
      get_filename_component(_base "${_sl}" NAME)
      if(EXISTS "${LLVM_LIBRARY_DIR}/${_base}")
        list(APPEND _win_system_libs "${LLVM_LIBRARY_DIR}/${_base}")
      else()
        message(STATUS "Ignoring unavailable LLVM system library ${_sl}")
      endif()
    elseif(_sl MATCHES "[xX][mM][lL]2")
      message(STATUS "Ignoring libxml2 system library ${_sl} (not shipped)")
    else()
      list(APPEND _win_system_libs "${_sl}")
    endif()
  endforeach()
  list(APPEND _win_system_libs bcrypt.lib)
  set(LLVM_SYSTEM_LIBS_LIST "${_win_system_libs}")
else()
  # Homebrew installs zstd/zlib outside the default search path.
  find_library(CPLUS_ZSTD_LIB zstd PATHS /opt/homebrew/lib /usr/local/lib)
  find_library(CPLUS_Z_LIB z PATHS /opt/homebrew/lib /usr/local/lib)
  if(CPLUS_ZSTD_LIB)
    list(APPEND LLVM_SYSTEM_LIBS_LIST "${CPLUS_ZSTD_LIB}")
  else()
    list(APPEND LLVM_SYSTEM_LIBS_LIST zstd)
  endif()
  if(CPLUS_Z_LIB)
    list(APPEND LLVM_SYSTEM_LIBS_LIST "${CPLUS_Z_LIB}")
  else()
    list(APPEND LLVM_SYSTEM_LIBS_LIST z)
  endif()
endif()
target_link_libraries(cplus_core PUBLIC ${LLVM_SYSTEM_LIBS_LIST})
if(APPLE)
  target_link_libraries(cplus_core PUBLIC xcselect)
endif()

# ---------------------------------------------------------------------------
# The `c+` driver executable
# ---------------------------------------------------------------------------
add_executable(c+ compiler/Main.cpp)
target_link_libraries(c+ PRIVATE cplus_core)
set_target_properties(c+ PROPERTIES OUTPUT_NAME "c+")

# ---------------------------------------------------------------------------
# In-process fuzz target for the dependency-free frontend passes.
#
# EXCLUDE_FROM_ALL: ordinary builds never compile it; the fuzz job builds it
# explicitly with `--target cplus_frontend_fuzz`.  It links the same
# cplus_core the driver uses, so an invariant violation it reports is a
# frontend defect and not a harness artefact.
# ---------------------------------------------------------------------------
add_executable(cplus_frontend_fuzz EXCLUDE_FROM_ALL
  tests/compiler/fuzz/frontend_fuzz.cpp)
target_link_libraries(cplus_frontend_fuzz PRIVATE cplus_core)
target_compile_definitions(cplus_frontend_fuzz PRIVATE CPLUS_FUZZ_NO_LIBFUZZER)
target_compile_options(cplus_frontend_fuzz PRIVATE -fno-rtti)

# In-process fuzz target for the Clang-AST based C+ TypeChecker.  Built only
# by the fuzz gate (`--target cplus_typechecker_fuzz`).
add_executable(cplus_typechecker_fuzz EXCLUDE_FROM_ALL
  tests/compiler/fuzz/typechecker_fuzz.cpp)
target_link_libraries(cplus_typechecker_fuzz PRIVATE cplus_core)
target_compile_options(cplus_typechecker_fuzz PRIVATE -fno-rtti)

# ---------------------------------------------------------------------------
# The C+ runtime (linked into produced programs)
# ---------------------------------------------------------------------------
add_library(cplus_runtime STATIC runtime/cplus_runtime.c)
target_include_directories(cplus_runtime PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/runtime/include)
if(NOT MSVC)
  target_link_libraries(cplus_runtime PUBLIC m)
endif()
if(APPLE)
  target_link_libraries(cplus_runtime PUBLIC pthread)
endif()

# The driver needs to locate the host C compiler, the C+ runtime archive and
# the C+ headers at run time.  The compile-time values are defaults; all of
# them can be overridden through environment variables (CPLUS_CLANG,
# CPLUS_INCLUDE, CPLUS_RUNTIME_LIB).
find_program(CPLUS_CLANG_BIN NAMES clang
  PATHS /usr/bin /usr/local/bin
  NO_DEFAULT_PATH)
if(NOT CPLUS_CLANG_BIN)
  set(CPLUS_CLANG_BIN "clang")
endif()
message(STATUS "C+ backend C compiler: ${CPLUS_CLANG_BIN}")

target_compile_definitions(cplus_core PRIVATE
  CPLUS_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
  CPLUS_CONTRACT_PATH="${CMAKE_CURRENT_SOURCE_DIR}/compiler/Analysis/libc_contracts.json"
  CPLUS_INCLUDE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/runtime/include"
  CPLUS_CLANG_BIN="${CPLUS_CLANG_BIN}"
  CPLUS_CLANG_RESOURCE_DIR="${CPLUS_CLANG_RESOURCE_DIR}"
  CPLUS_RUNTIME_LIB="$<TARGET_FILE:cplus_runtime>")
add_dependencies(c+ cplus_runtime)

# Safe-C (`stdlib/safe/...`) programs link libcplus_safecrt.a and
# libcplus_hardened.a automatically, so the `c+` target must produce both
# archives; otherwise the documented README workflow fails to link.  The
# helper scripts are incremental and write into the build tree the driver
# searches next to the compiler binary.
if(NOT MSVC)
  add_custom_target(cplus_safecrt_archive
    COMMAND ${CMAKE_COMMAND} -E env
            "CPLUS_SAFECRT_OUT=${CMAKE_BINARY_DIR}/safe"
            /bin/sh ${CMAKE_CURRENT_SOURCE_DIR}/scripts/build_safecrt.sh
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    COMMENT "Building Safe-C runtime archive (libcplus_safecrt.a)"
    VERBATIM)
  add_custom_target(cplus_hardened_libc_archive
    COMMAND ${CMAKE_COMMAND} -E env
            "CPLUS_LIBC_OUT=${CMAKE_BINARY_DIR}/libc"
            /bin/sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/libc/build_libc.sh
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    COMMENT "Building hardened libc archive (libcplus_hardened.a)"
    VERBATIM)
  add_dependencies(c+ cplus_safecrt_archive cplus_hardened_libc_archive)
endif()

install(TARGETS c+ cplus_runtime
  RUNTIME DESTINATION bin
  ARCHIVE DESTINATION lib)
install(DIRECTORY runtime/include/cplus/ DESTINATION include/cplus
  FILES_MATCHING PATTERN "*.h")
# Expose the top-level C+ stdlib headers under the same `<cplus/...>` include
# namespace as the runtime headers, so `#include <cplus/gfx_sdl3.hp>` works
# without adding the stdlib directory to the search path (issue #1010).
file(GLOB CPLUS_STDLIB_PUBLIC_HEADERS CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/*.hp")
install(FILES ${CPLUS_STDLIB_PUBLIC_HEADERS} DESTINATION include/cplus)
# The driver instruments runtime/cplus_runtime.c (bounds checks) for sanitizer
# builds and looks for it relative to its own install tree.  Ship the source so
# an extracted release tarball can do that without a source checkout; without
# it the installed compiler warns that the runtime is not instrumented.
install(FILES runtime/cplus_runtime.c DESTINATION runtime)
install(FILES compiler/Analysis/libc_contracts.json DESTINATION share/cplus)
# Pinned wasm32-wasi target assets (issue #438): the driver resolves the
# sysroot tarball and runtime objects from share/cplus/wasm in an install tree,
# mirroring website/playground/cplus-wasm in a source checkout.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/website/playground/cplus-wasm/sysroot.tar")
  install(FILES
    website/playground/cplus-wasm/sysroot.tar
    website/playground/cplus-wasm/cplus-runtime.wasmobj
    website/playground/cplus-wasm/mman-shim.wasmobj
    website/playground/cplus-wasm/safelibs-shim.wasmobj
    DESTINATION share/cplus/wasm)
  install(DIRECTORY website/playground/cplus-wasm/src/
    DESTINATION share/cplus/wasm/src
    FILES_MATCHING PATTERN "mman.h")
endif()
install(DIRECTORY stdlib DESTINATION .
  FILES_MATCHING PATTERN "*.h" PATTERN "*.hp" PATTERN "*.cp" PATTERN "*.c" PATTERN "*.md"
  PATTERN "internal_*_test.cp" EXCLUDE)
install(DIRECTORY third_party/ctl/ctl DESTINATION third_party/ctl
  FILES_MATCHING PATTERN "*.h")
# Vendored GUI/media dependencies travel with the SDK, so a user never has to
# install Nuklear, microui, stb or miniaudio separately (only the platform
# libraries SDL3/raylib, which tools/install_deps.sh can install).
foreach(_dep nuklear stb miniaudio yyjson raylib)
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/${_dep}")
    install(DIRECTORY "third_party/${_dep}" DESTINATION third_party
      FILES_MATCHING PATTERN "*.h" PATTERN "*.c")
  endif()
endforeach()
install(DIRECTORY libc/install-include/ DESTINATION include
  FILES_MATCHING PATTERN "*.h")
install(FILES SDK_README.md LICENSE THIRD_PARTY_NOTICES.md DESTINATION .)

# ---------------------------------------------------------------------------
# Package metadata for third-party builds
#
# pkg-config and CMake package files describing the install tree above, so an
# integrator can locate the driver, the headers and the runtime archive without
# hardcoding paths.  Both resolve their paths relative to their own installed
# location, so an extracted release tarball works wherever it is unpacked.
# ---------------------------------------------------------------------------
include(CMakePackageConfigHelpers)

configure_file(cmake/cplus.pc.in
  "${CMAKE_CURRENT_BINARY_DIR}/cplus.pc" @ONLY)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/cplus.pc"
  DESTINATION lib/pkgconfig)

configure_package_config_file(cmake/cplus-config.cmake.in
  "${CMAKE_CURRENT_BINARY_DIR}/cplus-config.cmake"
  INSTALL_DESTINATION lib/cmake/cplus)
write_basic_package_version_file(
  "${CMAKE_CURRENT_BINARY_DIR}/cplus-config-version.cmake"
  VERSION ${PROJECT_VERSION}
  COMPATIBILITY SameMajorVersion)
install(FILES
  "${CMAKE_CURRENT_BINARY_DIR}/cplus-config.cmake"
  "${CMAKE_CURRENT_BINARY_DIR}/cplus-config-version.cmake"
  DESTINATION lib/cmake/cplus)

# ---------------------------------------------------------------------------
# CTest wrappers around the executable test and demo suites
# ---------------------------------------------------------------------------
enable_testing()
add_test(NAME cplus_tests
  COMMAND ${CMAKE_COMMAND} -E env CPLUS_BIN=$<TARGET_FILE:c+>
          /bin/sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_tests.sh)
add_test(NAME issue252_datastack
  COMMAND ${CMAKE_COMMAND} -E env CPLUS_BIN=$<TARGET_FILE:c+>
          /bin/sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/compiler/issue252_datastack/run.sh)
add_test(NAME cplus_internal_visibility
  COMMAND ${CMAKE_COMMAND} -E env CPLUS_BIN=$<TARGET_FILE:c+>
          /bin/sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/stdlib/run_internal_visibility_tests.sh)
# Every retained fuzz input must terminate with the frontend's own verdict:
# a hang or a signal is a regression.  See tests/compiler/fuzz/README.md.
add_test(NAME cplus_fuzz_corpus
  COMMAND ${CMAKE_COMMAND} -E env CPLUS_BIN=$<TARGET_FILE:c+>
          /bin/sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/compiler/fuzz/check_corpus.sh)
# Retained semantic regressions keep their exact verdicts (issue #409).
add_test(NAME cplus_semantic_corpus
  COMMAND ${CMAKE_COMMAND} -E env CPLUS_BIN=$<TARGET_FILE:c+>
          python3 ${CMAKE_CURRENT_SOURCE_DIR}/tests/compiler/fuzz/semantic_fuzz.py
          --replay-corpus ${CMAKE_CURRENT_SOURCE_DIR}/tests/compiler/fuzz/semantic_corpus
          --results ${CMAKE_CURRENT_BINARY_DIR}/semantic-corpus-results --strict)
# The installed tree is what third-party builds consume, so the package
# metadata and the CMake consumer example are exercised against a real
# `cmake --install` of this build.
add_test(NAME sdk_integration
  COMMAND /bin/sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/sdk_metadata.sh
          $<TARGET_FILE:c+> ${CMAKE_CURRENT_BINARY_DIR} ${CMAKE_CURRENT_SOURCE_DIR})

# Deep-validation campaign gates: strict-rule conformance and the collected
# P0/P1/P2 regression reproducers.  (The strict adversarial and runtime
# memory-safety suites remain standalone runners because their cross-platform
# expectations are still being corrected.)
add_test(NAME cplus_strict_rules
  COMMAND ${CMAKE_COMMAND} -E env CPLUS_BIN=$<TARGET_FILE:c+>
          python3 ${CMAKE_CURRENT_SOURCE_DIR}/tests/compiler/strict_rules/run_strict_rules.py)
add_test(NAME cplus_campaign_regression
  COMMAND ${CMAKE_COMMAND} -E env CPLUS_BIN=$<TARGET_FILE:c+>
          python3 ${CMAKE_CURRENT_SOURCE_DIR}/tests/compiler/campaign_regression/run_suite.py)
set_tests_properties(cplus_campaign_regression PROPERTIES RUN_SERIAL TRUE)

# Editor grammars (editors/): the TextMate grammar must list every C+ keyword
# and punctuator the compiler sources define, and the Sublime plist must match
# it.  Pure Python, so it runs without a built compiler.
add_test(NAME editors_grammar
  COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/editors/check_grammar.py)

# The #252 data-stack test binds the thread data stack to _stdlib_tls_datastack
# from the hardened libc archive.  That archive is not a CMake target (it is
# built by tests/libc/build_libc.sh), and the run.sh builds it on demand, so
# make the need explicit here too: serialize with any other test that may be
# producing the same archive rather than letting two of them race.
set_tests_properties(cplus_tests issue252_datastack PROPERTIES
  RESOURCE_LOCK cplus_hardened_libc)
