//===- Driver.cpp - C+ compile pipeline -------------------------*- C++ -*-===//

#include "Driver/Driver.h"
#include "Driver/TempSupport.h"

#include "Analysis/OwnershipAnalysis.h"
#include "Analysis/InterfaceManifest.h"
#include "Sema/CPlusLexer.h"
#include "Sema/CPlusRewriter.h"
#include "Sema/NonNullCheck.h"
#include "Sema/RaiiLowering.h"
#include "Sema/StaticBoundsCheck.h"
#include "Sema/StlTemplateLowering.h"
#include "Sema/AstSafetyCheck.h"

#include "cplus/clog.h"
#undef TRACE
#undef DEBUG
#undef INFO
#undef WARN
#undef ERROR
#undef FATAL

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/SHA1.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/TargetParser/Host.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <system_error>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#else
#include <unistd.h>
#endif

// Needed to pass an explicitly constructed environment to ExecuteAndWait.
// The sanitizer probe overrides ASAN_OPTIONS/UBSAN_OPTIONS without a shell.
// Must be at global scope: the POSIX symbol has external linkage.
#ifndef _WIN32
extern char **environ;
#endif

/// The current process environment as "KEY=VALUE" strings.  The POSIX
/// `environ` symbol does not exist in the Windows CRT, where the environment
/// is reached through _environ (a macro over __p__environ()).
static std::vector<std::string> processEnvironment() {
#ifdef _WIN32
  char ***envp = __p__environ();
  char **entries = envp ? *envp : nullptr;
#else
  char **entries = environ;
#endif
  std::vector<std::string> out;
  for (char **e = entries; e && *e; ++e)
    out.emplace_back(*e);
  return out;
}

namespace cplus {

namespace {

static bool g_logEnabled = false;
static int g_logLevel = 3; // CLOG_WARN

/// The obvious-null diagnostic is scoped to modern C+ sources (.cp/.hp).
/// Plain C (.c/.h) keeps its exact C meaning in both Safe and legacy modes.
static bool isModernCPlusSource(const std::string &path) {
  auto ends = [&](const char *suffix) {
    size_t n = std::strlen(suffix);
    return path.size() >= n && path.compare(path.size() - n, n, suffix) == 0;
  };
  return ends(".cp") || ends(".hp");
}

/// Set for the lifetime of a STRICT Safe run. Every security-critical path
/// lookup (runtime library, clang backend, shipped include dir and .hp header
/// resolution) then ignores CPLUS_ROOT/CPLUS_INCLUDE/CPLUS_CLANG: an untrusted
/// environment could otherwise substitute a pass-through runtime, a no-op
/// header or a stub backend while `check` still saw a well-formed safety AST.
static bool g_strictSafePaths = false;

static int logLevelFromString(const std::string &name) {
  if (name == "trace") return 0;
  if (name == "debug") return 1;
  if (name == "info") return 2;
  if (name == "warn" || name == "warning") return 3;
  if (name == "error") return 4;
  if (name == "fatal") return 5;
  return 3;
}

#define DRIVER_LOG(level, ...)                                                 \
  do {                                                                         \
    if (g_logEnabled && (level) >= g_logLevel)                                  \
      clog_log((clog_level_t)(level), __FILE__, __LINE__, __func__,             \
               __VA_ARGS__);                                                   \
  } while (0)

std::string envOr(const char *name) {
  const char *v = std::getenv(name);
  return v ? std::string(v) : std::string();
}

bool fileExists(const std::string &path) {
  return !path.empty() && llvm::sys::fs::exists(path) &&
         !llvm::sys::fs::is_directory(path);
}

std::string joinPath(const std::string &a, const std::string &b) {
  if (a.empty())
    return b;
  return a + "/" + b;
}

/// Locate a file relative to the running executable (installed layout) or
/// the source tree (development layout).
std::string findByLayout(const std::string &relative,
                         bool trustEnvRoot = true) {
  std::string exe = llvm::sys::fs::getMainExecutable("c+", nullptr);
  if (!exe.empty()) {
    std::string dir = llvm::sys::path::parent_path(exe).str();
    for (const char *up : {"", "../", "../../"}) {
      std::string candidate = joinPath(dir, up) + relative;
      if (llvm::sys::fs::exists(candidate))
        return candidate;
    }
  }
  // CPLUS_ROOT is an untrusted env override. For security-critical lookups in
  // STRICT Safe mode only the compiled-in / installed locations may be used.
  std::string root = trustEnvRoot ? findSourceRoot() : std::string();
  if (!root.empty()) {
    std::string candidate = joinPath(root, relative);
    if (llvm::sys::fs::exists(candidate))
      return candidate;
  }
  return std::string();
}

/// Head of the backend log kept for the JSON diagnostics record. The backend's
/// own text is the only part of a rejection that is not structured yet, so it
/// is preserved verbatim rather than paraphrased.
constexpr size_t kBackendLogLimit = 8192;

/// Run a backend program. `captureErr`, when non-null, redirects the program's
/// stderr into a temporary file, copies its head into the caller's string (so
/// `--diagnostics-format=json` can report what the backend said) and replays it
/// on stderr so the human transcript is byte-identical to the uncaptured run.
int runProgram(const std::string &program,
               const std::vector<std::string> &args,
               std::string *captureErr = nullptr,
               bool *captureTruncated = nullptr) {
  std::vector<llvm::StringRef> argv;
  argv.reserve(args.size() + 1);
  argv.push_back(program);
  for (const auto &a : args)
    argv.push_back(a);

  std::string err;
  llvm::SmallString<256> logPath;
  std::optional<llvm::StringRef> redirects[3];
  bool capture = captureErr != nullptr;
  if (capture) {
    // A unique name per call: two concurrent runs must never share a log.
    if (llvm::sys::fs::createTemporaryFile("cplus-backend", ".log", logPath)) {
      capture = false;
    } else {
      redirects[2] = llvm::StringRef(logPath.str());
    }
  }
  int rc = llvm::sys::ExecuteAndWait(program, argv, std::nullopt, redirects, 0,
                                     0, &err);
  if (capture) {
    std::ifstream in(logPath.str().str(), std::ios::binary);
    std::string head(kBackendLogLimit, '\0');
    in.read(&head[0], static_cast<std::streamsize>(head.size()));
    head.resize(static_cast<size_t>(in.gcount()));
    const bool truncated = in.peek() != std::char_traits<char>::eof();
    *captureErr += head;
    if (captureTruncated)
      *captureTruncated = truncated;
    llvm::errs() << head;
    llvm::sys::fs::remove(logPath);
  }
  if (rc < 0) {
    llvm::errs() << "error: failed to execute '" << program << "'";
    if (!err.empty())
      llvm::errs() << ": " << err;
    llvm::errs() << "\n";
    return 127;
  }
  return rc;
}

using driver_detail::TempFile;

/// A lowered compilation unit plus the temp file that holds it.
struct LoweredUnit {
  std::string text;
  std::string tempPath;
  bool ok = false;
};

using driver_detail::writeFile;

/// Write through the descriptor returned by createTemporaryFile /
/// createUniqueFile.  Reopening a temp file by name after creating it is a
/// symlink/TOCTOU race on shared systems; keeping the descriptor closed the
/// gap.  Issue #74.
bool writeFd(int fd, const std::string &text, std::string *err) {
  if (fd < 0) {
    *err = "invalid temporary file descriptor";
    return false;
  }
  // createUniqueFile/createTemporaryFile already use exclusive creation;
  // keep the contents private too (mkstemp-style 0600, not umask-dependent
  // 0644) on every path that goes through this helper.  Issue #108.
#ifndef _WIN32
  if (::fchmod(fd, S_IRUSR | S_IWUSR) != 0) {
    *err = "cannot restrict temporary file permissions";
    return false;
  }
#endif
  llvm::raw_fd_ostream os(fd, true, llvm::sys::fs::OF_Text);
  os << text;
  os.close();
  if (os.has_error()) {
    *err = "failed to write temporary file";
    return false;
  }
  return true;
}

std::string readFile(const std::string &path, std::string *err) {
  auto buf = llvm::MemoryBuffer::getFile(path);
  if (!buf) {
    *err = buf.getError().message();
    return std::string();
  }
  return std::string((*buf)->getBuffer());
}

std::string defaultOutputName(const std::string &input) {
  llvm::StringRef path(input);
  llvm::StringRef stem = llvm::sys::path::filename(path);
  size_t dot = stem.rfind('.');
  if (dot != llvm::StringRef::npos && dot != 0)
    stem = stem.substr(0, dot);
  std::string result = stem.str();
  if (result.empty())
    result = "a.out";
  return result;
}

/// Sidecars are written beside the object file. Destinations such as
/// /dev/null or /dev/stdout are valid compile outputs but not regular files
/// in a writable directory, so there is nowhere to place a sidecar there.
static bool outputCanHostSidecar(const std::string &path) {
  llvm::sys::fs::file_status st;
  if (!llvm::sys::fs::status(path, st) &&
      st.type() != llvm::sys::fs::file_type::regular_file)
    return false;
  llvm::StringRef parent = llvm::sys::path::parent_path(path);
  if (parent.empty())
    parent = ".";
#ifndef _WIN32
  if (::access(parent.str().c_str(), W_OK) != 0)
    return false;
#else
  (void)parent;
#endif
  return true;
}

/// Paths that this invocation may write as its build result. A failed build
/// removes them so a previous executable/object cannot be mistaken for the
/// output of the current invocation. Issue #833.
std::vector<std::string>
plannedOutputPaths(const DriverOptions &opts,
                   const std::vector<std::string> &inputs) {
  std::vector<std::string> paths;
  if (opts.command == "check")
    return paths;
  auto normalizedName = [](llvm::StringRef p) {
    llvm::SmallString<256> norm(p);
    llvm::sys::path::remove_dots(norm, true);
    return norm.str().str();
  };
  std::vector<std::string> inputNames;
  for (const auto &in : inputs)
    inputNames.push_back(normalizedName(in));
  auto add = [&](const std::string &raw) {
    if (raw.empty())
      return;
    std::string path = normalizedName(raw);
    for (const auto &in : inputNames)
      if (in == path)
        return; // never remove a source file
    if (std::find(paths.begin(), paths.end(), path) == paths.end())
      paths.push_back(path);
  };
  if (opts.preprocessOnly) {
    add(opts.output);
    return paths;
  }
  if (opts.compileOnly || opts.assemblyOnly) {
    if (!opts.output.empty()) {
      add(opts.output);
    } else {
      const char *suffix = opts.assemblyOnly ? ".s" : ".o";
      for (const auto &in : inputs)
        add(defaultOutputName(in) + suffix);
    }
    return paths;
  }
  if (!opts.output.empty())
    add(opts.output);
  else if (opts.target == TargetKind::Wasm32Wasi)
    add("a.wasm");
  else if (opts.target == TargetKind::Wasm32Emscripten)
    add("a.html");
  else
    add("a.out");
  return paths;
}

/// Removes this invocation's output files unless the build succeeds.
class FailureOutputGuard {
public:
  explicit FailureOutputGuard(std::vector<std::string> paths)
      : paths_(std::move(paths)) {}
  ~FailureOutputGuard() {
    if (!armed_)
      return;
    for (const auto &p : paths_)
      if (fileExists(p))
        llvm::sys::fs::remove(p);
  }
  void disarm() { armed_ = false; }

private:
  std::vector<std::string> paths_;
  bool armed_ = true;
};

std::string findCPlusSdkRoot() {
  // Distribution packages install the SDK data trees under
  // <prefix>/share/cplus; a release tarball and the source tree keep them at
  // the prefix root. Probe the packaged layout first so a package that also
  // kept a legacy directory still resolves its own data.
  for (const char *probeRel :
       {"share/cplus/stdlib/vector.hp", "stdlib/vector.hp"}) {
    std::string probe = findByLayout(probeRel, !g_strictSafePaths);
    if (probe.empty())
      continue;
    llvm::SmallString<256> resolved(probe);
    if (!llvm::sys::fs::real_path(probe, resolved)) {
      llvm::StringRef dir = llvm::sys::path::parent_path(resolved); // .../stdlib
      return llvm::sys::path::parent_path(dir).str();
    }
    llvm::StringRef dir = llvm::sys::path::parent_path(probe);
    return llvm::sys::path::parent_path(dir).str();
  }
  return std::string();
}

std::vector<std::string> cplusIncludeArgs() {
  std::vector<std::string> args;
  std::string inc = findCPlusIncludeDir();
  if (!inc.empty()) {
    // Add the include directory only.  Auto-including cplus.h would inject a
    // `print` macro into unrelated C code and collide with user functions.
    args.push_back("-I" + inc);
  }
  std::string sdkRoot = findCPlusSdkRoot();
  if (!sdkRoot.empty()) {
    args.push_back("-I" + sdkRoot);
    std::string ctlDir = joinPath(sdkRoot, "third_party/ctl");
    if (llvm::sys::fs::exists(joinPath(ctlDir, "ctl/vector.h")))
      args.push_back("-I" + ctlDir);
    std::string sdkInc = joinPath(sdkRoot, "include");
    if (llvm::sys::fs::exists(joinPath(sdkInc, "cplus_libc.h")) &&
        sdkInc != inc)
      args.push_back("-I" + sdkInc);
    std::string libcInc = joinPath(sdkRoot, "libc/install-include");
    if (llvm::sys::fs::exists(joinPath(libcInc, "cplus_libc.h")))
      args.push_back("-I" + libcInc);
    // Vendored headers that the stdlib facades include by bare filename
    // (yyjson.h, nuklear.h, stb_*.h, miniaudio.h): ship their directories on
    // the default search path so `#include <cplus/json.hp>` and friends need
    // no extra -I for the vendored part.
    for (const char *dep : {"nuklear", "yyjson", "stb", "miniaudio"}) {
      std::string vendored =
          joinPath(sdkRoot, std::string("third_party/") + dep);
      if (llvm::sys::fs::is_directory(vendored))
        args.push_back("-isystem" + vendored);
    }
  }
  // System SDKs that the stdlib facades wrap (SDL3, libcurl, libuv) normally
  // live under a platform prefix that clang does not search by default on
  // macOS (/opt/homebrew/include, /usr/local/include).  Add those prefixes as
  // system directories when a facade's header is present there, so
  // `#include <cplus/gfx_sdl3.hp>` resolves its `<SDL3/SDL.h>` out of the box.
  for (const char *prefixInc :
       {"/opt/homebrew/include", "/usr/local/include"}) {
    static const char *const kFacadeHeaders[] = {
        "SDL3/SDL.h", "curl/curl.h", "uv.h"};
    bool hasAny = false;
    for (const char *header : kFacadeHeaders)
      if (fileExists(joinPath(prefixInc, header))) {
        hasAny = true;
        break;
      }
    if (hasAny)
      args.push_back("-isystem" + std::string(prefixInc));
  }
  return args;
}

/// Resolve the runtime library linked into the final binary. STRICT Safe mode
/// ignores CPLUS_RUNTIME_LIB: a stub library with pass-through bounds checks
/// would strip every trap while `check` still reported a clean result. Only the
/// compiled-in and installed locations (shipped with the compiler) are trusted.
/// DEFAULT/LEGACY keep the env override because they make no soundness claim.
std::string runtimeLibArg(bool trustEnvOverride) {
  std::string result;
  if (trustEnvOverride) {
    result = findCPlusRuntimeLib();
  } else {
#ifdef CPLUS_RUNTIME_LIB
    if (fileExists(CPLUS_RUNTIME_LIB))
      result = CPLUS_RUNTIME_LIB;
#endif
    if (result.empty())
      for (const char *relative :
           {"build/libcplus_runtime.a", "lib/libcplus_runtime.a",
            "libcplus_runtime.a", "build/cplus_runtime.lib",
            "lib/cplus_runtime.lib", "cplus_runtime.lib"}) {
        // trustEnvOverride == false here (STRICT): do not fall back to a
        // CPLUS_ROOT-supplied library either.
        std::string found = findByLayout(relative, trustEnvOverride);
        if (!found.empty()) {
          result = found;
          break;
        }
      }
  }
  return result;
}

std::string safeLibArg(llvm::ArrayRef<const char *> candidates,
                       bool trustEnvOverride) {
  for (const char *relative : candidates) {
    std::string found = findByLayout(relative, trustEnvOverride);
    if (fileExists(found))
      return found;
  }
  return std::string();
}

bool textUsesSafeLibs(llvm::StringRef text) {
  static constexpr const char *kNeedles[] = {
      "stdlib/safe/",     "safe_alloc.h",  "safe_memory.h",
      "safe_string.h",    "safe_format.h", "safe_io.h",
      "safe_c.h",         "safe_error.h",  "safe_except.h",
      "safe_log.h",       "safe_diag.h",   "safe_stats.h",
      "safe_runtime.h",   "cplus_libc.h",  "cplus_safecrt_upstream.h",
  };
  for (const char *needle : kNeedles) {
    if (text.contains(needle))
      return true;
  }
  return false;
}

bool extraArgsMentionLib(const std::vector<std::string> &args,
                         llvm::StringRef needle) {
  for (const auto &a : args) {
    if (llvm::StringRef(a).contains(needle))
      return true;
  }
  return false;
}

} // namespace

std::string findSourceRoot(bool trustEnvRoot) {
  // CPLUS_ROOT is an untrusted environment override. In STRICT Safe mode it
  // must not be able to supply headers, .hp sources or runtime artifacts.
  std::string env = trustEnvRoot ? envOr("CPLUS_ROOT") : std::string();
  if (!env.empty() && llvm::sys::fs::exists(joinPath(env, "CMakeLists.txt")))
    return env;
#ifdef CPLUS_SOURCE_DIR
  if (llvm::sys::fs::exists(joinPath(CPLUS_SOURCE_DIR, "CMakeLists.txt")))
    return CPLUS_SOURCE_DIR;
#endif
  std::string exe = llvm::sys::fs::getMainExecutable("c+", nullptr);
  if (!exe.empty()) {
    std::string dir = llvm::sys::path::parent_path(exe).str();
    for (const char *up : {"", "../", "../../"}) {
      std::string candidate = joinPath(dir, up);
      if (llvm::sys::fs::exists(joinPath(candidate, "tests/run_tests.sh")))
        return candidate;
    }
  }
  return std::string();
}

std::string findClangBinary() {
  // STRICT is a soundness contract: an env-supplied backend could be a stub
  // that skips the flags or headers C+ analysis assumes. Only the compiled-in
  // and system/bundled compilers are trusted there (issue #202).
  std::string env = g_strictSafePaths ? std::string() : envOr("CPLUS_CLANG");
  if (!env.empty() && fileExists(env))
    return env;
#ifdef __APPLE__
  // Apple's system clang resolves the installed SDK (MacOSX.sdk) correctly.
  // Homebrew's clang loads arm64-apple-darwin27.cfg, which selects a
  // MacOSX27.sdk that is not installed on this host. Prefer the system
  // compiler instead of relying on PATH order. In DEFAULT/LEGACY an explicit
  // CPLUS_CLANG above still wins.
  if (fileExists("/usr/bin/clang"))
    return "/usr/bin/clang";
#endif
  if (auto found = llvm::sys::findProgramByName("clang")) {
    // Prefer the host system compiler: it is the one whose sanitizer runtime
    // and SDK configuration are known to match the host.
    std::string p = *found;
    if (p.find("/opt/homebrew/Cellar/llvm/") == std::string::npos)
      return p;
  }
  for (const char *candidate : {"/usr/bin/clang", "/usr/local/bin/clang"}) {
    if (fileExists(candidate))
      return candidate;
  }
#ifdef CPLUS_CLANG_BIN
  if (fileExists(CPLUS_CLANG_BIN))
    return CPLUS_CLANG_BIN;
#endif
  return "clang";
}

std::string findCPlusIncludeDir() {
  // STRICT must not take headers from the environment: a spoofed
  // cplus/cplus.h can disable the safety ABI while analysis still succeeds.
  std::string env =
      g_strictSafePaths ? std::string() : envOr("CPLUS_INCLUDE");
  if (!env.empty() && llvm::sys::fs::exists(joinPath(env, "cplus/cplus.h")))
    return env;
  // In STRICT, neither CPLUS_ROOT nor CPLUS_INCLUDE may redirect the shipped
  // runtime headers. Check both repository (`runtime/include`) and installed
  // SDK (`include`) layouts.
  for (const char *rel : {"runtime/include", "include"}) {
    std::string found = findByLayout(rel, !g_strictSafePaths);
    if (!found.empty() && llvm::sys::fs::exists(joinPath(found, "cplus/cplus.h")))
      return found;
  }
  return std::string();
}

std::string findCPlusRuntimeLib() {
  std::string env = envOr("CPLUS_RUNTIME_LIB");
  if (fileExists(env))
    return env;
#ifdef CPLUS_RUNTIME_LIB
  if (fileExists(CPLUS_RUNTIME_LIB))
    return CPLUS_RUNTIME_LIB;
#endif
  for (const char *relative :
       {"build/libcplus_runtime.a", "lib/libcplus_runtime.a",
        "libcplus_runtime.a", "build/cplus_runtime.lib",
        "lib/cplus_runtime.lib", "cplus_runtime.lib"}) {
    std::string found = findByLayout(relative);
    if (!found.empty())
      return found;
  }
  return std::string();
}

/// Read a specific source line for diagnostic context (Clang-style snippet).
static std::string sourceLineAt(const std::string &file, unsigned line) {
  if (file.empty() || !line)
    return std::string();
  std::ifstream in(file);
  std::string s;
  unsigned n = 1;
  while (std::getline(in, s) && n < line)
    ++n;
  return n == line ? s : std::string();
}

void printDiagnostics(const DiagnosticEngine &diags, llvm::raw_ostream &os,
                      const std::string &inputName) {
  const bool color = os.is_displayed();
  auto paint = [&](llvm::raw_ostream::Colors c, bool bold = false) {
    if (color)
      os.changeColor(c, bold);
  };
  auto unpaint = [&]() {
    if (color)
      os.resetColor();
  };
  for (const auto &d : diags.diags()) {
    const char *level = "error";
    switch (d.level) {
    case DiagLevel::Note:
      level = "note";
      break;
    case DiagLevel::Warning:
      level = "warning";
      break;
    case DiagLevel::Error:
      level = "error";
      break;
    case DiagLevel::Fatal:
      level = "fatal error";
      break;
    }
    const std::string &file = d.file.empty() ? inputName : d.file;
    if (!file.empty()) {
      paint(llvm::raw_ostream::WHITE, true);
      os << file;
      unpaint();
      if (d.line)
        os << ":" << d.line;
      if (d.column)
        os << ":" << d.column;
      os << ": ";
    }
    DRIVER_LOG(CLOG_WARN, "diagnostic %s %s:%u: %s", level, file.c_str(),
               d.line, d.message.c_str());
    llvm::raw_ostream::Colors levelColor = llvm::raw_ostream::WHITE;
    if (d.level == DiagLevel::Error || d.level == DiagLevel::Fatal)
      levelColor = llvm::raw_ostream::RED;
    else if (d.level == DiagLevel::Warning)
      levelColor = llvm::raw_ostream::YELLOW;
    else if (d.level == DiagLevel::Note)
      levelColor = llvm::raw_ostream::CYAN;
    paint(levelColor, true);
    os << level;
    unpaint();
    os << ": ";
    // Highlight the [CPLUS-...] category tag.
    size_t tag = d.message.find("[CPLUS-");
    if (tag != std::string::npos) {
      size_t close = d.message.find(']', tag);
      os << d.message.substr(0, tag);
      paint(levelColor, true);
      os << d.message.substr(tag, close == std::string::npos
                                      ? std::string::npos
                                      : close - tag + 1);
      unpaint();
      os << d.message.substr(close == std::string::npos
                                 ? d.message.size() : close + 1);
    } else {
      os << d.message;
    }
    os << "\n";
    // Clang-style source snippet with a caret so the location is visible
    // without opening the file.
    if (d.line) {
      std::string src = sourceLineAt(file, d.line);
      if (!src.empty()) {
        os << "  " << src << "\n";
        if (d.column && d.column <= src.size() + 1) {
          os << "  ";
          for (unsigned k = 1; k < d.column; ++k)
            os << ' ';
          paint(levelColor, true);
          os << "^";
          size_t start = d.column - 1;
          size_t end = start;
          while (end < src.size() &&
                 (std::isalnum(static_cast<unsigned char>(src[end])) ||
                  src[end] == '_' || src[end] == '.'))
            ++end;
          for (size_t k = start + 1; k < end; ++k)
            os << "~";
          unpaint();
          os << "\n";
        }
      }
    }
    if (!d.help.empty()) {
      paint(llvm::raw_ostream::GREEN);
      os << "help: ";
      unpaint();
      os << d.help << "\n";
    }
    for (const auto &n : d.notes) {
      paint(llvm::raw_ostream::CYAN);
      os << "note: ";
      unpaint();
      os << n.message << "\n";
    }
  }
}

namespace {

std::string jsonEscape(llvm::StringRef text) {
  std::string out;
  out.reserve(text.size() + 8);
  for (unsigned char c : text) {
    switch (c) {
    case '"': out += "\\\""; break;
    case '\\': out += "\\\\"; break;
    case '\b': out += "\\b"; break;
    case '\f': out += "\\f"; break;
    case '\n': out += "\\n"; break;
    case '\r': out += "\\r"; break;
    case '\t': out += "\\t"; break;
    default:
      if (c < 0x20) {
        char buf[8];
        std::snprintf(buf, sizeof buf, "\\u%04x", c);
        out += buf;
      } else {
        out += static_cast<char>(c);
      }
    }
  }
  return out;
}

const char *diagLevelName(DiagLevel level) {
  switch (level) {
  case DiagLevel::Note: return "note";
  case DiagLevel::Warning: return "warning";
  case DiagLevel::Error: return "error";
  case DiagLevel::Fatal: return "fatal";
  }
  return "error";
}

/// The [CPLUS-...] category tag is part of the rendered message today; the
/// JSON record splits it into a stable `code` so consumers do not have to
/// parse presentation text.
std::string diagCode(const Diag &d) {
  size_t tag = d.message.find("[CPLUS-");
  if (tag == std::string::npos)
    return std::string();
  size_t close = d.message.find(']', tag);
  if (close == std::string::npos)
    return std::string();
  return d.message.substr(tag + 1, close - tag - 1);
}

std::string diagMessageText(const Diag &d) {
  size_t tag = d.message.find("[CPLUS-");
  if (tag == std::string::npos)
    return d.message;
  size_t close = d.message.find(']', tag);
  std::string text = d.message;
  if (close != std::string::npos)
    text.erase(tag, close - tag + 1);
  else
    text.erase(tag);
  while (!text.empty() && text.front() == ' ')
    text.erase(text.begin());
  while (!text.empty() && text.back() == ' ')
    text.pop_back();
  return text;
}

const char *diagOrigin(const Diag &d) {
  if (!diagCode(d).empty())
    return "cplus_frontend";
  return d.file.empty() ? "driver" : "backend";
}

/// Accumulates diagnostics for `--diagnostics-format=json` and writes exactly
/// one record at the end of the run. Disabled unless the flag was given, in
/// which case every method is a no-op and the existing behaviour is unchanged.
struct JsonDiagRecord {
  bool enabled = false;
  std::string command;
  std::vector<std::string> inputs;
  std::vector<Diag> diagnostics;
  std::string backendLog;
  bool backendTruncated = false;
  bool emitted = false;

