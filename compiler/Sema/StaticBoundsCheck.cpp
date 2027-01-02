//===- StaticBoundsCheck.cpp - C+ static bounds check -------------*- C++ -*-===//
//
// This pass is deliberately small and cheap: it reuses the C+ lexer tokens
// and the extents collected by the syntax rewriter.  It never tries to be a
// C type checker; that is the host C compiler's job.
//
//===----------------------------------------------------------------------===//

#include "Sema/StaticBoundsCheck.h"

#include "Sema/CPlusLexer.h"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <map>
#include <sstream>
#include <set>
#include <string>
#include <vector>

namespace cplus {

namespace {

constexpr size_t kNPos = static_cast<size_t>(-1);

struct ArrayShape {
  size_t pos;
  std::string name;
  std::vector<size_t> dims;
  // Token index of the closing brace of the block that declared this array.
  // A fact from an inner block must not be used after that block closes.
  // kNPos means file scope or a shape inherited from the rewriter.
  size_t scopeEnd = kNPos;
  // Byte width of one element, read from the declaration's type word.  Needed
  // for byte-cast aliases (char*/void*), where a subscript counts bytes while
  // dims count elements.  0 means unknown: byte-unit checks then stay silent.
  size_t elemBytes = 0;
};

/// A variably-modified typedef whose extent folded to a compile-time
/// constant (`typedef int Vec[n];`), kept so objects declared through the
/// alias (`Vec v;`) inherit the same extent for bounds checking.
struct TypedefVla {
  std::vector<size_t> dims;
  size_t pos;
  size_t scopeEnd;
  size_t elemBytes;
};

/// A pointer declared through a folded VLA typedef (`Vec *pv = &v;`).  The
/// first subscript is pointer indexing; its row shape starts at the alias's
/// own dimensions, so `pv[0][9]` is checked like `v[9]` (issue #961).
struct TypedefVlaPointer {
  std::vector<size_t> dims;
  size_t pos;
  size_t scopeEnd;
  int pointerLevels = 1;
  std::vector<size_t> prefixDims;
  long rowBound = -1;
  long rowShift = 0;
  std::vector<std::pair<size_t, long>> rowChanges;
  std::vector<std::pair<size_t, long>> rowShiftChanges;
  long rowBoundAt(size_t at) const {
    long value = rowBound;
    for (const auto &ch : rowChanges)
      if (ch.first < at)
        value = ch.second;
    return value;
  }
  long rowShiftAt(size_t at) const {
    long value = rowShift;
    for (const auto &ch : rowShiftChanges)
      if (ch.first < at)
        value = ch.second;
    return value;
  }
};

/// A typedef naming a pointer to a VLA typedef (`typedef Vec *VP;`).
struct TypedefVlaPointerAlias {
  std::vector<size_t> dims;
  size_t pos;
  size_t scopeEnd;
  int pointerLevels = 1;
};

/// A pointer whose value is a provable constant offset (in elements) from a
/// fixed array.  This is what lets the checker see `p[-1]` in
/// `int *p = a; p[-1];` or a one-past dereference in
/// `int *p = a + 4; (void)*p;` without doing any type analysis.  Facts are
/// invalidated by any second assignment or ++/--/+=/-=, so a stale offset is
/// never used to reject valid code.
struct TrackedArrayPointer {
  std::string array;         // name of the underlying fixed array
  std::vector<size_t> dims;  // shape of that array
  long offset = 0;           // constant element offset from the array base
  size_t pos = 0;            // token position of the tracked assignment
  bool rowPointer = false;   // `int (*r)[W] = a`: subscripts select rows
  size_t pointeeBytes = 0;   // pointee element width, 0 when unknown
  // Later `p += N` / `p++` statements move the pointer only after the point
  // they execute, not for earlier reads.  Each entry is (token position,
  // element delta) sorted by position; offset at a use is base + preceding
  // deltas.
  std::vector<std::pair<size_t, long>> offsetEvents;

  long offsetAt(size_t at) const {
    long off = offset;
    for (const auto &ev : offsetEvents) {
      if (ev.first >= at)
        break;
      off += ev.second;
    }
    return off;
  }

  void addOffsetEvent(size_t at, long delta) {
    auto it = std::lower_bound(
        offsetEvents.begin(), offsetEvents.end(), at,
        [](const std::pair<size_t, long> &ev, size_t pos) {
          return ev.first < pos;
        });
    offsetEvents.insert(it, {at, delta});
  }
};

/// C integer type of a folded constant.  Constant folding that ignores the
/// type width/signedness rejects valid code such as `unsigned char i = 260`
/// (i == 4) or `a[0xFFFFFFFFU + 1U]` (unsigned wrap to 0).
struct ConstIntType {
  unsigned bits = 32;
  bool isSigned = true;
};

struct ConstInt {
  bool known = false;
  uint64_t value = 0; // masked to `type.bits`
  ConstIntType type;
};

struct LocalConstFact {
  size_t pos = 0;
  long value = 0;
  bool valid = false;
  ConstIntType type;
};

class Checker {
  // Declared before the helpers that use it.
  struct FuncSig {
    std::vector<std::string> params;
    std::vector<bool> pointerParam; // declared `T *p` / `T p[]`, not by value
    std::vector<bool> outParam; // `T **out`: an allocation written via *out
    // Indices of the parameters declared `restrict` / `__restrict` /
    // `__restrict__`.  Only these parameters may alias with each other.
    std::vector<bool> restrictParam;
    // Token position of each parameter's name.  A parameter shadows an outer
    // name-keyed extent for the whole body; a declaration at/after this token
    // (e.g. `void f(int a[8])`) still describes the parameter itself.
    std::map<std::string, size_t> paramDeclPos;
    // Parameters declared `char` / `signed char`.  `unsigned char` is the
    // only safe input to <ctype.h>, so it is deliberately excluded.
    std::set<std::string> charParams;
    size_t bodyOpen = 0;
    size_t bodyClose = 0;
  };

public:
  Checker(const std::string &source,
          const std::map<std::string, size_t> &arrays,
          DiagnosticEngine &diags, const std::string &filename,
          bool strict = false)
      : toks_(lexCPlus(source)), source_(source), arrays_(arrays), diags_(diags),
        filename_(filename), strict_(strict) {
  }

  void run() {
    for (const auto &entry : arrays_) {
      ArrayShape seed;
      seed.pos = 0;
      seed.name = entry.first;
      seed.dims.push_back(entry.second);
      localArrays_.push_back(seed);
    }
    collectLocalArrays();
    collectFunctions();
    // A volatile object can change between reads: its initializer is NOT a
    // compile-time fact.  Collect first so every constant-folding site can
    // refuse to treat it as one (runtime_fail/bounds.c relies on the guard).
    collectVolatileNames();
    // Wave 4 (red finding): bounds on index parameters come from call sites,
    // so they must be collected before any extent/index fact is used.
    collectParamConstBounds();
    for (const auto &entry : funcs_)
      functionOpens_.insert(entry.second.bodyOpen);
    // Wave 2: struct-field extent chains are resolved before the token loop
    // so every subscript can consult the propagated field facts and the
    // extents learned at recursive call sites.
    collectStructShapes();
    collectStructTypedVars();
    collectFieldInitializers();
    propagateFieldFactsToParams();
    collectParamArrayExtents();
    // Red-team closure: bounds that escape single-function/loop analysis.
    // These run before the token loop so every subscript site can consult the
    // constant, recursion and out-param facts collected here.
    collectLocalConstants();
    collectStaticInitConstants(); // read-only static initializers for alias checks
    collectConstantVlaExtents(); // foldable VLA counts become static extents
    collectPhiConstants(); // folded `c ? a : b` index values
    collectCallGraph();
    collectRecursiveCallArgs();
    collectRecursiveGuardBounds(); // weak early-return guard => reachable max arg
    collectOutParamAllocations();
    collectCallConstants();
    collectAllocations();
    // A realloc result often reaches its final variable through `q = realloc(..);
    // p = q;` — carry (or, for an unknown new size, invalidate) the extent so
    // no stale extent is used for p's later subscripts.
    propagateReallocAliases();
    collectReturnExtents();
    propagateReturnExtents();
    // Collect lightweight facts used by the bug-pattern checks below.  Each
    // collector is deliberately conservative so it cannot reject valid C.
    collectPointerNames();
    collectByteCastAliases();
    collectRawAllocationPointers();
    collectSizeConstants();
    collectNegativeNames();
    collectArrayPointers(); // constant-offset aliases of fixed arrays
    collectPointerToPointerParams(); // `int **pp` bound to &array-alias
    collectTypePunnedPointers();
    checkVlaLifetimeEscapes();
    checkMemcpyOverlap();
    // Targeted compile-time rejections for user-provided bug patterns.
    checkSizeofPointer();        // bug 35
    checkAllocationOverflow();   // bug 41
    checkNegativeToUnsigned();   // bug 42
    checkUnalignedCasts();       // bug 46
    checkDataRaces();
    checkStaticBufferCalls();
    checkGetenvInvalidation();
    checkCtypeChar();
    checkUncheckedIo();
    checkConstCastMutation();
    checkUnsequencedModifications(); // UB hidden by ++ instrumentation in lowered C
    checkMacroStatements();
    checkForkThreads();
    checkRestrictAliasing();
    collectUnevaluatedTokens();
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (isIdent(i, "for"))
        checkLoop(i);
      else {
        checkTypePun(i);
        checkTypePunnedDeref(i); // bug 45
        checkPointerArithmetic(i);
        if (isIdent(i, "while"))
          checkWhileLoop(i); // induction bound past a known extent
        checkTrackedArrayPointer(i); // constant index / one-past / multi-dim
        // Wave 4 (red finding): subscript/formed-deref through a pointer whose
        // extent is proven but whose index is a call-site-bounded parameter.
        checkParamIndexSubscript(i);
        checkPointerToPointerSubscript(i); // (*pp)[k] through &array-alias
        checkRecursiveArraySubscript(i); // unbounded parameter in a cycle
        checkRecursivePointerParamSubscript(i); // derived index via pointer param
        checkOutParamHeapSubscript(i);   // extent learned from make(&p)
        checkStructFieldSubscript(i);    // field extent/index from call site
        checkPhiIndexSubscript(i);       // ternary/phi index into known extent
        checkTernaryIndexSubscript(i);   // arr[c ? -1 : i] with an OOB branch
        checkFoldedIndexSubscript(i);    // helper return / pointer-difference index
        checkDirectOnePastDeref(i);  // *(array + N) at the array extent
        checkUnrelatedPointerCompare(i);
        checkEmptyInfiniteLoop(i);
        checkNanCompare(i);
        checkVlaSizeof(i);
        checkConstantVlaSubscript(i);
        checkConstantVlaPointerSubscript(i);
        checkZeroAlloc(i);
        checkFflushStdin(i);
        checkVla(i); // no-op: Safe mode lowers VLAs instead of rejecting them
        // Ignore tokens that are part of a preprocessor directive such as
        // `#include <alloca.h>` — merely including the header is not a call.
        bool inDirective = false;
        for (size_t k = i; k > 0 && toks_[k].line == toks_[i].line; --k)
          if (isPunct(k - 1, "#")) { inDirective = true; break; }
        if (isIdent(i, "alloca") && !inDirective)
          errorAt(toks_[i], "alloca has no bounds checking; use cplus_alloc");
        if ((isIdent(i, "setjmp") || isIdent(i, "longjmp")) && !inDirective) {
          const std::string msg = std::string("'") + toks_[i].text +
                                  "' bypasses C+ deterministic cleanup";
          const char *help =
              "RAII is not guaranteed across non-local jumps; use structured "
              "control flow in safe C+";
          if (strict_)
            errorAt(toks_[i], msg, help);
          else
            warningAt(toks_[i], msg, help);
        }
        if (isIdent(i, "unreachable"))
          errorAt(toks_[i], "C23 unreachable() is not supported in safe C+");
        if (isIdent(i, "_BitInt"))
          errorAt(toks_[i], "_BitInt has no safe C+ lowering; use int64_t or "
                            "cplus_checked arithmetic");
        // `nullptr` is a supported C+ spelling for the null pointer
        // constant.  The rewriter lowers it to `((void*)0)`; there is no
        // diagnostic here.  `NULL` is preserved exactly as written.
        if (isIdent(i, "unsequenced") || isIdent(i, "reproducible"))
          errorAt(toks_[i], "optimizer attributes that can lie about side "
                            "effects are not supported in safe C+");
        if (isIdent(i, "realloc"))
          checkRawRealloc(i);
      }
    }
    // SafeCC-style branch-sensitive dataflow.  Runs last so that all fact
    // collectors (functions, globals, allocations) are already populated.
    checkCfgDataflow();
    checkStlArrayBounds();
  }

private:
  bool trivia(size_t i) const {
    return toks_[i].kind == TokKind::Whitespace ||
           toks_[i].kind == TokKind::Comment;
  }

  size_t nextSig(size_t i) const {
    ++i;
    while (i < toks_.size() && trivia(i))
      ++i;
    return i;
  }

  bool isPunct(size_t i, const char *p) const {
    return i < toks_.size() && toks_[i].kind == TokKind::Punct &&
           toks_[i].text == p;
  }

  bool isIdent(size_t i, const char *s) const {
    return i < toks_.size() && toks_[i].kind == TokKind::Identifier &&
           toks_[i].text == s;
  }
  bool isIdent(size_t i, const std::string &s) const {
    return i < toks_.size() && toks_[i].kind == TokKind::Identifier &&
           toks_[i].text == s;
  }

  size_t match(size_t open, const char *l, const char *r) const {
    int depth = 0;
    for (size_t i = open; i < toks_.size(); ++i) {
      if (isPunct(i, l))
        ++depth;
      else if (isPunct(i, r)) {
        if (--depth == 0)
          return i;
      }
    }
    return kNPos;
  }

  static bool number(const Token &t, long *out) {
    if (t.kind != TokKind::Number)
      return false;
    char *end = nullptr;
    long v = strtol(t.text.c_str(), &end, 0);
    if (end == t.text.c_str())
      return false;
    *out = v;
    return true;
  }

  /// If a function returns a local whose extent is known, remember that
  /// extent for the function's call sites.
  void collectReturnExtents() {
    for (const auto &entry : funcs_) {
      const FuncSig &sig = entry.second;
      if (sig.bodyClose == kNPos)
        continue;
      size_t extent = 0;
      bool conflict = false;
      for (size_t k = sig.bodyOpen; k <= sig.bodyClose; ++k) {
        if (!isIdent(k, "return"))
          continue;
        size_t v = nextSig(k);
        if (v > sig.bodyClose || toks_[v].kind != TokKind::Identifier)
          continue;
        size_t found = 0;
        if (!findExtent(toks_[v].text, k, &found))
          continue;
        if (extent && extent != found)
          conflict = true;
        extent = found;
      }
      if (!conflict && extent)
        returnExtents_[entry.first] = extent;
    }
  }

  /// `int *p = make(5);` inherits the extent inferred for make's return.
  void propagateReturnExtents() {
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (toks_[i].kind != TokKind::Identifier)
        continue;
      auto it = returnExtents_.find(toks_[i].text);
      if (it == returnExtents_.end())
        continue;
      size_t lp = nextSig(i);
      if (!isPunct(lp, "("))
        continue;
      size_t rp = match(lp, "(", ")");
      if (rp == kNPos || isPunct(nextSig(rp), "{"))
        continue;
      size_t start = i;
      while (start > 0) {
        --start;
        if (isPunct(start, ";") || isPunct(start, "{") ||
            isPunct(start, "}")) {
          ++start;
          break;
        }
      }
      size_t eq = kNPos;
      int paren = 0, bracket = 0;
      for (size_t k = start; k < i; ++k) {
        if (isPunct(k, "(")) ++paren;
        else if (isPunct(k, ")")) --paren;
        else if (isPunct(k, "[")) ++bracket;
        else if (isPunct(k, "]")) --bracket;
        else if (isPunct(k, "=") && paren == 0 && bracket == 0) {
          eq = k;
          break;
        }
      }
      if (eq == kNPos)
        continue;
      size_t name = kNPos;
      for (size_t k = eq; k > start; --k)
        if (toks_[k - 1].kind == TokKind::Identifier) {
          name = k - 1;
          break;
        }
      if (name != kNPos) {
        ArrayShape inherited;
        inherited.pos = i;
        inherited.name = toks_[name].text;
        inherited.dims.push_back(it->second);
        localArrays_.push_back(inherited);
      }
    }
  }

  static std::string categoryOf(const std::string &message) {
    if (message.find("realloc") != std::string::npos)
      return "CPLUS-REALLOC";
    if (message.find("allocation") != std::string::npos ||
        message.find("malloc") != std::string::npos)
      return "CPLUS-OWNER";
    if (message.find("bounds") != std::string::npos ||
        message.find("array index") != std::string::npos ||
        message.find("out-of-bounds") != std::string::npos ||
        message.find("pointer arithmetic") != std::string::npos ||
        message.find("VLA") != std::string::npos)
      return "CPLUS-BOUNDS";
    if (message.find("borrow") != std::string::npos)
      return "CPLUS-BORROW";
    if (message.find("goto") != std::string::npos ||
        message.find("longjmp") != std::string::npos)
      return "CPLUS-RAII";
    return "CPLUS-FFI";
  }

  static std::string tagged(const std::string &message) {
    if (message.rfind("[CPLUS-", 0) == 0)
      return message;
    return "[" + categoryOf(message) + "] " + message;
  }

  void errorAt(const Token &at, const std::string &message,
               const std::string &help =
                   "use C+ managed allocations and cplus_* helpers") {
    Diag d;
    d.level = DiagLevel::Error;
    d.message = tagged(message);
    d.file = filename_;
    d.line = at.line;
    d.column = at.column;
    d.help = help;
    diags_.report(std::move(d));
  }

  /// Report a *provable* out-of-bounds access with the same dual category tag
  /// the AST safety pass emits for safe-bounds errors.  This pass runs before
  /// lowering and is the only place that can see facts such as a call-site
  /// array extent behind a pointer parameter or an `int **` alias.  Reusing
  /// the dual tag keeps those diagnostics consistent with the AST pass and
  /// with the interprocedural suite's exact-substring expectations.  `tagged`
  /// passes a message that already starts with "[CPLUS-" through verbatim.
  void errorAtSafeBounds(const Token &at, const std::string &message) {
    errorAt(at, "[CPLUS-BOUNDS] [CPLUS-SAFE-BOUNDS] " + message);
  }

  void noteAt(const Token &at, const std::string &message,
              const char *help = nullptr) {
    Diag d;
    d.level = DiagLevel::Note;
    d.message = tagged(message);
    d.file = filename_;
    d.line = at.line;
    d.column = at.column;
    if (help) {
      d.help = help;
    } else {
      d.help = "RAII is not guaranteed across non-local jumps; use structured "
               "control flow in safe C+";
    }
    diags_.report(std::move(d));
  }

  void warningAt(const Token &at, const std::string &message,
                 const char *help = nullptr) {
    Diag d;
    d.level = DiagLevel::Warning;
    d.message = tagged(message);
    d.file = filename_;
    d.line = at.line;
    d.column = at.column;
    if (help) {
      d.help = help;
    } else {
      // Legacy default: appropriate for setjmp/longjmp only.  Every other
      // warning should pass a help string describing its own root cause.
      d.help = "RAII is not guaranteed across non-local jumps; use structured "
               "control flow in safe C+";
    }
    diags_.report(std::move(d));
  }

  void report(const Token &at, long index, const std::string &name,
              size_t extent) {
    Diag d;
    d.level = DiagLevel::Error;
    d.message = tagged("out-of-bounds access: index " + std::to_string(index) +
                " reaches past array '" + name + "' of length " +
                std::to_string(extent));
    d.file = filename_;
    d.line = at.line;
    d.column = at.column;
    d.help = "use a bound of " + name + ".len or a smaller index";
    diags_.report(std::move(d));
  }

  void reportConstantIndex(const Token &at, long index,
                           const std::string &name, size_t extent) {
    Diag d;
    d.level = DiagLevel::Error;
    d.message = tagged("constant array index " + std::to_string(index) +
                       " is outside the bounds of '" + name + "'");
    d.file = filename_;
    d.line = at.line;
    d.column = at.column;
    d.help = "array contains " + std::to_string(extent) +
             " elements; valid indices are 0.." +
             std::to_string(extent - 1);
    diags_.report(std::move(d));
  }

  /// Report a negative constant index that reaches a fixed array through a
  /// tracked pointer alias.
  void reportNegativeAliasIndex(const Token &at, long index,
                                const std::string &array,
                                const std::string &ptr) {
    Diag d;
    d.level = DiagLevel::Error;
    d.message = tagged("negative array index " + std::to_string(index) +
                       " on '" + array + "' via pointer '" + ptr + "'");
    d.file = filename_;
    d.line = at.line;
    d.column = at.column;
    d.help = "array '" + array + "' has valid indices starting at 0";
    diags_.report(std::move(d));
  }

  /// Report a constant index past the extent of an array reached through a
  /// tracked pointer alias (the one-past-pointer rule).
  void reportAliasOutOfBounds(const Token &at, long index,
                              const std::string &array, size_t extent,
                              const std::string &ptr) {
    Diag d;
    d.level = DiagLevel::Error;
    d.message = tagged("out-of-bounds access: index " + std::to_string(index) +
                       " reaches past array '" + array + "' via pointer '" +
                       ptr + "'");
    d.file = filename_;
    d.line = at.line;
    d.column = at.column;
    d.help = "array contains " + std::to_string(extent) +
             " elements; valid indices are 0.." +
             std::to_string(extent - 1);
    diags_.report(std::move(d));
  }

  void collectLocalArrays() {
    static const char *const kTypes[] = {
        "int", "char", "short", "long", "float", "double", "void",
        "unsigned", "signed", "struct", "union", "enum", "size_t",
        "uint8_t", "uint16_t", "uint32_t", "uint64_t"};
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (toks_[i].kind != TokKind::Identifier || !isPunct(nextSig(i), "["))
        continue;
      size_t prev = i == 0 ? kNPos : i - 1;
      while (prev != kNPos && trivia(prev)) {
        if (prev == 0) { prev = kNPos; break; }
        --prev;
      }
      if (prev == kNPos || toks_[prev].kind != TokKind::Identifier)
        continue;
      bool type = false;
      for (const char *t : kTypes)
        if (toks_[prev].text == t) { type = true; break; }
      if (!type && !isPunct(prev, ","))
        continue;
      std::vector<size_t> dims;
      size_t cursor = nextSig(i);
      while (isPunct(cursor, "[")) {
        size_t inner = nextSig(cursor);
        long value = 0;
        if (inner >= toks_.size() || !number(toks_[inner], &value) ||
            value <= 0)
          break;
        dims.push_back(static_cast<size_t>(value));
        size_t close = match(cursor, "[", "]");
        if (close == kNPos)
          break;
        cursor = nextSig(close);
      }
      // A comma means a second declarator (`int a[4], b[8]`); walk back to
      // the shared type word so both shapes get the same element width.
      size_t typeTok = prev;
      if (isPunct(prev, ",")) {
        for (size_t k = prev; k > 0; --k) {
          size_t j = k - 1;
          if (isPunct(j, ";") || isPunct(j, "{") || isPunct(j, "}"))
            break;
          if (toks_[j].kind != TokKind::Identifier)
            continue;
          bool isType = false;
          for (const char *t : kTypes)
            if (toks_[j].text == t) { isType = true; break; }
          if (isType) { typeTok = j; break; }
        }
      }
      if (!dims.empty())
        localArrays_.push_back({i, toks_[i].text, dims,
                                enclosingScopeEnd(i),
                                typeSize(toks_[typeTok].text)});
    }
  }

  /// Closing brace of the innermost block enclosing `pos`, found by matching
  /// braces backwards. This is a scope fence for name-keyed facts: without it
  /// an inner `int a[4]` silently replaces an outer `int a[8]` after the
  /// inner block closes.
  size_t enclosingScopeEnd(size_t pos) const {
    unsigned depth = 0;
    for (size_t k = pos; k > 0; --k) {
      size_t j = k - 1;
      if (isPunct(j, "}"))
        ++depth;
      else if (isPunct(j, "{")) {
        if (depth == 0)
          return match(j, "{", "}");
        --depth;
      }
    }
    return kNPos;
  }

  bool findShape(const std::string &name, size_t pos,
                 const std::vector<size_t> **shape) const {
    // Name-keyed extent facts are collected over the whole token stream, but
    // a function parameter with the same name shadows an outer/file-scope
    // object for the entire function body.  Otherwise
    // `static int a[4]; void f(int *a){ a[9]; }` is checked against the
    // global array.  Only shapes declared at or after the parameter token
    // can describe the parameter itself (`void f(int a[8])`).
    size_t shadowDecl = kNPos;
    for (const auto &entry : funcs_) {
      const FuncSig &sig = entry.second;
      if (pos < sig.bodyOpen || pos > sig.bodyClose)
        continue;
      auto pit = sig.paramDeclPos.find(name);
      if (pit != sig.paramDeclPos.end() && pit->second <= pos &&
          (shadowDecl == kNPos || pit->second > shadowDecl))
        shadowDecl = pit->second;
    }
    for (size_t k = localArrays_.size(); k > 0; --k) {
      const ArrayShape &e = localArrays_[k - 1];
      // A declaration from a block that has already closed is dead: do not
      // let its smaller extent reject an access to the outer object.
      if (e.scopeEnd != kNPos && pos > e.scopeEnd)
        continue;
      if (shadowDecl != kNPos && e.pos < shadowDecl)
        continue; // shadowed by a parameter of the same name
      if (e.name == name && e.pos <= pos) {
        // A realloc with an unprovable new size replaces this extent; a
        // stale extent must never drive an OOB diagnostic.
        auto inv = reallocInvalidAt_.find(name);
        if (inv != reallocInvalidAt_.end())
          for (size_t at : inv->second)
            if (at > e.pos && at <= pos)
              return false;
        *shape = &e.dims;
        return true;
      }
    }
    return false;
  }

  bool findExtent(const std::string &name, size_t pos, size_t *extent) const {
    const std::vector<size_t> *dims = nullptr;
    if (!findShape(name, pos, &dims))
      return false;

    *extent = dims->front();
    return true;
  }

  /// Byte width of one element of the array behind a byte-cast alias.  The
  /// width comes from the declaration's type word; 0 means unknown, in which
  /// case a byte-unit check must stay silent instead of guessing a bound.
  size_t arrayElemBytes(const std::string &name, size_t pos) const {
    for (size_t k = localArrays_.size(); k > 0; --k) {
      const ArrayShape &e = localArrays_[k - 1];
      if (e.name != name || e.pos > pos || e.elemBytes == 0)
        continue;
      if (e.scopeEnd != kNPos && pos > e.scopeEnd)
        continue;
      return e.elemBytes;
    }
    return 0;
  }

  struct Interval {
    bool known = false;
    long lo = 0;
    long hi = 0;
  };

  static Interval constant(long v) { return {true, v, v}; }

  /// Find the *last* top-level operator in `ops`.  C's binary `+`, `-`,
  /// `*`, `/` and `%` are left-associative, so `10 - 7 + i` splits as
  /// `(10 - 7) + i`.  Splitting on the first operator instead evaluates it
  /// as `10 - (7 + i)`, which hides an out-of-bounds while-loop index.
  size_t findTopOp(size_t from, size_t to, const std::string &ops) const {
    int paren = 0, bracket = 0;
    size_t found = kNPos;
    for (size_t k = from; k < to; ++k) {
      if (isPunct(k, "(")) ++paren;
      else if (isPunct(k, ")")) --paren;
      else if (isPunct(k, "[")) ++bracket;
      else if (isPunct(k, "]")) --bracket;
      else if (paren == 0 && bracket == 0 &&
               toks_[k].kind == TokKind::Punct &&
               ops.find(toks_[k].text[0]) != std::string::npos)
        found = k;
    }
    return found;
  }

  /// Conservative interval evaluation for simple index expressions.  Anything
  /// not understood returns unknown, which suppresses the diagnostic rather
  /// than risking a false positive.
  Interval evalIndex(size_t from, size_t to, const std::string &var,
                     long vlo, long vhi) const {
    while (from < to && trivia(from))
      ++from;
    while (to > from && trivia(to - 1))
      --to;
    if (from >= to)
      return {};
    if (from + 1 == to) {
      long value = 0;
      if (number(toks_[from], &value))
        return constant(value);
      if (toks_[from].kind == TokKind::Identifier && toks_[from].text == var)
        return {true, vlo, vhi};
      return {};
    }
    if (isPunct(from, "(")) {
      size_t close = match(from, "(", ")");
      if (close == to - 1)
        return evalIndex(from + 1, close, var, vlo, vhi);
    }
    size_t op = findTopOp(from, to, "+-");
    if (op != kNPos) {
      Interval a = evalIndex(from, op, var, vlo, vhi);
      Interval b = evalIndex(op + 1, to, var, vlo, vhi);
      if (!a.known || !b.known) return {};
      if (isPunct(op, "+")) return {true, a.lo + b.lo, a.hi + b.hi};
      return {true, a.lo - b.hi, a.hi - b.lo};
    }
    op = findTopOp(from, to, "*/%");
    if (op != kNPos) {
      Interval a = evalIndex(from, op, var, vlo, vhi);
      Interval b = evalIndex(op + 1, to, var, vlo, vhi);
      if (!a.known || !b.known || b.lo != b.hi) return {};
      long d = b.lo;
      if (d == 0) return {};
      if (isPunct(op, "*")) {
        long c[] = {a.lo * d, a.hi * d};
        return {true, std::min(c[0], c[1]), std::max(c[0], c[1])};
      }
      if (isPunct(op, "/")) {
        if (d > 0) return {true, a.lo / d, a.hi / d};
        return {true, a.hi / d, a.lo / d};
      }
      if (d > 0 && a.lo >= 0) return {true, 0, d - 1};
      return {};
    }
    return {};
  }

  /// Check a subscript chain such as g[i/4][i%4] against the array's shape.
  void checkSubscriptChain(size_t nameIdx, long vlo, long vhi,
                           const std::string &var) {
    if (inUnevaluatedContext(nameIdx))
      return;
    const std::vector<size_t> *dims = nullptr;
    if (!findShape(toks_[nameIdx].text, nameIdx, &dims))
      return;
    // Skip array declarations inside the loop body (e.g. `int r[4];`).
    size_t prev = nameIdx == 0 ? kNPos : nameIdx - 1;
    while (prev != kNPos && trivia(prev)) {
      if (prev == 0) { prev = kNPos; break; }
      --prev;
    }
    size_t firstOpen = nextSig(nameIdx);
    size_t firstClose = isPunct(firstOpen, "[") ? match(firstOpen, "[", "]")
                                                 : kNPos;
    if (firstClose != kNPos) {
      size_t after = nextSig(firstClose);
      bool declTail = isPunct(after, ";") || isPunct(after, ",") ||
                      isPunct(after, "=");
      bool declHead = isPunct(prev, ",") ||
                      (prev != kNPos && toks_[prev].kind == TokKind::Identifier);
      if (declTail && declHead)
        return;
    }
    size_t cursor = firstOpen;
    for (size_t d = 0; d < dims->size(); ++d) {
      if (!isPunct(cursor, "["))
        return;
      size_t close = match(cursor, "[", "]");
      if (close == kNPos)
        return;
      Interval v = evalIndex(cursor + 1, close, var, vlo, vhi);
      if (v.known && (v.lo < 0 || v.hi >= static_cast<long>((*dims)[d])))
        reportConstantIndex(toks_[cursor], v.hi, toks_[nameIdx].text,
                            (*dims)[d]);
      cursor = nextSig(close);
    }
  }

  //===--------------------------------------------------------------------===//
  // Red-team closure: position-keyed constant facts and alias resolution.
  //
  // Rationale: the checker used to accept only literal subscripts, so any
  // laundering step (cast, field store, typedef, ternary, ++ chain, recursion)
  // hid a provably out-of-bounds index.  Every fact below is keyed by source
  // position and invalidated on the next write, so a stale fact can never
  // reject valid C.  Nothing here changes DEFAULT behaviour for unbounded
  // indices: we only report a value we can actually prove.
  //===--------------------------------------------------------------------===//

  static constexpr long kInvalidConst = LONG_MIN;

  size_t stmtEnd(size_t from) const {
    int paren = 0, bracket = 0, brace = 0;
    for (size_t k = from; k < toks_.size(); ++k) {
      if (isPunct(k, "(")) ++paren;
      else if (isPunct(k, ")")) { if (paren > 0) --paren; }
      else if (isPunct(k, "[")) ++bracket;
      else if (isPunct(k, "]")) { if (bracket > 0) --bracket; }
      else if (isPunct(k, "{")) ++brace;
      else if (isPunct(k, "}")) {
        if (brace == 0) return k;
        --brace;
      } else if ((isPunct(k, ";") || isPunct(k, ",")) && paren == 0 &&
                 bracket == 0 && brace == 0) {
        return k;
      }
    }
    return toks_.size();
  }

  void trim(size_t *from, size_t *to) const {
    while (*from < *to && trivia(*from)) ++*from;
    while (*to > *from && trivia(*to - 1)) --*to;
  }

  bool localConstAt(const std::string &name, size_t pos, long *out,
                    ConstIntType *typeOut = nullptr) const {
    if (isVolatileName(name))
      return false; // a volatile value is a runtime value, not a constant
    auto it = localConsts_.find(name);
    if (it == localConsts_.end())
      return false;
    const LocalConstFact *fact = nullptr;
    for (const auto &ev : it->second) {
      if (ev.pos > pos)
        break;
      fact = &ev;
    }
    if (!fact || !fact->valid)
      return false;
    *out = fact->value;
    if (typeOut)
      *typeOut = fact->type;
    return true;
  }

  static uint64_t constIntMask(unsigned bits) {
    return bits >= 64 ? ~static_cast<uint64_t>(0)
                      : ((static_cast<uint64_t>(1) << bits) - 1);
  }

  static int64_t constIntSigned(uint64_t value, const ConstIntType &type) {
    uint64_t v = value & constIntMask(type.bits);
    if (type.isSigned && type.bits < 64 &&
        (v & (static_cast<uint64_t>(1) << (type.bits - 1))))
      v |= ~constIntMask(type.bits);
    return static_cast<int64_t>(v);
  }

  static long constIntToLong(const ConstInt &v) {
    if (!v.known)
      return 0;
    if (v.type.isSigned)
      return static_cast<long>(constIntSigned(v.value, v.type));
    uint64_t m = v.value & constIntMask(v.type.bits);
    if (m > static_cast<uint64_t>(LONG_MAX))
      return LONG_MAX;
    return static_cast<long>(m);
  }

  static ConstIntType commonConstType(const ConstIntType &a,
                                      const ConstIntType &b) {
    ConstIntType pa = a.bits < 32 ? ConstIntType{32, true} : a;
    ConstIntType pb = b.bits < 32 ? ConstIntType{32, true} : b;
    if (pa.isSigned == pb.isSigned)
      return pa.bits >= pb.bits ? pa : pb;
    const ConstIntType u = pa.isSigned ? pb : pa;
    const ConstIntType s = pa.isSigned ? pa : pb;
    if (u.bits >= s.bits)
      return u;
    return s;
  }

  bool parseLiteralInt(const Token &t, ConstInt *out) const {
    if (t.kind != TokKind::Number)
      return false;
    std::string s = t.text;
    bool hasUnsigned = false;
    int lCount = 0;
    size_t end = s.size();
    while (end > 0) {
      char c = s[end - 1];
      if (c == 'u' || c == 'U') {
        if (hasUnsigned)
          return false;
        hasUnsigned = true;
        --end;
      } else if (c == 'l' || c == 'L') {
        if (lCount >= 2)
          return false;
        ++lCount;
        --end;
      } else {
        break;
      }
    }
    std::string digits;
    for (size_t k = 0; k < end; ++k) {
      char c = s[k];
      if (c == '\'')
        continue; // C23 digit separator
      if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
            (c >= 'A' && c <= 'F') || c == 'x' || c == 'X' || c == 'b' ||
            c == 'B'))
        return false;
      digits.push_back(c);
    }
    if (digits.empty())
      return false;
    int base = 10;
    if (digits.size() > 1 && digits[0] == '0') {
      if (digits[1] == 'x' || digits[1] == 'X')
        base = 16;
      else if (digits[1] == 'b' || digits[1] == 'B')
        base = 2;
      else
        base = 8;
    }
    errno = 0;
    char *endp = nullptr;
    unsigned long long v = std::strtoull(digits.c_str(), &endp, base);
    if (endp == digits.c_str() || *endp != '\0' || errno == ERANGE)
      return false;
    ConstIntType type;
    if (hasUnsigned) {
      type = (lCount == 0 && v <= UINT32_MAX) ? ConstIntType{32, false}
                                              : ConstIntType{64, false};
    } else if (lCount == 0) {
      if (v <= INT32_MAX) {
        type = {32, true};
      } else if (base == 10) {
        type = v <= INT64_MAX ? ConstIntType{64, true} : ConstIntType{64, false};
      } else if (v <= UINT32_MAX) {
        type = {32, false};
      } else {
        type = v <= INT64_MAX ? ConstIntType{64, true} : ConstIntType{64, false};
      }
    } else {
      type = v <= INT64_MAX ? ConstIntType{64, true} : ConstIntType{64, false};
    }
    out->known = true;
    out->type = type;
    out->value = v & constIntMask(type.bits);
    return true;
  }

  /// Integer type declared immediately before a declarator token, if any.
  /// Only scalar integer declarations are recognised; pointers and unknown
  /// typedef names yield false so the caller keeps the conservative default.
  bool declaredIntTypeBefore(size_t nameTok, ConstIntType *out) const {
    size_t k = prevSig(nameTok);
    if (k == kNPos || isPunct(k, "*"))
      return false;
    std::vector<std::string> words;
    while (k != kNPos && words.size() < 4) {
      if (toks_[k].kind != TokKind::Identifier)
        break;
      const std::string &w = toks_[k].text;
      if (w == "const" || w == "volatile" || w == "static" ||
          w == "register" || w == "extern" || w == "auto" || w == "restrict" ||
          w == "__restrict" || w == "__restrict__") {
        k = prevSig(k);
        continue;
      }
      if (!isTypeWord(w))
        break;
      if (w == "float" || w == "double" || w == "void")
        return false; // not an integer object
      words.push_back(w);
      k = prevSig(k);
    }
    if (words.empty())
      return false;
    bool isUnsigned = false, sawFixed = false;
    unsigned bits = 0;
    for (const std::string &w : words) {
      if (w == "unsigned")
        isUnsigned = true;
      else if (w == "signed")
        isUnsigned = false;
      else if (w == "char")
        bits = 8;
      else if (w == "short")
        bits = 16;
      else if (w == "long")
        bits = 64;
      else if (w == "int" || w == "float" || w == "double")
        bits = bits == 0 ? 32 : bits;
      else if (w == "_Bool")
        isUnsigned = true, bits = 8, sawFixed = true;
      else if (w == "size_t" || w == "uintptr_t" || w == "uint64_t")
        isUnsigned = true, bits = 64, sawFixed = true;
      else if (w == "ssize_t" || w == "int64_t" || w == "intptr_t")
        bits = 64, sawFixed = true;
      else if (w == "uint32_t")
        isUnsigned = true, bits = 32, sawFixed = true;
      else if (w == "int32_t")
        bits = 32, sawFixed = true;
      else if (w == "uint16_t")
        isUnsigned = true, bits = 16, sawFixed = true;
      else if (w == "int16_t")
        bits = 16, sawFixed = true;
      else if (w == "uint8_t")
        isUnsigned = true, bits = 8, sawFixed = true;
      else if (w == "int8_t")
        bits = 8, sawFixed = true;
    }
    if (bits == 0 && sawFixed)
      bits = 32;
    if (bits == 0)
      bits = 32;
    out->bits = bits;
    out->isSigned = !isUnsigned;
    return true;
  }

  /// Fold a constant expression while preserving C integer width and
  /// signedness.  Returns unknown for constructs the token pass cannot prove
  /// (including signed overflow), so no diagnostic is based on a guess.
  ConstInt evalTypedIndex(size_t from, size_t to) const {
    ConstInt unknown;
    trim(&from, &to);
    if (from >= to)
      return unknown;
    {
      size_t lastComma = kNPos;
      int paren = 0, bracket = 0;
      for (size_t k = from; k < to; ++k) {
        if (isPunct(k, "(")) ++paren;
        else if (isPunct(k, ")")) --paren;
        else if (isPunct(k, "[")) ++bracket;
        else if (isPunct(k, "]")) --bracket;
        else if (isPunct(k, ",") && paren == 0 && bracket == 0)
          lastComma = k;
      }
      if (lastComma != kNPos)
        return evalTypedIndex(lastComma + 1, to);
    }
    {
      size_t op = kNPos;
      int paren = 0, bracket = 0;
      for (size_t k = from; k < to; ++k) {
        if (isPunct(k, "(")) ++paren;
        else if (isPunct(k, ")")) --paren;
        else if (isPunct(k, "[")) ++bracket;
        else if (isPunct(k, "]")) --bracket;
        else if (paren == 0 && bracket == 0 &&
                 (isPunct(k, "+") || isPunct(k, "-")) &&
                 isBinarySign(from, k))
          op = k;
      }
      if (op != kNPos) {
        ConstInt a = evalTypedIndex(from, op);
        ConstInt b = evalTypedIndex(op + 1, to);
        if (!a.known || !b.known)
          return unknown;
        bool sub = isPunct(op, "-");
        ConstIntType ct = commonConstType(a.type, b.type);
        ConstInt r;
        r.known = true;
        r.type = ct;
        if (!ct.isSigned) {
          uint64_t m = constIntMask(ct.bits);
          uint64_t av =
              (a.type.isSigned
                   ? static_cast<uint64_t>(constIntSigned(a.value, a.type))
                   : a.value) &
              m;
          uint64_t bv =
              (b.type.isSigned
                   ? static_cast<uint64_t>(constIntSigned(b.value, b.type))
                   : b.value) &
              m;
          r.value = (sub ? av - bv : av + bv) & m;
          return r;
        }
        int64_t av = a.type.isSigned
                         ? constIntSigned(a.value, a.type)
                         : static_cast<int64_t>(a.value & constIntMask(a.type.bits));
        int64_t bv = b.type.isSigned
                         ? constIntSigned(b.value, b.type)
                         : static_cast<int64_t>(b.value & constIntMask(b.type.bits));
        __int128 sum = sub ? static_cast<__int128>(av) - bv
                           : static_cast<__int128>(av) + bv;
        __int128 lo = -((__int128)1 << (ct.bits - 1));
        __int128 hi = ((__int128)1 << (ct.bits - 1)) - 1;
        if (sum < lo || sum > hi)
          return unknown;
        r.value = static_cast<uint64_t>(sum) & constIntMask(ct.bits);
        return r;
      }
    }
    if (isPunct(from, "-") || isPunct(from, "+")) {
      ConstInt v = evalTypedIndex(from + 1, to);
      if (!v.known)
        return unknown;
      if (isPunct(from, "+"))
        return v;
      if (!v.type.isSigned) {
        v.value = (static_cast<uint64_t>(0) - v.value) &
                  constIntMask(v.type.bits);
        return v;
      }
      int64_t sv = constIntSigned(v.value, v.type);
      __int128 neg = -static_cast<__int128>(sv);
      __int128 lo = -((__int128)1 << (v.type.bits - 1));
      __int128 hi = ((__int128)1 << (v.type.bits - 1)) - 1;
      if (neg < lo || neg > hi)
        return unknown;
      v.value = static_cast<uint64_t>(neg) & constIntMask(v.type.bits);
      return v;
    }
    size_t q = kNPos;
    int paren = 0, bracket = 0;
    for (size_t k = from; k < to; ++k) {
      if (isPunct(k, "(")) ++paren;
      else if (isPunct(k, ")")) --paren;
      else if (isPunct(k, "[")) ++bracket;
      else if (isPunct(k, "]")) --bracket;
      else if (isPunct(k, "?") && paren == 0 && bracket == 0) { q = k; break; }
    }
    if (q != kNPos) {
      size_t colon = kNPos;
      paren = 0; bracket = 0;
      for (size_t k = q + 1; k < to; ++k) {
        if (isPunct(k, "(")) ++paren;
        else if (isPunct(k, ")")) --paren;
        else if (isPunct(k, "[")) ++bracket;
        else if (isPunct(k, "]")) --bracket;
        else if (isPunct(k, ":") && paren == 0 && bracket == 0) { colon = k; break; }
      }
      if (colon == kNPos)
        return unknown;
      ConstInt cond = evalTypedIndex(from, q);
      if (cond.known)
        return evalTypedIndex(constIntToLong(cond) ? q + 1 : colon + 1,
                              constIntToLong(cond) ? colon : to);
      ConstInt a = evalTypedIndex(q + 1, colon);
      ConstInt b = evalTypedIndex(colon + 1, to);
      if (!a.known || !b.known)
        return unknown;
      long av = constIntToLong(a), bv = constIntToLong(b);
      ConstInt r;
      r.known = true;
      r.type = commonConstType(a.type, b.type);
      r.value = static_cast<uint64_t>(std::max(av, bv)) &
                constIntMask(r.type.bits);
      return r;
    }
    if (isPunct(from, "(")) {
      size_t close = matchIn(from, to, "(", ")");
      if (close != kNPos) {
        size_t after = close + 1;
        while (after < to && trivia(after)) ++after;
        if (after == to)
          return evalTypedIndex(from + 1, close);
      }
    }
    if (from + 1 == to) {
      if (parseLiteralInt(toks_[from], &unknown))
        return unknown;
      if (toks_[from].kind == TokKind::Identifier) {
        long v = 0;
        ConstIntType type;
        if (localConstAt(toks_[from].text, from, &v, &type)) {
          ConstInt r;
          r.known = true;
          r.type = type;
          r.value = static_cast<uint64_t>(v) & constIntMask(type.bits);
          return r;
        }
        auto rc = returnConstants_.find(toks_[from].text);
        if (rc != returnConstants_.end()) {
          ConstInt r;
          r.known = true;
          r.type = {64, true};
          r.value = static_cast<uint64_t>(rc->second);
          return r;
        }
      }
    }
    if (toks_[from].kind == TokKind::Identifier) {
      size_t lp = nextSig(from);
      if (lp < to && isPunct(lp, "(")) {
        size_t rp = matchIn(lp, to, "(", ")");
        if (rp != kNPos) {
          bool tail = true;
          for (size_t k = rp + 1; k < to; ++k)
            if (!trivia(k)) { tail = false; break; }
          auto rc = returnConstants_.find(toks_[from].text);
          if (tail && rc != returnConstants_.end()) {
            ConstInt r;
            r.known = true;
            r.type = {64, true};
            r.value = static_cast<uint64_t>(rc->second);
            return r;
          }
        }
      }
    }
    return unknown;
  }

  /// A `+`/`-` at `k` is binary only when the preceding significant token
  /// can end an operand.  This keeps unary signs (`-1 + 9`, `1 - -2`) out of
  /// the left-associative binary split while still folding chains correctly.
  bool isBinarySign(size_t from, size_t k) const {
    if (k <= from)
      return false;
    size_t p = k;
    while (p > from && trivia(p - 1))
      --p;
    if (p == from)
      return false;
    const Token &t = toks_[p - 1];
    if (t.kind == TokKind::Number || t.kind == TokKind::Identifier ||
        t.kind == TokKind::CharLit)
      return true;
    return isPunct(p - 1, ")") || isPunct(p - 1, "]");
  }

  /// Evaluate a compile-time integer expression used as an index.  Handles
  /// literals, signs, local constant facts, `cond ? a : b` and literal-return
  /// helpers.  Unknown expressions simply return false (no diagnostic).
  bool indexExprValue(size_t from, size_t to, long *out) const {
    ConstInt v = evalTypedIndex(from, to);
    if (!v.known)
      return false;
    *out = constIntToLong(v);
    return true;
  }

  /// Wave 4 (red finding): a VLA extent that is a parameter with a single,
  /// unique call-site value folds to a static extent too (`int a[n]` in
  /// `f(int n, int i)`, called only as `f(4,9)`).  A symbol with several
  /// distinct call-site values is deliberately NOT folded: guessing one
  /// extent would risk rejecting valid calls, so the runtime guard owns it.
  bool foldExtentExpr(size_t from, size_t to, long *value) const {
    if (indexExprValue(from, to, value))
      return true;
    size_t f = from, t = to;
    trim(&f, &t);
    if (f + 1 != t || toks_[f].kind != TokKind::Identifier)
      return false;
    if (isVolatileName(toks_[f].text))
      return false;
    const std::string *fn = enclosingFunction(f);
    if (!fn)
      return false;
    auto fit = paramConstUnique_.find(*fn);
    if (fit == paramConstUnique_.end())
      return false;
    const auto &params = funcs_.at(*fn).params;
    for (size_t p = 0; p < params.size(); ++p)
      if (params[p] == toks_[f].text) {
        auto it = fit->second.find(p);
        if (it == fit->second.end())
          return false;
        *value = it->second;
        return true;
      }
    return false;
  }

  /// A VLA extent that folds to a compile-time constant is a static extent.
  /// Register it as an array shape so a provably out-of-bounds constant
  /// subscript (`int n = 4; int a[n]; a[9];`) is rejected by the same constant
  /// index check used for fixed arrays, independently of the runtime guard the
  /// rewriter emits.  This runs after collectLocalConstants() so `n` is known.
  /// Non-constant extents are skipped: the runtime guard handles those.
  void collectConstantVlaExtents() {
    static const char *const kTypes[] = {
        "int", "char", "short", "long", "float", "double", "void",
        "unsigned", "signed", "struct", "union", "enum", "size_t",
        "uint8_t", "uint16_t", "uint32_t", "uint64_t"};
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (toks_[i].kind != TokKind::Identifier)
        continue;
      size_t open = nextSig(i);
      if (!isPunct(open, "["))
        continue;
      size_t prev = prevSig(i);
      if (prev == kNPos)
        continue;
      bool declaration = false;
      for (const char *t : kTypes)
        if (toks_[prev].text == t) { declaration = true; break; }
      if (!declaration && isPunct(prev, ",")) {
        // A comma can separate declarators (`int a[4], b[N]`) but is also
        // the separator in a call argument list (`printf("...", b[3])`).
        // Walk back to a type keyword only through declarator tokens; if a
        // '(' or ';' is reached first this is an expression, not a VLA.
        // Wave 4 (false-positive hardening): a ')' must also stop the walk.
        // Without it, `f(sizeof(int), b[3])` walks back from the comma past
        // the closing ')' of sizeof(int) and mistakes `int` for a declared
        // type, registering `b` with the bogus extent 3.  A later valid
        // `x = b[5]` is then rejected even though b really has 8 elements
        // (the same class of call-argument bug as the original b[3] case).
        size_t k = prev;
        while (k != kNPos) {
          if (isPunct(k, "(") || isPunct(k, ")") || isPunct(k, ";") ||
              isPunct(k, "{") || isPunct(k, "}"))
            break;
          bool typeTok = false;
          for (const char *t : kTypes)
            if (toks_[k].text == t) { typeTok = true; break; }
          if (typeTok) { declaration = true; break; }
          k = prevSig(k);
        }
      }
      if (!declaration)
        continue;
      // Wave 4 (VLA hardening): register every dimension that folds to a
      // compile-time constant, not just a single-dimensional VLA.  A
      // multi-dimensional VLA whose extents fold (`int n=4; int a[n][n];`)
      // has just as provable an out-of-bounds constant subscript as a fixed
      // array; skipping it left `a[0][9]` silently accepted.  We only fold
      // extents that are entirely constant, and we require every bracket to
      // fold, so an unknown dimension never produces a guessed extent.
      std::vector<size_t> dims;
      size_t cursor = open;
      while (isPunct(cursor, "[")) {
        size_t close = match(cursor, "[", "]");
        if (close == kNPos || close == nextSig(cursor))
          break;
        long value = 0;
        if (!foldExtentExpr(cursor + 1, close, &value) || value <= 0)
          break;
        dims.push_back(static_cast<size_t>(value));
        cursor = nextSig(close);
      }
      if (dims.empty() || isPunct(cursor, "[")) // an extent did not fold
        continue;
      localArrays_.push_back({i, toks_[i].text, dims, enclosingScopeEnd(i)});
      constantVlaNames_.insert(toks_[i].text);
      constantVlaDeclPos_.insert(i); // precise declaration-site suppression
      // Issue #956: a variably-modified typedef (`typedef int Vec[n];`) gives
      // the alias a type, not storage.  Remember its folded extent so objects
      // declared through the alias (`Vec v;`) inherit the same bounds.
      bool isTypedef = false;
      for (size_t k = i; k > 0;) {
        size_t p = prevSig(k);
        if (p == kNPos || isPunct(p, ";") || isPunct(p, "{") ||
            isPunct(p, "}"))
          break;
        if (isIdent(p, "typedef")) {
          isTypedef = true;
          break;
        }
        k = p;
      }
      if (isTypedef)
        typedefVlas_[toks_[i].text] = {dims, i, enclosingScopeEnd(i),
                                       typeSize(toks_[prev].text)};
    }
    collectTypedefVlaAliases();
    collectTypedefVlaObjects();
    collectTypedefVlaPointerRows();
  }

  /// Resolve typedef-of-typedef names (`typedef Vec Vec2;`) to the original
  /// folded VLA shape so objects declared through the second alias inherit the
  /// same bounds (issue #961).
  void collectTypedefVlaAliases() {
    for (int round = 0; round < 8; ++round) {
      bool added = false;
      for (size_t i = 0; i < toks_.size(); ++i) {
        if (toks_[i].kind != TokKind::Identifier)
          continue;
        auto it = typedefVlas_.find(toks_[i].text);
        if (it == typedefVlas_.end() || i <= it->second.pos)
          continue;
        bool isTd = false;
        for (size_t k = i; k > 0;) {
          size_t p = prevSig(k);
          if (p == kNPos || isPunct(p, ";") || isPunct(p, "{") ||
              isPunct(p, "}"))
            break;
          if (isIdent(p, "typedef")) {
            isTd = true;
            break;
          }
          k = p;
        }
        if (!isTd)
          continue;
        const std::vector<size_t> baseDims = it->second.dims;
        const size_t baseElem = it->second.elemBytes;
        size_t scopeEnd = enclosingScopeEnd(i);
        size_t cursor = nextSig(i);
        while (cursor != kNPos) {
          int stars = 0;
          while (cursor != kNPos &&
                 (isPunct(cursor, "*") ||
                  (toks_[cursor].kind == TokKind::Identifier &&
                   (toks_[cursor].text == "const" ||
                    toks_[cursor].text == "volatile" ||
                    toks_[cursor].text == "restrict")))) {
            if (isPunct(cursor, "*"))
              ++stars;
            cursor = nextSig(cursor);
          }
          if (cursor == kNPos || toks_[cursor].kind != TokKind::Identifier)
            break;
          size_t nameTok = cursor;
          cursor = nextSig(nameTok);
          std::vector<size_t> suffix;
          bool suffixOk = true;
          while (isPunct(cursor, "[")) {
            size_t rb = match(cursor, "[", "]");
            if (rb == kNPos || rb == nextSig(cursor)) {
              suffixOk = false;
              break;
            }
            long value = 0;
            if (!foldExtentExpr(cursor + 1, rb, &value) || value <= 0) {
              suffixOk = false;
              break;
            }
            suffix.push_back(static_cast<size_t>(value));
            cursor = nextSig(rb);
          }
          if (!suffixOk)
            break;
          if (stars > 0) {
            auto pit = typedefVlaPtrTypes_.find(toks_[nameTok].text);
            bool exists = pit != typedefVlaPtrTypes_.end() &&
                          pit->second.pos == nameTok;
            if (!exists) {
              typedefVlaPtrTypes_[toks_[nameTok].text] = {
                  baseDims, nameTok, enclosingScopeEnd(nameTok), stars};
              added = true;
            }
          } else {
            std::vector<size_t> dims = suffix;
            dims.insert(dims.end(), baseDims.begin(), baseDims.end());
            bool exists = false;
            auto eit = typedefVlas_.find(toks_[nameTok].text);
            if (eit != typedefVlas_.end() && eit->second.pos == nameTok)
              exists = true;
            if (!exists) {
              typedefVlas_[toks_[nameTok].text] = {
                  dims, nameTok, enclosingScopeEnd(nameTok), baseElem};
              added = true;
            }
          }
          if (!isPunct(cursor, ","))
            break;
          cursor = nextSig(cursor);
        }
        (void)scopeEnd;
      }
      if (!added)
        break;
    }
  }

  /// Issue #956: register local objects whose declared type is a folded VLA
  /// typedef alias, so `typedef int Vec[n]; Vec v; v[9]` is bounds-checked
  /// exactly like the equivalent plain VLA `int a[n]`.
  void collectTypedefVlaObjects() {
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (toks_[i].kind != TokKind::Identifier)
        continue;
      auto it = typedefVlas_.find(toks_[i].text);
      if (it == typedefVlas_.end())
        continue;
      const TypedefVla &alias = it->second;
      if (i <= alias.pos)
        continue;
      if (alias.scopeEnd != kNPos && i > alias.scopeEnd)
        continue; // alias left scope
      size_t decl = nextSig(i);
      while (decl != kNPos && toks_[decl].kind == TokKind::Identifier &&
             (toks_[decl].text == "const" ||
              toks_[decl].text == "volatile" ||
              toks_[decl].text == "restrict"))
        decl = nextSig(decl);
      if (decl != kNPos && isPunct(decl, "*")) {
        // Pointer to the alias: `Vec *pv = &v;`.  The first subscript is a
        // pointer step; the alias shape begins at the next subscript.
        int stars = 0;
        while (isPunct(decl, "*") ||
               (toks_[decl].kind == TokKind::Identifier &&
                (toks_[decl].text == "const" ||
                 toks_[decl].text == "volatile" ||
                 toks_[decl].text == "restrict"))) {
          if (isPunct(decl, "*"))
            ++stars;
          decl = nextSig(decl);
        }
        if (decl != kNPos && toks_[decl].kind == TokKind::Identifier) {
          typedefVlaPtrs_[toks_[decl].text] = {
              alias.dims, decl, enclosingScopeEnd(decl), stars};
        }
        continue;
      }
      if (decl == kNPos || toks_[decl].kind != TokKind::Identifier)
        continue; // expression use of the alias, not an object
      size_t scopeEnd = enclosingScopeEnd(decl);
      while (decl != kNPos && toks_[decl].kind == TokKind::Identifier) {
        std::vector<size_t> dims;
        size_t cursor = nextSig(decl);
        bool objectDimsOk = true;
        while (isPunct(cursor, "[")) {
          size_t rb = match(cursor, "[", "]");
          if (rb == kNPos || rb == nextSig(cursor)) {
            objectDimsOk = false;
            break;
          }
          long value = 0;
          if (!foldExtentExpr(cursor + 1, rb, &value) || value <= 0) {
            objectDimsOk = false;
            break;
          }
          dims.push_back(static_cast<size_t>(value));
          cursor = nextSig(rb);
        }
        if (!objectDimsOk)
          break;
        dims.insert(dims.end(), alias.dims.begin(), alias.dims.end());
        localArrays_.push_back(
            {decl, toks_[decl].text, dims, scopeEnd, alias.elemBytes});
        constantVlaNames_.insert(toks_[decl].text);
        constantVlaDeclPos_.insert(decl);
        if (!isPunct(cursor, ","))
          break;
        decl = nextSig(cursor);
      }
    }
    // Variables declared through a pointer typedef (`typedef Vec *VP;`).
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (toks_[i].kind != TokKind::Identifier)
        continue;
      auto it = typedefVlaPtrTypes_.find(toks_[i].text);
      if (it == typedefVlaPtrTypes_.end())
        continue;
      const TypedefVlaPointerAlias &alias = it->second;
      if (i <= alias.pos)
        continue;
      if (alias.scopeEnd != kNPos && i > alias.scopeEnd)
        continue;
      size_t decl = nextSig(i);
      int extra = 0;
      while (decl != kNPos &&
             (isPunct(decl, "*") ||
              (toks_[decl].kind == TokKind::Identifier &&
               (toks_[decl].text == "const" ||
                toks_[decl].text == "volatile" ||
                toks_[decl].text == "restrict")))) {
        if (isPunct(decl, "*"))
          ++extra;
        decl = nextSig(decl);
      }
      if (decl != kNPos && toks_[decl].kind == TokKind::Identifier) {
        std::vector<size_t> prefix;
        size_t cursor = nextSig(decl);
        bool prefixOk = true;
        while (isPunct(cursor, "[")) {
          size_t rb = match(cursor, "[", "]");
          if (rb == kNPos || rb == nextSig(cursor)) {
            prefixOk = false;
            break;
          }
          long value = 0;
          if (!foldExtentExpr(cursor + 1, rb, &value) || value <= 0) {
            prefixOk = false;
            break;
          }
          prefix.push_back(static_cast<size_t>(value));
          cursor = nextSig(rb);
        }
        if (!prefixOk)
          continue;
        typedefVlaPtrs_[toks_[decl].text] = {
            alias.dims, decl, enclosingScopeEnd(decl),
            alias.pointerLevels + extra, prefix};
      }
    }
  }

  /// Resolve a constant row bound for a pointer-to-VLA-typedef initializer:
  /// `&v`, `(Vec *)arr`, `&v + 0`, `&arr[1]`.  Returns -1 when unknown.
  long resolveTypedefPointerRow(size_t initStart, size_t initEnd,
                                const TypedefVlaPointer &ptr,
                                long *shiftOut) const {
    *shiftOut = 0;
    size_t a = initStart, b = initEnd;
    while (a < b) {
      while (a < b && trivia(a))
        ++a;
      while (b > a && trivia(b - 1))
        --b;
      if (a < b && isPunct(a, "(")) {
        size_t rp = match(a, "(", ")");
        if (rp == kNPos || rp >= b)
          break;
        if (nextSig(rp) >= b) {
          a = nextSig(a);
          b = rp;
          continue;
        }
        a = nextSig(rp);
        continue;
      }
      break;
    }
    if (a >= b)
      return -1;
    bool addr = false;
    if (isPunct(a, "&")) {
      addr = true;
      a = nextSig(a);
    }
    if (a >= b || toks_[a].kind != TokKind::Identifier)
      return -1;
    const std::string name = toks_[a].text;
    const std::vector<size_t> *dims = nullptr;
    if (!findShape(name, a, &dims) || dims->empty())
      return -1;
    long rows = dims->size() > ptr.dims.size() ? static_cast<long>((*dims)[0]) : 1;
    size_t cursor = nextSig(a);
    long shift = 0;
    if (isPunct(cursor, "[")) {
      size_t rb = match(cursor, "[", "]");
      long idx = 0;
      if (rb == kNPos || !constantIndexAt(cursor + 1, rb, &idx))
        return -1;
      if (!addr)
        return -1;
      shift += idx;
      cursor = nextSig(rb);
    }
    if (isPunct(cursor, "+") || isPunct(cursor, "-")) {
      long amount = 0;
      if (!constantIndexAt(cursor + 1, b, &amount))
        return -1;
      shift += isPunct(cursor, "+") ? amount : -amount;
      cursor = b;
    }
    if (cursor != kNPos && cursor < b)
      return -1;
    if (rows <= 0)
      return -1;
    *shiftOut = shift;
    return rows;
  }

  void collectTypedefVlaPointerRows() {
    auto initEndAt = [&](size_t eq) {
      size_t end = toks_.size();
      int par = 0, brk = 0, brc = 0;
      for (size_t k = nextSig(eq); k < toks_.size(); ++k) {
        if (trivia(k))
          continue;
        if (isPunct(k, "(")) ++par;
        else if (isPunct(k, ")")) { if (par > 0) --par; }
        else if (isPunct(k, "[")) ++brk;
        else if (isPunct(k, "]")) { if (brk > 0) --brk; }
        else if (isPunct(k, "{")) ++brc;
        else if (isPunct(k, "}")) { if (brc > 0) --brc; }
        else if (par == 0 && brk == 0 && brc == 0 &&
                 (isPunct(k, ",") || isPunct(k, ";"))) {
          end = k;
          break;
        }
      }
      return end;
    };
    for (auto &kv : typedefVlaPtrs_) {
      const std::string name = kv.first;
      TypedefVlaPointer &ptr = kv.second;
      if (ptr.pointerLevels != 1 || !ptr.prefixDims.empty())
        continue;
      size_t declEq = nextSig(ptr.pos);
      if (isPunct(declEq, "=")) {
        size_t end = initEndAt(declEq);
        long shift = 0;
        ptr.rowBound =
            resolveTypedefPointerRow(nextSig(declEq), end, ptr, &shift);
        ptr.rowShift = shift;
      }
    }
    for (auto &kv : typedefVlaPtrs_) {
      const std::string name = kv.first;
      TypedefVlaPointer &ptr = kv.second;
      if (ptr.pointerLevels != 1 || !ptr.prefixDims.empty())
        continue;
      for (size_t k = 0; k < toks_.size(); ++k) {
        bool assign = isPunct(k, "=");
        bool add = isPunct(k, "+=");
        bool sub = isPunct(k, "-=");
        if (!assign && !add && !sub)
          continue;
        size_t lhs = prevSig(k);
        if (lhs == kNPos || toks_[lhs].kind != TokKind::Identifier ||
            toks_[lhs].text != name || lhs < ptr.pos)
          continue;
        if (ptr.scopeEnd != kNPos && k > ptr.scopeEnd)
          continue;
        if (assign) {
          size_t end = initEndAt(k);
          long shift = 0;
          long bound =
              resolveTypedefPointerRow(nextSig(k), end, ptr, &shift);
          ptr.rowChanges.push_back({k, bound});
          ptr.rowShiftChanges.push_back({k, shift});
        } else {
          size_t vtok = nextSig(k);
          if (vtok == kNPos || toks_[vtok].kind != TokKind::Number)
            continue;
          char *ep = nullptr;
          long delta = std::strtol(toks_[vtok].text.c_str(), &ep, 0);
          if (!ep || *ep != '\0')
            continue;
          if (sub)
            delta = -delta;
          ptr.rowShiftChanges.push_back(
              {k, ptr.rowShiftAt(lhs) + delta});
        }
      }
      for (size_t k = 0; k < toks_.size(); ++k) {
        bool inc = isPunct(k, "++");
        bool dec = isPunct(k, "--");
        if (!inc && !dec)
          continue;
        size_t nameTok = kNPos;
        size_t prev = prevSig(k);
        size_t next = nextSig(k);
        if (prev != kNPos && toks_[prev].kind == TokKind::Identifier)
          nameTok = prev;
        else if (next != kNPos && toks_[next].kind == TokKind::Identifier)
          nameTok = next;
        if (nameTok == kNPos || toks_[nameTok].text != name ||
            nameTok < ptr.pos)
          continue;
        if (ptr.scopeEnd != kNPos && k > ptr.scopeEnd)
          continue;
        long delta = inc ? 1 : -1;
        ptr.rowShiftChanges.push_back(
            {k, ptr.rowShiftAt(k) + delta});
      }
    }
  }

  /// Constant subscript through a pointer to a VLA typedef (`Vec *pv`):
  /// `pv[0][9]` is checked against the alias extent, and `(*pv)[9]` too.
  void checkConstantVlaPointerSubscript(size_t i) {
    if (toks_[i].kind != TokKind::Identifier)
      return;
    auto it = typedefVlaPtrs_.find(toks_[i].text);
    if (it == typedefVlaPtrs_.end())
      return;
    const TypedefVlaPointer &ptr = it->second;
    if (i <= ptr.pos)
      return;
    if (ptr.scopeEnd != kNPos && i > ptr.scopeEnd)
      return;
    if (inUnevaluatedContext(i))
      return;
    auto wrapParens = [&](size_t &es, size_t &ee) {
      for (;;) {
        size_t ps = prevSig(es), ne = nextSig(ee);
        if (ps == kNPos || ne == kNPos || !isPunct(ps, "(") ||
            !isPunct(ne, ")") || match(ps, "(", ")") != ne)
          break;
        es = ps;
        ee = ne;
      }
    };
    size_t es = i, ee = i;
    wrapParens(es, ee);
    size_t after = nextSig(ee);
    bool derefForm = false;
    size_t cursor = kNPos;
    if (isPunct(after, "[")) {
      cursor = after;
    } else {
      size_t star = prevSig(es);
      if (star != kNPos && isPunct(star, "*")) {
        es = star;
        wrapParens(es, ee);
        after = nextSig(ee);
        if (isPunct(after, "[")) {
          derefForm = true;
          cursor = after;
        }
      }
    }
    if (!isPunct(cursor, "["))
      return;
    for (size_t d = 0; d < ptr.prefixDims.size() && isPunct(cursor, "[");
         ++d) {
      size_t rb = match(cursor, "[", "]");
      if (rb == kNPos)
        return;
      long index = 0;
      if (indexExprValue(cursor + 1, rb, &index)) {
        long extent = static_cast<long>(ptr.prefixDims[d]);
        if (index < 0)
          errorAt(toks_[cursor], "negative array index " +
                                     std::to_string(index) + " on '" +
                                     toks_[i].text + "'");
        else if (index >= extent)
          reportConstantIndex(toks_[cursor], index, toks_[i].text,
                              static_cast<size_t>(extent));
      }
      cursor = nextSig(rb);
    }
    long rowBound = ptr.rowBoundAt(i);
    size_t skip = static_cast<size_t>(ptr.pointerLevels);
    if (derefForm && skip > 0)
      --skip;
    for (size_t k = 0; k < skip && isPunct(cursor, "["); ++k) {
      size_t rb = match(cursor, "[", "]");
      if (rb == kNPos)
        return;
      if (rowBound > 0 && isPunct(nextSig(rb), "[")) {
        long index = 0;
        if (indexExprValue(cursor + 1, rb, &index)) {
          long absolute = index + ptr.rowShiftAt(i);
          if (absolute < 0)
            errorAt(toks_[cursor], "negative array index " +
                                       std::to_string(absolute) + " on '" +
                                       toks_[i].text + "'");
          else if (absolute >= rowBound)
            reportConstantIndex(toks_[cursor], absolute, toks_[i].text,
                                static_cast<size_t>(rowBound));
        }
      }
      cursor = nextSig(rb);
    }
    for (size_t d = 0; d < ptr.dims.size() && isPunct(cursor, "[");
         ++d) {
      size_t rb = match(cursor, "[", "]");
      if (rb == kNPos)
        break;
      long index = 0;
      if (indexExprValue(cursor + 1, rb, &index)) {
        long extent = static_cast<long>(ptr.dims[d]);
        if (index < 0)
          errorAt(toks_[cursor], "negative array index " +
                                     std::to_string(index) + " on '" +
                                     toks_[i].text + "'");
        else if (index >= extent)
          reportConstantIndex(toks_[cursor], index, toks_[i].text,
                              static_cast<size_t>(extent));
      }
      cursor = nextSig(rb);
    }
  }
  /// Constant subscript into a VLA whose extent folded to a compile-time
  /// value.  The runtime guard emitted by the rewriter still handles the
  /// general case; this gives `check --strict` a diagnostic for the provable
  /// case without waiting for execution.
  void checkConstantVlaSubscript(size_t i) {
    if (toks_[i].kind != TokKind::Identifier ||
        !constantVlaNames_.count(toks_[i].text))
      return;
    // A struct-field extent is not reliably known in this token pass; the
    // typed AST pass still checks real member-array accesses.
    size_t memberPrev = prevSig(i);
    if (memberPrev != kNPos && (isPunct(memberPrev, ".") ||
                                isPunct(memberPrev, "->")))
      return;
    auto wrapParens = [&](size_t &es, size_t &ee) {
      for (;;) {
        size_t ps = prevSig(es), ne = nextSig(ee);
        if (ps == kNPos || ne == kNPos || !isPunct(ps, "(") ||
            !isPunct(ne, ")") || match(ps, "(", ")") != ne)
          break;
        es = ps;
        ee = ne;
      }
    };
    size_t es = i, ee = i;
    wrapParens(es, ee);
    size_t lb = nextSig(ee);
    bool addressForm = false;
    if (!isPunct(lb, "[")) {
      size_t amp = prevSig(es);
      if (amp != kNPos && isPunct(amp, "&")) {
        es = amp;
        wrapParens(es, ee);
        lb = nextSig(ee);
        addressForm = isPunct(lb, "[");
      }
    }
    if (!isPunct(lb, "["))
      return;
    if (isDeclaratorName(i))
      return; // `T e[128];` declares an extent, it does not index
    // Wave 4: suppress only the exact declaration token (recorded when the
    // extent was folded), not any name preceded by an identifier/comma.  The
    // old heuristic also skipped real accesses such as `return a[9]`, and it
    // read the declaration's count bracket as if it were an index.  `sizeof`
    // operands are unevaluated, so a constant there is not an access.
    if (constantVlaDeclPos_.count(i) || inUnevaluatedContext(i))
      return;
    const std::vector<size_t> *dims = nullptr;
    if (!findShape(toks_[i].text, i, &dims) || dims->empty())
      return;
    // Walk the whole subscript chain so a constant past the extent in a
    // non-leading dimension (`int a[n][n]; a[0][9];`) is diagnosed too.
    size_t cursor = lb;
    if (addressForm && isPunct(cursor, "[")) {
      size_t rb = match(cursor, "[", "]");
      if (rb != kNPos) {
        long index = 0;
        if (isPunct(nextSig(rb), "[") &&
            indexExprValue(cursor + 1, rb, &index) && index >= 1)
          reportConstantIndex(toks_[cursor], index, toks_[i].text, 1);
        cursor = nextSig(rb);
      }
    }
    for (size_t d = 0; d < dims->size(); ++d) {
      if (!isPunct(cursor, "["))
        break;
      size_t rb = match(cursor, "[", "]");
      if (rb == kNPos)
        break;
      long index = 0;
      if (indexExprValue(cursor + 1, rb, &index)) {
        long extent = static_cast<long>((*dims)[d]);
        if (!addressForm &&
            isOnePastAddressFormation(i, rb, index,
                                      static_cast<size_t>(extent)))
          continue;
        if (index < 0 &&
            hasNonNegativeGuard(toks_[nextSig(cursor)].text, i))
          continue;
        if (index < 0)
          errorAt(toks_[cursor], "negative array index " +
                                     std::to_string(index) + " on '" +
                                     toks_[i].text + "'");
        else if (index >= extent)
          reportConstantIndex(toks_[cursor], index, toks_[i].text,
                              static_cast<size_t>(extent));
      }
      cursor = nextSig(rb);
    }
  }

  /// Record every write to a name with the value (or "invalid").  A fact is
  /// only visible at source positions after its write and before the next.
  bool localVarTypeAt(const std::string &name, size_t pos,
                      ConstIntType *out) const {
    auto it = localVarTypes_.find(name);
    if (it == localVarTypes_.end())
      return false;
    for (size_t k = it->second.size(); k > 0; --k)
      if (it->second[k - 1].first <= pos) {
        *out = it->second[k - 1].second;
        return true;
      }
    return false;
  }

  void collectLocalConstants() {
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (toks_[i].kind != TokKind::Identifier)
        continue;
      const std::string name = toks_[i].text;
      if (isVolatileName(name))
        continue; // never record a volatile initializer as a constant fact
      size_t n = nextSig(i);
      if (isPunct(n, "=")) {
        ConstIntType declType;
        bool isDecl = declaredIntTypeBefore(i, &declType);
        if (isDecl)
          localVarTypes_[name].push_back({i, declType});
        ConstIntType varType = declType;
        bool hasVarType = isDecl || localVarTypeAt(name, i, &varType);
        size_t end = stmtEnd(nextSig(n));
        ConstInt typed = evalTypedIndex(nextSig(n), end);
        bool valid = typed.known;
        long v = 0;
        ConstIntType factType = typed.type;
        if (valid && hasVarType) {
          uint64_t bits =
              typed.type.isSigned
                  ? static_cast<uint64_t>(constIntSigned(typed.value, typed.type))
                  : typed.value;
          bits &= constIntMask(varType.bits);
          ConstInt converted;
          converted.known = true;
          converted.type = varType;
          converted.value = bits;
          v = constIntToLong(converted);
          factType = varType;
        } else if (valid) {
          v = constIntToLong(typed);
        }
        localConsts_[name].push_back({i, v, valid, factType});
        continue;
      }
      if (isPunct(n, "++") || isPunct(n, "--") || isPunct(n, "+=") ||
          isPunct(n, "-=") || isPunct(n, "*=") || isPunct(n, "/=") ||
          isPunct(n, "%=") || isPunct(prevSig(i), "&")) {
        localConsts_[name].push_back({i, 0, false, {}});
        continue;
      }
      if ((isPunct(i, "++") || isPunct(i, "--")) &&
          n < toks_.size() && toks_[n].kind == TokKind::Identifier)
        localConsts_[toks_[n].text].push_back({i, 0, false, {}});
    }
    // A function with one `return <literal>;` is a constant expression at
    // its call sites (`a[nine()]` is otherwise invisible to token analysis).
    for (const auto &entry : funcs_) {
      const FuncSig &sig = entry.second;
      long v = 0;
      int count = 0;
      bool single = true;
      for (size_t k = sig.bodyOpen; k <= sig.bodyClose; ++k) {
        if (!isIdent(k, "return"))
          continue;
        ++count;
        if (!indexExprValue(nextSig(k), stmtEnd(nextSig(k)), &v))
          single = false;
      }
      if (count == 1 && single)
        returnConstants_[entry.first] = v;
    }
  }

  /// File-scope `static` variables with a constant initializer that the TU
  /// never writes.  A translator-internal object that is never modified keeps
  /// its initial value even when declared `volatile`, so pointer-alias bounds
  /// checks can use it to prove an out-of-bounds subscript while direct array
  /// guards remain conservative for runtime-instrumented cases.
  std::map<std::string, long> staticInitConsts_;

  void collectStaticInitConstants() {
    struct Candidate {
      std::string name;
      long value;
      size_t declTok;
    };
    std::vector<Candidate> candidates;
    int depth = 0;
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (isPunct(i, "{")) { ++depth; continue; }
      if (isPunct(i, "}")) { --depth; continue; }
      if (depth != 0 || !isIdent(i, "static"))
        continue;
      size_t stop = i + 1;
      while (stop < toks_.size() && !isPunct(stop, ";")) ++stop;
      for (size_t k = i + 1; k < stop; ++k) {
        if (!isPunct(k, "="))
          continue;
        size_t nameTok = prevSig(k);
        if (nameTok == kNPos ||
            toks_[nameTok].kind != TokKind::Identifier ||
            isTypeWord(toks_[nameTok].text))
          continue;
        size_t v = nextSig(k);
        long value = 0;
        bool neg = false;
        if (v < stop && (isPunct(v, "-") || isPunct(v, "+"))) {
          neg = isPunct(v, "-");
          v = nextSig(v);
        }
        if (v >= stop || toks_[v].kind != TokKind::Number ||
            !number(toks_[v], &value))
          continue;
        candidates.push_back({toks_[nameTok].text, neg ? -value : value,
                              nameTok});
      }
    }
    for (const Candidate &c : candidates) {
      bool mutated = false;
      for (size_t k = 0; k < toks_.size() && !mutated; ++k) {
        if (k == c.declTok || toks_[k].kind != TokKind::Identifier ||
            toks_[k].text != c.name)
          continue;
        size_t n = nextSig(k);
        if (n < toks_.size() &&
            (isPunct(n, "=") || isPunct(n, "++") || isPunct(n, "--") ||
             isPunct(n, "+=") || isPunct(n, "-=") || isPunct(n, "*=") ||
             isPunct(n, "/=") || isPunct(n, "%=") || isPunct(n, "&=") ||
             isPunct(n, "|=") || isPunct(n, "^=") ||
             isPunct(n, "<<=") || isPunct(n, ">>=")))
          mutated = true;
        if (mutated)
          break;
        size_t p = prevSig(k);
        if (p != kNPos && isPunct(p, "&"))
          mutated = true; // address escapes: another pointer could write it
      }
      if (!mutated)
        staticInitConsts_[c.name] = c.value;
    }
  }

  /// Index value for a tracked aliased pointer.  Besides the ordinary constant
  /// folding this consults read-only file-scope static initializers, so a
  /// cast-laundered pointer subscript such as `p[idx]` with `static volatile
  /// int idx = 6;` is still proved out of bounds.
  bool aliasIndexAt(size_t from, size_t to, long *out) const {
    if (constantIndexAt(from, to, out))
      return true;
    size_t f = from, t = to;
    trim(&f, &t);
    if (f + 1 != t || toks_[f].kind != TokKind::Identifier)
      return false;
    auto it = staticInitConsts_.find(toks_[f].text);
    if (it == staticInitConsts_.end())
      return false;
    *out = it->second;
    return true;
  }

  /// Integer locals whose value is chosen by a conditional expression.  The
  /// ternary folds to the maximum of its constant branches (a phi value),
  /// which the host AST checker cannot reproduce.  A subscript using such a
  /// value is provably out of bounds when that maximum exceeds the base's
  /// extent.  Facts are position-keyed and invalidated exactly like the
  /// ordinary local constants, so a later write cannot leave a stale index.
  std::map<std::string, std::vector<std::pair<size_t, long>>> phiConsts_;

  bool phiConstAt(const std::string &name, size_t pos, long *out) const {
    if (isVolatileName(name))
      return false;
    auto it = phiConsts_.find(name);
    if (it == phiConsts_.end()) return false;
    long value = kInvalidConst;
    for (const auto &ev : it->second) {
      if (ev.first > pos) break;
      value = ev.second;
    }
    if (value == kInvalidConst) return false;
    *out = value;
    return true;
  }

  void collectPhiConstants() {
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (toks_[i].kind != TokKind::Identifier) continue;
      size_t eq = nextSig(i);
      if (!isPunct(eq, "=")) continue;
      size_t end = stmtEnd(nextSig(eq));
      size_t q = kNPos;
      int paren = 0, bracket = 0;
      for (size_t k = nextSig(eq); k < end; ++k) {
        if (isPunct(k, "(")) ++paren;
        else if (isPunct(k, ")")) --paren;
        else if (isPunct(k, "[")) ++bracket;
        else if (isPunct(k, "]")) --bracket;
        else if (isPunct(k, "?") && paren == 0 && bracket == 0) { q = k; break; }
      }
      if (q == kNPos) continue;
      long v = 0;
      phiConsts_[toks_[i].text].push_back(
          {i, indexExprValue(nextSig(eq), end, &v) ? v : kInvalidConst});
    }
  }

  /// `arr[cond ? -1 : i]`: an inline conditional index where any constant
  /// branch is outside the object's extent.  Even when the other branch is
  /// guarded by a loop condition, the OOB branch is reachable at compile time
  /// and must be rejected rather than trapped at runtime by the bounds guard.
  void checkTernaryIndexSubscript(size_t i) {
    if (toks_[i].kind != TokKind::Identifier) return;
    if (inUnevaluatedContext(i)) return;
    size_t lb = nextSig(i);
    if (!isPunct(lb, "[")) return;
    size_t rb = match(lb, "[", "]");
    if (rb == kNPos) return;
    size_t from = nextSig(lb), to = rb;
    size_t q = kNPos, colon = kNPos;
    int paren = 0, bracket = 0;
    for (size_t k = from; k < to; ++k) {
      if (isPunct(k, "(")) ++paren;
      else if (isPunct(k, ")")) --paren;
      else if (isPunct(k, "[")) ++bracket;
      else if (isPunct(k, "]")) --bracket;
      else if (paren == 0 && bracket == 0) {
        if (q == kNPos && isPunct(k, "?")) q = k;
        else if (q != kNPos && colon == kNPos && isPunct(k, ":")) colon = k;
      }
    }
    if (q == kNPos || colon == kNPos) return;
    const std::vector<size_t> *dims = nullptr;
    if (!findShape(toks_[i].text, i, &dims) || dims->empty()) return;
    long extent = (long)dims->front();
    // A compile-time constant condition selects exactly one arm; the other
    // arm is never evaluated and must not reject valid C such as
    // `a[0 ? 9 : 1]`.  indexExprValue already folds the selected arm.  Only
    // literal conditions qualify: a folded local is not a constant expression
    // and the both-arm rule below must still catch e.g. `f ? -1 : 0`.
    long cond = 0;
    bool literalCond = indexExprValue(from, q, &cond);
    for (size_t k = from; literalCond && k < q; ++k)
      if (toks_[k].kind == TokKind::Identifier)
        literalCond = false;
    if (literalCond) {
      long value = 0;
      if (indexExprValue(from, to, &value) &&
          (value < 0 || value >= extent))
        reportConstantIndex(toks_[q], value, toks_[i].text,
                            static_cast<size_t>(extent));
      return;
    }
    std::vector<std::pair<size_t, size_t>> branches = {
        {q + 1, colon}, {colon + 1, to}};
    for (const auto &br : branches) {
      long value = 0;
      bool found = indexExprValue(br.first, br.second, &value);
      if (!found) {
        // `-1 - i`: a negative constant followed only by subtraction of a
        // nonnegative loop induction is provably negative as well.
        size_t k = br.first;
        if (isPunct(k, "-")) {
          long neg = 0;
          ++k;
          if (k < br.second && number(toks_[k], &neg)) {
            ++k;
            bool onlyMinusVar = neg > 0;
            while (k < br.second) {
              if (!isPunct(k, "-")) { onlyMinusVar = false; break; }
              ++k;
              if (k >= br.second || toks_[k].kind != TokKind::Identifier) {
                onlyMinusVar = false; break;
              }
              ++k;
            }
            if (onlyMinusVar) {
              value = -neg;
              found = true;
            }
          }
        }
      }
      if (!found) continue;
      if (value < 0 || value >= extent) {
        reportConstantIndex(toks_[q], value, toks_[i].text,
                            static_cast<size_t>(extent));
        return;
      }
    }
  }

  /// `int i = c ? 1 : 6; p[i] = 1;` — index chosen by a phi.  Only a single
  /// identifier index with a folded phi value and a known base extent is
  /// reported; a tight guard on that index suppresses the report.
  void checkPhiIndexSubscript(size_t i) {
    if (toks_[i].kind != TokKind::Identifier) return;
    if (inUnevaluatedContext(i)) return;
    size_t lb = nextSig(i);
    if (!isPunct(lb, "[")) return;
    size_t rb = match(lb, "[", "]");
    if (rb == kNPos) return;
    size_t idx = nextSig(lb);
    if (idx + 1 != rb || toks_[idx].kind != TokKind::Identifier) return;
    long value = 0;
    if (!phiConstAt(toks_[idx].text, idx, &value)) return;
    const std::string *fn = enclosingFunction(i);
    if (!fn) return;
    long extent = 0;
    const std::vector<size_t> *dims = nullptr;
    if (findShape(toks_[i].text, i, &dims) && !dims->empty()) {
      extent = dims->front();
    } else {
      auto eit = paramExtents_.find(*fn);
      if (eit == paramExtents_.end()) return;
      const auto &params = funcs_.at(*fn).params;
      size_t pos = kNPos;
      for (size_t p = 0; p < params.size(); ++p)
        if (params[p] == toks_[i].text) { pos = p; break; }
      if (pos == kNPos) return;
      auto pit = eit->second.find(pos);
      if (pit == eit->second.end() || pit->second == 0) return;
      extent = pit->second;
    }
    if (hasUpperGuard(funcs_.at(*fn), toks_[idx].text, i, extent)) return;
    if (value < 0 || value >= extent)
      errorAtSafeBounds(toks_[lb], "array index " + std::to_string(value) +
          " chosen by conditional expression is out of bounds of '" +
          toks_[i].text + "' of length " + std::to_string(extent));
  }

  /// Strip `(Type *)` casts and fully enclosing parentheses from an
  /// initialiser so `void *v = a; int *p = (int *)v;` stays one alias chain.
  size_t stripCast(size_t from, size_t end) const {
    size_t r = from;
    for (int guard = 0; guard < 8; ++guard) {
      while (r < end && trivia(r)) ++r;
      if (!isPunct(r, "("))
        break;
      size_t close = matchIn(r, end, "(", ")");
      if (close == kNPos)
        break;
      size_t last = close;
      while (last > r + 1 && trivia(last - 1)) --last;
      bool typed = false, valid = true;
      for (size_t k = r + 1; k < last; ++k) {
        if (trivia(k))
          continue;
        if (toks_[k].kind == TokKind::Identifier) {
          if (isTypeWord(toks_[k].text) || toks_[k].text == "void")
            typed = true;
        } else if (isPunct(k, "*")) {
          typed = true;
        } else {
          valid = false;
          break;
        }
      }
      if (valid && typed) {
        r = nextSig(close);
        continue;
      }
      size_t after = nextSig(close);
      bool onlyTrivia = true;
      for (size_t k = after; k < end; ++k)
        if (!trivia(k)) { onlyTrivia = false; break; }
      if (onlyTrivia) { r = nextSig(r); continue; }
      break;
    }
    return r;
  }

  /// Innermost function whose body contains `pos`.
  const std::string *enclosingFunction(size_t pos) const {
    const std::string *best = nullptr;
    size_t bestOpen = 0;
    for (const auto &entry : funcs_) {
      const FuncSig &sig = entry.second;
      if (pos >= sig.bodyOpen && pos <= sig.bodyClose &&
          (!best || sig.bodyOpen > bestOpen)) {
        best = &entry.first;
        bestOpen = sig.bodyOpen;
      }
    }
    return best;
  }

  // --- recursion / mutual recursion ----------------------------------------

  std::map<std::string, std::set<std::string>> callGraph_;

  void collectCallGraph() {
    for (const auto &entry : funcs_) {
      const FuncSig &sig = entry.second;
      auto &out = callGraph_[entry.first];
      for (size_t k = sig.bodyOpen; k <= sig.bodyClose; ++k) {
        if (toks_[k].kind != TokKind::Identifier ||
            !funcs_.count(toks_[k].text))
          continue;
        size_t lp = nextSig(k);
        if (!isPunct(lp, "(")) continue;
        if (isPunct(prevSig(k), ".") || isPunct(prevSig(k), "->")) continue;
        out.insert(toks_[k].text);
      }
    }
  }

  bool reaches(const std::string &from, const std::string &to) const {
    std::set<std::string> seen;
    std::vector<std::string> work;
    auto it = callGraph_.find(from);
    if (it != callGraph_.end())
      for (const auto &n : it->second) work.push_back(n);
    while (!work.empty()) {
      std::string cur = work.back();
      work.pop_back();
      if (cur == to) return true;
      if (!seen.insert(cur).second) continue;
      auto jt = callGraph_.find(cur);
      if (jt == callGraph_.end()) continue;
      for (const auto &n : jt->second) work.push_back(n);
    }
    return false;
  }

  bool isRecursive(const std::string &fn) const { return reaches(fn, fn); }

  bool sameCycle(const std::string &a, const std::string &b) const {
    return a == b || (reaches(a, b) && reaches(b, a));
  }

  /// Largest constant argument supplied at a call to a recursive function.
  /// Recursive self-calls pass expressions (`i - 1`) and are skipped; the
  /// initial call from outside the cycle supplies the provable upper bound.
  std::map<std::string, std::vector<long>> recursiveMaxArg_;

  void collectRecursiveCallArgs() {
    for (const auto &entry : funcs_) {
      if (!isRecursive(entry.first))
        continue;
      size_t np = entry.second.params.size();
      std::vector<long> slots(np, kInvalidConst);
      for (size_t i = 0; i < toks_.size(); ++i) {
        if (toks_[i].kind != TokKind::Identifier ||
            toks_[i].text != entry.first)
          continue;
        size_t lp = nextSig(i);
        if (!isPunct(lp, "(")) continue;
        size_t rp = match(lp, "(", ")");
        if (rp == kNPos || isPunct(nextSig(rp), "{")) continue;
        auto args = splitArgs(lp + 1, rp);
        if (args.size() != np) continue;
        for (size_t a = 0; a < np; ++a) {
          long v = 0;
          if (indexExprValue(args[a].first, args[a].second, &v) && v > slots[a])
            slots[a] = v;
        }
      }
      recursiveMaxArg_[entry.first] = slots;
    }
  }

  /// An early-return guard such as `if (i > 5) return;` bounds the values the
  /// index parameter can take on the path that reaches the subscript, even
  /// though the recursive call itself passes an expression (`i + 1`) that is
  /// not a compile-time constant.  When that bound reaches the array extent
  /// it is itself proof that the cycle walks out of bounds, so record it as
  /// an effective maximum argument for the cycle check.  Tight guards are
  /// already suppressed by hasUpperGuard and are harmless here.
  std::map<std::string, std::vector<long>> recursiveGuardMax_;

  void collectRecursiveGuardBounds() {
    for (const auto &entry : funcs_) {
      const FuncSig &sig = entry.second;
      if (!isRecursive(entry.first) || sig.bodyClose == kNPos) continue;
      size_t np = sig.params.size();
      std::vector<long> slots(np, kInvalidConst);
      for (size_t k = sig.bodyOpen; k <= sig.bodyClose; ++k) {
        if (!isIdent(k, "if")) continue;
        size_t lp = nextSig(k);
        if (!isPunct(lp, "(")) continue;
        size_t rp = matchIn(lp, sig.bodyClose, "(", ")");
        if (rp == kNPos) continue;
        size_t var = kNPos, op = kNPos;
        for (size_t q = lp + 1; q < rp; ++q) {
          if (toks_[q].kind == TokKind::Identifier) {
            var = q;
            op = nextSig(q);
            break;
          }
        }
        if (var == kNPos || op >= rp) continue;
        long n = 0;
        size_t nv = nextSig(op);
        if (nv >= rp || !number(toks_[nv], &n)) continue;
        // Only an early-return guard bounds the path that continues to the
        // subscript (a guard around the access itself is a different shape,
        // handled by hasUpperGuard).
        size_t body = nextSig(rp);
        size_t end = isPunct(body, "{") ? matchIn(body, sig.bodyClose, "{", "}")
                                        : stmtEnd(body);
        if (end == kNPos) continue;
        bool early = false;
        for (size_t q = body; q <= end; ++q)
          if (isIdent(q, "return")) { early = true; break; }
        if (!early) continue;
        for (size_t p = 0; p < np; ++p) {
          if (sig.params[p] != toks_[var].text) continue;
          // `i > N` allows i == N; `i >= N` allows at most N - 1.
          long reach = isPunct(op, ">") ? n : n - 1;
          if (reach > slots[p]) slots[p] = reach;
          break;
        }
      }
      recursiveGuardMax_[entry.first] = slots;
    }
  }

  /// An explicit upper guard (`if (i >= E) return;` or a surrounding
  /// `if (i < E)`) makes a parameter index provably bounded, so fail-closed
  /// recursion rules must stay silent there.
  bool hasUpperGuard(const FuncSig &sig, const std::string &var, size_t at,
                     long extent) const {
    for (size_t k = sig.bodyOpen; k < at; ++k) {
      if (!isIdent(k, "if")) continue;
      size_t lp = nextSig(k);
      if (!isPunct(lp, "(")) continue;
      size_t rp = matchIn(lp, at, "(", ")");
      if (rp == kNPos) continue;
      size_t v = kNPos;
      for (size_t q = lp + 1; q < rp; ++q)
        if (toks_[q].kind == TokKind::Identifier && toks_[q].text == var) {
          v = q;
          break;
        }
      if (v == kNPos) continue;
      size_t op = nextSig(v);
      if (op >= rp) continue;
      long n = 0;
      size_t nv = nextSig(op);
      if (nv >= rp || !number(toks_[nv], &n)) continue;
      size_t body = nextSig(rp);
      size_t end = isPunct(body, "{") ? matchIn(body, at, "{", "}")
                                      : stmtEnd(body);
      bool early = false;
      // Only a guard that keeps EVERY continuing index below the extent is a
      // proof of safety.  `if (i >= N) return;` proceeds for i < N, so it
      // suffices when N <= extent; `if (i > N) return;` proceeds for i <= N,
      // so it needs N <= extent - 1.  The old `n >= extent` form wrongly
      // accepted weak guards such as `i > 5` for a 4-element array and
      // silently suppressed a real recursion overflow, so the comparison is
      // reversed here.  Tight guards used by the existing safe corpus still
      // suppress exactly as before.
      if ((isPunct(op, ">=") && n <= extent) ||
          (isPunct(op, ">") && n <= extent - 1)) {
        if (end != kNPos && end < at)
          for (size_t q = body; q <= end; ++q)
            if (isIdent(q, "return")) { early = true; break; }
      }
      if (early) return true;
      if (((isPunct(op, "<") && n <= extent) ||
           (isPunct(op, "<=") && n <= extent - 1)) &&
          end != kNPos && at > body && at < end)
        return true;
    }
    return false;
  }

  /// A parameter index into a fixed array inside a recursive cycle cannot be
  /// bounded by local analysis.  When the call site supplies a constant that
  /// already reaches the extent, the overflow is provable: reject it.  For a
  /// genuinely unknown argument only warn (DEFAULT remains permissive).
  void checkRecursiveArraySubscript(size_t i) {
    if (toks_[i].kind != TokKind::Identifier) return;
    if (inUnevaluatedContext(i)) return;
    size_t lb = nextSig(i);
    if (!isPunct(lb, "[")) return;
    const std::vector<size_t> *dims = nullptr;
    if (!findShape(toks_[i].text, i, &dims) || dims->empty()) return;
    const std::string *fn = enclosingFunction(i);
    if (!fn || !isRecursive(*fn)) return;
    const FuncSig &sig = funcs_.at(*fn);
    size_t rb = match(lb, "[", "]");
    if (rb == kNPos) return;
    size_t idxTok = kNPos;
    int parts = 0;
    for (size_t k = lb + 1; k < rb; ++k) {
      if (trivia(k)) continue;
      ++parts;
      if (toks_[k].kind == TokKind::Identifier) idxTok = k;
    }
    if (parts != 1 || idxTok == kNPos) return;
    size_t pos = kNPos;
    for (size_t p = 0; p < sig.params.size(); ++p)
      if (sig.params[p] == toks_[idxTok].text) { pos = p; break; }
    if (pos == kNPos) return;
    long extent = static_cast<long>((*dims)[0]);
    if (hasUpperGuard(sig, toks_[idxTok].text, i, extent)) return;
    long best = kInvalidConst;
    for (const auto &entry : funcs_) {
      if (!sameCycle(*fn, entry.first)) continue;
      auto it = recursiveMaxArg_.find(entry.first);
      if (it == recursiveMaxArg_.end() || pos >= it->second.size()) continue;
      if (it->second[pos] > best) best = it->second[pos];
    }
    if (best == kInvalidConst) {
      const std::string msg =
          "array index '" + toks_[idxTok].text + "' into fixed array '" +
          toks_[i].text +
          "' cannot be bounded across recursive calls; STRICT rejects "
          "unverified recursive indices";
      const char *help = "add an explicit upper-bound guard for the recursive "
                         "index or keep the index constant";
      if (strict_)
        errorAt(toks_[lb], msg, help);
      else
        warningAt(toks_[lb], msg, help);
      return;
    }
    if (best >= extent)
      errorAt(toks_[lb], "array index " + std::to_string(best) +
              " from recursive call is out of bounds of array '" +
              toks_[i].text + "' of length " + std::to_string(extent));
  }

  // --- allocation extents written through out-parameters -------------------

  std::map<std::string, std::pair<size_t, size_t>> outParamExtent_;

  bool outParamAllocCount(size_t from, size_t to, size_t *count) const {
    bool hasSizeof = false, hasStar = false;
    for (size_t k = from; k < to; ++k) {
      if (isIdent(k, "sizeof")) hasSizeof = true;
      else if (isPunct(k, "*")) hasStar = true;
    }
    if (!hasSizeof) return allocationCount(from, to, count);
    if (!hasStar) { *count = 1; return true; } // sizeof(T): one element
    return allocationCount(from, to, count);
  }

  void collectOutParamAllocations() {
    std::map<std::string, std::map<size_t, size_t>> writes;
    for (const auto &entry : funcs_) {
      const FuncSig &sig = entry.second;
      for (size_t p = 0; p < sig.params.size(); ++p) {
        if (!sig.outParam[p]) continue;
        const std::string &name = sig.params[p];
        for (size_t k = sig.bodyOpen; k <= sig.bodyClose; ++k) {
          if (!isPunct(k, "*")) continue;
          size_t id = nextSig(k);
          if (id >= toks_.size() || toks_[id].kind != TokKind::Identifier ||
              toks_[id].text != name || !isPunct(nextSig(id), "="))
            continue;
          size_t alloc = nextSig(nextSig(id));
          if (!(isIdent(alloc, "malloc") || isIdent(alloc, "calloc") ||
                isIdent(alloc, "cplus_alloc") || isIdent(alloc, "cplus_zalloc")))
            continue;
          size_t lp = nextSig(alloc);
          if (!isPunct(lp, "(")) continue;
          size_t rp = matchIn(lp, toks_.size(), "(", ")");
          if (rp == kNPos) continue;
          size_t count = 0;
          if (isIdent(alloc, "calloc")) {
            // calloc(nmemb, size): nmemb, not the sizeof argument, is the
            // element count; using 1 here would be an unsound over-approach.
            auto a = splitArgs(lp + 1, rp);
            long n = 0;
            if (a.size() >= 2 &&
                indexExprValue(a[0].first, a[0].second, &n) && n > 0)
              count = static_cast<size_t>(n);
          } else {
            outParamAllocCount(lp + 1, rp, &count);
          }
          if (count)
            writes[entry.first][p] = count;
        }
      }
    }
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (toks_[i].kind != TokKind::Identifier) continue;
      auto fit = writes.find(toks_[i].text);
      if (fit == writes.end()) continue;
      size_t lp = nextSig(i);
      if (!isPunct(lp, "(")) continue;
      size_t rp = match(lp, "(", ")");
      if (rp == kNPos || isPunct(nextSig(rp), "{")) continue;
      auto args = splitArgs(lp + 1, rp);
      for (const auto &kv : fit->second) {
        if (kv.first >= args.size()) continue;
        size_t a = args[kv.first].first, b = args[kv.first].second;
        if (!isPunct(a, "&")) continue;
        size_t name = nextSig(a);
        if (name >= b || toks_[name].kind != TokKind::Identifier) continue;
        auto &slot = outParamExtent_[toks_[name].text];
        if (slot.second && slot.second != kv.second)
          slot = {i, 0}; // conflicting extents: forget the fact
        else
          slot = {i, kv.second};
      }
    }
    // A later write or address-taken use can replace the allocation; a stale
    // extent must never reject a valid subscript.
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (toks_[i].kind != TokKind::Identifier) continue;
      auto it = outParamExtent_.find(toks_[i].text);
      if (it == outParamExtent_.end() || i <= it->second.first) continue;
      size_t n = nextSig(i);
      bool takenAtCall = isPunct(prevSig(i), "&") &&
                         (isPunct(prevSig(prevSig(i)), "(") ||
                          isPunct(prevSig(prevSig(i)), ","));
      if (isPunct(n, "=") || isPunct(n, "++") || isPunct(n, "--") ||
          isPunct(n, "+=") || isPunct(n, "-=") ||
          (isPunct(prevSig(i), "&") && !takenAtCall))
        it->second.second = 0;
    }
  }

  void checkOutParamHeapSubscript(size_t i) {
    if (inUnevaluatedContext(i)) return;
    auto it = outParamExtent_.find(toks_[i].text);
    if (it == outParamExtent_.end() || i < it->second.first ||
        it->second.second == 0)
      return;
    size_t lb = nextSig(i);
    if (!isPunct(lb, "[")) return;
    size_t rb = match(lb, "[", "]");
    if (rb == kNPos) return;
    long idx = 0;
    if (!constantIndexAt(lb + 1, rb, &idx) || idx < 0) return;
    if (static_cast<size_t>(idx) >= it->second.second)
      errorAt(toks_[lb], "array index " + std::to_string(idx) +
              " is out of bounds of heap extent '" + toks_[i].text +
              "' of " + std::to_string(it->second.second) + " elements");
  }

  //===--------------------------------------------------------------------===//
  // Wave 2 — residual spatial hardening (struct fields / derived indices).
  //
  // Rationale: the wave-1 pass tracked bare array names and literal indices.
  // The residual red findings all launder the extent through a second name:
  // a struct field written at the call site, a pointer parameter of a
  // recursive helper, or a helper's return value used as an index.  STRICT
  // check emits no runtime guards, so a subscript that is *provable* through
  // these chains must be rejected here rather than accepted and guarded
  // later.  Every rule stays silent unless the whole chain (extent + index)
  // folds to a compile-time constant; genuinely unknown indices are left to
  // the AST owner's fail-closed rule, so DEFAULT never blanket-rejects C.
  //===--------------------------------------------------------------------===//

  struct FieldShape {
    std::string name;
    size_t extent = 0;    // non-zero for a fixed-size array field
    bool pointer = false; // `T *p` (extent may arrive from its initialiser)
    std::string structTag; // non-empty for an inline `struct T field;`
  };

  struct FieldFact {
    bool valid = false;
    bool isExtent = false; // true: value is an array extent; false: an integer
    long value = 0;
    std::string array;     // array name backing a pointer field
    size_t pos = 0;        // source position from which the fact is visible
  };

  std::map<std::string, std::vector<FieldShape>> structFields_;
  std::map<std::string, std::string> typedefStruct_; // multi-level typedef chain
  std::map<std::string, std::string> varStruct_;     // object/param -> struct tag
  std::map<std::string, FieldFact> fieldFacts_;      // "object.field" -> fact
  std::map<std::string, std::map<size_t, size_t>> paramExtents_; // fn -> param -> extent

  void parseFieldShape(size_t from, size_t to, std::vector<FieldShape> *fields) {
    if (from >= to)
      return;
    bool pointer = false;
    size_t name = kNPos;
    size_t extent = 0;
    std::string structTag;
    for (size_t k = from; k < to; ++k) {
      if (isPunct(k, "*")) pointer = true;
      if (isPunct(k, "[")) {
        long v = 0;
        size_t n = nextSig(k);
        if (n < to && number(toks_[n], &v) && v > 0)
          extent = static_cast<size_t>(v);
      }
      if (isIdent(k, "struct") || isIdent(k, "union")) {
        size_t t = nextSig(k); // raw k+1 may be whitespace
        if (t < to && toks_[t].kind == TokKind::Identifier)
          structTag = toks_[t].text;
      }
      // The last identifier that is not a type word is the declarator name.
      if (toks_[k].kind == TokKind::Identifier && !isTypeWord(toks_[k].text)) {
        if (k == from && (isIdent(from, "struct") || isIdent(from, "union")))
          continue; // the tag of an inline `struct inner in;`
        if (!structTag.empty() && toks_[k].text == structTag &&
            k + 1 < to)
          continue; // the tag, not the declarator
        name = k;
      }
    }
    if (name != kNPos) {
      FieldShape f;
      f.name = toks_[name].text;
      f.pointer = pointer;
      f.extent = extent;
      f.structTag = structTag;
      fields->push_back(f);
    }
  }

  /// Read struct/union member shapes (including fixed arrays and FAMs) and
  /// multi-level `typedef struct B TB; typedef TB TC;` aliases.  A flexible
  /// array member has extent 0 here and can never produce a *provable* OOB,
  /// so it is deliberately ignored (no false positive on valid FAM code).
  void collectStructShapes() {
    for (size_t i = 0; i + 2 < toks_.size(); ++i) {
      if (!isIdent(i, "struct") && !isIdent(i, "union")) continue;
      size_t tag = nextSig(i);
      if (tag >= toks_.size() || toks_[tag].kind != TokKind::Identifier) continue;
      size_t brace = nextSig(tag);
      if (!isPunct(brace, "{")) continue;
      size_t close = match(brace, "{", "}");
      if (close == kNPos) continue;
      std::vector<FieldShape> fields;
      size_t start = nextSig(brace);
      for (size_t k = brace + 1; k <= close; ++k) {
        if (!isPunct(k, ";")) continue;
        parseFieldShape(start, k, &fields);
        start = nextSig(k);
      }
      if (!fields.empty())
        structFields_[toks_[tag].text] = fields;
    }
    for (size_t i = 0; i + 2 < toks_.size(); ++i) {
      if (!isIdent(i, "typedef")) continue;
      size_t t = nextSig(i);
      if (isIdent(t, "struct") || isIdent(t, "union")) t = nextSig(t);
      if (t >= toks_.size() || toks_[t].kind != TokKind::Identifier) continue;
      size_t alias = nextSig(t);
      while (alias < toks_.size() && isPunct(alias, "*")) alias = nextSig(alias);
      if (alias < toks_.size() && toks_[alias].kind == TokKind::Identifier &&
          !isPunct(nextSig(alias), "("))
        typedefStruct_[toks_[alias].text] = toks_[t].text;
    }
  }

  std::string resolveStructTag(std::string name) const {
    for (int guard = 0; guard < 8; ++guard) {
      auto it = typedefStruct_.find(name);
      if (it == typedefStruct_.end()) break;
      name = it->second;
    }
    return structFields_.count(name) ? name : std::string();
  }

  /// Associate object and parameter names with their struct tag.  Covers
  /// `struct B b;`, `struct B *s;` and typedef spellings on locals/params.
  void collectStructTypedVars() {
    for (size_t i = 0; i + 1 < toks_.size(); ++i) {
      if (toks_[i].kind != TokKind::Identifier) continue;
      std::string tag;
      size_t afterType = i;
      if (isIdent(i, "struct") || isIdent(i, "union")) {
        size_t t = nextSig(i);
        if (t < toks_.size() && toks_[t].kind == TokKind::Identifier) {
          tag = toks_[t].text;
          afterType = t;
        }
      } else {
        tag = resolveStructTag(toks_[i].text);
      }
      if (tag.empty() || !structFields_.count(tag)) continue;
      size_t n = nextSig(afterType);
      while (n < toks_.size() && isPunct(n, "*")) n = nextSig(n);
      if (n < toks_.size() && toks_[n].kind == TokKind::Identifier &&
          !isTypeWord(toks_[n].text))
        varStruct_[toks_[n].text] = tag;
    }
  }

  void setFieldFact(const std::string &obj, const std::string &field,
                    bool isExtent, long value, const std::string &array,
                    size_t pos) {
    FieldFact f;
    f.valid = true;
    f.isExtent = isExtent;
    f.value = value;
    f.array = array;
    f.pos = pos;
    fieldFacts_[obj + "." + field] = f;
  }

  /// Record one field's value: a pointer field initialised from a fixed array
  /// yields that array's extent; an integer field yields a folded constant.
  void recordFieldValue(const std::string &obj, const std::string &fieldName,
                        const std::vector<FieldShape> &fields, size_t from,
                        size_t to, size_t pos) {
    const FieldShape *shape = nullptr;
    for (const auto &f : fields)
      if (f.name == fieldName) { shape = &f; break; }
    if (!shape) return;
    size_t r = stripCast(from, to);
    if (shape->pointer) {
      if (r < to && toks_[r].kind == TokKind::Identifier) {
        size_t extent = 0;
        if (findExtent(toks_[r].text, r, &extent) && extent)
          setFieldFact(obj, fieldName, true, static_cast<long>(extent),
                       toks_[r].text, pos);
      }
    } else {
      long v = 0;
      if (indexExprValue(r, to, &v))
        setFieldFact(obj, fieldName, false, v, std::string(), pos);
    }
  }

  /// Call-site field initialisers: both brace form `{a, 4}` and assignment
  /// form `b.p = a; b.n = 4;` are understood, by field position/name.
  void collectFieldInitializers() {
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (toks_[i].kind != TokKind::Identifier) continue;
      const std::string obj = toks_[i].text;
      auto sit = varStruct_.find(obj);
      if (sit == varStruct_.end()) continue;
      auto fit = structFields_.find(sit->second);
      if (fit == structFields_.end()) continue;
      size_t dot = nextSig(i);
      if (isPunct(dot, ".") || isPunct(dot, "->")) {
        size_t field = nextSig(dot);
        size_t eq = field == kNPos ? kNPos : nextSig(field);
        if (field >= toks_.size() || toks_[field].kind != TokKind::Identifier ||
            !isPunct(eq, "=")) continue;
        size_t rhs = nextSig(eq);
        recordFieldValue(obj, toks_[field].text, fit->second, rhs,
                         stmtEnd(rhs), eq);
        continue;
      }
      size_t eq = nextSig(i);
      if (!isPunct(eq, "=")) continue;
      size_t brace = nextSig(eq);
      if (!isPunct(brace, "{")) continue;
      size_t close = match(brace, "{", "}");
      if (close == kNPos) continue;
      auto args = splitArgs(brace + 1, close);
      for (size_t a = 0; a < args.size() && a < fit->second.size(); ++a)
        recordFieldValue(obj, fit->second[a].name, fit->second, args[a].first,
                         args[a].second, eq);
    }
  }

  /// Copy the caller's field facts onto a struct (or struct-pointer)
  /// parameter.  Facts are function-scoped (pos 0) because the call site may
  /// appear after the callee in source order; a later write to the parameter
  /// is still handled by the existing invalidation passes.
  void propagateFieldFactsToParams() {
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (toks_[i].kind != TokKind::Identifier) continue;
      auto fit = funcs_.find(toks_[i].text);
      if (fit == funcs_.end()) continue;
      size_t lp = nextSig(i);
      if (!isPunct(lp, "(")) continue;
      size_t rp = match(lp, "(", ")");
      if (rp == kNPos || isPunct(nextSig(rp), "{")) continue;
      auto args = splitArgs(lp + 1, rp);
      const auto &params = fit->second.params;
      for (size_t p = 0; p < params.size() && p < args.size(); ++p) {
        if (!varStruct_.count(params[p])) continue;
        size_t a = args[p].first;
        if (isPunct(a, "&")) a = nextSig(a); // `wr(&s)` -> pointer param
        if (a >= args[p].second || toks_[a].kind != TokKind::Identifier) continue;
        const std::string src = toks_[a].text;
        std::vector<std::pair<std::string, FieldFact>> copies;
        for (const auto &kv : fieldFacts_) {
          size_t dot = kv.first.find('.');
          if (dot != std::string::npos && kv.first.compare(0, dot, src) == 0)
            copies.push_back({params[p] + kv.first.substr(dot), kv.second});
        }
        for (auto &kv : copies) {
          kv.second.pos = 0;
          fieldFacts_[kv.first] = kv.second;
        }
      }
    }
  }

  /// `b.p[b.n]` / `s->p[s->n]`: use the field extent (from the initialiser or
  /// the declared array shape) and the folded field index.  Only a constant
  /// index outside a known extent is reported, so valid dynamic accesses are
  /// untouched.
  void checkStructFieldSubscript(size_t i) {
    if (toks_[i].kind != TokKind::Identifier) return;
    if (inUnevaluatedContext(i)) return;
    auto sit = varStruct_.find(toks_[i].text);
    if (sit == varStruct_.end()) return;
    std::string tag = sit->second;
    std::string objPath = toks_[i].text;
    size_t cursor = nextSig(i);
    // Walk a member chain (`s.p[i]`, `o.in[1].v[3]`).  Each segment's extent
    // comes from a call-site field fact when available, otherwise from the
    // declared array shape; an unprovable index stops the walk silently.
    for (int depth = 0; depth < 6; ++depth) {
      if (!isPunct(cursor, ".") && !isPunct(cursor, "->")) return;
      size_t field = nextSig(cursor);
      if (field >= toks_.size() || toks_[field].kind != TokKind::Identifier) return;
      auto fit = structFields_.find(tag);
      if (fit == structFields_.end()) return;
      const FieldShape *shape = nullptr;
      for (const auto &f : fit->second)
        if (f.name == toks_[field].text) { shape = &f; break; }
      if (!shape) return;
      size_t after = nextSig(field);
      if (isPunct(after, "[")) {
        size_t rb = match(after, "[", "]");
        if (rb == kNPos) return;
        long extent = 0;
        auto ff = fieldFacts_.find(objPath + "." + toks_[field].text);
        if (ff != fieldFacts_.end() && ff->second.valid &&
            ff->second.isExtent && ff->second.pos <= i)
          extent = ff->second.value; // pointer field initialised from an array
        else
          extent = static_cast<long>(shape->extent); // declared array field
        if (extent > 0) {
          long index = 0;
          size_t idx = nextSig(after);
          if (idx < rb && toks_[idx].kind == TokKind::Identifier &&
              idx + 2 < rb && (isPunct(idx + 1, ".") ||
                               isPunct(idx + 1, "->")) &&
              toks_[idx + 2].kind == TokKind::Identifier) {
            auto iit = fieldFacts_.find(objPath + "." + toks_[idx + 2].text);
            if (iit != fieldFacts_.end() && iit->second.valid &&
                !iit->second.isExtent && iit->second.pos <= i)
              index = iit->second.value;
            else
              return; // index field not provable: stay silent
          } else if (!constantIndexAt(idx, rb, &index)) {
            // Wave 4 (red finding): `void w(struct S *s, int i){ s->a[i]=777; }`
            // called as `w(&s, 9)` — the field extent is known and the index
            // is bounded by the call site, so the OOB is provable.
            if (!paramIndexUpperBound(idx, rb, &index))
              return;
            const std::string *fn = enclosingFunction(i);
            if (fn) {
              bool guarded = false;
              for (size_t k = idx; k < rb; ++k)
                if (toks_[k].kind == TokKind::Identifier &&
                    hasFoldedUpperGuard(funcs_.at(*fn), toks_[k].text, i,
                                        extent))
                  guarded = true;
              if (guarded)
                return;
            }
          }
          size_t root = i;
          while (root != kNPos) {
            size_t dot = prevSig(root);
            if (dot == kNPos || !(isPunct(dot, ".") || isPunct(dot, "->")))
              break;
            size_t obj = prevSig(dot);
            root = obj;
            if (obj == kNPos || toks_[obj].kind != TokKind::Identifier)
              break;
          }
          if (index == extent && root != kNPos &&
              isAddressOfSubscriptFormation(root, rb)) {
            // `&s.a[4]` / `&p->a[4]` / `&o.in.a[4]`: forming a one-past
            // pointer is well-defined (C11 6.5.6p8), not an access (#1026).
          } else if (index < 0 || index >= extent) {
            errorAtSafeBounds(toks_[after], "out-of-bounds access: index " +
                                      std::to_string(index) +
                                      " reaches past array '" + objPath + "." +
                                      toks_[field].text + "' of length " +
                                      std::to_string(extent));
            return;
          }
        }
        after = nextSig(rb);
      }
      if ((isPunct(after, ".") || isPunct(after, "->")) &&
          !shape->structTag.empty()) {
        std::string nextTag = resolveStructTag(shape->structTag);
        if (nextTag.empty()) nextTag = shape->structTag;
        if (!structFields_.count(nextTag)) return;
        tag = nextTag;
        objPath += "." + toks_[field].text;
        cursor = after;
        continue;
      }
      return;
    }
  }

  /// Learn a pointer parameter's extent from call sites that pass a fixed
  /// array.  A small fixed point carries extents across (mutually) recursive
  /// calls, where the callee receives a caller parameter rather than a named
  /// array.  Conflicting extents are forgotten, never guessed.
  void collectParamArrayExtents() {
    for (int iter = 0; iter < 3; ++iter) {
      bool changed = false;
      for (size_t i = 0; i < toks_.size(); ++i) {
        if (toks_[i].kind != TokKind::Identifier) continue;
        auto fit = funcs_.find(toks_[i].text);
        if (fit == funcs_.end()) continue;
        size_t lp = nextSig(i);
        if (!isPunct(lp, "(")) continue;
        size_t rp = match(lp, "(", ")");
        if (rp == kNPos || isPunct(nextSig(rp), "{")) continue;
        auto args = splitArgs(lp + 1, rp);
        const auto &params = fit->second.params;
        for (size_t p = 0; p < params.size() && p < args.size(); ++p) {
          size_t a = args[p].first;
          if (isPunct(a, "&")) a = nextSig(a);
          if (a >= args[p].second || toks_[a].kind != TokKind::Identifier) continue;
          size_t extent = 0;
          if (!findExtent(toks_[a].text, a, &extent)) {
            const std::string *caller = enclosingFunction(i);
            if (!caller) continue;
            const auto &cparams = funcs_.at(*caller).params;
            for (size_t cp = 0; cp < cparams.size(); ++cp) {
              if (cparams[cp] != toks_[a].text) continue;
              auto cit = paramExtents_[*caller].find(cp);
              if (cit != paramExtents_[*caller].end()) extent = cit->second;
            }
          }
          if (!extent) continue;
          auto &slot = paramExtents_[toks_[i].text][p];
          if (slot && slot != extent) slot = 0;
          else if (!slot) { slot = extent; changed = true; }
        }
      }
      if (!changed) break;
    }
  }

  /// `rec(p, i)` with `p[i + 9]` and a constant extent arriving at a cycle
  /// entry: fold the derived index from the largest constant supplied at a
  /// cycle call site.  An explicit upper guard suppresses the report (the
  /// access is then provably bounded); no constant means no proof and hence
  /// no diagnostic here — the AST owner applies STRICT fail-closed there.
  void checkRecursivePointerParamSubscript(size_t i) {
    if (toks_[i].kind != TokKind::Identifier) return;
    if (inUnevaluatedContext(i)) return;
    size_t lb = nextSig(i);
    if (!isPunct(lb, "[")) return;
    size_t rb = match(lb, "[", "]");
    if (rb == kNPos) return;
    const std::string *fn = enclosingFunction(i);
    if (!fn || !isRecursive(*fn)) return;
    const FuncSig &sig = funcs_.at(*fn);
    size_t pos = kNPos;
    for (size_t p = 0; p < sig.params.size(); ++p)
      if (sig.params[p] == toks_[i].text) { pos = p; break; }
    if (pos == kNPos) return;
    auto eit = paramExtents_.find(*fn);
    if (eit == paramExtents_.end()) return;
    auto pit = eit->second.find(pos);
    if (pit == eit->second.end() || pit->second == 0) return;
    long extent = static_cast<long>(pit->second);

    size_t idx = nextSig(lb);
    long delta = 0;
    if (idx + 1 == rb && toks_[idx].kind == TokKind::Identifier) {
      // bare parameter index
    } else if (idx + 3 == rb && toks_[idx].kind == TokKind::Identifier &&
               (isPunct(idx + 1, "+") || isPunct(idx + 1, "-")) &&
               number(toks_[idx + 2], &delta)) {
      if (isPunct(idx + 1, "-")) delta = -delta;
    } else {
      return;
    }
    // The derived index is often a *different* parameter from the pointer
    // base (`p[i + 9]`), so resolve whichever parameter the index names.
    if (toks_[idx].kind != TokKind::Identifier) return;
    const std::string &param = toks_[idx].text;
    if (hasUpperGuard(sig, param, i, extent)) return;
    size_t argPos = kNPos;
    for (size_t p = 0; p < sig.params.size(); ++p)
      if (sig.params[p] == param) { argPos = p; break; }
    if (argPos == kNPos) return;
    long best = kInvalidConst;
    for (const auto &entry : funcs_) {
      if (!sameCycle(*fn, entry.first)) continue;
      auto rit = recursiveMaxArg_.find(entry.first);
      if (rit != recursiveMaxArg_.end() && argPos < rit->second.size() &&
          rit->second[argPos] > best)
        best = rit->second[argPos];
      // A weak early-return guard proves the index grows to its bound even
      // though the recursive call passes `i + 1` (not a constant).
      auto git = recursiveGuardMax_.find(entry.first);
      if (git != recursiveGuardMax_.end() && argPos < git->second.size() &&
          git->second[argPos] > best)
        best = git->second[argPos];
    }
    if (best == kInvalidConst) return;
    long index = best + delta;
    if (index < 0 || index >= extent)
      errorAtSafeBounds(toks_[lb], "array index " + std::to_string(index) +
                             " from recursive call is out of bounds of '" +
                             toks_[i].text + "' of extent " +
                             std::to_string(extent));
  }

  /// Values the host AST checker cannot fold: a literal-returning helper
  /// (`int i = off(); a[i]`) or a difference of two constant-offset aliases
  /// (`int d = q - p; a[d]`).  Both are provable with tokens + wave-1 facts.
  bool novelIndexValue(size_t from, size_t to, long *out) const {
    size_t r = from, e = to;
    trim(&r, &e);
    if (r >= e) return false;
    if (r + 1 < e && toks_[r].kind == TokKind::Identifier &&
        isPunct(nextSig(r), "(")) {
      auto it = returnConstants_.find(toks_[r].text);
      if (it != returnConstants_.end()) { *out = it->second; return true; }
    }
    if (e == r + 3 && toks_[r].kind == TokKind::Identifier &&
        isPunct(r + 1, "-") && toks_[r + 2].kind == TokKind::Identifier) {
      auto a = arrayPtrs_.find(toks_[r].text);
      auto b = arrayPtrs_.find(toks_[r + 2].text);
      if (a != arrayPtrs_.end() && b != arrayPtrs_.end() &&
          a->second.array == b->second.array) {
        *out = a->second.offsetAt(r) - b->second.offsetAt(r);
        return true;
      }
    }
    if (e == r + 1 && toks_[r].kind == TokKind::Identifier) {
      if (isVolatileName(toks_[r].text))
        return false; // a volatile index cannot be folded from its init
      for (size_t k = r; k > 0; --k) {
        if (!isPunct(k, "=")) continue;
        size_t lhs = prevSig(k);
        if (lhs == kNPos || toks_[lhs].kind != TokKind::Identifier ||
            toks_[lhs].text != toks_[r].text) continue;
        size_t rhs = nextSig(k);
        if (novelIndexValue(rhs, stmtEnd(rhs), out)) return true;
        break; // most recent assignment is not novel: stop looking
      }
    }
    return false;
  }

  /// True when the nearest enclosing `if` condition proves `name >= 0`
  /// before the subscript at `pos`.  A value folded from its initializer can
  /// be negative at declaration yet guarded before every use
  /// (`prev = j - 1; if (prev >= 0 && tmp[prev] == x)`); reporting -1 there
  /// rejected valid plain C (c_apps/game_2048).
  bool hasNonNegativeGuard(const std::string &name, size_t pos) const {
    size_t ifPos = kNPos;
    int braces = 0;
    for (size_t k = pos; k > 0; --k) {
      size_t p = k - 1;
      if (isPunct(p, ";"))
        break;
      // The guarded use may be inside the `if` body; allow a small number of
      // brace crossings to reach the condition, but never scan past a
      // statement boundary or into an unrelated outer scope.
      if (isPunct(p, "{") || isPunct(p, "}")) {
        if (++braces > 3)
          break;
      }
      if (isIdent(p, "if")) { ifPos = p; break; }
    }
    if (ifPos == kNPos)
      return false;
    size_t lp = nextSig(ifPos);
    if (lp == kNPos || !isPunct(lp, "("))
      return false;
    size_t rp = match(lp, "(", ")");
    if (rp == kNPos)
      return false;
    // The guarded subscript can itself be part of the `if` condition, in
    // which case rp is after `pos`; that is the common `p && a[i]` form.
    for (size_t k = nextSig(lp); k < rp; ++k) {
      if (toks_[k].kind != TokKind::Identifier || toks_[k].text != name)
        continue;
      size_t op = nextSig(k);
      if (op != kNPos && op < rp && isPunct(op, ">=")) {
        size_t z = nextSig(op);
        if (z != kNPos && z < rp && toks_[z].kind == TokKind::Number &&
            toks_[z].text == "0")
          return true;
      }
    }
    // `0 <= name` form.
    for (size_t k = nextSig(lp); k < rp; ++k) {
      if (toks_[k].kind != TokKind::Number || toks_[k].text != "0")
        continue;
      size_t op = nextSig(k);
      if (op == kNPos || op >= rp || !isPunct(op, "<="))
        continue;
      size_t n = nextSig(op);
      if (n != kNPos && n < rp && toks_[n].kind == TokKind::Identifier &&
          toks_[n].text == name)
        return true;
    }
    return false;
  }

  /// True when `nameIdx` introduces a declarator, so a following `[...]`
  /// is an array extent rather than a subscript access.
  bool isDeclaratorName(size_t nameIdx) const {
    size_t before = prevSig(nameIdx);
    if (before == kNPos)
      return false;
    if (isTypeWord(toks_[before].text) || isPunct(before, "*"))
      return true;
    if (toks_[before].kind != TokKind::Identifier)
      return false;
    static const std::set<std::string> kNotTypes = {
        "return", "if", "else", "while", "for", "do", "switch", "case",
        "sizeof", "goto", "break", "continue"};
    if (kNotTypes.count(toks_[before].text))
      return false;
    size_t before2 = prevSig(before);
    return before2 != kNPos &&
           (isPunct(before2, ";") || isPunct(before2, "{") ||
            isPunct(before2, "}") || isPunct(before2, ",") ||
            isPunct(before2, "("));
  }

  /// True when a member-array subscript `baseIdx ... rb` is the operand of
  /// `&` (`&s.a[4]`, `&p->a[4]`, `&o.in.a[4]`), which forms a legal one-past
  /// pointer instead of accessing an element.  A further subscript, member
  /// access or arithmetic on the address is not this form.
  bool isAddressOfSubscriptFormation(size_t baseIdx, size_t rb) const {
    size_t after = nextSig(rb);
    if (after < toks_.size() &&
        (isPunct(after, "[") || isPunct(after, ".") || isPunct(after, "->")))
      return false;
    size_t outerL = prevSig(baseIdx);
    size_t outerR = after;
    while (outerL != kNPos && isPunct(outerL, "(") &&
           match(outerL, "(", ")") == outerR) {
      outerR = nextSig(outerR);
      outerL = prevSig(outerL);
    }
    if (outerL == kNPos || !isPunct(outerL, "&"))
      return false;
    return !addressOfIsDereferenced(outerL, outerR);
  }

  /// True when the `&` forming a one-past pointer is itself dereferenced
  /// (`*(&a[N])`, `(&a[N])[0]`): that is an access, not pointer formation
  /// (issue #1077).
  bool addressOfIsDereferenced(size_t ampIdx, size_t outerR) const {
    size_t p = prevSig(ampIdx);
    size_t r = outerR;
    while (p != kNPos && isPunct(p, "(") && match(p, "(", ")") == r) {
      r = nextSig(r);
      p = prevSig(p);
    }
    return p != kNPos && isPunct(p, "*");
  }

  /// True when a constant index equal to the array extent is the operand of
  /// `&`, which only forms the one-past pointer (`&a[N]`) rather than
  /// accessing an element.  Only the final subscript in the chain qualifies;
  /// `&m[rows][0]` still dereferences the one-past row.
  bool isOnePastAddressFormation(size_t baseIdx, size_t rb, long index,
                                 size_t extent) const {
    if (index != static_cast<long>(extent))
      return false;
    if (isPunct(nextSig(rb), "["))
      return false;
    size_t outerL = prevSig(baseIdx);
    size_t outerR = nextSig(rb);
    while (outerL != kNPos && isPunct(outerL, "(") &&
           match(outerL, "(", ")") == outerR) {
      outerR = nextSig(outerR);
      outerL = prevSig(outerL);
    }
    if (outerR < toks_.size() && isPunct(outerR, "["))
      return false;
    if (outerL == kNPos || !isPunct(outerL, "&"))
      return false;
    return !addressOfIsDereferenced(outerL, outerR);
  }

  void checkFoldedIndexSubscript(size_t i) {
    if (toks_[i].kind != TokKind::Identifier) return;
    if (inUnevaluatedContext(i)) return;
    size_t memberPrev = prevSig(i);
    if (memberPrev != kNPos && (isPunct(memberPrev, ".") ||
                                isPunct(memberPrev, "->")))
      return;
    size_t lb = nextSig(i);
    if (!isPunct(lb, "[")) return;
    if (isDeclaratorName(i)) return; // `T e[128];` is a declaration
    size_t rb = match(lb, "[", "]");
    if (rb == kNPos) return;
    const std::vector<size_t> *dims = nullptr;
    if (!findShape(toks_[i].text, i, &dims) || dims->empty()) return;
    long index = 0;
    if (!novelIndexValue(lb + 1, rb, &index)) return;
    if (index < 0 && hasNonNegativeGuard(toks_[nextSig(lb)].text, i)) return;
    long extent = static_cast<long>(dims->front());
    if (isOnePastAddressFormation(i, rb, index, static_cast<size_t>(extent)))
      return;
    if (index < 0)
      errorAt(toks_[lb], "negative array index " + std::to_string(index) +
                             " on '" + toks_[i].text + "'");
    else if (index >= extent)
      reportConstantIndex(toks_[lb], index, toks_[i].text,
                          static_cast<size_t>(extent));
  }

  static bool isAssignOpToken(const Token &t) {
    if (t.kind != TokKind::Punct) return false;
    static const char *const kOps[] = {"=",  "+=",  "-=",  "*=",  "/=",
                                       "%=", "<<=", ">>=", "&=",  "|=", "^="};
    for (const char *op : kOps)
      if (t.text == op) return true;
    return false;
  }

  /// Multiple unsequenced modifications of one scalar in a single full
  /// expression are undefined behaviour (`i++ + ++i`, `i = i++`, ...).  The
  /// rewriter now lowers `++` to an instrumented call plus `+`, which hides
  /// the UB from clang's `-Werror=unsequenced` on the generated C, so the
  /// check must run on the ORIGINAL tokens here.  It is a proven error in
  /// both DEFAULT and STRICT, not a STRICT-only rule.
  ///
  /// Sequence points that split the scan: `;`, `{`, `}`, the comma operator,
  /// `&&`, `||` and `?:`.  A comma inside a call's argument list is NOT a
  /// sequence point (`f(i++, i++)` is UB), whereas a comma inside grouping
  /// parentheses is (`i = (i++, 5)` is fine).  Only pairs where at least one
  /// event is an increment/decrement are reported, so ambiguous forms such as
  /// `i = i = 2` are left to the host compiler rather than risking a false
  /// positive.
  void checkUnsequencedModifications() {
    struct Mod {
      std::string var;
      size_t pos;
      bool inc;
    };
    size_t start = 0;
    for (size_t end = 0; end <= toks_.size(); ++end) {
      bool boundary = end == toks_.size() || isPunct(end, ";") ||
                      isPunct(end, "{") || isPunct(end, "}");
      if (!boundary) continue;
      std::vector<Mod> mods;
      std::vector<size_t> barriers;
      std::vector<bool> callParens; // stack: is this '(' a function call?
      int bracket = 0;
      for (size_t k = start; k < end; ++k) {
        if (isPunct(k, "(")) {
          size_t p = prevSig(k);
          bool call = p != kNPos &&
                      (toks_[p].kind == TokKind::Identifier ||
                       isPunct(p, ")") || isPunct(p, "]"));
          callParens.push_back(call);
        } else if (isPunct(k, ")") && !callParens.empty()) {
          callParens.pop_back();
        } else if (isPunct(k, "[")) {
          ++bracket;
        } else if (isPunct(k, "]")) {
          if (bracket > 0) --bracket;
        } else if (isPunct(k, ",") || isPunct(k, "&&") || isPunct(k, "||") ||
                   isPunct(k, "?") || isPunct(k, ":")) {
          bool plain = bracket == 0;
          for (bool call : callParens)
            if (call) { plain = false; break; }
          if (plain) barriers.push_back(k);
        }

        if (toks_[k].kind == TokKind::Identifier &&
            !isTypeWord(toks_[k].text)) {
          size_t p = prevSig(k);
          bool member = isPunct(p, ".") || isPunct(p, "->");
          if (!member) {
            size_t n = nextSig(k);
            if (n < end && (isPunct(n, "++") || isPunct(n, "--")))
              mods.push_back({toks_[k].text, k, true});
            else if (n < end && isAssignOpToken(toks_[n]) &&
                     !isPunct(p, "*")) {
              // The write happens after the RHS is evaluated, so anchor it at
              // the end of the full expression.  `i = (i++, 5)` then has the
              // comma operator between the increment and the write and stays
              // accepted, while `i = i++` has no barrier and is still caught.
              size_t afterRhs = stmtEnd(nextSig(n));
              mods.push_back({toks_[k].text,
                              afterRhs < end ? afterRhs : end, false});
            }
          }
        }
        if ((isPunct(k, "++") || isPunct(k, "--")) && k < end) {
          size_t id = nextSig(k);
          if (id < end && toks_[id].kind == TokKind::Identifier &&
              !isTypeWord(toks_[id].text) &&
              !isPunct(prevSig(id), ".") && !isPunct(prevSig(id), "->"))
            mods.push_back({toks_[id].text, k, true});
        }
      }
      for (size_t a = 0; a < mods.size(); ++a)
        for (size_t b = a + 1; b < mods.size(); ++b) {
          if (mods[a].var != mods[b].var ||
              (!mods[a].inc && !mods[b].inc))
            continue;
          size_t lo = mods[a].pos, hi = mods[b].pos;
          if (lo > hi) std::swap(lo, hi);
          bool separated = false;
          for (size_t q : barriers)
            if (q > lo && q < hi) { separated = true; break; }
          if (!separated) {
            errorAt(toks_[mods[a].pos],
                    "multiple unsequenced modifications to '" + mods[a].var +
                        "' in one expression");
            a = mods.size(); // one diagnostic per full expression
            break;
          }
        }
      start = end + 1;
    }
  }

  /// `* (Type *) &x` type punning is undefined under strict aliasing (except
  /// for character types, which C explicitly allows).
  void checkTypePun(size_t i) {
    if (!isPunct(i, "*"))
      return;
    size_t lp = nextSig(i);
    if (!isPunct(lp, "("))
      return;
    size_t typeIdx = nextSig(lp);
    if (typeIdx >= toks_.size() ||
        toks_[typeIdx].kind != TokKind::Identifier)
      return;
    const std::string &type = toks_[typeIdx].text;
    if (type == "char" || type == "signed" || type == "unsigned" ||
        type == "void")
      return;
    size_t star = nextSig(typeIdx);
    size_t rp = nextSig(star);
    size_t amp = nextSig(rp);
    if (isPunct(star, "*") && isPunct(rp, ")") && isPunct(amp, "&"))
      errorAt(toks_[i],
              "type-punned dereference violates strict aliasing; use memcpy");
  }

  std::string allocatorName(size_t i) const {
    if (i >= toks_.size())
      return std::string();
    if (isPunct(i, "(")) {
      size_t rp = match(i, "(", ")");
      if (rp == kNPos)
        return std::string();
      i = nextSig(rp);
    }
    if (i < toks_.size() && toks_[i].kind == TokKind::Identifier)
      return toks_[i].text;
    return std::string();
  }

  bool isAllocator(const std::string &name) const {
    return name == "cplus_alloc" || name == "cplus_zalloc" ||
           name == "cplus_realloc" || name == "cplus_new" ||
           name == "cplus_new_array" || name == "malloc" ||
           name == "calloc";
  }

  bool isForkCall(size_t i, size_t *lp) const {
    if (!isIdent(i, "fork") || inDirectiveLine(i))
      return false;
    size_t open = nextSig(i);
    if (!isPunct(open, "("))
      return false;
    size_t rp = match(open, "(", ")");
    if (rp == kNPos || isPunct(nextSig(rp), "{"))
      return false;
    *lp = open;
    return true;
  }

  /// Does `name` start a thread directly, or through a helper it calls?
  /// Used only to decide whether a `fork()` site can already be concurrent
  /// with a thread created earlier in the same call chain.
  bool functionSpawnsThread(const std::string &name,
                            std::set<std::string> *seen = nullptr) const {
    auto it = funcs_.find(name);
    if (it == funcs_.end())
      return false;
    std::set<std::string> local;
    if (!seen)
      seen = &local;
    if (!seen->insert(name).second)
      return false;
    const FuncSig &sig = it->second;
    for (size_t k = sig.bodyOpen; k <= sig.bodyClose; ++k) {
      size_t lp = kNPos;
      if (threadSpawnCall(k, &lp))
        return true;
      if (toks_[k].kind != TokKind::Identifier || !funcs_.count(toks_[k].text) ||
          !isPunct(nextSig(k), "("))
        continue;
      if (functionSpawnsThread(toks_[k].text, seen))
        return true;
    }
    return false;
  }

  /// `main(void)` has no parameters and is therefore not in funcs_.  Locate
  /// its body directly so fork/spawn order inside it can still be checked.
  bool inMainBody(size_t pos) const {
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (!isIdent(i, "main"))
        continue;
      size_t lp = nextSig(i);
      if (!isPunct(lp, "("))
        continue;
      size_t rp = match(lp, "(", ")");
      if (rp == kNPos || !isPunct(nextSig(rp), "{"))
        continue;
      size_t open = nextSig(rp);
      size_t close = match(open, "{", "}");
      if (close != kNPos && pos >= open && pos <= close)
        return true;
    }
    return false;
  }

  /// A fork is only dangerous when a thread has *already* been started on the
  /// path that reaches it.  A whole-file token presence scan also rejects the
  /// safe `fork(); pthread_create();` order, which contradicts the diagnostic
  /// itself.
  void checkForkThreads() {
    std::vector<SpawnSite> spawns = collectThreadSpawns();
    if (spawns.empty())
      return;
    std::set<std::string> workers;
    for (const auto &site : spawns)
      if (!site.entry.empty())
        workers.insert(site.entry);

    const char *msg = "fork() in a multi-threaded process can deadlock; "
                      "use posix_spawn or fork before creating threads";
    for (size_t i = 0; i < toks_.size(); ++i) {
      size_t lp = kNPos;
      if (!isForkCall(i, &lp))
        continue;
      const std::string *host = enclosingFunction(i);
      // A worker/post-thread helper runs concurrently with its creator by
      // construction, regardless of the textual order of the two definitions.
      if (host && workers.count(*host)) {
        errorAt(toks_[i], msg);
        continue;
      }
      bool started = false;
      // Spawns earlier in main(), which collectFunctions() does not record
      // when its parameter list is empty.
      if (!host && inMainBody(i)) {
        for (const auto &site : spawns) {
          if (site.pos < i && inMainBody(site.pos)) {
            started = true;
            break;
          }
        }
      }
      // Spawns earlier in the same function (directly or through a helper).
      if (host) {
        auto it = funcs_.find(*host);
        if (it != funcs_.end()) {
          const FuncSig &sig = it->second;
          for (size_t k = sig.bodyOpen; k < i; ++k) {
            size_t call = kNPos;
            if (threadSpawnCall(k, &call)) {
              started = true;
              break;
            }
            if (toks_[k].kind == TokKind::Identifier &&
                toks_[k].text != *host && funcs_.count(toks_[k].text) &&
                isPunct(nextSig(k), "(") &&
                functionSpawnsThread(toks_[k].text)) {
              started = true;
              break;
            }
          }
        }
      }
      // A caller that started a thread and then calls a fork helper.
      if (!started && host) {
        for (const auto &entry : funcs_) {
          const FuncSig &caller = entry.second;
          for (size_t k = caller.bodyOpen; k <= caller.bodyClose && !started; ++k) {
            if (!isIdent(k, host->c_str()) || !isPunct(nextSig(k), "("))
              continue;
            for (size_t before = caller.bodyOpen; before < k; ++before) {
              size_t call = kNPos;
              if (threadSpawnCall(before, &call)) {
                started = true;
                break;
              }
            }
          }
          if (started)
            break;
        }
      }
      if (started)
        errorAt(toks_[i], msg);
    }
  }

  /// Two `restrict`-qualified parameters of the same call must not refer to
  /// overlapping objects.  Only the parameters the function itself declares
  /// as `restrict` matter: an unrelated function elsewhere in the translation
  /// unit must not turn every call into an error.
  void checkRestrictAliasing() {
    for (const auto &entry : funcs_) {
      const FuncSig &sig = entry.second;
      bool anyRestrict = false;
      for (bool restricted : sig.restrictParam)
        if (restricted)
          anyRestrict = true;
      if (!anyRestrict)
        continue;
      for (size_t i = 0; i < toks_.size(); ++i) {
        if (toks_[i].kind != TokKind::Identifier ||
            toks_[i].text != entry.first)
          continue;
        size_t lp = nextSig(i);
        if (!isPunct(lp, "("))
          continue;
        size_t rp = match(lp, "(", ")");
        if (rp == kNPos || isPunct(nextSig(rp), "{"))
          continue; // the definition itself, not a call
        auto args = splitArgs(lp + 1, rp);
        size_t count = args.size() < sig.restrictParam.size()
                           ? args.size()
                           : sig.restrictParam.size();
        for (size_t a = 0; a < count; ++a) {
          for (size_t b = a + 1; b < count; ++b) {
            // At least one of the two must be restrict-qualified; a pair of
            // unrestricted parameters may legitimately alias.
            if (!sig.restrictParam[a] && !sig.restrictParam[b])
              continue;
            std::string lhs = baseName(args[a].first, args[a].second);
            std::string rhs = baseName(args[b].first, args[b].second);
            if (!lhs.empty() && lhs == rhs)
              errorAt(toks_[i], "call passes overlapping pointers to restrict "
                                "parameters");
          }
        }
      }
    }
  }

  void checkFflushStdin(size_t i) {
    if (!isIdent(i, "fflush")) return;
    size_t lp = nextSig(i);
    size_t arg = nextSig(lp);
    if (isIdent(arg, "stdin"))
      errorAt(toks_[i], "fflush(stdin) is undefined; discard input explicitly");
  }

  /// C99 variable-length arrays used to be rejected outright here.  They are
  /// now *lowered* by the Safe-mode rewriter (instrumentDynamicArrayBounds in
  /// CPlusRewriter.cpp) to a `cplus_alloc_array`/`cplus_release` pair with the
  /// same identifier, so the stack allocation is bounded and deterministically
  /// released.  This pass runs only in Safe mode (see lowerUnit), i.e. exactly
  /// where that lowering is active; LEGACY mode never calls it and therefore
  /// keeps emitting the original plain-C VLA verbatim.  Keep the recognition
  /// former recognition logic (constant-expression exclusions) lived here; it
  /// is intentionally gone because there is nothing left to diagnose.
  /// Rejecting here would undo the lowering and break ordinary C99 code for no
  /// safety benefit.  VLA-*derived* misuse is still caught by the
  /// other checks -- in particular checkVlaSizeof() below rejects a side
  /// effect evaluated by `sizeof` on a VLA type.
  void checkVla(size_t) {
    return;
  }

  /// A local VLA declaration in the shape the rewriter lowers (a non-constant
  /// extent).  VLA storage is owned by the declaring frame (or, after Safe
  /// lowering, released at frame exit), so a pointer into it must not leave
  /// the frame.
  bool isVlaDeclarator(size_t nameIdx) const {
    if (toks_[nameIdx].kind != TokKind::Identifier)
      return false;
    size_t lb = nextSig(nameIdx);
    if (!isPunct(lb, "["))
      return false;
    size_t rb = match(lb, "[", "]");
    if (rb == kNPos || rb == nextSig(lb))
      return false;
    size_t before = prevSig(nameIdx);
    if (before == kNPos)
      return false;
    bool decl = false;
    if (isTypeWord(toks_[before].text) || isPunct(before, "*"))
      decl = true;
    if (!decl && isPunct(before, ",")) {
      int paren = 0;
      for (size_t k = 0; k < before; ++k) {
        if (isPunct(k, "(")) ++paren;
        else if (isPunct(k, ")")) --paren;
      }
      if (paren == 0) {
        for (size_t k = before; k > 0; --k) {
          size_t j = k - 1;
          if (isPunct(j, ";") || isPunct(j, "{") || isPunct(j, "}"))
            break;
          if (toks_[j].kind == TokKind::Identifier &&
              isTypeWord(toks_[j].text)) {
            decl = true;
            break;
          }
        }
      }
    }
    if (!decl)
      return false;
    // Mirror isDynamicVlaExtent: numeric, call-like and ALL-CAPS macro
    // extents are ordinary arrays, not lowered VLAs.
    size_t inner = nextSig(lb);
    if (inner >= rb)
      return false;
    if (toks_[inner].kind == TokKind::Number)
      return false;
    if (toks_[inner].kind == TokKind::Identifier) {
      if (isPunct(nextSig(inner), "("))
        return false;
      bool macroLike = true;
      for (char c : toks_[inner].text)
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'))
          macroLike = false;
      if (macroLike)
        return false;
    }
    return true;
  }

  /// Reject returning or storing a pointer/alias into local VLA storage.  The
  /// VLA lowering rewrites the array into a released allocation, so any
  /// pointer that outlives the function (return, global, out-parameter or
  /// struct field) becomes a dangling pointer.  Both DEFAULT and STRICT run
  /// this pass before lowering.
  void checkVlaLifetimeEscapes() {
    if (funcs_.empty())
      return;
    collectGlobals();
    std::set<std::string> globalNames;
    {
      int depth = 0;
      for (size_t i = 0; i < toks_.size(); ++i) {
        if (isPunct(i, "{")) { ++depth; continue; }
        if (isPunct(i, "}")) { --depth; continue; }
        if (depth != 0 || toks_[i].kind != TokKind::Identifier)
          continue;
        size_t n = nextSig(i);
        if (n < toks_.size() && isPunct(n, "("))
          continue; // function declaration/definition
        globalNames.insert(toks_[i].text);
      }
    }
    struct VlaDecl {
      std::string name;
      size_t pos;
      size_t scopeEnd;
    };
    struct AliasFact {
      std::string root; // empty means "not VLA-derived"
      size_t pos;
      size_t scopeEnd;
    };

    for (const auto &fn : funcs_) {
      const FuncSig &sig = fn.second;
      if (sig.bodyOpen == kNPos || sig.bodyClose == kNPos ||
          sig.bodyClose <= sig.bodyOpen)
        continue;
      std::vector<VlaDecl> vlaDecls;
      std::map<std::string, std::vector<AliasFact>> aliases;

      auto vlaRootAt = [&](const std::string &name, size_t pos) -> std::string {
        for (size_t k = vlaDecls.size(); k > 0; --k) {
          const VlaDecl &d = vlaDecls[k - 1];
          if (d.name == name && d.pos < pos &&
              (d.scopeEnd == kNPos || pos <= d.scopeEnd))
            return d.name;
        }
        auto it = aliases.find(name);
        if (it == aliases.end())
          return std::string();
        for (size_t k = it->second.size(); k > 0; --k) {
          const AliasFact &f = it->second[k - 1];
          if (f.pos < pos && (f.scopeEnd == kNPos || pos <= f.scopeEnd))
            return f.root;
        }
        return std::string();
      };

      std::function<std::string(size_t, size_t, size_t)> rootOf =
          [&](size_t from, size_t to, size_t pos) -> std::string {
        auto trimRange = [&](size_t &f, size_t &t) {
          while (f < t && trivia(f)) ++f;
          while (t > f && trivia(t - 1)) --t;
        };
        trimRange(from, to);
        if (from >= to)
          return std::string();
        // Strip leading type casts `(T *)` / `(void *)`.
        for (int guard = 0; guard < 8; ++guard) {
          trimRange(from, to);
          if (from >= to || !isPunct(from, "("))
            break;
          size_t close = matchIn(from, to, "(", ")");
          if (close == kNPos)
            break;
          bool typey = false, valid = true;
          for (size_t k = from + 1; k < close; ++k) {
            if (trivia(k)) continue;
            if (toks_[k].kind == TokKind::Identifier) {
              if (isTypeWord(toks_[k].text) || toks_[k].text == "void")
                typey = true;
              else if (k + 1 < close && isPunct(nextSig(k), "*"))
                typey = true; // typedef pointer cast
              else { valid = false; break; }
            } else if (isPunct(k, "*")) {
              typey = true;
            } else {
              valid = false;
              break;
            }
          }
          if (!(valid && typey))
            break;
          from = nextSig(close);
        }
        trimRange(from, to);
        if (from >= to)
          return std::string();
        // Fully enclosing parentheses.
        if (isPunct(from, "(") && matchIn(from, to, "(", ")") == to - 1)
          return rootOf(from + 1, to - 1, pos);
        // Top-level comma: the value is the last operand.
        {
          size_t lastComma = kNPos;
          int par = 0, brk = 0, brc = 0;
          for (size_t k = from; k < to; ++k) {
            if (isPunct(k, "(")) ++par;
            else if (isPunct(k, ")")) --par;
            else if (isPunct(k, "[")) ++brk;
            else if (isPunct(k, "]")) --brk;
            else if (isPunct(k, "{")) ++brc;
            else if (isPunct(k, "}")) --brc;
            else if (isPunct(k, ",") && par == 0 && brk == 0 && brc == 0)
              lastComma = k;
          }
          if (lastComma != kNPos)
            return rootOf(lastComma + 1, to, pos);
        }
        // Conditional expression: either arm may carry the pointer.
        {
          size_t q = kNPos, colon = kNPos;
          int par = 0, brk = 0, brc = 0, nest = 0;
          for (size_t k = from; k < to; ++k) {
            if (isPunct(k, "(")) ++par;
            else if (isPunct(k, ")")) --par;
            else if (isPunct(k, "[")) ++brk;
            else if (isPunct(k, "]")) --brk;
            else if (isPunct(k, "{")) ++brc;
            else if (isPunct(k, "}")) --brc;
            else if (par == 0 && brk == 0 && brc == 0 && isPunct(k, "?")) {
              if (nest == 0) q = k;
              ++nest;
            } else if (par == 0 && brk == 0 && brc == 0 &&
                       isPunct(k, ":")) {
              if (nest == 1) {
                colon = k;
                break;
              }
              if (nest > 0) --nest;
            }
          }
          if (q != kNPos && colon != kNPos) {
            std::string a = rootOf(q + 1, colon, pos);
            if (!a.empty())
              return a;
            return rootOf(colon + 1, to, pos);
          }
        }
        // `&expr`: address-of any VLA or alias operand.
        if (isPunct(from, "&")) {
          for (size_t k = from + 1; k < to; ++k) {
            if (toks_[k].kind != TokKind::Identifier)
              continue;
            if (isTypeWord(toks_[k].text) || toks_[k].text == "sizeof")
              continue;
            std::string r = vlaRootAt(toks_[k].text, pos);
            if (!r.empty())
              return r;
          }
          return std::string();
        }
        // Top-level additive expression: pointer arithmetic stays a pointer.
        {
          size_t op = kNPos;
          int par = 0, brk = 0, brc = 0;
          for (size_t k = from; k < to; ++k) {
            if (isPunct(k, "(")) ++par;
            else if (isPunct(k, ")")) --par;
            else if (isPunct(k, "[")) ++brk;
            else if (isPunct(k, "]")) --brk;
            else if (isPunct(k, "{")) ++brc;
            else if (isPunct(k, "}")) --brc;
            else if (par == 0 && brk == 0 && brc == 0 &&
                     (isPunct(k, "+") || isPunct(k, "-")) &&
                     isBinarySign(from, k))
              op = k;
          }
          if (op != kNPos && op > from && op + 1 < to) {
            std::string a = rootOf(from, op, pos);
            if (!a.empty())
              return a;
            return rootOf(op + 1, to, pos);
          }
        }
        if (toks_[from].kind != TokKind::Identifier)
          return std::string();
        if (toks_[from].text == "sizeof")
          return std::string();
        size_t nx = nextSig(from);
        if (nx < to && (isPunct(nx, "[") || isPunct(nx, ".") ||
                        isPunct(nx, "->") || isPunct(nx, "(")))
          return std::string(); // subscript value, member value or call
        return vlaRootAt(toks_[from].text, pos);
      };

      auto reportEscape = [&](size_t atTok, const std::string &root,
                              const std::string &how) {
        errorAt(toks_[atTok],
                "[CPLUS-VLA] address of stack memory associated with local "
                "variable '" + root + "' " + how);
      };

      for (size_t k = sig.bodyOpen; k <= sig.bodyClose && k < toks_.size();
           ++k) {
        if (toks_[k].kind == TokKind::Identifier && isVlaDeclarator(k)) {
          size_t lb = nextSig(k);
          size_t rb = match(lb, "[", "]");
          if (rb != kNPos)
            vlaDecls.push_back({toks_[k].text, k, enclosingScopeEnd(k)});
        }
        if (isIdent(k, "return")) {
          size_t start = nextSig(k);
          if (start >= toks_.size())
            continue;
          size_t end = stmtEnd(start);
          std::string root = rootOf(start, end, k);
          if (!root.empty())
            reportEscape(k, root, "returned from its declaring function");
          continue;
        }
        if (!isPunct(k, "="))
          continue;
        size_t lhs = prevSig(k);
        if (lhs == kNPos || toks_[lhs].kind != TokKind::Identifier)
          continue;
        size_t rhs = nextSig(k);
        if (rhs >= toks_.size())
          continue;
        size_t end = stmtEnd(rhs);
        std::string root = rootOf(rhs, end, k);
        const std::string &lhsName = toks_[lhs].text;
        // Is this `=` initializing a declaration (`T *p = ...`) or assigning
        // to an existing object (`p = ...`, `*out = ...`)?
        bool declaration = false;
        size_t before = prevSig(lhs);
        if (before != kNPos) {
          size_t q = before;
          while (q != kNPos && isPunct(q, "*"))
            q = prevSig(q);
          if (q != kNPos && (isTypeWord(toks_[q].text) ||
                             isPunct(q, ",") ||
                             (toks_[q].kind == TokKind::Identifier &&
                              !isControlKeyword(toks_[q].text) &&
                              (isPunct(prevSig(q), ";") ||
                               isPunct(prevSig(q), "{") ||
                               isPunct(prevSig(q), "}") ||
                               isPunct(prevSig(q), ",") ||
                               isPunct(prevSig(q), "(")))))
            declaration = true;
        }
        bool writeThrough = !declaration && before != kNPos &&
                            (isPunct(before, "*") || isPunct(before, ".") ||
                             isPunct(before, "->"));
        if (root.empty()) {
          if (!declaration)
            aliases[lhsName].push_back(
                {"", k, enclosingScopeEnd(lhs)});
          continue;
        }
        if (declaration) {
          aliases[lhsName].push_back({root, k, enclosingScopeEnd(lhs)});
          continue;
        }
        if (writeThrough) {
          reportEscape(k, root, "escaped through a pointer field or object");
          continue;
        }
        if (globalNames.count(lhsName) != 0) {
          reportEscape(k, root, "escaped through global '" + lhsName + "'");
          continue;
        }
        aliases[lhsName].push_back({root, k, enclosingScopeEnd(lhs)});
      }
    }
  }

  /// Failure-handling guidance for the CPLUS-REALLOC diagnostics.  A failed
  /// realloc with a nonzero size returns NULL and leaves the original block
  /// valid, so storing the result in the same pointer loses that block.  The
  /// portable C remedy is a temporary pointer plus a NULL check; cplus_realloc
  /// is the supported C+ alternative.  Zero-size realloc is deliberately left
  /// out: its semantics are a separate question.
  static constexpr const char *kReallocFailureHelp =
      "suggested correction: a failed nonzero-size realloc returns NULL and "
      "leaves the original allocation valid, so assigning the result to the "
      "same pointer leaks it; use a temporary pointer, check it for NULL, and "
      "only then replace the original (or use cplus_realloc). Zero-size "
      "realloc has separate semantics.";

  /// True when an earlier statement in the same block saved the realloc
  /// argument in a distinct live variable: `saved = p; p = realloc(p, n);`.
  /// The saved pointer still owns the original block if realloc fails, so
  /// this is the portable failure-safe idiom and must not be diagnosed.
  bool hasSavedReallocAlias(size_t call, const std::string &lhsText,
                            const std::string &argBase) const {
    if (lhsText.empty() || argBase.empty())
      return false;
    size_t stmtEnd = call;
    for (size_t depth = 0; depth < 64 && stmtEnd > 0; ++depth) {
      // Find the end (a ;, { or }) of the statement before stmtEnd.
      size_t end = stmtEnd;
      while (end > 0) {
        size_t k = end - 1;
        if (trivia(k)) { --end; continue; }
        if (isPunct(k, ";") || isPunct(k, "{") || isPunct(k, "}"))
          break;
        --end;
      }
      if (end == 0) break;
      // Find that statement start, bounded by the preceding separator.
      size_t stmtStart = end - 1;
      while (stmtStart > 0) {
        size_t k = stmtStart - 1;
        if (trivia(k)) { --stmtStart; continue; }
        if (isPunct(k, ";") || isPunct(k, "{") || isPunct(k, "}"))
          break;
        --stmtStart;
      }
      if (stmtStart == 0) break;
      size_t start = stmtStart;
      while (start < end && trivia(start)) ++start;
      size_t eq = kNPos;
      for (size_t k = start; k < end; ++k) {
        if (isPunct(k, "=")) { eq = k; break; }
        if (isPunct(k, ";")) break;
      }
      if (eq != kNPos) {
        size_t lhs = lvalueStart(eq);
        std::string alias = exprText(lhs, eq);
        std::string aliasBase = baseName(lhs, eq);
        std::string rhs;
        for (size_t k = end; k > eq + 1; --k) {
          if (trivia(k - 1)) continue;
          if (toks_[k - 1].kind == TokKind::Identifier) {
            rhs = toks_[k - 1].text;
            break;
          }
        }
        if (!alias.empty() && alias == aliasBase && alias != lhsText &&
            alias != argBase && rhs == argBase) {
          bool live = true;
          for (size_t k = eq + 1; k < call && live; ++k) {
            if (isIdent(k, alias)) {
              size_t after = nextSig(k);
              if (after < call && isPunct(after, "=")) live = false;
            }
            if (isIdent(k, "free")) {
              size_t lp = nextSig(k);
              if (lp < call && isPunct(lp, "(") &&
                  isIdent(nextSig(lp), alias))
                live = false;
            }
          }
          if (live) return true;
        }
      }
      if (isPunct(end, "{") || isPunct(end, "}")) break;
      stmtEnd = stmtStart;
    }
    return false;  }

  /// Only reject `p = realloc(p, ...)` (and bare calls).  Wrappers such as
  /// `return realloc(p, n);` and alias assignments may be perfectly safe.
  void checkRawRealloc(size_t i) {
    size_t lp = nextSig(i);
    if (!isPunct(lp, "("))
      return;
    size_t rp = match(lp, "(", ")");
    if (rp == kNPos)
      return;
    auto args = splitArgs(lp + 1, rp);
    if (args.empty())
      return;
    std::string argText = exprText(args[0].first, args[0].second);
    std::string argBase = baseName(args[0].first, args[0].second);
    size_t eq = kNPos;
    for (size_t k = i; k > 0; --k) {
      if (isPunct(k, "=")) { eq = k; break; }
      if (isPunct(k, ";") || isPunct(k, "{") || isPunct(k, "}"))
        break;
    }
    if (eq != kNPos) {
      // The assigned lvalue is the whole expression before `=`, so that
      // `s->buf = realloc(s->buf, n)` and `arr[i] = realloc(arr[i], n)` are
      // compared as whole lvalues instead of a single trailing identifier.
      size_t lhs = lvalueStart(eq);
      std::string lhsText = exprText(lhs, eq);
      std::string lhsBase = baseName(lhs, eq);
      bool same = lhsText == argText;
      // `p = realloc(p + 1, n)` overwrites the only pointer to the original
      // block too: the plain variable is the base of the reallocated object.
      if (!same && !lhsText.empty() && lhsText == lhsBase && lhsBase == argBase)
        same = true;
      bool direct = lhsText == argText;
      if (same && !(direct &&
                    hasSavedReallocAlias(i, lhsText, argBase))) {
        errorAt(toks_[i], "raw realloc can lose the original block on failure; "
                          "use cplus_realloc", kReallocFailureHelp);
        return;
      }
    }
    size_t prev = i == 0 ? kNPos : i - 1;
    while (prev != kNPos && trivia(prev)) {
      if (prev == 0) { prev = kNPos; break; }
      --prev;
    }
    if (prev == kNPos || isPunct(prev, ";") || isPunct(prev, "{") ||
        isPunct(prev, "}"))
      errorAt(toks_[i], "raw realloc return value is ignored",
              kReallocFailureHelp);
  }

  void checkNanCompare(size_t i) {
    if (!isIdent(i, "NAN"))
      return;
    size_t before = i == 0 ? kNPos : i - 1;
    while (before != kNPos && trivia(before)) {
      if (before == 0) { before = kNPos; break; }
      --before;
    }
    size_t after = nextSig(i);
    bool equality = (before != kNPos && (isPunct(before, "==") ||
                                          isPunct(before, "!="))) ||
                    isPunct(after, "==") || isPunct(after, "!=");
    if (equality)
      errorAt(toks_[i], "NaN is never equal to itself; use isnan()");
  }

  void checkVlaSizeof(size_t i) {
    if (!isIdent(i, "sizeof"))
      return;
    size_t lp = nextSig(i);
    size_t rp = kNPos;
    if (isPunct(lp, "(")) {
      rp = match(lp, "(", ")");
      if (rp == kNPos)
        return;
      bool bracket = false;
      for (size_t k = lp + 1; k < rp; ++k) {
        if (isPunct(k, "[")) bracket = true;
        if (bracket && (isPunct(k, "++") || isPunct(k, "--")))
          errorAt(toks_[i], "sizeof on a VLA evaluates the expression at run time");
      }
    } else if (toks_[lp].kind != TokKind::Identifier) {
      return; // `sizeof(type)` without parentheses is not a VLA name here
    }
    // `int a[n++]; size_t s = sizeof a;` has the same run-time side effect,
    // but the increment lives in the declaration, not inside sizeof. Handle
    // both `sizeof a` and `sizeof(a)`.
    size_t id = isPunct(lp, "(") ? nextSig(lp) : lp;
    if (isPunct(lp, "(") && (id >= rp || toks_[id].kind != TokKind::Identifier ||
                             nextSig(id) != rp))
      return;
    const std::string &name = toks_[id].text;
    for (size_t k = id; k > 0; --k) {
      size_t decl = k - 1;
      if (toks_[decl].kind != TokKind::Identifier || toks_[decl].text != name)
        continue;
      size_t ob = nextSig(decl);
      if (!isPunct(ob, "["))
        continue;
      size_t cb = match(ob, "[", "]");
      if (cb == kNPos)
        continue;
      for (size_t j = ob + 1; j < cb; ++j)
        if (isPunct(j, "++") || isPunct(j, "--")) {
          errorAt(toks_[i],
                  "sizeof on a VLA evaluates the expression at run time");
          return;
        }
      break;
    }
  }

  void checkZeroAlloc(size_t i) {
    if (!(isIdent(i, "malloc") || isIdent(i, "calloc") ||
          isIdent(i, "realloc")))
      return;
    size_t lp = nextSig(i);
    if (!isPunct(lp, "("))
      return;
    size_t rp = match(lp, "(", ")");
    if (rp == kNPos)
      return;
    auto args = splitArgs(lp + 1, rp);
    // realloc(ptr, size): only the second argument is a size; realloc(NULL,n)
    // is a valid allocation, and realloc(p,0) is a separate documented case.
    if (isIdent(i, "realloc")) {
      // realloc(NULL, n) is a valid allocation; realloc(p, 0) is the
      // implementation-defined zero-size case and stays rejected.
      if (args.size() > 1) {
        long value = 0;
        if (constantFactor(args[1].first, args[1].second, &value) && value == 0)
          errorAt(toks_[i], "zero-size allocation is implementation-defined; "
                            "use cplus_alloc");
      }
    } else {
      for (const auto &arg : args) {
        long value = 0;
        if (constantFactor(arg.first, arg.second, &value) && value == 0)
          errorAt(toks_[i], "zero-size allocation is implementation-defined; "
                            "use cplus_alloc");
      }
    }
  }

  /// Casting away const and then writing through the result is undefined for
  /// an originally const object.  A plain cast (Lua-style ABI casts) is fine.
  void checkConstCastMutation() {
    std::set<std::string> globalConstObjects;
    int depth = 0;
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (isPunct(i, "{")) { ++depth; continue; }
      if (isPunct(i, "}")) { --depth; continue; }
      if (depth != 0 || !isIdent(i, "const"))
        continue;
      size_t end = i;
      while (end < toks_.size() && !isPunct(end, ";") &&
             !isPunct(end, "{") && !isPunct(end, ","))
        ++end;
      for (size_t k = i + 1; k < end; ++k)
        if (isPunct(k, "=")) { end = k; break; }
      bool pointer = false;
      std::string name;
      for (size_t k = i + 1; k < end; ++k) {
        if (isPunct(k, "*"))
          pointer = true;
        if (toks_[k].kind == TokKind::Identifier &&
            !isTypeWord(toks_[k].text) && toks_[k].text != "const" &&
            toks_[k].text != "volatile")
          name = toks_[k].text;
      }
      if (!pointer && !name.empty())
        globalConstObjects.insert(name);
    }

    std::set<std::string> constObjects;
    std::set<std::string> constPointers;
    std::set<std::string> castPtrs;
    auto declarationEnd = [&](size_t from) {
      size_t end = from;
      int parens = 0, brackets = 0;
      while (end < toks_.size()) {
        if (isPunct(end, "(")) ++parens;
        else if (isPunct(end, ")")) {
          if (parens == 0) return end;
          --parens;
        } else if (isPunct(end, "[")) ++brackets;
        else if (isPunct(end, "]")) --brackets;
        else if (parens == 0 && brackets == 0 &&
                 (isPunct(end, ";") || isPunct(end, ",") ||
                  isPunct(end, "{")))
          return end;
        ++end;
      }
      return end;
    };

    for (size_t i = 0; i < toks_.size(); ++i) {
      if (functionOpens_.count(i)) {
        constObjects.clear();
        constPointers.clear();
        castPtrs.clear();
        for (const auto &entry : funcs_) {
          if (entry.second.bodyOpen != i)
            continue;
          for (const auto &param : entry.second.paramDeclPos) {
            size_t begin = param.second;
            while (begin > 0) {
              --begin;
              if (isPunct(begin, "(") || isPunct(begin, ","))
                break;
            }
            bool isConst = false, pointer = false;
            for (size_t k = begin + 1; k < param.second; ++k) {
              if (isIdent(k, "const")) isConst = true;
              if (isPunct(k, "*")) pointer = true;
            }
            if (isConst)
              (pointer ? constPointers : constObjects).insert(param.first);
          }
        }
      }
      if (!isIdent(i, "const"))
        continue;
      size_t end = declarationEnd(i);
      for (size_t k = i + 1; k < end; ++k)
        if (isPunct(k, "=")) { end = k; break; }
      bool pointer = false;
      std::string name;
      for (size_t k = i + 1; k < end; ++k) {
        if (isPunct(k, "*"))
          pointer = true;
        if (toks_[k].kind == TokKind::Identifier &&
            !isTypeWord(toks_[k].text) && toks_[k].text != "const" &&
            toks_[k].text != "volatile")
          name = toks_[k].text;
      }
      if (!name.empty())
        (pointer ? constPointers : constObjects).insert(name);
      i = end == 0 ? i : end - 1;
    }

    auto isConstOperand = [&](size_t from, size_t to) {
      to = stmtEnd(from);
      from = stripCast(from, to);
      trim(&from, &to);
      if (isPunct(from, "&")) {
        size_t id = nextSig(from);
        if (id < to && toks_[id].kind == TokKind::Identifier &&
            (globalConstObjects.count(toks_[id].text) ||
             constObjects.count(toks_[id].text)))
          return true;
      }
      if (from < to && toks_[from].kind == TokKind::Identifier &&
          constPointers.count(toks_[from].text))
        return true;
      return false;
    };

    for (size_t i = 0; i < toks_.size(); ++i) {
      if (functionOpens_.count(i)) {
        castPtrs.clear();
        continue;
      }
      if (!isPunct(i, "("))
        continue;
      size_t close = kNPos;
      if (!castClose(i, toks_.size(), &close))
        continue;
      size_t operand = nextSig(close);
      if (operand >= toks_.size() || !isConstOperand(operand, stmtEnd(operand)))
        continue;
      size_t after = stmtEnd(operand);
      while (after > operand && trivia(after - 1))
        --after;
      if (isPunct(prevSig(i), "*") && after < toks_.size() &&
          (isPunct(after, "=") || isPunct(after, "+=") ||
           isPunct(after, "-=") || isPunct(after, "++") ||
           isPunct(after, "--")))
        errorAt(toks_[i], "casting away const and writing to the original "
                          "object is undefined");
    }

    for (size_t i = 0; i < toks_.size(); ++i) {
      if (functionOpens_.count(i)) {
        castPtrs.clear();
        continue;
      }
      if (isPunct(i, "=")) {
        size_t lhs = prevSig(i);
        size_t rhs = nextSig(i);
        if (lhs == kNPos || rhs >= toks_.size() ||
            toks_[lhs].kind != TokKind::Identifier)
          continue;
        bool derivesFromConst = false;
        if (toks_[rhs].kind == TokKind::Identifier && castPtrs.count(toks_[rhs].text))
          derivesFromConst = true;
        if (isPunct(rhs, "(")) {
          size_t close = kNPos;
          if (castClose(rhs, toks_.size(), &close)) {
            bool pointer = false;
            for (size_t k = rhs + 1; k < close; ++k)
              if (isPunct(k, "*")) pointer = true;
            size_t operand = nextSig(close);
            derivesFromConst = pointer && operand < toks_.size() &&
                isConstOperand(operand, stmtEnd(operand));
          }
        }
        if (derivesFromConst)
          castPtrs.insert(toks_[lhs].text);
        else
          castPtrs.erase(toks_[lhs].text);
        continue;
      }
      if (toks_[i].kind != TokKind::Identifier ||
          !castPtrs.count(toks_[i].text))
        continue;
      size_t prev = prevSig(i);
      size_t next = nextSig(i);
      bool derefWrite = isPunct(prev, "*") &&
          (isPunct(next, "=") || isPunct(next, "+=") ||
           isPunct(next, "-=") || isPunct(next, "++") ||
           isPunct(next, "--"));
      bool indexWrite = false;
      if (isPunct(next, "[")) {
        size_t rb = match(next, "[", "]");
        if (rb != kNPos) {
          size_t after = nextSig(rb);
          indexWrite = isPunct(after, "=") || isPunct(after, "+=") ||
                       isPunct(after, "-=") || isPunct(after, "++") ||
                       isPunct(after, "--");
        }
      }
      if (derefWrite || indexWrite)
        errorAt(toks_[i], "casting away const and writing to the original "
                          "object is undefined");
    }
  }

  void checkNegativeComparison() {
    std::set<std::string> negativeNames;
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (functionOpens_.count(i))
        negativeNames.clear();
      if (toks_[i].kind != TokKind::Identifier)
        continue;
      if (isPunct(nextSig(i), "=")) {
        size_t value = nextSig(nextSig(i));
        if (isPunct(value, "-")) {
          long ignored = 0;
          if (number(toks_[nextSig(value)], &ignored))
            negativeNames.insert(toks_[i].text);
        }
      }
      if (!negativeNames.count(toks_[i].text))
        continue;
      size_t op = nextSig(i);
      if (isPunct(op, "<") || isPunct(op, "<=") || isPunct(op, ">") ||
          isPunct(op, ">=")) {
        size_t rhs = nextSig(op);
        if (rhs < toks_.size() && toks_[rhs].kind == TokKind::Identifier)
          errorAt(toks_[i], "comparison of a negative value with an unsigned "
                            "operand is always false or true");
      }
    }
  }

  void checkMacroStatements() {
    std::istringstream in(source_);
    std::string line;
    unsigned lineNo = 0;
    while (std::getline(in, line)) {
      ++lineNo;
      // Strip comments and string literals: a ';' inside either is not a
      // macro statement.
      std::string code;
      bool inComment = false;
      for (size_t k = 0; k < line.size(); ++k) {
        if (inComment) {
          if (line[k] == '*' && k + 1 < line.size() && line[k + 1] == '/') {
            inComment = false;
            ++k;
          }
          continue;
        }
        if (line[k] == '/' && k + 1 < line.size() && line[k + 1] == '*') {
          inComment = true;
          ++k;
          continue;
        }
        code += line[k];
      }
      // A ';' inside a string/char literal is not a statement.  Skipping
      // such macro lines avoids false positives (e.g. Lua's DLMSG).
      if (code.find('"') != std::string::npos ||
          code.find('\'') != std::string::npos)
        continue;
      // A single `if (...) a; else b;` is one statement despite the ';'.
      if (code.find("if ") != std::string::npos ||
          code.find("if(") != std::string::npos ||
          code.find("else") != std::string::npos)
        continue;
      size_t def = code.find("#define");
      if (def == std::string::npos)
        continue;
      // A multi-statement macro is only unsafe when a ';' appears at the
      // replacement list's top level.  Statements inside { ... }, do { } while
      // or an if/else body are already grouped.
      int paren = 0, brace = 0;
      bool unsafe = false;
      for (size_t k = def + 7; k < code.size(); ++k) {
        char c = code[k];
        if (c == '(') ++paren;
        else if (c == ')') --paren;
        else if (c == '{') ++brace;
        else if (c == '}') --brace;
        else if (c == ';' && paren == 0 && brace == 0) unsafe = true;
      }
      if (!unsafe)
        continue;
      if (code.find("do {") != std::string::npos &&
          code.find("while (0)") != std::string::npos)
        continue;
      Diag d;
      d.level = DiagLevel::Error;
      d.message = "multi-statement macro must be wrapped in do { ... } while (0)";
      d.file = filename_;
      d.line = lineNo;
      d.column = 1;
      d.help = "wrap the macro body to keep if/else binding correct";
      diags_.report(std::move(d));
    }
  }

  //--- Constant index / one-past / multi-dimensional array rules ------------//

  /// Evaluate a subscript expression only when it is a provable compile-time
  /// integer.  Accepts a signed literal (`-1`, `+2`, `0x10`) or a plain name
  /// already known to hold a negative value from the conservative bug-42
  /// facts.  Anything else returns false so no diagnostic is produced.
  bool constantIndexAt(size_t from, size_t to, long *out) const {
    trim(&from, &to);
    if (from >= to)
      return false;
    long value = 0;
    if (indexExprValue(from, to, &value)) {
      *out = value;
      return true;
    }
    // A name proved negative elsewhere is enough to establish the sign; use
    // -1 as a conservative representative (the rule only needs "< 0").
    if (from + 1 == to && toks_[from].kind == TokKind::Identifier) {
      if (isVolatileName(toks_[from].text))
        return false; // volatile sign is not a compile-time fact
      const std::set<std::string> *neg = negativeFactsAt(from);
      if (neg && neg->count(toks_[from].text) &&
          !guardedNegative(from, toks_[from].text)) {
        *out = -1;
        return true;
      }
    }
    return false;
  }

  /// Name declared by an `int (*r)[W]` LHS of an assignment.  The token just
  /// before `=` is `]`, so the simple identifier case does not find it.
  size_t rowPointerLhs(size_t eq) const {
    size_t closeBracket = prevSig(eq);
    if (closeBracket == kNPos || !isPunct(closeBracket, "]"))
      return kNPos;
    size_t lb = closeBracket;
    // Skip every inner bracket suffix of the declarator so a multi-dimensional
    // row pointer (`int (*r)[3][4]`) is tracked like `int (*r)[3]` (issue
    // #1078).
    for (;;) {
      int depth = 0;
      lb = closeBracket;
      bool found = false;
      for (;;) {
        if (isPunct(lb, "]")) ++depth;
        else if (isPunct(lb, "[") && --depth == 0) { found = true; break; }
        if (lb == 0) break;
        --lb;
      }
      if (!found) return kNPos;
      size_t before = prevSig(lb);
      if (before != kNPos && isPunct(before, "]")) {
        closeBracket = before;
        continue;
      }
      break;
    }
    size_t rp = prevSig(lb);
    if (rp == kNPos || !isPunct(rp, ")"))
      return kNPos;
    int depth = 0;
    size_t lp = rp;
    for (;;) {
      if (isPunct(lp, ")")) ++depth;
      else if (isPunct(lp, "(") && --depth == 0) break;
      if (lp == 0) return kNPos;
      --lp;
    }
    // A declarator is preceded by a type (`int (*r)[W]`); a subscript such as
    // `(*pp)[9] = ...` is not, and must never be mistaken for a new alias
    // assignment that would invalidate pp.
    size_t beforeType = prevSig(lp);
    if (beforeType == kNPos || toks_[beforeType].kind != TokKind::Identifier ||
        !isTypeWord(toks_[beforeType].text))
      return kNPos;
    size_t star = nextSig(lp);
    if (!isPunct(star, "*"))
      return kNPos;
    size_t name = nextSig(star);
    if (name < rp && toks_[name].kind == TokKind::Identifier)
      return name;
    return kNPos;
  }

  /// True when the identifier at `lhs` is the *object* of a write-through
  /// (`*p = v`, `s.p = v`) rather than the variable being assigned.  A
  /// declaration `T *p = ...` is distinguished by its type-word/comma/`(`/
  /// `*` predecessor, so it is still recognised as a real write to `p`.
  bool isWriteThroughObject(size_t lhs) const {
    size_t prev = prevSig(lhs);
    if (isPunct(prev, ".") || isPunct(prev, "->")) return true;
    if (isPunct(prev, "*")) {
      size_t before = prevSig(prev);
      if (before == kNPos) return true;
      if ((toks_[before].kind == TokKind::Identifier &&
           isTypeWord(toks_[before].text)) ||
          isPunct(before, ",") || isPunct(before, "(") || isPunct(before, "*"))
        return false;
      return true;
    }
    return false;
  }

  /// Parse an initialiser `a`, `a + N`, `a - N`, `&a[N]`, or another tracked
  /// pointer (optionally offset) into a constant-offset alias of `a`.
  bool parseArrayPointerInit(size_t rhs, TrackedArrayPointer *out) const {
    if (rhs >= toks_.size())
      return false;
    size_t end = stmtEnd(rhs);
    trim(&rhs, &end);
    // Peel fully enclosing grouping parentheses so `p = (p + 4)` resolves
    // like the unparenthesized spelling.
    while (rhs < end && isPunct(rhs, "(")) {
      size_t close = match(rhs, "(", ")");
      if (close == kNPos || close >= end)
        break;
      size_t after = close + 1;
      while (after < end && trivia(after))
        ++after;
      if (after < end)
        break;
      rhs = nextSig(rhs);
      end = close;
      trim(&rhs, &end);
    }
    rhs = stripCast(rhs, end);
    if (rhs >= toks_.size() || rhs >= end)
      return false;
    if (isPunct(rhs, "&")) {
      size_t id = nextSig(rhs);
      if (id >= toks_.size() || toks_[id].kind != TokKind::Identifier)
        return false;
      // `int **pp = &p`: keep p's proven offset through the indirection.
      auto alias = arrayPtrs_.find(toks_[id].text);
      if (alias != arrayPtrs_.end()) {
        *out = alias->second;
        out->pos = 0;
        return true;
      }
      size_t lb = nextSig(id);
      if (!isPunct(lb, "["))
        return false;
      const std::vector<size_t> *dims = nullptr;
      if (!findShape(toks_[id].text, rhs, &dims) || dims->empty())
        return false;
      // Fold the whole subscript chain into a row-major element offset so
      // `&m[1][0]` on `int m[2][3]` is offset 3, not 1 (issue #1079).  A
      // non-constant or over-deep chain stays untracked.
      size_t cursor = lb;
      long offset = 0;
      size_t depth = 0;
      while (isPunct(cursor, "[")) {
        size_t rb = match(cursor, "[", "]");
        long idx = 0;
        if (rb == kNPos || !constantIndexAt(cursor + 1, rb, &idx))
          return false;
        if (depth >= dims->size())
          return false;
        if (depth == 0)
          offset = idx;
        else
          offset = offset * static_cast<long>((*dims)[depth]) + idx;
        ++depth;
        cursor = nextSig(rb);
      }
      if (depth == 0)
        return false;
      out->array = toks_[id].text;
      out->dims = *dims;
      out->offset = offset;
      return true;
    }
    // `int *p = s.p` / `int *p = s.a`: follow a struct/union field to the
    // array (or pointer alias) previously stored in that field.
    if (rhs + 2 < toks_.size() && toks_[rhs].kind == TokKind::Identifier &&
        (isPunct(rhs + 1, ".") || isPunct(rhs + 1, "->")) &&
        toks_[rhs + 2].kind == TokKind::Identifier) {
      const std::string &field = toks_[rhs + 2].text;
      auto fit = arrayPtrs_.find(field);
      if (fit != arrayPtrs_.end()) {
        *out = fit->second;
        out->pos = 0;
        return true;
      }
      const std::vector<size_t> *dims = nullptr;
      if (findShape(field, rhs, &dims) && !dims->empty()) {
        out->array = field;
        out->dims = *dims;
        out->offset = 0;
        return true;
      }
      // Wave 4 (red finding): `int *p = s.a;` where `a` is a fixed array
      // field.  Without this the alias is invisible and a call-site-bounded
      // `p[i]` (the canary overwrites) stays uninstrumented and unrejected.
      auto vit = varStruct_.find(toks_[rhs].text);
      if (vit != varStruct_.end()) {
        auto sit = structFields_.find(vit->second);
        if (sit != structFields_.end())
          for (const auto &f : sit->second)
            if (f.name == field && f.extent > 0) {
              out->array = toks_[rhs].text + "." + field;
              out->dims.push_back(f.extent);
              out->offset = 0;
              return true;
            }
      }
    }
    size_t baseTok = rhs;
    size_t after = nextSig(baseTok);
    while (isPunct(baseTok, "(")) {
      size_t close = match(baseTok, "(", ")");
      if (close == kNPos)
        break;
      size_t inner = nextSig(baseTok);
      if (inner >= close || toks_[inner].kind != TokKind::Identifier ||
          nextSig(inner) != close)
        break;
      baseTok = inner;
      after = nextSig(close);
    }
    if (toks_[baseTok].kind != TokKind::Identifier)
      return false;
    const std::string &name = toks_[baseTok].text;
    if (isPunct(after, "[")) {
      auto pit = typedefVlaPtrs_.find(name);
      if (pit == typedefVlaPtrs_.end())
        return false;
      size_t cursor = after;
      size_t skip = static_cast<size_t>(pit->second.pointerLevels);
      while (skip > 0 && isPunct(cursor, "[")) {
        size_t rb = match(cursor, "[", "]");
        if (rb == kNPos)
          return false;
        cursor = nextSig(rb);
        --skip;
      }
      if (skip > 0 || isPunct(cursor, "["))
        return false;
      long offset = 0;
      if (isPunct(cursor, "+") || isPunct(cursor, "-")) {
        long amount = 0;
        if (!constantIndexAt(cursor + 1, end, &amount))
          return false;
        offset = isPunct(cursor, "+") ? amount : -amount;
        cursor = end;
      }
      if (cursor != kNPos && cursor < end)
        return false;
      out->array = name;
      out->dims = pit->second.dims;
      out->offset = offset;
      return true;
    }
    if (isPunct(after, "+") || isPunct(after, "-")) {
      long amount = 0;
      if (!constantIndexAt(after + 1, end, &amount))
        return false;
      out->offset = isPunct(after, "+") ? amount : -amount;
    }
    // A direct array name, or an already tracked pointer alias.
    const std::vector<size_t> *dims = nullptr;
    long inherited = 0;
    if (findShape(name, rhs, &dims)) {
      inherited = 0;
    } else {
      auto it = arrayPtrs_.find(name);
      if (it == arrayPtrs_.end())
        return false;
      dims = &it->second.dims;
      inherited = it->second.offsetAt(rhs);
      out->array = it->second.array;
      out->rowPointer = it->second.rowPointer;
    }
    if (dims->empty())
      return false;
    out->dims = *dims;
    if (out->array.empty())
      out->array = name;
    out->offset += inherited;
    return true;
  }

  size_t pointeeBytesAt(size_t nameTok, size_t eq) const {
    size_t p = prevSig(nameTok);
    if (p != kNPos && isPunct(p, "*")) {
      size_t t = prevSig(p);
      while (t != kNPos && toks_[t].kind == TokKind::Identifier &&
             (toks_[t].text == "const" || toks_[t].text == "volatile" ||
              toks_[t].text == "restrict"))
        t = prevSig(t);
      if (t != kNPos && toks_[t].kind == TokKind::Identifier) {
        size_t sz = typeSize(toks_[t].text);
        if (sz)
          return sz;
      }
    }
    size_t r = nextSig(eq);
    if (r != kNPos && isPunct(r, "(")) {
      size_t close = match(r, "(", ")");
      if (close != kNPos) {
        std::string words;
        for (size_t k = r + 1; k < close; ++k) {
          if (isPunct(k, "*"))
            break;
          if (toks_[k].kind == TokKind::Identifier &&
              isTypeWord(toks_[k].text)) {
            if (!words.empty())
              words += " ";
            words += toks_[k].text;
          }
        }
        size_t sz = typeSize(words);
        if (sz)
          return sz;
      }
    }
    return 0;
  }

  /// Rule: only a single, fully constant assignment makes a pointer a
  /// constant-offset alias of a fixed array.  A second write (or an increment)
  /// invalidates the fact, so the offset can never be stale at a use site.
  void collectArrayPointers() {
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (!isPunct(i, "="))
        continue;
      size_t lhs = prevSig(i);
      bool rowPointer = false;
      if (lhs == kNPos || toks_[lhs].kind != TokKind::Identifier) {
        lhs = rowPointerLhs(i);
        rowPointer = lhs != kNPos;
      }
      if (lhs == kNPos || isWriteThroughObject(lhs))
        continue;
      const std::string var = toks_[lhs].text;
      TrackedArrayPointer tp;
      if (!parseArrayPointerInit(nextSig(i), &tp)) {
        arrayPtrInvalid_.insert(var);
        arrayPtrs_.erase(var);
        continue;
      }
      tp.pointeeBytes = pointeeBytesAt(lhs, i);
      if (arrayPtrInvalid_.count(var) || arrayPtrs_.count(var)) {
        // A reassignment whose new value parses as a constant-offset alias of
        // the same fixed array (e.g. `p = p + 6`, `p = (p + 4)`) keeps the
        // alias and updates its offset; any other second write still
        // invalidates the fact.
        auto existing = arrayPtrs_.find(var);
        if (existing != arrayPtrs_.end() && !arrayPtrInvalid_.count(var) &&
            tp.array == existing->second.array &&
            tp.dims == existing->second.dims &&
            tp.rowPointer == existing->second.rowPointer) {
          long prior = existing->second.offsetAt(i);
          existing->second.addOffsetEvent(i, tp.offset - prior);
          if (existing->second.pointeeBytes == 0)
            existing->second.pointeeBytes = tp.pointeeBytes;
          continue;
        }
        arrayPtrInvalid_.insert(var);
        arrayPtrs_.erase(var);
        continue;
      }
      tp.pos = i;
      tp.rowPointer = rowPointer;
      arrayPtrs_[var] = tp;
    }
    // Fold a constant increment chain (`p++; p++; ...`) instead of dropping
    // the alias: a one-past dereference after four increments is provable.
    // Any write we cannot evaluate invalidates the fact as before.
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (toks_[i].kind != TokKind::Identifier)
        continue;
      const std::string &var = toks_[i].text;
      auto initial = arrayPtrs_.find(var);
      if (initial == arrayPtrs_.end())
        continue;
      size_t n = nextSig(i);
      // The fact was recorded at the `=` token, not at the LHS identifier.
      if (n == initial->second.pos)
        continue;
      // A write *through* the pointer (`*p = v`, `s.p = v`) is not a write to
      // the pointer variable itself; ignoring that distinction used to erase
      // a valid alias before the very dereference we need to check.
      if (isWriteThroughObject(i))
        continue;
      long delta = 0;
      bool known = false;
      if (isPunct(n, "++")) { delta = 1; known = true; }
      else if (isPunct(n, "--")) { delta = -1; known = true; }
      else if (isPunct(n, "+=") || isPunct(n, "-=")) {
        long v = 0;
        size_t from = nextSig(n);
        if (constantIndexAt(from, stmtEnd(from), &v)) {
          delta = isPunct(n, "+=") ? v : -v;
          known = true;
        }
      } else if (isPunct(n, "=")) {
        // Every `=` was already classified by the first loop above (tracked,
        // self-relative fold, or invalidated).  Re-handling it here used to
        // erase a freshly folded alias at its own declaration's `=`.
        continue;
      } else {
        continue;
      }
      auto it = arrayPtrs_.find(var);
      if (it == arrayPtrs_.end())
        continue;
      if (known)
        it->second.addOffsetEvent(i, delta);
      else {
        arrayPtrInvalid_.insert(var);
        arrayPtrs_.erase(it);
      }
    }
  }

  /// Fold a bare integer constant (optionally parenthesized/signed).
  bool literalConstValue(size_t from, size_t to, long *out) const {
    while (from < to && trivia(from))
      ++from;
    while (to > from && trivia(to - 1))
      --to;
    if (from >= to)
      return false;
    if (isPunct(from, "(")) {
      size_t close = match(from, "(", ")");
      if (close != kNPos && close + 1 <= to)
        return literalConstValue(from + 1, close, out);
    }
    if (isPunct(from, "!") && from + 1 < to) {
      long v = 0;
      if (!literalConstValue(from + 1, to, &v))
        return false;
      *out = !v;
      return true;
    }
    if ((isPunct(from, "+") || isPunct(from, "-")) && from + 1 < to) {
      long v = 0;
      if (!literalConstValue(from + 1, to, &v))
        return false;
      *out = isPunct(from, "-") ? -v : v;
      return true;
    }
    if (to == from + 1 && number(toks_[from], out))
      return true;
    return false;
  }

  /// Indices of a top-level expression's start (the token after the previous
  /// statement/operator boundary), used to evaluate a short-circuit or
  /// conditional condition without a full parser.
  size_t exprStartBefore(size_t from) const {
    int paren = 0, bracket = 0, brace = 0;
    for (size_t j = from; j > 0;) {
      --j;
      if (isPunct(j, ")")) ++paren;
      else if (isPunct(j, "(")) {
        if (paren > 0) --paren;
        else return j + 1;
      } else if (isPunct(j, "]")) ++bracket;
      else if (isPunct(j, "[")) {
        if (bracket > 0) --bracket;
        else return j + 1;
      } else if (isPunct(j, "}")) ++brace;
      else if (isPunct(j, "{")) {
        if (brace > 0) --brace;
        else return j + 1;
      } else if (paren == 0 && bracket == 0 && brace == 0 &&
                 (isPunct(j, ";") || isPunct(j, "=") || isPunct(j, ",") ||
                  isPunct(j, "?") || isPunct(j, ":") || isPunct(j, "&&") ||
                  isPunct(j, "||") || isIdent(j, "return"))) {
        return j + 1;
      }
    }
    return 0;
  }

  /// Exclusive end index of the unary-expression operand starting at `start`,
  /// used to mark the unevaluated operand of `sizeof`/`_Alignof`.
  size_t unaryExprEnd(size_t start) const {
    if (start >= toks_.size())
      return start;
    size_t k = start;
    while (k < toks_.size() &&
           (isPunct(k, "*") || isPunct(k, "&") || isPunct(k, "+") ||
            isPunct(k, "-") || isPunct(k, "~") || isPunct(k, "!") ||
            isPunct(k, "++") || isPunct(k, "--")))
      k = nextSig(k);
    if (k >= toks_.size())
      return k;
    if (isPunct(k, "(")) {
      size_t rp = match(k, "(", ")");
      if (rp == kNPos)
        return k + 1;
      k = nextSig(rp);
      if (isPunct(k, "{")) {
        size_t rb = match(k, "{", "}");
        if (rb != kNPos)
          k = nextSig(rb);
      }
    } else if (isPunct(k, "{")) {
      size_t rb = match(k, "{", "}");
      if (rb == kNPos)
        return k + 1;
      k = nextSig(rb);
    } else {
      k = nextSig(k);
    }
    while (k < toks_.size()) {
      if (isPunct(k, "[")) {
        size_t rb = match(k, "[", "]");
        if (rb == kNPos)
          break;
        k = nextSig(rb);
      } else if (isPunct(k, "(")) {
        size_t rp = match(k, "(", ")");
        if (rp == kNPos)
          break;
        k = nextSig(rp);
      } else if (isPunct(k, ".") || isPunct(k, "->")) {
        k = nextSig(k);
        if (k < toks_.size())
          k = nextSig(k);
      } else if (isPunct(k, "{")) {
        size_t rb = match(k, "{", "}");
        if (rb == kNPos)
          break;
        k = nextSig(rb);
      } else {
        break;
      }
    }
    return k;
  }

  static bool isSizeKeywordText(const std::string &s) {
    return s == "sizeof" || s == "_Alignof" || s == "alignof" ||
           s == "__alignof__" || s == "__alignof";
  }

  static void stripOuterParens(std::vector<std::string> &v) {
    while (v.size() >= 2 && v.front() == "(" && v.back() == ")") {
      int depth = 0;
      bool wrapsAll = true;
      for (size_t i = 0; i < v.size(); ++i) {
        if (v[i] == "(")
          ++depth;
        else if (v[i] == ")") {
          --depth;
          if (depth == 0 && i + 1 < v.size()) {
            wrapsAll = false;
            break;
          }
        }
      }
      if (!wrapsAll || depth != 0)
        break;
      v.erase(v.begin());
      v.pop_back();
    }
  }

  /// Record macros that expand to `sizeof`/`_Alignof` applied to their
  /// argument (`#define SZ(x) sizeof(x)`, `#define SZ sizeof`, aliases).
  /// The token stream is the raw source, so a macro-wrapped sizeof would
  /// otherwise leave its operand unmarked and checked as evaluated.
  void collectSizeofMacros() {
    struct Def {
      std::string name;
      bool functionLike = false;
      std::vector<std::string> params;
      std::vector<std::string> body;
    };
    std::vector<Def> defs;
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (!isPunct(i, "#"))
        continue;
      size_t before = prevSig(i);
      if (before != kNPos && toks_[before].line == toks_[i].line)
        continue;
      size_t d = nextSig(i);
      if (d >= toks_.size() || !isIdent(d, "define"))
        continue;
      size_t name = nextSig(d);
      if (name >= toks_.size() ||
          toks_[name].kind != TokKind::Identifier)
        continue;
      Def def;
      def.name = toks_[name].text;
      size_t k = nextSig(name);
      if (isPunct(k, "(") &&
          toks_[k].offset == toks_[name].offset + toks_[name].text.size()) {
        def.functionLike = true;
        size_t rp = match(k, "(", ")");
        if (rp == kNPos)
          continue;
        for (size_t p = nextSig(k); p < rp;) {
          if (toks_[p].kind == TokKind::Identifier)
            def.params.push_back(toks_[p].text);
          size_t q = p;
          while (q < rp && !isPunct(q, ","))
            q = nextSig(q);
          if (q >= rp)
            break;
          p = nextSig(q);
        }
        k = nextSig(rp);
      }
      unsigned bodyLine = toks_[name].line;
      for (; k < toks_.size() && toks_[k].line == bodyLine; k = nextSig(k)) {
        if (k >= toks_.size() || trivia(k))
          break;
        def.body.push_back(toks_[k].text);
      }
      defs.push_back(std::move(def));
    }
    bool changed = true;
    while (changed) {
      changed = false;
      for (const Def &d : defs) {
        if (sizeofMacros_.count(d.name))
          continue;
        std::vector<std::string> body = d.body;
        stripOuterParens(body);
        bool like = false;
        if (!body.empty() && isSizeKeywordText(body[0])) {
          if (!d.functionLike)
            like = body.size() == 1;
          else if (d.params.size() == 1) {
            std::vector<std::string> rest(body.begin() + 1, body.end());
            stripOuterParens(rest);
            like = rest.size() == 1 && rest[0] == d.params[0];
          }
        } else if (!body.empty() && sizeofMacros_.count(body[0])) {
          if (!d.functionLike)
            like = body.size() == 1;
          else if (d.params.size() == 1) {
            std::vector<std::string> rest(body.begin() + 1, body.end());
            stripOuterParens(rest);
            like = rest.size() == 1 && rest[0] == d.params[0];
          }
        }
        if (like) {
          sizeofMacros_[d.name] = d.functionLike;
          changed = true;
        }
      }
    }
  }

  /// Precompute every token that sits in an unevaluated operand: the operand
  /// of `sizeof`/`_Alignof`, an unselected `_Generic` association, or the dead
  /// short-circuit/conditional arm decidable from a constant condition
  /// (issue #941).  Doing this once keeps the per-token checks O(1) on large
  /// TUs.
  void collectUnevaluatedTokens() {
    unevaluated_.assign(toks_.size(), false);
    collectSizeofMacros();
    auto markRange = [&](size_t a, size_t b) {
      for (size_t k = a; k < b && k < toks_.size(); ++k)
        unevaluated_[k] = true;
    };
    auto exprEnd = [&](size_t start) -> size_t {
      int par = 0, brk = 0, brc = 0;
      size_t end = start;
      for (size_t k = start; k < toks_.size(); ++k) {
        if (isPunct(k, "(")) ++par;
        else if (isPunct(k, ")")) { if (par == 0) break; --par; }
        else if (isPunct(k, "[")) ++brk;
        else if (isPunct(k, "]")) { if (brk == 0) break; --brk; }
        else if (isPunct(k, "{")) ++brc;
        else if (isPunct(k, "}")) { if (brc == 0) break; --brc; }
        else if (par == 0 && brk == 0 && brc == 0 &&
                 (isPunct(k, ";") || isPunct(k, ",") || isPunct(k, "?") ||
                  isPunct(k, ":")))
          break;
        end = k + 1;
      }
      return end;
    };
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (toks_[i].kind == TokKind::Identifier) {
        auto mit = sizeofMacros_.find(toks_[i].text);
        if (mit != sizeofMacros_.end()) {
          if (mit->second) {
            size_t lp = nextSig(i);
            if (isPunct(lp, "(")) {
              size_t rp = match(lp, "(", ")");
              if (rp != kNPos)
                markRange(lp, rp + 1);
            }
          } else {
            size_t start = nextSig(i);
            if (start < toks_.size())
              markRange(i + 1, unaryExprEnd(start));
          }
          continue;
        }
      }
      if (isIdent(i, "sizeof") || isIdent(i, "_Alignof") ||
          isIdent(i, "alignof") || isIdent(i, "__alignof__") ||
          isIdent(i, "__alignof")) {
        size_t start = nextSig(i);
        if (start < toks_.size())
          markRange(i + 1, unaryExprEnd(start));
        continue;
      }
      if (isIdent(i, "_Generic")) {
        size_t lp = nextSig(i);
        if (!isPunct(lp, "("))
          continue;
        size_t rp = match(lp, "(", ")");
        if (rp == kNPos)
          continue;
        int par = 0, brk = 0, brc = 0;
        for (size_t k = lp + 1; k < rp; ++k) {
          if (isPunct(k, "(")) ++par;
          else if (isPunct(k, ")")) --par;
          else if (isPunct(k, "[")) ++brk;
          else if (isPunct(k, "]")) --brk;
          else if (isPunct(k, "{")) ++brc;
          else if (isPunct(k, "}")) --brc;
          else if (par == 0 && brk == 0 && brc == 0 && isPunct(k, ",")) {
            // C11 6.5.1.1p2: the controlling expression of a generic
            // selection is not evaluated, so an out-of-bounds subscript in
            // it is not an access (issue #967).  The associations after the
            // first top-level comma are handled below/AST (issue #941).
            markRange(lp + 1, k);
            markRange(k, rp);
            break;
          }
        }
        continue;
      }
      if (isPunct(i, "&&") || isPunct(i, "||")) {
        size_t prev = prevSig(i);
        if (prev == kNPos ||
            !(toks_[prev].kind == TokKind::Number || isPunct(prev, ")") ||
              isPunct(prev, "!")))
          continue; // only a literal-decididable left operand can fold
        long v = 0;
        if (!literalConstValue(exprStartBefore(i), i, &v))
          continue;
        bool sc = (isPunct(i, "&&") && v == 0) || (isPunct(i, "||") && v != 0);
        if (!sc)
          continue;
        size_t start = nextSig(i);
        markRange(start, exprEnd(start));
        continue;
      }
      if (isPunct(i, "?")) {
        size_t prev = prevSig(i);
        if (prev == kNPos ||
            !(toks_[prev].kind == TokKind::Number || isPunct(prev, ")") ||
              isPunct(prev, "!")))
          continue;
        size_t ci = kNPos;
        int par = 0, brk = 0, brc = 0, td = 0;
        for (size_t k = i + 1; k < toks_.size(); ++k) {
          if (isPunct(k, "(")) { ++par; continue; }
          if (isPunct(k, ")")) { if (par == 0) break; --par; continue; }
          if (isPunct(k, "[")) { ++brk; continue; }
          if (isPunct(k, "]")) { if (brk == 0) break; --brk; continue; }
          if (isPunct(k, "{")) { ++brc; continue; }
          if (isPunct(k, "}")) { if (brc == 0) break; --brc; continue; }
          if (par || brk || brc) continue;
          if (isPunct(k, ";") || isPunct(k, ",")) break;
          if (isPunct(k, "?")) ++td;
          else if (isPunct(k, ":")) {
            if (td == 0) { ci = k; break; }
            --td;
          }
        }
        if (ci == kNPos)
          continue;
        long cond = 0;
        if (!literalConstValue(exprStartBefore(i), i, &cond))
          continue;
        if (cond == 0)
          markRange(i + 1, ci);
        else {
          size_t start = nextSig(ci);
          markRange(start, exprEnd(start));
        }
      }
    }
  }

  /// True when `from` sits inside an unevaluated operand: `sizeof`, an
  /// unselected `_Generic` association, or a dead short-circuit/conditional
  /// arm (issue #941).
  bool inUnevaluatedContext(size_t from) const {
    if (from < unevaluated_.size() && unevaluated_[from])
      return true;
    int paren = 0;
    for (size_t k = from; k > 0;) {
      --k;
      if (isPunct(k, ")")) {
        ++paren;
      } else if (isPunct(k, "(")) {
        if (paren == 0)
          return isIdent(prevSig(k), "sizeof");
        --paren;
      } else if (isPunct(k, ";") || isPunct(k, "{") || isPunct(k, "}")) {
        return false;
      }
    }
    return false;
  }

  /// `int **pp` parameters bound to `&p` at a call site, where `p` is a
  /// tracked constant-offset alias of a fixed array.  Dereferencing `pp`
  /// yields that array, so `(*pp)[k]` can be bounds-checked with the array's
  /// extent.  Only call sites that pass the address of a *provable* array
  /// alias are recorded, so an unknown inner pointer stays silent.
  std::map<std::string, TrackedArrayPointer> ptr2Params_;
  std::vector<bool> unevaluated_;
  std::map<std::string, bool> sizeofMacros_; // name -> function-like

  void collectPointerToPointerParams() {
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (toks_[i].kind != TokKind::Identifier) continue;
      auto fit = funcs_.find(toks_[i].text);
      if (fit == funcs_.end()) continue;
      size_t lp = nextSig(i);
      if (!isPunct(lp, "(")) continue;
      size_t rp = match(lp, "(", ")");
      if (rp == kNPos || isPunct(nextSig(rp), "{")) continue;
      auto args = splitArgs(lp + 1, rp);
      const auto &params = fit->second.params;
      for (size_t p = 0; p < params.size() && p < args.size(); ++p) {
        size_t a = args[p].first;
        if (!isPunct(a, "&")) continue; // only `wr(&p)` aliases are tracked
        size_t name = nextSig(a);
        if (name >= args[p].second || toks_[name].kind != TokKind::Identifier)
          continue;
        auto it = arrayPtrs_.find(toks_[name].text);
        if (it == arrayPtrs_.end() || it->second.dims.empty()) continue;
        TrackedArrayPointer tp = it->second;
        tp.pos = 0; // a parameter fact is visible throughout the callee
        auto prior = ptr2Params_.find(params[p]);
        if (prior != ptr2Params_.end() &&
            (prior->second.array != tp.array || prior->second.dims != tp.dims))
          ptr2Params_.erase(prior); // conflicting extents: forget the fact
        else
          ptr2Params_[params[p]] = tp;
      }
    }
  }

  void checkPointerToPointerSubscript(size_t i) {
    if (inUnevaluatedContext(i)) return;
    auto it = ptr2Params_.find(toks_[i].text);
    if (it == ptr2Params_.end()) return;
    // `(*pp)[k]`: the identifier is the operand of `*`, and the subscript
    // follows the closing parenthesis of the dereference.
    if (!isPunct(prevSig(i), "*") || !isPunct(nextSig(i), ")")) return;
    size_t lb = nextSig(nextSig(i));
    if (!isPunct(lb, "[")) return;
    size_t rb = match(lb, "[", "]");
    if (rb == kNPos) return;
    long idx = 0;
    if (!constantIndexAt(lb + 1, rb, &idx)) return;
    long absolute = it->second.offset + idx;
    long long total = 1;
    for (size_t d : it->second.dims) total *= static_cast<long long>(d);
    if (absolute < 0 || absolute >= total)
      errorAtSafeBounds(toks_[lb], "array index " + std::to_string(idx) +
          " reaches past array '" + it->second.array +
          "' via pointer-to-pointer parameter '" + toks_[i].text + "'");
  }

  //===--------------------------------------------------------------------===//
  // Wave 4 — call-site-bounded pointer indices (red-team spatial finding).
  //
  // Rationale: the red suite drives OOB through a pointer alias with a
  // non-constant index (`void w(int i){ int a[4]; int *p=a; p[i]=777; } w(4);`,
  // `*(p+i)`, VLA aliases, realloc shrink, ptr-to-ptr, row pointers).  The
  // index is not a literal, so the constant-only checks stay silent, yet a
  // single call site proves the exact value.  These rules fire ONLY when a)
  // the base extent is provable (stack/heap/VLA/allocation/array alias) and
  // b) the index is provably bounded by call-site constants.  A genuinely
  // runtime-unknown index (getchar/argv/volatile) yields no bound here, so
  // no valid C is blanked; the Rewriter owner wires the runtime guard for
  // that case.  Guard-suppressed accesses stay silent.
  //===--------------------------------------------------------------------===//

  /// Wave 4 regression fix: a volatile-qualified object's initializer is a
  /// runtime value, never a constant fact.  Record every declarator named in
  /// a `volatile` declaration so no folding site (local constants, phi,
  /// novel indices, call-site bounds) can turn it into a compile-time bound.
  std::set<std::string> volatileNames_;

  void collectVolatileNames() {
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (!isIdent(i, "volatile"))
        continue;
      size_t k = nextSig(i);
      while (k < toks_.size() && !isPunct(k, ";") && !isPunct(k, "{") &&
             !isPunct(k, "}")) {
        if (toks_[k].kind == TokKind::Identifier &&
            !isTypeWord(toks_[k].text) && !isIdent(k, "volatile")) {
          volatileNames_.insert(toks_[k].text);
          int paren = 0, bracket = 0;
          while (k < toks_.size()) {
            if (isPunct(k, "(")) ++paren;
            else if (isPunct(k, ")")) --paren;
            else if (isPunct(k, "[")) ++bracket;
            else if (isPunct(k, "]")) --bracket;
            else if (paren == 0 && bracket == 0 &&
                     (isPunct(k, ",") || isPunct(k, ";")))
              break;
            ++k;
          }
          ++k; // step past ',' to the next declarator (or ';' out of loop)
          continue;
        }
        ++k;
      }
    }
  }

  bool isVolatileName(const std::string &name) const {
    return volatileNames_.count(name) != 0;
  }

  void collectParamConstBounds() {
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (toks_[i].kind != TokKind::Identifier)
        continue;
      auto fit = funcs_.find(toks_[i].text);
      if (fit == funcs_.end())
        continue;
      size_t lp = nextSig(i);
      if (!isPunct(lp, "("))
        continue;
      size_t rp = match(lp, "(", ")");
      if (rp == kNPos || isPunct(nextSig(rp), "{"))
        continue; // a definition, not a call
      auto args = splitArgs(lp + 1, rp);
      const auto &params = fit->second.params;
      for (size_t p = 0; p < params.size() && p < args.size(); ++p) {
        // A conditional argument is folded to its MAX by indexExprValue;
        // using that as a proven bound could reject the always-taken safe
        // branch, so leave the guard/runtime path to handle it.
        bool conditional = false;
        for (size_t k = args[p].first; k < args[p].second; ++k) {
          if (isPunct(k, "?")) conditional = true;
          if (toks_[k].kind == TokKind::Identifier &&
              isVolatileName(toks_[k].text))
            conditional = true; // volatile arg is not a constant bound
        }
        if (conditional)
          continue;
        long v = 0;
        if (!indexExprValue(args[p].first, args[p].second, &v))
          continue;
        auto &seen = paramConstSeen_[toks_[i].text];
        auto &mx = paramConstMax_[toks_[i].text][p];
        if (!seen.count(p)) {
          mx = v;
          paramConstUnique_[toks_[i].text][p] = v;
          seen.insert(p);
        } else {
          if (v > mx)
            mx = v;
          auto uit = paramConstUnique_[toks_[i].text].find(p);
          if (uit != paramConstUnique_[toks_[i].text].end() && uit->second != v)
            paramConstUnique_[toks_[i].text].erase(uit);
        }
      }
    }
  }

  /// Upper bound of an index expression whose value comes from a call-site
  /// constant parameter (bare parameter or parameter +/- constant delta).
  /// Constants and genuinely dynamic expressions return false: the former
  /// are handled by the existing literal checks (avoiding duplicate
  /// diagnostics), the latter by the Rewriter's runtime guard.
  bool paramIndexUpperBound(size_t from, size_t to, long *high) const {
    size_t f = from, t = to;
    trim(&f, &t);
    if (f >= t)
      return false;
    const std::string *fn = enclosingFunction(f);
    if (!fn)
      return false;
    auto fit = paramConstMax_.find(*fn);
    if (fit == paramConstMax_.end())
      return false;
    const FuncSig &sig = funcs_.at(*fn);
    size_t paramTok = kNPos, paramPos = kNPos;
    for (size_t k = f; k < t; ++k) {
      if (toks_[k].kind != TokKind::Identifier)
        continue;
      for (size_t p = 0; p < sig.params.size(); ++p)
        if (sig.params[p] == toks_[k].text) {
          paramTok = k;
          paramPos = p;
          break;
        }
      if (paramTok != kNPos)
        break;
    }
    if (paramTok == kNPos)
      return false;
    auto pit = fit->second.find(paramPos);
    if (pit == fit->second.end())
      return false;
    long base = pit->second;
    if (f + 1 == t) {
      *high = base;
      return true;
    }
    if (paramTok == f && f + 2 < t &&
        (isPunct(f + 1, "+") || isPunct(f + 1, "-"))) {
      long d = 0;
      if (!indexExprValue(f + 2, t, &d))
        return false;
      *high = isPunct(f + 1, "+") ? base + d : base - d;
      return true;
    }
    if (paramTok + 1 < t && isPunct(paramTok, "+")) {
      long d = 0;
      if (!indexExprValue(paramTok + 2, t, &d))
        return false;
      *high = base + d;
      return true;
    }
    if (paramTok > f && isPunct(paramTok - 1, "+")) {
      long d = 0;
      if (!indexExprValue(f, paramTok - 1, &d))
        return false;
      *high = base + d;
      return true;
    }
    return false;
  }

  /// Provable element count and constant offset behind a subscript base at
  /// `dim`: tracked alias, pointer-to-pointer parameter, fixed/heap/VLA
  /// shape, or a pointer parameter whose extent a call site supplied.
  bool baseExtentForCheck(size_t pos, const std::string &name, size_t dim,
                          long *count, long *offset) const {
    *offset = 0;
    auto fromAlias = [&](const TrackedArrayPointer &tp) {
      if (tp.dims.empty())
        return false;
      long tpOffset = tp.offsetAt(pos);
      if (tp.rowPointer) {
        if (dim >= tp.dims.size())
          return false;
        *count = static_cast<long>(tp.dims[dim]);
        *offset = (dim == 0) ? tpOffset : 0;
      } else {
        long long total = 1;
        for (size_t d : tp.dims)
          total *= static_cast<long long>(d);
        *count = static_cast<long>(total);
        *offset = tpOffset;
      }
      return *count > 0;
    };
    auto it = arrayPtrs_.find(name);
    if (it != arrayPtrs_.end() && pos >= it->second.pos &&
        fromAlias(it->second))
      return true;
    auto pt = ptr2Params_.find(name);
    if (pt != ptr2Params_.end() && fromAlias(pt->second))
      return true;
    const std::vector<size_t> *dims = nullptr;
    if (findShape(name, pos, &dims) && !dims->empty()) {
      *count = static_cast<long>((*dims)[std::min(dim, dims->size() - 1)]);
      return *count > 0;
    }
    const std::string *fn = enclosingFunction(pos);
    if (!fn)
      return false;
    auto eit = paramExtents_.find(*fn);
    if (eit == paramExtents_.end())
      return false;
    const auto &params = funcs_.at(*fn).params;
    for (size_t p = 0; p < params.size(); ++p)
      if (params[p] == name) {
        auto e = eit->second.find(p);
        if (e == eit->second.end() || e->second == 0)
          return false;
        *count = static_cast<long>(e->second);
        return true;
      }
    return false;
  }

  /// An explicit `if (idx >= X) return;`-style guard folded through local or
  /// call-site constants makes the continuing index provably bounded.
  bool hasFoldedUpperGuard(const FuncSig &sig, const std::string &var,
                           size_t at, long extent) const {
    if (hasUpperGuard(sig, var, at, extent))
      return true;
    for (size_t k = sig.bodyOpen; k < at; ++k) {
      if (!isIdent(k, "if"))
        continue;
      size_t lp = nextSig(k);
      if (!isPunct(lp, "("))
        continue;
      size_t rp = matchIn(lp, at, "(", ")");
      if (rp == kNPos)
        continue;
      size_t v = kNPos;
      for (size_t q = lp + 1; q < rp; ++q)
        if (toks_[q].kind == TokKind::Identifier && toks_[q].text == var) {
          v = q;
          break;
        }
      if (v == kNPos)
        continue;
      size_t op = nextSig(v);
      size_t nv = nextSig(op);
      if (nv >= rp || !(isPunct(op, ">=") || isPunct(op, ">")))
        continue;
      long n = 0;
      if (!indexExprValue(nv, rp, &n))
        continue;
      size_t body = nextSig(rp);
      size_t end = isPunct(body, "{") ? matchIn(body, at, "{", "}")
                                      : stmtEnd(body);
      if (end == kNPos || end >= at)
        continue;
      for (size_t q = body; q <= end; ++q)
        if (isIdent(q, "return")) {
          long reach = isPunct(op, ">") ? n : n - 1;
          if (reach < extent)
            return true;
        }
    }
    return false;
  }

  /// A byte-like pointee (char/void/8-bit) reinterprets an element count as
  /// a byte count, so the token-level extent is in the wrong unit.  Exclude
  /// such bases from the call-site-index rule to avoid false positives on
  /// valid code (`int a[4]; char *q=(char*)a; q[9];`).  The AST byte-accurate
  /// check still covers literal indices there.
  std::set<std::string> byteCastAliases_;

  void collectByteCastAliases() {
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (!isPunct(i, "="))
        continue;
      size_t lhs = prevSig(i);
      if (lhs == kNPos || toks_[lhs].kind != TokKind::Identifier)
        continue;
      size_t r = nextSig(i);
      if (!isPunct(r, "(")) {
        // `char *p = malloc(4*sizeof(int))`: no cast, but the extent folded
        // from the allocation is in ints while p counts bytes.
        size_t star = prevSig(lhs);
        size_t typeTok =
            (star != kNPos && isPunct(star, "*")) ? prevSig(star) : kNPos;
        if (typeTok != kNPos && toks_[typeTok].kind == TokKind::Identifier) {
          const std::string &t = toks_[typeTok].text;
          if (t == "char" || t == "void" || t == "int8_t" || t == "uint8_t")
            byteCastAliases_.insert(toks_[lhs].text);
        }
        continue;
      }
      size_t close = match(r, "(", ")");
      if (close == kNPos)
        continue;
      bool byte = false, star = false;
      for (size_t k = r + 1; k < close; ++k) {
        if (isPunct(k, "*")) star = true;
        if (toks_[k].kind == TokKind::Identifier) {
          const std::string &t = toks_[k].text;
          if (t == "char" || t == "void" || t == "int8_t" || t == "uint8_t")
            byte = true;
        }
      }
      if (star && byte)
        byteCastAliases_.insert(toks_[lhs].text);
    }
  }

  void checkParamIndexSubscript(size_t i) {
    // Only dereferences and subscripts need the unevaluated-context test;
    // running it for every token made large files quadratic.
    if (!isPunct(i, "*") && toks_[i].kind != TokKind::Identifier)
      return;
    if (toks_[i].kind == TokKind::Identifier) {
      size_t lb0 = nextSig(i);
      bool bracket = isPunct(lb0, "[");
      bool deref = isPunct(lb0, ")") && isPunct(prevSig(i), "*") &&
                   isPunct(nextSig(lb0), "[");
      if (!bracket && !deref)
        return;
    }
    if (inUnevaluatedContext(i))
      return;
    // Formed dereference `*(base + idx)` (or `idx + base`).
    if (isPunct(i, "*")) {
      size_t lp = nextSig(i);
      if (!isPunct(lp, "("))
        return;
      size_t rp = match(lp, "(", ")");
      if (rp == kNPos)
        return;
      size_t base = nextSig(lp);
      if (base >= rp || toks_[base].kind != TokKind::Identifier)
        return;
      if (byteCastAliases_.count(toks_[base].text))
        return; // element unit is bytes, not the folded element count
      size_t op = nextSig(base);
      if (!isPunct(op, "+"))
        return; // backward motion cannot be bounded above by a max index
      long high = 0;
      if (!paramIndexUpperBound(op + 1, rp, &high))
        return;
      long extent = 0, offset = 0;
      if (!baseExtentForCheck(base, toks_[base].text, 0, &extent, &offset))
        return;
      // Compare the ABSOLUTE index (offset included): a negative subscript on
      // an interior pointer (`q = a+4; q[-1]`) is a valid earlier element.
      if (high + offset < 0 || high + offset >= extent)
        errorAtSafeBounds(toks_[i], "pointer index " + std::to_string(high) +
            " from call site is out of bounds of '" + toks_[base].text +
            "' of extent " + std::to_string(extent));
      return;
    }
    if (toks_[i].kind != TokKind::Identifier)
      return;
    const std::string baseName = toks_[i].text;
    size_t memberPrev = prevSig(i);
    if (memberPrev != kNPos && (isPunct(memberPrev, ".") ||
                                isPunct(memberPrev, "->")))
      return; // struct field: the extent is not reliably known here
    if (byteCastAliases_.count(baseName))
      return; // byte-granular alias: folded extent is in the wrong unit
    size_t lb = nextSig(i);
    if (isPunct(lb, ")") && isPunct(prevSig(i), "*"))
      lb = nextSig(lb); // `(*q)[k]`: q is tracked in ptr2Params_
    if (!isPunct(lb, "["))
      return;
    // The bracket of a declaration holds the extent, not an index.  In
    // particular `int a[n]` with n call-site-bounded must not be read as
    // `a[n]` OOB.  Reuse the declaration-shape test from checkSubscriptChain.
    if (constantVlaDeclPos_.count(i))
      return;
    size_t close = match(lb, "[", "]");
    if (close != kNPos) {
      size_t after = nextSig(close);
      bool declTail = isPunct(after, ";") || isPunct(after, ",") ||
                      isPunct(after, "=") || isPunct(after, "{");
      size_t prev = prevSig(i);
      bool declHead = isPunct(prev, ",") ||
                      (prev != kNPos && toks_[prev].kind == TokKind::Identifier &&
                       (isTypeWord(toks_[prev].text) ||
                        isIdent(prev, "struct") || isIdent(prev, "union")));
      if (declTail && declHead)
        return;
    }
    long extent = 0, offset = 0;
    if (!baseExtentForCheck(i, baseName, 0, &extent, &offset))
      return;
    const std::string *fn = enclosingFunction(i);
    size_t cursor = lb;
    for (size_t dim = 0; cursor < toks_.size() && isPunct(cursor, "[");
         ++dim) {
      size_t rb = match(cursor, "[", "]");
      if (rb == kNPos)
        break;
      long high = 0;
      if (paramIndexUpperBound(cursor + 1, rb, &high)) {
        long dimExtent = extent, dimOffset = offset;
        if (dim > 0 &&
            !baseExtentForCheck(i, baseName, dim, &dimExtent, &dimOffset))
          break;
        bool guarded = false;
        if (fn)
          for (size_t k = cursor + 1; k < rb; ++k)
            if (toks_[k].kind == TokKind::Identifier) {
              if (hasFoldedUpperGuard(funcs_.at(*fn), toks_[k].text, i,
                                      dimExtent)) {
                guarded = true;
                break;
              }
            }
        if (!guarded &&
            (high + dimOffset < 0 || high + dimOffset >= dimExtent)) {
          errorAtSafeBounds(toks_[cursor],
              "pointer index " + std::to_string(high) +
              " from call site is out of bounds of '" + baseName +
              "' of extent " + std::to_string(dimExtent));
          return;
        }
      }
      cursor = nextSig(rb);
    }
  }

  /// True when a declaration type specifier appears between `from` and the
  /// start of the enclosing statement/parameter-list boundary.  Used to tell
  /// a comma-separated declaration (`int a, *p;`) from a call argument
  /// (`f(a, *p)`) so the dereference check is not skipped in argument lists.
  bool hasDeclTypeBefore(size_t from) const {
    if (from == kNPos)
      return false;
    int paren = 0, bracket = 0, brace = 0;
    for (size_t k = from + 1; k > 0; --k) {
      size_t t = k - 1;
      if (isPunct(t, ")")) {
        ++paren;
      } else if (isPunct(t, "(")) {
        if (paren == 0)
          return false;
        --paren;
      } else if (isPunct(t, "]")) {
        ++bracket;
      } else if (isPunct(t, "[")) {
        if (bracket == 0)
          return false;
        --bracket;
      } else if (isPunct(t, "}")) {
        ++brace;
      } else if (isPunct(t, "{")) {
        if (brace == 0)
          return false;
        --brace;
      }
      if (paren || bracket || brace)
        continue;
      if (isPunct(t, ";"))
        return false;
      if (toks_[t].kind == TokKind::Identifier &&
          (isTypeWord(toks_[t].text) || isIdent(t, "struct") ||
           isIdent(t, "union") || isIdent(t, "enum")))
        return true;
    }
    return false;
  }

  /// True when `*id` (with the star at `star`) is a pointer declarator rather
  /// than a unary dereference.  A call argument after a comma is not a
  /// declarator, so `printf("%d", *p)` is checked.
  bool isPointerDeclaratorAt(size_t star, size_t id) const {
    size_t after = nextSig(id);
    if (!(isPunct(after, ";") || isPunct(after, ",") || isPunct(after, "=") ||
          isPunct(after, "[") || isPunct(after, ")")))
      return false;
    size_t before = prevSig(star);
    while (before != kNPos &&
           (isPunct(before, "*") || isIdent(before, "const") ||
            isIdent(before, "volatile") || isIdent(before, "restrict") ||
            isIdent(before, "__restrict") || isIdent(before, "__restrict__")))
      before = prevSig(before);
    if (before == kNPos)
      return false;
    if (toks_[before].kind == TokKind::Identifier &&
        (isTypeWord(toks_[before].text) || isIdent(before, "struct") ||
         isIdent(before, "union") || isIdent(before, "enum")))
      return true;
    if (isPunct(before, ","))
      return hasDeclTypeBefore(prevSig(before));
    return false;
  }

  /// Rules (negative index, one-past pointer, multi-dimensional bounds):
  /// check a dereference or a subscript chain through a tracked alias.  Every
  /// index and every extent used here is a compile-time constant, so valid
  /// code (unknown indices, one-past pointer formation, `p[-1]` back from a
  /// one-past pointer, reassigned pointers) is never rejected.
  void checkTrackedArrayPointer(size_t i) {
    auto it = arrayPtrs_.find(toks_[i].text);
    if (it == arrayPtrs_.end() || i < it->second.pos)
      return;
    if (inUnevaluatedContext(i))
      return;
    const TrackedArrayPointer &tp = it->second;
    if (tp.dims.empty())
      return;

    // A byte-granular alias (char*/void* cast or declaration) counts BYTES,
    // while the tracked dims count elements of the underlying array.  Reuse
    // the same byteCastAliases_ fact as checkParamIndexSubscript and
    // checkPointerToPointerSubscript and convert the extent once, so
    // `int a[4]; char *b=(char*)a; b[4]` stays in bounds while `b[36]` is
    // still rejected.  An unknown element width suppresses the diagnostic
    // rather than guessing; the AST byte-accurate check still covers those
    // sites.  Row pointers keep their row-count unit.
    long long total = 1;
    for (size_t dim : tp.dims)
      total *= static_cast<long long>(dim);
    bool byteUnit = false;
    bool scaledUnit = false;
    if (!tp.rowPointer) {
      size_t elemBytes = arrayElemBytes(tp.array, i);
      if (tp.pointeeBytes != 0 && elemBytes != 0) {
        if (elemBytes == tp.pointeeBytes) {
          scaledUnit = true;
        } else if (elemBytes % tp.pointeeBytes == 0) {
          total *= static_cast<long long>(elemBytes / tp.pointeeBytes);
          scaledUnit = true;
        } else if (tp.pointeeBytes % elemBytes == 0) {
          total /= static_cast<long long>(tp.pointeeBytes / elemBytes);
          scaledUnit = true;
        } else {
          return;
        }
      }
      if (!scaledUnit && byteCastAliases_.count(toks_[i].text)) {
        if (elemBytes == 0)
          return; // no provable byte bound
        byteUnit = true;
        total *= static_cast<long long>(elemBytes);
      }
    }

    size_t lb = nextSig(i);
    // `(*pp)[k]`: the tracked pointer is the dereferenced operand, so the
    // subscript follows the closing parenthesis rather than the identifier.
    if (isPunct(lb, ")") && isPunct(prevSig(i), "*"))
      lb = nextSig(lb);
    long tpOffset = tp.offsetAt(i);
    if (isPunct(lb, "[")) {
      if (tp.rowPointer) {
        // Pointer-to-row: the k-th subscript is checked against dims[k].
        size_t cursor = lb;
        for (size_t d = 0; d < tp.dims.size(); ++d) {
          if (!isPunct(cursor, "[")) break;
          size_t rb = match(cursor, "[", "]");
          if (rb == kNPos) break;
          long idx = 0;
          if (aliasIndexAt(cursor + 1, rb, &idx)) {
            // `int (*r)[W] = &a[K]` selects row K; the first subscript must
            // be added to K before comparing with the row count.
            long absolute = idx + (d == 0 ? tpOffset : 0);
            if (absolute < 0)
              reportNegativeAliasIndex(toks_[cursor], absolute, tp.array,
                                       toks_[i].text);
            else if (static_cast<size_t>(absolute) >= tp.dims[d])
              reportAliasOutOfBounds(toks_[cursor], absolute, tp.array,
                                     tp.dims[d], toks_[i].text);
          }
          cursor = nextSig(rb);
        }
      } else {
        // Element pointer: its absolute index is offset + subscript, checked
        // against the total number of elements (or bytes for a byte alias).
        size_t rb = match(lb, "[", "]");
        if (rb == kNPos)
          return;
        long idx = 0;
        if (!aliasIndexAt(lb + 1, rb, &idx))
          return;
        // `&p[0]` only forms a pointer; do not treat it as an access.
        if (isPunct(prevSig(i), "&"))
          return;
        long absolute = tpOffset + idx;
        if (absolute < 0)
          reportNegativeAliasIndex(toks_[lb], absolute, tp.array,
                                   toks_[i].text);
        else if (absolute >= total)
          reportAliasOutOfBounds(toks_[lb], absolute, tp.array,
                                 static_cast<size_t>(total), toks_[i].text);
      }
      return;
    }

    // Unary dereference `*p`: report only when the tracked offset itself is
    // outside the array (one-past or before the start).  Skip `T *p` decls and
    // `&*p`, which only forms the original pointer.
    if (!isPunct(prevSig(i), "*"))
      return;
    if (isPunct(prevSig(prevSig(i)), "&"))
      return;
    if (isPointerDeclaratorAt(prevSig(i), i))
      return;
    long absolute = tp.rowPointer ? 0 : tpOffset;
    long long extent =
        (byteUnit || scaledUnit) ? total : static_cast<long long>(tp.dims[0]);
    if (absolute < 0)
      reportNegativeAliasIndex(toks_[i], absolute, tp.array, toks_[i].text);
    else if (static_cast<long long>(absolute) >= extent)
      reportAliasOutOfBounds(toks_[i], absolute, tp.array,
                             static_cast<size_t>(extent), toks_[i].text);
  }

  /// One-past rule for the direct spelling `*(array + N)`: forming `array + N`
  /// is fine, but dereferencing it when N equals the constant extent is not.
  void checkDirectOnePastDeref(size_t i) {
    if (!isPunct(i, "*") || inUnevaluatedContext(i))
      return;
    if (isPunct(prevSig(i), "&")) // `&*(a + N)` only forms a pointer
      return;
    size_t lp = nextSig(i);
    if (!isPunct(lp, "("))
      return;
    size_t rp = match(lp, "(", ")");
    if (rp == kNPos)
      return;
    size_t name = nextSig(lp);
    long amount = 0;
    if (name < rp && toks_[name].kind == TokKind::Identifier) {
      size_t op = nextSig(name);
      if (!isPunct(op, "+") || !constantIndexAt(nextSig(op), rp, &amount))
        return;
    } else if (name < rp) {
      if (!number(toks_[name], &amount))
        return;
      size_t op = nextSig(name);
      if (!isPunct(op, "+"))
        return;
      name = nextSig(op);
      if (name >= rp || toks_[name].kind != TokKind::Identifier ||
          nextSig(name) != rp && nextSig(name) >= rp)
        return;
      if (nextSig(name) < rp)
        return;
    } else {
      return;
    }
    size_t extent = 0;
    if (!findExtent(toks_[name].text, i, &extent) || extent == 0)
      return;
    if (amount >= static_cast<long>(extent))
      reportAliasOutOfBounds(toks_[i], amount, toks_[name].text, extent,
                             toks_[name].text + std::string(" + ") +
                                 std::to_string(amount));
  }

  void checkPointerArithmetic(size_t i) {
    if (toks_[i].kind != TokKind::Identifier)
      return;
    if (inUnevaluatedContext(i))
      return;
    const std::vector<size_t> *dims = nullptr;
    if (!findShape(toks_[i].text, i, &dims) || dims->empty())
      return;
    long long arrayExtent = 1;
    for (size_t d : *dims)
      arrayExtent *= static_cast<long long>(d);
    if (arrayExtent <= 0)
      return;
    size_t op = nextSig(i);
    if (!isPunct(op, "+") && !isPunct(op, "-"))
      return;
    size_t numTok = nextSig(op);
    if (numTok >= toks_.size())
      return;
    long amount = 0;
    if (!number(toks_[numTok], &amount))
      return;
    size_t pointee = 0;
    size_t close = prevSig(i);
    if (close != kNPos && isPunct(close, ")")) {
      size_t open = kNPos;
      int depth = 0;
      for (size_t k = close; k > 0;) {
        k = prevSig(k);
        if (k == kNPos)
          break;
        if (isPunct(k, ")")) {
          ++depth;
        } else if (isPunct(k, "(")) {
          if (depth == 0) {
            open = k;
            break;
          }
          --depth;
        }
      }
      if (open != kNPos) {
        bool hasStar = false;
        std::string words;
        for (size_t k = open + 1; k < close; ++k) {
          if (isPunct(k, "*")) {
            hasStar = true;
            break;
          }
          if (toks_[k].kind == TokKind::Identifier &&
              isTypeWord(toks_[k].text)) {
            if (!words.empty())
              words += " ";
            words += toks_[k].text;
          }
        }
        if (hasStar)
          pointee = typeSize(words);
      }
    }
    size_t elemBytes = arrayElemBytes(toks_[i].text, i);
    if (pointee != 0 && elemBytes != 0) {
      long long scaled = arrayExtent * static_cast<long long>(elemBytes) /
                         static_cast<long long>(pointee);
      if (scaled != 0)
        arrayExtent = scaled;
    }
    if (isPunct(op, "+") && amount > arrayExtent)
      errorAt(toks_[op], "pointer arithmetic more than one past the end of '" +
                             toks_[i].text + "'");
    if (isPunct(op, "-") && amount < 0)
      errorAt(toks_[op], "pointer arithmetic before the start of '" +
                             toks_[i].text + "'");
  }

  void checkUnrelatedPointerCompare(size_t i) {
    if (!isPunct(i, "&"))
      return;
    size_t a = nextSig(i);
    size_t op = nextSig(a);
    if (a >= toks_.size() || toks_[a].kind != TokKind::Identifier ||
        !(isPunct(op, "<") || isPunct(op, "<=") || isPunct(op, ">") ||
          isPunct(op, ">=")))
      return;
    size_t amp = nextSig(op);
    if (!isPunct(amp, "&"))
      return;
    size_t b = nextSig(amp);
    if (b >= toks_.size() || toks_[b].kind != TokKind::Identifier)
      return;
    errorAt(toks_[op], "relational comparison of pointers to different "
                       "objects is undefined");
  }

  void checkEmptyInfiniteLoop(size_t i) {
    if (!isIdent(i, "while"))
      return;
    size_t lp = nextSig(i);
    if (!isPunct(lp, "("))
      return;
    size_t one = nextSig(lp);
    long value = 0;
    if (!number(toks_[one], &value) || value != 1)
      return;
    size_t rp = nextSig(one);
    if (!isPunct(rp, ")"))
      return;
    size_t body = nextSig(rp);
    if (!isPunct(body, "{"))
      return;
    size_t close = match(body, "{", "}");
    if (close != kNPos && nextSig(body) == close)
      errorAt(toks_[i], "empty infinite loop has undefined behavior; add a "
                        "volatile or atomic side effect");
  }

  void checkStaticBufferCalls() {
    static const char *const kStateful[] = {"strtok", "asctime", "gmtime",
                                            "localtime", "inet_ntoa", "strerror"};
    for (const auto &entry : funcs_) {
      for (const char *fn : kStateful) {
        unsigned count = 0;
        size_t first = kNPos, last = kNPos;
        std::map<std::string, size_t> savedAt;
        for (size_t k = entry.second.bodyOpen; k <= entry.second.bodyClose; ++k) {
          if (!isIdent(k, fn))
            continue;
          if (first == kNPos)
            first = k;
          last = k;
          ++count;
          // `v = strtok(...)` records a saved result that a later call
          // invalidates.
          size_t eq = k;
          while (eq > entry.second.bodyOpen && trivia(eq - 1))
            --eq;
          if (eq > entry.second.bodyOpen && isPunct(eq - 1, "=")) {
            size_t lhs = eq - 1;
            while (lhs > entry.second.bodyOpen && trivia(lhs - 1))
              --lhs;
            --lhs;
            if (lhs >= entry.second.bodyOpen &&
                toks_[lhs].kind == TokKind::Identifier)
              savedAt[toks_[lhs].text] = k;
          }
        }
        if (count > 1 && first != kNPos) {
          bool used_after = false;
          for (size_t k = last + 1; k <= entry.second.bodyClose; ++k)
            if (toks_[k].kind == TokKind::Identifier) {
              auto sit = savedAt.find(toks_[k].text);
              // Only a result saved by an EARLIER call is invalidated. Using
              // the variable assigned by the last call is safe.
              if (sit != savedAt.end() && sit->second < last)
                used_after = true;
            }
          const std::string msg = std::string("'") + fn +
              "' keeps static state; a second call invalidates earlier results";
          const char *kStaticStateHelp =
              "strtok uses a hidden static parsing buffer and is not thread "
              "safe; save each returned token before the next call, or use a "
              "reentrant API such as strtok_r";
          if (used_after || strict_)
            errorAt(toks_[first], msg, kStaticStateHelp);
          else
            warningAt(toks_[first], msg, kStaticStateHelp);
        }
      }
    }
  }

  void checkCtypeChar() {
    static const char *const kCtype[] = {
        "isalpha", "isdigit", "isalnum", "isspace", "islower", "isupper",
        "tolower", "toupper", "ispunct", "isxdigit", "iscntrl", "isgraph",
        "isprint", "isblank"};
    // Locals are cleared at each function body, but parameters are recorded
    // in FuncSig and survive the opening `{` of their own function.
    std::set<std::string> plainChars;
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (functionOpens_.count(i))
        plainChars.clear();
      if (isIdent(i, "char")) {
        // Only `unsigned char` is safe here.  `signed char` and plain `char`
        // (on signed-char targets) are undefined for negative values.
        bool unsignedChar = false;
        for (size_t back = i; back > 0;) {
          --back;
          if (isPunct(back, ";") || isPunct(back, "{") ||
              isPunct(back, "}") || isPunct(back, ","))
            break;
          if (isIdent(back, "unsigned"))
            unsignedChar = true;
        }
        if (unsignedChar)
          continue;
        size_t name = nextSig(i);
        while (isPunct(name, "*") ||
               isIdent(name, "restrict") || isIdent(name, "__restrict") ||
               isIdent(name, "__restrict__"))
          name = nextSig(name);
        if (name < toks_.size() && toks_[name].kind == TokKind::Identifier)
          plainChars.insert(toks_[name].text);
        continue;
      }
      if (toks_[i].kind != TokKind::Identifier)
        continue;
      bool ctype = false;
      for (const char *fn : kCtype)
        if (toks_[i].text == fn) {
          ctype = true;
          break;
        }
      if (!ctype || !isPunct(nextSig(i), "("))
        continue;
      size_t lp = nextSig(i);
      size_t rp = match(lp, "(", ")");
      if (rp == kNPos || isPunct(nextSig(rp), "{"))
        continue; // a declaration/definition, not a call
      auto args = splitArgs(lp + 1, rp);
      if (args.empty())
        continue;
      size_t from = args.front().first, to = args.front().second;
      size_t id = kNPos, plainTokens = 0;
      bool beforeStar = false, afterIndex = false;
      for (size_t k = from; k < to; ++k) {
        if (trivia(k))
          continue;
        ++plainTokens;
        if (isPunct(k, "*") && (id == kNPos))
          beforeStar = true;
        if (isPunct(k, "[") && id != kNPos)
          afterIndex = true;
        if (toks_[k].kind == TokKind::Identifier && id == kNPos)
          id = k;
      }
      if (id == kNPos || !(plainTokens == 1 || beforeStar || afterIndex))
        continue;
      const std::string &name = toks_[id].text;
      bool bad = plainChars.count(name) != 0;
      if (!bad) {
        const std::string *host = enclosingFunction(i);
        if (host) {
          auto it = funcs_.find(*host);
          if (it != funcs_.end() && it->second.charParams.count(name))
            bad = true;
        }
      }
      if (bad)
        errorAt(toks_[id],
                "cast a plain char to unsigned char before <ctype.h>");
    }
  }

  // getenv() returns a pointer into the environ table; any later mutation of
  // the environment (setenv/putenv/unsetenv and their cplus_* wrappers) may
  // reallocate that table, leaving earlier results dangling.
  static bool isEnvMutator(const std::string &name) {
    static const char *const kNames[] = {
        "setenv", "putenv", "unsetenv", "cplus_setenv", "cplus_putenv",
        "cplus_unsetenv"};
    for (const char *n : kNames)
      if (name == n)
        return true;
    return false;
  }

  void checkGetenvInvalidation() {
    for (const auto &entry : funcs_) {
      const FuncSig &sig = entry.second;
      if (sig.bodyClose == kNPos || sig.bodyClose >= toks_.size())
        continue;
      std::map<std::string, size_t> saved;
      for (size_t k = sig.bodyOpen; k <= sig.bodyClose; ++k) {
        if (!isIdent(k, "getenv") || !isPunct(nextSig(k), "("))
          continue;
        size_t eq = k;
        while (eq > sig.bodyOpen && trivia(eq - 1)) --eq;
        if (eq <= sig.bodyOpen || !isPunct(eq - 1, "="))
          continue;
        // The saved name is the identifier immediately before `=`.  Do not
        // walk backwards past it: that would skip over `*p = getenv(...)`
        // and pick an unrelated token from the declaration/statement.
        size_t name = k;
        while (name > sig.bodyOpen) {
          --name;
          if (trivia(name) || isPunct(name, "="))
            continue;
          break;
        }
        if (name < sig.bodyOpen || toks_[name].kind != TokKind::Identifier)
          continue;
        static const char *const kTypes[] = {
            "char", "int", "const", "unsigned", "signed", "static", "void",
            "long", "short", "struct", "size_t", "return"};
        bool typeWord = false;
        for (const char *t : kTypes)
          if (toks_[name].text == t) {
            typeWord = true;
            break;
          }
        if (!typeWord && !saved.count(toks_[name].text))
          saved[toks_[name].text] = k;
      }
      if (saved.empty())
        continue;

      for (size_t k = sig.bodyOpen; k <= sig.bodyClose; ++k) {
        if (toks_[k].kind != TokKind::Identifier || inDirectiveLine(k))
          continue;
        const std::string &word = toks_[k].text;
        // Only environment MUTATORS (setenv/putenv/unsetenv) can invalidate
        // previously returned getenv pointers. A second getenv() lookup is
        // read-only and does not reallocate environ (POSIX getenv).
        if (!isEnvMutator(word))
          continue;
        size_t lp = nextSig(k);
        if (!isPunct(lp, "("))
          continue;
        size_t rp = match(lp, "(", ")");
        if (rp == kNPos)
          continue;
        bool used = false;
        for (size_t u = rp + 1; u <= sig.bodyClose; ++u) {
          if (toks_[u].kind != TokKind::Identifier)
            continue;
          auto it = saved.find(toks_[u].text);
          if (it != saved.end() && it->second < k) {
            used = true;
            break;
          }
        }
        if (!used)
          continue;
        bool reported = false;
        for (const auto &item : saved) {
          if (item.second >= k)
            continue;
          errorAt(toks_[item.second],
                  "getenv result '" + item.first + "' may dangle after " +
                      word + " reallocates environ");
          reported = true;
        }
        if (reported)
          break; // one diagnostic per invalidation site
      }
    }
  }

  void checkUncheckedIo() {
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (!(isIdent(i, "fread") || isIdent(i, "fwrite")))
        continue;
      size_t lp = nextSig(i);
      if (!isPunct(lp, "("))
        continue;
      size_t rp = match(lp, "(", ")");
      if (rp == kNPos || !isPunct(nextSig(rp), ";"))
        continue;
      // A bare statement starts after ';', '{' or '}'.  An initializer,
      // argument to another call, condition, or assignment already uses the
      // return value and must not be reported.
      size_t prev = i == 0 ? kNPos : i - 1;
      while (prev != kNPos && trivia(prev)) {
        if (prev == 0) { prev = kNPos; break; }
        --prev;
      }
      if (prev == kNPos || isPunct(prev, ";") || isPunct(prev, "{") ||
          isPunct(prev, "}"))
        errorAt(toks_[i], "check the return value of " + toks_[i].text);
    }
  }

  std::string baseName(size_t from, size_t to) const {
    for (size_t k = from; k < to; ++k)
      if (toks_[k].kind == TokKind::Identifier)
        return toks_[k].text; // first identifier: E.field -> E, str + 2 -> str
    return std::string();
  }

  /// Spelling of a token range with whitespace and comments removed, so that
  /// `s -> buf` and `arr [ i ]` normalise to `s->buf` and `arr[i]`.
  std::string exprText(size_t from, size_t to) const {
    std::string out;
    for (size_t k = from; k < to && k < toks_.size(); ++k) {
      if (trivia(k))
        continue;
      out += toks_[k].text;
    }
    return out;
  }

  /// Start token of the lvalue expression that ends just before `end`.
  /// Walks back over identifiers, `->`, `.`, `*` and bracketed subscripts.
  size_t lvalueStart(size_t end) const {
    int depth = 0;
    size_t start = end;
    while (start > 0) {
      size_t k = start - 1;
      if (trivia(k)) { --start; continue; }
      if (toks_[k].kind == TokKind::Identifier) {
        // A statement keyword ends the expression: `return p = realloc(..)`
        // assigns to `p`, not to `return p`.
        if (isControlKeyword(toks_[k].text))
          break;
        --start;
        continue;
      }
      if (toks_[k].kind == TokKind::Number) { --start; continue; }
      if (isPunct(k, "]")) { ++depth; --start; continue; }
      if (isPunct(k, "[")) {
        if (depth == 0)
          break;
        --depth;
        --start;
        continue;
      }
      if (depth == 0 &&
          (isPunct(k, "->") || isPunct(k, ".") || isPunct(k, "*"))) {
        --start;
        continue;
      }
      break;
    }
    return start;
  }

  /// Keywords that never form part of an lvalue expression.
  static bool isControlKeyword(const std::string &text) {
    static const char *const kWords[] = {
        "return", "if",    "else",  "while",  "for",    "do",     "switch",
        "case",   "default", "break", "continue", "goto", "sizeof"};
    for (const char *word : kWords)
      if (text == word)
        return true;
    return false;
  }

  /// memcpy with overlapping source/destination is undefined; memmove is the
  /// correct API.
  void checkMemcpyOverlap() {
    struct Pointer {
      std::string base;
      long long offset = 0; // bytes from the base, not pointer elements
      size_t elemBytes = 0;
    };
    std::map<std::string, Pointer> aliases;

    // Pointer arithmetic is scaled by the operand's pointee type.  Unknown
    // types stay silent rather than guessing a byte width.
    auto pointerTypeBytes = [&](size_t from, size_t to) {
      std::string type;
      size_t stars = 0;
      for (size_t k = from; k < to; ++k) {
        if (trivia(k))
          continue;
        if (isPunct(k, "*")) {
          ++stars;
        } else if (toks_[k].kind == TokKind::Identifier &&
                   isTypeWord(toks_[k].text)) {
          if (!type.empty())
            type += " ";
          type += toks_[k].text;
        } else {
          return size_t{0};
        }
      }
      return stars == 1 ? typeSize(type) : size_t{0};
    };

    auto declaredPointerBytes = [&](size_t lhs) {
      size_t begin = lhs;
      while (begin > 0) {
        --begin;
        if (trivia(begin))
          continue;
        if (isPunct(begin, ";") || isPunct(begin, "{") ||
            isPunct(begin, "}") || isPunct(begin, "(") ||
            isPunct(begin, ","))
          break;
      }
      return pointerTypeBytes(begin + 1, lhs);
    };

    auto addOffset = [](long long *offset, long amount, size_t width,
                        bool add) {
      if (width == 0)
        return false;
      const __int128 delta = static_cast<__int128>(amount) * width;
      const __int128 value = static_cast<__int128>(*offset) +
                             (add ? delta : -delta);
      if (value < LLONG_MIN || value > LLONG_MAX)
        return false;
      *offset = static_cast<long long>(value);
      return true;
    };

    // `char s[] = "text";` carries no explicit extent, so findShape() cannot
    // see it, but the literal still fixes the element width.  Resolving the
    // array here lets pointer arithmetic on it keep a known byte scale.
    auto stringArrayElemBytes = [&](const std::string &name, size_t pos,
                                     size_t *elemBytes) -> bool {
      for (size_t i = 0; i < toks_.size(); ++i) {
        if (toks_[i].kind != TokKind::Identifier || toks_[i].text != name)
          continue;
        if (i > pos)
          continue;
        size_t scopeEnd = enclosingScopeEnd(i);
        if (scopeEnd != kNPos && pos > scopeEnd)
          continue;
        size_t lb = nextSig(i);
        if (lb >= toks_.size() || !isPunct(lb, "["))
          continue;
        size_t rb = matchIn(lb, toks_.size(), "[", "]");
        if (rb == kNPos)
          continue;
        size_t inner = nextSig(lb);
        if (inner > rb)
          continue;
        if (inner != rb)
          continue; // an explicit extent is handled by findShape()
        size_t eq = nextSig(rb);
        if (!isPunct(eq, "="))
          continue;
        size_t lit = nextSig(eq);
        if (lit >= toks_.size() || toks_[lit].kind != TokKind::StringLit)
          continue;
        size_t typeTok = prevSig(i);
        if (typeTok == kNPos || toks_[typeTok].kind != TokKind::Identifier)
          continue;
        size_t width = typeSize(toks_[typeTok].text);
        if (width != 1)
          continue; // only a byte-wide element type holds a string literal
        *elemBytes = width;
        return true;
      }
      return false;
    };

    // Resolve only expressions whose base and constant byte offset are known:
    // an array, &array[k], a prior local alias, or one of those +/- a constant.
    auto parsePointer = [&](size_t from, size_t to, const auto &self,
                           Pointer *out) -> bool {
      trim(&from, &to);
      if (from >= to)
        return false;
      size_t castBytes = 0;
      if (isPunct(from, "(")) {
        size_t close = kNPos;
        if (castClose(from, to, &close))
          castBytes = pointerTypeBytes(from + 1, close);
      }
      from = stripCast(from, to);
      if (from >= to)
        return false;

      if (isPunct(from, "&")) {
        size_t id = nextSig(from);
        size_t lb = nextSig(id);
        if (id >= to || lb >= to || !isPunct(lb, "["))
          return false;
        size_t rb = matchIn(lb, to, "[", "]");
        long index = 0;
        if (rb == kNPos || nextSig(rb) < to ||
            !constantIndexAt(lb + 1, rb, &index))
          return false;
        const std::vector<size_t> *dims = nullptr;
        if (findShape(toks_[id].text, id, &dims) && !dims->empty()) {
          out->base = toks_[id].text;
          out->elemBytes = arrayElemBytes(out->base, from);
          if (out->elemBytes == 0) {
            size_t width = 0;
            if (stringArrayElemBytes(toks_[id].text, id, &width))
              out->elemBytes = width;
          }
        } else {
          size_t width = 0;
          if (!stringArrayElemBytes(toks_[id].text, id, &width))
            return false;
          out->base = toks_[id].text;
          out->elemBytes = width;
        }
        return addOffset(&out->offset, index, out->elemBytes, true);
      }

      if (toks_[from].kind != TokKind::Identifier)
        return false;
      const std::string &name = toks_[from].text;
      size_t after = nextSig(from);
      Pointer base;
      const std::vector<size_t> *dims = nullptr;
      if (findShape(name, from, &dims) && !dims->empty()) {
        base.base = name;
        base.elemBytes = arrayElemBytes(name, from);
        if (base.elemBytes == 0) {
          size_t width = 0;
          if (stringArrayElemBytes(name, from, &width))
            base.elemBytes = width;
        }
      } else {
        size_t width = 0;
        if (stringArrayElemBytes(name, from, &width)) {
          base.base = name;
          base.elemBytes = width;
        } else {
          auto alias = aliases.find(name);
          if (alias == aliases.end())
            return false;
          base = alias->second;
        }
      }
      if (base.elemBytes == 0)
        return false;

      *out = base;
      if (after >= to)
        return true;
      if (!isPunct(after, "+") && !isPunct(after, "-"))
        return false;
      long amount = 0;
      size_t amountEnd = to;
      for (size_t k = after + 1; k < to; ++k)
        if (isPunct(k, ")") || isPunct(k, ";") || isPunct(k, ",")) {
          amountEnd = k;
          break;
        }
      if (!constantIndexAt(after + 1, amountEnd, &amount))
        return false;
      const size_t width = castBytes ? castBytes : base.elemBytes;
      if (!addOffset(&out->offset, amount, width, isPunct(after, "+")))
        return false;
      out->elemBytes = width;
      return true;
    };

    for (size_t i = 0; i < toks_.size(); ++i) {
      if (isPunct(i, "=")) {
        size_t lhs = prevSig(i);
        if (lhs == kNPos || toks_[lhs].kind != TokKind::Identifier ||
            isWriteThroughObject(lhs))
          continue;
        const std::string &name = toks_[lhs].text;
        Pointer value;
        size_t rhs = nextSig(i);
        if (parsePointer(rhs, stmtEnd(rhs), parsePointer, &value)) {
          const size_t declared = declaredPointerBytes(lhs);
          if (declared != 0)
            value.elemBytes = declared;
          else {
            auto prior = aliases.find(name);
            if (prior == aliases.end() || prior->second.elemBytes == 0) {
              aliases.erase(name);
              continue;
            }
            value.elemBytes = prior->second.elemBytes;
          }
          aliases[name] = std::move(value);
        } else {
          aliases.erase(name);
        }
        continue;
      }

      if (!isIdent(i, "memcpy"))
        continue;
      size_t lp = nextSig(i);
      if (!isPunct(lp, "("))
        continue;
      size_t rp = match(lp, "(", ")");
      if (rp == kNPos)
        continue;
      auto args = splitArgs(lp + 1, rp);
      if (args.size() < 3)
        continue;
      long bytes = 0;
      const bool sizeKnown =
          indexExprValue(args[2].first, args[2].second, &bytes);
      // `sizeof` of a complete type is never zero, so a copy sized by sizeof
      // always moves at least one byte even when the exact count is unknown.
      size_t sizeFrom = args[2].first, sizeTo = args[2].second;
      trim(&sizeFrom, &sizeTo);
      const bool sizePositive =
          (sizeKnown && bytes > 0) || isIdent(sizeFrom, "sizeof");
      if (!sizePositive)
        continue; // an unknown or empty copy cannot overlap

      Pointer dst, src;
      bool overlap = false;
      if (sizeKnown && bytes > 0 &&
          parsePointer(args[0].first, args[0].second, parsePointer, &dst) &&
          parsePointer(args[1].first, args[1].second, parsePointer, &src) &&
          dst.base == src.base) {
        const __int128 dstEnd = static_cast<__int128>(dst.offset) + bytes;
        const __int128 srcEnd = static_cast<__int128>(src.offset) + bytes;
        overlap = dst.offset < srcEnd && src.offset < dstEnd;
      }
      // Identical expressions still overlap even when their base is unknown.
      if (!overlap && !join(args[0].first, args[0].second).empty() &&
          join(args[0].first, args[0].second) ==
              join(args[1].first, args[1].second))
        overlap = true;
      if (overlap)
        errorAt(toks_[i], "memcpy source and destination overlap; use memmove");
    }
  }

  std::string prevSafe(size_t i) const {
    if (i == 0) return std::string();
    size_t p = i - 1;
    while (p > 0 && trivia(p)) --p;
    return toks_[p].text;
  }

  void collectGlobals() {
    int depth = 0;
    int parenDepth = 0;
    static const char *const kTypes[] = {
        "int", "char", "short", "long", "float", "double", "void",
        "unsigned", "signed", "struct", "union", "enum", "static",
        "volatile", "const", "size_t", "_Atomic"};
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (isPunct(i, "{")) { ++depth; continue; }
      if (isPunct(i, "}")) { --depth; continue; }
      if (isPunct(i, "(")) { ++parenDepth; continue; }
      if (isPunct(i, ")")) {
        if (parenDepth > 0)
          --parenDepth;
        continue;
      }
      if (depth != 0 || parenDepth != 0 ||
          toks_[i].kind != TokKind::Identifier)
        continue;
      size_t next = nextSig(i);
      if (next >= toks_.size() || isPunct(next, "("))
        continue;
      size_t prev = i == 0 ? kNPos : i - 1;
      while (prev != kNPos && trivia(prev)) {
        if (prev == 0) { prev = kNPos; break; }
        --prev;
      }
      bool afterType = false;
      size_t typePrev = prev;
      while (typePrev != kNPos &&
             (isPunct(typePrev, "*") || isIdent(typePrev, "const") ||
              isIdent(typePrev, "volatile") || isIdent(typePrev, "restrict")))
        typePrev = prevSig(typePrev);
      if (typePrev != kNPos && toks_[typePrev].kind == TokKind::Identifier) {
        for (const char *type : kTypes)
          if (toks_[typePrev].text == type) {
            afterType = true;
            break;
          }
        // `static struct counter g;`: prev is the tag, not a type keyword.
        size_t tagKw = prevSig(typePrev);
        if (!afterType && tagKw != kNPos &&
            (isIdent(tagKw, "struct") || isIdent(tagKw, "union") ||
             isIdent(tagKw, "enum")))
          afterType = true;
      }
      bool isThreadLocal = false;
      size_t tscan = i;
      while (tscan > 0) {
        --tscan;
        if (isPunct(tscan, ";") || isPunct(tscan, "}"))
          break;
        if (isIdent(tscan, "_Thread_local") || isIdent(tscan, "thread_local") ||
            isIdent(tscan, "__thread"))
          isThreadLocal = true;
      }
      // Each thread has its own instance of a thread-local object, so it is
      // never a shared global between threads.
      if (!isThreadLocal &&
          (afterType ||
           (prev != kNPos && (isPunct(prev, ";") || isPunct(prev, "}")))))
        globals_.insert(toks_[i].text);
        bool isVolatile = false;
        size_t scan = i;
        while (scan > 0) {
          --scan;
          if (isPunct(scan, ";") || isPunct(scan, "}"))
            break;
          if (isIdent(scan, "volatile"))
            isVolatile = true;
        }
        if (isVolatile)
          volatileGlobals_.insert(toks_[i].text);
        bool isAtomic = false;
        size_t ascan = i;
        while (ascan > 0) {
          --ascan;
          if (isPunct(ascan, ";") || isPunct(ascan, "}"))
            break;
          if (isIdent(ascan, "_Atomic") || isIdent(ascan, "atomic_int") ||
              isIdent(ascan, "atomic_long") || isIdent(ascan, "atomic_flag"))
            isAtomic = true;
        }
        if (isAtomic)
          atomicGlobals_.insert(toks_[i].text);
    }
  }

  /// The C and C+ thread creation APIs.  All of them start a thread that runs
  /// concurrently with the creating thread.
  static bool isThreadSpawnName(const std::string &name) {
    static const char *const kNames[] = {
        "pthread_create", "cplus_pthread_create", "thrd_create",
        "cplus_thrd_create", "thread_start"};
    for (const char *n : kNames)
      if (name == n)
        return true;
    return false;
  }

  /// True when the token at `i` sits on a preprocessor directive line.  A
  /// `#define pthread_create my_create` must not look like a thread spawn.
  bool inDirectiveLine(size_t i) const {
    for (size_t k = i; k > 0 && toks_[k].line == toks_[i].line; --k)
      if (isPunct(k - 1, "#"))
        return true;
    return false;
  }

  /// A call site of one of the thread creation APIs.
  struct SpawnSite {
    size_t pos = 0;            // token index of the call
    std::string entry;         // entry function, when identifiable
    std::string host;          // function whose body contains the call
  };

  /// True when `i` is a real call of one of the thread creation APIs (not a
  /// declaration, a macro definition or a mention in a comment).  `lp` is
  /// the token index of the call's opening parenthesis.
  bool threadSpawnCall(size_t i, size_t *lp) const {
    if (i >= toks_.size() || toks_[i].kind != TokKind::Identifier ||
        inDirectiveLine(i))
      return false;
    size_t open = kNPos;
    if (isThreadSpawnName(toks_[i].text)) {
      open = nextSig(i);
    } else if (isIdent(i, "thread") && isPunct(nextSig(i), "::") &&
               isIdent(nextSig(nextSig(i)), "start")) {
      open = nextSig(nextSig(nextSig(i)));
    } else {
      return false;
    }
    if (!isPunct(open, "("))
      return false;
    size_t rp = match(open, "(", ")");
    if (rp == kNPos || isPunct(nextSig(rp), "{"))
      return false;
    *lp = open;
    return true;
  }

  /// Every thread creation call in the translation unit.  The entry function
  /// is the first argument that names a function defined in this unit, which
  /// covers the differing argument positions of pthread_create, thrd_create
  /// and the C+ wrappers.
  std::vector<SpawnSite> collectThreadSpawns() const {
    std::vector<SpawnSite> sites;
    for (size_t i = 0; i < toks_.size(); ++i) {
      size_t lp = kNPos;
      if (!threadSpawnCall(i, &lp))
        continue;
      size_t rp = match(lp, "(", ")");
      SpawnSite site;
      site.pos = i;
      const std::string *host = enclosingFunction(i);
      if (host)
        site.host = *host;
      for (const auto &arg : splitArgs(lp + 1, rp)) {
        // `&thread_id` is an out-parameter, not a worker entrypoint.
        if (isPunct(nextSig(arg.first), "&"))
          continue;
        std::string name = baseName(arg.first, arg.second);
        if (!name.empty() && funcs_.count(name)) {
          site.entry = name;
          break;
        }
      }
      sites.push_back(site);
    }
    return sites;
  }

  /// Synchronisation primitives.  Only these exact names count: a substring
  /// match on "lock" would let `clock()`, `block` or `block_size` silently
  /// disable every race diagnostic.
  static bool isLockAcquireName(const std::string &name) {
    static const char *const kNames[] = {
        "pthread_mutex_lock",   "pthread_mutex_trylock",
        "pthread_rwlock_rdlock", "pthread_rwlock_wrlock",
        "pthread_spin_lock",    "pthread_spin_trylock",
        "cplus_mutex_lock",     "cplus_mutex_trylock",
        "mutex_lock",           "mutex_trylock",
        "mtx_lock",             "mtx_trylock",
        "cplus_sema_lock",      "sem_wait"};
    for (const char *n : kNames)
      if (name == n)
        return true;
    return false;
  }

  static bool isLockReleaseName(const std::string &name) {
    static const char *const kNames[] = {
        "pthread_mutex_unlock", "pthread_rwlock_unlock",
        "pthread_spin_unlock",  "cplus_mutex_unlock",
        "mutex_unlock",         "mtx_unlock",
        "cplus_sema_unlock",    "sem_post"};
    for (const char *n : kNames)
      if (name == n)
        return true;
    return false;
  }

  /// RAII guard types.  They hold the lock for the whole enclosing scope.
  static bool isScopeGuardName(const std::string &name) {
    static const char *const kNames[] = {
        "lock_guard", "unique_lock", "scoped_lock", "mutex_guard",
        "Guard", "guard", "Lock", "MutexGuard"};
    for (const char *n : kNames)
      if (name == n)
        return true;
    return false;
  }

  /// True when the identifier at `i` introduces a declared object, which is
  /// how a guard type is used: `Guard g(m);`.  `int guard = 0;` is a plain
  /// variable and must not count as synchronisation.
  bool declaresObject(size_t i) const {
    size_t next = nextSig(i);
    if (next >= toks_.size())
      return false;
    if (toks_[next].kind == TokKind::Identifier)
      return true;
    return isPunct(next, "<");
  }

  static bool isWritePunctToken(const std::string &text) {
    return text == "=" || text == "++" || text == "--" || text == "+=" ||
           text == "-=" || text == "*=" || text == "/=" || text == "%=" ||
           text == "|=" || text == "&=" || text == "^=";
  }

  /// Parameter slots a function directly writes through: `*p = ...`,
  /// `p->field++`, `p[i] = ...`.
  std::set<unsigned> writtenParamSlots(const FuncSig &sig) const {
    std::set<unsigned> out;
    if (sig.bodyClose == kNPos)
      return out;
    for (unsigned pi = 0; pi < sig.params.size(); ++pi) {
      const std::string &pn = sig.params[pi];
      if (pn.empty() || pi >= sig.pointerParam.size() ||
          !sig.pointerParam[pi])
        continue; // by-value parameters cannot write the caller's object
      for (size_t k = sig.bodyOpen; k <= sig.bodyClose; ++k) {
        if (!isIdent(k, pn))
          continue;
        size_t prev = prevSig(k);
        if (prev != kNPos &&
            (isPunct(prev, ".") || isPunct(prev, "->")))
          continue; // a field that happens to share the parameter's name
        bool through = prev != kNPos && isPunct(prev, "*");
        size_t n = nextSig(k);
        for (int step = 0; step < 8 && n != kNPos && n < toks_.size();
             ++step) {
          if (isPunct(n, "->") || isPunct(n, ".")) {
            through = true;
            n = nextSig(n); // field name
            if (n != kNPos)
              n = nextSig(n);
            continue;
          }
          if (isPunct(n, "[")) {
            size_t close = matchIn(n, sig.bodyClose, "[", "]");
            if (close == kNPos || close > sig.bodyClose)
              break;
            through = true;
            n = nextSig(close);
            continue;
          }
          break;
        }
        if (through && n != kNPos && n < toks_.size() &&
            isWritePunctToken(toks_[n].text)) {
          out.insert(pi);
          break;
        }
      }
    }
    return out;
  }

  /// Shared globals that a function body writes without holding a lock.  The
  /// map holds the token index of the first such write per global.  One level
  /// of callee write effects is followed so `bump(&g)` is treated like a
  /// direct write to `g`.
  std::map<std::string, size_t> unsynchronizedGlobalWrites(
      const FuncSig &sig, int depth = 0) const {
    std::map<std::string, size_t> writes;
    if (sig.bodyClose == kNPos)
      return writes;
    int held = 0;
    for (size_t k = sig.bodyOpen; k <= sig.bodyClose; ++k) {
      if (toks_[k].kind != TokKind::Identifier)
        continue;
      const std::string &word = toks_[k].text;
      if (isScopeGuardName(word) && declaresObject(k)) {
        held = 1; // the guard is released when the scope ends
        continue;
      }
      if (isLockAcquireName(word) || (isScopeGuardName(word) &&
                                      isPunct(nextSig(k), "("))) {
        ++held;
        continue;
      }
      if (isLockReleaseName(word)) {
        if (held > 0)
          --held;
        continue;
      }
      if (depth == 0 && held == 0 && isPunct(nextSig(k), "(")) {
        auto fit = funcs_.find(word);
        if (fit != funcs_.end() && word != "main") {
          size_t lp = nextSig(k);
          size_t rp = match(lp, "(", ")");
          if (rp != kNPos && rp < toks_.size()) {
            for (const auto &cw :
                 unsynchronizedGlobalWrites(fit->second, depth + 1))
              if (!writes.count(cw.first))
                writes[cw.first] = k;
            std::set<unsigned> pslots = writtenParamSlots(fit->second);
            if (!pslots.empty()) {
              auto args = splitArgs(lp + 1, rp);
              for (unsigned slot : pslots) {
                if (slot >= args.size())
                  continue;
                std::string g;
                for (size_t z = args[slot].first; z < args[slot].second;
                     ++z) {
                  if (trivia(z) || toks_[z].kind != TokKind::Identifier)
                    continue;
                  if (globals_.count(toks_[z].text)) {
                    g = toks_[z].text;
                    break;
                  }
                }
                if (!g.empty() && !writes.count(g))
                  writes[g] = k;
              }
            }
          }
        }
      }
      if (!globals_.count(word) || volatileGlobals_.count(word) ||
          atomicGlobals_.count(word))
        continue;
      size_t next = nextSig(k);
      bool write = isPunct(next, "=") || isPunct(next, "++") ||
                   isPunct(next, "--") || isPunct(next, "+=") ||
                   isPunct(next, "-=") || isPunct(next, "*=") ||
                   isPunct(next, "/=") || isPunct(next, "%=") ||
                   isPunct(next, "|=") || isPunct(next, "&=") ||
                   isPunct(next, "^=");
      if (write && held == 0 && !writes.count(word))
        writes[word] = k;
    }
    return writes;
  }

  /// A conservative check: a thread entry function that writes a global
  /// without taking any C+ lock is a data race.
  void checkDataRaces() {
    collectGlobals();
    std::vector<SpawnSite> spawns = collectThreadSpawns();
    if (spawns.empty())
      return;
    std::map<std::string, int> workerCounts;
    std::map<std::string, std::vector<std::string>> spawnHosts;
    for (const auto &site : spawns) {
      if (site.entry.empty())
        continue;
      ++workerCounts[site.entry];
      spawnHosts[site.entry].push_back(site.host);
    }
    for (const auto &entry : funcs_) {
      const std::string &worker = entry.first;
      auto countIt = workerCounts.find(worker);
      if (countIt == workerCounts.end())
        continue;
      const FuncSig &sig = entry.second;
      std::map<std::string, size_t> writes = unsynchronizedGlobalWrites(sig);
      if (writes.empty())
        continue;
      for (const auto &write : writes) {
        const std::string &global = write.first;
        // Two workers on the same entry always race.  A single worker still
        // races with the thread that started it when both touch the global.
        bool concurrent = countIt->second >= 2;
        if (!concurrent) {
          for (const auto &host : spawnHosts[worker]) {
            auto hostIt = funcs_.find(host);
            if (hostIt == funcs_.end())
              continue;
            if (unsynchronizedGlobalWrites(hostIt->second).count(global))
              concurrent = true;
          }
          if (!concurrent) {
            auto mainIt = funcs_.find("main");
            if (mainIt != funcs_.end() &&
                unsynchronizedGlobalWrites(mainIt->second).count(global))
              concurrent = true;
          }
        }
        if (concurrent)
          errorAt(toks_[write.second],
                  "unsynchronized write to shared global '" + global +
                      "' in thread function '" + worker + "'");
      }
    }
  }

  void checkPointerLeaks() {
    std::map<std::string, bool> live;
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (functionOpens_.count(i))
        live.clear();
      if (isPunct(i, "=")) {
        size_t lhs = i == 0 ? kNPos : i - 1;
        while (lhs != kNPos && trivia(lhs)) {
          if (lhs == 0) { lhs = kNPos; break; }
          --lhs;
        }
        if (lhs == kNPos || toks_[lhs].kind != TokKind::Identifier)
          continue;
        size_t before = lhs == 0 ? kNPos : lhs - 1;
        while (before != kNPos && trivia(before)) {
          if (before == 0) { before = kNPos; break; }
          --before;
        }
        bool declarationStar = false;
        if (isPunct(before, "*") && before != kNPos) {
          size_t typeTok = before == 0 ? kNPos : before - 1;
          while (typeTok != kNPos && trivia(typeTok)) {
            if (typeTok == 0) { typeTok = kNPos; break; }
            --typeTok;
          }
          if (typeTok != kNPos && toks_[typeTok].kind == TokKind::Identifier) {
            static const char *const kTypes[] = {
                "int", "char", "short", "long", "float", "double", "void",
                "unsigned", "signed", "struct", "union", "enum", "const",
                "static", "volatile", "size_t"};
            for (const char *type : kTypes)
              if (toks_[typeTok].text == type) {
                declarationStar = true;
                break;
              }
          }
        }
        if (before != kNPos &&
            ((isPunct(before, "*") && !declarationStar) ||
             isPunct(before, ".") || isPunct(before, "->")))
          continue; // assignment through the pointer, not to the pointer
        const std::string name = toks_[lhs].text;
        size_t rhs = nextSig(i);
        std::string alloc = allocatorName(rhs);
        size_t reallocArg = nextSig(nextSig(rhs));
        bool reallocSelf = isIdent(rhs, "cplus_realloc") &&
                           (alloc == "cplus_realloc") &&
                           reallocArg < toks_.size() &&
                           toks_[reallocArg].kind == TokKind::Identifier &&
                           toks_[reallocArg].text == name;
        if (live[name] && !reallocSelf)
          errorAt(toks_[lhs], "reassigning pointer '" + name +
                                  "' would leak its live allocation");
        if (isAllocator(alloc)) {
          live[name] = true;
          continue;
        }
        if (live[name] && !reallocSelf)
          live[name] = false;
      }
      if (isIdent(i, "cplus_release") || isIdent(i, "free")) {
        size_t lp = nextSig(i);
        size_t rp = match(lp, "(", ")");
        if (rp != kNPos) {
          std::string released;
          for (size_t k = lp + 1; k < rp; ++k)
            if (toks_[k].kind == TokKind::Identifier)
              released = toks_[k].text; // handles self->field
          if (!released.empty())
            live[released] = false;
        }
      }
    }
  }

  std::vector<std::pair<size_t, size_t>> splitArgs(size_t from,
                                                    size_t to) const {
    std::vector<std::pair<size_t, size_t>> out;
    int paren = 0, bracket = 0, brace = 0;
    size_t start = from;
    for (size_t k = from; k < to; ++k) {
      if (isPunct(k, "(")) ++paren;
      else if (isPunct(k, ")")) --paren;
      else if (isPunct(k, "[")) ++bracket;
      else if (isPunct(k, "]")) --bracket;
      else if (isPunct(k, "{")) ++brace;
      else if (isPunct(k, "}")) --brace;
      else if (isPunct(k, ",") && paren == 0 && bracket == 0 && brace == 0) {
        out.push_back({start, k});
        start = k + 1;
      }
    }
    out.push_back({start, to});
    return out;
  }

  /// Record function parameter names so literal call arguments can be
  /// propagated into allocation sizes inside those functions.
  void collectFunctions() {
    static const char *const kControl[] = {
        "if", "for", "while", "switch", "return", "sizeof", "do", "case"};
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (toks_[i].kind != TokKind::Identifier)
        continue;
      bool control = false;
      for (const char *word : kControl)
        if (toks_[i].text == word) {
          control = true;
          break;
        }
      if (control)
        continue;
      size_t lp = nextSig(i);
      if (!isPunct(lp, "("))
        continue;
      size_t rp = match(lp, "(", ")");
      if (rp == kNPos || !isPunct(nextSig(rp), "{"))
        continue;
      auto parts = splitArgs(lp + 1, rp);
      // A `(void)` parameter list yields no named parameters, but the
      // function still has a body that later fact collectors must inspect.
      std::vector<std::string> params;
      std::vector<bool> pointerFlags;
      std::vector<bool> outFlags;
      std::vector<bool> restrictFlags;
      std::map<std::string, size_t> declPos;
      std::set<std::string> pendingCharParams;
      for (const auto &part : parts) {
        size_t last = kNPos;
        int stars = 0;
        bool restricted = false;
        bool arrayParam = false;
        bool plainChar = false, unsignedChar = false;
        for (size_t k = part.first; k < part.second; ++k) {
          if (toks_[k].kind == TokKind::Identifier) {
            last = k;
            if (toks_[k].text == "restrict" || toks_[k].text == "__restrict" ||
                toks_[k].text == "__restrict__")
              restricted = true;
            if (toks_[k].text == "char")
              plainChar = true;
            if (toks_[k].text == "unsigned")
              unsignedChar = true;
          } else if (isPunct(k, "*"))
            ++stars;
          else if (isPunct(k, "["))
            arrayParam = true;
        }
        params.push_back(last == kNPos ? std::string() : toks_[last].text);
        pointerFlags.push_back(stars >= 1 || arrayParam);
        outFlags.push_back(stars >= 2);
        restrictFlags.push_back(restricted);
        if (last != kNPos) {
          declPos[toks_[last].text] = last;
          if (plainChar && !unsignedChar)
            pendingCharParams.insert(toks_[last].text);
        }
      }
      FuncSig sig;
      sig.charParams = pendingCharParams;
      sig.params = params;
      sig.pointerParam = pointerFlags;
      sig.outParam = outFlags;
      sig.restrictParam = restrictFlags;
      sig.paramDeclPos = declPos;
      sig.bodyOpen = nextSig(rp);
      sig.bodyClose = match(sig.bodyOpen, "{", "}");
      // An unterminated body (unbalanced braces, or a comment that swallows
      // the closing brace) has no usable range: `match` reports kNPos and the
      // collectors that walk `bodyOpen..bodyClose` would run past the token
      // stream.  Record nothing rather than a range that is not there.
      if (sig.bodyClose == kNPos)
        continue;
      funcs_[toks_[i].text] = sig;
    }
  }

  std::string join(size_t from, size_t to) const {
    std::string out;
    for (size_t k = from; k < to; ++k)
      if (!trivia(k)) {
        if (!out.empty())
          out += " ";
        out += toks_[k].text;
      }
    return out;
  }

  void collectCallConstants() {
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (toks_[i].kind != TokKind::Identifier)
        continue;
      auto it = funcs_.find(toks_[i].text);
      if (it == funcs_.end())
        continue;
      size_t lp = nextSig(i);
      if (!isPunct(lp, "("))
        continue;
      size_t rp = match(lp, "(", ")");
      if (rp == kNPos || isPunct(nextSig(rp), "{"))
        continue; // function definition, not a call
      auto args = splitArgs(lp + 1, rp);
      if (args.size() != it->second.params.size())
        continue;
      for (size_t k = 0; k < args.size(); ++k) {
        if (it->second.params[k].empty())
          continue;
        size_t only = kNPos;
        bool single = true;
        for (size_t n = args[k].first; n < args[k].second; ++n) {
          if (trivia(n))
            continue;
          if (only != kNPos) {
            single = false;
            break;
          }
          only = n;
        }
        long value = 0;
        if (!single || only == kNPos || !number(toks_[only], &value)) {
          conflict_.insert(it->second.params[k]);
          continue;
        }
        auto c = constants_.find(it->second.params[k]);
        if (c != constants_.end() && c->second != value)
          conflict_.insert(it->second.params[k]);
        else
          constants_[it->second.params[k]] = value;
      }
    }
    for (const auto &name : conflict_)
      constants_.erase(name);
  }

  bool constantFactor(size_t from, size_t to, long *out) const {
    size_t only = kNPos;
    bool single = true;
    for (size_t k = from; k < to; ++k) {
      if (trivia(k))
        continue;
      if (only != kNPos) {
        single = false;
        break;
      }
      only = k;
    }
    if (!single || only == kNPos)
      return false;
    if (number(toks_[only], out))
      return true;
    if (toks_[only].kind == TokKind::Identifier) {
      auto it = constants_.find(toks_[only].text);
      if (it != constants_.end()) {
        *out = it->second;
        return true;
      }
    }
    return false;
  }

  /// Recognise `sizeof(T) * N` (or `N * sizeof(T)`) and return N when it is
  /// a known constant, i.e. the element count of the allocation.
  bool allocationCount(size_t from, size_t to, size_t *count) const {
    size_t sizeofIdx = kNPos, star = kNPos;
    for (size_t k = from; k < to; ++k) {
      if (isIdent(k, "sizeof")) sizeofIdx = k;
      else if (isPunct(k, "*")) star = k;
    }
    if (sizeofIdx == kNPos || star == kNPos)
      return false;
    long value = 0;
    if (star > sizeofIdx) {
      if (!constantFactor(nextSig(star), to, &value))
        return false;
    } else {
      size_t end = star;
      while (end > from && trivia(end - 1))
        --end;
      if (!constantFactor(from, end, &value))
        return false;
    }
    if (value <= 0)
      return false;
    *count = static_cast<size_t>(value);
    return true;
  }

  void collectAllocations() {
    static const char *const kAllocators[] = {
        "cplus_alloc", "cplus_zalloc", "cplus_realloc", "cplus_new_array",
        "cplus_new", "realloc"};
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (toks_[i].kind != TokKind::Identifier)
        continue;
      bool isAlloc = false;
      for (const char *name : kAllocators)
        if (toks_[i].text == name) {
          isAlloc = true;
          break;
        }
      if (!isAlloc)
        continue;
      size_t lp = nextSig(i);
      if (!isPunct(lp, "("))
        continue;
      size_t rp = match(lp, "(", ")");
      if (rp == kNPos)
        continue;

      size_t start = i;
      while (start > 0) {
        --start;
        if (isPunct(start, ";") || isPunct(start, "{") ||
            isPunct(start, "}")) {
          ++start;
          break;
        }
      }
      size_t eq = kNPos;
      int paren = 0, bracket = 0;
      for (size_t k = start; k < i; ++k) {
        if (isPunct(k, "(")) ++paren;
        else if (isPunct(k, ")")) --paren;
        else if (isPunct(k, "[")) ++bracket;
        else if (isPunct(k, "]")) --bracket;
        else if (isPunct(k, "=") && paren == 0 && bracket == 0) {
          eq = k;
          break;
        }
      }
      if (eq == kNPos)
        continue;
      size_t name = kNPos;
      for (size_t k = eq; k > start; --k)
        if (toks_[k - 1].kind == TokKind::Identifier) {
          name = k - 1;
          break;
        }
      if (name == kNPos)
        continue;

      size_t count = 0;
      if (toks_[i].text == "cplus_new") {
        count = 1;
      } else if (toks_[i].text == "cplus_new_array") {
        auto args = splitArgs(lp + 1, rp);
        long rawCount = 0;
        if (args.size() < 2 ||
            !constantFactor(args[1].first, args[1].second, &rawCount))
          continue;
        if (rawCount <= 0)
          continue;
        count = static_cast<size_t>(rawCount);
      } else {
        auto args = splitArgs(lp + 1, rp);
        size_t from = lp + 1, to = rp;
        // Wave 4 (red finding): realloc gives the result a NEW extent; the
        // caller's old extent is stale.  cplus_realloc and raw realloc are
        // handled identically (size is arg #1).  A bare byte count is
        // converted using the destination's element size.
        bool isRealloc = (toks_[i].text == "cplus_realloc" ||
                          toks_[i].text == "realloc");
        if (isRealloc) {
          if (args.size() < 2) {
            reallocResultNames_.insert(toks_[name].text);
            reallocInvalidAt_[toks_[name].text].push_back(i);
            continue;
          }
          from = args[1].first;
          to = args[1].second;
        }
        if (!allocationCount(from, to, &count) && isRealloc) {
          long bytes = 0;
          size_t starTok = prevSig(name);
          size_t typeTok = (starTok != kNPos && isPunct(starTok, "*"))
                               ? prevSig(starTok) : kNPos;
          std::string ty;
          if (typeTok != kNPos && toks_[typeTok].kind == TokKind::Identifier)
            ty = toks_[typeTok].text;
          size_t es = typeSize(ty);
          if (es && constantFactor(from, to, &bytes) && bytes > 0 &&
              bytes % static_cast<long>(es) == 0)
            count = static_cast<size_t>(bytes / static_cast<long>(es));
        }
        if (isRealloc) {
          // Register the result name even when the new size is unknown: the
          // alias-transfer pass must invalidate the old extent at `p = q`.
          reallocResultNames_.insert(toks_[name].text);
          if (count == 0)
            reallocInvalidAt_[toks_[name].text].push_back(i);
        }
        if (count == 0)
          continue;
      }
      if (count > 0) {
        ArrayShape allocated;
        allocated.pos = i;
        allocated.name = toks_[name].text;
        allocated.dims.push_back(count);
        localArrays_.push_back(allocated);
      }
    }
  }

  /// Wave 4 regression fix: carry a realloc result's extent through the common
  /// `int *q = cplus_realloc(p, N); p = q;` (and `p = q + 0`) idiom.  If the new
  /// size could not be folded, invalidate p's old extent instead so no stale
  /// bound is used.  Restricted to realloc result names, so ordinary pointer
  /// assignments cannot introduce new extents or false positives.
  void propagateReallocAliases() {
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (!isPunct(i, "="))
        continue;
      size_t lhs = prevSig(i);
      if (lhs == kNPos || toks_[lhs].kind != TokKind::Identifier)
        continue;
      size_t rhs = stripCast(nextSig(i), toks_.size());
      if (rhs >= toks_.size() || toks_[rhs].kind != TokKind::Identifier ||
          !reallocResultNames_.count(toks_[rhs].text))
        continue;
      size_t end = stmtEnd(rhs);
      size_t p = nextSig(rhs);
      if (p < end && (isPunct(p, "+") || isPunct(p, "-"))) {
        long d = 0;
        if (!constantIndexAt(nextSig(p), end, &d) || d != 0)
          continue; // a real offset change is a different object
      } else if (p != end && p != kNPos) {
        continue; // not a bare alias
      }
      const std::vector<size_t> *dims = nullptr;
      if (findShape(toks_[rhs].text, i, &dims) && !dims->empty())
        localArrays_.push_back({i, toks_[lhs].text, *dims});
      else
        reallocInvalidAt_[toks_[lhs].text].push_back(i);
    }
  }

  /// While-loop analogue of checkLoop.  An induction variable initialised to
  /// a constant, tested as `i < N` and stepped by `i++` reaches every value in
  /// [start, N-1]; a subscript `p[i]` on a base whose extent is known at the
  /// call site is therefore provably out of bounds when N-1 >= extent.  The
  /// host AST checker sees only the lowered loop and cannot fold this chain.
  /// Anything not understood (symbolic bound, no step, unrelated index)
  /// bails out silently, so valid loops are never rejected.
  void checkWhileLoop(size_t whileIdx) {
    size_t open = nextSig(whileIdx);
    if (!isPunct(open, "(")) return;
    size_t close = match(open, "(", ")");
    if (close == kNPos) return;

    std::string var;
    long bound = 0;
    bool lessEqual = false;
    for (size_t k = open + 1; k + 1 < close; ++k) {
      if (toks_[k].kind != TokKind::Identifier) continue;
      size_t op = nextSig(k);
      if (op >= close || (!isPunct(op, "<") && !isPunct(op, "<="))) continue;
      size_t nv = nextSig(op);
      if (nv >= close || !number(toks_[nv], &bound)) continue;
      var = toks_[k].text;
      lessEqual = isPunct(op, "<=");
      break;
    }
    if (var.empty() || bound <= 0) return;

    // Most recent constant assignment to the induction variable before the
    // loop (scanning backwards finds the last one, not a stale earlier one).
    long start = 0;
    bool haveStart = false;
    for (size_t k = whileIdx; k > 0; --k) {
      if (toks_[k].kind != TokKind::Identifier || toks_[k].text != var) continue;
      size_t eq = nextSig(k);
      if (eq >= whileIdx || !isPunct(eq, "=")) continue;
      size_t nv = nextSig(eq);
      if (nv < whileIdx && number(toks_[nv], &start)) { haveStart = true; break; }
    }
    if (!haveStart || start < 0) return;

    size_t body = nextSig(close);
    size_t bodyEnd;
    if (isPunct(body, "{")) {
      bodyEnd = match(body, "{", "}");
      if (bodyEnd == kNPos) return;
    } else {
      bodyEnd = stmtEnd(body);
    }
    if (bodyEnd == kNPos || bodyEnd <= body) return;
    long step = 0;
    if (!parseStep(body, bodyEnd, var, &step) || step <= 0) return;
    long maxIndex = lessEqual ? bound : bound - 1;
    if (maxIndex < start) return;

    for (size_t k = body; k < bodyEnd; ++k) {
      if (toks_[k].kind != TokKind::Identifier) continue;
      size_t lb = nextSig(k);
      if (!isPunct(lb, "[")) continue;
      size_t rb = match(lb, "[", "]");
      if (rb == kNPos || rb >= bodyEnd) continue;
      Interval iv = evalIndex(lb + 1, rb, var, start, maxIndex);
      if (!iv.known || iv.hi < 0) continue;
      long extent = 0;
      const std::vector<size_t> *dims = nullptr;
      if (findShape(toks_[k].text, k, &dims) && !dims->empty()) {
        extent = dims->front();
      } else {
        const std::string *fn = enclosingFunction(k);
        if (!fn) continue;
        auto eit = paramExtents_.find(*fn);
        if (eit == paramExtents_.end()) continue;
        const auto &params = funcs_.at(*fn).params;
        size_t pos = kNPos;
        for (size_t p = 0; p < params.size(); ++p)
          if (params[p] == toks_[k].text) { pos = p; break; }
        if (pos == kNPos) continue;
        auto pit = eit->second.find(pos);
        if (pit == eit->second.end() || pit->second == 0) continue;
        extent = pit->second;
      }
      if (iv.hi >= extent) {
        errorAtSafeBounds(toks_[lb], "array index " + std::to_string(iv.hi) +
            " from while-loop induction is out of bounds of '" +
            toks_[k].text + "' of length " + std::to_string(extent));
        break;
      }
    }
  }

  /// A subscript with a literal index that is known too large.
  /// Parse `for (init; cond; step)` and check subscripts of the loop index.
  void checkLoop(size_t forIdx) {
    size_t open = nextSig(forIdx);
    if (!isPunct(open, "("))
      return;
    size_t close = match(open, "(", ")");
    if (close == kNPos)
      return;

    size_t s0 = nextSig(open);
    size_t semi0 = findSemi(s0, close);
    size_t semi1 = semi0 == kNPos ? kNPos : findSemi(nextSig(semi0), close);
    if (semi0 == kNPos || semi1 == kNPos)
      return;

    std::string var;
    long start = 0;
    if (!parseInit(s0, semi0, &var, &start))
      return;

    long bound = 0;
    bool lessEqual = false;
    if (!parseCondition(nextSig(semi0), semi1, var, &bound, &lessEqual))
      return;

    long step = 0;
    if (!parseStep(nextSig(semi1), close, var, &step) || step <= 0)
      return;

    long maxIndex = lessEqual ? bound : bound - 1;
    if (maxIndex < start || maxIndex < 0)
      return;

    size_t body = nextSig(close);
    size_t bodyEnd = kNPos;
    if (isPunct(body, "{")) {
      bodyEnd = match(body, "{", "}");
      if (bodyEnd == kNPos)
        return;
    } else {
      size_t k = body;
      while (k < toks_.size() && !isPunct(k, ";"))
        ++k;
      bodyEnd = k;
    }
    if (bodyEnd == kNPos)
      return;

    for (size_t k = body; k < bodyEnd; ++k) {
      if (toks_[k].kind != TokKind::Identifier)
        continue;
      checkSubscriptChain(k, start, maxIndex, var);
    }
  }

  size_t findSemi(size_t from, size_t limit) const {
    int paren = 0, bracket = 0, brace = 0;
    for (size_t k = from; k < limit; ++k) {
      if (isPunct(k, "(")) ++paren;
      else if (isPunct(k, ")")) --paren;
      else if (isPunct(k, "[")) ++bracket;
      else if (isPunct(k, "]")) --bracket;
      else if (isPunct(k, "{")) ++brace;
      else if (isPunct(k, "}")) --brace;
      else if (isPunct(k, ";") && paren == 0 && bracket == 0 && brace == 0)
        return k;
    }
    return kNPos;
  }

  bool parseInit(size_t from, size_t to, std::string *var, long *start) {
    for (size_t k = from; k < to; ++k) {
      if (toks_[k].kind != TokKind::Identifier)
        continue;
      size_t eq = nextSig(k);
      if (eq >= to || !isPunct(eq, "="))
        continue;
      *var = toks_[k].text;
      for (size_t n = nextSig(eq); n < to; ++n)
        if (number(toks_[n], start))
          return true;
      return false;
    }
    return false;
  }

  bool parseCondition(size_t from, size_t to, const std::string &var,
                      long *bound, bool *lessEqual) {
    for (size_t k = from; k < to; ++k) {
      if (!(toks_[k].kind == TokKind::Identifier && toks_[k].text == var))
        continue;
      size_t op = nextSig(k);
      if (op >= to || (!isPunct(op, "<") && !isPunct(op, "<=")))
        continue;
      size_t n = nextSig(op);
      if (n >= to || !number(toks_[n], bound))
        continue;
      *lessEqual = isPunct(op, "<=");
      return true;
    }
    return false;
  }

  bool parseStep(size_t from, size_t to, const std::string &var, long *step) {
    for (size_t k = from; k < to; ++k) {
      if (!(toks_[k].kind == TokKind::Identifier && toks_[k].text == var))
        continue;
      size_t n = nextSig(k);
      if (isPunct(n, "++")) {
        *step = 1;
        return true;
      }
      if (isPunct(n, "+=") && n + 1 < to)
        return number(toks_[n + 1], step);
      if (isPunct(n, "=") && n + 3 < to &&
          toks_[n + 1].text == var && isPunct(n + 2, "+"))
        return number(toks_[n + 3], step);
    }
    // ++i
    for (size_t k = from; k + 1 < to; ++k)
      if (isPunct(k, "++") && toks_[k + 1].text == var) {
        *step = 1;
        return true;
      }
    return false;
  }

  //===--------------------------------------------------------------------===//
  // Additional conservative checks for the user-provided bug corpus.
  // These reuse the token stream only; every check bails out (no diagnostic)
  // on anything it cannot understand, so valid C is never rejected.
  //===--------------------------------------------------------------------===//

  static bool isTypeWord(const std::string &s) {
    static const char *const kWords[] = {
        "void", "char", "short", "int", "long", "float", "double", "signed",
        "unsigned", "struct", "union", "enum", "size_t", "ssize_t",
        "int8_t", "uint8_t", "int16_t", "uint16_t", "int32_t", "uint32_t",
        "int64_t", "uint64_t", "intptr_t", "uintptr_t", "const", "volatile",
        "_Bool", "FILE"};
    for (const char *w : kWords)
      if (s == w)
        return true;
    return false;
  }

  size_t prevSig(size_t i) const {
    if (i == 0)
      return kNPos;
    size_t p = i - 1;
    while (p > 0 && trivia(p))
      --p;
    return p;
  }

  void skipWs(size_t &p, size_t end) const {
    while (p < end && trivia(p))
      ++p;
  }

  /// Version of match() bounded by `end` rather than the whole token stream.
  size_t matchIn(size_t open, size_t end, const char *l, const char *r) const {
    int depth = 0;
    for (size_t i = open; i < end; ++i) {
      if (isPunct(i, l))
        ++depth;
      else if (isPunct(i, r) && --depth == 0)
        return i;
    }
    return kNPos;
  }

  bool isKnownArray(const std::string &name, size_t pos) const {
    const std::vector<size_t> *dims = nullptr;
    return findShape(name, pos, &dims);
  }

  /// Collect pointer declarations (`T *p`, including parameters) with their
  /// position.  Only used to recognise the `sizeof(pointer)` buffer-size bug
  /// (bug 35); the position keeps a scalar local from being mistaken for a
  /// pointer of the same name in another function.
  void collectPointerNames() {
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (!isPunct(i, "*"))
        continue;
      size_t prev = prevSig(i);
      if (prev == kNPos)
        continue;
      bool typeContext =
          (toks_[prev].kind == TokKind::Identifier &&
           isTypeWord(toks_[prev].text)) ||
          isPunct(prev, ",") || isPunct(prev, "(") || isPunct(prev, "*");
      if (!typeContext)
        continue;
      size_t name = nextSig(i);
      if (name < toks_.size() && toks_[name].kind == TokKind::Identifier &&
          !isTypeWord(toks_[name].text))
        pointerDecls_.push_back({toks_[name].text, i});
    }
  }

  /// True when `name` is a pointer visible at `pos`: a declaration in the
  /// same function before `pos`, or a file-scope declaration.  Declarations
  /// from other functions never leak in.
  bool pointerNameAt(const std::string &name, size_t pos) const {
    const FuncSig *current = nullptr;
    for (const auto &entry : funcs_) {
      const FuncSig &sig = entry.second;
      if (pos >= sig.bodyOpen && pos <= sig.bodyClose) {
        current = &sig;
        break;
      }
    }
    for (const auto &decl : pointerDecls_) {
      if (decl.first != name || decl.second > pos)
        continue;
      if (current != nullptr) {
        if (decl.second >= current->bodyOpen)
          return true;
        bool inOtherFunction = false;
        for (const auto &entry : funcs_) {
          const FuncSig &sig = entry.second;
          if (&sig == current)
            continue;
          if (decl.second >= sig.bodyOpen && decl.second <= sig.bodyClose) {
            inOtherFunction = true;
            break;
          }
        }
        if (!inOtherFunction)
          return true; // file scope
      } else {
        return true;
      }
    }
    return false;
  }

  /// The argument ranges of memset/memcpy/memmove (size argument is arg #2).
  bool memoryCallArgs(size_t i,
                      std::vector<std::pair<size_t, size_t>> *args) const {
    if (!(isIdent(i, "memset") || isIdent(i, "memcpy") ||
          isIdent(i, "memmove")))
      return false;
    size_t lp = nextSig(i);
    if (!isPunct(lp, "("))
      return false;
    size_t rp = match(lp, "(", ")");
    if (rp == kNPos)
      return false;
    *args = splitArgs(lp + 1, rp);
    return true;
  }

  /// Bug 35: `memset(buf, 0, sizeof(buf))` where `buf` is a pointer sizes only
  /// the pointer, not the buffer.  Arrays are exempt: there sizeof is correct.
  void checkSizeofPointer() {
    std::vector<std::pair<size_t, size_t>> args;
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (!memoryCallArgs(i, &args) || args.size() < 3)
        continue;
      size_t from = args[2].first, to = args[2].second;
      for (size_t k = from; k < to; ++k) {
        if (!isIdent(k, "sizeof"))
          continue;
        size_t op = nextSig(k);
        std::string name;
        if (isPunct(op, "(")) {
          size_t close = matchIn(op, to, "(", ")");
          if (close == kNPos || close >= to)
            continue;
          size_t id = nextSig(op);
          if (id >= close || toks_[id].kind != TokKind::Identifier ||
              nextSig(id) != close)
            continue; // only a bare `sizeof(name)`, not sizeof(*p)/sizeof(T)
          name = toks_[id].text;
        } else if (op < to && toks_[op].kind == TokKind::Identifier) {
          name = toks_[op].text;
        }
        if (name.empty() || !pointerNameAt(name, k))
          continue;
        if (isKnownArray(name, k))
          continue;
        errorAt(toks_[k], "sizeof(" + name +
                              ") is the pointer size, not the buffer size; "
                              "pass the element count instead");
      }
    }
  }

  //--- Unsigned constant folding (bug 41) ----------------------------------//

  static bool parseUInt(const Token &t, uint64_t *out) {
    if (t.kind != TokKind::Number)
      return false;
    const std::string &s = t.text;
    char *end = nullptr;
    unsigned long long v = strtoull(s.c_str(), &end, 0);
    if (end == s.c_str())
      return false;
    *out = static_cast<uint64_t>(v);
    return true;
  }

  static bool isUnsignedTypeName(const std::string &s) {
    return s == "size_t" || s == "unsigned" || s == "uint64_t" ||
           s == "uint32_t" || s == "uint16_t" || s == "uint8_t" ||
           s == "uintptr_t";
  }

  /// Byte size of a spelled-out integer type; 0 means "unknown" (suppresses
  /// the diagnostic).  Host sizes match the x86-64 targets C+ builds for.
  static size_t typeSize(const std::string &type) {
    if (type.find("char") != std::string::npos)
      return 1;
    if (type.find("short") != std::string::npos)
      return 2;
    if (type.find("long long") != std::string::npos ||
        type.find("double") != std::string::npos ||
        type.find("size_t") != std::string::npos ||
        type.find("uint64") != std::string::npos ||
        type.find("int64") != std::string::npos ||
        type.find("long") != std::string::npos)
      return 8;
    if (type.find("int") != std::string::npos ||
        type.find("float") != std::string::npos ||
        type.find("uint32") != std::string::npos ||
        type.find("unsigned") != std::string::npos)
      return 4;
    return 0;
  }

  bool lookupUnsignedConst(const std::string &name, size_t pos,
                           uint64_t *out) const {
    auto it = unsignedConsts_.find(name);
    if (it == unsignedConsts_.end())
      return false;
    for (size_t k = it->second.size(); k > 0; --k)
      if (it->second[k - 1].first <= pos) {
        *out = it->second[k - 1].second;
        return true;
      }
    return false;
  }

  /// A `( TYPE * )` cast opening at `open`?  Returns the index of `)`.
  bool castClose(size_t open, size_t end, size_t *close) const {
    size_t k = open + 1;
    skipWs(k, end);
    bool anyType = false;
    while (k < end) {
      if (toks_[k].kind == TokKind::Identifier && isTypeWord(toks_[k].text)) {
        anyType = true;
        ++k;
        skipWs(k, end);
        continue;
      }
      if (isPunct(k, "*")) {
        ++k;
        skipWs(k, end);
        continue;
      }
      if (isPunct(k, ")")) {
        if (anyType) {
          *close = k;
          return true;
        }
        return false;
      }
      return false;
    }
    return false;
  }

  uint64_t evalUUnary(size_t &p, size_t end, bool &ok, bool &overflow) const {
    skipWs(p, end);
    if (p >= end) {
      ok = false;
      return 0;
    }
    if (isPunct(p, "-")) {
      ++p;
      return static_cast<uint64_t>(0) - evalUUnary(p, end, ok, overflow);
    }
    if (isPunct(p, "+")) {
      ++p;
      return evalUUnary(p, end, ok, overflow);
    }
    if (isPunct(p, "(")) {
      size_t close = kNPos;
      if (castClose(p, end, &close)) { // cast is transparent for unsigned math
        p = close + 1;
        return evalUUnary(p, end, ok, overflow);
      }
      size_t gclose = matchIn(p, end, "(", ")"); // plain grouping
      if (gclose == kNPos) {
        ok = false;
        return 0;
      }
      ++p;
      uint64_t v = evalUAdd(p, gclose, ok, overflow);
      skipWs(p, end);
      if (p < end && isPunct(p, ")"))
        ++p;
      else
        ok = false;
      return v;
    }
    if (isIdent(p, "sizeof")) { // sizeof(TYPE)
      ++p;
      skipWs(p, end);
      if (p < end && isPunct(p, "(")) {
        size_t close = matchIn(p, end, "(", ")");
        if (close == kNPos) {
          ok = false;
          return 0;
        }
        std::string type;
        for (size_t k = p + 1; k < close; ++k)
          if (toks_[k].kind == TokKind::Identifier) {
            if (!type.empty())
              type += " ";
            type += toks_[k].text;
          }
        size_t sz = typeSize(type);
        if (sz == 0) {
          ok = false;
          return 0;
        }
        p = close + 1;
        return static_cast<uint64_t>(sz);
      }
      ok = false;
      return 0;
    }
    uint64_t num = 0;
    if (parseUInt(toks_[p], &num)) {
      ++p;
      return num;
    }
    if (toks_[p].kind == TokKind::Identifier) {
      uint64_t value = 0;
      if (lookupUnsignedConst(toks_[p].text, p, &value)) {
        ++p;
        return value;
      }
    }
    ok = false;
    return 0;
  }

  uint64_t evalUMul(size_t &p, size_t end, bool &ok, bool &overflow) const {
    uint64_t a = evalUUnary(p, end, ok, overflow);
    while (ok) {
      skipWs(p, end);
      if (p >= end)
        break;
      bool div = isPunct(p, "/"), mod = isPunct(p, "%");
      if (!isPunct(p, "*") && !div && !mod)
        break;
      ++p;
      uint64_t b = evalUUnary(p, end, ok, overflow);
      if (!ok)
        break;
      if (div || mod) {
        if (b == 0) {
          ok = false;
          break;
        }
        a = div ? a / b : a % b;
      } else {
        if (b != 0 && a > (~static_cast<uint64_t>(0)) / b)
          overflow = true;
        a *= b;
      }
    }
    return a;
  }

  uint64_t evalUAdd(size_t &p, size_t end, bool &ok, bool &overflow) const {
    uint64_t a = evalUMul(p, end, ok, overflow);
    while (ok) {
      skipWs(p, end);
      if (p >= end)
        break;
      if (isPunct(p, "+")) {
        ++p;
        uint64_t b = evalUMul(p, end, ok, overflow);
        if (!ok)
          break;
        if (a > (~static_cast<uint64_t>(0)) - b)
          overflow = true;
        a += b;
      } else if (isPunct(p, "-")) {
        ++p;
        uint64_t b = evalUMul(p, end, ok, overflow);
        if (!ok)
          break;
        a -= b; // unsigned wraparound is well defined
      } else {
        break;
      }
    }
    return a;
  }

  bool evalUnsignedExpr(size_t from, size_t to, uint64_t *out,
                        bool *overflow) const {
    size_t p = from;
    bool ok = true;
    *overflow = false;
    uint64_t v = evalUAdd(p, to, ok, *overflow);
    skipWs(p, to);
    if (!ok || p != to)
      return false;
    *out = v;
    return true;
  }

  /// Record compile-time values of size_t/unsigned locals so allocation sizes
  /// can be constant-folded.  Values are keyed by source position so shadowed
  /// or reassigned names cannot leak across scopes (bug 41).
  void collectSizeConstants() {
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (toks_[i].kind != TokKind::Identifier ||
          !isUnsignedTypeName(toks_[i].text))
        continue;
      size_t name = nextSig(i);
      if (name >= toks_.size() || toks_[name].kind != TokKind::Identifier)
        continue;
      size_t eq = nextSig(name);
      if (!isPunct(eq, "="))
        continue;
      size_t semi = findSemi(nextSig(eq), toks_.size());
      if (semi == kNPos)
        continue;
      uint64_t value = 0;
      bool overflow = false;
      if (!evalUnsignedExpr(nextSig(eq), semi, &value, &overflow))
        continue;
      unsignedConsts_[toks_[name].text].push_back({name, value});
    }
  }

  /// Bug 41: reject allocation sizes whose constant arithmetic wraps size_t,
  /// e.g. `malloc(n * sizeof(int))` with n == SIZE_MAX / 2 + 2.
  void checkAllocationOverflow() {
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (toks_[i].kind != TokKind::Identifier)
        continue;
      const std::string &fn = toks_[i].text;
      if (!(isAllocator(fn) || fn == "realloc"))
        continue;
      size_t lp = nextSig(i);
      if (!isPunct(lp, "("))
        continue;
      size_t rp = match(lp, "(", ")");
      if (rp == kNPos)
        continue;
      for (const auto &arg : splitArgs(lp + 1, rp)) {
        bool hasSizeof = false;
        for (size_t k = arg.first; k < arg.second; ++k)
          if (isIdent(k, "sizeof")) {
            hasSizeof = true;
            break;
          }
        if (!hasSizeof)
          continue;
        uint64_t value = 0;
        bool overflow = false;
        if (!evalUnsignedExpr(arg.first, arg.second, &value, &overflow))
          continue;
        if (overflow)
          errorAt(toks_[i], "allocation size wraps size_t; check the "
                            "multiplication before allocating");
      }
    }
  }

  //--- Negative-to-unsigned conversions (bug 42) ---------------------------//

  /// Bug 42 facts: per-function set of names known to hold a negative value,
  /// gathered from local `name = -NUMBER` initialisers and from negative
  /// literal arguments propagated into callee parameters.  A name with any
  /// other (or unknown) assignment is dropped to avoid false positives.
  /// The generic checkNegativeComparison() is deliberately not used: it would
  /// falsely reject valid signed comparisons such as `if (x < y)`.
  void collectNegativeNames() {
    // Local assignments, scoped to each function body.
    for (const auto &entry : funcs_) {
      const FuncSig &sig = entry.second;
      if (sig.bodyClose == kNPos)
        continue;
      std::set<std::string> conflict;
      for (size_t k = sig.bodyOpen; k <= sig.bodyClose; ++k) {
        if (toks_[k].kind != TokKind::Identifier)
          continue;
        size_t eq = nextSig(k);
        if (eq > sig.bodyClose || !isPunct(eq, "="))
          continue;
        const std::string &name = toks_[k].text;
        size_t val = nextSig(eq);
        if (val > sig.bodyClose)
          continue;
        bool negative = isPunct(val, "-");
        if (negative)
          val = nextSig(val);
        long ignored = 0;
        if (val <= sig.bodyClose && number(toks_[val], &ignored)) {
          if (negative)
            negFacts_[entry.first].insert(name);
          else
            conflict.insert(name);
        } else {
          conflict.insert(name);
        }
      }
      for (const auto &n : conflict)
        negFacts_[entry.first].erase(n);
    }
    // Negative literal arguments propagated into the callee's parameters.
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (toks_[i].kind != TokKind::Identifier)
        continue;
      auto it = funcs_.find(toks_[i].text);
      if (it == funcs_.end())
        continue;
      size_t lp = nextSig(i);
      if (!isPunct(lp, "("))
        continue;
      size_t rp = match(lp, "(", ")");
      if (rp == kNPos || isPunct(nextSig(rp), "{"))
        continue; // a definition, not a call
      auto args = splitArgs(lp + 1, rp);
      if (args.size() != it->second.params.size())
        continue;
      for (size_t k = 0; k < args.size(); ++k) {
        const std::string &param = it->second.params[k];
        if (param.empty())
          continue;
        size_t a = args[k].first, b = args[k].second;
        skipWs(a, b);
        if (!isPunct(a, "-"))
          continue;
        long ignored = 0;
        size_t num = nextSig(a);
        if (num < b && number(toks_[num], &ignored))
          negFacts_[it->first].insert(param);
      }
    }
  }

  /// Negative-value facts in scope at `pos`, or null when none are known.
  /// True if an earlier `if (x < 0) return;` guard makes the negative fact
  /// irrelevant past this point (the code cannot continue with x < 0).
  bool guardedNegative(size_t pos, const std::string &name) const {
    for (const auto &entry : funcs_) {
      const FuncSig &sig = entry.second;
      if (!(sig.bodyOpen <= pos && pos <= sig.bodyClose))
        continue;
      for (size_t k = sig.bodyOpen; k + 5 < pos; ++k) {
        if (!isIdent(k, "if"))
          continue;
        size_t lp = nextSig(k);
        if (!isPunct(lp, "("))
          continue;
        size_t a = nextSig(lp);
        if (a >= toks_.size() || toks_[a].kind != TokKind::Identifier ||
            toks_[a].text != name)
          continue;
        size_t op = nextSig(a), zero = nextSig(op), rp = nextSig(zero);
        if (op < toks_.size() && isPunct(op, "<") && zero < toks_.size() &&
            toks_[zero].text == "0" && rp < toks_.size() && isPunct(rp, ")") &&
            isIdent(nextSig(rp), "return"))
          return true;
      }
    }
    return false;
  }

  const std::set<std::string> *negativeFactsAt(size_t pos) const {
    for (const auto &entry : funcs_) {
      const FuncSig &sig = entry.second;
      if (sig.bodyOpen <= pos && pos <= sig.bodyClose) {
        auto it = negFacts_.find(entry.first);
        return it == negFacts_.end() ? nullptr : &it->second;
      }
    }
    return nullptr;
  }

  bool castIsUnsignedType(size_t from, size_t to) const {
    for (size_t k = from; k < to; ++k) {
      if (toks_[k].kind != TokKind::Identifier)
        continue;
      const std::string &s = toks_[k].text;
      if (s == "size_t" || s == "unsigned" || s.rfind("uint", 0) == 0)
        return true;
    }
    return false;
  }

  /// Bug 42: a value known to be negative, cast to size_t (or passed bare) as
  /// a memory-operation length, becomes a huge unsigned size.
  void checkNegativeToUnsigned() {
    std::vector<std::pair<size_t, size_t>> args;
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (!memoryCallArgs(i, &args) || args.size() < 3)
        continue;
      const std::set<std::string> *neg = negativeFactsAt(i);
      if (!neg || neg->empty())
        continue;
      size_t from = args[2].first, to = args[2].second;
      bool reported = false;
      for (size_t k = from; k < to && !reported; ++k) {
        if (!isPunct(k, "("))
          continue;
        size_t close = matchIn(k, to, "(", ")");
        if (close == kNPos || close >= to ||
            !castIsUnsignedType(k + 1, close))
          continue;
        size_t id = nextSig(close);
        if (id >= to || toks_[id].kind != TokKind::Identifier)
          continue;
        if (neg->count(toks_[id].text) &&
            !guardedNegative(i, toks_[id].text)) {
          errorAt(toks_[k], "negative length '" + toks_[id].text +
                                "' converted to size_t becomes a huge size");
          reported = true;
        }
      }
      if (reported)
        continue;
      // Bare known-negative identifier used directly as the size argument.
      size_t only = kNPos;
      bool single = true;
      for (size_t k = from; k < to; ++k) {
        if (trivia(k))
          continue;
        if (only != kNPos) {
          single = false;
          break;
        }
        only = k;
      }
      if (single && only != kNPos && toks_[only].kind == TokKind::Identifier &&
          neg->count(toks_[only].text) &&
          !guardedNegative(i, toks_[only].text))
        errorAt(toks_[only], "negative length '" + toks_[only].text +
                                 "' passed as an unsigned size");
    }
  }

  //--- Strict-aliasing type punning (bug 45) --------------------------------//

  /// Record pointers initialised from `(T*)&other` where T is not a character
  /// type; writing through them violates strict aliasing.  The existing
  /// checkTypePun() only handles the inline `* (T*) &x` spelling.
  void collectTypePunnedPointers() {
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (!isPunct(i, "="))
        continue;
      size_t lhs = prevSig(i);
      if (lhs == kNPos || toks_[lhs].kind != TokKind::Identifier)
        continue;
      size_t rhs = nextSig(i);
      if (!isPunct(rhs, "("))
        continue;
      size_t close = match(rhs, "(", ")");
      if (close == kNPos)
        continue;
      bool hasStar = false, charLike = false;
      for (size_t k = rhs + 1; k < close; ++k) {
        if (isPunct(k, "*"))
          hasStar = true;
        if (toks_[k].kind == TokKind::Identifier &&
            (toks_[k].text == "char" || toks_[k].text == "void"))
          charLike = true; // character types may alias anything
      }
      if (!hasStar || charLike)
        continue;
      size_t amp = nextSig(close);
      if (!isPunct(amp, "&"))
        continue;
      size_t var = nextSig(amp);
      if (var >= toks_.size() || toks_[var].kind != TokKind::Identifier)
        continue;
      typePunned_.insert(toks_[lhs].text);
    }
  }

  /// Bug 45: a write through a pointer produced by an aliasing-punning cast.
  void checkTypePunnedDeref(size_t i) {
    if (isPunct(i, "*")) {
      size_t before = prevSig(i);
      // `int *p = ...` is a declarator, not a dereference write.
      if (before != kNPos && toks_[before].kind == TokKind::Identifier &&
          isTypeWord(toks_[before].text))
        return;
      size_t n = nextSig(i);
      if (n < toks_.size() && toks_[n].kind == TokKind::Identifier &&
          typePunned_.count(toks_[n].text) && isPunct(nextSig(n), "=")) {
        errorAt(toks_[i], "type-punned write through '" + toks_[n].text +
                              "' violates strict aliasing; use memcpy");
        return;
      }
    }
    if (toks_[i].kind == TokKind::Identifier &&
        typePunned_.count(toks_[i].text)) {
      size_t lb = nextSig(i);
      if (isPunct(lb, "[")) {
        size_t rb = match(lb, "[", "]");
        if (rb != kNPos && isPunct(nextSig(rb), "="))
          errorAt(toks_[i], "type-punned write through '" + toks_[i].text +
                                "' violates strict aliasing; use memcpy");
      }
    }
  }

  //--- Unaligned pointer casts (bug 46) -------------------------------------//

  /// Collect pointers assigned (via an optional cast) from malloc/calloc etc.
  /// `byteAllocPtrs_` keeps the subset whose pointee is a byte type (char/void),
  /// the only bases for which `base + N` denotes a byte offset (bug 46).
  void collectRawAllocationPointers() {
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (!isPunct(i, "="))
        continue;
      size_t lhs = prevSig(i);
      if (lhs == kNPos || toks_[lhs].kind != TokKind::Identifier)
        continue;
      if (!isAllocator(allocatorName(nextSig(i))))
        continue;
      size_t star = prevSig(lhs);
      size_t typeTok = (star != kNPos && isPunct(star, "*")) ? prevSig(star)
                                                             : kNPos;
      if (typeTok != kNPos && toks_[typeTok].kind == TokKind::Identifier) {
        const std::string &t = toks_[typeTok].text;
        if (t == "char" || t == "void")
          byteAllocPtrs_.insert(toks_[lhs].text);
      }
    }
  }

  static size_t typeAlignment(const std::string &type) {
    if (type == "char" || type == "signed char" || type == "unsigned char" ||
        type == "bool" || type == "_Bool" || type == "int8_t" ||
        type == "uint8_t")
      return 1;
    if (type == "short" || type == "unsigned short" || type == "int16_t" ||
        type == "uint16_t")
      return 2;
    if (type == "int" || type == "unsigned" || type == "unsigned int" ||
        type == "float" || type == "int32_t" || type == "uint32_t" ||
        type == "wchar_t")
      return 4;
    if (type == "long long" || type == "unsigned long long" ||
        type == "double" || type == "int64_t" || type == "uint64_t" ||
        type == "size_t" || type == "ssize_t" || type == "intptr_t" ||
        type == "uintptr_t")
      return 8;
    if (type == "long" || type == "unsigned long")
      return 8;
    if (type == "long double")
      return 16;
    return 0;
  }

  /// Casting a pointer with a known byte offset to a stricter-aligned type is
  /// undefined when that offset is not a multiple of the target alignment.
  void checkUnalignedCasts() {
    struct PointerBytes {
      long long offset = 0;
      size_t elemBytes = 0;
    };
    std::map<std::string, PointerBytes> pointers;

    auto expressionEnd = [&](size_t from) {
      int parens = 0, brackets = 0;
      for (size_t k = from; k < toks_.size(); ++k) {
        if (isPunct(k, "(")) ++parens;
        else if (isPunct(k, ")")) {
          if (parens == 0) return k;
          --parens;
        } else if (isPunct(k, "[")) ++brackets;
        else if (isPunct(k, "]")) {
          if (brackets == 0) return k;
          --brackets;
        } else if (parens == 0 && brackets == 0 &&
                   (isPunct(k, ";") || isPunct(k, ",") ||
                    isPunct(k, "=") || isPunct(k, "{")))
          return k;
      }
      return toks_.size();
    };

    auto declaredBytePointer = [&](size_t lhs) {
      size_t begin = lhs;
      while (begin > 0) {
        --begin;
        if (trivia(begin))
          continue;
        if (isPunct(begin, ";") || isPunct(begin, "{") ||
            isPunct(begin, "}") || isPunct(begin, "(") ||
            isPunct(begin, ","))
          break;
      }
      size_t stars = 0;
      std::string type;
      for (size_t k = begin + 1; k < lhs; ++k) {
        if (trivia(k))
          continue;
        if (isPunct(k, "*")) {
          ++stars;
        } else if (toks_[k].kind == TokKind::Identifier &&
                   isTypeWord(toks_[k].text)) {
          if (!type.empty()) type += " ";
          type += toks_[k].text;
        }
      }
      return stars == 1 && (type == "char" || type == "void" ||
                            type == "signed char" ||
                            type == "unsigned char");
    };

    auto resolvePointer = [&](size_t from, size_t to, const auto &self,
                             PointerBytes *out) -> bool {
      trim(&from, &to);
      if (from >= to)
        return false;
      from = stripCast(from, to);
      trim(&from, &to);
      while (to > from && isPunct(to - 1, ")")) --to;
      trim(&from, &to);
      if (from >= to)
        return false;
      if (isPunct(from, "(")) {
        // A grouped operand such as `((char *)buf + 1)`: peel the group and
        // resolve the expression inside it.
        size_t close = matchIn(from, to, "(", ")");
        if (close == kNPos || close <= from + 1)
          return false;
        return self(from + 1, close, self, out);
      }

      if (isPunct(from, "&")) {
        size_t id = nextSig(from);
        size_t lb = nextSig(id);
        if (id >= to || lb >= to || !isPunct(lb, "["))
          return false;
        size_t rb = matchIn(lb, to, "[", "]");
        long index = 0;
        const std::vector<size_t> *dims = nullptr;
        if (rb == kNPos || !constantIndexAt(lb + 1, rb, &index) ||
            !findShape(toks_[id].text, id, &dims) || dims->empty())
          return false;
        size_t width = arrayElemBytes(toks_[id].text, id);
        if (!width)
          return false;
        out->offset = static_cast<long long>(index) * width;
        out->elemBytes = width;
        return true;
      }

      if (toks_[from].kind != TokKind::Identifier)
        return false;
      const std::string &name = toks_[from].text;
      size_t after = nextSig(from);
      const std::vector<size_t> *dims = nullptr;
      if (findShape(name, from, &dims) && !dims->empty()) {
        out->offset = 0;
        out->elemBytes = arrayElemBytes(name, from);
      } else {
        auto prior = pointers.find(name);
        if (prior == pointers.end()) {
          return false;
        }
        *out = prior->second;
      }
      if (!out->elemBytes) {
        return false;
      }
      if (after >= to)
        return true;
      if (!isPunct(after, "+") && !isPunct(after, "-"))
        return false;
      long amount = 0;
      size_t amountEnd = to;
      for (size_t k = after + 1; k < to; ++k)
        if (isPunct(k, ")") || isPunct(k, ";") || isPunct(k, ",")) {
          amountEnd = k;
          break;
        }
      if (!constantIndexAt(after + 1, amountEnd, &amount))
        return false;
      const __int128 offset = static_cast<__int128>(out->offset) +
          static_cast<__int128>(amount) * out->elemBytes *
              (isPunct(after, "+") ? 1 : -1);
      if (offset < LLONG_MIN || offset > LLONG_MAX)
        return false;
      out->offset = static_cast<long long>(offset);
      return true;
    };

    for (size_t i = 0; i < toks_.size(); ++i) {
      if (functionOpens_.count(i))
        pointers.clear();
      if (isPunct(i, "=")) {
        size_t lhs = prevSig(i);
        if (lhs != kNPos && toks_[lhs].kind == TokKind::Identifier &&
            !isWriteThroughObject(lhs)) {
          size_t rhs = nextSig(i);
          const std::string &name = toks_[lhs].text;
          PointerBytes value;
          if (isAllocator(allocatorName(rhs)) && declaredBytePointer(lhs)) {
            pointers[name] = PointerBytes{};
            pointers[name].elemBytes = 1;
          } else if (resolvePointer(rhs, expressionEnd(rhs), resolvePointer, &value)) {
            pointers[name] = value;
          } else {
            pointers.erase(name);
          }
        }
        continue;
      }
      if (!isPunct(i, "("))
        continue;
      size_t close = kNPos;
      if (!castClose(i, toks_.size(), &close))
        continue;
      bool hasStar = false;
      std::string type;
      for (size_t k = i + 1; k < close; ++k) {
        if (isPunct(k, "*"))
          hasStar = true;
        if (toks_[k].kind == TokKind::Identifier) {
          if (!type.empty()) type += " ";
          type += toks_[k].text;
        }
      }
      if (!hasStar)
        continue;
      size_t align = typeAlignment(type);
      if (align <= 1)
        continue;
      size_t from = nextSig(close);
      PointerBytes value;
      if (!resolvePointer(from, expressionEnd(from), resolvePointer, &value))
        continue;
      if (value.offset % static_cast<long long>(align) != 0)
        errorAt(toks_[i], "unaligned pointer: byte offset " +
                              std::to_string(value.offset) +
                              " is not a multiple of " +
                              std::to_string(align) + " for '" + type + "'");
    }
  }

  //===--------------------------------------------------------------------===//
  // SafeCC-style CFG dataflow verification.
  //
  // A small, purely compile-time abstract interpretation over the C+ token
  // stream.  The structured walker below is the CFG: compound statements are
  // blocks, `if`/`else` are explicit forks with a join at the merge point, and
  // `while`/`for` close a back-edge that is iterated to a fixed point.  Facts
  // are must-facts, so a fact survives a join only when it holds on *every*
  // incoming path.  That is what makes the two diagnostics below provable:
  // a dereference is rejected only when the pointer is NULL on every path to
  // it, and an allocation is a leak only when it is still live on every exit
  // path.  Unknown shapes are always killed rather than guessed, so valid C
  // (including `goto cleanup` and conditional cleanup) is never rejected.
  //===--------------------------------------------------------------------===//

  enum class FlowNull : uint8_t { Unknown, Null, NonNull };
  enum class FlowOwn : uint8_t { None, Live, Freed, Conflict };

  struct FlowFact {
    FlowNull null = FlowNull::Unknown;
    FlowOwn own = FlowOwn::None;
    size_t allocPos = kNPos;
    /// True only when this name was assigned an allocation expression itself,
    /// not when it merely copied another name's block (`q = p`).  Aliases share
    /// the block with their source, so releasing the source must not make the
    /// alias look like an owner that was overwritten.
    bool direct = false;
    /// May this name still own a live block on at least one joined path?
    /// `own` is a must-fact (Conflict after a join), so a path whose block
    /// was released would hide a path that leaked without this flag.
    bool mayLive = false;
  };
  using FlowState = std::map<std::string, FlowFact>;

  struct FlowBlockResult {
    FlowState out;
    bool fallsThrough = true;
  };

  std::set<std::pair<size_t, int>> flowReported_;
  std::map<std::string, std::vector<FlowState>> pendingGotos_;

  /// Declaration-keyed binding table for the function's token body: each
  /// local/parameter declaration gets a unique key so a shadowing
  /// declaration in an inner block never shares release/ownership state with
  /// the outer name (#843).
  struct FlowBinding {
    std::string name;
    std::string key;
    size_t declPos = kNPos;
    size_t scopeEnd = kNPos;
  };
  std::vector<FlowBinding> flowBindings_;
  std::map<size_t, std::string> flowDeclAt_;
  std::map<std::string, std::string> flowDisplay_;

  std::string flowDisplayName(const std::string &key) const {
    auto it = flowDisplay_.find(key);
    return it == flowDisplay_.end() ? key : it->second;
  }

  std::string flowKeyAt(size_t tok) const {
    if (tok == kNPos || tok >= toks_.size() ||
        toks_[tok].kind != TokKind::Identifier)
      return std::string();
    auto dit = flowDeclAt_.find(tok);
    if (dit != flowDeclAt_.end())
      return dit->second;
    const std::string &name = toks_[tok].text;
    const FlowBinding *best = nullptr;
    for (const auto &b : flowBindings_)
      if (b.name == name && b.declPos < tok && tok <= b.scopeEnd &&
          (!best || b.declPos > best->declPos))
        best = &b;
    return best ? best->key : name;
  }

  static bool flowDeclSpecifier(const Token &t, bool *isType) {
    const std::string &s = t.text;
    if (s == "const" || s == "volatile" || s == "register" || s == "auto" ||
        s == "static" || s == "restrict" || s == "__restrict" ||
        s == "__restrict__" || s == "inline" || s == "extern") {
      if (isType) *isType = false;
      return true;
    }
    if (s == "managed" || s == "owned") {
      if (isType) *isType = true;
      return true;
    }
    if (isTypeWord(s)) {
      if (isType) *isType = true;
      return true;
    }
    return false;
  }

  void flowAddBinding(size_t nameTok, size_t scopeEnd) {
    const std::string &name = toks_[nameTok].text;
    std::string key = name + "#" + std::to_string(nameTok);
    flowBindings_.push_back({name, key, nameTok, scopeEnd});
    flowDeclAt_[nameTok] = key;
    flowDisplay_[key] = name;
  }

  void collectFlowBindings(const FuncSig &sig) {
    flowBindings_.clear();
    flowDeclAt_.clear();
    flowDisplay_.clear();
    for (const auto &kv : sig.paramDeclPos)
      if (kv.second < toks_.size() && toks_[kv.second].kind == TokKind::Identifier) {
        std::string key = kv.first + "#" + std::to_string(kv.second);
        flowBindings_.push_back({kv.first, key, kv.second, sig.bodyClose});
        flowDeclAt_[kv.second] = key;
        flowDisplay_[key] = kv.first;
      }
    if (sig.bodyOpen >= sig.bodyClose || sig.bodyClose >= toks_.size())
      return;
    std::vector<size_t> scopeEnds;
    scopeEnds.push_back(sig.bodyClose);
    for (size_t i = sig.bodyOpen + 1; i < sig.bodyClose; ++i) {
      if (trivia(i))
        continue;
      if (isPunct(i, "{")) {
        size_t close = matchIn(i, sig.bodyClose + 1, "{", "}");
        scopeEnds.push_back(close != kNPos ? close : sig.bodyClose);
        continue;
      }
      if (isPunct(i, "}")) {
        if (scopeEnds.size() > 1)
          scopeEnds.pop_back();
        continue;
      }
      size_t p = prevSig(i);
      bool stmtStart = p == kNPos || isPunct(p, "{") || isPunct(p, "}") ||
                       isPunct(p, ";") || isPunct(p, ":") ||
                       (isPunct(p, "(") && prevSig(p) != kNPos &&
                        isIdent(prevSig(p), "for"));
      if (!stmtStart || toks_[i].kind != TokKind::Identifier)
        continue;
      size_t k = i;
      bool sawType = false;
      bool ok = true;
      while (k < sig.bodyClose) {
        if (toks_[k].kind != TokKind::Identifier)
          break;
        bool isType = false;
        if (isIdent(k, "struct") || isIdent(k, "union") || isIdent(k, "enum")) {
          sawType = true;
          k = nextSig(k);
          if (k < sig.bodyClose && toks_[k].kind == TokKind::Identifier)
            k = nextSig(k);
          continue;
        }
        if (!flowDeclSpecifier(toks_[k], &isType))
          break;
        if (isType)
          sawType = true;
        k = nextSig(k);
      }
      if (!sawType)
        continue;
      std::vector<size_t> names;
      while (k < sig.bodyClose) {
        while (k < sig.bodyClose &&
               (isPunct(k, "*") || isIdent(k, "const") ||
                isIdent(k, "volatile") || isIdent(k, "restrict")))
          k = nextSig(k);
        if (k >= sig.bodyClose || toks_[k].kind != TokKind::Identifier) {
          ok = false;
          break;
        }
        size_t nameTok = k;
        names.push_back(nameTok);
        k = nextSig(k);
        while (k < sig.bodyClose && isPunct(k, "[")) {
          size_t close = matchIn(k, sig.bodyClose + 1, "[", "]");
          k = close != kNPos ? nextSig(close) : sig.bodyClose;
        }
        if (k < sig.bodyClose && isPunct(k, "=")) {
          int paren = 0, bracket = 0, brace = 0;
          k = nextSig(k);
          while (k < sig.bodyClose) {
            if (isPunct(k, "(")) ++paren;
            else if (isPunct(k, ")")) --paren;
            else if (isPunct(k, "[")) ++bracket;
            else if (isPunct(k, "]")) --bracket;
            else if (isPunct(k, "{")) ++brace;
            else if (isPunct(k, "}")) --brace;
            else if (paren == 0 && bracket == 0 && brace == 0 &&
                     (isPunct(k, ",") || isPunct(k, ";")))
              break;
            k = nextSig(k);
          }
        }
        if (k < sig.bodyClose && isPunct(k, ",")) {
          k = nextSig(k);
          continue;
        }
        if (k < sig.bodyClose && isPunct(k, ";"))
          break;
        ok = false;
        break;
      }
      if (!ok || names.empty())
        continue;
      for (size_t nt : names)
        flowAddBinding(nt, scopeEnds.back());
    }
  }

  static FlowFact flowOf(const FlowState &s, const std::string &n) {
    auto it = s.find(n);
    return it == s.end() ? FlowFact{} : it->second;
  }

  static void flowKill(FlowFact &f) {
    f.null = FlowNull::Unknown;
    f.own = FlowOwn::None;
    f.allocPos = kNPos;
    f.direct = false;
    f.mayLive = false;
  }

  static FlowFact flowJoinFact(const FlowFact &a, const FlowFact &b) {
    FlowFact r;
    r.null = (a.null == b.null) ? a.null : FlowNull::Unknown;
    r.own = (a.own == b.own) ? a.own : FlowOwn::Conflict;
    r.allocPos = (a.allocPos == b.allocPos) ? a.allocPos : kNPos;
    r.direct = a.direct && b.direct;
    r.mayLive = a.mayLive || b.mayLive;
    if (r.mayLive && r.allocPos == kNPos) {
      if (a.mayLive && a.allocPos != kNPos)
        r.allocPos = a.allocPos;
      else if (b.mayLive && b.allocPos != kNPos)
        r.allocPos = b.allocPos;
    }
    return r;
  }

  static FlowState flowJoin(const FlowState &a, const FlowState &b) {
    FlowState out = a;
    for (const auto &kv : b) {
      auto it = out.find(kv.first);
      if (it == out.end())
        out[kv.first] = kv.second;
      else
        it->second = flowJoinFact(it->second, kv.second);
    }
    return out;
  }

  static bool flowSame(const FlowState &a, const FlowState &b) {
    if (a.size() != b.size())
      return false;
    for (const auto &kv : a) {
      auto it = b.find(kv.first);
      if (it == b.end())
        return false;
      if (it->second.null != kv.second.null ||
          it->second.own != kv.second.own ||
          it->second.allocPos != kv.second.allocPos ||
          it->second.mayLive != kv.second.mayLive)
        return false;
    }
    return true;
  }

  bool flowTypeContext(size_t i) const {
    if (i == kNPos || i >= toks_.size())
      return false;
    if (toks_[i].kind == TokKind::Identifier &&
        (isTypeWord(toks_[i].text) || toks_[i].text == "static" ||
         toks_[i].text == "restrict" || toks_[i].text == "__restrict" ||
         toks_[i].text == "__restrict__" || toks_[i].text == "register" ||
         toks_[i].text == "auto"))
      return true;
    // A tag name is not a type word, but `struct S *p`, `union U *p` and
    // `enum E *p` still declare p.  Without this, flowDeclStar() mistakes the
    // declarator star for a dereference, skips flowAssign() for
    // `struct S *p = NULL`, and never records the must-NULL fact -- so a
    // definite `p->field` defect escaped [CPLUS-SAFECC].
    if (toks_[i].kind == TokKind::Identifier) {
      size_t kw = prevSig(i);
      if (kw != kNPos && kw < toks_.size() &&
          (isIdent(kw, "struct") || isIdent(kw, "union") ||
           isIdent(kw, "enum")))
        return true;
    }
    return isPunct(i, "*");
  }

  /// True when the identifier at `lhs` is the name being declared by this
  /// statement (`int *p = ...`, `managed T *p = ...`) rather than assigned.
  /// A declaration in an inner block or a new loop pass creates a fresh
  /// binding, so it must not be reported as overwriting an earlier allocation
  /// held by a same-named outer binding.
  bool flowDeclaresName(size_t lhs) const {
    if (lhs == kNPos || lhs >= toks_.size())
      return false;
    size_t p = prevSig(lhs);
    bool sawType = false;
    while (p != kNPos && p < toks_.size()) {
      const Token &t = toks_[p];
      if (isPunct(p, "*") || isPunct(p, "(")) {
        p = prevSig(p);
        continue;
      }
      if (t.kind == TokKind::Identifier) {
        const std::string &s = t.text;
        if (s == "struct" || s == "union" || s == "enum") {
          p = prevSig(p);
          if (p != kNPos)
            p = prevSig(p);
          sawType = true;
          continue;
        }
        if (flowTypeContext(p) || s == "managed" || s == "owned" ||
            s == "const" || s == "volatile" || s == "unsigned" ||
            s == "signed" || s == "long" || s == "short" ||
            s == "register" || s == "auto") {
          if (s != "const" && s != "volatile" && s != "register" &&
              s != "auto")
            sawType = true;
          p = prevSig(p);
          continue;
        }
      }
      break;
    }
    if (!sawType || p == kNPos || p >= toks_.size())
      return false;
    return isPunct(p, ";") || isPunct(p, "{") || isPunct(p, "}") ||
           isPunct(p, "(") || isIdent(p, "for") || isIdent(p, "if") ||
           isIdent(p, "while");
  }

  /// A `*` to the left of an identifier is a declarator star (not a deref)
  /// when a type word sits immediately to its left, including `T **p`.
  bool flowDeclStar(size_t star) const {
    size_t before = prevSig(star);
    if (before == kNPos || before >= toks_.size())
      return false;
    if (flowTypeContext(before) && !isPunct(before, "*"))
      return true;
    if (isPunct(before, "*")) {
      size_t before2 = prevSig(before);
      return before2 != kNPos && before2 < toks_.size() &&
             flowTypeContext(before2) && !isPunct(before2, "*");
    }
    return false;
  }

  size_t flowMatchBack(size_t close, const char *l, const char *r) const {
    int depth = 0;
    size_t i = close;
    while (true) {
      if (isPunct(i, r))
        ++depth;
      else if (isPunct(i, l) && --depth == 0)
        return i;
      if (i == 0)
        break;
      --i;
    }
    return kNPos;
  }

  /// `sizeof` does not evaluate its operand: `*p` inside it is not a deref.
  bool flowInsideSizeof(size_t pos) const {
    size_t i = pos;
    while (i > 0) {
      --i;
      if (isPunct(i, ")")) {
        size_t open = flowMatchBack(i, "(", ")");
        if (open == kNPos)
          return false;
        size_t before = prevSig(open);
        if (before != kNPos && before < toks_.size() &&
            isIdent(before, "sizeof"))
          return true;
        i = open;
      } else if (isIdent(i, "sizeof")) {
        // Unparenthesized operand (`sizeof *p`, `sizeof p[0]`). sizeof does
        // not evaluate it, so no null/leak diagnostic may be raised.
        return true;
      } else if (isPunct(i, "{") || isPunct(i, ";")) {
        return false;
      }
    }
    return false;
  }

  /// A dereference inside the true or false arm of `p ? ... : ...` is guarded
  /// by `p` (or `!p`), so the raw must-NULL fact must not be used there.
  bool flowInsideTernary(size_t pos, const std::string &name) const {
    size_t i = pos;
    int depth = 0;
    while (i > 0) {
      --i;
      if (isPunct(i, ")")) ++depth;
      else if (isPunct(i, "(")) --depth;
      else if (depth == 0 && isPunct(i, "?")) {
        size_t c = prevSig(i);
        if (c != kNPos && isIdent(c, name))
          return true;
        if (c != kNPos && isPunct(c, "!")) {
          size_t d = prevSig(c);
          if (d != kNPos && isIdent(d, name))
            return true;
        }
        return false;
      } else if (depth == 0 &&
                 (isPunct(i, ";") || isPunct(i, "{") || isPunct(i, "}"))) {
        return false;
      }
    }
    return false;
  }

  size_t flowStatementEnd(size_t from, size_t end) const {
    int paren = 0, bracket = 0, brace = 0;
    for (size_t k = from; k < end; ++k) {
      if (isPunct(k, "(")) ++paren;
      else if (isPunct(k, ")")) --paren;
      else if (isPunct(k, "[")) ++bracket;
      else if (isPunct(k, "]")) --bracket;
      else if (isPunct(k, "{")) ++brace;
      else if (isPunct(k, "}")) --brace;
      else if (isPunct(k, ";") && paren == 0 && bracket == 0 && brace == 0)
        return k;
    }
    return end;
  }

  /// Interpret the null fact of a condition under `truth`.  Only shapes that
  /// are unambiguous in the token stream are handled; everything else is
  /// returned untouched so no path fact is ever guessed.
  FlowState flowRefine(const FlowState &state, size_t from, size_t to,
                       bool truth) const {
    FlowState out = state;
    std::vector<size_t> s;
    for (size_t k = from; k < to; ++k)
      if (!trivia(k))
        s.push_back(k);
    while (s.size() >= 3 && isPunct(s.front(), "(") &&
           isPunct(s.back(), ")")) {
      size_t close = kNPos;
      for (size_t n = 0; n < s.size(); ++n) {
        if (isPunct(s[n], "(")) {
          size_t d = 0;
          for (size_t m = n; m < s.size(); ++m) {
            if (isPunct(s[m], "(")) ++d;
            else if (isPunct(s[m], ")") && --d == 0) { close = m; break; }
          }
          break;
        }
      }
      if (close != s.size() - 1)
        break;
      s.erase(s.begin());
      s.pop_back();
    }
    // `a && b` gives facts about both operands only when it is true;
    // `a || b` gives facts about both only when it is false.  Splitting here
    // keeps guards such as `if (p && p->field)` from being false positives.
    {
      int depth = 0;
      for (size_t n = 0; n < s.size(); ++n) {
        if (isPunct(s[n], "(")) ++depth;
        else if (isPunct(s[n], ")")) --depth;
        else if (depth == 0 && (isPunct(s[n], "&&") || isPunct(s[n], "||")) &&
                 n > 0 && n + 1 < s.size()) {
          bool isAnd = isPunct(s[n], "&&");
          if ((isAnd && truth) || (!isAnd && !truth)) {
            out = flowRefine(out, s.front(), s[n], truth);
            out = flowRefine(out, s[n] + 1, s.back() + 1, truth);
          }
          return out;
        }
      }
    }
    auto setNull = [&](const std::string &n, FlowNull f) {
      auto it = out.find(n);
      if (it == out.end())
        return;
      it->second.null = f;
      // malloc may return NULL: on a path where the allocation is null there
      // is no live block to leak, so drop the ownership fact on that path.
      if (f == FlowNull::Null && it->second.own == FlowOwn::Live) {
        it->second.own = FlowOwn::None;
        it->second.allocPos = kNPos;
        it->second.mayLive = false;
      }
    };
    if (s.size() == 2 && isPunct(s[0], "!") &&
        toks_[s[1]].kind == TokKind::Identifier) {
      setNull(flowKeyAt(s[1]), truth ? FlowNull::Null : FlowNull::NonNull);
      return out;
    }
    if (s.size() == 1 && toks_[s[0]].kind == TokKind::Identifier) {
      setNull(flowKeyAt(s[0]), truth ? FlowNull::NonNull : FlowNull::Null);
      return out;
    }
    size_t op = kNPos;
    bool equal = false;
    for (size_t n = 1; n + 1 < s.size(); ++n) {
      if (isPunct(s[n], "==") || isPunct(s[n], "!=")) {
        op = n;
        equal = isPunct(s[n], "==");
        break;
      }
    }
    if (op == kNPos)
      return out;
    auto nullConst = [&](size_t a, size_t b) {
      if (a >= b)
        return false;
      auto isZero = [&](size_t t) {
        return isIdent(t, "NULL") ||
               (toks_[t].kind == TokKind::Number && toks_[t].text == "0");
      };
      if (b - a == 1)
        return isZero(s[a]);
      // Casted null constants: (int *)0, (ipt)0, ((int *)0).  Only a pure
      // type-name cast of a zero constant is accepted, so an arbitrary
      // expression is never mistaken for NULL.
      if (b - a >= 3 && isZero(s[b - 1]) && isPunct(s[b - 2], ")")) {
        size_t open = kNPos;
        int depth = 0;
        for (size_t n = b - 2; n-- > a;) {
          if (isPunct(s[n], ")"))
            ++depth;
          else if (isPunct(s[n], "(")) {
            if (depth == 0) {
              open = n;
              break;
            }
            --depth;
          }
        }
        if (open != kNPos && open + 1 < b - 2) {
          bool typeOnly = true;
          for (size_t n = open + 1; n < b - 2; ++n) {
            if (toks_[s[n]].kind == TokKind::Identifier ||
                isPunct(s[n], "*"))
              continue;
            typeOnly = false;
            break;
          }
          if (typeOnly)
            return true;
        }
      }
      return false;
    };
    auto varName = [&](size_t a, size_t b, size_t *tokOut) {
      if (a >= b || b - a != 1)
        return false;
      if (toks_[s[a]].kind != TokKind::Identifier)
        return false;
      if (out.count(flowKeyAt(s[a])) == 0)
        return false;
      *tokOut = s[a];
      return true;
    };
    size_t nameTok = kNPos;
    bool leftVar = varName(0, op, &nameTok) && nullConst(op + 1, s.size());
    if (!leftVar) {
      nameTok = kNPos;
      leftVar = varName(op + 1, s.size(), &nameTok) && nullConst(0, op);
    }
    if (!leftVar)
      return out;
    FlowNull whenTrue = equal ? FlowNull::Null : FlowNull::NonNull;
    FlowNull whenFalse = equal ? FlowNull::NonNull : FlowNull::Null;
    setNull(flowKeyAt(nameTok), truth ? whenTrue : whenFalse);
    return out;
  }

  /// Apply an assignment to the tracked fact for `name`.
  void flowAssign(FlowState &state, const std::string &name, size_t eq) {
    std::vector<size_t> r;
    for (size_t k = nextSig(eq); k < toks_.size() && !isPunct(k, ";") &&
                              !isPunct(k, ","); ++k)
      if (!trivia(k))
        r.push_back(k);

    if (r.empty()) {
      auto it = state.find(name);
      if (it != state.end())
        flowKill(it->second);
      return;
    }
    const std::string alloc = allocatorName(r[0]);
    if (alloc == "malloc" || alloc == "calloc" || alloc == "cplus_alloc" ||
        alloc == "cplus_zalloc" || alloc == "cplus_new" ||
        alloc == "cplus_new_array") {
      // A new allocation assigned to a name that still owns a live block on
      // every path loses the only handle to the old one.  Clearing a pointer
      // (`p = NULL`) and alias rebinding stay accepted: common C shapes that
      // the suite pins.
      {
        auto prior = state.find(name);
        // Another live name still owns the previous block (an alias), so
        // overwriting this binding does not lose the allocation (#842).
        bool heldByAlias = false;
        if (prior != state.end() && prior->second.allocPos != kNPos)
          for (const auto &kv : state)
            if (kv.first != name &&
                kv.second.allocPos == prior->second.allocPos &&
                (kv.second.own == FlowOwn::Live || kv.second.mayLive))
              heldByAlias = true;
        if (!heldByAlias && prior != state.end() &&
            prior->second.own == FlowOwn::Live &&
            prior->second.allocPos != kNPos && prior->second.direct &&
            !flowDeclaresName(prevSig(eq)))
          reportFlowReassignLeak(eq, flowDisplayName(name));
      }
      FlowFact f;
      f.null = FlowNull::Unknown; // allocation may fail; never assume non-null
      f.own = FlowOwn::Live;
      f.allocPos = r[0];
      f.direct = true;
      f.mayLive = true;
      state[name] = f;
      return;
    }
    bool nullConst = isIdent(r.back(), "NULL") ||
                     (toks_[r.back()].kind == TokKind::Number &&
                      toks_[r.back()].text == "0");
    bool casted = isPunct(r[0], "(") && r.size() >= 3 &&
                  isPunct(r[r.size() - 2], ")");
    if (nullConst && (r.size() == 1 || casted)) {
      FlowFact f;
      f.null = FlowNull::Null; // reassigning drops any prior ownership
      state[name] = f;
      return;
    }
    if (r.size() == 1 && toks_[r[0]].kind == TokKind::Identifier) {
      std::string src = flowKeyAt(r[0]);
      auto it = state.find(src);
      FlowFact f;
      if (it != state.end()) {
        f = it->second;
        f.direct = false; // a copy, not this name's own allocation
        // Keep the source fact: both names now refer to the same live block,
        // so releasing either one updates every alias sharing its allocPos.
      }
      state[name] = f;
      return;
    }
    state[name] = FlowFact{}; // unknown shape: no fact survives
  }

  void reportFlowNull(size_t pos, const std::string &name) {
    if (!flowReported_.insert({pos, 0}).second)
      return;
    errorAt(toks_[pos], "[CPLUS-SAFECC] definite null dereference of '" + name +
                            "': null pointer dereference on every path to "
                            "this access");
  }

  void reportFlowReassignLeak(size_t pos, const std::string &name) {
    if (!flowReported_.insert({pos, 2}).second)
      return;
    errorAt(toks_[pos], "[CPLUS-SAFECC] memory leak: allocation held by '" +
                            name +
                            "' is overwritten without being released");
  }

  void reportFlowLeak(size_t pos, const std::string &name) {
    if (!flowReported_.insert({pos, 1}).second)
      return;
    errorAt(toks_[pos], "[CPLUS-SAFECC] definite memory leak: allocation held "
                            "by '" +
                            name +
                            "' reaches every function exit without being "
                            "released");
  }

  void reportFlowPossibleLeak(size_t pos, const std::string &name) {
    if (!flowReported_.insert({pos, 3}).second)
      return;
    const std::string msg =
        "[CPLUS-SAFECC] possible memory leak: allocation held by '" + name +
        "' reaches a function exit without being released on at least one "
        "path";
    if (strict_) {
      errorAt(toks_[pos], msg,
              "release the allocation on every exit path or transfer "
              "ownership explicitly (for example by returning it)");
    } else {
      noteAt(toks_[pos], msg,
             "release the allocation on every exit path or transfer ownership "
             "explicitly (for example by returning it)");
    }
  }

  /// Structured CFG walk of the token range [begin, end) (end is a `}` or a
  /// statement terminator).  `exits` accumulates the state at every return
  /// and at the end of the function body so the caller can prove leaks.
  FlowBlockResult analyzeFlowRange(
      size_t begin, size_t end, FlowState state,
      std::vector<std::pair<size_t, FlowState>> *exits,
      std::vector<FlowState> *breakOut = nullptr,
      std::vector<FlowState> *continueOut = nullptr,
      bool bodyRange = false) {
    size_t i = begin;
    bool returned = false;
    bool linearDead = false;
    auto killAll = [&](FlowState &st) {
      for (auto &kv : st)
        flowKill(kv.second);
    };
    while (i < end) {
      if (trivia(i)) {
        ++i;
        continue;
      }
      if (isPunct(i, ";")) {
        if (returned) {
          if (bodyRange) {
            returned = false;
            linearDead = true;
            killAll(state);
            ++i;
            continue;
          }
          return {state, false};
        }
        ++i;
        continue;
      }

      // A label joins every gotos recorded for it. Labels after a return are
      // still visited in the function body range so goto edges are modelled.
      if (toks_[i].kind == TokKind::Identifier &&
          isPunct(nextSig(i), ":") && toks_[i].text != "default" &&
          toks_[i].text != "case") {
        size_t prev = prevSig(i);
        bool stmtStart = prev == kNPos || isPunct(prev, ";") ||
                         isPunct(prev, "{") || isPunct(prev, "}") ||
                         isPunct(prev, ":");
        if (stmtStart) {
          auto pit = pendingGotos_.find(toks_[i].text);
          if (pit != pendingGotos_.end()) {
            if (linearDead) {
              state.clear();
              linearDead = false;
            }
            for (const auto &ps : pit->second)
              state = state.empty() ? ps : flowJoin(state, ps);
            pendingGotos_.erase(pit);
          }
          i = nextSig(nextSig(i));
          continue;
        }
      }

      // Nested compound statement: a new basic-block region.
      if (isPunct(i, "{")) {
        size_t close = matchIn(i, end, "{", "}");
        if (close == kNPos || close > end)
          break;
        FlowBlockResult r =
            analyzeFlowRange(i + 1, close, state, exits, breakOut,
                             continueOut, false);
        if (!r.fallsThrough) {
          if (bodyRange) {
            linearDead = true;
            killAll(state);
            i = close + 1;
            continue;
          }
          return {state, false};
        }
        state = r.out;
        i = close + 1;
        continue;
      }

      // if / else: fork, walk both arms, join at the merge point.
      if (isIdent(i, "if")) {
        size_t lp = nextSig(i);
        if (!isPunct(lp, "(")) { ++i; continue; }
        size_t rp = matchIn(lp, end, "(", ")");
        if (rp == kNPos || rp >= end) { ++i; continue; }
        size_t thenPos = nextSig(rp);
        if (thenPos >= end) { ++i; continue; }
        // Evaluate effects inside the condition too: a call such as
        // `if (pthread_create(..., p) != 0) return 1;` passes p to a callee
        // that may take or release it, so ownership must not survive the test.
        FlowState condState =
            analyzeFlowRange(lp + 1, rp, state, exits, breakOut,
                                   continueOut, false).out;
        FlowState thenIn = flowRefine(condState, lp + 1, rp, true);
        FlowState elseIn = flowRefine(condState, lp + 1, rp, false);
        size_t afterThen;
        FlowBlockResult thenR;
        if (isPunct(thenPos, "{")) {
          size_t close = matchIn(thenPos, end, "{", "}");
          if (close == kNPos || close > end) { ++i; continue; }
          thenR = analyzeFlowRange(thenPos + 1, close, thenIn, exits,
                                   breakOut, continueOut, false);
          afterThen = close + 1;
        } else {
          size_t stop = flowStatementEnd(thenPos, end);
          thenR = analyzeFlowRange(thenPos, stop, thenIn, exits, breakOut,
                                   continueOut, false);
          afterThen = stop < end ? nextSig(stop) : end;
        }
        bool fall = false;
        FlowState merged;
        size_t after = afterThen;
        // For a braceless `then`, afterThen is already nextSig(stop) and so
        // already points at the `else` token.  Calling nextSig() again here
        // would step past `else` and walk its body with the joined (Unknown)
        // null fact instead of the false-branch fact, hiding definite NULL
        // dereferences in the else arm.  Only skip leading trivia for the
        // braced case, where afterThen is close + 1.
        size_t es = afterThen;
        while (es < end && trivia(es))
          ++es;
        if (es < end && isIdent(es, "else")) {
          size_t elsePos = nextSig(es);
          FlowBlockResult elseR;
          if (elsePos < end && isPunct(elsePos, "{")) {
            size_t close = matchIn(elsePos, end, "{", "}");
            if (close == kNPos || close > end) { ++i; continue; }
            elseR = analyzeFlowRange(elsePos + 1, close, elseIn, exits,
                                     breakOut, continueOut, false);
            after = close + 1;
          } else {
            size_t stop = flowStatementEnd(elsePos, end);
            elseR = analyzeFlowRange(elsePos, stop, elseIn, exits, breakOut,
                                     continueOut, false);
            after = stop < end ? nextSig(stop) : end;
          }
          if (thenR.fallsThrough && elseR.fallsThrough) {
            merged = flowJoin(thenR.out, elseR.out);
            fall = true;
          } else if (thenR.fallsThrough) {
            merged = thenR.out;
            fall = true;
          } else if (elseR.fallsThrough) {
            merged = elseR.out;
            fall = true;
          }
        } else if (thenR.fallsThrough) {
          merged = flowJoin(thenR.out, elseIn);
          fall = true;
        } else {
          merged = elseIn; // the fall-through arm is the negated condition
          fall = true;
        }
        if (!fall) {
          if (bodyRange) {
            linearDead = true;
            killAll(state);
            i = after;
            continue;
          }
          return {state, false};
        }
        state = merged;
        i = after;
        continue;
      }

      // while / for: close the back-edge and iterate to a fixed point.
      if (isIdent(i, "while") || isIdent(i, "for")) {
        bool isFor = isIdent(i, "for");
        size_t lp = nextSig(i);
        if (!isPunct(lp, "(")) { ++i; continue; }
        size_t rp = matchIn(lp, end, "(", ")");
        if (rp == kNPos || rp >= end) { ++i; continue; }
        size_t bodyPos = nextSig(rp);
        if (bodyPos >= end) { ++i; continue; }
        size_t bodyOpen = kNPos, bodyClose = kNPos;
        if (isPunct(bodyPos, "{")) {
          bodyOpen = bodyPos;
          bodyClose = matchIn(bodyOpen, end, "{", "}");
        } else {
          bodyClose = flowStatementEnd(bodyPos, end);
        }
        if (bodyClose == kNPos || bodyClose > end) { ++i; continue; }

        size_t condFrom = lp + 1, condTo = rp;
        if (isFor) {
          size_t s1 = kNPos, s2 = kNPos;
          int paren = 0;
          for (size_t k = lp + 1; k < rp; ++k) {
            if (isPunct(k, "(")) ++paren;
            else if (isPunct(k, ")")) --paren;
            else if (isPunct(k, ";") && paren == 0) {
              if (s1 == kNPos) s1 = k;
              else { s2 = k; break; }
            }
          }
          if (s1 != kNPos && s2 != kNPos) {
            FlowBlockResult init = analyzeFlowRange(
                lp + 1, s1, state, exits, breakOut, continueOut, false);
            if (!init.fallsThrough)
              return {state, false};
            state = init.out;
            condFrom = s1 + 1;
            condTo = s2;
          } else {
            // Unparseable header: drop every fact rather than guess.
            for (auto &kv : state)
              flowKill(kv.second);
            i = bodyClose + 1;
            continue;
          }
        }

        FlowState head = state;
        std::vector<FlowState> loopBreaks;
        std::vector<FlowState> loopConts;
        for (int iter = 0; iter < 4; ++iter) {
          FlowState in = flowRefine(head, condFrom, condTo, true);
          FlowBlockResult body =
              bodyOpen != kNPos
                  ? analyzeFlowRange(bodyOpen + 1, bodyClose, in, exits,
                                     &loopBreaks, &loopConts, false)
                  : analyzeFlowRange(bodyPos, bodyClose, in, exits,
                                     &loopBreaks, &loopConts, false);
          FlowState candidate = body.fallsThrough ? body.out : FlowState{};
          for (const auto &cs : loopConts)
            candidate = flowJoin(candidate, cs);
          if (isFor) {
            size_t s2 = kNPos;
            int paren = 0;
            for (size_t k = lp + 1; k < rp; ++k) {
              if (isPunct(k, "(")) ++paren;
              else if (isPunct(k, ")")) --paren;
              else if (isPunct(k, ";") && paren == 0) {
                if (s2 == kNPos) s2 = k;
                else { s2 = k; break; }
              }
            }
            if (s2 != kNPos && s2 + 1 < rp)
              candidate = analyzeFlowRange(s2 + 1, rp, candidate, exits,
                                           breakOut, continueOut, false).out;
          }
          FlowState nextHead = flowJoin(head, candidate);
          if (flowSame(nextHead, head)) {
            head = nextHead;
            break;
          }
          head = nextHead;
        }
        state = flowRefine(head, condFrom, condTo, false);
        for (const auto &bs : loopBreaks)
          state = flowJoin(state, bs);
        i = bodyClose + 1;
        continue;
      }

      // `do { } while ();` runs its body once before the test.
      if (isIdent(i, "do")) {
        size_t body = nextSig(i);
        size_t open = kNPos, close = kNPos;
        if (body < end && isPunct(body, "{")) {
          open = body;
          close = matchIn(open, end, "{", "}");
        }
        if (close != kNPos && close <= end) {
          std::vector<FlowState> doBreaks;
          std::vector<FlowState> doConts;
          FlowBlockResult first = analyzeFlowRange(
              open + 1, close, state, exits, &doBreaks, &doConts, false);
          FlowState afterDo;
          bool haveAfter = first.fallsThrough;
          if (first.fallsThrough)
            afterDo = flowJoin(state, first.out);
          for (const auto &cs : doConts) {
            afterDo = haveAfter ? flowJoin(afterDo, cs) : cs;
            haveAfter = true;
          }
          for (const auto &bs : doBreaks) {
            afterDo = haveAfter ? flowJoin(afterDo, bs) : bs;
            haveAfter = true;
          }
          if (!haveAfter)
            return {state, false};
          state = afterDo;
          size_t w = nextSig(close);
          size_t after = end;
          if (w < end && isIdent(w, "while")) {
            size_t lp = nextSig(w);
            size_t rp = lp != kNPos && lp < end ? matchIn(lp, end, "(", ")")
                                                : kNPos;
            if (rp != kNPos && rp < end) {
              state = flowRefine(state, lp + 1, rp, false);
              after = nextSig(rp);
              if (after < end && isPunct(after, ";"))
                after = nextSig(after);
            }
          }
          i = after;
          continue;
        }
        ++i;
        continue;
      }

      // goto: record the outgoing state for the target label. Inside a
      // compound function body the walk continues so the label is still
      // visited; inside a branch the goto ends that branch's straight path.
      if (isIdent(i, "goto")) {
        size_t lab = nextSig(i);
        if (lab < end && toks_[lab].kind == TokKind::Identifier)
          pendingGotos_[toks_[lab].text].push_back(state);
        if (bodyRange) {
          killAll(state);
          linearDead = true;
          size_t stop = flowStatementEnd(i, end);
          i = stop < end ? nextSig(stop) : end;
          continue;
        }
        return {state, false};
      }

      // switch: walk each case arm from the dispatch state, collect break
      // states, and join the reachable arms after the switch.
      if (isIdent(i, "switch")) {
        size_t lp = nextSig(i);
        size_t rp = lp != kNPos && lp < end ? matchIn(lp, end, "(", ")")
                                            : kNPos;
        size_t body = rp != kNPos ? nextSig(rp) : kNPos;
        if (body != kNPos && body < end && isPunct(body, "{")) {
          size_t close = matchIn(body, end, "{", "}");
          if (close != kNPos && close <= end) {
            struct Arm {
              size_t label;
              size_t start;
            };
            std::vector<Arm> arms;
            bool hasDefault = false;
            for (size_t k = body + 1; k < close; ++k) {
              if (!isIdent(k, "case") && !isIdent(k, "default"))
                continue;
              int braceDepth = 0;
              for (size_t m = body + 1; m < k; ++m) {
                if (isPunct(m, "{")) ++braceDepth;
                else if (isPunct(m, "}")) --braceDepth;
              }
              if (braceDepth != 0)
                continue;
              if (isIdent(k, "default"))
                hasDefault = true;
              size_t colon = kNPos;
              int pd = 0, bd = 0, braceD = 0;
              for (size_t m = k; m < close; ++m) {
                if (isPunct(m, "(")) ++pd;
                else if (isPunct(m, ")")) --pd;
                else if (isPunct(m, "[")) ++bd;
                else if (isPunct(m, "]")) --bd;
                else if (isPunct(m, "{")) ++braceD;
                else if (isPunct(m, "}") && braceD > 0) --braceD;
                else if (isPunct(m, ":") && pd == 0 && bd == 0 && braceD == 0) {
                  colon = m;
                  break;
                }
              }
              if (colon != kNPos)
                arms.push_back({k, nextSig(colon)});
            }
            if (!arms.empty()) {
              std::vector<FlowState> breaks;
              FlowState switchState = state;
              FlowState fall;
              bool hasFall = false;
              for (size_t a = 0; a < arms.size(); ++a) {
                size_t armStart = arms[a].start;
                size_t armEnd =
                    (a + 1 < arms.size()) ? arms[a + 1].label : close;
                FlowState entry =
                    hasFall ? flowJoin(switchState, fall) : switchState;
                FlowBlockResult r = analyzeFlowRange(
                    armStart, armEnd, entry, exits, &breaks, continueOut,
                    false);
                if (r.fallsThrough) {
                  fall = r.out;
                  hasFall = true;
                } else {
                  hasFall = false;
                }
              }
              FlowState after;
              bool haveAfter = false;
              auto addAfter = [&](const FlowState &s) {
                if (!haveAfter) {
                  after = s;
                  haveAfter = true;
                } else {
                  after = flowJoin(after, s);
                }
              };
              if (!hasDefault)
                addAfter(switchState);
              if (hasFall)
                addAfter(fall);
              for (const auto &bs : breaks)
                addAfter(bs);
              if (!haveAfter) {
                if (bodyRange) {
                  linearDead = true;
                  state = FlowState{};
                } else {
                  return {state, false};
                }
              } else {
                state = after;
              }
              i = close + 1;
              continue;
            }
          }
        }
        killAll(state);
        ++i;
        continue;
      }

      // break leaves the enclosing switch arm or loop (captured in
      // breakOut); continue feeds the enclosing loop's back-edge.
      if (isIdent(i, "break")) {
        if (breakOut) {
          breakOut->push_back(state);
          return {state, false};
        }
        killAll(state);
        if (bodyRange)
          linearDead = true;
        ++i;
        continue;
      }
      if (isIdent(i, "continue")) {
        if (continueOut) {
          continueOut->push_back(state);
          return {state, false};
        }
        killAll(state);
        ++i;
        continue;
      }
      if (isIdent(i, "case") || isIdent(i, "default")) {
        killAll(state);
        ++i;
        continue;
      }

      if (isIdent(i, "return")) {
        FlowState out = state;
        size_t value = nextSig(i);
        size_t stop = flowStatementEnd(i, end);
        if (value < stop && toks_[value].kind == TokKind::Identifier) {
          auto it = out.find(flowKeyAt(value));
          if (it != out.end()) {
            size_t ap = it->second.own == FlowOwn::Live
                            ? it->second.allocPos
                            : kNPos;
            for (auto &kv : out) {
              if (&kv.second == &it->second ||
                  (ap != kNPos && kv.second.allocPos == ap)) {
                kv.second.own = FlowOwn::None; // transferred to caller
                kv.second.allocPos = kNPos;
                kv.second.mayLive = false;
              }
            }
          }
        }
        exits->push_back({i, std::move(out)});
        // Keep walking the expression so its dereferences are still checked;
        // the terminating `;` ends this path below.
        returned = true;
      }

      // free(p): an OwnedLive pointer becomes Freed.  No double-free report
      // is emitted here (many valid programs free twice on disjoint paths).
      if (isIdent(i, "free")) {
        size_t lp = nextSig(i);
        if (isPunct(lp, "(")) {
          size_t rp = matchIn(lp, end, "(", ")");
          if (rp != kNPos && rp < end) {
            size_t arg = kNPos;
            for (size_t k = lp + 1; k < rp; ++k) {
              if (trivia(k)) continue;
              if (arg != kNPos) { arg = kNPos; break; }
              arg = k;
            }
            if (arg != kNPos && toks_[arg].kind == TokKind::Identifier) {
              auto it = state.find(flowKeyAt(arg));
              if (it != state.end() &&
                  (it->second.own == FlowOwn::Live ||
                   it->second.mayLive ||
                   (it->second.own == FlowOwn::Conflict &&
                    it->second.allocPos != kNPos))) {
                size_t ap = it->second.allocPos;
                for (auto &kv : state) {
                  if (&kv.second == &it->second ||
                      (ap != kNPos && kv.second.allocPos == ap)) {
                    kv.second.own = FlowOwn::Freed;
                    kv.second.mayLive = false;
                  }
                }
              }
            }
          }
        }
      }

      // Calls and realloc consume/kill facts for the names they mention.
      // Control keywords and the ownership primitives themselves are exempt.
      if (isPunct(i, "(") && i > 0) {
        size_t callee = prevSig(i);
        if (callee != kNPos && toks_[callee].kind == TokKind::Identifier &&
            !isTypeWord(toks_[callee].text) &&
            toks_[callee].text != "sizeof" && toks_[callee].text != "free" &&
            toks_[callee].text != "malloc" && toks_[callee].text != "calloc" &&
            toks_[callee].text != "if" && toks_[callee].text != "while" &&
            toks_[callee].text != "for" && toks_[callee].text != "switch" &&
            toks_[callee].text != "return") {
          size_t rp = matchIn(i, end, "(", ")");
          if (rp != kNPos && rp < end) {
            for (auto &kv : state) {
              bool mentioned = false;
              for (size_t k = i + 1; k < rp; ++k) {
                if (toks_[k].kind != TokKind::Identifier ||
                    flowKeyAt(k) != kv.first)
                  continue;
                mentioned = true;
                break;
              }
              if (!mentioned)
                continue;
              // A callee may release (or take) the block, so ownership is
              // never assumed to survive a call.  Aliases of the same block
              // lose it too: releasing `mid` also frees the block `buf`
              // still names.
              size_t ap = kv.second.allocPos;
              // The null fact, however, cannot change through a plain
              // by-value argument; a real out-param write requires `&p` and
              // is killed below.
              kv.second.own = FlowOwn::None;
              kv.second.allocPos = kNPos;
              kv.second.mayLive = false;
              if (ap != kNPos)
                for (auto &other : state) {
                  if (&other.second == &kv.second ||
                      other.second.allocPos != ap)
                    continue;
                  other.second.own = FlowOwn::None;
                  other.second.allocPos = kNPos;
                  other.second.mayLive = false;
                }
            }
          }
        }
      }

      // `&p` lets the pointer be written from outside this path.
      if (toks_[i].kind == TokKind::Identifier && isPunct(prevSig(i), "&")) {
        auto it = state.find(flowKeyAt(i));
        if (it != state.end())
          flowKill(it->second);
      }

      // Plain assignment to a scalar local (never a field, array element or
      // a write through another pointer).
      if (isPunct(i, "=") && i > 0) {
        size_t lhs = prevSig(i);
        bool lhsIdent = lhs != kNPos && lhs < toks_.size() &&
                        toks_[lhs].kind == TokKind::Identifier;
        bool lhsSubscript = lhs != kNPos && lhs < toks_.size() &&
                            isPunct(lhs, "]");
        if (lhsIdent) {
          size_t before = prevSig(lhs);
          size_t after = nextSig(lhs);
          bool field = before != kNPos && before < toks_.size() &&
                       (isPunct(before, ".") || isPunct(before, "->"));
          bool throughPtr = before != kNPos && before < toks_.size() &&
                            isPunct(before, "*") && !flowDeclStar(before);
          bool element = after < toks_.size() && isPunct(after, "[");
          bool global = globals_.count(toks_[lhs].text) != 0;
          if (!field && !throughPtr && !element && !global) {
            flowAssign(state, flowKeyAt(lhs), i);
          } else if (field || throughPtr || element || global) {
            // Storing an owned local into a struct field, an array element,
            // a global slot or an out-parameter transfers ownership out of
            // this function's local tracking; it is no longer this name's
            // own live block.
            std::vector<size_t> r;
            for (size_t k = nextSig(i); k < toks_.size() &&
                                      !isPunct(k, ";") && !isPunct(k, ","); ++k)
              if (!trivia(k))
                r.push_back(k);
            size_t src = kNPos;
            if (r.size() == 1 && toks_[r[0]].kind == TokKind::Identifier) {
              src = r[0];
            } else if (r.size() >= 3 && isPunct(r[0], "(") &&
                       isPunct(r[r.size() - 2], ")") &&
                       toks_[r.back()].kind == TokKind::Identifier) {
              src = r.back();
            }
            if (src != kNPos) {
              auto it = state.find(flowKeyAt(src));
              if (it != state.end() &&
                  (it->second.own == FlowOwn::Live || it->second.mayLive)) {
                size_t ap = it->second.allocPos;
                for (auto &kv : state)
                  if (&kv.second == &it->second ||
                      (ap != kNPos && kv.second.allocPos == ap)) {
                    kv.second.own = FlowOwn::None;
                    kv.second.allocPos = kNPos;
                    kv.second.mayLive = false;
                  }
              }
            }
          }
        } else if (lhsSubscript) {
          // `g_arr[0] = p;` transfers ownership to the element.
          std::vector<size_t> r;
          for (size_t k = nextSig(i); k < toks_.size() &&
                                    !isPunct(k, ";") && !isPunct(k, ","); ++k)
            if (!trivia(k))
              r.push_back(k);
          size_t src = kNPos;
          if (r.size() == 1 && toks_[r[0]].kind == TokKind::Identifier)
            src = r[0];
          else if (r.size() >= 3 && isPunct(r[0], "(") &&
                   isPunct(r[r.size() - 2], ")") &&
                   toks_[r.back()].kind == TokKind::Identifier)
            src = r.back();
          if (src != kNPos) {
            auto it = state.find(flowKeyAt(src));
            if (it != state.end() &&
                (it->second.own == FlowOwn::Live || it->second.mayLive)) {
              size_t ap = it->second.allocPos;
              for (auto &kv : state)
                if (&kv.second == &it->second ||
                    (ap != kNPos && kv.second.allocPos == ap)) {
                  kv.second.own = FlowOwn::None;
                  kv.second.allocPos = kNPos;
                  kv.second.mayLive = false;
                }
            }
          }
        }
      }

      // A dereference of a must-NULL pointer is a provable defect.
      if (toks_[i].kind == TokKind::Identifier && !flowInsideSizeof(i)) {
        auto it = state.find(flowKeyAt(i));
        if (it != state.end() && it->second.null == FlowNull::Null &&
            !flowInsideTernary(i, toks_[i].text)) {
          size_t prev = prevSig(i);
          size_t next = nextSig(i);
          bool starDeref = prev != kNPos && prev < toks_.size() &&
                           isPunct(prev, "*") && !flowDeclStar(prev) &&
                           prev > 0 &&
                           (isPunct(prevSig(prev), ";") ||
                            isPunct(prevSig(prev), "{") ||
                            isPunct(prevSig(prev), "}") ||
                            isPunct(prevSig(prev), "(") ||
                            isPunct(prevSig(prev), "=") ||
                            isPunct(prevSig(prev), ",") ||
                            isPunct(prevSig(prev), "!") ||
                            isPunct(prevSig(prev), "?") ||
                            isPunct(prevSig(prev), ":") ||
                            isIdent(prevSig(prev), "return"));
          bool arrow = next < toks_.size() && isPunct(next, "->");
          bool subscript = next < toks_.size() && isPunct(next, "[");
          if (starDeref || arrow || subscript)
            reportFlowNull(i, toks_[i].text);
        }
      }

      ++i;
    }
    // A single-statement branch ends *at* its `;`, which the loop above does
    // not visit, so honour a pending return here as well.
    if (returned || linearDead)
      return {state, false};
    return {state, true};
  }

  void checkCfgDataflow() {
    flowReported_.clear();
    for (const auto &entry : funcs_) {
      const FuncSig &sig = entry.second;
      if (sig.bodyClose == kNPos || sig.bodyClose >= toks_.size() ||
          sig.bodyOpen >= sig.bodyClose)
        continue;
      pendingGotos_.clear();
      collectFlowBindings(sig);
      std::vector<std::pair<size_t, FlowState>> exits;
      FlowBlockResult body =
          analyzeFlowRange(sig.bodyOpen + 1, sig.bodyClose, FlowState{},
                           &exits, nullptr, nullptr, true);
      if (body.fallsThrough)
        exits.push_back({sig.bodyClose, std::move(body.out)});
      // A goto to a label that was never reached still leaves the function
      // with whatever ownership state it carried.
      for (const auto &pg : pendingGotos_)
        for (const auto &s : pg.second)
          exits.push_back({sig.bodyClose, s});
      pendingGotos_.clear();
      if (exits.empty())
        continue;
      // Candidate names are the union across all exits: an allocation made
      // after an early return has no entry in exits.front(), so iterating
      // only that state silently missed real leaks.
      std::set<std::string> candidates;
      for (const auto &s : exits)
        for (const auto &kv : s.second)
          candidates.insert(kv.first);
      for (const std::string &name : candidates) {
        bool allocatedSomewhere = false;
        bool liveOnEveryExit = true;
        bool liveOnSomeExit = false;
        size_t allocPos = kNPos;
        size_t firstAllocPos = kNPos;
        for (const auto &e : exits) {
          FlowFact f = flowOf(e.second, name);
          if (f.allocPos != kNPos) {
            allocatedSomewhere = true;
            if (firstAllocPos == kNPos || f.allocPos < firstAllocPos)
              firstAllocPos = f.allocPos;
          }
        }
        for (const auto &e : exits) {
          // A return that precedes the allocation in source order cannot
          // leak it; only exits reached after the allocation take part in
          // the leak decision.
          if (firstAllocPos != kNPos && e.first < firstAllocPos)
            continue;
          FlowFact f = flowOf(e.second, name);
          // An exit guarded by a proven-null allocation result has nothing
          // to release, so `if (!p) return -1;` is not a leak path.
          if (f.null == FlowNull::Null) {
            liveOnEveryExit = false;
            continue;
          }
          if (f.mayLive && f.allocPos != kNPos) {
            liveOnSomeExit = true;
            if (allocPos == kNPos)
              allocPos = f.allocPos;
            if (f.own != FlowOwn::Live)
              liveOnEveryExit = false;
          } else {
            liveOnEveryExit = false;
          }
        }
        if (!allocatedSomewhere || !liveOnSomeExit)
          continue;
        size_t reportPos = allocPos != kNPos ? allocPos : firstAllocPos;
        /* A `managed T *p = ...` declaration is lowered with RAII cleanup by
         * RaiiLowering; the token-level flow pass does not model that cleanup,
         * so it must not report a leak for it (definite or conditional). */
        size_t stmtStart = reportPos;
        while (stmtStart > sig.bodyOpen && toks_[stmtStart - 1].text != "managed") {
          if (isPunct(stmtStart - 1, ";") || isPunct(stmtStart - 1, "{"))
            break;
          --stmtStart;
        }
        bool isManaged = false;
        for (size_t k = stmtStart > 0 ? stmtStart - 1 : 0; k <= reportPos && k < toks_.size(); ++k)
          if (toks_[k].text == "managed")
            isManaged = true;
        if (isManaged)
          continue;
        if (!liveOnEveryExit) {
          reportFlowPossibleLeak(reportPos, flowDisplayName(name));
          continue;
        }
        // Do not blanket-exempt raw allocations inside loops; that hides leaks.
        // Only managed allocations (handled above) are RAII-exempt.
        if (allocPos == kNPos || allocPos >= toks_.size())
          allocPos = sig.bodyClose;
        reportFlowLeak(allocPos, flowDisplayName(name));
      }
    }
  }

  struct StlArrayInfo { size_t pos, scopeEnd; std::string name; size_t length; };
  struct StlConstInfo { size_t pos, scopeEnd; std::string name; long long value; };

  static bool parseNonNegIntToken(const Token &t, unsigned long long *out) {
    if (t.kind != TokKind::Number) return false;
    char *end = nullptr;
    unsigned long long v = strtoull(t.text.c_str(), &end, 0);
    if (end == t.text.c_str()) return false;
    while (*end == 'u' || *end == 'U' || *end == 'l' || *end == 'L') ++end;
    if (*end != '\0') return false;
    *out = v;
    return true;
  }

  template <typename T>
  static const T *findActiveStl(const std::vector<T> &items,
                                const std::string &name, size_t pos) {
    const T *best = nullptr;
    for (const auto &it : items) {
      if (it.name == name && it.pos < pos &&
          (it.scopeEnd == kNPos || pos <= it.scopeEnd) &&
          (!best || it.pos > best->pos))
        best = &it;
    }
    return best;
  }

  bool evalStlPrimary(const std::vector<size_t> &expr, size_t &k,
                      size_t refPos, const std::vector<StlArrayInfo> &arrs,
                      const std::vector<StlConstInfo> &consts,
                      long long *out) const {
    if (k >= expr.size()) return false;
    size_t t = expr[k];
    if (isPunct(t, "(")) {
      ++k;
      if (!evalStlAdd(expr, k, refPos, arrs, consts, out) ||
          k >= expr.size() || !isPunct(expr[k], ")"))
        return false;
      ++k;
      return true;
    }
    unsigned long long uval = 0;
    if (parseNonNegIntToken(toks_[t], &uval)) {
      if (uval > static_cast<unsigned long long>(LLONG_MAX)) return false;
      *out = static_cast<long long>(uval);
      ++k;
      return true;
    }
    if (toks_[t].kind != TokKind::Identifier) return false;
    if (k + 4 < expr.size() && isPunct(expr[k + 1], ".") &&
        (isIdent(expr[k + 2], "length") || isIdent(expr[k + 2], "size") ||
         isIdent(expr[k + 2], "len") || isIdent(expr[k + 2], "capacity")) &&
        isPunct(expr[k + 3], "(") && isPunct(expr[k + 4], ")")) {
      const auto *arr = findActiveStl(arrs, toks_[t].text, refPos);
      if (!arr || arr->length > static_cast<size_t>(LLONG_MAX)) return false;
      *out = static_cast<long long>(arr->length);
      k += 5;
      return true;
    }
    const auto *c = findActiveStl(consts, toks_[t].text, refPos);
    if (!c) return false;
    *out = c->value;
    ++k;
    return true;
  }

  bool evalStlUnary(const std::vector<size_t> &expr, size_t &k, size_t refPos,
                    const std::vector<StlArrayInfo> &arrs,
                    const std::vector<StlConstInfo> &consts,
                    long long *out) const {
    if (k < expr.size() && (isPunct(expr[k], "+") || isPunct(expr[k], "-"))) {
      bool neg = isPunct(expr[k], "-");
      ++k;
      long long v = 0;
      if (!evalStlUnary(expr, k, refPos, arrs, consts, &v) ||
          (neg && v == LLONG_MIN))
        return false;
      *out = neg ? -v : v;
      return true;
    }
    return evalStlPrimary(expr, k, refPos, arrs, consts, out);
  }

  bool evalStlMul(const std::vector<size_t> &expr, size_t &k, size_t refPos,
                  const std::vector<StlArrayInfo> &arrs,
                  const std::vector<StlConstInfo> &consts,
                  long long *out) const {
    long long lhs = 0;
    if (!evalStlUnary(expr, k, refPos, arrs, consts, &lhs)) return false;
    while (k < expr.size() && (isPunct(expr[k], "*") ||
           isPunct(expr[k], "/") || isPunct(expr[k], "%"))) {
      std::string op = toks_[expr[k++]].text;
      long long rhs = 0;
      if (!evalStlUnary(expr, k, refPos, arrs, consts, &rhs)) return false;
      if ((op == "/" || op == "%") && rhs == 0) return false;
      if (op == "*") {
        __int128 p = static_cast<__int128>(lhs) * static_cast<__int128>(rhs);
        if (p < LLONG_MIN || p > LLONG_MAX) return false;
        lhs = static_cast<long long>(p);
      } else {
        if (lhs == LLONG_MIN && rhs == -1) return false;
        lhs = (op == "/") ? (lhs / rhs) : (lhs % rhs);
      }
    }
    *out = lhs;
    return true;
  }

  bool evalStlAdd(const std::vector<size_t> &expr, size_t &k, size_t refPos,
                  const std::vector<StlArrayInfo> &arrs,
                  const std::vector<StlConstInfo> &consts,
                  long long *out) const {
    long long lhs = 0;
    if (!evalStlMul(expr, k, refPos, arrs, consts, &lhs)) return false;
    while (k < expr.size() && (isPunct(expr[k], "+") || isPunct(expr[k], "-"))) {
      bool sub = isPunct(expr[k++], "-");
      long long rhs = 0;
      if (!evalStlMul(expr, k, refPos, arrs, consts, &rhs)) return false;
      __int128 res = sub
          ? static_cast<__int128>(lhs) - static_cast<__int128>(rhs)
          : static_cast<__int128>(lhs) + static_cast<__int128>(rhs);
      if (res < LLONG_MIN || res > LLONG_MAX) return false;
      lhs = static_cast<long long>(res);
    }
    *out = lhs;
    return true;
  }

  bool evalStlExprRange(size_t beginTok, size_t endTok, size_t refPos,
                        const std::vector<StlArrayInfo> &arrs,
                        const std::vector<StlConstInfo> &consts,
                        long long *out) const {
    std::vector<size_t> expr;
    for (size_t i = beginTok; i < endTok; ++i)
      if (!trivia(i)) expr.push_back(i);
    size_t k = 0;
    return !expr.empty() && evalStlAdd(expr, k, refPos, arrs, consts, out) &&
           k == expr.size();
  }

  size_t prevSigIn(size_t i, size_t floor) const {
    while (i > floor) {
      --i;
      if (!trivia(i)) return i;
    }
    return floor;
  }

  void checkStlArrayBounds() {
    std::vector<StlArrayInfo> arrs;
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (!isIdent(i, "array")) continue;
      size_t lt = nextSig(i);
      if (lt >= toks_.size() || !isPunct(lt, "<")) continue;
      int depth = 1;
      std::vector<size_t> commas;
      size_t gt = kNPos;
      for (size_t k = lt + 1; k < toks_.size(); ++k) {
        if (trivia(k)) continue;
        if (isPunct(k, "<")) ++depth;
        else if (isPunct(k, ">") && --depth == 0) { gt = k; break; }
        else if (isPunct(k, ",") && depth == 1) commas.push_back(k);
      }
      if (gt == kNPos || commas.empty()) continue;
      size_t secondEnd = commas.size() > 1 ? commas[1] : gt;
      size_t lenTok = kNPos;
      for (size_t k = nextSig(commas[0]); k < secondEnd; ++k) {
        if (trivia(k)) continue;
        if (lenTok != kNPos) { lenTok = kNPos; break; }
        lenTok = k;
      }
      unsigned long long lenVal = 0;
      if (lenTok == kNPos || !parseNonNegIntToken(toks_[lenTok], &lenVal)) continue;
      size_t nameTok = nextSig(gt);
      size_t after = nextSig(nameTok);
      if (nameTok >= toks_.size() || toks_[nameTok].kind != TokKind::Identifier ||
          after >= toks_.size() ||
          (!isPunct(after, "=") && !isPunct(after, ";") &&
           !isPunct(after, ",") && !isPunct(after, "(") && !isPunct(after, "{")))
        continue;
      arrs.push_back({nameTok, enclosingScopeEnd(nameTok),
                      toks_[nameTok].text, static_cast<size_t>(lenVal)});
    }
    if (arrs.empty()) return;

    for (const auto &fnEntry : funcs_) {
      const FuncSig &sig = fnEntry.second;
      std::set<std::string> nonConst(sig.params.begin(), sig.params.end());
      for (size_t i = sig.bodyOpen + 1; i < sig.bodyClose; ++i) {
        if (trivia(i)) continue;
        if (isIdent(i, "volatile")) {
          size_t nt = nextSig(i);
          if (nt < sig.bodyClose && toks_[nt].kind == TokKind::Identifier)
            nonConst.insert(toks_[nt].text);
          continue;
        }
        if (toks_[i].kind != TokKind::Identifier) continue;
        size_t nx = nextSig(i), pv = prevSigIn(i, sig.bodyOpen);
        if ((nx < sig.bodyClose &&
             (isPunct(nx, "++") || isPunct(nx, "--") || isPunct(nx, "+=") ||
              isPunct(nx, "-=") || isPunct(nx, "*=") || isPunct(nx, "/=") ||
              isPunct(nx, "%="))) ||
            (nx < sig.bodyClose && isPunct(nx, "=") &&
             (isPunct(pv, ";") || isPunct(pv, "{") || isPunct(pv, "}") ||
              isPunct(pv, ")") || isPunct(pv, "(") || isPunct(pv, ","))) ||
            isPunct(pv, "++") || isPunct(pv, "--") || isPunct(pv, "&")) {
          nonConst.insert(toks_[i].text);
        }
      }

      std::vector<StlConstInfo> consts;
      for (size_t i = sig.bodyOpen + 1; i < sig.bodyClose; ++i) {
        if (trivia(i) || toks_[i].kind != TokKind::Identifier ||
            nonConst.count(toks_[i].text) || volatileNames_.count(toks_[i].text))
          continue;
        size_t eq = nextSig(i), pv = prevSigIn(i, sig.bodyOpen);
        if (eq >= sig.bodyClose || !isPunct(eq, "=") ||
            (toks_[pv].kind != TokKind::Identifier && !isPunct(pv, "*")))
          continue;
        size_t semi = eq + 1;
        for (int d = 0; semi < sig.bodyClose; ++semi) {
          if (isPunct(semi, "(") || isPunct(semi, "[")) ++d;
          else if (isPunct(semi, ")") || isPunct(semi, "]")) --d;
          else if (d == 0 && (isPunct(semi, ";") || isPunct(semi, ","))) break;
        }
        long long val = 0;
        if (semi < sig.bodyClose && isPunct(semi, ";") &&
            evalStlExprRange(eq + 1, semi, i, arrs, consts, &val)) {
          consts.push_back({i, enclosingScopeEnd(i), toks_[i].text, val});
        }
      }

      for (size_t i = sig.bodyOpen + 1; i < sig.bodyClose; ++i) {
        if (trivia(i) || toks_[i].kind != TokKind::Identifier) continue;
        const auto *arr = findActiveStl(arrs, toks_[i].text, i);
        size_t p1 = nextSig(i);
        if (!arr || p1 >= sig.bodyClose) continue;
        size_t argStart = kNPos, argEnd = kNPos;
        if (isPunct(p1, ".")) {
          size_t m = nextSig(p1), lp = nextSig(m);
          if (m >= sig.bodyClose ||
              (!isIdent(m, "at") && !isIdent(m, "get") && !isIdent(m, "set")) ||
              lp >= sig.bodyClose || !isPunct(lp, "("))
            continue;
          size_t rp = match(lp, "(", ")");
          if (rp == kNPos || rp >= sig.bodyClose) continue;
          argStart = lp + 1;
          argEnd = rp;
          for (size_t k = argStart, d = 0; k < rp; ++k) {
            if (isPunct(k, "(") || isPunct(k, "[")) ++d;
            else if (isPunct(k, ")") || isPunct(k, "]")) --d;
            else if (d == 0 && isPunct(k, ",")) { argEnd = k; break; }
          }
        } else if (isPunct(p1, "[")) {
          size_t rb = match(p1, "[", "]");
          if (rb == kNPos || rb >= sig.bodyClose) continue;
          argStart = p1 + 1;
          argEnd = rb;
        } else {
          continue;
        }
        long long idx = 0;
        if (evalStlExprRange(argStart, argEnd, i, arrs, consts, &idx) &&
            (idx < 0 || static_cast<unsigned long long>(idx) >= arr->length)) {
          errorAt(toks_[i], "STL array index " + std::to_string(idx) +
                                " is out of bounds for '" + arr->name +
                                "' of length " + std::to_string(arr->length));
        }
      }
    }
  }

  std::vector<Token> toks_;
  std::string source_;
  std::map<std::string, size_t> arrays_;
  std::vector<ArrayShape> localArrays_;
  std::map<std::string, FuncSig> funcs_;
  std::map<std::string, long> constants_;
  // Wave 4 (red finding).  Per-function, per-parameter constant bounds
  // gathered from call sites.  Max is the provable worst case for an OOB
  // proof; Unique is used when an exact value is required (VLA extents).
  std::map<std::string, std::map<size_t, long>> paramConstMax_;
  std::map<std::string, std::map<size_t, long>> paramConstUnique_;
  std::map<std::string, std::set<size_t>> paramConstSeen_;
  std::set<size_t> constantVlaDeclPos_;
  std::map<std::string, TypedefVla> typedefVlas_;
  std::map<std::string, TypedefVlaPointer> typedefVlaPtrs_;
  std::map<std::string, TypedefVlaPointerAlias> typedefVlaPtrTypes_;
  // A realloc/cplus_realloc whose new size cannot be folded replaces a known
  // extent with an unknown one; positions here invalidate older shapes.
  std::map<std::string, std::vector<size_t>> reallocInvalidAt_;
  std::set<std::string> reallocResultNames_; // vars assigned a realloc result
  std::set<std::string> conflict_;
  std::map<std::string, size_t> returnExtents_;
  std::set<std::string> globals_;
  std::set<std::string> volatileGlobals_;
  std::set<std::string> atomicGlobals_;
  std::set<size_t> functionOpens_;
  std::vector<std::pair<std::string, size_t>> pointerDecls_; // bug 35
  std::set<std::string> byteAllocPtrs_;  // bug 46
  std::map<std::string, std::vector<std::pair<size_t, uint64_t>>>
      unsignedConsts_;                   // bug 41 (value keyed by source pos)
  std::map<std::string, std::set<std::string>> negFacts_; // bug 42
  std::set<std::string> typePunned_;     // bug 45
  std::map<std::string, TrackedArrayPointer> arrayPtrs_; // constant array aliases
  std::set<std::string> arrayPtrInvalid_;
  std::set<std::string> constantVlaNames_;
  std::map<std::string, std::vector<LocalConstFact>> localConsts_;
  std::map<std::string, std::vector<std::pair<size_t, ConstIntType>>>
      localVarTypes_;
  std::map<std::string, long> returnConstants_;
  DiagnosticEngine &diags_;
  std::string filename_;
  bool strict_ = false;
};

} // namespace

void checkStaticBounds(const std::string &source,
                       const std::map<std::string, size_t> &arrayLengths,
                       DiagnosticEngine &diags, const std::string &filename,
                       bool strict) {
  Checker checker(source, arrayLengths, diags, filename, strict);
  checker.run();
}

} // namespace cplus
