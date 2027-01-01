//===- ProvenanceAnalysis.cpp - pointer provenance + aliasing pass --------===//
//
// Flow-sensitive provenance tracking for C+ (#377). Each pointer value carries
// an origin object: a heap allocation site, a parameter, a stack object, a
// global, or UNKNOWN (external function result / integer without provenance).
// Aliases share the origin object, so a release of any alias invalidates every
// pointer to that origin.
//
// The pass only reads the Clang AST. It changes no C pointer representation or
// ABI; all diagnostics are compile-time.
//
//===----------------------------------------------------------------------===//

#include "Analysis/ProvenanceAnalysis.h"

#include <clang/AST/Expr.h>
#include <clang/AST/RecursiveASTVisitor.h>
#include <clang/AST/Stmt.h>
#include <clang/Basic/SourceManager.h>

#include <map>
#include <set>
#include <utility>
#include <vector>

using namespace clang;

namespace cplus {
namespace {

struct Root {
  enum Kind { Heap, Param, Stack, Global } kind = Heap;
  std::string origin;
  bool freed = false;
  bool maybeFreed = false;
  bool retired = false;
  bool maybeRetired = false;
  // For a realloc result, the root of the block it superseded.
  int reallocFrom = 0;
  SourceLocation freedAt;
  std::string freedBy;
};

// A pointer value stored in a struct/union field, keyed by the record's local
// declaration and the member path (for example `o.i.p`).
using FieldKey = std::pair<const VarDecl *, std::string>;

struct Snapshot {
  std::map<int, Root> roots;
  std::map<const VarDecl *, int> varRoot;
  std::map<const VarDecl *, int> intRoot;
  std::map<FieldKey, int> fieldRoot;
  std::map<const VarDecl *, const VarDecl *> pointeeVars;
  bool terminated = false;
};

class Walker {
public:
  Walker(ASTContext &ctx, const std::string &filename, DiagnosticEngine &diags,
         bool strict, const std::map<std::string, std::set<int>> *userFrees)
      : ctx_(ctx), sm_(ctx.getSourceManager()), filename_(filename),
        diags_(diags), strict_(strict), userFrees_(userFrees) {}

  void run(FunctionDecl *fd) {
    roots_.clear();
    varRoot_.clear();
    intRoot_.clear();
    fieldRoot_.clear();
    addrRoots_.clear();
    unknownNoted_.clear();
    staleNoted_.clear();
    nullVars_.clear();
    validRetired_.clear();
    fnPtrs_.clear();
    unknownVars_.clear();
    pointeeVars_.clear();
    terminated_ = false;
    nextRoot_ = 1;
    if (!fd || !fd->getBody())
      return;
    for (const ParmVarDecl *p : fd->parameters()) {
      if (!p->getType()->isPointerType())
        continue;
      Root r;
      r.kind = Root::Param;
      r.origin = "parameter '" + p->getNameAsString() + "'";
      varRoot_[p] = newRoot(r);
    }
    walkStmt(fd->getBody());
  }

private:
  ASTContext &ctx_;
  SourceManager &sm_;
  const std::string &filename_;
  DiagnosticEngine &diags_;
  bool strict_ = false;
  std::map<int, Root> roots_;
  std::map<const VarDecl *, int> varRoot_;
  std::map<const VarDecl *, int> intRoot_;
  std::map<FieldKey, int> fieldRoot_;
  std::map<const VarDecl *, int> addrRoots_;
  std::set<std::string> unknownNoted_;
  std::set<std::pair<int, unsigned>> staleNoted_;
  std::set<const VarDecl *> nullVars_;
  // Superseded roots that the current branch proves are still the live block
  // (the `if (!grown) free(buf);` failure path of a checked realloc).
  std::set<int> validRetired_;
  // Local function-pointer variables resolved to a known callee name.
  std::map<const VarDecl *, std::string> fnPtrs_;
  // Local pointer variables whose value comes from an untracked external
  // source (extern global, bodiless callee, integer cast). STRICT helper
  // release checks fail closed only on these, not on every untracked value.
  std::set<const VarDecl *> unknownVars_;
  // Pointer-to-pointer locals initialized/assigned `&target` keep the target
  // binding so `*pp` resolves the target's current provenance.
  std::map<const VarDecl *, const VarDecl *> pointeeVars_;
  const std::map<std::string, std::set<int>> *userFrees_ = nullptr;
  int nextRoot_ = 1;
  bool terminated_ = false;

  /// Pointer variables explicitly set to NULL (a nulled handle). Releasing a
  /// null handle is a no-op, not an unverifiable release of unknown storage.
  bool isNullPointerExpr(const Expr *e) const {
    if (!e)
      return false;
    const Expr *x = e->IgnoreParenCasts();
    if (const auto *ce = dyn_cast<CastExpr>(x))
      if (ce->getCastKind() == CK_NullToPointer)
        return true;
    Expr::EvalResult er;
    if (x->EvaluateAsInt(er, ctx_) && er.Val.isInt() && er.Val.getInt() == 0)
      return true;
    if (const auto *il = dyn_cast<IntegerLiteral>(x))
      return il->getValue().isZero();
    return false;
  }

  /// True when the pointer value has no established origin in this TU: an
  /// extern/global pointer, a bodiless callee result, an integer cast, or a
  /// local variable already marked unknown.
  bool exprIsUntrackedExternal(const Expr *e) const {
    if (!e)
      return false;
    const Expr *x = e->IgnoreParenCasts();
    if (const auto *ref = dyn_cast<DeclRefExpr>(x)) {
      const auto *vd = dyn_cast<VarDecl>(ref->getDecl());
      if (!vd)
        return false;
      if (unknownVars_.count(vd))
        return true;
      return vd->getType()->isPointerType() && !vd->hasLocalStorage();
    }
    if (const auto *co = dyn_cast<ConditionalOperator>(x))
      return exprIsUntrackedExternal(co->getTrueExpr()) ||
             exprIsUntrackedExternal(co->getFalseExpr());
    if (const auto *ce = dyn_cast<CastExpr>(x)) {
      const Expr *sub = ce->getSubExpr()->IgnoreParenCasts();
      if (ce->getType()->isPointerType() && sub->getType()->isIntegerType())
        return true;
      return exprIsUntrackedExternal(sub);
    }
    if (const auto *call = dyn_cast<CallExpr>(x))
      if (const FunctionDecl *fd = call->getDirectCallee())
        if (!fd->getBody() && !isAllocatorName(fd->getNameAsString()))
          return true;
    return false;
  }

