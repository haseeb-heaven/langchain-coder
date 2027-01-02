//===- ConcurrencyAnalysis.cpp - static data-race / lock analysis ---------===//
//
// Static concurrency checks (#378) following docs/spec/models/data-races.md:
//  * thread entry discovery (pthread_create / thrd_create)
//  * lockset tracking through a thread entry and its same-TU callees
//  * conflicting unsynchronized accesses to shared globals (direct and through
//    a global pointer), inconsistent lock protection across thread functions
//  * optional thread-safety annotations (CPLUS_THREAD_SAFETY_PATH JSON)
//  * atomic-operation memory-order diagnostics and mixed atomic/plain access
//  * explicit NOT ESTABLISHED notes when a thread entry has no body here
//
// Static only: no runtime/library change and no C ABI change.
//
//===----------------------------------------------------------------------===//

#include "Analysis/ConcurrencyAnalysis.h"

#include <clang/AST/ASTTypeTraits.h>
#include <clang/AST/Expr.h>
#include <clang/AST/ParentMapContext.h>
#include <clang/AST/RecursiveASTVisitor.h>
#include <clang/AST/Stmt.h>
#include <clang/Basic/SourceManager.h>

#include "llvm/Support/JSON.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <initializer_list>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using namespace clang;

namespace cplus {
using XtuLockEffect = std::pair<std::set<int>, std::set<int>>;
std::map<std::string, XtuLockEffect> &xtuLockEffects();
namespace {

struct AccessEvent {
  std::string entry;
  std::string location;
  bool write = false;
  bool atomic = false;
  bool host = false;
  bool beforeSpawn = false;
  bool afterJoin = false;
  std::set<std::string> locks;
  SourceLocation loc;
  // Set when the access goes through a per-iteration spawn slot argument.
  std::string slotBase;
};

struct ThreadSafetyAnnotations {
  std::map<std::string, std::string> guardedBy;
  std::map<std::string, std::set<std::string>> requiresLock;
  bool loaded = false;
};

bool isLockCall(const std::string &n) {
  return n == "pthread_mutex_lock" || n == "mtx_lock" ||
         n == "cplus_mutex_lock" || n == "mutex_lock";
}

bool isTryLockCall(const std::string &n) {
  return n == "pthread_mutex_trylock" || n == "mtx_trylock" ||
         n == "mutex_trylock";
}

bool isUnlockCall(const std::string &n) {
  return n == "pthread_mutex_unlock" || n == "mtx_unlock" ||
         n == "cplus_mutex_unlock" || n == "mutex_unlock";
}

// Lowered stdlib RAII lock guard (stdlib/thread.hp): `guard g = guard(&m)`
// becomes `guard_ctor(&m)` (locks) and the scope exit becomes `guard_drop(&g)`
// (unlocks); an explicit `g.unlock()` lowers to `guard_unlock(&g)`.
bool isGuardAcquireCall(const std::string &n) {
  return n == "guard_ctor" || n == "lock_guard_ctor";
}

bool isGuardReleaseCall(const std::string &n) {
  return n == "guard_drop" || n == "guard_unlock" ||
         n == "lock_guard_drop";
}

enum class ExternalThreadSafety {
  kThreadSafe,              // stateless or caller-owned memory only
  kInternallySynchronized,  // implementation serializes shared state
  kTerminating,             // terminates the process
  kSyncPrimitive,           // synchronization / thread-management primitive
  kSharedStorage,           // returns or mutates shared static storage
  kSharedGlobalState,       // mutates hidden process-global state unsynced
  kCPlusRuntime,            // C+ runtime helper
  kUnknown                  // not classified: cannot establish safety
};

struct ExternalClass {
  ExternalThreadSafety safety = ExternalThreadSafety::kUnknown;
  bool writesShared = false;
  const char *sharedStorage = nullptr;
  const char *reason = nullptr;
};

const std::map<std::string, ExternalClass> &externalClassTable() {
  static const std::map<std::string, ExternalClass> table = [] {
    std::map<std::string, ExternalClass> m;
    auto safe = [&m](std::initializer_list<const char *> names,
                     ExternalThreadSafety safety, const char *why) {
      for (const char *n : names)
        m[n] = {safety, false, nullptr, why};
    };
    auto stateful = [&m](std::initializer_list<const char *> names,
                         bool writes, const char *storage,
                         ExternalThreadSafety safety, const char *why) {
      for (const char *n : names)
        m[n] = {safety, writes, storage, why};
    };
    safe({"pthread_create", "pthread_join", "pthread_self", "pthread_exit",
          "pthread_detach", "pthread_cancel", "pthread_equal", "thrd_create",
          "thrd_join", "thrd_exit", "thrd_yield", "mtx_lock", "mtx_unlock",
          "mtx_trylock", "sched_yield", "sleep", "usleep", "nanosleep",
          "clock_nanosleep", "pthread_cond_init", "pthread_cond_destroy",
          "pthread_cond_wait", "pthread_cond_signal",
          "pthread_cond_broadcast", "pthread_mutex_init",
          "pthread_mutex_destroy", "pthread_mutex_lock",
          "pthread_mutex_unlock", "pthread_mutex_trylock"},
         ExternalThreadSafety::kSyncPrimitive,
         "synchronization primitive with analyzer-visible effects");
    safe({"memcpy", "memmove", "memset", "memcmp", "strlen", "strcmp",
          "strncmp", "strcpy", "strncpy", "strcat", "strncat", "memchr",
          "strchr", "strrchr", "strstr", "strspn", "strcspn", "strpbrk",
          "atoi", "atol", "atoll", "strtol", "strtoul", "strtoll",
          "strtoull", "strtod", "strtof", "strtold", "abs", "labs", "llabs",
          "div", "ldiv", "lldiv", "time", "clock", "difftime", "mktime",
          "strftime", "timespec_get", "clock_gettime", "gettimeofday",
          "sqrt", "sqrtf", "sqrtl", "pow", "powf", "powl", "floor",
          "floorf", "floorl", "ceil", "ceilf", "ceill", "round", "roundf",
          "roundl", "fabs", "fabsf", "fabsl", "sin", "cos", "tan", "exp",
          "log", "tolower", "toupper", "isalpha", "isdigit", "isalnum",
          "isspace", "isxdigit", "islower", "isupper", "isprint", "ispunct",
          "snprintf", "sprintf", "write", "read", "close", "localtime_r",
          "gmtime_r", "asctime_r", "ctime_r", "strtok_r", "strerror_r",
          "rand_r"},
         ExternalThreadSafety::kThreadSafe,
         "caller-owned memory or stateless computation; no shared mutable "
         "state");
    safe({"printf", "fprintf", "vprintf", "vfprintf", "puts", "fputs",
          "putchar", "perror", "fopen", "fclose", "fflush", "fread", "fwrite",
          "fgets", "fgetc", "fputc", "fseek", "ftell", "rewind", "feof",
          "ferror", "clearerr", "malloc", "calloc", "realloc", "free"},
         ExternalThreadSafety::kInternallySynchronized,
         "internally synchronized (stdio stream locks / allocator arena locks)");
    safe({"abort", "exit", "quick_exit", "_Exit", "assert_fail",
          "__assert_fail"},
         ExternalThreadSafety::kTerminating, "terminates the process");
    stateful({"localtime", "gmtime", "asctime", "ctime"}, true,
             "libc.shared_tm", ExternalThreadSafety::kSharedStorage,
             "returns a pointer to shared static struct tm / char storage "
             "that concurrent calls overwrite (use localtime_r/gmtime_r)");
    stateful({"strtok"}, true, "libc.strtok_state",
             ExternalThreadSafety::kSharedStorage,
             "keeps parsing state in shared static storage (use strtok_r)");
    stateful({"strerror"}, true, "libc.strerror_buffer",
             ExternalThreadSafety::kSharedStorage,
             "may return a pointer to a shared static buffer (use strerror_r)");
    stateful({"getenv"}, false, "libc.environment",
             ExternalThreadSafety::kSharedStorage,
             "returns a pointer into shared mutable environment storage; "
             "concurrent modification or use cannot be established safe");
    stateful({"rand", "srand", "random", "srandom"}, true, "libc.prng_state",
             ExternalThreadSafety::kSharedGlobalState,
             "mutates hidden process-global PRNG state without synchronization "
             "(use a thread-local or rand_r generator)");
    return m;
  }();
  return table;
}

ExternalClass classifyExternal(const std::string &n) {
  if (n.rfind("__cplus_", 0) == 0 || n.rfind("cplus_", 0) == 0)
    return {ExternalThreadSafety::kCPlusRuntime, false, nullptr,
            "C+ runtime helper"};
  const auto &table = externalClassTable();
  auto it = table.find(n);
  if (it != table.end())
    return it->second;
  return {};
}

int memoryOrderValue(llvm::StringRef name) {
  if (name == "memory_order_relaxed")
    return 0;
  if (name == "memory_order_consume")
    return 1;
  if (name == "memory_order_acquire")
    return 2;
  if (name == "memory_order_release")
    return 3;
  if (name == "memory_order_acq_rel")
    return 4;
  if (name == "memory_order_seq_cst")
    return 5;
  return -1;
}

const char *memoryOrderName(int v) {
  switch (v) {
  case 0: return "memory_order_relaxed";
  case 1: return "memory_order_consume";
  case 2: return "memory_order_acquire";
  case 3: return "memory_order_release";
  case 4: return "memory_order_acq_rel";
  case 5: return "memory_order_seq_cst";
  default: return "<invalid>";
  }
}

class RaceAnalyzer {
public:
  RaceAnalyzer(ASTContext &ctx, const std::string &filename,
               DiagnosticEngine &diags, bool strict)
      : ctx_(ctx), sm_(ctx.getSourceManager()), filename_(filename),
        diags_(diags), strict_(strict) {}