  bool hasErrors() const {
    for (const auto &d : diagnostics)
      if (d.level == DiagLevel::Error || d.level == DiagLevel::Fatal)
        return true;
    return false;
  }

  void writeDiag(const Diag &d, llvm::raw_ostream &os) const {
    os << "{\"severity\":\"" << diagLevelName(d.level) << "\",\"code\":";
    std::string code = diagCode(d);
    if (code.empty())
      os << "null";
    else
      os << "\"" << jsonEscape(code) << "\"";
    os << ",\"message\":\"" << jsonEscape(diagMessageText(d)) << "\"";
    os << ",\"file\":";
    if (d.file.empty())
      os << "null";
    else
      os << "\"" << jsonEscape(d.file) << "\"";
    os << ",\"line\":" << (d.line ? std::to_string(d.line) : "null");
    os << ",\"column\":" << (d.column ? std::to_string(d.column) : "null");
    os << ",\"help\":";
    if (d.help.empty())
      os << "null";
    else
      os << "\"" << jsonEscape(d.help) << "\"";
    os << ",\"origin\":\"" << diagOrigin(d) << "\",\"notes\":[";
    for (size_t i = 0; i < d.notes.size(); ++i) {
      if (i)
        os << ",";
      writeDiag(d.notes[i], os);
    }
    os << "]}";
  }

  int finish(int code, llvm::raw_ostream &os) {
    if (!enabled || emitted)
      return code;
    emitted = true;
    // A backend rejection is still a rejection of the submitted program, even
    // though its text is not a structured Diag: the backend log carries it.
    // INCOMPLETE is reserved for a run that stopped with neither.
    const char *status = hasErrors() ? "FAIL"
                         : code == 0     ? "PASS"
                         : backendLog.empty() ? "INCOMPLETE" : "FAIL";
    os << "{\"schema\":\"cplus.diagnostics/1\",\"command\":\""
       << jsonEscape(command) << "\",\"input\":\""
       << jsonEscape(inputs.empty() ? std::string() : inputs.front())
       << "\",\"units\":" << inputs.size() << ",\"status\":\"" << status
       << "\",\"exit_code\":" << code << ",\"diagnostics\":[";
    for (size_t i = 0; i < diagnostics.size(); ++i) {
      if (i)
        os << ",";
      writeDiag(diagnostics[i], os);
    }
    os << "],\"backend_log\":\"" << jsonEscape(backendLog)
       << "\",\"backend_log_truncated\":"
       << (backendTruncated ? "true" : "false") << "}\n";
    return code;
  }
};

} // namespace

int emitDiagnosticsFailureRecord(const std::string &command,
                                 const std::vector<std::string> &inputs,
                                 const std::string &message, int code,
                                 bool jsonMode, llvm::raw_ostream &os) {
  if (!jsonMode)
    return code;
  JsonDiagRecord json;
  json.enabled = true;
  json.command = command;
  json.inputs = inputs;
  Diag d;
  d.level = DiagLevel::Error;
  d.message = message;
  json.diagnostics.push_back(std::move(d));
  return json.finish(code, os);
}

/// Issue #906: Clang's recursive-descent expression parser consumes stack
/// proportional to delimiter nesting and overflows around 1500 nested
/// parentheses, aborting the compiler with SIGILL/SIGSEGV instead of a
/// diagnostic. Refuse such input up front. The bound is comfortably above
/// real code (Clang's own default bracket depth is 256) and far below the
/// depth at which the parser stack overflows.
static constexpr unsigned kMaxNestingDepth = 512;

/// Report an error and return false once delimiter nesting exceeds the limit.
/// Tokens come from the C+ lexer, so comments and string/char literals cannot
/// trip the guard. Digraph spellings (`<:`, `<%`, `:>`, `%>`) count as their
/// primary bracket forms.
static bool checkNestingDepth(const std::string &source,
                              const std::string &filename,
                              DiagnosticEngine &diags) {
  unsigned depth = 0;
  for (const Token &tok : lexCPlus(source)) {
    if (tok.kind != TokKind::Punct)
      continue;
    bool open = tok.text == "(" || tok.text == "[" || tok.text == "{" ||
                tok.text == "<:" || tok.text == "<%";
    bool close = tok.text == ")" || tok.text == "]" || tok.text == "}" ||
                 tok.text == ":>" || tok.text == "%>";
    if (open)
      ++depth;
    else if (close && depth > 0)
      --depth;
    if (depth > kMaxNestingDepth) {
      diags.error("[CPLUS-PARSE] nesting depth exceeds maximum of " +
                      std::to_string(kMaxNestingDepth) +
                      "; reduce the nesting to avoid a parser stack overflow",
                  filename, tok.line, tok.column);
      return false;
    }
  }
  return true;
}

/// Lower one translation unit (source file or header) to plain C.
std::string lowerUnit(const std::string &text, const std::string &name,
                      DiagnosticEngine &diags, Mode mode, bool *ok,
                      RewrittenSource *outRewritten = nullptr,
                      bool headerMode = false, bool strict = false) {
  if (!checkNestingDepth(text, name, diags)) {
    if (outRewritten)
      *outRewritten = RewrittenSource{};
    *ok = false;
    return std::string();
  }
  RewrittenSource rewritten = rewriteCPlusSource(text, diags, name, headerMode);
  if (mode == Mode::Safe) {
    checkStaticBounds(text, rewritten.arrayLengths, diags, name, strict);
    // Only the main translation unit is checked: shipped .hp headers are
    // lowered separately and must keep compiling exactly as before.
    if (!headerMode && isModernCPlusSource(name))
      checkNonNullAssignments(text, diags, name);
    // Dynamic indices into fixed-size arrays get a C+ runtime check before
    // the access. Constant indices were either diagnosed above or left alone.
  }
  LoweredSource lowered =
      lowerRaii(rewritten.text, rewritten.resourceTypes, diags, name, mode,
                strict);
  // Exception lowering runs after RAII so cleanup inserted into a `try`
  // block is preserved. It is Safe-mode only: LEGACY keeps original bytes.
  lowered.text = mode == Mode::Safe
                     ? lowerExceptions(lowered.text, &diags, name)
                     : lowered.text;
  if (outRewritten)
    *outRewritten = rewritten;
  *ok = !diags.hasErrors();
  return lowered.text;
}

std::string resolveInclude(const std::string &name,
                           const std::string &currentPath) {
  if (name.empty() || llvm::sys::path::is_absolute(name))
    return fileExists(name) ? name : std::string();

  std::vector<std::string> dirs;
  llvm::StringRef parent = llvm::sys::path::parent_path(currentPath);
  if (!parent.empty())
    dirs.push_back(parent.str());
  dirs.push_back(".");
  // STRICT resolves .hp headers only from the input's directory and the
  // shipped include tree; env-supplied CPLUS_INCLUDE/CPLUS_ROOT paths would
  // otherwise inject unanalysed C+ code into the build (issue #202).
  std::string envInc =
      g_strictSafePaths ? std::string() : envOr("CPLUS_INCLUDE");
  if (!envInc.empty())
    dirs.push_back(envInc);
  std::string autoInc = findCPlusIncludeDir();
  if (!autoInc.empty())
    dirs.push_back(autoInc);
  std::string sdkRoot = findCPlusSdkRoot();
  if (!sdkRoot.empty())
    dirs.push_back(sdkRoot);
  std::string root = g_strictSafePaths ? std::string() : findSourceRoot();
  if (!root.empty()) {
    dirs.push_back(root);
    dirs.push_back(root + "/runtime/include");
  }

  auto search = [&](const std::string &relative) -> std::string {
    for (const auto &dir : dirs) {
      std::string candidate = joinPath(dir, relative);
      if (fileExists(candidate))
        return candidate;
    }
    return std::string();
  };
  if (std::string found = search(name); !found.empty())
    return found;
  // The shipped stdlib headers live in `stdlib/` but are exposed under the
  // `<cplus/...>` namespace, so `<cplus/gfx_sdl3.hp>` maps to
  // `stdlib/gfx_sdl3.hp`.  Bare `<gfx_sdl3.hp>` resolves there too.
  llvm::StringRef prefix("cplus/");
  llvm::StringRef nameRef(name);
  if (nameRef.starts_with(prefix)) {
    if (std::string found = search("stdlib/" + nameRef.drop_front(prefix.size()).str());
        !found.empty())
      return found;
  }
  if (std::string found = search("stdlib/" + name); !found.empty())
    return found;
  return std::string();
}

/// Return `line` with every byte belonging to a C comment replaced by a
/// space.  String/char literals are deliberately left intact: their quotes
/// are still visible so the header name of a real `#include "x.hp"` can be
/// read from the original line.  Block-comment state crosses line boundaries
/// via `inBlockComment`.  Issue #203.
static std::string maskComments(const std::string &line,
                                bool &inBlockComment) {
  std::string masked = line;
  char quote = '\0';
  size_t i = 0;
  while (i < line.size()) {
    if (inBlockComment) {
      masked[i] = ' ';
      if (line[i] == '*' && i + 1 < line.size() && line[i + 1] == '/') {
        masked[++i] = ' ';
        inBlockComment = false;
      }
      ++i;
      continue;
    }
    if (quote) {
      if (line[i] == '\\' && i + 1 < line.size()) {
        i += 2;
        continue;
      }
      if (line[i] == quote)
        quote = '\0';
      ++i;
      continue;
    }
    if (line[i] == '/' && i + 1 < line.size() && line[i + 1] == '/') {
      while (i < line.size())
        masked[i++] = ' ';
      break;
    }
    if (line[i] == '/' && i + 1 < line.size() && line[i + 1] == '*') {
      masked[i] = masked[i + 1] = ' ';
      i += 2;
      inBlockComment = true;
      continue;
    }
    if (line[i] == '"' || line[i] == '\'') {
      quote = line[i];
      ++i;
      continue;
    }
    ++i;
  }
  return masked;
}

/// Result of one `#if` / `#elif` sub-expression.  `known == false` means the
/// value depends on a macro the driver has not expanded (or the expression is
/// not a constant expression), so the caller keeps the conservative behaviour
/// of rewriting includes in that branch.
struct IfValue {
  bool known;
  unsigned long long value;
};

/// Evaluates the integer constant expression of a `#if` / `#elif` line with
/// the preprocessor's operator precedence, so `0 || USE_MODERN`, `1 && 0` and
/// `1 - 1` get their real value instead of the value of their leading literal.
/// Identifiers, `defined`, floating literals and malformed input stay unknown:
/// the driver does not expand macros here, and an unknown branch keeps having
/// its `.hp` includes rewritten.  Short-circuit rules are honoured, so
/// `1 || NAME` is definitely true and `0 && NAME` definitely false even when
/// `NAME` is unknown.
class IfConditionEvaluator {
public:
  IfConditionEvaluator(const std::string &text, size_t pos)
      : s(text), p(pos) {}

  std::optional<bool> evaluate() {
    IfValue v = parseConditional();
    skipSpace();
    if (failed || p != s.size() || !v.known)
      return std::nullopt;
    return v.value != 0;
  }

private:
  const std::string &s;
  size_t p;
  bool failed = false;

  static IfValue unknown() { return IfValue{false, 0}; }
  static IfValue known(unsigned long long v) { return IfValue{true, v}; }

  void skipSpace() {
    while (p < s.size() && (s[p] == ' ' || s[p] == '\t' || s[p] == '\r'))
      ++p;
  }

  bool eat(char c) {
    skipSpace();
    if (p >= s.size() || s[p] != c)
      return false;
    ++p;
    return true;
  }

  /// Single-character operator that must not be the first half of a
  /// two-character one (`&` vs `&&`, `|` vs `||`, `<` vs `<<`, `>` vs `>>`).
  bool eatSingle(char c) {
    skipSpace();
    if (p >= s.size() || s[p] != c)
      return false;
    if (p + 1 < s.size() && s[p + 1] == c)
      return false;
    ++p;
    return true;
  }

  bool eatOperator(const char *op) {
    skipSpace();
    size_t len = std::strlen(op);
    if (s.compare(p, len, op) != 0)
      return false;
    p += len;
    return true;
  }

  IfValue parseConditional() {
    IfValue cond = parseLogicalOr();
    skipSpace();
    if (p >= s.size() || s[p] != '?')
      return cond;
    ++p;
    IfValue whenTrue = parseConditional();
    if (!eat(':')) {
      failed = true;
      return unknown();
    }
    IfValue whenFalse = parseConditional();
    if (!cond.known)
      return unknown();
    return cond.value != 0 ? whenTrue : whenFalse;
  }

  IfValue parseLogicalOr() {
    IfValue v = parseLogicalAnd();
    while (eatOperator("||")) {
      IfValue r = parseLogicalAnd();
      if ((v.known && v.value != 0) || (r.known && r.value != 0))
        v = known(1);
      else if (v.known && r.known)
        v = known(0);
      else
        v = unknown();
    }
    return v;
  }

  IfValue parseLogicalAnd() {
    IfValue v = parseBitOr();
    while (eatOperator("&&")) {
      IfValue r = parseBitOr();
      if ((v.known && v.value == 0) || (r.known && r.value == 0))
        v = known(0);
      else if (v.known && r.known)
        v = known(1);
      else
        v = unknown();
    }
    return v;
  }

  IfValue parseBitOr() {
    IfValue v = parseBitXor();
    while (eatSingle('|')) {
      IfValue r = parseBitXor();
      v = (v.known && r.known) ? known(v.value | r.value) : unknown();
    }
    return v;
  }

  IfValue parseBitXor() {
    IfValue v = parseBitAnd();
    while (eatSingle('^')) {
      IfValue r = parseBitAnd();
      v = (v.known && r.known) ? known(v.value ^ r.value) : unknown();
    }
    return v;
  }

  IfValue parseBitAnd() {
    IfValue v = parseEquality();
    while (eatSingle('&')) {
      IfValue r = parseEquality();
      v = (v.known && r.known) ? known(v.value & r.value) : unknown();
    }
    return v;
  }

  IfValue parseEquality() {
    IfValue v = parseRelational();
    for (;;) {
      if (eatOperator("==")) {
        IfValue r = parseRelational();
        v = (v.known && r.known) ? known(v.value == r.value ? 1 : 0) : unknown();
      } else if (eatOperator("!=")) {
        IfValue r = parseRelational();
        v = (v.known && r.known) ? known(v.value != r.value ? 1 : 0) : unknown();
      } else {
        return v;
      }
    }
  }

  IfValue parseRelational() {
    IfValue v = parseShift();
    for (;;) {
      if (eatOperator("<=")) {
        IfValue r = parseShift();
        v = (v.known && r.known)
                ? known(static_cast<long long>(v.value) <=
                                static_cast<long long>(r.value)
                            ? 1
                            : 0)
                : unknown();
      } else if (eatOperator(">=")) {
        IfValue r = parseShift();
        v = (v.known && r.known)
                ? known(static_cast<long long>(v.value) >=
                                static_cast<long long>(r.value)
                            ? 1
                            : 0)
                : unknown();
      } else if (eatOperator("<")) {
        IfValue r = parseShift();
        v = (v.known && r.known)
                ? known(static_cast<long long>(v.value) <
                                static_cast<long long>(r.value)
                            ? 1
                            : 0)
                : unknown();
      } else if (eatOperator(">")) {
        IfValue r = parseShift();
        v = (v.known && r.known)
                ? known(static_cast<long long>(v.value) >
                                static_cast<long long>(r.value)
                            ? 1
                            : 0)
                : unknown();
      } else {
        return v;
      }
    }
  }

  IfValue parseShift() {
    IfValue v = parseAdditive();
    for (;;) {
      if (eatOperator("<<")) {
        IfValue r = parseAdditive();
        if (v.known && r.known && r.value < 64u)
          v = known(v.value << r.value);
        else
          v = unknown();
      } else if (eatOperator(">>")) {
        IfValue r = parseAdditive();
        if (v.known && r.known && r.value < 64u)
          v = known(v.value >> r.value);
        else
          v = unknown();
      } else {
        return v;
      }
    }
  }

  IfValue parseAdditive() {
    IfValue v = parseMultiplicative();
    for (;;) {
      if (eatOperator("+")) {
        IfValue r = parseMultiplicative();
        v = (v.known && r.known) ? known(v.value + r.value) : unknown();
      } else if (eatSingle('-')) {
        IfValue r = parseMultiplicative();
        v = (v.known && r.known) ? known(v.value - r.value) : unknown();
      } else {
        return v;
      }
    }
  }

  IfValue parseMultiplicative() {
    IfValue v = parseUnary();
    for (;;) {
      if (eatOperator("*")) {
        IfValue r = parseUnary();
        v = (v.known && r.known) ? known(v.value * r.value) : unknown();
      } else if (eatOperator("/")) {
        IfValue r = parseUnary();
        v = (v.known && r.known && r.value != 0)
                ? known(v.value / r.value)
                : unknown();
      } else if (eatOperator("%")) {
        IfValue r = parseUnary();
        v = (v.known && r.known && r.value != 0)
                ? known(v.value % r.value)
                : unknown();
      } else {
        return v;
      }
    }
  }

  IfValue parseUnary() {
    skipSpace();
    if (p < s.size()) {
      char c = s[p];
      bool notEquals = c == '!' && p + 1 < s.size() && s[p + 1] == '=';
      if (c == '!' && !notEquals) {
        ++p;
        IfValue v = parseUnary();
        return v.known ? known(v.value == 0 ? 1u : 0u) : unknown();
      }
      if (c == '~') {
        ++p;
        IfValue v = parseUnary();
        return v.known ? known(~v.value) : unknown();
      }
      if (c == '-') {
        ++p;
        IfValue v = parseUnary();
        return v.known ? known(0u - v.value) : unknown();
      }
      if (c == '+') {
        ++p;
        return parseUnary();
      }
    }
    return parsePrimary();
  }

  IfValue parsePrimary() {
    skipSpace();
    if (p >= s.size()) {
      failed = true;
      return unknown();
    }
    char c = s[p];
    if (c == '(') {
      ++p;
      IfValue v = parseConditional();
      if (!eat(')'))
        failed = true;
      return v;
    }
    if (std::isdigit(static_cast<unsigned char>(c)))
      return parseNumber();
    if (std::isalpha(static_cast<unsigned char>(c)) || c == '_')
      return parseIdentifier();
    if (c == '\'')
      return parseCharacterLiteral();
    failed = true;
    return unknown();
  }

  IfValue parseNumber() {
    size_t start = p;
    while (p < s.size() &&
           (std::isalnum(static_cast<unsigned char>(s[p])) || s[p] == '_' ||
            s[p] == '.'))
      ++p;
    std::string text = s.substr(start, p - start);
    if (text.find('.') != std::string::npos) {
      // A floating literal is not a valid #if operand.
      failed = true;
      return unknown();
    }
    while (!text.empty() && (text.back() == 'u' || text.back() == 'U' ||
                             text.back() == 'l' || text.back() == 'L'))
      text.pop_back();
    if (text.empty()) {
      failed = true;
      return unknown();
    }
    char *end = nullptr;
    errno = 0;
    unsigned long long value = std::strtoull(text.c_str(), &end, 0);
    if (end == nullptr || *end != '\0' || errno == ERANGE)
      return unknown();
    return known(value);
  }

  IfValue parseIdentifier() {
    while (p < s.size() &&
           (std::isalnum(static_cast<unsigned char>(s[p])) || s[p] == '_'))
      ++p;
    // An identifier (including `defined X`) depends on the command line's
    // macro definitions, which this pre-pass does not expand.  Swallow a
    // function-like argument list so the rest of the expression still parses.
    skipSpace();
    if (p < s.size() && s[p] == '(') {
      int depth = 0;
      while (p < s.size()) {
        if (s[p] == '(')
          ++depth;
        else if (s[p] == ')' && --depth == 0) {
          ++p;
          break;
        }
        ++p;
      }
      if (depth != 0)
        failed = true;
    }
    return unknown();
  }