  int rootOfExpr(const Expr *e) const {
    if (!e)
      return 0;
    e = e->IgnoreParenCasts();
    const auto *ref = dyn_cast<DeclRefExpr>(e);
    const auto *vd = ref ? dyn_cast<VarDecl>(ref->getDecl()) : nullptr;
    if (!vd || !vd->getType()->isPointerType())
      return 0;
    auto it = varRoot_.find(vd);
    return it == varRoot_.end() ? 0 : it->second;
  }

  /// Branch-local nullness knowledge about one pointer root:
  /// ifTrue/ifFalse are 1 (proved null), 0 (proved non-null) or -1 (unknown).
  struct NullProof {
    int root = 0;
    int ifTrue = -1;
    int ifFalse = -1;
  };

  static int flipNullProof(int v) {
    return v < 0 ? -1 : (v == 1 ? 0 : 1);
  }

  NullProof nullProof(const Expr *cond) const {
    NullProof out;
    if (!cond)
      return out;
    const Expr *c = cond->IgnoreParenCasts();
    if (const auto *uo = dyn_cast<UnaryOperator>(c)) {
      if (uo->getOpcode() == UO_LNot) {
        NullProof inner = nullProof(uo->getSubExpr());
        inner.ifTrue = flipNullProof(inner.ifTrue);
        inner.ifFalse = flipNullProof(inner.ifFalse);
        return inner;
      }
    }
    if (const auto *bo = dyn_cast<BinaryOperator>(c)) {
      if (bo->getOpcode() == BO_EQ || bo->getOpcode() == BO_NE) {
        const Expr *v = nullptr;
        if (isNullPointerExpr(bo->getRHS()))
          v = bo->getLHS();
        else if (isNullPointerExpr(bo->getLHS()))
          v = bo->getRHS();
        if (v) {
          int r = rootOfExpr(v);
          if (r) {
            out.root = r;
            out.ifTrue = bo->getOpcode() == BO_EQ ? 1 : 0;
            out.ifFalse = flipNullProof(out.ifTrue);
            return out;
          }
        }
      }
      if (bo->getOpcode() == BO_LAnd || bo->getOpcode() == BO_LOr) {
        NullProof l = nullProof(bo->getLHS());
        NullProof r = nullProof(bo->getRHS());
        if (l.root && r.root && l.root != r.root)
          return out;
        out.root = l.root ? l.root : r.root;
        const bool isAnd = bo->getOpcode() == BO_LAnd;
        auto firstKnown = [](int a, int b) { return a >= 0 ? a : b; };
        auto bothEqual = [](int a, int b) {
          return (a >= 0 && b >= 0 && a == b) ? a : -1;
        };
        if (isAnd) {
          out.ifTrue = firstKnown(l.ifTrue, r.ifTrue);
          out.ifFalse = bothEqual(l.ifFalse, r.ifFalse);
        } else {
          out.ifTrue = bothEqual(l.ifTrue, r.ifTrue);
          out.ifFalse = firstKnown(l.ifFalse, r.ifFalse);
        }
        if (!out.root)
          return out;
        return out;
      }
    }
    int r = rootOfExpr(c);
    if (r) {
      out.root = r;
      out.ifTrue = 0;
      out.ifFalse = 1;
    }
    return out;
  }

  int newRoot(const Root &r) {
    int id = nextRoot_++;
    roots_[id] = r;
    return id;
  }

  static bool isAllocatorName(const std::string &n) {
    return n == "malloc" || n == "calloc" || n == "realloc" ||
           n == "strdup" || n == "strndup" || n == "aligned_alloc" ||
           n == "malloc_s" || n == "calloc_s" || n == "realloc_s" ||
           n == "cplus_alloc" || n == "cplus_zalloc" ||
           n == "cplus_new" || n == "cplus_new_array" ||
           n == "cplus_alloc_array" || n == "cplus_realloc";
  }

  static bool isReleaseName(const std::string &n) {
    return n == "free" || n == "cplus_release";
  }

  void emit(SourceLocation loc, DiagLevel level, const std::string &msg) {
    Diag d;
    d.level = level;
    d.message = "[CPLUS-PROVENANCE] " + msg;
    d.file = filename_;
    PresumedLoc ploc = sm_.getPresumedLoc(loc);
    if (ploc.isValid()) {
      d.line = ploc.getLine();
      d.column = ploc.getColumn();
      std::string df = ploc.getFilename();
      if (df == filename_ + ".c")
        df = filename_;
      if (!df.empty())
        d.file = df;
    }
    diags_.report(std::move(d));
  }

  /// UNKNOWN notes are advisory: only report them for code the user owns.
  /// Standard-library and runtime headers legitimately convert integers to
  /// pointers (null sentinels, tagged handles) and the user cannot act on
  /// those notes, so do not flood builds that include them.
  static bool isLibraryOrSystemPath(const std::string &file) {
    for (const char *dir : {"stdlib", "runtime", "third_party"}) {
      const std::string segment(dir);
      size_t at = file.find(segment);
      while (at != std::string::npos) {
        bool left = at == 0 || file[at - 1] == '/' || file[at - 1] == '\\';
        size_t end = at + segment.size();
        bool right = end == file.size() || file[end] == '/' ||
                     file[end] == '\\';
        if (left && right)
          return true;
        at = file.find(segment, at + 1);
      }
    }
    return false;
  }

