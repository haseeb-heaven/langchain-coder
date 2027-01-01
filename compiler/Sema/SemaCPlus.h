//===- SemaCPlus.h - C+ parsing / semantic extension of Clang ---*- C++ -*-===//
//
// The C+ frontend.  Clang's C parser is reused verbatim for ordinary C; the
// C+ specific syntax is recognised by a small set of source-level rewrites
// performed *before* Clang sees the buffer:
//
//   * `resource struct Foo { ... };`  -> `struct Foo { ... };` marked with an
//     annotate attribute.  Implemented by rewriting the token stream into
//     `__attribute__((annotate("cplus_resource"))) struct Foo { ... };`.
//
//   * `class Foo { ... };`             -> `struct Foo { ... };` marked with
//     `annotate("cplus_class")`.  Method bodies are ordinary C function
//     bodies in which `self` refers to the implicit first parameter.
//
//   * `managed T *p = ...;`            -> an ordinary pointer whose pointee
//     type is registered as managed; the declaration is annotated so the
//     RAII pass can insert a scope cleanup.
//
//   * `owned T h = ...;`               -> an ordinary value whose type is
//     registered as owning.
//
// The rewriting is done on the *token* level using Clang's own lexer, so
// comments, string literals, line continuations and the preprocessor all
// behave exactly as they do in C.
//
//===----------------------------------------------------------------------===//

#ifndef CPLUS_SEMACPLUS_H
#define CPLUS_SEMACPLUS_H

#include "Diagnostics.h"
#include "LangFeatures.h"

#include <cstddef>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace clang {
class ASTContext;
class CompilerInstance;
class Preprocessor;
} // namespace clang

namespace cplus {

/// Shape of one class declared in a lowered `.hp` header, kept out of band so
/// including translation units can lower out-of-line member definitions and
/// constructor calls without changing the C struct layout.
struct ExternalClassSummary {
  std::string name;
  bool hasCtor = false;
  bool hasDrop = false;
  /// Constructor arity -> lowered constructor symbol (`T_ctor`).
  std::vector<std::pair<size_t, std::string>> ctorSymbols;
  std::vector<std::string> methods;
  /// Method name -> declared parameter count, so a range-for over a header
  /// class can tell a one-argument at(i) from the out-parameter
  /// at(i, out) form.
  std::vector<std::pair<std::string, size_t>> methodArities;
};

/// The result of preprocessing + C+ source rewriting: the modified source
/// text that is handed to Clang.
struct RewrittenSource {
  std::string text;
  /// True if the rewrite changed anything.
  bool changed = false;
  /// Names of `resource struct` types declared in this translation unit.
  std::vector<std::string> resourceTypes;
  /// Names of `class` types declared in this translation unit.
  std::vector<std::string> classTypes;
  /// Metadata for each class declared in this translation unit.
  std::vector<ExternalClassSummary> classSummaries;
  /// Function name -> C+ class returned, for functions whose declaration was
  /// seen in this unit (including lowered `.hp` headers).
  std::map<std::string, std::string> functionReturnClasses;
  /// Extents of fixed-size arrays declared in this translation unit, used by
  /// `arr.len` and by the static bounds check.
  std::map<std::string, size_t> arrayLengths;
};

/// Rewrite C+ specific syntax into equivalent C syntax annotated for the
/// later passes.  The rewrite is purely lexical/syntactic and preserves line
/// numbering so diagnostics stay accurate.
/// Insert C+ runtime bounds checks around dynamic indices into fixed-size
/// arrays. Constant indices are left to the static bounds checker.
std::string instrumentDynamicArrayBounds(
    const std::string &source,
    const std::map<std::string, size_t> &arrayLengths);

/// One signed add/sub/mul expression whose operands are not compile-time
/// constants and therefore needs a native checked-arithmetic call.  Offsets
/// are byte offsets into the lowered C buffer that checkAstSafety analysed.
struct CheckedArithmeticSite {
  enum class Op : unsigned char {
    Add, Sub, Mul, Div, Rem, Shl, Shr,
    Narrow,      ///< integer conversion that may truncate or change sign
    FloatToInt,  ///< floating -> integer conversion (range / NaN check)
    AllocExtent, ///< size multiplication for an allocation extent
    AllocAdd,    ///< size offset addition for an allocation argument
    Inc, Dec,    ///< ++ / -- (lvalue update; see `postfix`)
    Neg          ///< unary minus (checked 0 - operand)
  };
  size_t begin = 0;  ///< offset of the expression's first token
  size_t op = 0;     ///< offset of the operator token (0-length for implicit
                     ///< conversions)
  size_t end = 0;    ///< offset one past the expression's last token
  size_t opLength = 1;
  Op kind = Op::Add;
  std::string type;    ///< canonical C spelling of the result type
  unsigned bits = 0;   ///< width of the result/left operand type (1..64)
  bool isSigned = true;///< signedness of the source expression type
  // Conversion-only fields.
  unsigned srcBits = 0;       ///< source integer width (0 for arithmetic)
  bool srcIsSigned = true;    ///< source signedness
  std::string srcType;        ///< canonical source type spelling

