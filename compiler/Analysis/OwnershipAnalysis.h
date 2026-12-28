#ifndef CPLUS_OWNERSHIP_ANALYSIS_H
#define CPLUS_OWNERSHIP_ANALYSIS_H

#include "llvm/ADT/StringRef.h"

#include <clang/AST/Decl.h>

#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace cplus {

/// Minimal interprocedural effect summary for known library/user functions.
struct FunctionEffect {
  bool allocates = false;      ///< returns an owned allocation
  bool frees = false;          ///< frees a pointer argument
  bool borrows = false;        ///< observes a pointer argument without taking ownership
  bool writes = false;         ///< writes through a pointer/size argument
  bool returnsOwned = false;   ///< return value transfers ownership
  bool nullableArg = false;    ///< pointer argument may be NULL
  bool checkedSize = false;    ///< has an explicit destination-capacity argument
  bool mayFail = false;        ///< failure is reported in return value/errno
  int freedArg = -1;           ///< argument index freed, when known
  int destArg = -1;            ///< destination buffer argument, when known
  int sizeArg = -1;            ///< destination capacity argument, when known

  // --- Precise v2 argument-index metadata ---------------------------------
  // Additive: these carry the exact indices encoded in the v2 contract's
  // structured fields. The scalar fields above are deliberately left
  // untouched so existing diagnostics are unchanged; new consumers should
  // prefer these precise lists.
  /// Exact indices from the `nullableArgs` array (arguments accepting NULL).
  std::vector<int> nullableArgIndices;
  /// Argument indices denoted by `ownershipTransfer` when it refers to an
  /// argument (e.g. "arg", or the old pointer invalidated on success).
  /// A return-value transfer ("return") yields no index.
  std::vector<int> ownershipTransferArgs;
  /// Argument indices freed/consumed, derived from `freeEffects`.
  std::vector<int> freeArgs;
  /// Argument indices written through, derived from `writeEffects`.
  std::vector<int> writeArgs;

  std::string category = "CPLUS-SAFE-FFI"; ///< diagnostic category
};

/// Known libc effects. Unknown functions are NOT assumed safe.
FunctionEffect libcEffect(llvm::StringRef name);

/// True when `name` has a declared safety effect summary: either a v2 JSON
/// contract (CPLUS_CONTRACT_PATH / compiled-in default) or one of the built-in
/// libc fallbacks in libcEffect(). This answers only "a summary was supplied";
/// it is NOT evidence that a defining body was safety-analysed.
bool hasDeclaredEffect(llvm::StringRef name);

/// True when `name` has an effect summary that STRICT may treat as authoritative
/// evidence: a built-in libc fallback, a compiler/runtime helper, or a contract
/// from the compiled-in default set. A summary supplied only through the
/// CPLUS_CONTRACT_PATH environment override is a caller-made claim, not proof
/// that the defining body was analysed, so this returns false for it. The
/// bodiless-pointer-extern gate uses this stricter predicate; using
/// hasDeclaredEffect() there would let a lying env contract silence the gate.
bool hasVerifiedEffectDeclaration(llvm::StringRef name);

/// Names of local pointer variables written by an `sscanf(<"0">, "%p", &v)`
/// style conversion. The literal "0" parsed by %p is a NULL pointer, so STRICT
/// null analysis must seed these variables as provably null (unless they are
/// later reassigned or guarded). Exposed so the AST checker can consume the
/// model without this analysis emitting speculative diagnostics of its own.
std::set<std::string> nullPointerOutParams(clang::FunctionDecl *fd);

/// Names of functions actually DEFINED (given a body) in `source`, parsed with
/// the same parse-relevant args as probeSafetyAst. The driver uses this to
/// tell a genuine unverified extern from a multi-TU API whose implementation
/// lives in another input file or a sibling helper in the same directory.
std::set<std::string> definedFunctionNames(const std::string &source,
                                           const std::vector<std::string> &args,
                                           const std::string &fileName);

/// Parameter slots released by externally visible functions DEFINED in
/// `source` (`free(p)` / `cplus_release(p)` on a parameter, straight-line in
/// the body). The driver summarizes a sibling input of the same compiler
/// invocation with this so a free effect crosses the translation-unit boundary
/// at call sites in the TU being checked. Only external-linkage functions are
/// summarized: a `static` helper in another file is a different object.
std::map<std::string, std::set<int>>
freedParameterSlots(const std::string &source,
                    const std::vector<std::string> &args,
                    const std::string &fileName);

/// Out-of-band ownership summary for one externally visible function.
/// Derived from its defining body (straight-line, conservative) and consumed
/// at call sites in dependent translation units. Semantic fields only, so the
/// summary can be serialized beside the compiled object without leaking
/// compiler internals.
struct OwnershipSummary {
  /// Parameter slots whose pointer value the function releases.
  std::set<int> freesArgs;
  /// By-value struct parameter slots and the dotted pointer-field path the
  /// function releases (`void release_box(struct Box b) { free(b.p); }`).
  std::map<int, std::set<std::string>> freesFields;
  /// Pointer parameter slots the function only borrows (no ownership effect).
  std::set<int> borrowsArgs;
  /// Parameter slots whose ownership leaves the caller (returned or stored).
  std::set<int> takesOwnershipArgs;
  /// True when the return value is a fresh allocation (owned by the caller).
  bool returnsOwned = false;
};