  bool isLibraryOrSystemLocation(SourceLocation loc) const {
    if (loc.isInvalid())
      return true;
    SourceManager &sm = ctx_.getSourceManager();
    for (SourceLocation l : {loc, sm.getSpellingLoc(loc)}) {
      if (l.isInvalid() || sm.isInMainFile(l))
        continue;
      if (sm.isInSystemHeader(l))
        return true;
      PresumedLoc p = sm.getPresumedLoc(l);
      if (p.isValid() && isLibraryOrSystemPath(p.getFilename()))
        return true;
    }
    return false;
  }

  void noteUnknown(const std::string &key, const std::string &what,
                   SourceLocation loc, bool strictError = false) {
    if (isLibraryOrSystemLocation(loc))
      return;
    if (!unknownNoted_.insert(key).second)
      return;
    // A cplus_release of a pointer with no tracked provenance cannot be
    // verified to own C+ allocator storage: STRICT fails closed instead of
    // accepting an unchecked release. Plain C free() keeps the advisory note
    // because C-interop buffers come from external (non-C+) allocators.
    const bool strictRelease = strict_ && strictError;
    emit(loc, strictRelease ? DiagLevel::Error : DiagLevel::Note,
         "provenance UNKNOWN: " + what +
             "; alias and lifetime checks are not established for it");
  }

  void checkStale(int rootId, SourceLocation loc) {
    if (rootId == 0)
      return;
    auto it = roots_.find(rootId);
    if (it == roots_.end())
      return;
    const bool staleFreed = it->second.freed || it->second.maybeFreed;
    const bool staleRetired =
        (it->second.retired || it->second.maybeRetired) &&
        !validRetired_.count(rootId);
    if (!staleFreed && !staleRetired)
      return;
    if (!staleNoted_.insert({rootId, loc.getRawEncoding()}).second)
      return;
    if (staleFreed) {
      if (it->second.freed)
        emit(loc, DiagLevel::Error,
             "stale pointer: use of pointer whose provenance '" +
                 it->second.origin + "' was released by '" +
                 it->second.freedBy +
                 "'; the alias is invalidated by that release");
      else
        emit(loc, DiagLevel::Warning,
             "stale pointer: possible use-after-free: pointer whose "
             "provenance '" +
                 it->second.origin + "' may have been released by '" +
                 it->second.freedBy +
                 "'; the alias may be invalidated on some path");
    } else if (it->second.retired) {
      emit(loc, DiagLevel::Error,
           "stale pointer: use of pointer whose provenance '" +
               it->second.origin +
               "' was superseded by realloc; only the realloc result may be "
               "used or released");
    } else {
      emit(loc, DiagLevel::Warning,
           "stale pointer: possible use-after-realloc: pointer whose "
           "provenance '" +
               it->second.origin +
               "' may have been superseded by realloc on some path");
    }
  }

  int addrRootFor(const VarDecl *vd) {
    std::string name = vd->getNameAsString();
    auto it = addrRoots_.find(vd);
    if (it != addrRoots_.end())
      return it->second;
    Root r;
    bool global = vd->isFileVarDecl() || vd->isStaticLocal() ||
                  !vd->hasLocalStorage();
    r.kind = global ? Root::Global : Root::Stack;
    r.origin = std::string(global ? "global '" : "local '") + name + "'";
    int id = newRoot(r);
    addrRoots_[vd] = id;
    return id;
  }

  /// Resolve a direct record-field lvalue (`s.p`, `o.i.p`) to a stable key.
  /// Reads through a pointer (`sp->p`) or an array element (`a[i].p`) are
  /// deliberately not keyed because the storage they alias is not fixed.
  static bool fieldKeyOf(const Expr *e, FieldKey &key) {
    if (!e)
      return false;
    std::vector<std::string> names;
    const Expr *cur = e->IgnoreParenCasts();
    while (const auto *me = dyn_cast<MemberExpr>(cur)) {
      if (me->isArrow())
        return false;
      names.push_back(me->getMemberNameInfo().getAsString());
      cur = me->getBase()->IgnoreParenImpCasts();
    }
    const auto *ref = dyn_cast<DeclRefExpr>(cur->IgnoreParenImpCasts());
    const auto *vd = ref ? dyn_cast<VarDecl>(ref->getDecl()) : nullptr;
    if (!vd || names.empty())
      return false;
    std::string path;
    for (auto it = names.rbegin(); it != names.rend(); ++it) {
      if (!path.empty())
        path += '.';
      path += *it;
    }
    key = {vd, std::move(path)};
    return true;
  }

  static const VarDecl *varDeclOf(const Expr *e) {
    if (!e)
      return nullptr;
    const auto *ref = dyn_cast<DeclRefExpr>(e->IgnoreParenImpCasts());
    return ref ? dyn_cast<VarDecl>(ref->getDecl()) : nullptr;
  }

  /// A record-typed lvalue addressed as a base variable plus a member path
  /// (`a` -> prefix "", `o.in` -> prefix "in").
  struct RecordSource {
    const VarDecl *base = nullptr;
    std::string prefix;
  };

  static bool recordSourceOf(const Expr *e, RecordSource &out) {
    if (!e)
      return false;
    FieldKey key;
    if (fieldKeyOf(e, key)) {
      out.base = key.first;
      out.prefix = key.second;
      return true;
    }
    if (const VarDecl *vd = varDeclOf(e)) {
      out.base = vd;
      out.prefix.clear();
      return true;
    }
    return false;
  }

