//===- Main.cpp - C+ compiler driver -----------------------------*- C++ -*-===//
//
// The `c+` command line driver.
//
//   c+ --version
//   c+ main.cp -o app           [--release|--debug] [--legacy-c]
//   c+ -c main.cp -o main.o
//   c+ -fsyntax-only main.cp    [--release|--debug] [--legacy-c]
//   c+ verify main.cp           [--backend frama-c|esbmc|all] [--report json]
//   c+ fmt [-i|--check] main.cp format C+ source
//
//===----------------------------------------------------------------------===//

#include "Driver/Driver.h"
#include "Format.h"
#include "LangFeatures.h"

#include "llvm/Support/FileSystem.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/TargetParser/Host.h"

#include <string>
#include <vector>

using namespace cplus;
using namespace llvm;

namespace {

struct Options {
  TargetKind target = TargetKind::Native;
  std::string command;
  std::string input;
  std::vector<std::string> inputs;
  std::string output;
  std::string emitC;
  Mode mode = Mode::Safe;
  OptMode opt = OptMode::Debug;
  Sanitizer sanitizer = Sanitizer::Undefined;
  bool sanitizerExplicit = false;
  bool autoRuntime = false;
  bool strict = false;
  bool verbose = false;
  // Issue #34: warning-as-error is the default policy; -Werror is accepted but
  // redundant. --legacy-c opts out unless -Werror is explicit.
  bool warningsAsErrors = true;
  bool warningsAsErrorsExplicit = false;
  bool keepTemp = false;
  bool logging = false;
  std::string logLevel = "warn";
  std::string diagnosticsFormat;
  bool disableWarnings = false;
  bool compileOnly = false;
  bool preprocessOnly = false;
  bool assemblyOnly = false;
  bool syntaxOnly = false;
  bool generateDeps = false;
  std::string depFile;
  std::string depTarget;
  std::vector<std::string> extraArgs;
};

void printVersion(raw_ostream &os) {
  os << kLanguageName << " " << kLanguageVersion << "\n";
  os << "Language: C+ (C with memory safety, deterministic RAII, lightweight "
        "classes)\n";
  os << "Backend: host Clang/LLVM\n";
}

bool wantsJsonFormat(int argc, char **argv) {
  for (int j = 1; j < argc; ++j) {
    std::string fmt = argv[j];
    if (fmt == "--")
      break;
    if (fmt == "--json" || fmt == "--format=json")
      return true;
    if (fmt == "--format" && j + 1 < argc &&
        std::string(argv[j + 1]) == "json")
      return true;
  }
  return false;
}

void printJsonStringOrNull(raw_ostream &os, const char *value) {
  if (value && *value)
    os << '"' << value << '"';
  else
    os << "null";
}

void printVersionJson(raw_ostream &os) {
  std::string triple = sys::getDefaultTargetTriple();
  os << "{\"schema\":\"cplus.version/1\""
     << ",\"compiler_version\":\"" << kLanguageVersion << "\""
     << ",\"language_version\":\"" << kLanguageVersion << "\""
     << ",\"target_triple\":\"" << triple << "\""
     << ",\"git_sha\":";
  printJsonStringOrNull(os, CPLUS_BUILD_GIT_SHA);
  os << ",\"build_id\":";
  printJsonStringOrNull(os, CPLUS_BUILD_ID);
  os << "}\n";
}

void printUsage(raw_ostream &os) {
  os << "usage: c+ [options] file...\n\n";
  os << "extensions: .cp/.hp recommended for modern C+; .c/.h remain supported\n\n";
  os << "examples:\n";
  os << "  c+ main.cp -o app        lower C+ and link a native executable\n";
  os << "  c+ main.cp               link the default output a.out\n";
  os << "  c+ -c main.cp -o main.o  compile to an object file\n";
  os << "  c+ -fsyntax-only main.cp lower and type-check without writing output\n";
  os << "  c+ fmt main.cp           format C+ source (stdout; -i rewrites,\n";
  os << "                           --check exits 1 when a file is not formatted)\n\n";
  os << "options:\n";
  os << "  -o <file>        output path (default: a.out, or <stem>.o with -c)\n";
  os << "  -c               compile only; do not link\n";
  os << "  -S               compile to assembly\n";
  os << "  -E               write the lowered C source to stdout (or -o <file>)\n";
  os << "  -fsyntax-only    lower and type-check without writing output\n";
  os << "  -O0              debug mode: -O0 plus debug info (default)\n";
  os << "  -O1 -O2 -O3 -Os  release mode: -O2 (runtime safety checks stay on)\n";
  os << "  -I <dir>         add an include directory\n";
  os << "  -D <name>[=val]  define a preprocessor macro\n";
  os << "  -U <name>        undefine a preprocessor macro\n";
  os << "  -L <dir>         add a library search directory\n";
  os << "  -l <lib>         link a library\n";
  os << "  -w               suppress backend warnings in --legacy-c only; never\n";
  os << "                   suppresses C+ diagnostics or safety gates in Safe mode\n";
  os << "  -Werror          accepted for compatibility; warnings are already errors\n";
  os << "  --no-werror      opt out of warning-as-error (diagnostic only; not a safety\n";
  os << "                   gate, and unavailable as a proof in STRICT mode)\n";
  os << "  --release        -O2 (runtime safety checks stay on)\n";
  os << "  --debug          -O0 plus debug info (default)\n";
  os << "  --legacy-c       legacy C compatibility mode (NOT memory safe)\n";
  os << "  --default        DEFAULT mode: report proven errors, warn if unverified\n";
  os << "  --strict         STRICT mode: reject unverified operations (fail closed)\n";
  os << "  --sanitize=LIST  comma-separated: none|address|undefined|memory|thread|\n";
  os << "                   leak|cfi|integer (Safe mode defaults to undefined)\n";
  os << "  --no-sanitize    plain unsanitized build (alias: --sanitize=none)\n";
  os << "  --auto-runtime   runtime safety violations become catchable C+ exceptions "
        "inside try/catch; fatal when no handler exists\n";
  os << "  -MMD -MF <file>  write make-style header dependencies; with -c -o\n";
  os << "                   <object> the file defaults to <object>.d, and\n";
  os << "                   -MT <target> overrides the rule's target name\n";
  os << "  --emit-c <file>  write the lowered C source for inspection\n";
  os << "  --keep-temp      keep the generated C file\n";
  os << "  --diagnostics-format=json\n";
  os << "                   emit one JSON diagnostics record on stdout (exit codes\n";
  os << "                   unchanged; not available while running a built program)\n";
  os << "  --verbose        show the backend command line\n";
  os << "  --log            enable compiler/runtime logging (off by default)\n";
  os << "  --log-level LVL  trace|debug|info|warn|error|fatal (default warn)\n";
  os << "  --print-sanitizers  print sanitizer names and backend, no build\n";
  os << "  --target=<name>  compilation target: native (default), wasm32-wasi\n";
  os << "                   or wasm32-emscripten (browser WebAssembly: SDL3 + "
        "WebGPU)\n";
  os << "  --print-targets  list the supported targets, no build\n";
  os << "  --print-target-capabilities[=<name>]\n";
  os << "                   print one target's capability matrix, no build\n";
  os << "  --version        print version information\n";
  os << "  --version --format=json\n";
  os << "                   print version information as one JSON object\n";
  os << "  --help           print this message\n";
  os << "  --               pass the remaining arguments to the C compiler\n";
}

// `c+ verify` dispatches to tools/verify/cplus-verify.sh so the verification
// orchestration lives out-of-tree as plain, toolable scripts. The remaining
// arguments are forwarded verbatim; the driver only appends the path of this
// binary so the script lowers with the same compiler that was invoked.
int runVerify(int argc, char **argv) {
  std::string root = findSourceRoot();
  if (root.empty()) {
    errs() << "error: cannot locate the C+ source tree (set CPLUS_ROOT)\n";
    return 2;
  }
  std::string script = root + "/tools/verify/cplus-verify.sh";
  if (!llvm::sys::fs::exists(script)) {
    errs() << "error: " << script << " not found\n";
    return 2;
  }
  std::string exe = llvm::sys::fs::getMainExecutable("c+", nullptr);
  std::vector<std::string> storage;
  storage.push_back("/bin/sh");
  storage.push_back(script);
  storage.push_back("--cplus");
  storage.push_back(exe);
  for (int i = 0; i < argc; ++i)
    storage.push_back(argv[i]);
  std::vector<StringRef> args;
  for (const auto &a : storage)
    args.push_back(a);
  int rc = llvm::sys::ExecuteAndWait("/bin/sh", args);
  if (rc < 0)
    return 2;
  return rc;
}

/// Parts of the invocation the JSON diagnostics record reports when the
/// command line is rejected while options are parsed (#1048).
struct CliInvocationInfo {
  bool json = false;
  std::string command = "build";
  std::vector<std::string> inputs;
};

CliInvocationInfo scanInvocation(int argc, char **argv) {
  CliInvocationInfo info;
  bool syntaxOnly = false;
  std::vector<std::string> positional;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--")
      break;
    if (a == "--diagnostics-format=json") {
      info.json = true;
      continue;
    }
    if (a == "--diagnostics-format") {
      if (i + 1 < argc && std::string(argv[++i]) == "json")
        info.json = true;
      continue;
    }
    if (a == "-fsyntax-only") {
      syntaxOnly = true;
      continue;
    }
    if (a == "-I" || a == "-D" || a == "-U" || a == "-L" || a == "-l" ||
        a == "-isysroot" || a == "-isystem" || a == "-iquote" ||
        a == "-idirafter" || a == "-include" || a == "-imacros" ||
        a == "-arch" || a == "-target" || a == "-o" || a == "-x" ||
        a == "-MF" || a == "-MT" || a == "-MQ" || a == "--emit-c" ||
        a == "--target" || a == "--sysroot" || a == "--ld-path" ||
        a == "--language" || a == "--sanitize" || a == "--log-level" ||
        a == "--format" || a == "-framework" || a == "-weak_framework") {
      if (i + 1 < argc)
        ++i;
      continue;
    }
    if (a.size() > 1 && a[0] == '-')
      continue;
    positional.push_back(a);
  }
  if (!positional.empty() && (positional[0] == "build" ||
                              positional[0] == "run" ||
                              positional[0] == "check")) {
    info.command = positional[0];
    info.inputs.assign(positional.begin() + 1, positional.end());
  } else {
    info.inputs = positional;
  }
  if (syntaxOnly)
    info.command = "check";
  return info;
}