  IfValue parseCharacterLiteral() {
    ++p; // opening quote
    unsigned long long value = 0;
    bool sawChar = false;
    while (p < s.size() && s[p] != '\'') {
      unsigned long long code = static_cast<unsigned char>(s[p]);
      if (s[p] == '\\' && p + 1 < s.size()) {
        ++p;
        switch (s[p]) {
        case 'n': code = '\n'; break;
        case 't': code = '\t'; break;
        case 'r': code = '\r'; break;
        case '0': code = 0; break;
        case '\\': code = '\\'; break;
        case '\'': code = '\''; break;
        default: code = static_cast<unsigned char>(s[p]); break;
        }
      }
      value = (value << 8) | code;
      sawChar = true;
      ++p;
    }
    if (p >= s.size() || !sawChar) {
      failed = true;
      return unknown();
    }
    ++p; // closing quote
    return known(value);
  }
};

/// Value of the constant expression after a #if/#elif, or unknown when it
/// depends on a macro: unknown branches keep being rewritten so no `.hp`
/// include is silently dropped.
static std::optional<bool> ifConditionValue(const std::string &s, size_t pos) {
  return IfConditionEvaluator(s, pos).evaluate();
}

struct If0Frame {
  bool parentSkip;
  bool condKnown;
  bool condValue;
  bool inElse;
};

/// State carried across recursive .hp expansion. A header is registered in
/// `processed` before its body is expanded, so a guarded cycle (`a.hp` ->
/// `b.hp` -> `a.hp`) reuses the reserved lowered path instead of recursing
/// forever. `pendingFds` holds the still-open descriptor of each header
/// awaiting its lowered bytes. Issue #203.
struct HeaderPreprocessState {
  std::map<std::string, int> pendingFds;
  /// Template declarations found in `.hp` headers, replayed into the
  /// including translation unit so they can be instantiated there.
  std::vector<std::string> templateDecls;
};

/// Replace `#include "x.hp"` with an absolute path to a lowered `.h` copy.
/// This lets modern C+ headers use the same syntax as `.cp` sources while
/// ordinary `.h` headers keep working unchanged. Only real preprocessing
/// directives outside comments/strings and outside definitely-disabled
/// `#if 0` branches are rewritten.
std::string preprocessModernHeaders(
    const std::string &source, const std::string &currentPath,
    DiagnosticEngine &diags, Mode mode, std::vector<TempFile> &guards,
    std::map<std::string, std::string> &processed,
    HeaderPreprocessState &state) {
  std::string result;
  std::istringstream in(source);
  std::string line;
  bool first = true;
  bool inBlockComment = false;
  std::vector<If0Frame> conditions;
  auto currentSkip = [&]() {
    if (conditions.empty())
      return false;
    const If0Frame &f = conditions.back();
    return f.parentSkip ||
           (f.condKnown && (f.inElse ? f.condValue : !f.condValue));
  };
  auto wordAt = [](const std::string &s, size_t pos, const char *word) {
    size_t len = std::strlen(word);
    if (s.compare(pos, len, word) != 0)
      return false;
    char next = pos + len < s.size() ? s[pos + len] : '\0';
    return !std::isalnum(static_cast<unsigned char>(next)) && next != '_';
  };
  bool skipIncludes = false;

  while (std::getline(in, line)) {
    if (!first)
      result += "\n";
    first = false;

    const std::string masked = maskComments(line, inBlockComment);
    size_t hash = masked.find_first_not_of(" \t\r");
    const bool isDirective = hash != std::string::npos && masked[hash] == '#';
    size_t p = isDirective ? hash + 1 : std::string::npos;
    if (isDirective) {
      while (p < masked.size() && (masked[p] == ' ' || masked[p] == '\t'))
        ++p;
      if (wordAt(masked, p, "if")) {
        auto v = ifConditionValue(masked, p + 2);
        conditions.push_back(
            {skipIncludes, v.has_value(), v.value_or(true), false});
        skipIncludes = currentSkip();
      } else if (wordAt(masked, p, "ifdef") ||
                 wordAt(masked, p, "ifndef")) {
        // Unknown condition: keep rewriting includes conservatively.
        conditions.push_back({skipIncludes, false, true, false});
        skipIncludes = currentSkip();
      } else if (wordAt(masked, p, "elif")) {
        if (!conditions.empty()) {
          auto v = ifConditionValue(masked, p + 4);
          conditions.back().condKnown = v.has_value();
          conditions.back().condValue = v.value_or(true);
          conditions.back().inElse = false;
          skipIncludes = currentSkip();
        }
      } else if (wordAt(masked, p, "else")) {
        if (!conditions.empty()) {
          conditions.back().inElse = true;
          skipIncludes = currentSkip();
        }
      } else if (wordAt(masked, p, "endif")) {
        if (!conditions.empty())
          conditions.pop_back();
        skipIncludes = currentSkip();
      }
    }

    if (!skipIncludes && isDirective && wordAt(masked, p, "include")) {
      size_t after = p + 7; // strlen("include")
      while (after < masked.size() &&
             (masked[after] == ' ' || masked[after] == '\t'))
        ++after;
      if (after < masked.size() &&
          (masked[after] == '"' || masked[after] == '<')) {
        char closer = masked[after] == '<' ? '>' : '"';
        size_t q1 = after;
        size_t q2 = q1 == std::string::npos ? std::string::npos
                                            : line.find(closer, q1 + 1);
        // Verify both delimiters came from source text, not from a comment.
        if (q2 != std::string::npos && masked[q2] == closer) {
          std::string inc = line.substr(q1 + 1, q2 - q1 - 1);
          if (llvm::StringRef(inc).ends_with(".hp")) {
            std::string path = resolveInclude(inc, currentPath);
            if (path.empty()) {
              Diag d;
              d.level = DiagLevel::Error;
              d.message = "cannot find C+ header '" + inc + "'";
              d.file = currentPath;
              diags.report(std::move(d));
            } else {
              std::string tempPath;
              auto known = processed.find(path);
              if (known != processed.end())
                tempPath = known->second;
              if (tempPath.empty()) {
                std::string err;
                // createTemporaryFile uses O_CREAT|O_EXCL with a random
                // suffix: unlike a pid/counter name it cannot be predicted
                // and raced through a symlink in a shared /tmp.  Write via
                // the returned descriptor, never by reopening the name.
                int headerFd = -1;
                size_t guardIndex = guards.size();
                bool guardAdded = false;
                llvm::SmallString<256> tmp;
                if (llvm::sys::fs::createTemporaryFile("cplus-hp", ".h",
                                                        headerFd, tmp)) {
                  err = "cannot create a unique temporary header";
                } else {
                  tempPath = tmp.str().str();
                  // Reserve the path *before* recursion: this is the cycle
                  // guard. A nested include of this header reuses tempPath,
                  // and the C include guard in the lowered header terminates
                  // the include at compile time. Unguarded cycles still fail
                  // loudly in the backend ("include nesting too deep").
                  processed[path] = tempPath;
                  state.pendingFds[path] = headerFd;
                  guards.emplace_back();
                  guards[guardIndex].path = tempPath;
                  guards[guardIndex].keep = false;
                  guardAdded = true;

                  std::string header = readFile(path, &err);
                  if (err.empty()) {
                    header = preprocessModernHeaders(header, path, diags, mode,
                                                     guards, processed, state);
                    for (const std::string &decl :
                         extractTemplateDeclarations(header))
                      state.templateDecls.push_back(decl);
                    bool ok = false;
                    RewrittenSource headerInfo;
                    std::string lowered =
                        lowerUnit(header, path, diags, mode, &ok, &headerInfo,
                                  true);
                    for (const auto &summary : headerInfo.classSummaries)
                      registerExternalClassSummary(summary);
                    for (const auto &cls : headerInfo.classTypes)
                      registerExternalClass(
                          cls,
                          lowered.find(cls + "_ctor(") != std::string::npos);
                    for (const auto &res : headerInfo.resourceTypes)
                      registerExternalResource(res);
                    for (const auto &entry : headerInfo.functionReturnClasses)
                      registerExternalFunctionReturnClass(entry.first,
                                                          entry.second);
                    if (!writeFd(headerFd, lowered, &err))
                      llvm::sys::fs::remove(tempPath);
                  }
                  state.pendingFds.erase(path);
                }
                if (!err.empty()) {
                  Diag d;
                  d.level = DiagLevel::Error;
                  d.message = "cannot read/write lowered header '" + path +
                              "': " + err;
                  d.file = currentPath;
                  diags.report(std::move(d));
                  processed.erase(path);
                  llvm::sys::fs::remove(tempPath);
                  if (guardAdded)
                    guards[guardIndex].path.clear();
                  tempPath.clear();
                }
              }
              if (!tempPath.empty())
                line.replace(q1, q2 - q1 + 1, "\"" + tempPath + "\"");
            }
          }
        }
      }
    }
    result += line;
  }
  // std::getline strips trailing newlines.  Restore the exact count so the
  // lowered C keeps blank lines at EOF byte-for-byte (a real C fixture ends
  // with `}\n\n\n`; restoring only one newline lost two bytes).
  size_t trailing = 0;
  for (size_t i = source.size(); i > 0 && source[i - 1] == '\n'; --i)
    ++trailing;
  while (!result.empty() && result.back() == '\n')
    result.pop_back();
  result.append(trailing, '\n');
  return result;
}

/// Locate the runtime source so it can be instrumented for sanitizer builds.
/// Deliberately does NOT use findSourceRoot(): CPLUS_ROOT is an untrusted env
/// override and a fake root with a no-op __cplus_bounds_check would silently
/// disable the runtime safety checks. Only the compiled-in source tree and
/// the installed layout (both shipped with the compiler) are trusted.
static std::string runtimeSourcePath() {
#ifdef CPLUS_SOURCE_DIR
  std::string candidate =
      joinPath(CPLUS_SOURCE_DIR, "runtime/cplus_runtime.c");
  if (fileExists(candidate))
    return candidate;
#endif
  std::string exe = llvm::sys::fs::getMainExecutable("c+", nullptr);
  if (!exe.empty()) {
    std::string dir = llvm::sys::path::parent_path(exe).str();
    for (const char *up : {"", "../", "../../"}) {
      std::string candidate = joinPath(dir, up) + "/runtime/cplus_runtime.c";
      if (fileExists(candidate))
        return candidate;
    }
  }
  return std::string();
}

static Sanitizer effectiveSanitizer(const DriverOptions &opts) {
  if (!opts.sanitizerExplicit && opts.mode == Mode::LegacyC)
    return Sanitizer::None;
  // The pinned WASI sysroot carries no sanitizer runtime. An implicit default
  // is dropped here; an explicit request is rejected in runDriver() instead
  // of silently building without the requested instrumentation. The browser
  // target has the same contract for the same reason.
  if ((opts.target == TargetKind::Wasm32Wasi ||
       opts.target == TargetKind::Wasm32Emscripten) &&
      !opts.sanitizerExplicit)
    return Sanitizer::None;
#if defined(_WIN32)
  // The official LLVM Windows packages ship no usable UBSan runtime (the x64
  // archive's runtime misses its dbghelp dependencies and the arm64 package
  // omits the library), so the implicit default is off on Windows.  An
  // explicit --sanitize= still goes through the compile-and-run capability
  // probe and is rejected when the backend cannot provide it.
  if (!opts.sanitizerExplicit)
    return Sanitizer::None;
#endif
  return opts.sanitizer;
}

/// `check` is static analysis only: it never links an executable, probes a
/// backend capability, or instruments the C+ runtime. All three decisions
/// share this predicate so the command cannot accidentally opt into one path.
static bool isCheckCommand(const DriverOptions &opts) {
  return opts.command == "check";
}

/// Return a human-readable conflict when two sanitizers cannot coexist.
static std::string sanitizerConflict(Sanitizer s) {
  if (wants(s, Sanitizer::Address) && wants(s, Sanitizer::Thread))
    return "address and thread sanitizers cannot be combined";
  if (wants(s, Sanitizer::Address) && wants(s, Sanitizer::Memory))
    return "address and memory sanitizers cannot be combined";
  if (wants(s, Sanitizer::Thread) && wants(s, Sanitizer::Memory))
    return "thread and memory sanitizers cannot be combined";
  if (wants(s, Sanitizer::Leak) &&
      (wants(s, Sanitizer::Address) || wants(s, Sanitizer::Thread) ||
       wants(s, Sanitizer::Memory)))
    return "leak sanitizer must be selected alone or with undefined/cfi/integer";
  if (wants(s, Sanitizer::Cfi) &&
      (wants(s, Sanitizer::Memory) || wants(s, Sanitizer::Thread)))
    return "cfi cannot be combined with memory or thread sanitizers";
  return std::string();
}

/// Every selectable sanitizer bit and its user-facing name. Shared by the
/// capability probe, diagnostics and `--print-sanitizers` so the three cannot
/// drift apart.
struct SanitizerEntry {
  Sanitizer bit;
  const char *name;
};

static const SanitizerEntry kSanitizerEntries[] = {
    {Sanitizer::Address, "address"},   {Sanitizer::Undefined, "undefined"},
    {Sanitizer::Memory, "memory"},     {Sanitizer::Thread, "thread"},
    {Sanitizer::Leak, "leak"},         {Sanitizer::Cfi, "cfi"},
    {Sanitizer::Integer, "integer"},
};

/// Flags for one sanitizer bit. CFI needs LTO and non-trapping mode so a
/// violation produces a diagnostic instead of a silent SIGTRAP.
static void addSanitizerFlags(std::vector<std::string> &args, Sanitizer san) {
  // An explicit "none" (--sanitize=none / --no-sanitize) must never emit any
  // -fsanitize/-fno-sanitize flag, not even the common debug-info options.
  if (san == Sanitizer::None)
    return;
  if (wants(san, Sanitizer::Address))
    args.push_back("-fsanitize=address");
  if (wants(san, Sanitizer::Undefined))
    args.push_back("-fsanitize=undefined,bounds,null,alignment");
  if (wants(san, Sanitizer::Memory))
    args.push_back("-fsanitize=memory");
  if (wants(san, Sanitizer::Thread)) {
    args.push_back("-fsanitize=thread");
#ifndef _WIN32
    args.push_back("-pthread");
#endif
  }
  if (wants(san, Sanitizer::Leak))
    args.push_back("-fsanitize=leak");
  if (wants(san, Sanitizer::Cfi)) {
    args.push_back("-fsanitize=cfi");
    args.push_back("-flto");
    args.push_back("-fvisibility=hidden");
    args.push_back("-fno-sanitize-trap=cfi");
  }
  if (wants(san, Sanitizer::Integer))
    args.push_back("-fsanitize=unsigned-integer-overflow,"
                   "implicit-integer-truncation,"
                   "implicit-integer-arithmetic-value-change");
  args.push_back("-fno-sanitize-recover=all");
  args.push_back("-fno-omit-frame-pointer");
  args.push_back("-g"); // debug info for actionable stack traces
}

/// Clang accepts most single-dash options with a double-dash spelling too.
/// Normalize one leading '-' before gate comparisons so spellings such as
/// `--include=evil.h`, `--fno-sanitize-recover=all` or `--Wno-error=format`
/// cannot evade a gate that matches only the single-dash form.
static llvm::StringRef normalizeFlag(llvm::StringRef a) {
  if (a.size() > 2 && a[0] == '-' && a[1] == '-' && a[2] != '-')
    return a.drop_front();
  return a;
}

static std::vector<llvm::StringRef> splitFlagList(llvm::StringRef list);
static bool sanitizerNameIs(llvm::StringRef token, llvm::StringRef canonical);

/// True when pass-through flags disable the backend's signed-overflow
/// sanitizer. checkAstSafety() suppresses native arithmetic guards when the
/// driver selected that sanitizer, so disabling it from `extraArgs` would
/// leave signed overflow silently unenforced. Reject the contradictory
/// configuration instead of letting the gate be bypassed.
static bool extraArgsDisableSignedOverflow(const std::vector<std::string> &extra) {
  for (const auto &raw : extra) {
    llvm::StringRef a = normalizeFlag(raw);
    if (!a.starts_with("-fno-sanitize="))
      continue;
    for (llvm::StringRef token :
         splitFlagList(a.substr(strlen("-fno-sanitize="))))
      if (sanitizerNameIs(token, "undefined") ||
          sanitizerNameIs(token, "signed-integer-overflow"))
        return true;
  }
  return false;
}

/// Pass-through flags that change what the *real* clang compile parses but
/// are discarded before the in-memory safety AST (both checkAstSafety and
/// probeSafetyAst keep only -I/-D/-std). Accepting them in STRICT would let
/// `check` verify one program while `build` compiles a different one -- the
/// same class of bypass as the wave-1 `-D` divergence. Reject them rather
/// than trying to re-implement Clang's pre-processor in the probe. -isysroot
/// is intentionally allowed: it selects an SDK, which the safety analysis
/// does not use for its own decisions, and the regression suites pass it
/// through legitimately.
static bool extraArgsChangeParse(const std::vector<std::string> &extra) {
  for (const auto &raw : extra) {
    llvm::StringRef a = normalizeFlag(raw);
    // Prefix (not exact) matching covers -include=evil.h, --includeevil.h,
    // -imacros, -include-pch and the other header-search forms that change
    // what the backend parses but are discarded from the safety AST.
    if (a.starts_with("-include") || a.starts_with("-imacros") ||
        a.starts_with("-isystem") || a.starts_with("-iquote") ||
        a.starts_with("-idirafter") || a.starts_with("-iprefix") ||
        a.starts_with("-iwithprefix"))
      return true;
    // `--language[=]` is Clang's long spelling of `-x <lang>`: it changes
    // what the backend parses but, unlike `-std=`, is not forwarded to the
    // in-memory safety AST. Decide on the raw token here -- normalizeFlag()
    // would turn `--language=c++` into `-language=c++`, which matches neither
    // `-x` nor the -l library pass-through that previously accepted it.
    if (raw == "--language" || raw.starts_with("--language="))
      return true;
    if (a == "-x" ||
        (a.size() > 2 && a[0] == '-' && a[1] == 'x' &&
         std::isalpha(static_cast<unsigned char>(a[2]))))
      return true;
  }
  return false;
}

/// Clang's `--ld-path=` selects the linker used by the build. STRICT verifies
/// the compiled program, so a swapped linker is outside what the safety AST
/// can witness. Match the raw token: normalizeFlag() would rewrite it into
/// `-ld-path=`, which otherwise rides the ordinary `-l<lib>` allow-list.
static bool extraArgsChangeLinker(const std::vector<std::string> &extra) {
  for (const auto &raw : extra) {
    llvm::StringRef a = raw;
    if (a == "--ld-path" || a.starts_with("--ld-path="))
      return true;
  }
  return false;
}

/// Split a -f...= / -W...= value into whole tokens. Clang accepts ',' and '+'
/// as separators in several option lists, and a probe can combine names into a
/// single token ("undefined+all"). Whole-token comparison is essential: a
/// substring test for "signed-integer-overflow" would also match
/// "unsigned-integer-overflow", which does NOT gate signed overflow.
static std::vector<llvm::StringRef> splitFlagList(llvm::StringRef list) {
  std::vector<llvm::StringRef> out;
  size_t start = 0;
  while (start <= list.size()) {
    size_t sep = list.find_first_of(",+ ", start);
    llvm::StringRef token = list.substr(
        start, sep == llvm::StringRef::npos ? llvm::StringRef::npos
                                            : sep - start);
    token = token.trim();
    if (!token.empty())
      out.push_back(token);
    if (sep == llvm::StringRef::npos)
      break;
    start = sep + 1;
  }
  return out;
}

/// True when `token` denotes the same sanitizer group as `canonical`. Alias
/// spellings and the all-inclusive "all" are handled here so changing only the
/// spelling of a flag cannot slip past a gate that compares one canonical name.
static bool sanitizerNameIs(llvm::StringRef token, llvm::StringRef canonical) {
  if (token == "all")
    return true;
  if (token == canonical)
    return true;
  if (canonical == "undefined")
    return token == "ubsan" || token == "signed-integer-overflow";
  if (canonical == "address")
    return token == "asan";
  if (canonical == "memory")
    return token == "msan";
  if (canonical == "thread")
    return token == "tsan";
  if (canonical == "leak")
    return token == "lsan";
  if (canonical == "integer")
    return token == "unsigned" || token == "unsigned-integer-overflow" ||
           token == "implicit-integer-truncation" ||
           token == "implicit-integer-arithmetic-value-change";
  return false;
}

/// Whole-token membership for -f...= lists (separator- and alias-aware).
static bool sanitizerListHas(llvm::StringRef list,
                             llvm::ArrayRef<llvm::StringRef> tokens) {
  for (llvm::StringRef part : splitFlagList(list))
    for (llvm::StringRef wanted : tokens)
      if (sanitizerNameIs(part, wanted))
        return true;
  return false;
}

/// A pass-through `-fsanitize-recover=`/`-fno-sanitize-trap=` appended after
/// base overrides the driver's `-fno-sanitize-recover=all`. With native
/// arithmetic guards suppressed by the selected UBSan, that turns an aborting
/// overflow check into a silent recovery -- a STRICT soundness hole.
static bool extraArgsWeakenSanitizerAbort(const std::vector<std::string> &extra) {
  static const llvm::StringRef kAbort[] = {"all", "undefined",
                                           "signed-integer-overflow"};
  for (const auto &raw : extra) {
    llvm::StringRef a = normalizeFlag(raw);
    // The bare spellings mean "all" in Clang and must not be missed.
    if (a == "-fsanitize-recover" || a == "-fno-sanitize-trap")
      return true;
    if (a.starts_with("-fsanitize-recover="))
      if (sanitizerListHas(a.substr(strlen("-fsanitize-recover=")), kAbort))
        return true;
    if (a.starts_with("-fno-sanitize-trap="))
      if (sanitizerListHas(a.substr(strlen("-fno-sanitize-trap=")), kAbort))
        return true;
  }
  return false;
}

/// Bounds/null/alignment sanitizers are an independent witness for the C+
/// checks. Disabling them via pass-through would let a runtime-swapped or
/// otherwise broken check go unnoticed, so STRICT rejects the downgrade.
static bool extraArgsDisablePointerSanitizers(
    const std::vector<std::string> &extra) {
  static const llvm::StringRef kPtr[] = {"bounds", "null", "alignment"};
  for (const auto &raw : extra) {
    llvm::StringRef a = normalizeFlag(raw);
    if (a.starts_with("-fno-sanitize="))
      if (sanitizerListHas(a.substr(strlen("-fno-sanitize=")), kPtr))
        return true;
  }
  return false;
}

/// Safety warnings promoted to errors by backendArgs() are a core STRICT gate.
/// `-Wno-error=<safety>` (or `-Wno-<safety>`) appended after base downgrades
/// them back to warnings, so `check` would report success on an unsafe TU.
static bool extraArgsWeakenSafetyWarnings(
    const std::vector<std::string> &extra) {
  static const llvm::StringRef kSafety[] = {
      "array-bounds", "return-stack-address", "uninitialized",
      "sizeof-array-argument", "sizeof-pointer-div", "format-security",
      "unsequenced", "shift-count-overflow", "shift-negative-value",
      "varargs", "switch", "all"};
  for (const auto &raw : extra) {
    llvm::StringRef a = normalizeFlag(raw);
    if (a == "-Wno-error" || a == "-w")
      return true; // disables every -Werror= gate below
    llvm::StringRef list;
    if (a.starts_with("-Wno-error="))
      list = a.substr(strlen("-Wno-error="));
    else if (a.starts_with("-Wno-"))
      list = a.substr(strlen("-Wno-"));
    else
      continue;
    for (llvm::StringRef token : splitFlagList(list)) {
      if (token == "all")
        return true;
      // Group spellings are honoured by Clang too: `-Wno-error=format`
      // downgrades -Werror=format-security, `shift` covers both shift gates.
      for (llvm::StringRef gate : kSafety)
        if (token == gate ||
            (token.size() < gate.size() && gate.starts_with(token) &&
             gate[token.size()] == '-'))
          return true;
    }
  }
  return false;
}

/// Conservative allow-list of pass-through tokens accepted in STRICT Safe mode.
/// STRICT promises that the program analysed is the program compiled and that
/// no gate can be downgraded. Pass-through arguments are an unbounded input
/// surface (`--` is especially dangerous because it bypasses Main.cpp's flag
/// classification), so instead of growing a deny-list we accept only this
/// small, fixed set that the suites legitimately use. Everything else --
/// -Xclang/-Xpreprocessor/@response, -include/-imacros/-isystem/-x spellings,
/// -U/-f... sanitizer toggles, -Wno-* downgrades and bare inputs -- fails
/// closed. Adding a flag here is an explicit, reviewable decision.
/// Only -I/-D/-std= are forwarded to the in-memory safety ASTs; the other
/// accepted flags either do not affect parsing or are link/codegen only, so
/// check and build keep identical safety-AST inputs.
/// Only optimization levels that keep IEEE-754 semantics are allowed in
/// STRICT.  `-Ofast` implies `-ffast-math` / `-ffinite-math-only`, which lets
/// the backend delete the `isnan()` guards that C+'s numeric traps rely on.
static bool isSafeOptimizationFlag(llvm::StringRef s) {
  static const llvm::StringRef kSafe[] = {"-O",  "-O0", "-O1", "-O2",
                                          "-O3", "-Os", "-Oz", "-Og"};
  for (llvm::StringRef allowed : kSafe)
    if (s == allowed)
      return true;
  return false;
}

/// Link inputs given as bare paths (static archives, shared objects and
/// object files) are files, not flags. They must survive the linker-only
/// filter on a `-c` step and are accepted by the STRICT allow-list, where
/// cross-TU ABI is checked through each object's interface manifest.
static bool isLinkInputPath(llvm::StringRef s) {
  return s.ends_with(".a") || s.ends_with(".so") || s.ends_with(".dylib") ||
         s.ends_with(".lib") || s.ends_with(".o") || s.ends_with(".obj") ||
         s.ends_with(".tbd");
}

static bool strictSafePassthroughAllowed(const std::vector<std::string> &extra) {
  for (size_t i = 0; i < extra.size(); ++i) {
    llvm::StringRef raw = extra[i];
    llvm::StringRef s = normalizeFlag(raw);
    // Clang expands @response files itself, after the driver's gates, so a
    // token like `@rsp` can hide `-include evil.h` from every flag check.
    // Never allow the @ spelling in STRICT.
    if (raw.starts_with("@"))
      return false;
    // Objects and archives reach the STRICT link through the manifest check
    // below; rejecting them as pass-through tokens made every separate
    // compilation link fail in STRICT while --default accepted it.
    if (!raw.starts_with("-") && isLinkInputPath(raw))
      continue;
    // A double-dash token is NOT merely a spelling variant of its single-dash
    // form: Clang reserves `--foo` for its own options, several of which change
    // behaviour (--ld-path=, --language=, --include=, --target=). Deciding on
    // normalized tokens let --ld-path= and --language= masquerade as ordinary
    // `-l<lib>` flags. Accept only this explicit, reviewable set of long-form
    // spellings whose single-dash equivalents are already safe here.
    // --sysroot selects an SDK just like the allowed -isysroot and is not used
    // by the safety analysis. --std= is excluded on purpose: unlike -std= it
    // is not forwarded to the in-memory safety ASTs, so allowing it would
    // analyse one language standard while compiling another.
    const bool longForm =
        raw.size() > 2 && raw.starts_with("--") && raw[2] != '-';
    if (longForm) {
      if (raw == "--sysroot") {
        if (++i >= extra.size())
          return false; // dangling value: fail closed
        continue;
      }
      if (raw.starts_with("--sysroot="))
        continue;
      return false;
    }
    // Two-token forms produced by Main.cpp (`-I dir`, `-D NAME`, ...) and by
    // `-- -isysroot dir`. Consume the value so a path is not mistaken for a
    // bare/injected token.
    if (s == "-I" || s == "-D" || s == "-L" || s == "-l" || s == "-isysroot") {
      if (++i >= extra.size())
        return false; // dangling value: fail closed
      continue;
    }
    if (s.starts_with("-I") || s.starts_with("-D") || s.starts_with("-L") ||
        s.starts_with("-l") || s.starts_with("-std=") ||
        s.starts_with("-isysroot") || isSafeOptimizationFlag(s))
      continue;
    // -U is deliberately excluded: it is parse-affecting but is NOT forwarded
    // to the safety AST, so allowing it would break check/build parity.
    if (s == "-g" || s == "-pthread" || s == "-pedantic" || s == "-ansi" ||
        s == "-pipe" || s == "-fno-common")
      continue;
    if (s.starts_with("-W")) {
      // -Wno-* (including -Wno-error groups) can downgrade STRICT's promoted
      // warnings; additive forms (-Wall, -Wextra, -Werror=...) are fine.
      if (s == "-Wno-error" || s.starts_with("-Wno-"))
        return false;
      // -Wl,/-Wa,/-Wp,/-Wf, are Clang's "forward this list to the linker /
      // assembler / preprocessor" spellings, NOT warning flags. They can
      // inject e.g. -Wl,--wrap=__cplus_bounds_check after every safety gate,
      // interposing instrumentation that the safety AST never sees. Reject
      // them and any comma-bearing -W token; ordinary warning flags never
      // contain a comma, so this is not a blanket -W rejection.
      if (s.find(',') != llvm::StringRef::npos || s == "-Wl" || s == "-Wa" ||
          s == "-Wp" || s == "-Wf")
        return false;
      continue;
    }
    return false;
  }
  return true;
}

/// The driver reserves the CPLUS* gate macros, and the runtime/instrumentation
/// reserves an explicit set of helper entry points (isReservedHelperName). A
/// pass-through -D/-U that redefines one can neutralise a check in the
/// *compiled* program while the analysis still sees a well-formed AST, so
/// STRICT refuses them. Ordinary project macros keep working.
static bool redefinesReservedCPlusMacro(const std::vector<std::string> &extra) {
  for (size_t i = 0; i < extra.size(); ++i) {
    llvm::StringRef a = normalizeFlag(extra[i]);
    llvm::StringRef def;
    if (a == "-D" || a == "-U") {
      if (i + 1 >= extra.size())
        return true;
      def = llvm::StringRef(extra[++i]);
    } else if (a.starts_with("-D") || a.starts_with("-U")) {
      def = a.substr(2);
    } else {
      continue;
    }
    // Clang trims leading whitespace in `-D " CPLUS_STRICT=0"` and still
    // defines the macro.  Trim it here too, then require a well-formed
    // identifier: an empty/malformed name must fail closed, not sail past
    // the reserved-name checks (issue #109).
    def = def.ltrim(" \t");
    if (def.empty() ||
        !(std::isalpha(static_cast<unsigned char>(def[0])) || def[0] == '_'))
      return true;
    size_t len = 0;
    while (len < def.size() &&
           (std::isalnum(static_cast<unsigned char>(def[len])) ||
            def[len] == '_'))
      ++len;
    llvm::StringRef name = def.take_front(len);
    // The whole CPLUS/CPLUS_/CPLUS<Name> gate family and the implementation
    // namespace (__cplus_*, reserved to the implementation) are closed sets;
    // reserve the prefix so a future gate macro cannot be redefined by a
    // pass-through -D before its name is added here.
    if (name == "CPLUS" || name.starts_with("CPLUS") ||
        name.starts_with("__cplus_") || isReservedHelperName(name))
      return true;
  }
  return false;
}

/// The exact -Werror= safety flags backendArgs() installs. Re-appended after
/// pass-through flags so a user flag cannot silently downgrade a gate even in
/// modes where we do not hard-reject it.
static std::vector<std::string> safetyWarningErrorFlags() {
  return {"-Werror=array-bounds",        "-Werror=return-stack-address",
          "-Werror=uninitialized",       "-Wwrite-strings",
          "-Werror=sizeof-array-argument", "-Werror=sizeof-pointer-div",
          "-Werror=format-security",     "-Werror=unsequenced",
          "-Werror=shift-count-overflow", "-Werror=shift-negative-value",
          "-Werror=varargs",             "-Werror=switch"};
}

/// Location of the pinned WASI assets: the wasm32-wasi sysroot tarball and the
/// runtime objects built against it (website/playground/cplus-wasm). The same
/// pinned files feed the browser playground, so the CLI and browser targets
/// share one ABI and one sysroot.
static bool wasmAssetLayoutValid(const std::string &dir) {
  return fileExists(joinPath(dir, "cplus-runtime.wasmobj")) &&
         fileExists(joinPath(dir, "mman-shim.wasmobj")) &&
         fileExists(joinPath(dir, "safelibs-shim.wasmobj")) &&
         fileExists(joinPath(dir, "sysroot.tar"));
}

static std::string findWasmAssetDir() {
  std::string env = g_strictSafePaths ? std::string() : envOr("CPLUS_WASM_DIR");
  if (!env.empty() && wasmAssetLayoutValid(env))
    return env;
#ifdef CPLUS_SOURCE_DIR
  std::string built = joinPath(CPLUS_SOURCE_DIR, "website/playground/cplus-wasm");
  if (wasmAssetLayoutValid(built))
    return built;
#endif
  std::string root = findSourceRoot(!g_strictSafePaths);
  if (!root.empty()) {
    std::string cand = joinPath(root, "website/playground/cplus-wasm");
    if (wasmAssetLayoutValid(cand))
      return cand;
  }
  std::string exe = llvm::sys::fs::getMainExecutable("c+", nullptr);
  if (!exe.empty()) {
    std::string dir = llvm::sys::path::parent_path(exe).str();
    for (const char *up : {"", "../", "../../"}) {
      std::string share = joinPath(joinPath(dir, up), "share/cplus/wasm");
      if (wasmAssetLayoutValid(share))
        return share;
    }
  }
  return std::string();
}

static bool wasmSysrootValid(const std::string &dir) {
  return fileExists(joinPath(dir, "include/wasm32-wasi/stdio.h")) &&
         fileExists(joinPath(dir, "lib/wasm32-wasi/libc.a"));
}

static std::string sha1HexOfFile(const std::string &path) {
  auto buf = llvm::MemoryBuffer::getFile(path);
  if (!buf)
    return std::string();
  llvm::StringRef text = (*buf)->getBuffer();
  auto digest = llvm::SHA1::hash(
      llvm::ArrayRef<uint8_t>(reinterpret_cast<const uint8_t *>(text.data()),
                              text.size()));
  static const char *hex = "0123456789abcdef";
  std::string out;
  out.reserve(digest.size() * 2);
  for (uint8_t byte : digest) {
    out.push_back(hex[byte >> 4]);
    out.push_back(hex[byte & 0xf]);
  }
  return out;
}

/// Extract the pinned wasm32-wasi sysroot tarball into a content-addressed
/// cache directory under the system temp dir. The hash keeps two versions of
/// the tarball from sharing a directory, and a warm cache skips extraction.
static std::string extractWasmSysroot(const std::string &assetDir,
                                      std::string *err) {
  std::string tar = joinPath(assetDir, "sysroot.tar");
  if (!fileExists(tar)) {
    *err = "pinned WASI sysroot tarball not found: " + tar;
    return std::string();
  }
  std::string hash = sha1HexOfFile(tar);
  if (hash.empty()) {
    *err = "cannot read pinned WASI sysroot tarball: " + tar;
    return std::string();
  }
  llvm::SmallString<256> cache;
  llvm::sys::path::system_temp_directory(true, cache);
  llvm::sys::path::append(cache, "cplus-wasi-sysroot-" + hash.substr(0, 16));
  std::string dir = cache.str().str();
  if (wasmSysrootValid(dir))
    return dir;
  std::error_code ec = llvm::sys::fs::create_directories(dir);
  if (ec) {
    *err = "cannot create WASI sysroot cache directory '" + dir +
           "': " + ec.message();
    return std::string();
  }
  auto tarExe = llvm::sys::findProgramByName("tar");
  if (!tarExe) {
    *err = "cannot extract the pinned WASI sysroot: 'tar' is not on PATH "
           "(set CPLUS_WASI_SYSROOT to an extracted wasm32-wasi sysroot)";
    return std::string();
  }
  std::vector<std::string> args = {"tar", "xf", tar, "-C", dir};
  std::vector<llvm::StringRef> argv;
  for (const auto &a : args)
    argv.push_back(a);
  int rc = llvm::sys::ExecuteAndWait(*tarExe, argv);
  if (rc != 0 || !wasmSysrootValid(dir)) {
    *err = "failed to extract the pinned WASI sysroot (" + tar + ")";
    return std::string();
  }
  return dir;
}

/// Resolve an extracted wasm32-wasi sysroot: CPLUS_WASI_SYSROOT when set
/// (DEFAULT/LEGACY only), otherwise the pinned tarball extracted on demand.
static std::string wasmSysrootDir(const std::string &assetDir,
                                  std::string *err) {
  std::string env =
      g_strictSafePaths ? std::string() : envOr("CPLUS_WASI_SYSROOT");
  if (!env.empty()) {
    if (wasmSysrootValid(env))
      return env;
    *err = "CPLUS_WASI_SYSROOT='" + env +
           "' is not an extracted wasm32-wasi sysroot (expected "
           "include/wasm32-wasi/stdio.h and lib/wasm32-wasi/libc.a)";
    return std::string();
  }
  if (assetDir.empty()) {
    *err = "WASI toolchain assets not found (cplus-runtime.wasmobj, "
           "mman-shim.wasmobj, safelibs-shim.wasmobj, sysroot.tar); set "
           "CPLUS_WASM_DIR to website/playground/cplus-wasm or install the "
           "C+ SDK share/cplus/wasm directory";
    return std::string();
  }
  return extractWasmSysroot(assetDir, err);
}

/// Clang resource directory shipped inside the pinned sysroot tarball. Its
/// builtins archive belongs to the sysroot compiler version, so it is used
/// together with the matching clang-20 builtin headers.
static std::string wasmResourceDir(const std::string &sysroot) {
  std::string clangDir = joinPath(sysroot, "lib/clang");
  std::error_code ec;
  for (llvm::sys::fs::directory_iterator it(clangDir, ec), end; !ec && it != end;
       it.increment(ec)) {
    std::string candidate = it->path();
    if (llvm::sys::fs::is_directory(joinPath(candidate,
                                             "lib/wasm32-unknown-wasi")))
      return candidate;
  }
  return std::string();
}

/// Probe whether the selected backend understands the wasm32-wasi target and
/// the `-mllvm -wasm-enable-sjlj` lowering the C+ exception runtime uses.
/// Runs only a syntax-only parse of an empty file: no sysroot, no link.
static bool clangSupportsWasm(const std::string &clang) {
  llvm::SmallString<256> tmp;
  int fd = -1;
  if (llvm::sys::fs::createTemporaryFile("cplus-wasm-probe", ".c", fd, tmp))
    return false;
  TempFile guard;
  guard.path = tmp.str().str();
  std::string werr;
  if (!writeFd(fd, "int main(void){return 0;}\n", &werr))
    return false;
  llvm::SmallString<256> outPath, errPath;
  if (llvm::sys::fs::createTemporaryFile("cplus-wasm-probe", ".out", outPath) ||
      llvm::sys::fs::createTemporaryFile("cplus-wasm-probe", ".err", errPath))
    return false;
  TempFile outGuard;
  outGuard.path = outPath.str().str();
  TempFile errGuard;
  errGuard.path = errPath.str().str();
  std::vector<llvm::StringRef> argv = {
      clang, "--target=wasm32-wasi", "-mllvm", "-wasm-enable-sjlj",
      "-fsyntax-only", "-Wno-deprecated", tmp.str()};
  std::optional<llvm::StringRef> redirects[3] = {
      std::nullopt, llvm::StringRef(outPath.str()), llvm::StringRef(errPath.str())};
  int rc = llvm::sys::ExecuteAndWait(
      clang, argv, std::nullopt,
      llvm::ArrayRef<std::optional<llvm::StringRef>>(redirects), 0, 0);
  std::string rerr;
  std::string output = readFile(outPath.str().str(), &rerr);
  output += readFile(errPath.str().str(), &rerr);
  // Some clang builds (notably Apple clang before the option landed) report an
  // unknown LLVM option and still exit 0. Capture both streams and treat that
  // diagnostic as unsupported.
  return rc == 0 &&
         output.find("Unknown command line argument") == std::string::npos &&
         output.find("wasm-enable-sjlj") == std::string::npos;
}

/// Read the first line of `clang --version` (stdout captured via a temp file).
static std::string clangVersionBanner(const std::string &clang) {
  llvm::SmallString<256> outPath;
  if (llvm::sys::fs::createTemporaryFile("cplus-clangver", ".txt", outPath))
    return std::string();
  TempFile guard;
  guard.path = outPath.str().str();
  std::vector<llvm::StringRef> argv;
  argv.push_back(clang);
  argv.push_back("--version");
  std::optional<llvm::StringRef> redirects[3] = {
      std::nullopt, llvm::StringRef(outPath.str()), std::nullopt};
  int rc = llvm::sys::ExecuteAndWait(
      clang, argv, std::nullopt,
      llvm::ArrayRef<std::optional<llvm::StringRef>>(redirects), 0, 0);
  if (rc != 0)
    return std::string();
  std::ifstream in(outPath.str().str());
  std::string line;
  std::getline(in, line);
  return line;
}

/// The pinned WASI sysroot and libsetjmp use the clang-20 wasm setjmp ABI.
/// Upstream Clang < 20 lowers setjmp to emscripten-style `env.saveSetjmp`
/// imports, which no WASI host provides, so that combination is rejected
/// instead of producing a module that traps at run time. Apple clang numbers
/// its own versions and is not subject to the LLVM-major check.
static bool wasmBackendVersionCompatible(const std::string &clang,
                                         std::string *error) {
  std::string banner = clangVersionBanner(clang);
  if (banner.empty())
    return true; // unknown banner: let the compile itself be the arbiter
  if (banner.find("Apple clang") != std::string::npos)
    return true;
  size_t pos = banner.find("clang version ");
  if (pos == std::string::npos)
    return true;
  std::string rest = banner.substr(pos + strlen("clang version "));
  int major = std::atoi(rest.c_str());
  if (major >= 20)
    return true;
  if (error) {
    *error = "target wasm32-wasi requires LLVM Clang >= 20 (found '" + banner +
             "'); the pinned WASI sysroot/libsetjmp use the clang-20 wasm "
             "setjmp ABI and older clang emits incompatible emscripten-style "
             "setjmp imports";
  }
  return false;
}

/// Resolve a backend that can drive the wasm32-wasi target: it must support
/// the target triple and a compatible wasm setjmp lowering. The native
/// findClangBinary() preference (e.g. Apple clang on macOS) can be a version
/// without -wasm-enable-sjlj, so a dedicated search falls back to newer LLVM
/// toolchains shipped on the machine. STRICT ignores the env overrides, like
/// findClangBinary().
static std::string findWasmClangBinary() {
  auto usable = [](const std::string &c) {
    if (c.empty() || !fileExists(c))
      return false;
    std::string verr;
    return clangSupportsWasm(c) && wasmBackendVersionCompatible(c, &verr);
  };
  if (!g_strictSafePaths) {
    // An explicit backend override is honoured as given; validation reports
    // the incompatibility instead of silently choosing another compiler.
    std::string env = envOr("CPLUS_WASM_CLANG");
    if (!env.empty() && fileExists(env))
      return env;
    std::string legacy = envOr("CPLUS_CLANG");
    if (!legacy.empty() && fileExists(legacy))
      return legacy;
  }
  std::string base = findClangBinary();
  if (usable(base))
    return base;
  for (const char *name :
       {"clang-23", "clang-22", "clang-21", "clang-20", "clang"}) {
    if (auto found = llvm::sys::findProgramByName(name)) {
      if (usable(*found))
        return *found;
    }
  }
  for (const char *cand : {"/opt/homebrew/opt/llvm/bin/clang",
                           "/usr/local/opt/llvm/bin/clang",
                           "/usr/lib/llvm-23/bin/clang",
                           "/usr/lib/llvm-22/bin/clang",
                           "/usr/lib/llvm-21/bin/clang",
                           "/usr/lib/llvm-20/bin/clang"}) {
    if (usable(cand))
      return cand;
  }
  return base;
}

/// Locate the wasm linker (`wasm-ld`) used by the wasm32-wasi link step.
/// It ships in LLVM's lld package; without it clang reports an opaque
/// posix_spawn failure, so availability is checked and reported explicitly.
static std::string findWasmLinker(const std::string &clang) {
  std::string dir = llvm::sys::path::parent_path(clang).str();
  if (!dir.empty()) {
    std::string sibling = joinPath(dir, "wasm-ld");
    if (fileExists(sibling))
      return sibling;
  }
  if (auto found = llvm::sys::findProgramByName("wasm-ld"))
    return *found;
  for (const char *cand : {"/opt/homebrew/bin/wasm-ld",
                           "/usr/local/bin/wasm-ld", "/usr/bin/wasm-ld",
                           "/usr/lib/llvm-20/bin/wasm-ld",
                           "/usr/lib/llvm-21/bin/wasm-ld",
                           "/usr/lib/llvm-22/bin/wasm-ld",
                           "/usr/lib/llvm-23/bin/wasm-ld"}) {
    if (fileExists(cand))
      return cand;
  }
  return std::string();
}

/// Target flags shared by every wasm32-wasi compile and link step.
static std::vector<std::string> wasmBackendFlags(const std::string &sysroot,
                                                 const std::string &assetDir) {
  std::vector<std::string> flags;
  flags.push_back("--target=wasm32-wasi");
  flags.push_back("-Wno-deprecated");
  if (!sysroot.empty()) {
    flags.push_back("--sysroot=" + sysroot);
    std::string resourceDir = wasmResourceDir(sysroot);
    if (!resourceDir.empty())
      flags.push_back("-resource-dir=" + resourceDir);
  }
  // The browser pipeline substitutes its own <sys/mman.h> backed by
  // mman-shim.wasmobj; the stock WASI header refuses to compile without
  // -D_WASI_EMULATED_MMAN. Reuse the same shim header for CLI parity.
  if (!assetDir.empty() && llvm::sys::fs::is_directory(joinPath(assetDir, "src")))
    flags.push_back("-I" + joinPath(assetDir, "src"));
  // Browser-parity stack/arena reservations: the default C+ headers reserve
  // 256 MiB for the data stack, which does not fit a default wasm memory.
  flags.push_back("-DSTDLIB_DATASTACK_RESERVE=(512u*1024u)");
  flags.push_back("-DCPLUS_STL_STRING_RESERVE=(64u*1024u)");
  flags.push_back("-DSTDLIB_ARENA_RESERVE=(64u*1024u)");
  return flags;
}

/// Emscripten toolchain for the browser target. The pinned minimum is the
/// first release that ships both the SDL3 port and the emdawnwebgpu remote
/// port (the WebGPU C API); an older toolchain is diagnosed up front instead
/// of failing later inside the port machinery.
static const int kEmscriptenMinMajor = 4;
static const int kEmscriptenMinMinor = 0;
static const int kEmscriptenMinPatch = 10;

/// First line of `<emcc> --version`.
static std::string emscriptenVersionBanner(const std::string &emcc) {
  llvm::SmallString<256> outPath;
  if (llvm::sys::fs::createTemporaryFile("cplus-emccver", ".txt", outPath))
    return std::string();
  TempFile guard;
  guard.path = outPath.str().str();
  std::vector<llvm::StringRef> argv;
  argv.push_back(emcc);
  argv.push_back("--version");
  std::optional<llvm::StringRef> redirects[3] = {
      std::nullopt, llvm::StringRef(outPath.str()), std::nullopt};
  int rc = llvm::sys::ExecuteAndWait(
      emcc, argv, std::nullopt,
      llvm::ArrayRef<std::optional<llvm::StringRef>>(redirects), 0, 0);
  if (rc != 0)
    return std::string();
  std::ifstream in(outPath.str().str());
  std::string line;
  std::getline(in, line);
  return line;
}

/// Pull "major.minor.patch" out of an `emcc --version` banner such as
/// `emcc (Emscripten gcc/clang-like replacement ...) 7.0.5-git`.
static bool parseEmscriptenVersion(const std::string &banner, int *major,
                                   int *minor, int *patch) {
  size_t pos = banner.rfind(')');
  std::string rest =
      pos == std::string::npos ? banner : banner.substr(pos + 1);
  size_t start = rest.find_first_of("0123456789");
  if (start == std::string::npos)
    return false;
  int a = 0, b = 0, c = 0;
  if (std::sscanf(rest.c_str() + start, "%d.%d.%d", &a, &b, &c) < 1)
    return false;
  *major = a;
  *minor = b;
  *patch = c;
  return true;
}

/// Resolve `emcc` for --target=wasm32-emscripten. Order: CPLUS_EMSCRIPTEN
/// (an emcc path or a directory containing emcc; ignored in STRICT like the
/// other environment overrides), an active emsdk (EMSDK), PATH, and the usual
/// install prefixes. An explicit CPLUS_EMSCRIPTEN path is returned as-is even
/// when it is missing, so validation can name the broken path.
static std::string findEmscriptenCompiler() {
  if (!g_strictSafePaths) {
    std::string env = envOr("CPLUS_EMSCRIPTEN");
    if (!env.empty()) {
      if (!llvm::sys::fs::is_directory(env))
        return env;
      for (const char *rel : {"emcc", "bin/emcc", "upstream/emscripten/emcc",
                              "emscripten/emcc"}) {
        std::string cand = joinPath(env, rel);
        if (fileExists(cand))
          return cand;
      }
      return joinPath(env, "emcc");
    }
    std::string emsdk = envOr("EMSDK");
    if (!emsdk.empty()) {
      for (const char *rel : {"upstream/emscripten/emcc",
                              "emscripten/emcc", "emcc"}) {
        std::string cand = joinPath(emsdk, rel);
        if (fileExists(cand))
          return cand;
      }
    }
  }
  if (auto found = llvm::sys::findProgramByName("emcc"))
    return *found;
  for (const char *cand : {"/opt/homebrew/bin/emcc", "/usr/local/bin/emcc",
                           "/usr/bin/emcc"}) {
    if (fileExists(cand))
      return cand;
  }
  return std::string();
}

/// The C++ linker driver (`em++`) beside emcc. The emdawnwebgpu port and the
/// C++ runtime it pulls in require a C++ link, so the browser target links
/// through em++ while each translation unit is still compiled as C.
static std::string emscriptenLinkerFor(const std::string &emcc) {
  std::string dir = llvm::sys::path::parent_path(emcc).str();
  if (dir.empty())
    return std::string();
  std::string emxx = joinPath(dir, "em++");
  return fileExists(emxx) ? emxx : std::string();
}

/// Diagnose the toolchain version and return the banner when it is new enough
/// to provide the SDL3 and emdawnwebgpu ports the target compiles against.
static bool emscriptenVersionCompatible(const std::string &emcc,
                                        std::string *versionOut,
                                        std::string *error) {
  std::string banner = emscriptenVersionBanner(emcc);
  if (versionOut)
    *versionOut = banner;
  if (banner.empty()) {
    if (error)
      *error = "target wasm32-emscripten could not run '" + emcc +
               " --version' to determine the Emscripten version";
    return false;
  }
  int major = 0, minor = 0, patch = 0;
  if (!parseEmscriptenVersion(banner, &major, &minor, &patch)) {
    if (error)
      *error = "target wasm32-emscripten cannot parse the Emscripten version "
               "from '" + banner + "'";
    return false;
  }
  if (major > kEmscriptenMinMajor ||
      (major == kEmscriptenMinMajor &&
       (minor > kEmscriptenMinMinor ||
        (minor == kEmscriptenMinMinor && patch >= kEmscriptenMinPatch))))
    return true;
  if (error)
    *error = "target wasm32-emscripten requires Emscripten >= " +
             std::to_string(kEmscriptenMinMajor) + "." +
             std::to_string(kEmscriptenMinMinor) + "." +
             std::to_string(kEmscriptenMinPatch) + " (found '" + banner +
             "'); the target links the SDL3 and emdawnwebgpu ports";
  return false;
}

/// `emcc --show-ports` output, cached per toolchain path for this process.
static const std::string &emscriptenPortList(const std::string &emcc) {
  static std::map<std::string, std::string> cache;
  auto it = cache.find(emcc);
  if (it != cache.end())
    return it->second;
  std::string ports;
  llvm::SmallString<256> outPath;
  if (!llvm::sys::fs::createTemporaryFile("cplus-emccports", ".txt", outPath)) {
    TempFile guard;
    guard.path = outPath.str().str();
    std::vector<llvm::StringRef> argv;
    argv.push_back(emcc);
    argv.push_back("--show-ports");
    std::optional<llvm::StringRef> redirects[3] = {
        std::nullopt, llvm::StringRef(outPath.str()), std::nullopt};
    if (llvm::sys::ExecuteAndWait(
            emcc, argv, std::nullopt,
            llvm::ArrayRef<std::optional<llvm::StringRef>>(redirects), 0, 0) ==
        0) {
      std::string ignored;
      ports = readFile(outPath.str().str(), &ignored);
    }
  }
  return cache[emcc] = ports;
}

static bool emscriptenHasPort(const std::string &ports, const char *port) {
  return ports.find(std::string("\n    ") + port + " ") != std::string::npos;
}

/// Target flags shared by every wasm32-emscripten compile and link step: the
/// SDL3 port (windows, renderer, input, audio, Nuklear's SDL3 backend) and the
/// emdawnwebgpu port (the WebGPU C API that stdlib/webgpu.hp wraps).
static std::vector<std::string> emscriptenBackendFlags() {
  std::vector<std::string> flags;
  flags.push_back("-sUSE_SDL=3");
  flags.push_back("--use-port=emdawnwebgpu");
  flags.push_back("-Wno-deprecated");
  flags.push_back("-DSTDLIB_DATASTACK_RESERVE=(512u*1024u)");
  flags.push_back("-DCPLUS_STL_STRING_RESERVE=(64u*1024u)");
  flags.push_back("-DSTDLIB_ARENA_RESERVE=(64u*1024u)");
  // Emscripten's dlmalloc aligns to 8 bytes on wasm32; the checked allocator
  // verifies that its backing blocks meet STDLIB_ALIGN_DEFAULT, so the target
  // declares its real malloc alignment instead of the 16-byte LP64 default.
  flags.push_back("-DSTDLIB_ALIGN_DEFAULT=8u");
  return flags;
}

bool parseTargetName(const std::string &value, TargetKind *out,
                     std::string *error) {
  if (value == "native" || value == llvm::sys::getDefaultTargetTriple()) {
    *out = TargetKind::Native;
    return true;
  }
  if (value == "wasm32-wasi") {
    *out = TargetKind::Wasm32Wasi;
    return true;
  }
  if (value == "wasm32-emscripten" || value == "wasm32-unknown-emscripten") {
    *out = TargetKind::Wasm32Emscripten;
    return true;
  }
  if (error) {
    *error = "unsupported target '" + value +
             "': supported targets are native, wasm32-wasi and "
             "wasm32-emscripten (wasm32-unknown-unknown, wasm64, threads, "
             "SIMD and the component model are not supported)";
  }
  return false;
}

namespace {
struct TargetCapability {
  const char *name;
  const char *status; // supported | partial | unsupported | unavailable
  const char *note;
};
} // namespace

static void printWasmCapabilities(llvm::raw_ostream &os, bool json,
                                  const std::string &clang,
                                  const std::string &assetDir,
                                  const std::string &sysroot,
                                  const std::string &sysrootErr) {
  const std::vector<TargetCapability> caps = {
      {"c_plus_lowering", "supported",
       "same LLVM-free frontend as native (rewriter, RAII, STL, bounds)"},
      {"ast_safety_analysis", "supported",
       "runs on the lowered C before target code generation"},
      {"ownership_analysis", "supported",
       "same per-TU analysis and cross-TU summaries as native"},
      {"strict_mode", "supported",
       "fail-closed; never falls back to DEFAULT or LEGACY"},
      {"bounds_checks", "supported", "static + dynamic instrumentation"},
      {"null_checks", "supported", "non-null analysis and runtime checks"},
      {"raii_move_defer", "supported", "lowered before target selection"},
      {"checked_arithmetic", "supported", "C+ runtime helpers linked in"},
      {"exceptions", "supported", "setjmp/longjmp via -wasm-enable-sjlj"},
      {"wasi_preview1_io", "supported", "stdin/stdout/stderr and exit status"},
      {"time", "partial",
       "time() is available; clock() is absent from the trimmed sysroot "
       "(link-time undefined symbol)"},
      {"threads", "unsupported",
       "no threads profile in wasm32-wasi/single-threaded"},
      {"runtime_sanitizers", "unsupported",
       "the pinned WASI sysroot ships no sanitizer runtime"},
      {"simd", "unsupported", "no SIMD capability is advertised or tested"},
      {"wasm64", "unsupported", "target triple is not selectable"},
      {"component_model", "unsupported", "no component-model support"},
      {"filesystem", "partial",
       "WASI preview1 only; access requires host preopens"},
      {"network", "unsupported", "not provided by the pinned sysroot"},
  };
  bool available = !clang.empty() && !assetDir.empty() && sysrootErr.empty();
  if (json) {
    os << "{\"schema\":\"cplus.target-capabilities/1\""
       << ",\"target\":\"wasm32-wasi\""
       << ",\"triple\":\"wasm32-wasi\""
       << ",\"status\":\"" << (available ? "supported" : "unavailable") << "\""
       << ",\"backend\":\"" << clang << "\""
       << ",\"assets\":";
    if (assetDir.empty())
      os << "null";
    else
      os << "\"" << assetDir << "\"";
    os << ",\"sysroot\":";
    if (sysroot.empty())
      os << "null";
    else
      os << "\"" << sysroot << "\"";
    os << ",\"capabilities\":{";
    for (size_t i = 0; i < caps.size(); ++i) {
      if (i)
        os << ",";
      os << "\"" << caps[i].name << "\":\"" << caps[i].status << "\"";
    }
    os << "}}\n";
    return;
  }
  os << "target: wasm32-wasi\n";
  os << "triple: wasm32-wasi\n";
  os << "status: " << (available ? "supported" : "unavailable") << "\n";
  os << "backend: " << clang << "\n";
  os << "assets: " << (assetDir.empty() ? "(not found)" : assetDir) << "\n";
  os << "sysroot: "
     << (sysroot.empty() ? (sysrootErr.empty() ? "(not found)" : sysrootErr)
                         : sysroot)
     << "\n";
  for (const auto &cap : caps)
    os << cap.name << ": " << cap.status << " - " << cap.note << "\n";
}

static void printEmscriptenCapabilities(llvm::raw_ostream &os, bool json,
                                        const std::string &emcc,
                                        const std::string &emxx,
                                        const std::string &version,
                                        const std::string &reason,
                                        bool sdl3, bool webgpu) {
  const bool available = !emcc.empty() && reason.empty() && sdl3 && webgpu;
  const std::vector<TargetCapability> caps = {
      {"c_plus_lowering", "supported",
       "same LLVM-free frontend as native (rewriter, RAII, STL, bounds)"},
      {"ast_safety_analysis", "supported",
       "runs on the lowered C before Emscripten code generation"},
      {"ownership_analysis", "supported",
       "same per-TU analysis and cross-TU summaries as native"},
      {"strict_mode", "supported",
       "fail-closed; never falls back to DEFAULT or LEGACY"},
      {"bounds_checks", "supported", "static + dynamic instrumentation"},
      {"null_checks", "supported", "non-null analysis and runtime checks"},
      {"raii_move_defer", "supported", "lowered before target selection"},
      {"checked_arithmetic", "supported", "C+ runtime compiled for emscripten"},
      {"sdl3_port", sdl3 ? "supported" : "unavailable",
       "Emscripten SDL3 port (-sUSE_SDL=3): windows, renderer, input, audio"},
      {"webgpu_port", webgpu ? "supported" : "unavailable",
       "emdawnwebgpu port (--use-port=emdawnwebgpu): webgpu.h C API in "
       "stdlib/webgpu.hp"},
      {"webgl", "supported",
       "SDL3's browser renderer draws through WebGL2 on the page canvas"},
      {"dom_apis", "supported",
       "Emscripten provides the browser event loop, canvas and fetch APIs"},
      {"threads", "unsupported",
       "single-threaded browser profile; no SharedArrayBuffer/COOP-COEP "
       "requirement"},
      {"runtime_sanitizers", "unsupported",
       "the Emscripten sysroot ships no sanitizer runtime"},
      {"simd", "unsupported", "no SIMD capability is advertised or tested"},
      {"wasm64", "unsupported", "target triple is not selectable"},
      {"component_model", "unsupported", "no component-model support"},
      {"filesystem", "partial",
       "Emscripten MEMFS in memory; persistence needs IDBFS or host preopens"},
      {"network", "partial",
       "browser fetch/WebSocket APIs via Emscripten; raw sockets are absent"},
  };
  if (json) {
    os << "{\"schema\":\"cplus.target-capabilities/1\""
       << ",\"target\":\"wasm32-emscripten\""
       << ",\"triple\":\"wasm32-unknown-emscripten\""
       << ",\"status\":\"" << (available ? "supported" : "unavailable") << "\""
       << ",\"backend\":\"" << emcc << "\""
       << ",\"linker\":\"" << emxx << "\""
       << ",\"version\":\"" << version << "\"";
    if (!reason.empty())
      os << ",\"reason\":\"" << reason << "\"";
    os << ",\"ports\":{\"sdl3\":\"" << (sdl3 ? "available" : "unavailable")
       << "\",\"emdawnwebgpu\":\""
       << (webgpu ? "available" : "unavailable") << "\"}"
       << ",\"capabilities\":{";
    for (size_t i = 0; i < caps.size(); ++i) {
      if (i)
        os << ",";
      os << "\"" << caps[i].name << "\":\"" << caps[i].status << "\"";
    }
    os << "}}\n";
    return;
  }
  os << "target: wasm32-emscripten\n";
  os << "triple: wasm32-unknown-emscripten\n";
  os << "status: " << (available ? "supported" : "unavailable") << "\n";
  os << "backend: " << (emcc.empty() ? "(not found)" : emcc) << "\n";
  os << "linker: " << (emxx.empty() ? "(not found)" : emxx) << "\n";
  os << "version: "
     << (version.empty() ? "(not determined)" : version) << "\n";
  if (!reason.empty())
    os << "reason: " << reason << "\n";
  for (const auto &cap : caps)
    os << cap.name << ": " << cap.status << " - " << cap.note << "\n";
}

void printTargets(llvm::raw_ostream &os, bool json) {
  std::string host = llvm::sys::getDefaultTargetTriple();
  if (json) {
    os << "{\"schema\":\"cplus.targets/1\",\"targets\":["
       << "{\"name\":\"native\",\"triple\":\"" << host << "\"},"
       << "{\"name\":\"wasm32-wasi\",\"triple\":\"wasm32-wasi\"},"
       << "{\"name\":\"wasm32-emscripten\","
       << "\"triple\":\"wasm32-unknown-emscripten\"}]}\n";
    return;
  }
  os << "native      " << host << "  host C and C+ executable (default)\n";
  os << "wasm32-wasi wasm32-wasi    WASI preview1 WebAssembly module\n";
  os << "wasm32-emscripten wasm32-unknown-emscripten  browser WebAssembly "
        "module (Emscripten: SDL3 + WebGPU)\n";
}

bool printTargetCapabilities(const std::string &target, llvm::raw_ostream &os,
                             bool json) {
  std::string clang = findClangBinary();
  if (target == "native") {
    std::string host = llvm::sys::getDefaultTargetTriple();
    if (json) {
      os << "{\"schema\":\"cplus.target-capabilities/1\""
         << ",\"target\":\"native\",\"triple\":\"" << host
         << "\",\"status\":\"supported\",\"backend\":\"" << clang
         << "\",\"capabilities\":{"
         << "\"c_plus_lowering\":\"supported\","
         << "\"ast_safety_analysis\":\"supported\","
         << "\"ownership_analysis\":\"supported\","
         << "\"strict_mode\":\"supported\","
         << "\"runtime_sanitizers\":\"supported\","
         << "\"threads\":\"supported\","
         << "\"wasm32_wasi\":\"not-applicable\"}}\n";
      return true;
    }
    os << "target: native\n";
    os << "triple: " << host << "\n";
    os << "status: supported\n";
    os << "backend: " << clang << "\n";
    os << "c_plus_lowering: supported\n";
    os << "ast_safety_analysis: supported\n";
    os << "ownership_analysis: supported\n";
    os << "strict_mode: supported\n";
    os << "runtime_sanitizers: supported (host backend, compile-and-run probed)\n";
    os << "threads: supported\n";
    return true;
  }
  if (target == "wasm32-emscripten" || target == "wasm32-unknown-emscripten") {
    std::string emcc = findEmscriptenCompiler();
    std::string emxx =
        emcc.empty() ? std::string() : emscriptenLinkerFor(emcc);
    std::string version;
    std::string reason;
    bool sdl3 = false;
    bool webgpu = false;
    if (emcc.empty()) {
      reason = "emcc not found; install Emscripten >= " +
               std::to_string(kEmscriptenMinMajor) + "." +
               std::to_string(kEmscriptenMinMinor) + "." +
               std::to_string(kEmscriptenMinPatch) +
               ", put emcc/em++ on PATH, or set CPLUS_EMSCRIPTEN";
    } else if (!fileExists(emcc)) {
      reason = "CPLUS_EMSCRIPTEN='" + emcc + "' does not exist";
    } else if (!emscriptenVersionCompatible(emcc, &version, &reason)) {
      // reason is already populated
    } else if (emxx.empty()) {
      reason = "em++ not found next to '" + emcc + "'";
    } else {
      const std::string &ports = emscriptenPortList(emcc);
      sdl3 = emscriptenHasPort(ports, "sdl3");
      webgpu = emscriptenHasPort(ports, "emdawnwebgpu");
      if (!sdl3)
        reason = "the Emscripten SDL3 port is not available in this toolchain";
      else if (!webgpu)
        reason = "the emdawnwebgpu port is not available in this toolchain "
                 "(requires Emscripten >= 4.0.10)";
    }
    printEmscriptenCapabilities(os, json, emcc, emxx, version, reason, sdl3,
                                webgpu);
    return true;
  }
  if (target != "wasm32-wasi")
    return false;
  clang = findWasmClangBinary();
  std::string assetDir = findWasmAssetDir();
  std::string sysrootErr;
  std::string sysroot = wasmSysrootDir(assetDir, &sysrootErr);
  if (!sysroot.empty() && !clangSupportsWasm(clang)) {
    sysrootErr = "backend '" + clang +
                 "' does not accept --target=wasm32-wasi with "
                 "-mllvm -wasm-enable-sjlj";
    sysroot.clear();
  }
  if (!sysroot.empty() && !wasmBackendVersionCompatible(clang, &sysrootErr))
    sysroot.clear();
  if (!sysroot.empty() && findWasmLinker(clang).empty()) {
    sysrootErr = "wasm-ld linker not found (install LLVM lld)";
    sysroot.clear();
  }
  printWasmCapabilities(os, json, clang, assetDir, sysroot, sysrootErr);
  return true;
}

void printSanitizerInfo(llvm::raw_ostream &os) {
  os << "supported sanitizers: none";
  for (const auto &entry : kSanitizerEntries)
    os << ", " << entry.name;
  os << "\n";
  os << "disable with: --sanitize=none or --no-sanitize\n";
  os << "Safe-mode default: undefined (Legacy-C default: none)\n";
  // Resolving the backend only performs filesystem/PATH lookups. It never
  // probes a sanitizer or starts a compilation. CPLUS_CLANG and the macOS
  // /usr/bin/clang preference are applied by findClangBinary().
  os << "backend: " << findClangBinary() << "\n";
}

/// Probe source and expected diagnostic for a sanitizer bit.
struct SanProbe {
  const char *source;
  const char *needle;
};

static SanProbe probeFor(Sanitizer bit) {
  switch (bit) {
  case Sanitizer::Address:
    return {"#include <stdlib.h>\nint main(void){int*p=malloc(4);if(!p)return 1;"
            "volatile int i=4;p[i]=1;free(p);return 0;}\n",
            "ERROR: AddressSanitizer:"};
  case Sanitizer::Undefined:
    return {"int main(void){int x=2147483647;volatile int y=1;"
            "return (x+y)==0?0:1;}\n", "runtime error:"};
  case Sanitizer::Memory:
    return {"int main(void){int x; return x;}\n", "use-of-uninitialized-value"};
  case Sanitizer::Thread:
    return {"#include <pthread.h>\nstatic int x;static void*t(void*a){(void)a;"
            "x++;return 0;}\nint main(void){pthread_t a,b;"
            "pthread_create(&a,0,t,0);pthread_create(&b,0,t,0);"
            "pthread_join(a,0);pthread_join(b,0);return 0;}\n",
            "WARNING: ThreadSanitizer:"};
  case Sanitizer::Leak:
    return {"#include <stdlib.h>\nint main(void){void*p=malloc(32);(void)p;"
            "return 0;}\n", "ERROR: LeakSanitizer:"};
  case Sanitizer::Cfi:
    return {"typedef void(*F)(void);static int w(int x){return x;}"
            "int main(void){F f=(F)&w;f();return 0;}\n",
            "control flow integrity check"};
  case Sanitizer::Integer:
    return {"#include <stdint.h>\nint main(void){uint32_t x=4294967295u;"
            "volatile uint32_t o=1;return (int)(x+o);}\n",
            "unsigned integer overflow"};
  default:
    return {"", ""};
  }
}

/// Probe the selected backend for a sanitizer. Compile support AND a real
/// runtime diagnostic must both work; a successful compile alone is not
/// evidence of support. Results are cached per process.
static bool sanitizerSupported(Sanitizer bit, const std::string &clang,
                               const std::vector<std::string> &extra) {
  static std::map<std::string, bool> cache;
  std::string key = clang + "|" + std::to_string(static_cast<unsigned>(bit));
  for (const auto &a : extra)
    key += "|" + a;
  auto it = cache.find(key);
  if (it != cache.end())
    return it->second;
  SanProbe probe = probeFor(bit);
  if (!probe.source || !*probe.source)
    return cache[key] = false;
  // Every probe file is created under an unpredictable, O_EXCL name and
  // owned by an RAII guard. Deriving log names from `exe`
  // (exe + ".log") made them guessable after a /tmp listing and handed
  // ExecuteAndWait a path an attacker could replace with a symlink between
  // create and reopen. Issue #245. Writing the source through probeFd before
  // any other create also closes that descriptor on every path, so a later
  // failure cannot leak it. Issue #245 / #108.
  llvm::SmallString<256> srcPath, exePath, compileLogPath, runLogPath;
  int probeFd = -1;
  if (llvm::sys::fs::createTemporaryFile("cplus_san", ".c", probeFd, srcPath))
    return cache[key] = false;
  TempFile srcGuard;
  srcGuard.path = srcPath.str().str();
  std::string writeErr;
  if (!writeFd(probeFd, probe.source, &writeErr))
    return cache[key] = false;
  if (llvm::sys::fs::createTemporaryFile("cplus_san", ".out", exePath))
    return cache[key] = false;
  TempFile exeGuard;
  exeGuard.path = exePath.str().str();
  if (llvm::sys::fs::createTemporaryFile("cplus_san", ".compile.log",
                                         compileLogPath))
    return cache[key] = false;
  TempFile compileLogGuard;
  compileLogGuard.path = compileLogPath.str().str();
  if (llvm::sys::fs::createTemporaryFile("cplus_san", ".log", runLogPath))
    return cache[key] = false;
  TempFile runLogGuard;
  runLogGuard.path = runLogPath.str().str();
  // POSIX permissions only: the MSVC CRT has no S_IRUSR/S_IWUSR, and llvm::sys
  // already creates these temp files with owner-only access on Windows.
#ifndef _WIN32
  (void)::chmod(exePath.c_str(), S_IRUSR | S_IWUSR);
#endif
  // Every argument is passed as an individual argv element.  Quoting a
  // path/flag with `'...'` into a shell string let a single quote in a
  // user-supplied -D/-I (or in a path) escape and run arbitrary commands.
  // ExecuteAndWait never invokes /bin/sh.  Issue #74.
  const std::string src = std::string(srcPath.str());
  const std::string exe = std::string(exePath.str());
  const std::string compileLog = compileLogPath.str().str();
  const std::string runLog = runLogPath.str().str();

  std::vector<std::string> flags;
  addSanitizerFlags(flags, bit);
  std::vector<std::string> compileArgs;
  compileArgs.push_back(clang); // argv[0]
  compileArgs.push_back("-std=gnu17");
  compileArgs.push_back("-g");
  for (const auto &a : extra)
    compileArgs.push_back(a);
  for (const auto &f : flags)
    if (f.rfind("-fsanitize=", 0) == 0 || f == "-fno-sanitize-trap=cfi" ||
        f == "-flto" || f == "-fvisibility=hidden")
      compileArgs.push_back(f);
  compileArgs.push_back("-o");
  compileArgs.push_back(exe);
  compileArgs.push_back(src);

  std::vector<llvm::StringRef> compileArgv;
  for (const auto &a : compileArgs)
    compileArgv.push_back(a);
  // stdin inherited, stdout discarded, stderr captured.  Two redirects to
  // the same file would use independent file offsets, so only stderr is
  // captured here (that is where the sanitizer diagnostic is emitted).
  std::optional<llvm::StringRef> compileRedirects[3] = {
      std::nullopt, llvm::StringRef(), llvm::StringRef(compileLog)};
  int rc = llvm::sys::ExecuteAndWait(
      clang, compileArgv, std::nullopt,
      llvm::ArrayRef<std::optional<llvm::StringRef>>(compileRedirects), 0, 0);
  if (rc != 0)
    return cache[key] = false; // guards remove all probe files

  std::vector<std::string> envStrings;
  for (const std::string &entryText : processEnvironment()) {
    llvm::StringRef entry(entryText);
    if (entry.starts_with("ASAN_OPTIONS=") || entry.starts_with("UBSAN_OPTIONS="))
      continue;
    envStrings.push_back(entryText);
  }
  envStrings.emplace_back("ASAN_OPTIONS=detect_leaks=0");
  envStrings.emplace_back("UBSAN_OPTIONS=halt_on_error=1");
  std::vector<llvm::StringRef> env;
  for (const auto &e : envStrings)
    env.push_back(e);

  std::vector<llvm::StringRef> runArgv;
  runArgv.push_back(exe);
  std::optional<llvm::StringRef> runRedirects[3] = {
      std::nullopt, llvm::StringRef(), llvm::StringRef(runLog)};
  (void)llvm::sys::ExecuteAndWait(
      exe, runArgv, llvm::ArrayRef<llvm::StringRef>(env),
      llvm::ArrayRef<std::optional<llvm::StringRef>>(runRedirects), 0, 0);
  std::ifstream log(runLog);
  std::stringstream buf;
  buf << log.rdbuf();
  std::string output = buf.str();
  return cache[key] = (output.find(probe.needle) != std::string::npos &&
                       output.find("CHECK failed") == std::string::npos);
}

/// Issue #34: warnings are errors by default in Safe mode. --legacy-c keeps
/// plain-C behaviour unless -Werror was requested explicitly. -w is accepted
/// for gcc compatibility but never promotes itself over C+ safety gates.
static bool warningsAreErrors(const DriverOptions &opts) {
  if (opts.mode == Mode::LegacyC)
    return opts.warningsAsErrorsExplicit && opts.warningsAsErrors;
  return opts.warningsAsErrors;
}

/// Linker-only flags must not appear on a `-c` compile step. With the
/// default warnings-as-errors policy, Clang's otherwise harmless
/// "'-lfoo': 'linker' input unused" warning becomes a hard error and breaks
/// every static/shared-library link through the driver.
static std::vector<std::string>
withoutLinkerFlags(const std::vector<std::string> &args) {
  std::vector<std::string> out;
  for (size_t i = 0; i < args.size(); ++i) {
    llvm::StringRef a = args[i];
    if (a == "-L" || a == "-l" || a == "-framework" ||
        a == "-weak_framework" || a == "-x" || a == "--language") {
      if (i + 1 < args.size())
        ++i;
      continue;
    }
    // -isystem DIR, -include FILE and -imacros FILE are compile-affecting
    // preprocessor options, not linker flags; keep them on the compile step.
    if (a == "-isystem" || a == "-include" || a == "-imacros") {
      out.push_back(a.str());
      if (i + 1 < args.size())
        out.push_back(args[++i]);
      continue;
    }
    // -xc / -xc++ / -xobjective-c (joined) and --language=c
    if (a.starts_with("--language=")) continue;
    if (a.size() > 2 && a[0] == '-' && a[1] == 'x' &&
        std::isalpha(static_cast<unsigned char>(a[2])))
      continue;
    // Linker inputs passed as plain file paths (static archives, shared
    // objects and object files) must not reach a -c compile step. Otherwise
    // a c+ invocation hands a multi-megabyte archive to Clang as C
    // source, which parses it for minutes.
    // -fuse-ld=* and -static-lib* are equally link-only: Clang rejects them
    // with -Wunused-command-line-argument on a -c invocation. -pthread and
    // -static are deliberately kept: the former defines _REENTRANT while
    // parsing, and the latter is silently accepted by -c.
    if (a.starts_with("-L") || a.starts_with("-l") ||
        a.starts_with("-Wl,") || a == "-shared" ||
        a.starts_with("-fuse-ld") || a.starts_with("-static-lib") ||
        a.starts_with("-framework") || a.starts_with("-weak_framework") ||
        isLinkInputPath(a))
      continue;
    out.push_back(args[i]);
  }
  return out;
}

static std::vector<std::string> backendArgs(const DriverOptions &opts) {
  std::vector<std::string> args;
  // Issue #940: the legacy C compatibility mode must accept the same standard
  // C99/C11 constructs as clang's default and Safe mode. Explicit user -std=
  // flags are appended after the backend arguments and still win.
  args.push_back("-std=gnu17");
  args.push_back("-fbracket-depth=" + std::to_string(kMaxNestingDepth));
  args.push_back("-fno-common");
  args.push_back("-Wno-unused-parameter");
  args.push_back("-DCPLUS=1");
  if (opts.opt == OptMode::Release)
    args.push_back("-O2");
  else {
    args.push_back("-O0");
    args.push_back("-g");
  }
  if (opts.mode == Mode::Safe) {
#if !defined(_WIN32)
    // The MSVC/clang-cl target has no -pthread flag and rejects it as an
    // unused argument under the warnings-as-errors policy. wasm32-wasi is
    // single-threaded: no threads profile is advertised. The browser target
    // is single-threaded too: -pthread would demand SharedArrayBuffer and
    // cross-origin isolation from the page.
    if (opts.target != TargetKind::Wasm32Wasi &&
        opts.target != TargetKind::Wasm32Emscripten)
      args.push_back("-pthread");
#endif
    // Issue #34: these gates are unconditional in Safe mode. `-w` is consumed
    // by the driver for gcc compatibility but is deliberately NOT forwarded:
    // it would inhibit even -Werror=... diagnostics and defeat the C+ warning
    // policy. Its backend scope is documented as --legacy-c only.
    args.push_back("-Werror=array-bounds");
    args.push_back("-Werror=return-stack-address");
    args.push_back("-Werror=uninitialized");
    args.push_back("-Wwrite-strings");
    args.push_back("-Werror=sizeof-array-argument");
    args.push_back("-Werror=sizeof-pointer-div");
    args.push_back("-Werror=format-security");
    args.push_back("-Werror=unsequenced");
    args.push_back("-Werror=shift-count-overflow");
    args.push_back("-Werror=shift-negative-value");
    args.push_back("-Werror=varargs");
    // Rust-like enum exhaustiveness: a switch on an enum must handle every
    // enumerator. Compile-time only; no ABI or emitted-code change.
    args.push_back("-Werror=switch");
    args.push_back("-DCPLUS_SAFE=1");
    // Opt-in runtime safety -> catchable exception behavior. Placed in the
    // shared base so it reaches every compiled TU, the instrumented runtime
    // recompilation, and the link step; Legacy C is deliberately unaffected.
    if (opts.autoRuntime)
      args.push_back("-DCPLUS_AUTO_RUNTIME=1");
  } else {
    args.push_back("-DCPLUS_LEGACY_C=1");
    // -w keeps its documented gcc meaning only in the explicit compatibility
    // mode. It cannot reach a Safe-mode invocation (branch above).
    if (opts.disableWarnings && !warningsAreErrors(opts))
      args.push_back("-w");
  }
  // Runtime sanitizers. Flags are part of `base`, which is used for both
  // per-file compilation and the final link, so the sanitizer runtime is
  // linked into the executable as well. A `check` run only type-checks, so it
  // does not need (and must not appear to probe) any sanitizer flags.
  if (!isCheckCommand(opts))
    addSanitizerFlags(args, effectiveSanitizer(opts));
  if (warningsAreErrors(opts))
    args.push_back("-Werror");
  if (opts.verbose)
    args.push_back("-v");
  for (const auto &inc : cplusIncludeArgs())
    args.push_back(inc);
  if (opts.logging) {
    args.push_back("-DCPLUS_LOG_RUNTIME=1");
    args.push_back("-DCPLUS_LOG_LEVEL=" +
                   std::to_string(logLevelFromString(opts.logLevel)));
  }
  return args;
}

/// Default dependency file for `-c -o <path>`: the object path with `.d`.
static std::string defaultDepPath(const std::string &objectPath) {
  size_t slash = objectPath.find_last_of("/\\");
  size_t dot = objectPath.find_last_of('.');
  if (dot != std::string::npos &&
      (slash == std::string::npos || dot > slash))
    return objectPath.substr(0, dot) + ".d";
  return objectPath + ".d";
}

/// The backend's `-MMD` record names the lowered temporary C file and the
/// lowered temporary copies of C+ `.hp` headers. Rewrite those paths to the
/// original sources so the generated rule depends on the files the user
/// edits, not on temp files that no longer exist.
static bool rewriteDepFile(
    const std::string &depPath, const std::string &tempC,
    const std::string &input,
    const std::map<std::string, std::string> &processedHeaders,
    std::string *err) {
  std::ifstream in(depPath, std::ios::binary);
  if (!in) {
    *err = "cannot read generated dependency file";
    return false;
  }
  std::ostringstream buf;
  buf << in.rdbuf();
  std::string text = buf.str();
  in.close();
  auto replaceAll = [&text](const std::string &needle,
                            const std::string &replacement) {
    if (needle.empty())
      return false;
    bool any = false;
    size_t pos = 0;
    while ((pos = text.find(needle, pos)) != std::string::npos) {
      text.replace(pos, needle.size(), replacement);
      pos += replacement.size();
      any = true;
    }
    return any;
  };
  // Header temp copies first: their paths are distinct random names.
  for (const auto &kv : processedHeaders) {
    if (kv.first.empty() || kv.second.empty())
      continue;
    replaceAll(kv.second, kv.first);
    llvm::SmallString<256> absHeader;
    if (llvm::sys::fs::current_path(absHeader))
      absHeader.clear();
    llvm::sys::path::append(absHeader,
                            llvm::sys::path::filename(kv.second));
    replaceAll(std::string(absHeader.str()), kv.first);
  }
  std::string tempBase = llvm::sys::path::filename(tempC).str();
  llvm::SmallString<256> absTemp;
  if (llvm::sys::fs::current_path(absTemp))
    absTemp.clear();
  llvm::sys::path::append(absTemp, tempBase);
  bool replaced = false;
  for (const std::string &needle :
       {tempC, tempBase, std::string(absTemp.str())})
    if (replaceAll(needle, input))
      replaced = true;
  if (!replaced) {
    *err = "dependency record does not name the lowered source";
    return false;
  }
  std::ofstream out(depPath, std::ios::binary | std::ios::trunc);
  out << text;
  if (!out) {
    *err = "cannot write dependency file";
    return false;
  }
  return true;
}

int runDriver(const DriverOptions &opts, llvm::raw_ostream &os,
              llvm::raw_ostream &errs) {
  g_logEnabled = opts.logging;
  g_logLevel = logLevelFromString(opts.logLevel);
  DRIVER_LOG(CLOG_INFO, "c+ driver start: command=%s files=%zu",
             opts.command.c_str(), opts.inputs.size());
  std::vector<std::string> inputs = opts.inputs;
  if (inputs.empty() && !opts.input.empty())
    inputs.push_back(opts.input);
  JsonDiagRecord json;
  json.enabled = opts.diagnosticsFormat == "json";
  json.command = opts.command;
  json.inputs = inputs;
  // With --diagnostics-format=json, stdout carries exactly one JSON object, so
  // every human line the driver would print there moves to stderr instead. The
  // transcript a person sees is unchanged; only the stream differs.
  llvm::raw_ostream &human = json.enabled ? errs : os;
  // Issue #1048: the record is part of the contract for every rejection, so a
  // path that refuses the invocation records its diagnostic and finishes the
  // record instead of returning bare.
  auto reject = [&](const std::string &message) {
    Diag d;
    d.level = DiagLevel::Error;
    d.message = message;
    json.diagnostics.push_back(std::move(d));
    return json.finish(1, os);
  };
  if (inputs.empty()) {
    // Issue #881: a link step may consist solely of object files/archives
    // passed through extraArgs. Compile-only modes still need source input.
    bool hasLinkInput = false;
    for (const auto &a : opts.extraArgs) {
      llvm::StringRef s(a);
      if (s.ends_with(".a") || s.ends_with(".so") || s.ends_with(".dylib") ||
          s.ends_with(".lib") || s.ends_with(".o") || s.ends_with(".obj") ||
          s.ends_with(".tbd")) {
        hasLinkInput = true;
        break;
      }
    }
    if (!hasLinkInput || opts.compileOnly || opts.assemblyOnly ||
        opts.preprocessOnly || opts.command == "check") {
      errs << "error: no input files\n";
      return reject("no input files");
    }
  }
  // A failed build must not leave a previous output at the target path
  // (issue #833). Disarmed on every successful build result below.
  FailureOutputGuard failureOutputs(plannedOutputPaths(opts, inputs));

  // STRICT is a soundness contract: it must fail closed on any pass-through
  // flag that can make the analysed program differ from the compiled one,
  // downgrade a safety gate, or hide a runtime check. Set the global BEFORE
  // resolving the backend: findClangBinary() must not pick CPLUS_CLANG on a
  // STRICT run (issue #202). DEFAULT keeps the documented env overrides, and
  // --legacy-c --strict only gets its documented no-effect disclosure so
  // plain-C ABI/source stays untouched.
  const bool strictSafe = opts.strict && opts.mode == Mode::Safe;
  g_strictSafePaths = strictSafe;

  std::string clang = findClangBinary();
  if (opts.target == TargetKind::Wasm32Wasi)
    clang = findWasmClangBinary();
  // Linker driver for targets that cannot link with the compile backend: the
  // wasm32-emscripten link runs through em++ (the emdawnwebgpu port needs a
  // C++ link) even though every translation unit is compiled as C by emcc.
  std::string targetLinker;
  // Validate the sanitizer selection before doing any work. Conflicts are
  // configuration errors, so they are diagnosed for every command, including
  // `check`. Never silently ignore an option or let an unsupported combination
  // fail later at link.
  Sanitizer san = effectiveSanitizer(opts);
  const std::string conflict = sanitizerConflict(san);
  if (!conflict.empty()) {
    errs << "error: unsupported sanitizer combination: " << conflict << "\n";
    return reject("unsupported sanitizer combination: " + conflict);
  }
  // wasm32-wasi: validate the target contract before any lowering or compile.
  std::string wasmSysroot;
  std::string wasmAssetDir;
  if (opts.target == TargetKind::Wasm32Wasi) {
    if (opts.sanitizerExplicit && san != Sanitizer::None) {
      errs << "error: runtime sanitizers are not supported for target "
              "wasm32-wasi: the pinned WASI sysroot ships no sanitizer "
              "runtime; remove --sanitize/--no-sanitize or use the native "
              "target\n";
      return reject("runtime sanitizers are not supported for target "
                    "wasm32-wasi: the pinned WASI sysroot ships no sanitizer "
                    "runtime; remove --sanitize/--no-sanitize or use the "
                    "native target");
    }
    if (opts.command == "run") {
      errs << "error: the `run` command is not supported for target "
              "wasm32-wasi; build the module with `c+ --target=wasm32-wasi` "
              "and run it under a WASI preview1 runtime (see "
              "tests/wasm/run.sh)\n";
      return reject("the `run` command is not supported for target "
                    "wasm32-wasi; build the module with "
                    "`c+ --target=wasm32-wasi` and run it under a WASI "
                    "preview1 runtime (see tests/wasm/run.sh)");
    }
    if (opts.autoRuntime) {
      errs << "error: --auto-runtime is not supported for target wasm32-wasi: "
              "the pinned WASM C+ runtime does not provide the "
              "auto-runtime trap handler; runtime safety violations trap the "
              "module instead\n";
      return reject("--auto-runtime is not supported for target wasm32-wasi: "
                    "the pinned WASM C+ runtime does not provide the "
                    "auto-runtime trap handler; runtime safety violations "
                    "trap the module instead");
    }
    wasmAssetDir = findWasmAssetDir();
    std::string sysrootErr;
    wasmSysroot = wasmSysrootDir(wasmAssetDir, &sysrootErr);
    if (wasmSysroot.empty()) {
      errs << "error: target wasm32-wasi toolchain unavailable: " << sysrootErr
           << "\n";
      return reject("target wasm32-wasi toolchain unavailable: " + sysrootErr);
    }
    if (!clangSupportsWasm(clang)) {
      errs << "error: target wasm32-wasi requires a backend that accepts "
              "--target=wasm32-wasi with -mllvm -wasm-enable-sjlj; '"
           << clang << "' does not\n";
      return reject("target wasm32-wasi requires a backend that accepts "
                    "--target=wasm32-wasi with -mllvm -wasm-enable-sjlj; '" +
                    clang + "' does not");
    }
    std::string versionErr;
    if (!wasmBackendVersionCompatible(clang, &versionErr)) {
      errs << "error: " << versionErr << "\n";
      return reject(versionErr);
    }
    if (findWasmLinker(clang).empty()) {
      errs << "error: target wasm32-wasi requires the wasm-ld linker; install "
              "LLVM's lld package or put wasm-ld on PATH\n";
      return reject("target wasm32-wasi requires the wasm-ld linker; install "
                    "LLVM's lld package or put wasm-ld on PATH");
    }
  }
  // wasm32-emscripten: validate the browser target contract, resolve emcc and
  // em++ and check the SDL3 + emdawnwebgpu ports before any lowering.
  if (opts.target == TargetKind::Wasm32Emscripten) {
    if (opts.sanitizerExplicit && san != Sanitizer::None) {
      errs << "error: runtime sanitizers are not supported for target "
              "wasm32-emscripten: the Emscripten sysroot ships no sanitizer "
              "runtime; remove --sanitize/--no-sanitize or use the native "
              "target\n";
      return reject("runtime sanitizers are not supported for target "
                    "wasm32-emscripten: the Emscripten sysroot ships no "
                    "sanitizer runtime; remove --sanitize/--no-sanitize or "
                    "use the native target");
    }
    if (opts.command == "run") {
      errs << "error: the `run` command is not supported for target "
              "wasm32-emscripten; build with "
              "`c+ --target=wasm32-emscripten` and open the generated HTML "
              "(or run the emitted .js under node)\n";
      return reject("the `run` command is not supported for target "
                    "wasm32-emscripten; build with "
                    "`c+ --target=wasm32-emscripten` and open the "
                    "generated HTML (or run the emitted .js under node)");
    }
    if (opts.autoRuntime) {
      errs << "error: --auto-runtime is not supported for target "
              "wasm32-emscripten: the browser C+ runtime does not provide the "
              "auto-runtime trap handler; runtime safety violations trap the "
              "module instead\n";
      return reject("--auto-runtime is not supported for target "
                    "wasm32-emscripten: the browser C+ runtime does not "
                    "provide the auto-runtime trap handler; runtime safety "
                    "violations trap the module instead");
    }
    std::string emcc = findEmscriptenCompiler();
    if (emcc.empty()) {
      errs << "error: target wasm32-emscripten toolchain unavailable: emcc "
              "was not found; install Emscripten >= "
           << kEmscriptenMinMajor << "." << kEmscriptenMinMinor << "."
           << kEmscriptenMinPatch
           << ", put emcc/em++ on PATH, or set CPLUS_EMSCRIPTEN to the "
              "emscripten directory\n";
      return reject("target wasm32-emscripten toolchain unavailable: emcc "
                    "was not found; install Emscripten >= " +
                    std::to_string(kEmscriptenMinMajor) + "." +
                    std::to_string(kEmscriptenMinMinor) + "." +
                    std::to_string(kEmscriptenMinPatch) +
                    ", put emcc/em++ on PATH, or set CPLUS_EMSCRIPTEN to the "
                    "emscripten directory");
    }
    if (!fileExists(emcc)) {
      errs << "error: target wasm32-emscripten toolchain unavailable: '" << emcc
           << "' does not exist (set CPLUS_EMSCRIPTEN to the emscripten "
              "directory or an emcc executable)\n";
      return reject("target wasm32-emscripten toolchain unavailable: '" + emcc +
                    "' does not exist (set CPLUS_EMSCRIPTEN to the emscripten "
                    "directory or an emcc executable)");
    }
    std::string versionErr;
    if (!emscriptenVersionCompatible(emcc, nullptr, &versionErr)) {
      errs << "error: " << versionErr << "\n";
      return reject(versionErr);
    }
    std::string emxx = emscriptenLinkerFor(emcc);
    if (emxx.empty()) {
      errs << "error: target wasm32-emscripten toolchain unavailable: em++ "
              "was not found next to '"
           << emcc << "'\n";
      return reject("target wasm32-emscripten toolchain unavailable: em++ "
                    "was not found next to '" + emcc + "'");
    }
    const std::string &ports = emscriptenPortList(emcc);
    if (!emscriptenHasPort(ports, "sdl3")) {
      errs << "error: target wasm32-emscripten requires the Emscripten SDL3 "
              "port, which this toolchain ('"
           << emcc << "') does not list in --show-ports\n";
      return reject("target wasm32-emscripten requires the Emscripten SDL3 "
                    "port, which this toolchain ('" + emcc +
                    "') does not list in --show-ports");
    }
    if (!emscriptenHasPort(ports, "emdawnwebgpu")) {
      errs << "error: target wasm32-emscripten requires the emdawnwebgpu port "
              "for <webgpu/webgpu.h>, which this toolchain ('"
           << emcc << "') does not list in --show-ports\n";
      return reject("target wasm32-emscripten requires the emdawnwebgpu port "
                    "for <webgpu/webgpu.h>, which this toolchain ('" + emcc +
                    "') does not list in --show-ports");
    }
    clang = emcc;
    targetLinker = emxx;
  }
  // Native arithmetic guards are suppressed when checkAstSafety's gate sees
  // the driver-selected Undefined sanitizer. A pass-through -fno-sanitize=
  // flag could silently disable that backend check, so reject the pair.
  if (wants(san, Sanitizer::Undefined) &&
      extraArgsDisableSignedOverflow(opts.extraArgs)) {
    errs << "error: pass-through flags disable the signed-integer-overflow "
            "sanitizer that C+ relies on to suppress native guards; remove "
            "'-fno-sanitize=undefined' or use --sanitize=none\n";
    return reject("pass-through flags disable the signed-integer-overflow "
                  "sanitizer that C+ relies on to suppress native guards; "
                  "remove '-fno-sanitize=undefined' or use --sanitize=none");
  }
  // STRICT never trusts an environment-supplied runtime library: a pass-through
  // runtime would strip every trap while `check` still reported a clean result.
  // runtimeLibArg(false) already ignores it; drop it here as well so no other
  // consumer can pick it up by accident.
  if (strictSafe) {
#ifdef _WIN32
    ::_putenv_s("CPLUS_RUNTIME_LIB", "");
#else
    ::unsetenv("CPLUS_RUNTIME_LIB");
#endif
    // An env-supplied contract CAN carry a legitimate, validated effect
    // summary (the honest header-declared FFI shape), so it must stay usable.
    // Harden it instead: a relative, symlinked or missing path is a
    // substitution attempt and fails closed before any analysis. Content
    // validation remains in checkAstSafety/OwnershipAnalysis.
    if (const char *env = std::getenv("CPLUS_CONTRACT_PATH")) {
      if (*env) {
        llvm::SmallString<256> canonical;
        std::error_code ec = llvm::sys::fs::real_path(env, canonical);
        if (ec || canonical.empty() ||
            !llvm::sys::path::is_absolute(canonical) ||
            !fileExists(std::string(canonical.str())) ||
            std::string(env) != std::string(canonical.str())) {
          errs << "error: CPLUS_CONTRACT_PATH must name a canonical absolute "
                  "regular file in STRICT Safe mode\n";
          return reject("CPLUS_CONTRACT_PATH must name a canonical absolute "
                        "regular file in STRICT Safe mode");
        }
      }
    }
  }
  // Clang expands @response files itself, after the driver's flag gates. A
  // token such as `@rsp` can therefore hide `-include guard.h` (which redefines
  // a bounds-check helper to a no-op) from every other check. Reject the @
  // spelling explicitly with a clear diagnostic before the general allow-list.
  if (strictSafe) {
    const char *responseFileErr =
        "@response files are not allowed in STRICT Safe mode: clang expands "
        "them after the C+ safety gates; pass flags directly instead";
    auto rejectResponseFile = [&](llvm::StringRef a) {
      if (a.starts_with("@")) {
        errs << "error: " << responseFileErr << "\n";
        return true;
      }
      return false;
    };
    for (const auto &a : opts.extraArgs) {
      if (rejectResponseFile(a))
        return reject(responseFileErr);
    }
    // Clang expands any argv token beginning with '@', not just pass-through
    // flags. -o's value is forwarded verbatim to the backend, so `-o @rsp`
    // could otherwise smuggle -include/-Wl flags past every gate above.
    if (rejectResponseFile(opts.output))
      return reject(responseFileErr);
  }
  if (strictSafe && extraArgsChangeParse(opts.extraArgs)) {
    errs << "error: pass-through flags change how the C+ safety AST parses "
            "the program but are not forwarded to it (-include, -imacros, "
            "-isystem, -x/--language, -include-pch); STRICT would analyse a "
            "different program than it compiles\n";
    return reject("pass-through flags change how the C+ safety AST parses "
                  "the program but are not forwarded to it (-include, "
                  "-imacros, -isystem, -x/--language, -include-pch); STRICT "
                  "would analyse a different program than it compiles");
  }
  if (strictSafe && extraArgsChangeLinker(opts.extraArgs)) {
    errs << "error: pass-through flags change the linker used by the build "
            "(--ld-path=); STRICT cannot verify a program linked by a "
            "replaced linker\n";
    return reject("pass-through flags change the linker used by the build "
                  "(--ld-path=); STRICT cannot verify a program linked by a "
                  "replaced linker");
  }
  if (strictSafe && extraArgsWeakenSanitizerAbort(opts.extraArgs)) {
    errs << "error: pass-through flags weaken sanitizer abort behaviour "
            "(-fsanitize-recover / -fno-sanitize-trap) that C+ relies on; "
            "remove them or use --sanitize=none\n";
    return reject("pass-through flags weaken sanitizer abort behaviour "
                  "(-fsanitize-recover / -fno-sanitize-trap) that C+ relies "
                  "on; remove them or use --sanitize=none");
  }
  if (strictSafe && extraArgsDisablePointerSanitizers(opts.extraArgs)) {
    errs << "error: pass-through flags disable bounds/null/alignment "
            "sanitizers that witness the C+ runtime checks\n";
    return reject("pass-through flags disable bounds/null/alignment "
                  "sanitizers that witness the C+ runtime checks");
  }
  if (strictSafe && extraArgsWeakenSafetyWarnings(opts.extraArgs)) {
    errs << "error: pass-through flags downgrade a STRICT safety warning "
            "promoted to error (-Wno-error=<safety> / -Wno-<safety>)\n";
    return reject("pass-through flags downgrade a STRICT safety warning "
                  "promoted to error (-Wno-error=<safety> / -Wno-<safety>)");
  }
  if (strictSafe && redefinesReservedCPlusMacro(opts.extraArgs)) {
    errs << "error: pass-through -D/-U redefines a reserved C+ gate macro "
            "(CPLUS*) or a compiler/runtime instrumentation helper; STRICT "
            "cannot verify a program whose safety helpers are replaced\n";
    return reject("pass-through -D/-U redefines a reserved C+ gate macro "
                  "(CPLUS*) or a compiler/runtime instrumentation helper; "
                  "STRICT cannot verify a program whose safety helpers are "
                  "replaced");
  }
  // Catch-all: anything not on the conservative allow-list fails closed. This
  // is what stops unseen spellings (-Xclang injection, @response files,
  // -include variants, -- ordering tricks, stray bare inputs) rather than a
  // never-complete deny-list.
  if (strictSafe && !strictSafePassthroughAllowed(opts.extraArgs)) {
    errs << "error: pass-through flag outside the STRICT Safe allow-list "
            "(-I/-D/-std=/-isysroot/-O[0-3szg]/-W/-L/-l/-g/-pthread/...); "
            "flags such as -Xclang, @response, -include/-imacros/-isystem, "
            "-U, -x, -Ofast, -Wno-* and long-form clang options (--ld-path=, "
            "--language=, --target=) are rejected because they can change "
            "the analysed program, the linker, or downgrade a gate\n";
    return reject("pass-through flag outside the STRICT Safe allow-list "
                  "(-I/-D/-std=/-isysroot/-O[0-3szg]/-W/-L/-l/-g/-pthread/...); "
                  "flags such as -Xclang, @response, -include/-imacros/"
                  "-isystem, -U, -x, -Ofast, -Wno-* and long-form clang "
                  "options (--ld-path=, --language=, --target=) are rejected "
                  "because they can change the analysed program, the linker, "
                  "or downgrade a gate");
  }
  // Capability probing compiles and runs a defect program. `check` must stay
  // a pure static-analysis command, so explicitly selected sanitizers are
  // accepted there without launching any probe.
  if (opts.sanitizerExplicit && !isCheckCommand(opts)) {
    for (const auto &entry : kSanitizerEntries) {
      if (!wants(san, entry.bit))
        continue;
      if (!sanitizerSupported(entry.bit, clang, opts.extraArgs)) {
        errs << "error: sanitizer '" << entry.name
             << "' is not supported by the selected backend (" << clang
             << "); detected by a compile-and-run probe\n";
        return reject("sanitizer '" + std::string(entry.name) +
                      "' is not supported by the selected backend (" + clang +
                      "); detected by a compile-and-run probe");
      }
    }
  }
  std::string output = opts.output;
  if (output.empty() && !opts.preprocessOnly) {
    if (opts.assemblyOnly)
      output = defaultOutputName(inputs[0]) + ".s";
    else if (opts.compileOnly)
      output = defaultOutputName(inputs[0]) + ".o";
    else if (opts.target == TargetKind::Wasm32Wasi)
      output = "a.wasm";
    else if (opts.target == TargetKind::Wasm32Emscripten)
      output = "a.html";
    else
      output = "a.out";
  }
  if (!opts.output.empty() && inputs.size() > 1 &&
      (opts.compileOnly || opts.assemblyOnly || opts.preprocessOnly)) {
    errs << "error: cannot specify -o with -c, -S or -E with multiple files\n";
    return reject("cannot specify -o with -c, -S or -E with multiple files");
  }
  std::vector<std::string> base = backendArgs(opts);
  if (opts.target == TargetKind::Wasm32Wasi)
    for (const auto &f : wasmBackendFlags(wasmSysroot, wasmAssetDir))
      base.push_back(f);
  if (opts.target == TargetKind::Wasm32Emscripten)
    for (const auto &f : emscriptenBackendFlags())
      base.push_back(f);
  // `check` and `build` must feed the safety analyser the SAME gate tokens.
  // backendArgs() omits sanitizer flags for `check` (it only type-checks and
  // must not probe a sanitizer), but checkAstSafety uses their presence to
  // decide whether native arithmetic guards are needed. Derive a dedicated
  // analysis base that always carries them, so a program accepted by `check`
  // is analysed exactly as `build` will compile it. STRICT's pass-through
  // allow-list reinforces this: the only parse-affecting tokens that survive
  // (-I/-D/-std=) are appended to `astArgs` below for BOTH commands, while the
  // backend compile uses the same `base` + `extraArgs` pair, so the safety AST
  // and the compiled TU can never diverge on flags.
  std::vector<std::string> analysisBase = base;
  if (isCheckCommand(opts))
    addSanitizerFlags(analysisBase, effectiveSanitizer(opts));
  // Re-assert the gate flags AFTER pass-through flags. Clang uses the last
  // occurrence of -Werror=/-Wno-error= and -f(no-)sanitize-recover, so an
  // appended user token must not silently win over the driver's gate.
  auto appendSafetyTail = [&](std::vector<std::string> &v) {
    if (opts.mode == Mode::Safe)
      for (const auto &f : safetyWarningErrorFlags())
        v.push_back(f);
    if (san != Sanitizer::None)
      v.push_back("-fno-sanitize-recover=all");
  };
  std::vector<std::string> objects;
  // RAII cleanup for every temporary object (issue #245). Declared before
  // the runtime recompile so both the instrumented-runtime .o and each
  // per-input .o are removed on success and on every early return.
  std::vector<TempFile> guards;
  bool instrumentedRuntime = false;
  bool strictDisclosureEmitted = false;
  bool needsSafeLibs = false;
  for (const auto &a : opts.extraArgs) {
    if (textUsesSafeLibs(a)) {
      needsSafeLibs = true;
      break;
    }
  }
  // Recompiling the C+ runtime with sanitizer flags is part of building an
  // instrumented executable. `check` never produces an executable, so skip it.
  if (san != Sanitizer::None && !isCheckCommand(opts) && !opts.compileOnly &&
      !opts.preprocessOnly && !opts.assemblyOnly) {
    std::string runtimeSrc = runtimeSourcePath();
    if (runtimeSrc.empty()) {
      errs << "warning: C+ runtime source not found; runtime library will "
              "not be instrumented by the selected sanitizers\n";
    } else {
      llvm::SmallString<256> objPath;
      if (llvm::sys::fs::createTemporaryFile("cplus_runtime_san", ".o",
                                             objPath)) {
        errs << "error: cannot create temporary object for runtime "
                "instrumentation\n";
        return reject("cannot create temporary object for runtime "
                      "instrumentation");
      }
      // Same POSIX-only restriction as writeFd above (clang-cl/MSVC CRT has
      // no S_IRUSR/S_IWUSR).
#ifndef _WIN32
      (void)::chmod(objPath.c_str(), S_IRUSR | S_IWUSR);
#endif
      std::vector<std::string> rtArgs = base;
      rtArgs.push_back("-c");
      rtArgs.push_back("-o");
      rtArgs.push_back(std::string(objPath.str()));
      rtArgs.push_back(runtimeSrc);
      // This is a compile-only (-c) invocation of the runtime, so app build
      // flags such as -lminiaudio/-luv must not be forwarded: under the
      // default warnings-as-errors policy Clang turns their "linker input
      // unused" warning into a hard error. The shared filter keeps the
      // compilation-affecting flags (-D/-I/-fsanitize=*) intact, and the
      // final link step still receives every original extraArgs verbatim.
      // User -include/-imacros/-isystem injections belong to the app's
      // translation units only; forwarding them here would compile the
      // injected header into the runtime object as duplicate symbols.
      std::vector<std::string> rtExtra = withoutLinkerFlags(opts.extraArgs);
      for (size_t i = 0; i < rtExtra.size(); ++i) {
        if (rtExtra[i] == "-include" || rtExtra[i] == "-imacros" ||
            rtExtra[i] == "-isystem") {
          if (i + 1 < rtExtra.size())
            ++i;
          continue;
        }
        rtArgs.push_back(rtExtra[i]);
      }
      appendSafetyTail(rtArgs);
      if (runProgram(clang, rtArgs) != 0) {
        errs << "error: failed to compile instrumented C+ runtime\n";
        llvm::sys::fs::remove(objPath);
        return reject("failed to compile instrumented C+ runtime");
      }
      objects.push_back(std::string(objPath.str()));
      TempFile rtGuard;
      rtGuard.path = objPath.str().str();
      guards.push_back(std::move(rtGuard));
      instrumentedRuntime = true;
      DRIVER_LOG(CLOG_INFO, "instrumented runtime: %s",
                 runtimeSrc.c_str());
    }
  }

  std::vector<std::pair<std::string, InterfaceManifest>> tuManifests;
  for (size_t fileIndex = 0; fileIndex < inputs.size(); ++fileIndex) {
    const std::string &input = inputs[fileIndex];
    bool haveLocalManifest = false;
    InterfaceManifest localManifest;
    std::string localManifestErr;
    std::string fileOutput = output;
    if (opts.output.empty()) {
      if (opts.assemblyOnly)
        fileOutput = defaultOutputName(input) + ".s";
      else if (opts.compileOnly)
        fileOutput = defaultOutputName(input) + ".o";
    }
    clearExternalClasses();
    DiagnosticEngine diags;
    std::string err;
    std::string source = readFile(input, &err);
    if (!err.empty()) {
      errs << "error: cannot read '" << input << "': " << err << "\n";
      return reject("cannot read '" + input + "': " + err);
    }

    std::vector<TempFile> headerGuards;
    std::map<std::string, std::string> processedHeaders;
    HeaderPreprocessState headerState;
    auto usesCplusStlHeader = [](const std::string &src) {
      if (src.find("stdlib/ctl/") != std::string::npos)
        return true;
      static constexpr const char *kHeaders[] = {
          "cplus/array.h",            "cplus/vector.h",
          "cplus/deque.h",            "cplus/list.h",
          "cplus/map.h",              "cplus/set.h",
          "cplus/queue.h",            "cplus/stack.h",
          "cplus/string.h",           "cplus/span.h",
          "cplus/string_view.h",      "cplus/stl.h",
          "stdlib/cplus_stl/map.hp",  "stdlib/cplus_stl/set.hp",
          "stdlib/cplus_stl/string.hp", "stdlib/cplus_stl/stack.hp",
          "stdlib/cplus_stl/queue.hp", "stdlib/cplus_stl/stl.hp",
      };
      for (const char *hdr : kHeaders) {
        if (src.find(hdr) != std::string::npos)
          return true;
      }
      return false;
    };
    // Issue #1049: the STL prelude used to be spliced into the C+ source as
    // its own line, which shifted every later token line by one (diagnostic
    // lines and the snippets read back for them pointed at the wrong line).
    // The source keeps its line count: the position that used to receive the
    // include is marked with a trailing comment, and the generated C gets the
    // `#include` there with a `#line` resync.
    static constexpr const char *kPreludeMarker =
        "/*__cplus_stl_prelude_include__*/";
    std::string preludeInclude;
    unsigned preludeAfterLine = 0;
    if (opts.mode == Mode::Safe &&
        source.find("stdlib/cplus_stl/template_runtime.hp") ==
            std::string::npos &&
        (usesStlTemplates(source) || usesCplusStlHeader(source))) {
      const std::string prelude = preprocessModernHeaders(
          "#include \"stdlib/cplus_stl/template_runtime.hp\"\n", input, diags,
          opts.mode, headerGuards, processedHeaders, headerState);
      if (prelude.rfind("#include \"", 0) == 0)
        preludeInclude = prelude;
      // After the first `cplus/` line the prelude follows the header that
      // line includes, so a macro override defined before it still wins.
      size_t incPos = source.find("cplus/");
      if (incPos != std::string::npos) {
        size_t lineEnd = source.find('\n', incPos);
        size_t markAt = lineEnd == std::string::npos ? source.size() : lineEnd;
        preludeAfterLine = static_cast<unsigned>(
                               std::count(source.begin(), source.begin() + markAt,
                                          '\n')) +
                           1;
        source.insert(markAt, std::string(" ") + kPreludeMarker);
      }
    }
    source = preprocessModernHeaders(source, input, diags, opts.mode,
                                     headerGuards, processedHeaders,
                                     headerState);
    for (const std::string &decl : headerState.templateDecls)
      source += "\n" + decl + "\n";

    DRIVER_LOG(CLOG_DEBUG, "lowering %s", input.c_str());
    bool ok = false;
    RewrittenSource rewritten;
    std::string loweredText = lowerUnit(source, input, diags, opts.mode, &ok,
                                        &rewritten, false, opts.strict);
    if (!preludeInclude.empty()) {
      size_t mark = loweredText.find(kPreludeMarker);
      if (preludeAfterLine == 0 || mark == std::string::npos) {
        loweredText = preludeInclude + loweredText;
      } else {
        size_t eraseFrom =
            mark > 0 && loweredText[mark - 1] == ' ' ? mark - 1 : mark;
        loweredText.erase(eraseFrom,
                          mark + std::strlen(kPreludeMarker) - eraseFrom);
        std::string escaped;
        for (char c : input) {
          if (c == '\\' || c == '"')
            escaped += '\\';
          escaped += c;
        }
        std::string resync = "#line " + std::to_string(preludeAfterLine + 1) +
                             " \"" + escaped + "\"\n";
        size_t lineEnd = loweredText.find('\n', eraseFrom);
        if (lineEnd == std::string::npos)
          loweredText += "\n" + preludeInclude + resync;
        else
          loweredText.insert(lineEnd + 1, preludeInclude + resync);
      }
    }
    if (textUsesSafeLibs(source) || textUsesSafeLibs(loweredText)) {
      needsSafeLibs = true;
    } else {
      for (const auto &kv : processedHeaders) {
        if (textUsesSafeLibs(kv.first) || textUsesSafeLibs(kv.second)) {
          needsSafeLibs = true;
          break;
        }
      }
    }
    DRIVER_LOG(CLOG_DEBUG, "lowered %s (%zu bytes)", input.c_str(),
               loweredText.size());

    // The in-memory safety AST must represent the same program the backend
    // compiles. `base` alone omits pass-through -D/-I flags (Main.cpp stores
    // them in extraArgs), which previously let a macro-guarded unsafe path be
    // analysed in one configuration and compiled in another. analysisBase is
    // command-independent (see above) so check and build share the exact gate
    // tokens; sanitizer -f* tokens are filtered here only because they cannot
    // affect parsing and checkAstSafety re-derives its own gate from them.
    std::vector<std::string> astArgs = analysisBase;
    llvm::StringRef astInputDir = llvm::sys::path::parent_path(input);
    if (astInputDir.empty())
      astInputDir = ".";
    astArgs.push_back("-I" + std::string(astInputDir));
    for (size_t i = 0; i < opts.extraArgs.size(); ++i) {
      const std::string &a = opts.extraArgs[i];
      if (a.rfind("-fsanitize=", 0) == 0 || a.rfind("-fno-sanitize=", 0) == 0)
        continue;
      llvm::StringRef na = normalizeFlag(a);
      // safetyParseArgs() keeps only -I/-D/-std= tokens. A two-token `-I dir`
      // / `-D NAME` would be split there into a dangling `-I`/`-D` (dropping
      // the value), making the safety AST fail to parse -- the compiled TU
      // parses it fine. Fold the pair into one token so check and build feed
      // the analyser the same definition the backend compiles.
      if ((na == "-I" || na == "-D") && i + 1 < opts.extraArgs.size()) {
        astArgs.push_back(na.str() + opts.extraArgs[++i]);
        continue;
      }
      astArgs.push_back(a);
    }
    if (opts.mode == Mode::Safe) {
      // Summarize the other inputs of this invocation and any ownership
      // sidecars beside linked object files so a release, transfer or
      // allocation returned from another translation unit reaches call sites
      // here. The summary is derived from the sibling's own source or its
      // emitted sidecar; a body in another file is never treated as proof of
      // safety, its effects are analysed.
      std::map<std::string, OwnershipSummary> siblingSummaries;
      auto mergeSummary = [&](const std::string &fn,
                              const OwnershipSummary &s) {
        OwnershipSummary &dst = siblingSummaries[fn];
        dst.freesArgs.insert(s.freesArgs.begin(), s.freesArgs.end());
        for (const auto &field : s.freesFields)
          dst.freesFields[field.first].insert(field.second.begin(),
                                              field.second.end());
        dst.borrowsArgs.insert(s.borrowsArgs.begin(), s.borrowsArgs.end());
        dst.takesOwnershipArgs.insert(s.takesOwnershipArgs.begin(),
                                      s.takesOwnershipArgs.end());
        dst.returnsOwned = dst.returnsOwned || s.returnsOwned;
      };
      for (size_t j = 0; j < inputs.size(); ++j) {
        if (j == fileIndex)
          continue;
        std::string serr;
        std::string sibling = readFile(inputs[j], &serr);
        if (!serr.empty())
          continue;
        // The summary is extracted from lowered C: C+ syntax (auto, class,
        // defer, ...) does not parse as C and would silently produce an empty
        // map, hiding cross-TU effects (issue #929). Use a private diagnostic
        // sink because the sibling is analysed on its own in this invocation.
        DiagnosticEngine siblingDiags;
        bool siblingOk = false;
        std::string loweredSibling = lowerUnit(sibling, inputs[j], siblingDiags,
                                               opts.mode, &siblingOk);
        if (!siblingOk)
          continue;
        for (const auto &kv :
             extractOwnershipSummaries(loweredSibling, astArgs, inputs[j]))
          mergeSummary(kv.first, kv.second);
      }
      for (const auto &a : opts.extraArgs) {
        if (!(llvm::StringRef(a).ends_with(".o") ||
              llvm::StringRef(a).ends_with(".obj")))
          continue;
        std::string sidecar = ownershipSummarySidecarPath(a);
        if (!llvm::sys::fs::exists(sidecar))
          continue;
        std::string serr;
        std::map<std::string, OwnershipSummary> loaded;
        if (!readOwnershipSummarySidecar(sidecar, loaded, &serr)) {
          Diag d;
          d.level = DiagLevel::Error;
          d.message = "[CPLUS-OWNERSHIP] cannot read ownership summary '" +
                      sidecar + "': " + serr;
          d.file = input;
          diags.report(std::move(d));
          continue;
        }
        for (const auto &kv : loaded)
          mergeSummary(kv.first, kv.second);
      }
      if (extractInterfaceManifest(loweredText, astArgs, input,
                                   localManifest, &localManifestErr)) {
        haveLocalManifest = true;
        tuManifests.emplace_back(input, localManifest);
      } else if (opts.strict) {
        Diag d;
        d.level = DiagLevel::Error;
        d.message = "[CPLUS-ABI] cannot extract interface manifest for '" +
                    input + "': " + localManifestErr;
        d.file = input;
        diags.report(std::move(d));
      }
      checkAstSafety(loweredText, input, astArgs, diags, opts.strict,
                     siblingSummaries);
    }

    if (opts.strict) {
      if (opts.mode == Mode::LegacyC) {
        // STRICT has no teeth in LEGACY: no C+ safety analysis runs at all.
        // Disclose that instead of silently reporting a clean check.
        if (!strictDisclosureEmitted) {
          Diag d;
          // Informational disclosure, not a safety finding: issue #34 makes
          // every Warning fatal, so keep the notice visible as a Note.
          d.level = DiagLevel::Note;
          d.message = "[CPLUS-LEGACY] STRICT mode has no effect with --legacy-c: "
                      "C+ safety analysis is disabled to preserve plain-C "
                      "ABI and source";
          d.file = input;
          diags.report(std::move(d));
          strictDisclosureEmitted = true;
        }
      } else {
        // Reserve the compiler/runtime helper namespace (an explicit symbol
        // set, NOT a prefix rule: legitimate helpers like cplus_core_helper
        // stay allowed). A user-written declaration or definition of a
        // reserved symbol in the ORIGINAL source interposes the generated
        // instrumentation at link time (e.g. defining __cplus_checked_add_i64
        // turns the overflow trap into a silent wrap). Parse `source`, not
        // `loweredText`: the lowered text has
        // a generated prelude full of legitimate extern declarations for the
        // very same helpers, which must not be reported as user code. This also
        // runs for `build`/`run`, so the check happens before any link step.
        // (--legacy-c is excluded above: no ABI/source change there.)
        // Cheap textual pre-filter: both reserved prefixes contain "cplus_",
        // so sources that never mention it cannot declare a helper and skip
        // the extra in-memory parse entirely.
        std::set<std::string> reserved;
        if (source.find("cplus_") != std::string::npos)
          reserved = findUserDeclaredHelperSymbols(source, astArgs, input);
        for (const auto &fn : reserved) {
          Diag d;
          d.level = DiagLevel::Error;
          d.message = "[CPLUS-FFI] symbol '" + fn +
                      "' is reserved for the C+ compiler/runtime; a "
                      "user declaration or definition can interpose the "
                      "generated safety instrumentation at link time";
          d.file = input;
          diags.report(std::move(d));
        }

        SafetyAstProbe probe = probeSafetyAst(loweredText, astArgs, input);
        // Fail closed (every TU, both `check` and `build`): a failed parse
        // means checkAstSafety silently skipped every check.  Reporting
        // success in STRICT `check` accepted a program that was never
        // analysed; emitting an executable in STRICT `build` did the same
        // thing while looking like a successful protected build.
        if (!probe.parsed) {
          Diag d;
          d.level = DiagLevel::Error;
          d.message = "[CPLUS-ANALYSIS] cannot build the C+ safety AST for "
                      "this translation unit; STRICT would silently skip all "
                      "safety analysis";
          d.file = input;
          diags.report(std::move(d));
        }
        // A bodiless extern with pointer effects and no declared contract has
        // unverifiable ownership/bounds behaviour. A clean `check` would be a
        // false proof of safety, so make it a hard error in STRICT check.
        // (Builds keep the warning disclosure below: they still emit an
        // executable, and LEGACY/ABI source preservation is unaffected.)
        // Pure libc calls are excluded by probeSafetyAst via the built-in
        // effect table / JSON contract, so printf/malloc etc. stay accepted.
        //
        // A same-named body elsewhere is NOT a safety proof. Analysis is
        // per-translation-unit: a body in a sibling file is never passed to
        // this invocation and is never analysed, while a body in another
        // explicit input only receives an independent per-TU check -- neither
        // yields a validated effect summary at THIS call site. That is exactly
        // the cross-TU double-free shape (`main` frees p after `victim(p)`
        // whose body frees p) that previously slipped through both the
        // `definedInInputs` and `definedInSiblings` name matches. Only a
        // declared/validated effect summary can discharge this gate, and
        // probeSafetyAst already excludes every function that has one from
        // `unverifiedPointerExterns`; there is no name-based exemption left.
        if (isCheckCommand(opts)) {
          for (const auto &fn : probe.unverifiedPointerExterns) {
            Diag d;
            d.level = DiagLevel::Error;
            d.message = "[CPLUS-FFI] function '" + fn +
                        "' has safety-relevant pointer effects but no "
                        "definition with a validated effect summary in the "
                        "checked translation unit and no declared contract; "
                        "STRICT check cannot verify its effects (a body in "
                        "another file or a name match is not a proof)";
            d.file = input;
            diags.report(std::move(d));
          }
        }
        // Per-TU disclosure: a body defined in another TU (or a library) is
        // not safety-checked here, so STRICT acceptance is not cross-TU proof.
        if (!strictDisclosureEmitted &&
            (inputs.size() > 1 || !probe.unresolvedFunctions.empty())) {
          std::string names;
          for (const auto &fn : probe.unresolvedFunctions) {
            if (!names.empty())
              names += ", ";
            names += "'" + fn + "'";
          }
          Diag d;
          // Scope disclosure, not a finding about the program: issue #34 makes
          // every Warning fatal, so this stays a Note and cannot reject a
          // program that is accepted by STRICT's soundness gates.
          d.level = DiagLevel::Note;
          d.message =
              "[CPLUS-MULTITU] STRICT analysis is per-translation-unit: ";
          if (!names.empty())
            d.message += "functions " + names +
                         " have no definition in this TU; ";
          d.message += "cross-TU control/data flow is not safety-checked here";
          d.file = input;
          diags.report(std::move(d));
          strictDisclosureEmitted = true;
        }
      }
    }

    printDiagnostics(diags, errs, input);
    if (json.enabled)
      for (const auto &d : diags.diags())
        json.diagnostics.push_back(d);
    if (diags.hasErrors())
      return json.finish(1, os);
    if (warningsAreErrors(opts) && diags.warningCount() > 0) {
      errs << "error: " << diags.warningCount()
           << " C+ warning(s) treated as errors (default warning policy)\n";
      // Multi-TU `-c`/`-S`/`-E` can have written an output for an earlier TU
      // before a later TU failed. Never leave an artifact that looks like a
      // successful build of a rejected program.
      if (!fileOutput.empty())
        llvm::sys::fs::remove(fileOutput);
      return json.finish(1, os);
    }
    if (opts.mode == Mode::Safe && opts.command != "check") {
      // Runtime checks are inserted only after all static analysis, so an
      // instrumented index expression cannot mask a provable bounds error.
      loweredText = instrumentDynamicArrayBounds(loweredText,
                                                 rewritten.arrayLengths);
    }

    if (fileIndex == 0 && !opts.emitC.empty()) {
      if (!writeFile(opts.emitC, loweredText, &err)) {
        errs << "error: cannot write '" << opts.emitC << "': " << err << "\n";
        return json.finish(1, os);
      }
      if (opts.verbose)
        human << "lowered C written to " << opts.emitC << "\n";
    }

    // `-E` has no textual C+ preprocessor stage; it emits the lowered C that
    // the backend receives, to -o when given or to stdout otherwise.
    if (opts.preprocessOnly) {
      if (!fileOutput.empty()) {
        if (!writeFile(fileOutput, loweredText, &err)) {
          errs << "error: cannot write '" << fileOutput << "': " << err << "\n";
          return json.finish(1, os);
        }
      } else {
        human << loweredText;
      }
      continue;
    }

    llvm::SmallString<256> tempPath;
    llvm::StringRef inputDir = llvm::sys::path::parent_path(input);
    if (inputDir.empty())
      inputDir = ".";
    // createUniqueFile(mkstemp) is atomic: a predictable pid/index name in a
    // shared source directory could be pre-created as a symlink and raced.
    // Keep the lowered C next to the input so relative includes still resolve.
    int tempFd = -1;
    const std::string tempModel =
        joinPath(inputDir.str(), ".cplus-tmp-%%%%%%%%.c");
    if (llvm::sys::fs::createUniqueFile(tempModel, tempFd, tempPath))
      err = "cannot create a unique temporary source file";
    else
      err.clear();
    if (!err.empty() || !writeFd(tempFd, loweredText, &err)) {
      if (!tempPath.empty())
        llvm::sys::fs::remove(tempPath);
      tempPath.clear();
      tempFd = -1;
      if (llvm::sys::fs::createTemporaryFile("cplus", ".c", tempFd, tempPath))
        err = "cannot create a unique temporary source file";
      else
        err.clear();
      if (!err.empty() || !writeFd(tempFd, loweredText, &err)) {
        errs << "error: cannot write temporary file: " << err << "\n";
        return json.finish(1, os);
      }
    }
    TempFile guard;
    guard.path = tempPath.str().str();
    guard.keep = opts.keepTemp || !envOr("CPLUS_KEEP_TEMP").empty();
    if (guard.keep)
      human << "note: lowered C kept at " << guard.path << "\n";
    guards.push_back(std::move(guard));

    std::vector<std::string> args = withoutLinkerFlags(base);
    args.push_back("-I" + std::string(inputDir));
    for (const auto &a : withoutLinkerFlags(opts.extraArgs))
      args.push_back(a);
    appendSafetyTail(args);
    if (opts.command == "check") {
      args.push_back("-fsyntax-only");
    } else if (opts.assemblyOnly) {
      args.push_back("-S");
      args.push_back("-o");
      args.push_back(fileOutput);
    } else if (opts.compileOnly) {
      args.push_back("-c");
      args.push_back("-o");
      args.push_back(fileOutput);
    } else {
      llvm::SmallString<256> objPath;
      if (llvm::sys::fs::createTemporaryFile("cplus", ".o", objPath)) {
        errs << "error: cannot create a unique temporary object file\n";
        return reject("cannot create a unique temporary object file");
      }
      args.push_back("-c");
      args.push_back("-o");
      args.push_back(objPath.str().str());
      objects.push_back(objPath.str().str());
      TempFile objGuard;
      objGuard.path = objPath.str().str();
      guards.push_back(std::move(objGuard));
    }
    if (opts.target == TargetKind::Wasm32Wasi) {
      // setjmp/longjmp (C+ exceptions) on wasm; compile-only, so it is not
      // part of the shared link flags.
      args.push_back("-mllvm");
      args.push_back("-wasm-enable-sjlj");
      // Deterministic debug info: the lowered source temp name and the sysroot
      // cache directory otherwise leak into .debug_* sections, making two
      // identical builds differ.
      llvm::SmallString<256> absTemp;
      if (llvm::sys::fs::current_path(absTemp))
        absTemp.clear();
      llvm::sys::path::append(absTemp, llvm::sys::path::filename(tempPath));
      std::string inputName = llvm::sys::path::filename(input).str();
      std::string tmpBase = llvm::sys::path::filename(tempPath).str();
      for (const std::string &from :
           {tempPath.str().str(), tmpBase, std::string(absTemp.str())})
        args.push_back("-ffile-prefix-map=" + from + "=" + inputName);
      if (!wasmSysroot.empty())
        args.push_back("-ffile-prefix-map=" + wasmSysroot + "=wasi-sysroot");
    }
    std::string depOutput;
    if (opts.generateDeps) {
      depOutput = opts.depFile;
      if (depOutput.empty()) {
        if (opts.compileOnly && !opts.assemblyOnly && !fileOutput.empty()) {
          depOutput = defaultDepPath(fileOutput);
        } else {
          errs << "error: -MMD requires -MF <file> unless -c -o <object> is "
                  "used\n";
          return json.finish(1, os);
        }
      }
      args.push_back("-MMD");
      args.push_back("-MF");
      args.push_back(depOutput);
      // The backend compiles a temporary object, so name the rule's target
      // explicitly: -MT if given, else the requested output, else the input.
      std::string depRuleTarget =
          !opts.depTarget.empty()
              ? opts.depTarget
              : (!fileOutput.empty() ? fileOutput : input);
      args.push_back("-MT");
      args.push_back(depRuleTarget);
    }
    args.push_back(tempPath.str().str());

    if (opts.verbose) {
      human << "backend: " << clang << "\n";
      for (const auto &a : args)
        human << "  " << a << "\n";
    }
    DRIVER_LOG(CLOG_INFO, "compile %s", input.c_str());
    int rc = runProgram(clang, args, json.enabled ? &json.backendLog : nullptr,
                        &json.backendTruncated);
    if (rc != 0) {
      DRIVER_LOG(CLOG_ERROR, "compile failed: %s rc=%d", input.c_str(), rc);
      return json.finish(rc, os);
    }
    if (opts.generateDeps) {
      std::string derr;
      if (!rewriteDepFile(depOutput, tempPath.str().str(), input,
                          processedHeaders, &derr)) {
        errs << "error: cannot write dependency file '" << depOutput
             << "': " << derr << "\n";
        return json.finish(1, os);
      }
    }
    if (opts.mode == Mode::Safe && opts.compileOnly && !opts.assemblyOnly &&
        !fileOutput.empty() && outputCanHostSidecar(fileOutput)) {
      // Emit the out-of-band ownership summary beside this TU's object so a
      // separately compiled dependent TU can consume its effects.
      std::string serr;
      std::map<std::string, OwnershipSummary> ownSummaries =
          extractOwnershipSummaries(loweredText, astArgs, input);
      if (!writeOwnershipSummarySidecar(
              ownershipSummarySidecarPath(fileOutput), input, ownSummaries,
              &serr)) {
        errs << "error: cannot write ownership summary: " << serr << "\n";
        return json.finish(1, os);
      }
      if (haveLocalManifest) {
        std::string ierr;
        if (!writeInterfaceManifestFile(
                interfaceManifestPathForObject(fileOutput), localManifest,
                &ierr)) {
          errs << "error: cannot write interface manifest: " << ierr << "\n";
          return json.finish(1, os);
        }
      }
    }
    if (opts.command == "check")
      human << "check: " << input << " ok\n";
  }

  if (opts.mode == Mode::Safe) {
    std::vector<std::pair<std::string, InterfaceManifest>> manifests =
        tuManifests;
    auto isTrustedObject = [&](const std::string &path) {
      const char *trusted = std::getenv("CPLUS_TRUSTED_ABI_OBJECTS");
      if (!trusted || !*trusted)
        return false;
      llvm::StringRef list(trusted);
      llvm::StringRef base = llvm::sys::path::filename(path);
      while (!list.empty()) {
        auto [item, rest] = list.split(',');
        item = item.trim();
        if (!item.empty() && (item == path || item == base))
          return true;
        list = rest;
      }
      return false;
    };
    for (const auto &a : opts.extraArgs) {
      llvm::StringRef ar(a);
      if (!(ar.ends_with(".o") || ar.ends_with(".obj"))) {
        // Archives and shared libraries carry no C+ interface manifest, so
        // STRICT cannot verify their ABI; reject them unless explicitly
        // trusted, matching how a manifest-less object is treated.
        if (ar.starts_with("-") || !isLinkInputPath(ar))
          continue;
        if (isTrustedObject(a)) {
          if (opts.verbose)
            human << "note: trusted legacy link input without manifest: " << a
                  << "\n";
          continue;
        }
        if (opts.strict) {
          errs << "error: [CPLUS-ABI] UNKNOWN: link input '" << a
               << "' has no C+ interface manifest; STRICT cannot establish "
                  "cross-TU ABI compatibility (set CPLUS_TRUSTED_ABI_OBJECTS="
               << a << " for a legacy or trusted archive)\n";
          return json.finish(1, os);
        }
        continue;
      }
      std::string ipath = interfaceManifestPathForObject(a);
      if (!llvm::sys::fs::exists(ipath)) {
        if (isTrustedObject(a)) {
          if (opts.verbose)
            human << "note: trusted legacy object without manifest: " << a
                  << "\n";
          continue;
        }
        if (opts.strict) {
          errs << "error: [CPLUS-ABI] UNKNOWN: object '" << a
               << "' has no C+ interface manifest; STRICT cannot establish "
                  "cross-TU ABI compatibility (set CPLUS_TRUSTED_ABI_OBJECTS="
               << a << " for a legacy or trusted object)\n";
          return json.finish(1, os);
        }
        errs << "note: [CPLUS-ABI] UNKNOWN: object '" << a
             << "' has no C+ interface manifest; cross-TU ABI compatibility "
                "with it is not established\n";
        continue;
      }
      InterfaceManifest om;
      std::string oerr;
      if (!readInterfaceManifestFile(ipath, om, &oerr)) {
        errs << "error: [CPLUS-ABI] " << oerr << "\n";
        return json.finish(1, os);
      }
      manifests.emplace_back(a, om);
    }
    std::vector<std::string> abiIssues;
    compareInterfaceManifests(manifests, abiIssues);
    if (!abiIssues.empty()) {
      for (const auto &issue : abiIssues)
        errs << "error: [CPLUS-ABI] " << issue << "\n";
      return json.finish(1, os);
    }
  }

  if (opts.command == "check" || opts.compileOnly || opts.preprocessOnly ||
      opts.assemblyOnly) {
    failureOutputs.disarm();
    return json.finish(0, os);
  }

  std::vector<std::string> linkArgs = base;
  for (const auto &obj : objects)
    linkArgs.push_back(obj);
  // Link the C+ runtime AFTER the user's inputs.  A static linker resolves
  // left to right, so an archive that is listed before the archive that
  // defines its symbols never picks them up: `c+ main.c libuser.a`
  // failed with "undefined reference to __cplus_checked_mul_i64" for any
  // instrumented arithmetic inside libuser.a, even though libcplus_runtime.a
  // defines it.
  //
  // Strip only language-selection flags (-x/--language). Linker inputs
  // (.a/.o/-l/...) must be preserved here (unlike compile-only steps).
  for (size_t i = 0; i < opts.extraArgs.size(); ++i) {
    llvm::StringRef a = opts.extraArgs[i];
    if (a == "-x" || a == "--language") { if (i + 1 < opts.extraArgs.size()) ++i; continue; }
    if (a.starts_with("--language=")) continue;
    if (a.size() > 2 && a[0] == '-' && a[1] == 'x' &&
        std::isalpha(static_cast<unsigned char>(a[2])))
      continue;
    linkArgs.push_back(opts.extraArgs[i]);
  }
  if (needsSafeLibs && opts.target == TargetKind::Native) {
    // Link libcplus_safecrt.a before libcplus_hardened.a because SafeCRT
    // wrapper symbols reference upstream entries defined in hardened libc.
    if (!extraArgsMentionLib(opts.extraArgs, "cplus_safecrt")) {
      std::string safecrt = safeLibArg(
          {"safe/libcplus_safecrt.a", "lib/libcplus_safecrt.a",
           "build/safe/libcplus_safecrt.a"},
          !strictSafe);
      if (!safecrt.empty())
        linkArgs.push_back(safecrt);
    }
    if (!extraArgsMentionLib(opts.extraArgs, "cplus_hardened")) {
      std::string hardened = safeLibArg(
          {"libc/libcplus_hardened.a", "lib/libcplus_hardened.a",
           "build/libc/libcplus_hardened.a"},
          !strictSafe);
      if (!hardened.empty())
        linkArgs.push_back(hardened);
    }
#if defined(__linux__)
    if (!extraArgsMentionLib(opts.extraArgs, "pthread") &&
        opts.mode != Mode::Safe)
      linkArgs.push_back("-pthread");
    if (!extraArgsMentionLib(opts.extraArgs, "-lm"))
      linkArgs.push_back("-lm");
#endif
  }
  if (opts.target == TargetKind::Wasm32Emscripten) {
    // The pinned wasm32-wasi runtime objects use the WASI ABI and cannot be
    // linked into an emscripten module: build the C+ runtime with emcc for
    // this link instead. The object is a build temporary like every other
    // backend object, so no stale runtime can be picked up later.
    std::string runtimeSrc = runtimeSourcePath();
    if (runtimeSrc.empty()) {
      errs << "error: C+ runtime source not found; cannot link the "
              "wasm32-emscripten runtime\n";
      return json.finish(1, os);
    }
    llvm::SmallString<256> rtObj;
    if (llvm::sys::fs::createTemporaryFile("cplus_runtime_emscripten", ".o",
                                           rtObj)) {
      errs << "error: cannot create temporary object for the "
              "wasm32-emscripten C+ runtime\n";
      return json.finish(1, os);
    }
    TempFile rtGuard;
    rtGuard.path = rtObj.str().str();
    guards.push_back(std::move(rtGuard));
    std::vector<std::string> rtArgs = withoutLinkerFlags(base);
    rtArgs.push_back("-c");
    rtArgs.push_back("-o");
    rtArgs.push_back(rtObj.str().str());
    rtArgs.push_back(runtimeSrc);
    if (opts.verbose) {
      human << "runtime: " << clang << "\n";
      for (const auto &a : rtArgs)
        human << "  " << a << "\n";
    }
    if (runProgram(clang, rtArgs) != 0) {
      errs << "error: failed to compile the C+ runtime for "
              "wasm32-emscripten\n";
      return json.finish(1, os);
    }
    linkArgs.push_back(rtObj.str().str());
    // C+ headers reserve a data stack and STL arenas; a browser module must be
    // allowed to grow its memory past the default initial size.
    linkArgs.push_back("-sALLOW_MEMORY_GROWTH=1");
  } else if (opts.target == TargetKind::Wasm32Wasi) {
    // wasm32-wasi links the pinned wasm runtime objects: the mmap shim (the
    // WASI sysroot has no usable mmap), the safe-libs shim when
    // `*_s` functions are lowered, and the C+ runtime itself.
    linkArgs.push_back(joinPath(wasmAssetDir, "mman-shim.wasmobj"));
    if (needsSafeLibs)
      linkArgs.push_back(joinPath(wasmAssetDir, "safelibs-shim.wasmobj"));
    linkArgs.push_back(joinPath(wasmAssetDir, "cplus-runtime.wasmobj"));
    linkArgs.push_back("-lsetjmp");
    linkArgs.push_back("-lm");
  } else if (!instrumentedRuntime) {
    std::string runtime = runtimeLibArg(!strictSafe);
    if (!runtime.empty())
      linkArgs.push_back(runtime);
  }
  appendSafetyTail(linkArgs);
  linkArgs.push_back("-o");
  linkArgs.push_back(output);

  DRIVER_LOG(CLOG_INFO, "link %s", output.c_str());
  const std::string linkDriver = targetLinker.empty() ? clang : targetLinker;
  int rc = runProgram(linkDriver, linkArgs,
                      json.enabled ? &json.backendLog : nullptr,
                      &json.backendTruncated);
  if (rc != 0) {
    DRIVER_LOG(CLOG_ERROR, "link failed rc=%d", rc);
    return json.finish(rc, os);
  }

  failureOutputs.disarm();
  if (opts.command == "run") {
    std::string exe = output;
    if (exe.find('/') == std::string::npos)
      exe = "./" + exe;
    return runProgram(exe, {});
  }
  if (opts.verbose)
    human << "built " << output << "\n";
  return json.finish(0, os);
}

} // namespace cplus