  /// Model a struct/union value copy (`struct S b = a;`, `b = a;`) as field
  /// aliases: every tracked pointer field of the source becomes the matching
  /// field of the destination sharing the same provenance root, so a release
  /// through either copy invalidates both (#883).
  void copyRecordAliases(const VarDecl *dstBase, const std::string &dstPrefix,
                         const Expr *srcExpr) {
    RecordSource src;
    if (!dstBase || !recordSourceOf(srcExpr, src))
      return;
    if (dstBase == src.base && dstPrefix == src.prefix)
      return;
    auto matchesPrefix = [](const std::string &path, const std::string &pre) {
      return pre.empty() || path == pre ||
             path.compare(0, pre.size() + 1, pre + ".") == 0;
    };
    // The copy overwrites the destination record wholesale.
    for (auto it = fieldRoot_.begin(); it != fieldRoot_.end();) {
      if (it->first.first == dstBase &&
          matchesPrefix(it->first.second, dstPrefix))
        it = fieldRoot_.erase(it);
      else
        ++it;
    }
    std::vector<std::pair<FieldKey, int>> copied;
    for (const auto &kv : fieldRoot_) {
      if (kv.first.first != src.base)
        continue;
      const std::string &path = kv.first.second;
      std::string suffix;
      if (src.prefix.empty())
        suffix = path;
      else if (path == src.prefix)
        suffix.clear();
      else if (path.compare(0, src.prefix.size() + 1, src.prefix + ".") == 0)
        suffix = path.substr(src.prefix.size() + 1);
      else
        continue;
      std::string newPath = dstPrefix;
      if (!suffix.empty()) {
        if (!newPath.empty())
          newPath += ".";
        newPath += suffix;
      }
      if (!newPath.empty())
        copied.push_back({{dstBase, newPath}, kv.second});
    }
    for (const auto &kv : copied)
      fieldRoot_[kv.first] = kv.second;
  }

  static std::string varNameOf(const Expr *e) {
    const VarDecl *vd = varDeclOf(e);
    return vd ? vd->getNameAsString() : std::string();
  }

  bool hasOtherHolder(int rootId, const VarDecl *exclude) const {
    for (const auto &kv : varRoot_)
      if (kv.first != exclude && kv.second == rootId)
        return true;
    for (const auto &kv : intRoot_)
      if (kv.first != exclude && kv.second == rootId)
        return true;
    return false;
  }

  const VarDecl *derefTargetVar(const Expr *lhs) const {
    if (!lhs)
      return nullptr;
    const auto *uo = dyn_cast<UnaryOperator>(lhs->IgnoreParenCasts());
    if (!uo || uo->getOpcode() != UO_Deref)
      return nullptr;
    const VarDecl *holder = varDeclOf(uo->getSubExpr());
    if (!holder)
      return nullptr;
    auto it = pointeeVars_.find(holder);
    return it == pointeeVars_.end() ? nullptr : it->second;
  }

  const VarDecl *addressOfPointerTarget(const Expr *e) const {
    if (!e)
      return nullptr;
    const auto *uo = dyn_cast<UnaryOperator>(e->IgnoreParenCasts());
    if (!uo || uo->getOpcode() != UO_AddrOf)
      return nullptr;
    const VarDecl *target = varDeclOf(uo->getSubExpr());
    if (!target || !target->getType()->isPointerType())
      return nullptr;
    return target;
  }

  std::string calleeNameOf(const Expr *e) const {
    if (!e)
      return {};
    e = e->IgnoreParenCasts();
    if (const auto *uo = dyn_cast<UnaryOperator>(e)) {
      if (uo->getOpcode() == UO_AddrOf)
        return calleeNameOf(uo->getSubExpr());
      return {};
    }
    if (const auto *ref = dyn_cast<DeclRefExpr>(e)) {
      if (const auto *fd = dyn_cast<FunctionDecl>(ref->getDecl()))
        return fd->getNameAsString();
      if (const auto *vd = dyn_cast<VarDecl>(ref->getDecl())) {
        auto it = fnPtrs_.find(vd);
        if (it != fnPtrs_.end())
          return it->second;
      }
    }
    return {};
  }

  Snapshot snapshot() const {
    return Snapshot{roots_, varRoot_, intRoot_, fieldRoot_, pointeeVars_,
                    terminated_};
  }

  void restore(const Snapshot &s) {
    roots_ = s.roots;
    varRoot_ = s.varRoot;
    intRoot_ = s.intRoot;
    fieldRoot_ = s.fieldRoot;
    pointeeVars_ = s.pointeeVars;
    terminated_ = s.terminated;
  }

  void applySnapshot(const Snapshot &s) { restore(s); }

