// C+ lowering frontend exported to JavaScript (WebAssembly).
#include "Diagnostics.h"
#include "Sema/CPlusRewriter.h"
#include "Sema/RaiiLowering.h"
#include "Sema/SourceLifetimeCheck.h"
#include "Sema/SourceEscapeCheck.h"
#include "Sema/SourceBorrowCheck.h"
#include "Sema/StaticBoundsCheck.h"
#include "Sema/NonNullCheck.h"

#include <sstream>
#include <string>
#include <vector>

using namespace cplus;

namespace cplus {
// The browser lowering bundle links the rewriter without the native AST
// safety checker, so the Cake qualifier recording hooks are no-ops here.
void cplusCakeClearQualifiers() {}
void cplusCakeRecordQualifier(const std::string &, unsigned, int) {}
} // namespace cplus

static std::string g_lowered;
static std::string g_diags;
static std::string g_classes;
static std::string g_resources;
static int g_errors = 0;
static int g_warnings = 0;

static std::string joinLines(const std::vector<std::string> &items) {
  std::string out;
  for (const auto &s : items) {
    out += s;
    out += '\n';
  }
  return out;
}

static bool endsWith(const char *s, const char *suffix) {
  if (!s || !suffix) return false;
  std::string str(s);
  std::string suf(suffix);
  return str.size() >= suf.size() &&
         str.compare(str.size() - suf.size(), suf.size(), suf) == 0;
}

extern "C" {

void cplus_clear_external() { clearExternalClasses(); }

void cplus_register_class(const char *name, int hasCtor) {
  if (name && *name) registerExternalClass(name, hasCtor != 0);
}

void cplus_register_resource(const char *name) {
  if (name && *name) registerExternalResource(name);
}

int cplus_lower(const char *source, const char *filename, int headerMode, int strict) {
  const std::string src = source ? source : "";
  const std::string name = filename ? filename : "main.cp";
  g_lowered.clear();
  g_diags.clear();
  g_classes.clear();
  g_resources.clear();
  g_errors = 0;
  g_warnings = 0;

  DiagnosticEngine diags;
  RewrittenSource rewritten =
      rewriteCPlusSource(src, diags, name, headerMode != 0);
  checkStaticBounds(src, rewritten.arrayLengths, diags, name);
  if (!headerMode) {
    checkSourceLifetimes(src, diags, name);
    checkSourceEscapes(src, diags, name);
    checkUnsupportedThreads(src, diags, name);
    checkSameCallAliasing(src, diags, name);
  }
  if (!headerMode && (endsWith(filename, ".cp") || endsWith(filename, ".hp")))
    checkNonNullAssignments(src, diags, name);
  if (strict != 0) {
    Diag d;
    d.level = DiagLevel::Error;
    d.file = name;
    d.message = "[CPLUS-WASM] strict mode is unavailable in the WebAssembly "
                "frontend: the native Clang AST safety and ownership analysis "
                "is not linked here";
    d.help = "run the native c+ compiler (or the native /v1 API) for strict "
             "mode";
    diags.report(std::move(d));
  }
  LoweredSource lowered = lowerRaii(rewritten.text, rewritten.resourceTypes,
                                    diags, name, Mode::Safe, strict != 0);
  lowered.text = lowerExceptions(lowered.text, &diags, name);
  lowered.text = instrumentDynamicArrayBounds(lowered.text, rewritten.arrayLengths);
  g_lowered = lowered.text;
  g_classes = joinLines(rewritten.classTypes);
  g_resources = joinLines(rewritten.resourceTypes);

  std::ostringstream os;
  for (const auto &d : diags.diags()) {
    const char *lvl = "note";
    if (d.level == DiagLevel::Warning) lvl = "warning";
    else if (d.level == DiagLevel::Error) lvl = "error";
    else if (d.level == DiagLevel::Fatal) lvl = "fatal";
    os << lvl << "\t" << d.file << "\t" << d.line << "\t" << d.column << "\t"
       << d.message << "\t" << d.help << "\n";
    for (const auto &n : d.notes) {
      os << "note\t" << n.file << "\t" << n.line << "\t" << n.column << "\t"
         << n.message << "\t" << n.help << "\n";
    }
  }
  g_diags = os.str();
  g_errors = static_cast<int>(diags.errorCount());
  g_warnings = static_cast<int>(diags.warningCount());
  return diags.hasErrors() ? 1 : 0;
}

const char *cplus_lowered() { return g_lowered.c_str(); }
const char *cplus_diagnostics() { return g_diags.c_str(); }
const char *cplus_classes() { return g_classes.c_str(); }
const char *cplus_resources() { return g_resources.c_str(); }
int cplus_error_count() { return g_errors; }
int cplus_warning_count() { return g_warnings; }

} // extern "C"