/// Ownership summaries for every externally visible function DEFINED in
/// `source`. Mirrors `freedParameterSlots` but carries allocation, transfer
/// and borrow effects so a separately compiled consumer can check use-after-
/// free, double-free, ownership leaks and invalid transfers across the TU
/// boundary. Only external-linkage functions are summarized.
std::map<std::string, OwnershipSummary>
extractOwnershipSummaries(const std::string &source,
                          const std::vector<std::string> &args,
                          const std::string &fileName);

/// Sidecar path emitted beside an object file: `<object>.cplus-summary`.
std::string ownershipSummarySidecarPath(const std::string &objectPath);

/// Write summaries in the versioned line format. Returns false and fills
/// `err` on failure.
bool writeOwnershipSummarySidecar(
    const std::string &path, const std::string &sourceName,
    const std::map<std::string, OwnershipSummary> &summaries, std::string *err);

/// Read a sidecar file produced by writeOwnershipSummarySidecar. Merges into
/// `out`. A missing file leaves `out` untouched and sets `err`; a malformed
/// or unsupported-version file returns false with a message in `err`.
bool readOwnershipSummarySidecar(
    const std::string &path,
    std::map<std::string, OwnershipSummary> &out, std::string *err);

/// True when `name` is one of the symbols emitted by C+ instrumentation or
/// exported by the C+ runtime ABI. This is an explicit list, not a `cplus_`
/// prefix test: project helpers such as `cplus_core_helper` are legitimate user
/// code and must not be blocked. Shared by the driver's -D/-U gate so both
/// enforcement points reserve exactly the same namespace.
bool isReservedHelperName(llvm::StringRef name);

/// Names of reserved compiler/runtime helper symbols that the ORIGINAL,
/// pre-lowering source itself declares or defines in its main file. Calls to
/// runtime helpers generated by the rewriter are NOT reported: they exist only
/// in the lowered text, not in `source`. STRICT Safe mode makes each returned
/// name a hard [CPLUS-FFI] error because a user definition would interpose the
/// generated instrumentation at link time.
std::set<std::string>
findUserDeclaredHelperSymbols(const std::string &source,
                              const std::vector<std::string> &args,
                              const std::string &fileName);

/// A contract that could not be fully interpreted. STRICT safe mode must
/// reject calls to functions with such contracts instead of assuming safety.
struct ContractIssue {
  std::string function; ///< empty for file-level issues
  std::string message;
};

/// Issues found while loading/validating the machine-readable contracts.
const std::vector<ContractIssue> &contractIssues();

/// True when the contract file was found and parsed successfully.
bool contractsLoaded();

/// Report callback used by the CFG analyses.
using CfgReportFn =
    std::function<void(clang::SourceLocation, const std::string &)>;

/// Path-sensitive definite-initialization check over Clang's CFG.
void checkDefiniteInitialization(clang::ASTContext &ctx,
                                 clang::FunctionDecl *fd, const CfgReportFn &report);

/// Result of a lightweight parse probe used by the driver to (a) fail closed
/// when the in-memory safety AST cannot be built and (b) disclose that STRICT
/// analysis stops at translation-unit boundaries.
struct SafetyAstProbe {
  /// False when the source (with the backend's parse-relevant flags) failed to
  /// parse. The C+ safety analysis would then be silently skipped.
  bool parsed = true;
  /// Names of user (non-system-header) functions that are referenced by the
  /// translation unit but have no definition in it. Their bodies live in
  /// another TU or a library and are therefore not safety-checked here.
  std::vector<std::string> unresolvedFunctions;
  /// Subset of `unresolvedFunctions` that (a) is referenced or called by the
  /// TU, (b) is declared in user code (not a system header), (c) has pointer
  /// effects in its signature, and (d) has NO declared contract. Their bodies
  /// and effects are invisible to this TU, so STRICT `check` must reject them
  /// instead of reporting a clean result. Pure libc calls are excluded here
  /// because libcEffect()/the JSON contract already describes them.
  std::vector<std::string> unverifiedPointerExterns;
  /// Subset of `unverifiedPointerExterns` whose declaration lives in a header
  /// (not the main source file). A source-local `extern` with no body is the
  /// suspicious red case; a header-declared API is the normal multi-TU shape.
  std::vector<std::string> headerDeclaredExterns;
};

/// Build an in-memory Clang AST for `source` with the same parse-relevant
/// arguments the backend compile uses. This never emits user-facing
/// diagnostics; it only reports parse viability and bodiless user functions.
SafetyAstProbe probeSafetyAst(const std::string &source,
                              const std::vector<std::string> &args,
                              const std::string &fileName);

} // namespace cplus

#endif