  void merge(const Snapshot &a, const Snapshot &b) {
    if (a.terminated != b.terminated) {
      applySnapshot(a.terminated ? b : a);
      return;
    }
    if (a.terminated) {
      applySnapshot(a);
      return;
    }
    Snapshot m = a;
    for (auto &kv : m.roots) {
      auto bit = b.roots.find(kv.first);
      if (bit == b.roots.end())
        continue;
      const bool af = kv.second.freed, am = kv.second.maybeFreed;
      const bool bf = bit->second.freed, bm = bit->second.maybeFreed;
      if (af && bf) {
        kv.second.freed = true;
        kv.second.maybeFreed = false;
      } else if (af || bf || am || bm) {
        kv.second.freed = false;
        kv.second.maybeFreed = true;
      }
      const bool ar = kv.second.retired, arm = kv.second.maybeRetired;
      const bool br = bit->second.retired, brm = bit->second.maybeRetired;
      if (ar && br) {
        kv.second.retired = true;
        kv.second.maybeRetired = false;
      } else if (ar || br || arm || brm) {
        kv.second.retired = false;
        kv.second.maybeRetired = true;
      }
      if ((kv.second.freed || kv.second.maybeFreed) &&
          kv.second.freedBy.empty() && !bit->second.freedBy.empty())
        kv.second.freedBy = bit->second.freedBy;
    }
    // Keep roots first created inside the second snapshot.  addrRoots_ maps
    // an address-of variable to its root id for the whole function, so a root
    // created inside a loop body must stay resolvable after the loop merges
    // back to the pre-loop variable state; dropping it made a later
    // assignment reference a missing id and read it as an owned heap root.
    for (const auto &kv : b.roots)
      if (m.roots.find(kv.first) == m.roots.end())
        m.roots[kv.first] = kv.second;
    for (auto it = m.varRoot.begin(); it != m.varRoot.end();) {
      auto bit = b.varRoot.find(it->first);
      if (bit == b.varRoot.end() || bit->second != it->second)
        it = m.varRoot.erase(it);
      else
        ++it;
    }
    for (auto it = m.intRoot.begin(); it != m.intRoot.end();) {
      auto bit = b.intRoot.find(it->first);
      if (bit == b.intRoot.end() || bit->second != it->second)
        it = m.intRoot.erase(it);
      else
        ++it;
    }
    for (auto it = m.fieldRoot.begin(); it != m.fieldRoot.end();) {
      auto bit = b.fieldRoot.find(it->first);
      if (bit == b.fieldRoot.end() || bit->second != it->second)
        it = m.fieldRoot.erase(it);
      else
        ++it;
    }
    for (auto it = m.pointeeVars.begin(); it != m.pointeeVars.end();) {
      auto bit = b.pointeeVars.find(it->first);
      if (bit == b.pointeeVars.end() || bit->second != it->second)
        it = m.pointeeVars.erase(it);
      else
        ++it;
    }
    roots_ = std::move(m.roots);
    varRoot_ = std::move(m.varRoot);
    intRoot_ = std::move(m.intRoot);
    fieldRoot_ = std::move(m.fieldRoot);
    pointeeVars_ = std::move(m.pointeeVars);
    terminated_ = false;
  }

  int evalCall(const CallExpr *call, bool check) {
    const FunctionDecl *fd = call->getDirectCallee();
    std::string name = fd ? fd->getNameAsString() : std::string();
    if (name.empty())
      name = calleeNameOf(call->getCallee());
    // cplus_check_live deliberately queries a retired handle: passing a
    // released pointer to it is the supported runtime liveness probe.
    const bool checkArgs = check && name != "cplus_check_live";
    for (const Expr *arg : call->arguments())
      evalExpr(arg, checkArgs);
    // STRICT fail-closed: passing a pointer of unknown provenance to a
    // same-TU helper that releases its argument makes the ownership
    // unverifiable. The helper's own body is permitted (a destructor-style
    // release of a parameter is a valid contract); the call site must prove it.
    if (strict_ && userFrees_ && !name.empty()) {
      auto eit = userFrees_->find(name);
      if (eit != userFrees_->end()) {
        for (int slot : eit->second) {
          if (slot < 0 || (unsigned)slot >= call->getNumArgs())
            continue;
          const Expr *arg = call->getArg((unsigned)slot);
          int r = evalExpr(arg, false);
          const VarDecl *avd = varDeclOf(arg);
          std::string an = varNameOf(arg);
          if (an.empty())
            an = "<expression>";
          const bool argNull = avd && nullVars_.count(avd);
          const bool argUnknown = avd && unknownVars_.count(avd);
          if (r == 0 && !argNull && !isNullPointerExpr(arg) &&
              (argUnknown || exprIsUntrackedExternal(arg)))
            noteUnknown("helperrelease:" + name + ":" + an,
                        "release of pointer '" + an + "' through '" + name +
                            "' whose ownership cannot be proven in this "
                            "translation unit",
                        call->getBeginLoc(), true);
        }
      }
    }
    if (isReleaseName(name) && call->getNumArgs() >= 1) {
      int r = evalExpr(call->getArg(0), false);
      const VarDecl *avd = varDeclOf(call->getArg(0));
      std::string an = varNameOf(call->getArg(0));
      if (an.empty())
        an = "<expression>";
      if (r == 0) {
        if ((avd && nullVars_.count(avd)) ||
            isNullPointerExpr(call->getArg(0)))
          return 0;
        noteUnknown("release:" + an, "release of pointer '" + an +
                                        "' with no tracked provenance",
                    call->getBeginLoc(), name == "cplus_release");
        return 0;
      }
      Root &root = roots_[r];
      if (root.freed) {
        emit(call->getBeginLoc(), DiagLevel::Error,
             "double release: '" + name + "' frees pointer '" + an +
                 "' with provenance '" + root.origin +
                 "' that was already released by '" + root.freedBy + "'");
      } else if (root.maybeFreed) {
        emit(call->getBeginLoc(), DiagLevel::Warning,
             "double release: '" + name + "' frees pointer '" + an +
                 "' with provenance '" + root.origin +
                 "' that may have been released on some path by '" +
                 root.freedBy + "'");
        root.freed = true;
        root.maybeFreed = false;
        root.freedAt = call->getBeginLoc();
        root.freedBy = an + "' via " + name + "'";
      } else if (root.kind == Root::Stack) {
        emit(call->getBeginLoc(), DiagLevel::Error,
             "release of non-heap pointer: '" + name + "' frees pointer '" +
                 an + "' with " + root.origin + " provenance");
      } else {
        root.freed = true;
        root.maybeFreed = false;
        root.freedAt = call->getBeginLoc();
        root.freedBy = an + "' via " + name + "'";
      }
      return 0;
    }
    if (name == "realloc" || name == "realloc_s" || name == "cplus_realloc") {
      int oldRoot = call->getNumArgs() >= 1
                        ? evalExpr(call->getArg(0), false)
                        : 0;
      // The original handle is superseded by the realloc result: it is no
      // longer tracked as an owned live allocation, so a later release of the
      // old name is left to the runtime quarantine/release machinery and the
      // new result gets its own provenance.
      if (oldRoot != 0)
        roots_[oldRoot].retired = true;
      Root r;
      r.kind = Root::Heap;
      r.origin = "heap allocation from '" + name + "'";
      r.reallocFrom = oldRoot;
      return newRoot(r);
    }
    if (isAllocatorName(name)) {
      Root r;
      r.kind = Root::Heap;
      r.origin = "heap allocation from '" + name + "'";
      return newRoot(r);
    }
    if (name == "memset" || name == "__builtin_memset" ||
        name == "__builtin___memset_chk") {
      // Zeroing a pointer variable ends its tracked provenance (the cplus_move
      // lowering zeroes the moved-from handle). Evaluate the arg first.
      if (call->getNumArgs() >= 1) {
        const Expr *first = call->getArg(0)->IgnoreParenImpCasts();
        if (const auto *uo = dyn_cast<UnaryOperator>(first))
          if (uo->getOpcode() == UO_AddrOf)
            first = uo->getSubExpr()->IgnoreParenImpCasts();
        if (const auto *ref = dyn_cast<DeclRefExpr>(first)) {
          const auto *vd = dyn_cast<VarDecl>(ref->getDecl());
          if (vd && vd->getType()->isPointerType()) {
            varRoot_.erase(vd);
            intRoot_.erase(vd);
            pointeeVars_.erase(vd);
            nullVars_.insert(vd);
            unknownVars_.erase(vd);
          }
        }
      }
      return 0;
    }
    return 0;
  }

