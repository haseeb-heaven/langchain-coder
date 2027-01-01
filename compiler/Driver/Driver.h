//===- Driver.h - C+ compiler driver -----------------------------*- C++ -*-===//
//
// The C+ driver orchestrates the compilation pipeline:
//
//   1. Read the .c source.
//   2. Lower C+ constructs (resource/class/managed/owned/RAII) to plain C.
//   3. Hand the lowered C to an existing C compiler + linker.
//
// We deliberately reuse the host C compiler for parsing type-checking, code
// generation, optimisation and linking instead of reimplementing them.
//
//===----------------------------------------------------------------------===//

#ifndef CPLUS_DRIVER_H
#define CPLUS_DRIVER_H

#include "Diagnostics.h"
#include "LangFeatures.h"

namespace llvm { class raw_ostream; }
#include <string>
#include <vector>

namespace cplus {

/// Runtime sanitizers selected for the generated binary. These are added to
/// BOTH the compile and the final link command lines. Values are a bitmask so
/// compatible combinations can be expressed.
enum class Sanitizer : unsigned {
  None = 0,
  Address = 1u << 0,   ///< AddressSanitizer
  Undefined = 1u << 1, ///< UndefinedBehaviorSanitizer
  Memory = 1u << 2,    ///< MemorySanitizer (Linux x86-64 only)
  Thread = 1u << 3,    ///< ThreadSanitizer
  Leak = 1u << 4,      ///< LeakSanitizer
  Cfi = 1u << 5,       ///< Control Flow Integrity (requires LTO)
  Integer = 1u << 6,   ///< unsigned overflow / suspicious conversions
};

inline Sanitizer operator|(Sanitizer a, Sanitizer b) {
  return static_cast<Sanitizer>(static_cast<unsigned>(a) |
                                static_cast<unsigned>(b));
}
inline Sanitizer operator&(Sanitizer a, Sanitizer b) {
  return static_cast<Sanitizer>(static_cast<unsigned>(a) &
                                static_cast<unsigned>(b));
}
inline bool wants(Sanitizer set, Sanitizer bit) {
  return (set & bit) != Sanitizer::None;
}
inline Sanitizer bothAsanUbsan() {
  return Sanitizer::Address | Sanitizer::Undefined;
}

/// Compilation targets the driver knows how to produce.
enum class TargetKind {
  Native,           ///< host target (default)
  Wasm32Wasi,       ///< wasm32-wasi (WASI preview1, pinned sysroot + runtime)
  Wasm32Emscripten, ///< wasm32-emscripten (browser WebAssembly via Emscripten)
};

struct DriverOptions {
  TargetKind target = TargetKind::Native;
  std::string command; // "build", "run", "check"
  std::string input;
  std::vector<std::string> inputs;
  std::string output;
  std::string emitC; // if non-empty, write the lowered C here
  Mode mode = Mode::Safe;
  OptMode opt = OptMode::Debug;
  // Safe mode defaults to UBSan; --sanitize=... overrides, --sanitize=none
  // disables all runtime sanitizers.
  Sanitizer sanitizer = Sanitizer::Undefined;
  bool sanitizerExplicit = false;
  // Opt-in: runtime safety violations become catchable C+ exceptions inside
  // try/catch and stay fatal when no handler exists. Driver option only; never
  // forwarded as a pass-through token to the C backend.
  bool autoRuntime = false;
  // DEFAULT (false): report proven errors, warn on unverified operations.
  // STRICT (true): reject unverified operations rather than warn.
  bool strict = false;
  bool verbose = false;
  // Issue #34: every C+ warning is fatal by default. --legacy-c keeps plain-C
  // behaviour unless -Werror is requested explicitly; -w never suppresses C+
  // diagnostics in Safe mode.
  bool warningsAsErrors = true;
  bool warningsAsErrorsExplicit = false; // -Werror was requested explicitly
  bool keepTemp = false;
  bool logging = false;
  std::string logLevel = "warn";
  bool disableWarnings = false; // -w; backend scope only in --legacy-c
  bool compileOnly = false;
  bool preprocessOnly = false;
  bool assemblyOnly = false;
  // --diagnostics-format=json: emit one machine-readable record on stdout
  // describing the C+ diagnostics, instead of relying on the rendered text.
  // Empty means the human format, which is unchanged. The exit code is the
  // same in both modes; the record never replaces it.
  std::string diagnosticsFormat;
  // -MMD/-MD: write a make-style dependency file for the source, naming the
  // original C+ input (never the lowered temporary C file) and the headers it
  // includes. -MF selects the path (-c -o <object> defaults to <object>.d),
  // -MT overrides the target name.
  bool generateDeps = false;
  std::string depFile;
  std::string depTarget;
  std::vector<std::string> extraArgs;
};

/// Render collected C+ diagnostics in a stable, grep-friendly form.
void printDiagnostics(const DiagnosticEngine &diags, llvm::raw_ostream &os,
                      const std::string &inputName);

/// Run the requested driver command.  Returns a process exit code.
int runDriver(const DriverOptions &opts, llvm::raw_ostream &os,
              llvm::raw_ostream &errs);

/// Write the single `cplus.diagnostics/1` failure record for an invocation the
/// CLI rejected while parsing options, before runDriver() runs (#1048). Emits
/// nothing unless jsonMode is set; always returns `code`.
int emitDiagnosticsFailureRecord(const std::string &command,
                                 const std::vector<std::string> &inputs,
                                 const std::string &message, int code,
                                 bool jsonMode, llvm::raw_ostream &os);

/// Resolve the host C compiler used as the C+ backend.
std::string findClangBinary();

/// Print a short, build-free diagnostic listing every sanitizer name accepted
/// by `--sanitize=`, the disable aliases, the Safe-mode default and the backend
/// resolved by findClangBinary(). Used by `--print-sanitizers`.
void printSanitizerInfo(llvm::raw_ostream &os);

/// Resolve one `--target=` value to a TargetKind. `native` and the host triple
/// select the host target; anything else is reported through `error`.
bool parseTargetName(const std::string &value, TargetKind *out,
                     std::string *error);

/// List the supported targets (`--print-targets`).
void printTargets(llvm::raw_ostream &os, bool json);

/// Print the capability matrix for one target (`--print-target-capabilities`).
/// Returns false for an unknown target name.
bool printTargetCapabilities(const std::string &target, llvm::raw_ostream &os,
                             bool json);

/// Resolve the directory containing the C+ runtime headers.
std::string findCPlusIncludeDir();

/// Resolve the C+ runtime static library, or an empty string if unavailable.
std::string findCPlusRuntimeLib();

/// Directory that holds tests/, demos/, benchmarks/.
/// `trustEnvRoot == false` ignores the CPLUS_ROOT environment override;
/// STRICT Safe mode uses that form for every security-critical lookup.
std::string findSourceRoot(bool trustEnvRoot = true);

} // namespace cplus

#endif // CPLUS_DRIVER_H