  void run() {
    loadAnnotations();
    collectFunctions();
    collectThreadEntries();
    resolveThreadEntries();
    buildReachability();
    for (const auto &r : spawnArgRecords_) {
      const VarDecl *slotArr = localSlotArrayVar(r.arg);
      if (!slotArr)
        continue;
      auto oit = spawnOwner_.find(r.call);
      if (oit != spawnOwner_.end() &&
          isSingleThreadedLauncher(oit->second))
        sharedHostLocals_.insert(slotArr);
    }
    for (const auto &r : spawnArgRecords_) {
      std::string loc = pointeeValueLocation(r.arg);
      if (loc.empty()) {
        entryArgUnknown_.insert(r.entry);
        continue;
      }
      entryArgCandidates_[r.entry].insert(loc);
      entrySpawnSites_[r.entry].insert(r.call);
      // The launcher itself must run on a single thread; that is checked in
      // analyzeEntry once the call graph is known.
      if (distinctPerIterationArg(r.call, r.arg)) {
        entryArgDistinct_[r.entry].insert(loc);
        entryDistinctSites_[r.entry].insert(r.call);
      }
    }
    for (const auto &entry : entryCounts_) {
      auto fit = funcs_.find(entry.first);
      if (fit == funcs_.end()) {
        note("NOT ESTABLISHED: thread entry '" + entry.first +
             "' has no body in this translation unit; concurrent access "
             "analysis cannot establish its behavior here");
        if (strict_)
          emit(SourceLocation(), DiagLevel::Error, "CPLUS-RACE",
               "thread entry '" + entry.first +
                   "' has no body in this translation unit; STRICT cannot "
                   "establish data-race freedom for its behavior");
        continue;
      }
      analyzeEntry(entry.first, fit->second);
    }
    for (const auto &host : hostFuncs_) {
      auto fit = funcs_.find(host);
      if (fit == funcs_.end() || entryCounts_.count(host))
        continue;
      if (!hostReachable(host))
        continue;
      analyzeHost(host, fit->second);
    }
    finalize();
  }

private:
  ASTContext &ctx_;
  SourceManager &sm_;
  const std::string &filename_;
  DiagnosticEngine &diags_;
  bool strict_;
  ThreadSafetyAnnotations annot_;
  std::map<std::string, FunctionDecl *> funcs_;
  std::map<std::string, int> entryCounts_;
  std::vector<AccessEvent> events_;
  std::set<std::string> reported_;
  std::map<std::string, VarDecl *> globals_;

  struct PendingEntry {
    SourceLocation loc;
    std::string spawnName;
    const ParmVarDecl *param = nullptr;
    std::string desc;
    std::string owner;
  };
  std::vector<PendingEntry> pendingEntries_;
  std::map<std::string, std::vector<const CallExpr *>> callSites_;
  std::set<std::string> hostFuncs_;
  std::set<std::string> calledNames_;

  // A function that is never called (and is not main) is dead code: its
  // spawns and external calls cannot execute, so they neither create races
  // nor justify a STRICT rejection.
  bool hostReachable(const std::string &name) const {
    return name == "main" || calledNames_.count(name) != 0;
  }

  // Functions reachable from main and from any thread entry over direct calls
  // and function references. A launcher reachable only from main runs on a
  // single thread; one reachable from a thread entry may run concurrently.
  void buildReachability() {
    std::map<std::string, std::set<std::string>> edges;
    struct RefCollector : RecursiveASTVisitor<RefCollector> {
      std::set<std::string> &out;
      explicit RefCollector(std::set<std::string> &o) : out(o) {}
      bool VisitCallExpr(CallExpr *c) {
        if (const FunctionDecl *fd = c->getDirectCallee())
          out.insert(fd->getNameAsString());
        return true;
      }
      bool VisitDeclRefExpr(DeclRefExpr *ref) {
        if (const auto *fd = dyn_cast<FunctionDecl>(ref->getDecl()))
          out.insert(fd->getNameAsString());
        return true;
      }
    };
    for (const auto &kv : funcs_) {
      std::set<std::string> out;
      RefCollector rc(out);
      rc.TraverseStmt(kv.second->getBody());
      edges[kv.first] = out;
    }
    auto reach = [&](const std::string &start, std::set<std::string> &dest) {
      if (!funcs_.count(start))
        return;
      std::vector<std::string> stack{start};
      while (!stack.empty()) {
        std::string cur = stack.back();
        stack.pop_back();
        if (!dest.insert(cur).second)
          continue;
        auto eit = edges.find(cur);
        if (eit == edges.end())
          continue;
        for (const auto &c : eit->second)
          stack.push_back(c);
      }
    };
    reach("main", mainThreadReachable_);
    for (const auto &e : entryCounts_)
      reach(e.first, entryThreadReachable_);
  }

  bool isSingleThreadedLauncher(const std::string &owner) const {
    return !owner.empty() && mainThreadReachable_.count(owner) &&
           !entryThreadReachable_.count(owner);
  }
  std::map<std::string, std::string> globalPointerAlias_;
  std::map<std::string, std::set<std::string>> entryArgCandidates_;
  std::set<std::string> entryArgUnknown_;
  std::map<std::string, std::set<std::string>> entryArgDistinct_;
  std::map<std::string, std::set<const CallExpr *>> entrySpawnSites_;
  std::map<std::string, std::set<const CallExpr *>> entryDistinctSites_;
  std::map<const CallExpr *, std::string> spawnOwner_;
  std::set<std::string> mainThreadReachable_;
  std::set<std::string> entryThreadReachable_;
  struct SpawnArgRecord {
    std::string entry;
    const CallExpr *call = nullptr;
    const Expr *arg = nullptr;
  };
  std::vector<SpawnArgRecord> spawnArgRecords_;
  std::set<const VarDecl *> sharedHostLocals_;
  bool sawSpawn_ = false;

  // Per-thread-entry state.
  std::string entryName_;
  std::set<std::string> locks_;
  std::map<const VarDecl *, std::string> localAlias_;
  std::map<const VarDecl *, std::string> guardMutex_;
  std::string privateArgBase_;
  std::set<const FunctionDecl *> active_;
  bool hostMode_ = false;
  bool hostSpawnSeen_ = false;
  bool hostJoined_ = false;
  int depth_ = 0;