  int evalExpr(const Expr *e, bool check) {
    if (!e)
      return 0;
    e = e->IgnoreParens();

    if (const auto *ce = dyn_cast<CastExpr>(e)) {
      const Expr *sub = ce->getSubExpr();
      int r = evalExpr(sub, check);
      if (ce->getType()->isPointerType() &&
          sub->getType()->isIntegerType() && r == 0 &&
          ce->getCastKind() != CK_NullToPointer) {
        const std::string n = varNameOf(sub);
        noteUnknown("int2ptr:" + n,
                    "pointer initialized from integer '" +
                        (n.empty() ? std::string("expression") : n) +
                        "' with no tracked pointer provenance",
                    ce->getBeginLoc());
      }
      return r;
    }

    if (const auto *ref = dyn_cast<DeclRefExpr>(e)) {
      const auto *vd = dyn_cast<VarDecl>(ref->getDecl());
      if (!vd)
        return 0;
      if (vd->getType()->isPointerType()) {
        auto it = varRoot_.find(vd);
        int r = it == varRoot_.end() ? 0 : it->second;
        if (check)
          checkStale(r, e->getExprLoc());
        return r;
      }
      if (vd->getType()->isArrayType())
        return addrRootFor(vd);
      auto it = intRoot_.find(vd);
      return it == intRoot_.end() ? 0 : it->second;
    }

    if (const auto *uo = dyn_cast<UnaryOperator>(e)) {
      if (uo->getOpcode() == UO_AddrOf) {
        const Expr *sub = uo->getSubExpr()->IgnoreParenCasts();
        if (const auto *ref = dyn_cast<DeclRefExpr>(sub))
          if (const auto *vd = dyn_cast<VarDecl>(ref->getDecl()))
            return addrRootFor(vd);
        if (const auto *me = dyn_cast<MemberExpr>(sub))
          return evalExpr(me->getBase(), check);
        if (const auto *ase = dyn_cast<ArraySubscriptExpr>(sub))
          return evalExpr(ase->getBase(), check);
        return evalExpr(sub, check);
      }
      if (uo->getOpcode() == UO_Deref) {
        if (const VarDecl *target = derefTargetVar(uo)) {
          auto it = varRoot_.find(target);
          int r = it == varRoot_.end() ? 0 : it->second;
          if (check)
            checkStale(r, e->getExprLoc());
          return r;
        }
        int r = evalExpr(uo->getSubExpr(), check);
        if (check)
          checkStale(r, e->getExprLoc());
        return r;
      }
      if (uo->getOpcode() == UO_PreInc || uo->getOpcode() == UO_PostInc ||
          uo->getOpcode() == UO_PreDec || uo->getOpcode() == UO_PostDec) {
        int r = evalExpr(uo->getSubExpr(), check);
        if (check)
          checkStale(r, e->getExprLoc());
        return r;
      }
      evalExpr(uo->getSubExpr(), check);
      return 0;
    }

    if (const auto *me = dyn_cast<MemberExpr>(e)) {
      int baseR = evalExpr(me->getBase(), check);
      if (me->isArrow() && check)
        checkStale(baseR, e->getExprLoc());
      // A pointer stored in a directly named record field keeps its origin,
      // so releasing `s.p` sees the allocation stored into that field.
      if (me->getType()->isPointerType()) {
        FieldKey key;
        if (fieldKeyOf(me, key)) {
          auto it = fieldRoot_.find(key);
          int r = it == fieldRoot_.end() ? 0 : it->second;
          if (check)
            checkStale(r, e->getExprLoc());
          return r;
        }
      }
      return 0;
    }

    if (const auto *ase = dyn_cast<ArraySubscriptExpr>(e)) {
      int r = evalExpr(ase->getBase(), check);
      if (check)
        checkStale(r, e->getExprLoc());
      return 0;
    }

    if (const auto *bo = dyn_cast<BinaryOperator>(e)) {
      if (bo->isAssignmentOp()) {
        const Expr *lhs = bo->getLHS()->IgnoreParenCasts();
        int nr = evalExpr(bo->getRHS(), check);
        const VarDecl *vd = nullptr;
        if (const auto *ref = dyn_cast<DeclRefExpr>(lhs))
          vd = dyn_cast<VarDecl>(ref->getDecl());
        else
          vd = derefTargetVar(lhs);
        if (vd) {
          const std::string ln = vd->getNameAsString();
          if (vd->getType()->isRecordType()) {
            copyRecordAliases(vd, std::string(), bo->getRHS());
          } else if (vd->getType()->isPointerType()) {
            const bool nullRhs = isNullPointerExpr(bo->getRHS());
            auto oit = varRoot_.find(vd);
            if (oit != varRoot_.end()) {
              Root &old = roots_[oit->second];
              if (!nullRhs && old.kind == Root::Heap && !old.freed &&
                  !old.retired && oit->second != nr &&
                  !hasOtherHolder(oit->second, vd)) {
                emit(lhs->getExprLoc(), DiagLevel::Error,
                     "invalid reassignment: pointer '" + ln +
                         "' is overwritten while it still owns an "
                         "unreleased allocation (" + old.origin + ")");
              }
            }
            if (nr != 0) {
              varRoot_[vd] = nr;
              nullVars_.erase(vd);
              unknownVars_.erase(vd);
            } else {
              varRoot_.erase(vd);
              if (nullRhs)
                nullVars_.insert(vd);
              else
                nullVars_.erase(vd);
              if (!nullRhs && exprIsUntrackedExternal(bo->getRHS()))
                unknownVars_.insert(vd);
              else
                unknownVars_.erase(vd);
            }
            const std::string fname = calleeNameOf(bo->getRHS());
            if (!fname.empty())
              fnPtrs_[vd] = fname;
            else
              fnPtrs_.erase(vd);
            if (vd->getType()->isPointerType() &&
                vd->getType()->getPointeeType()->isPointerType()) {
              if (const VarDecl *target =
                      addressOfPointerTarget(bo->getRHS()))
                pointeeVars_[vd] = target;
              else
                pointeeVars_.erase(vd);
            }
          } else if (vd->getType()->isIntegerType()) {
            if (nr != 0)
              intRoot_[vd] = nr;
            else
              intRoot_.erase(vd);
          }
        } else {
          RecordSource dst;
          if (lhs->getType()->isRecordType() &&
              recordSourceOf(lhs, dst))
            copyRecordAliases(dst.base, dst.prefix, bo->getRHS());
          FieldKey key;
          if (lhs->getType()->isPointerType() && fieldKeyOf(lhs, key)) {
            if (nr != 0)
              fieldRoot_[key] = nr;
            else
              fieldRoot_.erase(key);
          }
          // Write through a pointer/field: the deref is checked for staleness.
          evalExpr(lhs, check);
        }
        return nr;
      }
      if (bo->getOpcode() == BO_Comma)
        return evalExpr(bo->getRHS(), check);
      if (bo->getType()->isPointerType()) {
        int r = evalExpr(bo->getLHS(), check);
        if (r == 0)
          r = evalExpr(bo->getRHS(), check);
        if (check)
          checkStale(r, e->getExprLoc());
        return r;
      }
      evalExpr(bo->getLHS(), check);
      evalExpr(bo->getRHS(), check);
      return 0;
    }

    if (const auto *co = dyn_cast<ConditionalOperator>(e)) {
      int a = evalExpr(co->getTrueExpr(), check);
      int b = evalExpr(co->getFalseExpr(), check);
      return a == b ? a : 0;
    }

    if (const auto *call = dyn_cast<CallExpr>(e))
      return evalCall(call, check);

    if (const auto *se = dyn_cast<StmtExpr>(e)) {
      int last = 0;
      if (const auto *cs = se->getSubStmt()) {
        for (const Stmt *st : cs->body()) {
          if (const auto *ds = dyn_cast<DeclStmt>(st)) {
            for (const Decl *d : ds->decls())
              if (const auto *vd = dyn_cast<VarDecl>(d))
                handleDecl(vd);
          } else if (const auto *ex = dyn_cast<Expr>(st)) {
            last = evalExpr(ex, check);
          }
        }
      }
      return last;
    }

    return 0;
  }