/// Emit the single JSON diagnostics record for a rejection answered while the
/// command line is parsed (#1048); returns 1 as the process exit code.
int rejectInvocation(const CliInvocationInfo &info, const std::string &message) {
  return emitDiagnosticsFailureRecord(info.command, info.inputs, message, 1,
                                      info.json, outs());
}

} // namespace

int main(int argc, char **argv) {
  InitLLVM X(argc, argv);

  if (argc >= 2 && std::string(argv[1]) == "verify" &&
      !llvm::sys::fs::exists(argv[1]))
    return runVerify(argc - 2, argv + 2);

  // `c+ fmt` is a source-formatter command, not a compilation: it needs no
  // backend or driver options and is dispatched before option parsing.
  if (argc >= 2 && std::string(argv[1]) == "fmt" &&
      !llvm::sys::fs::exists(argv[1]))
    return runFormatCommand(argc - 2, argv + 2, outs(), errs());

  Options opts;
  const CliInvocationInfo invocation = scanInvocation(argc, argv);
  std::vector<std::string> positional;
  bool passThrough = false;
  bool hasLinkInput = false;
  bool linkOnly = false;

  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (passThrough) {
      opts.extraArgs.emplace_back(a);
      continue;
    }
    if (a == "--version" || a == "-V") {
      bool json = false;
      for (int j = 1; j < argc; ++j) {
        std::string fmt = argv[j];
        if (fmt == "--")
          break;
        if (fmt == "--json" || fmt == "--format=json") {
          json = true;
        } else if (fmt == "--format") {
          if (j + 1 >= argc) {
            errs() << "error: --format requires a value\n";
            return 1;
          }
          fmt = argv[++j];
          if (fmt != "json") {
            errs() << "error: invalid version format '" << fmt
                   << "' (expected json)\n";
            return 1;
          }
          json = true;
        } else if (fmt.rfind("--format=", 0) == 0) {
          errs() << "error: invalid version format '"
                 << fmt.substr(strlen("--format="))
                 << "' (expected json)\n";
          return 1;
        }
      }
      if (json)
        printVersionJson(outs());
      else
        printVersion(outs());
      return 0;
    }
    if (a == "--print-sanitizers" || a == "--list-sanitizers") {
      // Diagnostic-only: no input file, capability probe or build is needed.
      printSanitizerInfo(outs());
      return 0;
    }
    if (a == "--print-targets") {
      printTargets(outs(), wantsJsonFormat(argc, argv));
      return 0;
    }
    if (a == "--print-target-capabilities" ||
        a.rfind("--print-target-capabilities=", 0) == 0) {
      std::string name;
      if (a.rfind("--print-target-capabilities=", 0) == 0)
        name = a.substr(strlen("--print-target-capabilities="));
      else if (i + 1 < argc && argv[i + 1][0] != '-')
        name = argv[++i];
      if (name.empty()) {
        errs() << "error: --print-target-capabilities requires a target name "
                  "(native, wasm32-wasi or wasm32-emscripten)\n";
        return 1;
      }
      if (!printTargetCapabilities(name, outs(), wantsJsonFormat(argc, argv))) {
        errs() << "error: unknown target '" << name
               << "' (supported targets: native, wasm32-wasi, "
                  "wasm32-emscripten)\n";
        return 1;
      }
      return 0;
    }
    if (a == "--help" || a == "-h") {
      printUsage(outs());
      return 0;
    }
    if (a == "--") {
      passThrough = true;
      continue;
    }
    if (a == "--release") {
      opts.opt = OptMode::Release;
      continue;
    }
    if (a == "--debug") {
      opts.opt = OptMode::Debug;
      continue;
    }
    if (a == "--legacy-c" || a == "--legacy") {
      opts.mode = Mode::LegacyC;
      continue;
    }
    if (a == "--strict") {
      opts.strict = true;
      continue;
    }
    if (a == "--default") {
      opts.strict = false;
      continue;
    }
    if (a == "--sanitize" || a.rfind("--sanitize=", 0) == 0 ||
        a.rfind("-fsanitize=", 0) == 0) {
      std::string value;
      if (a == "--sanitize") {
        if (i + 1 >= argc) {
          errs() << "error: --sanitize requires a value\n";
          return rejectInvocation(invocation, "--sanitize requires a value");
        }
        value = argv[++i];
      } else if (a.rfind("-fsanitize=", 0) == 0) {
        value = a.substr(strlen("-fsanitize="));
      } else {
        value = a.substr(strlen("--sanitize="));
      }
      Sanitizer selected = Sanitizer::None;
      size_t pos = 0;
      while (pos <= value.size()) {
        size_t comma = value.find_first_of(",+", pos);
        std::string name = value.substr(
            pos, comma == std::string::npos ? std::string::npos : comma - pos);
        if (name == "none" || name == "off") {
          selected = Sanitizer::None;
        } else if (name == "address" || name == "asan") {
          selected = selected | Sanitizer::Address;
        } else if (name == "undefined" || name == "ubsan") {
          selected = selected | Sanitizer::Undefined;
        } else if (name == "memory" || name == "msan") {
          selected = selected | Sanitizer::Memory;
        } else if (name == "thread" || name == "tsan") {
          selected = selected | Sanitizer::Thread;
        } else if (name == "leak" || name == "lsan") {
          selected = selected | Sanitizer::Leak;
        } else if (name == "cfi") {
          selected = selected | Sanitizer::Cfi;
        } else if (name == "integer" || name == "unsigned" ||
                   name == "unsigned-integer-overflow") {
          selected = selected | Sanitizer::Integer;
        } else if (name == "all") {
          selected = Sanitizer::Address | Sanitizer::Undefined |
                     Sanitizer::Thread | Sanitizer::Leak | Sanitizer::Cfi |
                     Sanitizer::Integer;
        } else {
          errs() << "error: invalid sanitizer '" << name
                 << "' (expected none|address|undefined|memory|thread|leak|"
                    "cfi|integer)\n";
          return rejectInvocation(
              invocation, "invalid sanitizer '" + name +
                              "' (expected none|address|undefined|memory|"
                              "thread|leak|cfi|integer)");
        }
        if (comma == std::string::npos)
          break;
        pos = comma + 1;
      }
      opts.sanitizer = selected;
      opts.sanitizerExplicit = true;
      continue;
    }
    if (a == "--no-sanitize") {
      opts.sanitizer = Sanitizer::None;
      opts.sanitizerExplicit = true;
      continue;
    }
    if (a == "--auto-runtime") {
      // Driver option only: consumed here so it never reaches extraArgs (and
      // therefore never trips the STRICT pass-through allow-list).
      opts.autoRuntime = true;
      continue;
    }
    if (a == "-Werror") {
      opts.warningsAsErrors = true;
      opts.warningsAsErrorsExplicit = true;
      continue;
    }
    if (a == "--no-werror") {
      opts.warningsAsErrors = false;
      continue;
    }
    if (a == "--verbose" || a == "-v") {
      opts.verbose = true;
      continue;
    }
    // gcc/g++ compatible short options
    if (a == "-w") {
      opts.disableWarnings = true;
      continue;
    }
    if (a == "-c") {
      opts.compileOnly = true;
      continue;
    }
    if (a == "-E") {
      opts.preprocessOnly = true;
      continue;
    }
    if (a == "-S") {
      opts.assemblyOnly = true;
      continue;
    }
    if (a == "-fsyntax-only") {
      opts.syntaxOnly = true;
      continue;
    }
    if (a == "-O" || a == "-O1" || a == "-O2" || a == "-O3" || a == "-Os" ||
        a == "-Oz" || a == "-Og") {
      opts.opt = OptMode::Release;
      continue;
    }
    if (a == "-O0") {
      opts.opt = OptMode::Debug;
      continue;
    }
    if (a == "--log") {
      opts.logging = true;
      continue;
    }
    if (a == "--log-level") {
      if (i + 1 >= argc) {
        errs() << "error: --log-level requires a value\n";
        return rejectInvocation(invocation, "--log-level requires a value");
      }
      opts.logLevel = argv[++i];
      continue;
    }
    if (a == "--keep-temp") {
      opts.keepTemp = true;
      continue;
    }
    if (a == "-o") {
      if (i + 1 >= argc) {
        errs() << "error: -o requires a value\n";
        return rejectInvocation(invocation, "-o requires a value");
      }
      opts.output = argv[++i];
      continue;
    }
    // gcc-style two-token options: -I dir, -D NAME, -U NAME, -L dir, -l lib,
    // -x language.  Consuming the value here prevents it from being mistaken
    // for a subcommand or source file, and forwarding -x preserves Driver.cpp's
    // --strict rejection of language-override flags.
    if (a == "-x") {
      if (i + 1 >= argc) {
        errs() << "error: -x requires a language argument\n";
        return rejectInvocation(invocation, "-x requires a language argument");
      }
      std::string value = argv[++i];
      static const char *const kValidLangs[] = {
          "c",         "c++",           "c-header",
          "c++-header", "cpp-output",   "c++-cpp-output",
          "objective-c", "objective-c++", "assembler",
          "assembler-with-cpp", "none"};
      bool validLang = false;
      for (const char *lang : kValidLangs) {
        if (value == lang) {
          validLang = true;
          break;
        }
      }
      if (!validLang) {
        errs() << "error: invalid language '" << value << "' for -x\n";
        return rejectInvocation(invocation,
                                "invalid language '" + value + "' for -x");
      }
      opts.extraArgs.emplace_back(a);
      opts.extraArgs.emplace_back(value);
      continue;
    }
    // -framework/-weak_framework take a following token. Both must be link
    // args, never source inputs: a bare "Cocoa" positional would otherwise be
    // lowered as C+ source.
    if (a == "-framework" || a == "-weak_framework") {
      if (i + 1 >= argc) {
        errs() << "error: " << a << " requires a value\n";
        return rejectInvocation(invocation, a + " requires a value");
      }
      opts.extraArgs.emplace_back(a);
      opts.extraArgs.emplace_back(argv[++i]);
      continue;
    }
    // A bare library/object path is a linker input, not a source file. Without
    // this, c+ tries to lower a 5 MB .a archive as C+ source and the tokenizer
    // scans it quadratically for minutes.
    auto isLinkInputArg = [](const std::string &s) {
      auto ends = [&](const char *suffix) {
        size_t n = std::strlen(suffix);
        return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
      };
      return ends(".a") || ends(".so") || ends(".dylib") || ends(".lib") ||
             ends(".o") || ends(".obj") || ends(".tbd");
    };
    if (isLinkInputArg(a)) {
      hasLinkInput = true;
      opts.extraArgs.emplace_back(a);
      continue;
    }
    if (a == "-I" || a == "-D" || a == "-U" || a == "-L" || a == "-l" ||
        a == "-isysroot" || a == "-isystem" || a == "-iquote" ||
        a == "-idirafter" || a == "-include" || a == "-imacros" ||
        a == "-arch" || a == "-target") {
      if (i + 1 >= argc) {
        errs() << "error: " << a << " requires a value\n";
        return rejectInvocation(invocation, a + " requires a value");
      }
      std::string value = argv[++i];
      opts.extraArgs.emplace_back(a);
      opts.extraArgs.emplace_back(value);
      continue;
    }
    if (a == "--diagnostics-format" || a.rfind("--diagnostics-format=", 0) == 0) {
      std::string value;
      if (a == "--diagnostics-format") {
        if (i + 1 >= argc) {
          errs() << "error: --diagnostics-format requires a value\n";
          return rejectInvocation(invocation,
                                  "--diagnostics-format requires a value");
        }
        value = argv[++i];
      } else {
        value = a.substr(strlen("--diagnostics-format="));
      }
      if (value != "json") {
        errs() << "error: invalid diagnostics format '" << value
               << "' (expected json)\n";
        return rejectInvocation(invocation, "invalid diagnostics format '" +
                                                value + "' (expected json)");
      }
      opts.diagnosticsFormat = value;
      continue;
    }
    if (a == "--emit-c") {
      if (i + 1 >= argc) {
        errs() << "error: --emit-c requires a value\n";
        return rejectInvocation(invocation, "--emit-c requires a value");
      }
      opts.emitC = argv[++i];
      continue;
    }
    // Make-style dependency generation (gcc -MMD/-MD/-MF/-MT vocabulary).
    if (a == "-MMD" || a == "-MD") {
      opts.generateDeps = true;
      continue;
    }
    if (a == "-MF" || a.rfind("-MF", 0) == 0) {
      if (a == "-MF") {
        if (i + 1 >= argc) {
          errs() << "error: -MF requires a value\n";
          return rejectInvocation(invocation, "-MF requires a value");
        }
        opts.depFile = argv[++i];
      } else {
        opts.depFile = a.substr(3);
      }
      continue;
    }
    if (a == "-MT" || a == "-MQ" || a.rfind("-MT", 0) == 0 ||
        a.rfind("-MQ", 0) == 0) {
      if (a == "-MT" || a == "-MQ") {
        if (i + 1 >= argc) {
          errs() << "error: " << a << " requires a value\n";
          return rejectInvocation(invocation, a + " requires a value");
        }
        opts.depTarget = argv[++i];
      } else {
        opts.depTarget = a.substr(3);
      }
      continue;
    }
    // Target selection is driver-owned: only the defined targets are accepted,
    // and the flag never reaches the backend pass-through list.
    if (a == "--target" || a.rfind("--target=", 0) == 0) {
      std::string value;
      if (a == "--target") {
        if (i + 1 >= argc) {
          errs() << "error: --target requires a value\n";
          return rejectInvocation(invocation, "--target requires a value");
        }
        value = argv[++i];
      } else {
        value = a.substr(strlen("--target="));
      }
      std::string terr;
      if (!parseTargetName(value, &opts.target, &terr)) {
        errs() << "error: " << terr << "\n";
        return rejectInvocation(invocation, terr);
      }
      continue;
    }
    // Long-form clang options are not accepted as user flags, but they must
    // reach the driver's pass-through gates so STRICT produces its own
    // diagnostic instead of an opaque unknown-option error.
    if (a == "--sysroot" || a == "--ld-path" || a == "--language") {
      if (i + 1 >= argc) {
        errs() << "error: " << a << " requires a value\n";
        return rejectInvocation(invocation, a + " requires a value");
      }
      opts.extraArgs.emplace_back(a);
      opts.extraArgs.emplace_back(argv[++i]);
      continue;
    }
    if (a.rfind("--sysroot=", 0) == 0 || a.rfind("--ld-path=", 0) == 0 ||
        a.rfind("--language=", 0) == 0 || a.rfind("-Xclang", 0) == 0) {
      opts.extraArgs.emplace_back(a);
      continue;
    }
    // Pass through common gcc/g++ options unchanged.
    if (a.rfind("-I", 0) == 0 || a.rfind("-D", 0) == 0 ||
        a.rfind("-U", 0) == 0 || a.rfind("-l", 0) == 0 ||
        a.rfind("-L", 0) == 0 || a.rfind("-std=", 0) == 0 ||
        a.rfind("--std=", 0) == 0 ||
        a.rfind("-W", 0) == 0 || a.rfind("-f", 0) == 0 ||
        a.rfind("-m", 0) == 0 || a.rfind("-g", 0) == 0 ||
        a.rfind("-isysroot", 0) == 0 || a.rfind("-isystem", 0) == 0 ||
        a.rfind("-Wl,", 0) == 0 ||
        a == "-pthread" || a == "-shared" || a == "-static" ||
        a == "-pedantic" || a == "-ansi" || a == "-pipe") {
      opts.extraArgs.emplace_back(a);
      continue;
    }
    if (a.size() > 1 && a[0] == '-' && a != "-") {
      errs() << "error: unknown option '" << a << "'\n";
      errs() << "try 'c+ --help' for supported options\n";
      return rejectInvocation(invocation, "unknown option '" + a + "'");
    }
    positional.emplace_back(a);
  }

  if (positional.empty()) {
    if (opts.syntaxOnly) {
      errs() << "error: no input files\n";
      return rejectInvocation(invocation, "no input files");
    }
    // Issue #881: object files and archives are link-only inputs. When they
    // are the sole inputs this is a separate-compilation link step, not an
    // empty invocation.
    if (!hasLinkInput || opts.compileOnly || opts.assemblyOnly ||
        opts.preprocessOnly) {
      printUsage(errs());
      return rejectInvocation(invocation, "no input files");
    }
    opts.command = "build";
    linkOnly = true;
  } else {
    // A directory cannot be a source file, so a `build/`, `run/` or `check/`
    // directory in the CWD must not shadow the legacy subcommand. Only an
    // existing regular file with the command's name is treated as an input.
    auto isExistingSourceFile = [](const std::string &s) {
      llvm::sys::fs::file_status st;
      if (llvm::sys::fs::status(s, st))
        return false;
      return st.type() == llvm::sys::fs::file_type::regular_file;
    };
    if (positional[0] == "help" && !isExistingSourceFile(positional[0])) {
      printUsage(outs());
      return 0;
    }

    // `build`, `run` and `check` remain accepted as legacy aliases only when
    // the first word is not an existing regular file, so a source file named
    // `build` or `check` still compiles as a normal input.
    auto isLegacyCommand = [](const std::string &s) {
      return s == "build" || s == "run" || s == "check";
    };
    if (isLegacyCommand(positional[0]) &&
        !isExistingSourceFile(positional[0])) {
      opts.command = positional[0];
      for (size_t i = 1; i < positional.size(); ++i)
        opts.inputs.push_back(positional[i]);
    } else {
      opts.command = opts.syntaxOnly ? "check" : "build";
      for (const auto &arg : positional)
        opts.inputs.push_back(arg);
    }
    if (opts.syntaxOnly)
      opts.command = "check";
    if (!opts.inputs.empty())
      opts.input = opts.inputs[0];
  }

  if (opts.command != "build" && opts.command != "run" &&
      opts.command != "check") {
    errs() << "error: unknown command '" << opts.command << "'\n";
    printUsage(errs());
    return rejectInvocation(invocation,
                            "unknown command '" + opts.command + "'");
  }

  if (opts.input.empty() && !linkOnly) {
    errs() << "error: no input files\n";
    return rejectInvocation(invocation, "no input files");
  }

  // `run` forwards the program's stdout, so a diagnostics record on the same
  // stream could not be told apart from program output. Build first, then run
  // the artifact, when a machine-readable record is wanted.
  if (opts.generateDeps && opts.command != "build") {
    errs() << "error: -MMD/-MD dependency generation is only supported for "
              "builds (use 'c+ -c' with 'c+ check' separately)\n";
    return rejectInvocation(
        invocation, "-MMD/-MD dependency generation is only supported for "
                    "builds (use 'c+ -c' with 'c+ check' separately)");
  }

  if (opts.command == "run" && !opts.diagnosticsFormat.empty()) {
    errs() << "error: --diagnostics-format cannot be combined with `run`: the "
              "program's own stdout would be interleaved with the record; use "
              "`c+` and execute the artifact separately\n";
    return rejectInvocation(
        invocation, "--diagnostics-format cannot be combined with `run`: the "
                    "program's own stdout would be interleaved with the "
                    "record; use `c+` and execute the artifact separately");
  }

  if (opts.output.empty())
    opts.output.clear(); // driver picks a default

  // Issue #34: --legacy-c is the explicit compatibility escape hatch and must
  // not inherit the default warning-as-error policy by accident. An explicit
  // -Werror still promotes warnings there, as documented.
  if (opts.mode == Mode::LegacyC && !opts.warningsAsErrorsExplicit)
    opts.warningsAsErrors = false;

  DriverOptions d;
  d.target = opts.target;
  d.command = opts.command;
  d.input = opts.input;
  d.inputs = opts.inputs;
  d.output = opts.output;
  d.emitC = opts.emitC;
  d.mode = opts.mode;
  d.opt = opts.opt;
  d.sanitizer = opts.sanitizer;
  d.sanitizerExplicit = opts.sanitizerExplicit;
  d.autoRuntime = opts.autoRuntime;
  d.strict = opts.strict;
  d.verbose = opts.verbose;
  d.warningsAsErrors = opts.warningsAsErrors;
  d.warningsAsErrorsExplicit = opts.warningsAsErrorsExplicit;
  d.keepTemp = opts.keepTemp;
  d.extraArgs = opts.extraArgs;
  d.logging = opts.logging;
  d.logLevel = opts.logLevel;
  d.diagnosticsFormat = opts.diagnosticsFormat;
  d.disableWarnings = opts.disableWarnings;
  d.compileOnly = opts.compileOnly;
  d.preprocessOnly = opts.preprocessOnly;
  d.assemblyOnly = opts.assemblyOnly;
  d.generateDeps = opts.generateDeps;
  d.depFile = opts.depFile;
  d.depTarget = opts.depTarget;
  return runDriver(d, outs(), errs());
}