  void emit(SourceLocation loc, DiagLevel level, const std::string &category,
            const std::string &msg) {
    Diag d;
    d.level = level;
    d.message = "[" + category + "] " + msg;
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

  void note(const std::string &msg) {
    Diag d;
    d.level = DiagLevel::Note;
    d.message = "[CPLUS-RACE] " + msg;
    d.file = filename_;
    diags_.report(std::move(d));
  }

  void raceDiag(SourceLocation loc, const std::string &key,
                const std::string &msg) {
    if (!reported_.insert(key).second)
      return;
    emit(loc, strict_ ? DiagLevel::Error : DiagLevel::Warning, "CPLUS-RACE",
         "DETECTED " + msg);
  }

  void lockDiag(SourceLocation loc, const std::string &key,
                const std::string &msg) {
    if (!reported_.insert(key).second)
      return;
    emit(loc, strict_ ? DiagLevel::Error : DiagLevel::Warning, "CPLUS-LOCK",
         msg);
  }

  void atomicDiag(SourceLocation loc, const std::string &msg) {
    emit(loc, DiagLevel::Error, "CPLUS-ATOMIC", msg);
  }

  void loadAnnotations() {
    const char *path = std::getenv("CPLUS_THREAD_SAFETY_PATH");
    if (!path || !*path)
      return;
    std::ifstream is(path);
    if (!is) {
      emit(SourceLocation(), DiagLevel::Error, "CPLUS-LOCK",
           "cannot read thread-safety annotations '" + std::string(path) + "'");
      return;
    }
    std::stringstream buf;
    buf << is.rdbuf();
    auto parsed = llvm::json::parse(buf.str());
    if (!parsed) {
      emit(SourceLocation(), DiagLevel::Error, "CPLUS-LOCK",
           "cannot parse thread-safety annotations '" + std::string(path) +
               "': " + llvm::toString(parsed.takeError()));
      return;
    }
    const auto *obj = parsed->getAsObject();
    if (!obj) {
      emit(SourceLocation(), DiagLevel::Error, "CPLUS-LOCK",
           "thread-safety annotations must be a JSON object");
      return;
    }
    if (auto ver = obj->getInteger("version"); !ver || *ver != 1) {
      emit(SourceLocation(), DiagLevel::Error, "CPLUS-LOCK",
           "thread-safety annotations require \"version\": 1");
      return;
    }
    if (obj->get("guarded_by") && !obj->get("guarded_by")->getAsObject()) {
      emit(SourceLocation(), DiagLevel::Error, "CPLUS-LOCK",
           "thread-safety annotations: guarded_by must be an object");
      return;
    }
    if (const auto *gb = obj->getObject("guarded_by")) {
      for (const auto &kv : *gb) {
        auto mutex = kv.second.getAsString();
        if (!mutex) {
          emit(SourceLocation(), DiagLevel::Error, "CPLUS-LOCK",
               "thread-safety annotations: guarded_by values must be strings");
          return;
        }
        annot_.guardedBy[kv.first.str()] = mutex->str();
      }
    }
    if (const auto *rl = obj->getObject("requires_lock")) {
      for (const auto &kv : *rl) {
        auto arr = kv.second.getAsArray();
        if (!arr) {
          emit(SourceLocation(), DiagLevel::Error, "CPLUS-LOCK",
               "thread-safety annotations: requires_lock values must be "
               "arrays of mutex names");
          return;
        }
        std::set<std::string> mutexes;
        for (const auto &v : *arr) {
          auto name = v.getAsString();
          if (!name) {
            emit(SourceLocation(), DiagLevel::Error, "CPLUS-LOCK",
                 "thread-safety annotations: requires_lock entries must be "
                 "strings");
            return;
          }
          mutexes.insert(name->str());
        }
        annot_.requiresLock[kv.first.str()] = mutexes;
      }
    }
    annot_.loaded = true;
  }

  void collectFunctions() {
    struct Collector : RecursiveASTVisitor<Collector> {
      RaceAnalyzer &A;
      explicit Collector(RaceAnalyzer &a) : A(a) {}
      bool VisitFunctionDecl(FunctionDecl *fd) {
        if (!fd || fd->isImplicit() || !fd->getBody())
          return true;
        SourceLocation loc = fd->getLocation();
        if (loc.isValid() && A.sm_.isInSystemHeader(loc))
          return true;
        A.funcs_[fd->getNameAsString()] = fd;
        return true;
      }
      bool VisitVarDecl(VarDecl *vd) {
        if (!vd || vd->isImplicit() || !vd->isFileVarDecl())
          return true;
        A.globals_[vd->getNameAsString()] = vd;
        if (vd->getInit())
          A.collectGlobalPointerAliases(vd->getNameAsString(), vd->getType(),
                                        vd->getInit());
        return true;
      }
    } c(*this);
    c.TraverseDecl(ctx_.getTranslationUnitDecl());
  }

  struct EntryRef {
    std::string name;
    const ParmVarDecl *param = nullptr;
  };

  EntryRef resolveEntryExpr(const Expr *e, int depth = 0) const {
    if (!e || depth > 6)
      return {};
    e = e->IgnoreParenImpCasts();
    while (const auto *ce = dyn_cast<CastExpr>(e)) {
      e = ce->getSubExpr();
      if (!e)
        return {};
      e = e->IgnoreParenImpCasts();
    }
    if (const auto *uo = dyn_cast<UnaryOperator>(e)) {
      if (uo->getOpcode() == UO_AddrOf)
        return resolveEntryExpr(uo->getSubExpr(), depth + 1);
      return {};
    }
    if (const auto *ref = dyn_cast<DeclRefExpr>(e)) {
      if (const auto *fd = dyn_cast<FunctionDecl>(ref->getDecl()))
        return {fd->getNameAsString(), nullptr};
      if (const auto *pv = dyn_cast<ParmVarDecl>(ref->getDecl()))
        return {"", pv};
      if (const auto *vd = dyn_cast<VarDecl>(ref->getDecl())) {
        if (vd->getInit())
          return resolveEntryExpr(vd->getInit(), depth + 1);
      }
    }
    return {};
  }

  void collectThreadEntries() {
    struct Finder : RecursiveASTVisitor<Finder> {
      RaceAnalyzer &A;
      const FunctionDecl *current = nullptr;
      explicit Finder(RaceAnalyzer &a) : A(a) {}
      bool TraverseFunctionDecl(FunctionDecl *fd) {
        const FunctionDecl *prev = current;
        if (fd && fd->getBody())
          current = fd;
        bool ok = RecursiveASTVisitor<Finder>::TraverseFunctionDecl(fd);
        current = prev;
        return ok;
      }
      bool VisitDeclRefExpr(DeclRefExpr *ref) {
        // A function whose address is taken or that is named outside a direct
        // call can still run through a function pointer: treat it as reached.
        if (const auto *fd = dyn_cast<FunctionDecl>(ref->getDecl()))
          A.calledNames_.insert(fd->getNameAsString());
        return true;
      }
      bool VisitCallExpr(CallExpr *call) {
        const FunctionDecl *fd = call->getDirectCallee();
        if (!fd)
          return true;
        const std::string name = fd->getNameAsString();
        A.calledNames_.insert(name);
        if (fd->getBody())
          A.callSites_[name].push_back(call);
        unsigned idx = 99;
        unsigned argIdx = 99;
        if (name == "pthread_create") {
          idx = 2;
          argIdx = 3;
        } else if (name == "thrd_create") {
          idx = 1;
          argIdx = 2;
        }
        if (idx < call->getNumArgs()) {
          A.sawSpawn_ = true;
          if (current) {
            A.hostFuncs_.insert(current->getNameAsString());
            A.spawnOwner_[call] = current->getNameAsString();
          }
          EntryRef ref = A.resolveEntryExpr(call->getArg(idx));
          if (!ref.name.empty()) {
            A.entryCounts_[ref.name]++;
            if (argIdx < call->getNumArgs())
              A.spawnArgRecords_.push_back(
                  {ref.name, call, call->getArg(argIdx)});
          } else if (ref.param) {
            A.pendingEntries_.push_back(
                {call->getBeginLoc(), name, ref.param,
                 "function pointer parameter '" + ref.param->getNameAsString() +
                     "'",
                 current ? current->getNameAsString() : std::string()});
          } else {
            A.pendingEntries_.push_back(
                {call->getBeginLoc(), name, nullptr,
                 "thread entry expression could not be resolved",
                 current ? current->getNameAsString() : std::string()});
          }
        }
        return true;
      }
    } f(*this);
    f.TraverseDecl(ctx_.getTranslationUnitDecl());
    if (sawSpawn_ && funcs_.count("main"))
      hostFuncs_.insert("main");
  }

  void resolveParamEntry(const ParmVarDecl *param, int depth,
                         std::set<std::string> &targets,
                         bool &unresolved) const {
    if (!param || depth > 6) {
      unresolved = true;
      return;
    }
    const FunctionDecl *owner =
        dyn_cast<FunctionDecl>(param->getDeclContext());
    int paramIdx = param->getFunctionScopeIndex();
    if (!owner || paramIdx < 0) {
      unresolved = true;
      return;
    }
    auto it = callSites_.find(owner->getNameAsString());
    if (it == callSites_.end() || it->second.empty()) {
      unresolved = true;
      return;
    }
    for (const CallExpr *c : it->second) {
      if (paramIdx >= (int)c->getNumArgs()) {
        unresolved = true;
        continue;
      }
      EntryRef r =
          resolveEntryExpr(c->getArg(static_cast<unsigned>(paramIdx)));
      if (!r.name.empty())
        targets.insert(r.name);
      else if (r.param)
        resolveParamEntry(r.param, depth + 1, targets, unresolved);
      else
        unresolved = true;
    }
  }

  void resolveThreadEntries() {
    for (const auto &pe : pendingEntries_) {
      if (!pe.owner.empty() && !hostReachable(pe.owner))
        continue;
      std::set<std::string> targets;
      bool unresolved = !pe.param;
      if (pe.param)
        resolveParamEntry(pe.param, 0, targets, unresolved);
      for (const auto &t : targets)
        entryCounts_[t]++;
      if (!unresolved)
        continue;
      if (strict_) {
        emit(pe.loc, DiagLevel::Error, "CPLUS-RACE",
             "cannot resolve thread entry for '" + pe.spawnName + "': " +
                 pe.desc +
                 "; STRICT cannot establish data-race freedom for this "
                 "thread spawn");
      } else {
        note("NOT ESTABLISHED: thread entry for '" + pe.spawnName +
             "' could not be resolved (" + pe.desc +
             "); concurrent access analysis cannot establish its behavior");
      }
    }
  }

  static bool isAtomicVar(const VarDecl *vd) {
    return vd && vd->getType()->isAtomicType();
  }

  // C11 thread storage duration gives each thread its own instance of the
  // object, so a file-scope _Thread_local variable is never a shared location
  // between threads.
  static bool isSharedVarDecl(const VarDecl *vd) {
    return vd && vd->isFileVarDecl() &&
           vd->getTLSKind() == VarDecl::TLS_None;
  }

  // A host-local array whose element address is handed to spawned threads is
  // shared storage just like a file-scope array. Its elements still need the
  // per-thread slot exemption, which only holds for a single spawn site run by
  // a single-threaded launcher.
  bool isSharedObject(const VarDecl *vd) const {
    return isSharedVarDecl(vd) ||
           (vd && sharedHostLocals_.count(vd) != 0);
  }

  // True when the storage designated by a symbolic location is atomic.
  // The root may itself be _Atomic (a plain global) or the path may select an
  // _Atomic member of a global struct/union or an _Atomic array element
  // (`s.x`, `arr[]`, `s.arr[][1]`): walk the record/array path so atomic
  // fields are not misclassified as plain shared accesses.
  bool locationIsAtomic(const std::string &loc) const {
    size_t cut = loc.find_first_of(".&[");
    std::string root = loc.substr(0, cut);
    auto it = globals_.find(root);
    if (it == globals_.end())
      return false;
    QualType t = it->second->getType();
    if (t.isNull() || t->isAtomicType())
      return !t.isNull();
    size_t pos = cut;
    while (pos != std::string::npos && pos < loc.size()) {
      char step = loc[pos];
      if (step == '.') {
        size_t start = pos + 1;
        size_t end = loc.find_first_of(".&[", start);
        std::string field =
            loc.substr(start, end == std::string::npos ? end : end - start);
        const RecordType *rt = t->getAs<RecordType>();
        if (!rt)
          return false;
        const FieldDecl *found = nullptr;
        for (const FieldDecl *f : rt->getDecl()->fields())
          if (f->getNameAsString() == field) {
            found = f;
            break;
          }
        if (!found)
          return false;
        t = found->getType();
        pos = end;
      } else if (step == '[') {
        size_t close = loc.find(']', pos);
        if (close == std::string::npos)
          return false;
        const ArrayType *at = t->getAsArrayTypeUnsafe();
        if (!at)
          return false;
        t = at->getElementType();
        pos = close + 1;
      } else {
        return false;
      }
      if (t.isNull())
        return false;
      if (t->isAtomicType())
        return true;
    }
    return false;
  }

  static const Expr *stripParenCasts(const Expr *e) {
    while (e) {
      e = e->IgnoreParenImpCasts();
      const auto *ce = dyn_cast<CastExpr>(e);
      if (!ce)
        break;
      e = ce->getSubExpr();
    }
    return e;
  }

  static std::string appendSubscript(const std::string &base) {
    if (base.empty())
      return {};
    if (base.size() >= 2 && base.compare(base.size() - 2, 2, "[]") == 0)
      return base;
    return base + "[]";
  }

  // Renders a non-constant index so distinct array elements stay distinct;
  // a constant (or absent) index keeps the historical collapsed `base[]` name.
  // Subscripting an element location (`s[0]` on a per-thread slot) denotes the
  // element itself for a zero index and a neighbouring element otherwise.
  std::string subscriptLocation(const std::string &base,
                                const Expr *idx) const {
    if (base.empty())
      return {};
    const bool baseIsElement = base.back() == ']';
    const Expr *clean = idx ? idx->IgnoreParenCasts() : nullptr;
    if (clean && !clean->isValueDependent()) {
      Expr::EvalResult r;
      if (clean->EvaluateAsInt(r, ctx_) && r.Val.isInt()) {
        if (baseIsElement) {
          const llvm::APSInt &v = r.Val.getInt();
          if (v == 0)
            return base;
          return base + "[" + std::to_string(v.getZExtValue()) + "]";
        }
        return appendSubscript(base);
      }
    }
    if (!clean)
      return appendSubscript(base);
    std::string text;
    llvm::raw_string_ostream os(text);
    clean->printPretty(os, nullptr, PrintingPolicy(ctx_.getLangOpts()));
    os.flush();
    text.erase(std::remove_if(text.begin(), text.end(),
                              [](char c) { return c == ' ' || c == '\t'; }),
               text.end());
    if (text.empty())
      return appendSubscript(base);
    return base + "[" + text + "]";
  }

  static const VarDecl *declRefVar(const Expr *e) {
    if (!e)
      return nullptr;
    if (const auto *ref = dyn_cast<DeclRefExpr>(e->IgnoreParenCasts()))
      return dyn_cast<VarDecl>(ref->getDecl());
    return nullptr;
  }

  static bool varWrittenIn(const Stmt *s, const VarDecl *v) {
    if (!s || !v)
      return false;
    struct WriteFinder : RecursiveASTVisitor<WriteFinder> {
      const VarDecl *target;
      bool written = false;
      explicit WriteFinder(const VarDecl *v) : target(v) {}
      bool VisitBinaryOperator(BinaryOperator *bo) {
        if (bo->isAssignmentOp()) {
          if (const auto *ref =
                  dyn_cast<DeclRefExpr>(bo->getLHS()->IgnoreParenCasts()))
            if (ref->getDecl() == target)
              written = true;
        }
        return true;
      }
      bool VisitUnaryOperator(UnaryOperator *uo) {
        if (uo->getOpcode() == UO_AddrOf || uo->isIncrementDecrementOp()) {
          if (const auto *ref =
                  dyn_cast<DeclRefExpr>(uo->getSubExpr()->IgnoreParenCasts()))
            if (ref->getDecl() == target)
              written = true;
        }
        return true;
      }
    } finder(v);
    finder.TraverseStmt(const_cast<Stmt *>(s));
    return finder.written;
  }

  const Stmt *enclosingLoop(const Stmt *s) const {
    if (!s)
      return nullptr;
    DynTypedNode cur = DynTypedNode::create(*s);
    for (int depth = 0; depth < 16; ++depth) {
      DynTypedNodeList parents = ctx_.getParents(cur);
      if (parents.empty())
        break;
      const DynTypedNode &parent = *parents.begin();
      if (const auto *fs = parent.get<ForStmt>())
        return fs;
      if (const auto *ws = parent.get<WhileStmt>())
        return ws;
      if (const auto *ds = parent.get<DoStmt>())
        return ds;
      cur = parent;
    }
    return nullptr;
  }

  bool isPositiveStep(const Expr *inc, const VarDecl *v) const {
    if (!inc || !v)
      return false;
    inc = inc->IgnoreParenCasts();
    if (const auto *uo = dyn_cast<UnaryOperator>(inc))
      return uo->isIncrementOp() && declRefVar(uo->getSubExpr()) == v;
    const auto *bo = dyn_cast<BinaryOperator>(inc);
    if (!bo)
      return false;
    auto positiveInt = [&](const Expr *e) {
      Expr::EvalResult r;
      return e && e->EvaluateAsInt(r, ctx_) && r.Val.isInt() &&
             r.Val.getInt() > 0;
    };
    if (bo->getOpcode() == BO_AddAssign && declRefVar(bo->getLHS()) == v)
      return positiveInt(bo->getRHS());
    if (bo->getOpcode() == BO_Assign && declRefVar(bo->getLHS()) == v) {
      const auto *add = dyn_cast<BinaryOperator>(bo->getRHS()->IgnoreParenCasts());
      if (add && add->getOpcode() == BO_Add)
        return (declRefVar(add->getLHS()) == v && positiveInt(add->getRHS())) ||
               (declRefVar(add->getRHS()) == v && positiveInt(add->getLHS()));
    }
    return false;
  }

  static int countWritesTo(const Stmt *s, const VarDecl *v) {
    if (!s || !v)
      return 0;
    struct WriteCounter : RecursiveASTVisitor<WriteCounter> {
      const VarDecl *target;
      int count = 0;
      explicit WriteCounter(const VarDecl *v) : target(v) {}
      bool VisitBinaryOperator(BinaryOperator *bo) {
        if (bo->isAssignmentOp() &&
            declRefVar(bo->getLHS()) == target)
          ++count;
        return true;
      }
      bool VisitUnaryOperator(UnaryOperator *uo) {
        if (uo->getOpcode() == UO_AddrOf || uo->isIncrementDecrementOp()) {
          if (declRefVar(uo->getSubExpr()) == target)
            ++count;
        }
        return true;
      }
    } finder(v);
    finder.TraverseStmt(const_cast<Stmt *>(s));
    return finder.count;
  }

  // The induction variable of a `while (i < n) { ...; i++; }` loop: a local
  // integer named in the condition that is stepped positively exactly once in
  // an unconditional top-level statement of the loop body and nowhere else.
  const VarDecl *whileLoopVar(const Stmt *loop) const {
    const auto *ws = dyn_cast_or_null<WhileStmt>(loop);
    if (!ws || !ws->getCond())
      return nullptr;
    std::set<const VarDecl *> candidates;
    struct CondRefs : RecursiveASTVisitor<CondRefs> {
      std::set<const VarDecl *> &out;
      explicit CondRefs(std::set<const VarDecl *> &o) : out(o) {}
      bool VisitDeclRefExpr(DeclRefExpr *ref) {
        if (const auto *vd = dyn_cast<VarDecl>(ref->getDecl()))
          if (vd->hasLocalStorage() && vd->getType()->isIntegerType())
            out.insert(vd);
        return true;
      }
    } condRefs(candidates);
    condRefs.TraverseStmt(const_cast<Expr *>(ws->getCond()));
    const auto *cs = dyn_cast<CompoundStmt>(ws->getBody());
    if (!cs)
      return nullptr;
    const VarDecl *found = nullptr;
    for (const VarDecl *v : candidates) {
      int directSteps = 0;
      for (const Stmt *child : cs->body()) {
        const auto *ex = dyn_cast<Expr>(child);
        if (ex && isPositiveStep(ex, v))
          ++directSteps;
      }
      if (directSteps != 1 || countWritesTo(ws->getBody(), v) != 1)
        continue;
      if (found)
        return nullptr;
      found = v;
    }
    return found;
  }

  // The induction variable of a counted `for (i = 0; ...; i++)` loop whose
  // body does not otherwise modify it: each iteration sees a distinct value,
  // or of a counted while loop as described in whileLoopVar().
  const VarDecl *simpleLoopVar(const Stmt *loop) const {
    const auto *ws = dyn_cast_or_null<WhileStmt>(loop);
    if (ws)
      return whileLoopVar(ws);
    const auto *fs = dyn_cast_or_null<ForStmt>(loop);
    if (!fs)
      return nullptr;
    const VarDecl *v = nullptr;
    if (const auto *ds = dyn_cast_or_null<DeclStmt>(fs->getInit())) {
      for (const Decl *d : ds->decls())
        if (const auto *vd = dyn_cast<VarDecl>(d)) {
          v = vd;
          break;
        }
    } else if (const auto *bo = dyn_cast_or_null<BinaryOperator>(fs->getInit())) {
      if (bo->isAssignmentOp())
        v = declRefVar(bo->getLHS());
    }
    if (!v || !isPositiveStep(fs->getInc(), v))
      return nullptr;
    if (varWrittenIn(fs->getBody(), v))
      return nullptr;
    return v;
  }

  // Finds the array subscript behind a spawn argument: `&arr[i]`,
  // `&arr[i].member`, or a local pointer copy of either.
  const ArraySubscriptExpr *slotSubscriptIn(const Expr *e,
                                            int depth = 0) const {
    if (!e || depth > 4)
      return nullptr;
    e = stripParenCasts(e);
    if (const auto *ref = dyn_cast<DeclRefExpr>(e)) {
      const auto *vd = dyn_cast<VarDecl>(ref->getDecl());
      if (vd && localPointerUnmodified(vd))
        return slotSubscriptIn(vd->getInit(), depth + 1);
      return nullptr;
    }
    if (const auto *uo = dyn_cast<UnaryOperator>(e)) {
      if (uo->getOpcode() == UO_AddrOf || uo->getOpcode() == UO_Deref)
        return slotSubscriptIn(uo->getSubExpr(), depth + 1);
      return nullptr;
    }
    if (const auto *me = dyn_cast<MemberExpr>(e))
      return slotSubscriptIn(me->getBase(), depth + 1);
    if (const auto *ase = dyn_cast<ArraySubscriptExpr>(e))
      return ase;
    return nullptr;
  }

  const VarDecl *localSlotArrayVar(const Expr *arg) const {
    const auto *ase = slotSubscriptIn(arg);
    if (!ase)
      return nullptr;
    const Expr *base = stripParenCasts(ase->getBase());
    const auto *ref = dyn_cast<DeclRefExpr>(base);
    const auto *vd = ref ? dyn_cast<VarDecl>(ref->getDecl()) : nullptr;
    if (!vd || !vd->hasLocalStorage() || !vd->getType()->isArrayType())
      return nullptr;
    return vd;
  }

  // A spawn argument of the form `&arr[i]` (possibly through a local pointer
  // copy or a member of the element) where `i` is the induction variable of a
  // counted enclosing loop hands every spawned thread its own element; an
  // arbitrary index expression (`i % 2`, `i / 2`, ...) may not be injective
  // and is never treated as exclusive.
  bool distinctPerIterationArg(const CallExpr *spawn, const Expr *arg) const {
    const auto *ase = slotSubscriptIn(arg);
    if (!ase)
      return false;
    const Stmt *loop = enclosingLoop(spawn);
    const Expr *idx = ase->getIdx() ? ase->getIdx()->IgnoreParenCasts()
                                    : nullptr;
    if (!loop) {
      // A spawn site outside any loop runs once; a constant element index
      // still denotes one private slot for that single worker.
      Expr::EvalResult r;
      return idx && idx->EvaluateAsInt(r, ctx_) && r.Val.isInt();
    }
    const VarDecl *idxVar = declRefVar(ase->getIdx());
    if (!idxVar)
      return false;
    const VarDecl *loopVar = simpleLoopVar(loop);
    return loopVar != nullptr && loopVar == idxVar;
  }

  // True when a local pointer variable is assigned only at its declaration,
  // so its initializer is the value it carries at every use.
  bool localPointerUnmodified(const VarDecl *vd) const {
    if (!vd || !vd->hasLocalStorage() || isa<ParmVarDecl>(vd) ||
        !vd->getInit())
      return false;
    const auto *fd = dyn_cast_or_null<FunctionDecl>(vd->getDeclContext());
    if (!fd || !fd->getBody())
      return false;
    struct WriteFinder : RecursiveASTVisitor<WriteFinder> {
      const VarDecl *target;
      bool written = false;
      explicit WriteFinder(const VarDecl *v) : target(v) {}
      bool VisitBinaryOperator(BinaryOperator *bo) {
        if (bo->isAssignmentOp()) {
          if (const auto *ref =
                  dyn_cast<DeclRefExpr>(bo->getLHS()->IgnoreParenCasts()))
            if (ref->getDecl() == target)
              written = true;
        }
        return true;
      }
      bool VisitUnaryOperator(UnaryOperator *uo) {
        if (uo->getOpcode() == UO_AddrOf || uo->isIncrementDecrementOp()) {
          if (const auto *ref =
                  dyn_cast<DeclRefExpr>(uo->getSubExpr()->IgnoreParenCasts()))
            if (ref->getDecl() == target)
              written = true;
        }
        return true;
      }
    } finder(vd);
    finder.TraverseStmt(const_cast<Stmt *>(fd->getBody()));
    return !finder.written;
  }

  std::string resolvePointerAlias(const std::string &loc) const {
    std::string cur = loc;
    for (int hops = 0; hops < 4 && !cur.empty(); ++hops) {
      auto it = globalPointerAlias_.find(cur);
      if (it == globalPointerAlias_.end() || it->second == cur)
        break;
      cur = it->second;
    }
    return cur;
  }

  // Records the shared pointee of file-scope pointer objects whose
  // initializer names a shared object, including pointer fields inside
  // aggregate initializers.
  void collectGlobalPointerAliases(const std::string &base, QualType ty,
                                   const Expr *init) {
    if (!init || base.empty())
      return;
    init = init->IgnoreParenImpCasts();
    if (ty->isPointerType()) {
      std::string pointee = pointeeValueLocation(init);
      if (pointee.empty())
        pointee = sharedResultStorage(init);
      if (!pointee.empty() && pointee != base)
        globalPointerAlias_[base] = pointee;
      return;
    }
    const auto *rt = ty->getAs<RecordType>();
    if (!rt)
      return;
    const auto *ile = dyn_cast<InitListExpr>(init);
    if (!ile)
      return;
    const InitListExpr *sem = ile;
    if (!ile->isSemanticForm())
      if (const InitListExpr *sf = ile->getSemanticForm())
        sem = sf;
    if (!sem)
      return;
    unsigned idx = 0;
    for (const FieldDecl *f : rt->getDecl()->fields()) {
      if (idx < sem->getNumInits()) {
        const Expr *child = sem->getInit(idx);
        if (child)
          collectGlobalPointerAliases(base + "." + f->getNameAsString(),
                                      f->getType(), child);
      }
      ++idx;
    }
  }

  // Resolves the value passed to a thread entry into the shared storage it
  // points at, when that can be established from syntax alone.
  std::string pointeeValueLocation(const Expr *e, int depth = 0) const {
    e = stripParenCasts(e);
    if (!e || depth > 6)
      return {};
    if (const auto *uo = dyn_cast<UnaryOperator>(e)) {
      if (uo->getOpcode() == UO_AddrOf)
        return addressableLocation(uo->getSubExpr());
    }
    if (const auto *ref = dyn_cast<DeclRefExpr>(e)) {
      const auto *vd = dyn_cast<VarDecl>(ref->getDecl());
      if (isSharedObject(vd)) {
        std::string loc = vd->getNameAsString();
        auto at = globalPointerAlias_.find(loc);
        if (at != globalPointerAlias_.end())
          return at->second;
        if (vd->getType()->isArrayType())
          return appendSubscript(loc);
        return loc;
      }
      // A local pointer copy (`int *q = &g`) denotes the same shared storage
      // as its initializer when it is never reassigned.
      if (vd && localPointerUnmodified(vd))
        return pointeeValueLocation(vd->getInit(), depth + 1);
      return {};
    }
    if (const auto *me = dyn_cast<MemberExpr>(e)) {
      std::string base = pointeeValueLocation(me->getBase(), depth + 1);
      if (base.empty())
        return {};
      if (const auto *fld = dyn_cast<FieldDecl>(me->getMemberDecl()))
        return base + "." + fld->getNameAsString();
      return base;
    }
    return {};
  }

  // Resolves the storage designated by the operand of a unary '&'. Only a
  // file-scope object, its member/element, or a dereference that resolves to
  // such an object counts as shared; the address of a local object stays
  // local and unknown provenance is never promoted to a shared location.
  std::string addressableLocation(const Expr *e) const {
    e = stripParenCasts(e);
    if (!e)
      return {};
    if (const auto *ref = dyn_cast<DeclRefExpr>(e)) {
      const auto *vd = dyn_cast<VarDecl>(ref->getDecl());
      if (!isSharedObject(vd))
        return {};
      return vd->getNameAsString();
    }
    if (const auto *me = dyn_cast<MemberExpr>(e)) {
      std::string base = addressableLocation(me->getBase());
      if (base.empty())
        return {};
      if (const auto *fld = dyn_cast<FieldDecl>(me->getMemberDecl()))
        return base + "." + fld->getNameAsString();
      return base;
    }
    if (const auto *ase = dyn_cast<ArraySubscriptExpr>(e)) {
      std::string base = resolvePointerAlias(sharedLocation(ase->getBase()));
      if (base.empty())
        base = addressableLocation(ase->getBase());
      return subscriptLocation(base, ase->getIdx());
    }
    if (const auto *uo = dyn_cast<UnaryOperator>(e)) {
      if (uo->getOpcode() == UO_Deref)
        return sharedLocation(uo->getSubExpr());
    }
    return {};
  }

  // Returns the shared storage aliased by the result of an external call
  // that is classified as returning or exposing shared mutable storage.
  std::string sharedResultStorage(const Expr *e) const {
    e = stripParenCasts(e);
    if (!e)
      return {};
    const auto *call = dyn_cast<CallExpr>(e);
    if (!call)
      return {};
    const FunctionDecl *fd = call->getDirectCallee();
    if (!fd)
      return {};
    const ExternalClass cls = classifyExternal(fd->getNameAsString());
    if ((cls.safety == ExternalThreadSafety::kSharedStorage ||
         cls.safety == ExternalThreadSafety::kSharedGlobalState) &&
        cls.sharedStorage && *cls.sharedStorage)
      return cls.sharedStorage;
    return {};
  }

  std::string sharedLocation(const Expr *e) const {
    e = stripParenCasts(e);
    if (!e)
      return {};
    if (const auto *call = dyn_cast<CallExpr>(e)) {
      (void)call;
      return sharedResultStorage(e);
    }
    if (const auto *ref = dyn_cast<DeclRefExpr>(e)) {
      const auto *vd = dyn_cast<VarDecl>(ref->getDecl());
      if (!vd)
        return {};
      auto at = localAlias_.find(vd);
      if (at != localAlias_.end())
        return at->second;
      if (isSharedObject(vd))
        return vd->getNameAsString();
      return {};
    }
    if (const auto *me = dyn_cast<MemberExpr>(e)) {
      std::string base = sharedLocation(me->getBase());
      if (base.empty())
        return {};
      if (me->isArrow())
        base = resolvePointerAlias(base);
      if (const auto *fld = dyn_cast<FieldDecl>(me->getMemberDecl()))
        return base + "." + fld->getNameAsString();
      return base;
    }
    if (const auto *ase = dyn_cast<ArraySubscriptExpr>(e)) {
      return subscriptLocation(
          resolvePointerAlias(sharedLocation(ase->getBase())), ase->getIdx());
    }
    if (const auto *uo = dyn_cast<UnaryOperator>(e)) {
      if (uo->getOpcode() == UO_Deref)
        return resolvePointerAlias(sharedLocation(uo->getSubExpr()));
      if (uo->getOpcode() == UO_AddrOf)
        return addressableLocation(uo->getSubExpr());
    }
    return {};
  }

  std::string mutexNameOf(const Expr *e) const {
    if (!e)
      return {};
    const Expr *inner = stripParenCasts(e);
    if (const auto *uo = dyn_cast<UnaryOperator>(inner)) {
      if (uo->getOpcode() == UO_AddrOf)
        inner = stripParenCasts(uo->getSubExpr());
    }
    if (const auto *ref = dyn_cast<DeclRefExpr>(inner)) {
      const auto *vd = dyn_cast<VarDecl>(ref->getDecl());
      if (vd)
        return vd->getNameAsString();
    }
    // A member (`&s1.m`), array element (`&arr[i]`) or dereference names a
    // distinct mutex object; keep its printed spelling instead of collapsing
    // every such argument onto one generic lock name.
    std::string text;
    llvm::raw_string_ostream os(text);
    inner->printPretty(os, nullptr, PrintingPolicy(ctx_.getLangOpts()));
    os.flush();
    text.erase(std::remove_if(text.begin(), text.end(),
                              [](char c) { return c == ' ' || c == '\t'; }),
               text.end());
    return !text.empty() ? text : std::string("mutex");
  }

  // The lowered guard constructor call, if `e` is one.
  const CallExpr *asGuardCtor(const Expr *e) const {
    e = stripParenCasts(e);
    const auto *call = e ? dyn_cast<CallExpr>(e) : nullptr;
    if (!call || !call->getDirectCallee() || call->getNumArgs() < 1)
      return nullptr;
    if (!isGuardAcquireCall(call->getDirectCallee()->getNameAsString()))
      return nullptr;
    return call;
  }

  // Resolves a lowered guard drop/unlock argument (`&g`) back to the mutex
  // name its constructor locked.
  std::string guardMutexName(const Expr *arg) const {
    const Expr *e = stripParenCasts(arg);
    if (const auto *uo = e ? dyn_cast<UnaryOperator>(e) : nullptr)
      if (uo->getOpcode() == UO_AddrOf)
        e = stripParenCasts(uo->getSubExpr());
    if (const auto *ref = e ? dyn_cast<DeclRefExpr>(e) : nullptr)
      if (const auto *vd = dyn_cast<VarDecl>(ref->getDecl())) {
        auto it = guardMutex_.find(vd);
        if (it != guardMutex_.end())
          return it->second;
      }
    return mutexNameOf(arg);
  }

  void recordAccess(const std::string &loc, bool write, bool atomic,
                    SourceLocation srcLoc) {
    if (loc.empty())
      return;
    AccessEvent ev;
    ev.entry = entryName_;
    ev.location = loc;
    ev.write = write;
    ev.atomic = atomic;
    ev.host = hostMode_;
    ev.beforeSpawn = hostMode_ && !hostSpawnSeen_;
    ev.afterJoin = hostMode_ && hostJoined_;
    ev.locks = locks_;
    ev.loc = srcLoc;
    // A per-iteration array element handed uniquely to this thread is
    // exclusive only for that single element: its own members (`slots[i].x`)
    // inherit the slot, a further subscript (`s[1]`, `slots[i][...]`) reaches
    // a neighbouring element and does not. finalize() still verifies that
    // nothing else can touch the array while the thread is live.
    if (!privateArgBase_.empty() &&
        (loc == privateArgBase_ ||
         (loc.size() > privateArgBase_.size() &&
          loc.compare(0, privateArgBase_.size(), privateArgBase_) == 0 &&
          loc[privateArgBase_.size()] == '.')))
      ev.slotBase = privateArgBase_;
    events_.push_back(ev);
    // Enforce guarded_by annotations regardless of which mutex is held.
    auto git = annot_.guardedBy.find(loc);
    if (git == annot_.guardedBy.end()) {
      std::string root = loc.substr(0, loc.find_first_of(".&["));
      git = annot_.guardedBy.find(root);
    }
    if (!hostMode_ && git != annot_.guardedBy.end() &&
        !locks_.count(git->second)) {
      lockDiag(srcLoc, "guarded:" + entryName_ + ":" + loc + ":" + git->second,
               "access to guarded location '" + loc +
                   "' outside protected region: mutex '" + git->second +
                   "' is required by the thread-safety annotation");
    }
  }

  void recordLocation(const Expr *locExpr, bool write, SourceLocation loc) {
    std::string name = sharedLocation(locExpr);
    if (name.empty())
      return;
    bool atomic = locationIsAtomic(name);
    recordAccess(name, write, atomic, loc);
  }

  void walkExpr(const Expr *e) {
    if (!e)
      return;
    e = e->IgnoreParens();
    if (const auto *ce = dyn_cast<CastExpr>(e)) {
      walkExpr(ce->getSubExpr());
      return;
    }
    if (const auto *ae = dyn_cast<AtomicExpr>(e)) {
      const Expr *ptr = ae->getPtr();
      const Expr *target = ptr;
      if (const auto *uo = dyn_cast<UnaryOperator>(ptr->IgnoreParenImpCasts()))
        if (uo->getOpcode() == UO_AddrOf)
          target = uo->getSubExpr();
      std::string loc = sharedLocation(target);
      auto op = ae->getOp();
      const llvm::StringRef opName = ae->getOpAsString();
      // Read-modify-write builtins (exchange / compare-exchange / fetch-*)
      // are both a load and a store; acquire and acq_rel are valid for them.
      const bool isRmw =
          opName.contains("exchange") || opName.contains("fetch_");
      const bool isLoad = !isRmw && opName.contains("load");
      const bool isStore = !isRmw && opName.contains("store");
      if (!loc.empty())
        recordAccess(loc, !isLoad, true, ae->getBeginLoc());
      if (!hostMode_ && ae->getNumSubExprs() > 1 &&
          op != AtomicExpr::AO__c11_atomic_init) {
        int value = -1;
        if (const Expr *order = ae->getOrder()) {
          Expr::EvalResult r;
          if (order->EvaluateAsInt(r, ctx_) && r.Val.isInt())
            value = static_cast<int>(r.Val.getInt().getZExtValue());
          else if (const auto *ref = dyn_cast<DeclRefExpr>(order))
            if (const auto *ed = dyn_cast<EnumConstantDecl>(ref->getDecl()))
              value = memoryOrderValue(ed->getName());
        }
        if (value >= 0 && value <= 5) {
          if (isLoad && (value == 3 || value == 4))
            atomicDiag(ae->getBeginLoc(),
                       "memory order diagnostic: atomic load uses " +
                           std::string(memoryOrderName(value)) +
                           "; a load cannot have release semantics");
          else if (isStore && (value == 1 || value == 2 || value == 4))
            atomicDiag(ae->getBeginLoc(),
                       "memory order diagnostic: atomic store/RMW uses " +
                           std::string(memoryOrderName(value)) +
                           "; a store cannot have acquire semantics");
          else if (isRmw && value == 1)
            atomicDiag(ae->getBeginLoc(),
                       "memory order diagnostic: atomic read-modify-write "
                       "uses memory_order_consume; an RMW cannot have "
                       "consume semantics");
        }
      }
      return;
    }
    if (const auto *call = dyn_cast<CallExpr>(e)) {
      walkCall(call);
      return;
    }
    if (const auto *uo = dyn_cast<UnaryOperator>(e)) {
      if (uo->getOpcode() == UO_AddrOf) {
        // Computing an address is not itself an access to the object.
        return;
      }
      if (uo->getOpcode() == UO_Deref) {
        recordLocation(e, false, e->getExprLoc());
        walkExpr(uo->getSubExpr());
        return;
      }
      if (uo->getOpcode() == UO_PreInc || uo->getOpcode() == UO_PostInc ||
          uo->getOpcode() == UO_PreDec || uo->getOpcode() == UO_PostDec) {
        bool atomic = locationIsAtomic(sharedLocation(uo->getSubExpr()));
        if (!sharedLocation(uo->getSubExpr()).empty()) {
          recordAccess(sharedLocation(uo->getSubExpr()), true, atomic,
                       uo->getBeginLoc());
          if (!atomic)
            recordAccess(sharedLocation(uo->getSubExpr()), false, atomic,
                         uo->getBeginLoc());
        }
        walkExpr(uo->getSubExpr());
        return;
      }
      walkExpr(uo->getSubExpr());
      return;
    }
    if (const auto *bo = dyn_cast<BinaryOperator>(e)) {
      if (bo->isAssignmentOp()) {
        const Expr *lhs = bo->getLHS()->IgnoreParenCasts();
        if (const auto *ref = dyn_cast<DeclRefExpr>(lhs)) {
          if (const auto *vd = dyn_cast<VarDecl>(ref->getDecl())) {
            if (vd->getType()->isPointerType() && !vd->isFileVarDecl()) {
              std::string root = sharedLocation(bo->getRHS());
              if (!root.empty())
                localAlias_[vd] = root;
              else
                localAlias_.erase(vd);
            }
          }
        }
        std::string loc = sharedLocation(lhs);
        if (!loc.empty()) {
          bool atomic = locationIsAtomic(loc);
          recordAccess(loc, true, atomic, lhs->getExprLoc());
          if (bo->getOpcode() != BO_Assign)
            recordAccess(loc, false, atomic, lhs->getExprLoc());
        } else {
          walkExpr(lhs);
        }
        walkExpr(bo->getRHS());
        return;
      }
      walkExpr(bo->getLHS());
      walkExpr(bo->getRHS());
      return;
    }
    if (const auto *me = dyn_cast<MemberExpr>(e)) {
      recordLocation(e, false, e->getExprLoc());
      walkExpr(me->getBase());
      return;
    }
    if (const auto *ase = dyn_cast<ArraySubscriptExpr>(e)) {
      recordLocation(e, false, e->getExprLoc());
      walkExpr(ase->getBase());
      walkExpr(ase->getIdx());
      return;
    }
    if (const auto *ref = dyn_cast<DeclRefExpr>(e)) {
      recordLocation(e, false, e->getExprLoc());
      return;
    }
    if (const auto *co = dyn_cast<ConditionalOperator>(e)) {
      walkExpr(co->getCond());
      walkExpr(co->getTrueExpr());
      walkExpr(co->getFalseExpr());
      return;
    }
    for (const Stmt *child : e->children())
      if (const auto *ex = dyn_cast<Expr>(child))
        walkExpr(ex);
  }

  bool isAtomicCallName(const std::string &n) const {
    return n.rfind("atomic_", 0) == 0 || n.rfind("__c11_atomic_", 0) == 0 ||
           n.rfind("__atomic_", 0) == 0;
  }

  void checkMemoryOrder(const CallExpr *call, const std::string &name,
                        bool isLoad, bool isStore, bool isRmw) {
    if (name.find("_explicit") == std::string::npos)
      return;
    int orderIdx = -1;
    if (name.find("atomic_load") != std::string::npos)
      orderIdx = 1;
    else if (name.find("atomic_store") != std::string::npos)
      orderIdx = 2;
    else if (name.find("compare_exchange") != std::string::npos)
      orderIdx = 3;
    else
      orderIdx = 2;
    if (orderIdx < 0 ||
        static_cast<unsigned>(orderIdx) >= call->getNumArgs())
      return;
    const Expr *ord = call->getArg(orderIdx)->IgnoreParenImpCasts();
    int value = -1;
    if (const auto *ref = dyn_cast<DeclRefExpr>(ord)) {
      const auto *ed = dyn_cast<EnumConstantDecl>(ref->getDecl());
      if (ed)
        value = memoryOrderValue(ed->getName());
    }
    if (value < 0) {
      if (const auto *il = dyn_cast<IntegerLiteral>(ord))
        value = static_cast<int>(il->getValue().getZExtValue());
    }
    if (value < 0 || value > 5) {
      atomicDiag(call->getBeginLoc(),
                 "invalid memory order for '" + name + "'; expected a "
                 "memory_order_* constant");
      return;
    }
    if (isLoad && (value == 3 || value == 4)) {
      atomicDiag(call->getBeginLoc(),
                 "memory order diagnostic: '" + name +
                     "' is a load but uses " + memoryOrderName(value) +
                     "; a load cannot have release semantics");
    } else if (isStore && (value == 1 || value == 2 || value == 4)) {
      atomicDiag(call->getBeginLoc(),
                 "memory order diagnostic: '" + name +
                     "' is a store but uses " + memoryOrderName(value) +
                     "; a store cannot have acquire semantics");
    } else if (isRmw && value == 1) {
      atomicDiag(call->getBeginLoc(),
                 "memory order diagnostic: '" + name +
                     "' is a read-modify-write but uses " +
                     memoryOrderName(value) +
                     "; an RMW cannot have consume semantics");
    }
  }

  bool tryLockMutex(const Expr *e, std::string &mutex) const {
    e = stripParenCasts(e);
    const auto *call = dyn_cast<CallExpr>(e);
    if (!call)
      return false;
    const FunctionDecl *fd = call->getDirectCallee();
    if (!fd || !isTryLockCall(fd->getNameAsString()))
      return false;
    if (call->getNumArgs() < 1)
      return false;
    mutex = mutexNameOf(call->getArg(0));
    return !mutex.empty();
  }

  bool detectTryLockCondition(const Expr *cond, std::string &mutex,
                              bool &successOnTrue) const {
    cond = stripParenCasts(cond);
    if (!cond)
      return false;
    if (const auto *uo = dyn_cast<UnaryOperator>(cond)) {
      if (uo->getOpcode() == UO_LNot &&
          tryLockMutex(uo->getSubExpr(), mutex)) {
        // trylock returns 0 on success, so !trylock is true exactly when
        // the lock was acquired.
        successOnTrue = true;
        return true;
      }
      return false;
    }
    if (const auto *bo = dyn_cast<BinaryOperator>(cond)) {
      const auto op = bo->getOpcode();
      if (op == BO_EQ || op == BO_NE) {
        auto isZero = [&](const Expr *e) {
          e = stripParenCasts(e);
          if (const auto *il = dyn_cast<IntegerLiteral>(e))
            return il->getValue() == 0;
          return false;
        };
        if (isZero(bo->getRHS()) && tryLockMutex(bo->getLHS(), mutex)) {
          successOnTrue = op == BO_EQ;
          return true;
        }
        if (isZero(bo->getLHS()) && tryLockMutex(bo->getRHS(), mutex)) {
          successOnTrue = op == BO_EQ;
          return true;
        }
      }
      return false;
    }
    if (tryLockMutex(cond, mutex)) {
      successOnTrue = false;
      return true;
    }
    return false;
  }

  void walkCall(const CallExpr *call) {
    const FunctionDecl *fd = call->getDirectCallee();
    if (!fd) {
      const bool hostActive = hostMode_ && hostSpawnSeen_ && !hostJoined_;
      if (!hostMode_ || hostActive) {
        const std::string who =
            hostMode_ ? "host function" : "thread function";
        if (strict_) {
          emit(call->getBeginLoc(), DiagLevel::Error, "CPLUS-RACE",
               "indirect call in " + who + " '" + entryName_ +
                   "' has no resolvable direct callee; STRICT cannot "
                   "establish data-race freedom for its effects");
        } else {
          note("NOT ESTABLISHED: indirect call in " + who + " '" + entryName_ +
               "' has no resolvable direct callee; cannot establish data-race "
               "freedom");
        }
      }
      for (const Expr *arg : call->arguments())
        walkExpr(arg);
      return;
    }
    const std::string name = fd->getNameAsString();
    if (!name.empty() && !funcs_.count(name)) {
      auto xt = xtuLockEffects().find(name);
      if (xt != xtuLockEffects().end()) {
        for (int slot : xt->second.first) {
          if (slot >= 0 && slot < (int)call->getNumArgs()) {
            std::string m = mutexNameOf(call->getArg((unsigned)slot));
            if (!m.empty())
              locks_.insert(m);
          }
        }
        for (int slot : xt->second.second) {
          if (slot >= 0 && slot < (int)call->getNumArgs()) {
            std::string m = mutexNameOf(call->getArg((unsigned)slot));
            if (!m.empty())
              locks_.erase(m);
          }
        }
        for (const Expr *arg : call->arguments())
          walkExpr(arg);
        return;
      }
    }
    if (isLockCall(name) && call->getNumArgs() >= 1) {
      locks_.insert(mutexNameOf(call->getArg(0)));
      return;
    }
    if (isUnlockCall(name) && call->getNumArgs() >= 1) {
      locks_.erase(mutexNameOf(call->getArg(0)));
      return;
    }
    if (isGuardAcquireCall(name) && call->getNumArgs() >= 1) {
      locks_.insert(mutexNameOf(call->getArg(0)));
      return;
    }
    if (isGuardReleaseCall(name) && call->getNumArgs() >= 1) {
      const std::string m = guardMutexName(call->getArg(0));
      if (!m.empty())
        locks_.erase(m);
      return;
    }
    if (isTryLockCall(name)) {
      // A try-lock only holds on success; the surrounding if-statement
      // decides which branch runs with the lock held.
      for (const Expr *arg : call->arguments())
        walkExpr(arg);
      return;
    }
    if (isAtomicCallName(name)) {
      const bool isRmw = name.find("exchange") != std::string::npos ||
                         name.find("fetch_") != std::string::npos;
      const bool isLoad =
          !isRmw && name.find("load") != std::string::npos;
      const bool isStore =
          !isRmw && (name.find("store") != std::string::npos ||
                     name.find("init") != std::string::npos);
      if (call->getNumArgs() >= 1) {
        const Expr *arg0 = call->getArg(0);
        const Expr *target = arg0;
        if (const auto *uo =
                dyn_cast<UnaryOperator>(arg0->IgnoreParenImpCasts()))
          if (uo->getOpcode() == UO_AddrOf)
            target = uo->getSubExpr();
        std::string loc = sharedLocation(target);
        if (!loc.empty())
          recordAccess(loc, !isLoad, true, call->getBeginLoc());
      }
      if (!hostMode_)
        checkMemoryOrder(call, name, isLoad, isStore, isRmw);
      for (unsigned i = 1; i < call->getNumArgs(); ++i)
        walkExpr(call->getArg(i));
      return;
    }
    auto rit = annot_.requiresLock.find(name);
    if (!hostMode_ && rit != annot_.requiresLock.end()) {
      for (const auto &m : rit->second) {
        if (!locks_.count(m))
          lockDiag(call->getBeginLoc(),
                   "requires:" + entryName_ + ":" + name + ":" + m,
                   "call to '" + name + "' from thread function '" +
                       entryName_ + "' without required lock '" + m + "'");
      }
    }
    // Externals (no body in this TU) are judged by their explicit
    // thread-safety classification rather than by name membership alone.
    auto extFit = funcs_.find(name);
    if (extFit == funcs_.end() && !name.empty()) {
      const ExternalClass cls = classifyExternal(name);
      const bool hostActive = hostMode_ && hostSpawnSeen_ && !hostJoined_;
      const bool live = !hostMode_ || hostActive;
      const std::string who =
          hostMode_ ? "host function" : "thread function";
      if (cls.safety == ExternalThreadSafety::kSharedStorage ||
          cls.safety == ExternalThreadSafety::kSharedGlobalState) {
        if (cls.sharedStorage && *cls.sharedStorage) {
          recordAccess(cls.sharedStorage, cls.writesShared, false,
                       call->getBeginLoc());
          if (live && locks_.empty())
            raceDiag(call->getBeginLoc(),
                     "external-shared:" + entryName_ + ":" + name + ":" +
                         cls.sharedStorage,
                     "call to '" + name + "' in " + who + " '" + entryName_ +
                         "' accesses " +
                         (cls.safety == ExternalThreadSafety::kSharedStorage
                              ? "shared static storage '"
                              : "shared global state '") +
                         cls.sharedStorage + "' without synchronization; " +
                         (cls.reason ? cls.reason : "not thread-safe") +
                         "; possible data race");
        }
      } else if (cls.safety == ExternalThreadSafety::kUnknown && live) {
        if (strict_) {
          emit(call->getBeginLoc(), DiagLevel::Error, "CPLUS-RACE",
               "function '" + name + "' called from " + who + " '" +
                   entryName_ +
                   "' has no body in this translation unit and no classified "
                   "thread-safety effect; STRICT cannot establish data-race "
                   "freedom for its effects");
        } else {
          note("NOT ESTABLISHED: external call '" + name + "' in " + who +
               " '" + entryName_ +
               "' has no body or classified thread-safety effect; cannot "
               "establish data-race freedom");
        }
      }
    }
    // Same-TU callee: continue with the caller's lockset so a lock taken in a
    // helper protects accesses after the call and inside the callee. Bind
    // pointer parameters to the shared location passed at the call site.
    if (!name.empty() && depth_ < 8) {
      auto fit = funcs_.find(name);
      if (fit != funcs_.end() && !active_.count(fit->second)) {
        const FunctionDecl *callee = fit->second;
        active_.insert(callee);
        auto savedAlias = localAlias_;
        localAlias_.clear();
        const unsigned args = call->getNumArgs();
        for (unsigned i = 0; i < callee->param_size() && i < args; ++i) {
          const ParmVarDecl *param = callee->getParamDecl(i);
          if (!param || !param->getType()->isPointerType())
            continue;
          const Expr *arg = call->getArg(i);
          std::string loc = sharedLocation(arg);
          if (loc.empty())
            loc = sharedResultStorage(arg);
          if (!loc.empty())
            localAlias_[param] = loc;
        }
        ++depth_;
        walkStmt(callee->getBody());
        --depth_;
        localAlias_ = savedAlias;
        active_.erase(callee);
      }
    }
    for (const Expr *arg : call->arguments())
      walkExpr(arg);
    if (hostMode_ && (name == "pthread_create" || name == "thrd_create")) {
      hostSpawnSeen_ = true;
      // A new spawn starts another live phase: host accesses after the
      // previous join are no longer post-join for the newly spawned thread.
      hostJoined_ = false;
    }
    if (hostMode_ && name == "pthread_join")
      hostJoined_ = true;
  }

  // Returns true when the statement definitely leaves the function.
  bool walkStmt(const Stmt *s) {
    if (!s)
      return false;
    if (const auto *cs = dyn_cast<CompoundStmt>(s)) {
      for (const Stmt *child : cs->body()) {
        if (walkStmt(child))
          return true;
      }
      return false;
    }
    if (const auto *ds = dyn_cast<DeclStmt>(s)) {
      for (const Decl *d : ds->decls()) {
        const auto *vd = dyn_cast<VarDecl>(d);
        if (!vd)
          continue;
        if (vd->getInit()) {
          if (vd->getType()->isPointerType() && !vd->isFileVarDecl()) {
            std::string root = sharedLocation(vd->getInit());
            if (!root.empty())
              localAlias_[vd] = root;
          }
          if (const CallExpr *gc = asGuardCtor(vd->getInit()))
            guardMutex_[vd] = mutexNameOf(gc->getArg(0));
          walkExpr(vd->getInit());
        }
      }
      return false;
    }
    if (const auto *ret = dyn_cast<ReturnStmt>(s)) {
      if (ret->getRetValue())
        walkExpr(ret->getRetValue());
      return true;
    }
    if (const auto *ifs = dyn_cast<IfStmt>(s)) {
      std::string tryMutex;
      bool trySuccessOnTrue = false;
      const bool condIsTryLock =
          detectTryLockCondition(ifs->getCond(), tryMutex, trySuccessOnTrue);
      walkExpr(ifs->getCond());
      auto preLocks = locks_;
      auto preAlias = localAlias_;
      if (condIsTryLock && trySuccessOnTrue)
        locks_.insert(tryMutex);
      bool thenRet = ifs->getThen() ? walkStmt(ifs->getThen()) : false;
      auto thenLocks = locks_;
      auto thenAlias = localAlias_;
      locks_ = preLocks;
      localAlias_ = preAlias;
      if (condIsTryLock && !trySuccessOnTrue)
        locks_.insert(tryMutex);
      bool elseRet = ifs->getElse() ? walkStmt(ifs->getElse()) : false;
      auto elseLocks = locks_;
      auto elseAlias = localAlias_;
      if (thenRet && elseRet) {
        locks_ = thenLocks;
        localAlias_ = thenAlias;
        return true;
      }
      if (thenRet) {
        locks_ = elseLocks;
        localAlias_ = elseAlias;
        return false;
      }
      if (elseRet) {
        locks_ = thenLocks;
        localAlias_ = thenAlias;
        return false;
      }
      std::set<std::string> inter;
      for (const auto &l : thenLocks)
        if (elseLocks.count(l))
          inter.insert(l);
      locks_ = inter;
      localAlias_ = preAlias;
      return false;
    }
    if (const auto *lo = dyn_cast<ForStmt>(s)) {
      if (lo->getInit())
        walkStmt(lo->getInit());
      if (lo->getCond())
        walkExpr(lo->getCond());
      if (lo->getBody())
        walkStmt(lo->getBody());
      return false;
    }
    if (const auto *wh = dyn_cast<WhileStmt>(s)) {
      walkExpr(wh->getCond());
      if (wh->getBody())
        walkStmt(wh->getBody());
      return false;
    }
    if (const auto *dos = dyn_cast<DoStmt>(s)) {
      if (dos->getBody())
        walkStmt(dos->getBody());
      walkExpr(dos->getCond());
      return false;
    }
    if (const auto *sw = dyn_cast<SwitchStmt>(s)) {
      walkExpr(sw->getCond());
      if (const Stmt *body = sw->getBody())
        walkStmt(body);
      return false;
    }
    if (const auto *ex = dyn_cast<Expr>(s)) {
      walkExpr(ex);
      return false;
    }
    for (const Stmt *child : s->children())
      if (const auto *ex = dyn_cast<Expr>(child))
        walkExpr(ex);
    return false;
  }

  void analyzeEntry(const std::string &name, FunctionDecl *fd) {
    entryName_ = name;
    locks_.clear();
    localAlias_.clear();
    guardMutex_.clear();
    privateArgBase_.clear();
    active_.clear();
    hostMode_ = false;
    depth_ = 0;
    auto ait = entryArgCandidates_.find(name);
    if (ait != entryArgCandidates_.end() && ait->second.size() == 1 &&
        !entryArgUnknown_.count(name) && fd->param_size() >= 1) {
      const ParmVarDecl *p0 = fd->getParamDecl(0);
      if (p0 && p0->getType()->isPointerType()) {
        const std::string &argLoc = *ait->second.begin();
        localAlias_[p0] = argLoc;
        auto dit = entryArgDistinct_.find(name);
        auto sit = entrySpawnSites_.find(name);
        auto dsit = entryDistinctSites_.find(name);
        if (dit != entryArgDistinct_.end() && dit->second.count(argLoc) &&
            sit != entrySpawnSites_.end() && sit->second.size() == 1 &&
            dsit != entryDistinctSites_.end() && dsit->second.size() == 1) {
          auto oit = spawnOwner_.find(*sit->second.begin());
          if (oit != spawnOwner_.end() &&
              isSingleThreadedLauncher(oit->second))
            privateArgBase_ = argLoc;
        }
      }
    }
    active_.insert(fd);
    walkStmt(fd->getBody());
    note("NOT ESTABLISHED: full data-race freedom for thread function '" +
         name + "' is not established; only conflicting unsynchronized "
         "accesses to known shared locations are reported (DETECTED)");
  }

  void analyzeHost(const std::string &name, FunctionDecl *fd) {
    entryName_ = name;
    locks_.clear();
    localAlias_.clear();
    guardMutex_.clear();
    privateArgBase_.clear();
    active_.clear();
    hostMode_ = true;
    hostSpawnSeen_ = false;
    hostJoined_ = false;
    depth_ = 0;
    active_.insert(fd);
    walkStmt(fd->getBody());
    hostMode_ = false;
    hostSpawnSeen_ = false;
    hostJoined_ = false;
  }

  static std::string arrayRootOf(const std::string &loc) {
    size_t b = loc.find('[');
    if (b == std::string::npos)
      return {};
    size_t d = loc.find('.');
    size_t end = (d != std::string::npos && d < b) ? d : b;
    return loc.substr(0, end);
  }

  // True when a live event outside the thread's own slot alias could reach
  // the same array elements (for example a direct `slots[0]` write by the
  // host between spawn and join, or a second slot alias over the same array).
  bool slotAliasedElsewhere(const std::string &loc,
                            const std::string &slotBase) const {
    const std::string root = arrayRootOf(slotBase);
    if (root.empty())
      return true;
    for (const auto &ev : events_) {
      if (ev.host && (ev.beforeSpawn || ev.afterJoin))
        continue;
      if (ev.slotBase == slotBase)
        continue;
      // A live host access on the same symbolic location (for example the
      // same loop index expression) aliases the slot just as a different
      // spelling of the element would.
      if (ev.location == loc || arrayRootOf(ev.location) == root)
        return true;
    }
    return false;
  }

  void finalize() {
    // Group events by location.
    std::map<std::string, std::vector<const AccessEvent *>> byLoc;
    for (const auto &ev : events_)
      byLoc[ev.location].push_back(&ev);

    for (const auto &kv : byLoc) {
      const std::string &loc = kv.first;
      bool hasThreadAccess = false;
      for (const AccessEvent *ev : kv.second)
        if (!ev->host) {
          hasThreadAccess = true;
          break;
        }
      if (!hasThreadAccess)
        continue;
      // A per-iteration slot element is exclusive only when every thread
      // access goes through that slot and no other live event in the program
      // can alias the same array.
      std::string slotBase;
      std::string slotEntry;
      bool slotPrivate = true;
      for (const AccessEvent *ev : kv.second) {
        if (ev->host)
          continue;
        if (ev->slotBase.empty()) {
          slotPrivate = false;
          break;
        }
        if (!slotEntry.empty() && slotEntry != ev->entry) {
          slotPrivate = false;
          break;
        }
        slotEntry = ev->entry;
        slotBase = ev->slotBase;
      }
      if (slotPrivate && slotBase.empty())
        slotPrivate = false;
      if (slotPrivate && !slotAliasedElsewhere(loc, slotBase))
        continue;
      bool hasWrite = false, hasRead = false, hasPlain = false, hasAtomic = false;
      std::map<std::string, std::vector<std::set<std::string>>> protectedLocks;
      for (const AccessEvent *ev : kv.second) {
        if (ev->host && (ev->beforeSpawn || ev->afterJoin))
          continue;
        if (ev->atomic) {
          hasAtomic = true;
          continue;
        }
        hasPlain = true;
        if (ev->write)
          hasWrite = true;
        else
          hasRead = true;
        if (ev->locks.empty()) {
          if (ev->write) {
            const std::string who =
                ev->host ? "host function '" : "thread function '";
            raceDiag(ev->loc, "unprotected-write:" + loc + ":" + ev->entry,
                     "unsynchronized write to shared location '" + loc +
                         "' in " + who + ev->entry +
                         "' while no mutex is held; possible data race");
          }
        } else {
          protectedLocks[ev->entry].push_back(ev->locks);
        }
      }
      // Unsynchronized reads only matter if some thread writes the location.
      bool hasThreadWrite = false;
      for (const AccessEvent *ev : kv.second)
        if (!ev->host && ev->write && !ev->atomic)
          hasThreadWrite = true;
      if (hasRead && hasWrite) {
        for (const AccessEvent *ev : kv.second) {
          if (ev->atomic || ev->write || !ev->locks.empty())
            continue;
          if (ev->host &&
              (!hasThreadWrite || ev->beforeSpawn || ev->afterJoin))
            continue;
          const std::string who =
              ev->host ? "host function '" : "thread function '";
          raceDiag(ev->loc, "unprotected-read:" + loc + ":" + ev->entry,
                   "unsynchronized read of shared location '" + loc +
                       "' in " + who + ev->entry +
                       "' concurrent with a write while no mutex is held; "
                       "possible data race");
        }
      }
      if (hasPlain && hasAtomic) {
        auto it = kv.second.front();
        raceDiag(it->loc, "mixed-atomic:" + loc,
                 "shared location '" + loc +
                     "' is accessed both atomically and non-atomically across "
                     "threads");
      }
      // Protecting the same location with disjoint mutex sets is an
      // inconsistent-protection race, whether the sets come from different
      // thread entries or from different paths inside one entry.
      std::vector<std::set<std::string>> allLocks;
      for (const auto &e : protectedLocks)
        for (const auto &ls : e.second)
          allLocks.push_back(ls);
      if (allLocks.size() >= 2) {
        bool disjoint = false;
        for (size_t i = 0; i < allLocks.size() && !disjoint; ++i)
          for (size_t j = i + 1; j < allLocks.size() && !disjoint; ++j) {
            bool overlap = false;
            for (const auto &m : allLocks[i])
              if (allLocks[j].count(m))
                overlap = true;
            if (!overlap && !allLocks[i].empty() && !allLocks[j].empty())
              disjoint = true;
          }
        if (disjoint) {
          const AccessEvent *ev = kv.second.front();
          raceDiag(ev->loc, "lock-mismatch:" + loc,
                   "inconsistent mutex protection for shared location '" + loc +
                       "': accesses hold disjoint mutex sets");
        }
      }
    }
  }

};

} // namespace

void runConcurrencyAnalysis(ASTContext &ctx, const std::string &filename,
                            DiagnosticEngine &diags, bool strict) {
  RaceAnalyzer analyzer(ctx, filename, diags, strict);
  analyzer.run();
}

} // namespace cplus