  // Syntactic-form hints.  All default to the legacy (plain binary / value)
  // behaviour so older producers keep working.  The rewriter also derives
  // these from the source operator text, so producers may simply record a
  // plain Op::Add/Sub/... at a `+=`/`++`/unary-`-` token and it is still
  // emitted as an lvalue-preserving guard.
  bool compound = false; ///< `+=`, `-=`, ... : preserve the lvalue update
  bool postfix = false;  ///< `a++`/`a--` (false => `++a`/`--a`)
  bool nonAddressable = false; ///< target lvalue is a bit-field or vector
                               ///< element: update through a temporary copy
                               ///< instead of taking its address
  // AllocExtent-only fields.  When non-empty these are used verbatim;
  // otherwise the rewriter splits [begin,op)/[op+opLength,end).
  std::string countExpr; ///< element count expression (e.g. "n")
  std::string elemExpr;  ///< element size expression (e.g. "sizeof(int)")
};

/// A pointer + integer operation whose extent is provable at compile time.
struct CheckedPointerSite {
  size_t begin = 0;    ///< byte offset of the whole expression
  size_t end = 0;      ///< one past the whole expression
  size_t op = 0;       ///< offset of the '+' / '-' / '+=' / '-=' token
  size_t opLength = 1; ///< length of that token
  std::string base;    ///< source spelling of the pointer operand
  std::string index;   ///< source spelling of the integer operand
  std::string count;   ///< provable element count of the base object
  bool negative = false; ///< BO_Sub / -= : index is subtracted
  bool compound = false; ///< `p += off` / `p -= off` (lvalue update required)
  bool deref = false;    ///< true: require index < count (one-past is invalid),
                         ///< false: require index <= count (formation only)
  std::string expr;    ///< source spelling of the whole expression
};

void setCheckedPointerSites(std::vector<CheckedPointerSite> sites);
const std::vector<CheckedPointerSite> &checkedPointerSites();

/// A resolved array/pointer subscript whose base extent was proved by the AST
/// pass (cast aliases, struct/union fields, multidim row pointers, interior
/// pointers, typedef aliases, etc.).  The rewriter wraps the index in place
/// with __cplus_bounds_check, so the index expression is evaluated once.
struct CheckedBoundsSite {
  size_t indexBegin = 0; ///< byte offset of the index expression's first token
  size_t indexEnd = 0;   ///< one past the index expression's last token
  size_t close = 0;      ///< offset of the closing ']' token (0 => indexEnd)
  std::string count;     ///< provable element count (C expression text)
  std::string name;      ///< symbol name used in the runtime diagnostic
  long displacement = 0; ///< signed pointer displacement in elements
  std::string displacementExpr; ///< runtime displacement expression
  bool subtractIndex = false; ///< index is subtracted from displacement
};

void setCheckedBoundsSites(std::vector<CheckedBoundsSite> sites);
const std::vector<CheckedBoundsSite> &checkedBoundsSites();

/// An allocator/free call that the source instrumenter should route through
/// the C+ runtime side table.  Pointer representation is never changed.
struct CheckedAllocSite {
  size_t begin = 0;
  size_t end = 0;
  unsigned long long bytes = 0;
  std::string argText;
  bool isRealloc = false;
};
void setCheckedAllocSites(std::vector<CheckedAllocSite> sites);
const std::vector<CheckedAllocSite> &checkedAllocSites();
void setCheckedFreeSites(std::vector<CheckedAllocSite> sites);
const std::vector<CheckedAllocSite> &checkedFreeSites();

/// Hand the sites found by checkAstSafety() to the source instrumenter.  The
/// driver calls checkAstSafety() before instrumentDynamicArrayBounds() for
/// every translation unit, so the registry is replaced for each TU.
void setCheckedArithmeticSites(std::vector<CheckedArithmeticSite> sites);
const std::vector<CheckedArithmeticSite> &checkedArithmeticSites();

/// Variable names the C+ rewriter proved are backed by a managed allocation
/// (`cplus_alloc`/`cplus_new`/`cplus_realloc`/`stdlib_alloc`/`cplus_stl_alloc`
/// results, their aliases, and values read back through a global table and a
/// small getter).  The source instrumenter wraps a dereference of such a name
/// in the `CPLUS_LIVE` liveness guard, so a read of a released object traps
/// instead of returning stale data.  Replaced for every translation unit.
void setManagedPointerNames(std::set<std::string> names);
const std::set<std::string> &managedPointerNames();

/// The subset of `managedPointerNames()` whose liveness crossed a call
/// boundary: a getter/table read or the `raw_data()` escape hatch.  These
/// always get the guard, because no local release explains their state; a
/// locally allocated pointer is guarded only after a release call that names
/// it, so an allocate-use-free loop pays nothing.
void setCallDerivedPointerNames(std::set<std::string> names);
const std::set<std::string> &callDerivedPointerNames();

RewrittenSource rewriteCPlusSyntax(const std::string &source,
                                   DiagnosticEngine &diags,
                                   const std::string &filename);

/// Options controlling how the C+ driver runs Clang.
struct FrontendOptions {
  Mode mode = Mode::Safe;
  OptMode opt = OptMode::Debug;
  std::vector<std::string> includeDirs;
  std::vector<std::string> defines;
  std::vector<std::string> undefs;
  std::vector<std::string> extraArgs;
  std::string sysroot;
  std::string stdVersion = "c17";
  // Issue #34: same default policy as the driver entry point. --legacy-c is
  // the explicit opt-out unless -Werror was requested explicitly.
  bool warningsAsErrors = true;
  bool warningsAsErrorsExplicit = false;
  bool verbose = false;
};

/// Builds the Clang invocation for the given source and options.
std::vector<std::string> buildClangArgs(const FrontendOptions &opts,
                                         const std::string &file);

} // namespace cplus

#endif // CPLUS_SEMACPLUS_H