  void handleDecl(const VarDecl *vd) {
    if (!vd)
      return;
    const std::string name = vd->getNameAsString();
    if (vd->getType()->isPointerType()) {
      if (!vd->getInit()) {
        varRoot_.erase(vd);
        unknownVars_.erase(vd);
        pointeeVars_.erase(vd);
        return;
      }
      const std::string fname = calleeNameOf(vd->getInit());
      if (!fname.empty())
        fnPtrs_[vd] = fname;
      else
        fnPtrs_.erase(vd);
      if (vd->getType()->getPointeeType()->isPointerType()) {
        if (const VarDecl *target = addressOfPointerTarget(vd->getInit()))
          pointeeVars_[vd] = target;
        else
          pointeeVars_.erase(vd);
      }
      const Expr *plain = vd->getInit()->IgnoreParenImpCasts();
      const bool copyingHandle = isa<DeclRefExpr>(plain);
      int r = evalExpr(vd->getInit(), !copyingHandle);
      if (r != 0) {
        varRoot_[vd] = r;
        nullVars_.erase(vd);
        unknownVars_.erase(vd);
        return;
      }
      varRoot_.erase(vd);
      if (isNullPointerExpr(vd->getInit()))
        nullVars_.insert(vd);
      else
        nullVars_.erase(vd);
      if (!isNullPointerExpr(vd->getInit()) &&
          exprIsUntrackedExternal(vd->getInit()))
        unknownVars_.insert(vd);
      else
        unknownVars_.erase(vd);
      // Look through a pointer cast to the value's origin: `int *p =
      // (int *)ext();` is still an external function result, while integer
      // casts are already reported by evalExpr.
      const Expr *value = vd->getInit()->IgnoreParenImpCasts();
      while (const auto *cast = dyn_cast<CastExpr>(value))
        value = cast->getSubExpr()->IgnoreParenImpCasts();
      if (const auto *call = dyn_cast<CallExpr>(value)) {
        const FunctionDecl *fd = call->getDirectCallee();
        if (fd && !fd->getBody() && !fd->isImplicit() && !isAllocatorName(fd->getNameAsString()))
          noteUnknown("ext:" + name,
                      "pointer '" + name + "' comes from external function '" +
                          fd->getNameAsString() + "' with no definition or sidecar summary",
                      vd->getLocation());
      }
      return;
    }
    if (vd->getType()->isIntegerType() && vd->getInit()) {
      int r = evalExpr(vd->getInit(), true);
      if (r != 0)
        intRoot_[vd] = r;
      return;
    }
    if (vd->getInit()) {
      evalExpr(vd->getInit(), true);
      if (vd->getType()->isRecordType())
        copyRecordAliases(vd, std::string(), vd->getInit());
    }
  }

  void handleReturn(const ReturnStmt *ret) {
    const Expr *rv = ret->getRetValue();
    if (!rv)
      return;
    int r = evalExpr(rv, true);
    if (r == 0)
      return;
    auto it = roots_.find(r);
    if (it == roots_.end())
      return;
    if (it->second.kind == Root::Stack) {
      emit(ret->getBeginLoc(), DiagLevel::Error,
           "local-address escape: returned pointer is the address of stack "
           "memory associated with local variable " +
               it->second.origin + " declared in this function");
    }
  }

  void walkStmt(const Stmt *s) {
    if (!s)
      return;
    if (const auto *cs = dyn_cast<CompoundStmt>(s)) {
      for (const Stmt *c : cs->body()) {
        walkStmt(c);
        if (terminated_)
          break;
      }
      return;
    }
    if (const auto *ds = dyn_cast<DeclStmt>(s)) {
      for (const Decl *d : ds->decls())
        if (const auto *vd = dyn_cast<VarDecl>(d))
          handleDecl(vd);
      return;
    }
    if (const auto *ex = dyn_cast<Expr>(s)) {
      evalExpr(ex, true);
      if (const auto *call = dyn_cast<CallExpr>(ex->IgnoreParenCasts()))
        if (const FunctionDecl *fd = call->getDirectCallee())
          if (fd->isNoReturn())
            terminated_ = true;
      return;
    }
    if (const auto *ret = dyn_cast<ReturnStmt>(s)) {
      handleReturn(ret);
      terminated_ = true;
      return;
    }
    if (isa<BreakStmt>(s) || isa<ContinueStmt>(s)) {
      terminated_ = true;
      return;
    }
    if (const auto *ifs = dyn_cast<IfStmt>(s)) {
      evalExpr(ifs->getCond(), true);
      Snapshot before = snapshot();
      NullProof np = nullProof(ifs->getCond());
      int tested = np.root;
      int superseded = 0;
      if (tested) {
        auto rit = roots_.find(tested);
        if (rit != roots_.end())
          superseded = rit->second.reallocFrom;
      }
      std::set<int> savedValid = validRetired_;
      auto setForBranch = [&](int nullState) {
        validRetired_ = savedValid;
        if (!superseded)
          return;
        if (nullState == 1)
          validRetired_.insert(superseded);
        else if (nullState == 0)
          validRetired_.erase(superseded);
      };
      setForBranch(np.ifTrue);
      if (ifs->getThen())
        walkStmt(ifs->getThen());
      Snapshot thenSt = snapshot();
      restore(before);
      setForBranch(np.ifFalse);
      if (ifs->getElse())
        walkStmt(ifs->getElse());
      Snapshot elseSt = snapshot();
      validRetired_ = savedValid;
      merge(thenSt, elseSt);
      return;
    }
    if (const auto *lo = dyn_cast<ForStmt>(s)) {
      Snapshot before = snapshot();
      if (lo->getInit())
        walkStmt(lo->getInit());
      if (lo->getCond())
        evalExpr(lo->getCond(), true);
      if (lo->getBody())
        walkStmt(lo->getBody());
      Snapshot after = snapshot();
      merge(before, after);
      return;
    }
    if (const auto *wh = dyn_cast<WhileStmt>(s)) {
      Snapshot before = snapshot();
      evalExpr(wh->getCond(), true);
      if (wh->getBody())
        walkStmt(wh->getBody());
      merge(before, snapshot());
      return;
    }
    if (const auto *dos = dyn_cast<DoStmt>(s)) {
      Snapshot before = snapshot();
      if (dos->getBody())
        walkStmt(dos->getBody());
      evalExpr(dos->getCond(), true);
      merge(before, snapshot());
      return;
    }
    if (const auto *sw = dyn_cast<SwitchStmt>(s)) {
      Snapshot before = snapshot();
      evalExpr(sw->getCond(), true);
      if (const Stmt *body = sw->getBody())
        walkStmt(body);
      merge(before, snapshot());
      return;
    }
    // Unknown statement kind: evaluate any direct expression children.
    for (const Stmt *child : s->children())
      if (const auto *ex = dyn_cast<Expr>(child))
        evalExpr(ex, true);
  }
};

class FunctionCollector : public RecursiveASTVisitor<FunctionCollector> {
public:
  FunctionCollector(ASTContext &ctx, const std::string &filename,
                    DiagnosticEngine &diags, bool strict,
                    const std::map<std::string, std::set<int>> *userFrees)
      : ctx_(ctx), filename_(filename), diags_(diags), strict_(strict),
        userFrees_(userFrees) {}

  bool VisitFunctionDecl(FunctionDecl *fd) {
    if (!fd || fd->isImplicit() || !fd->getBody())
      return true;
    SourceLocation loc = fd->getLocation();
    if (loc.isValid() && ctx_.getSourceManager().isInSystemHeader(loc))
      return true;
    Walker w(ctx_, filename_, diags_, strict_, userFrees_);
    w.run(fd);
    return true;
  }

private:
  ASTContext &ctx_;
  const std::string &filename_;
  DiagnosticEngine &diags_;
  bool strict_ = false;
  const std::map<std::string, std::set<int>> *userFrees_ = nullptr;
};

} // namespace

void runProvenanceAnalysis(
    ASTContext &ctx, const std::string &filename, DiagnosticEngine &diags,
    bool strict, const std::map<std::string, std::set<int>> &userFrees) {
  FunctionCollector collector(ctx, filename, diags, strict, &userFrees);
  collector.TraverseDecl(ctx.getTranslationUnitDecl());
}

} // namespace cplus
