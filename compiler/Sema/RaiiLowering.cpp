//===- RaiiLowering.cpp - C+ deterministic cleanup lowering -----*- C++ -*-===//

#include "Sema/RaiiLowering.h"

#include "Sema/CPlusLexer.h"

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace cplus {

namespace {

constexpr size_t kNPos = static_cast<size_t>(-1);
const char *kOwnPrefix = "/*cplus$own:";
const char *kMemPrefix = "/*cplus$mem:";

/// Stdlib owners whose documented drop contract is idempotent / permits
/// re-initialisation.  A repeated explicit drop on these types is defined,
/// not a double-destroy bug; user-declared resource types keep the strict
/// repeated-drop diagnostic.
bool isDocumentedIdempotentOwner(const std::string &type) {
  static const std::set<std::string> kIdempotent = {
      "audio_capture", "audio_context", "audio_decoder", "audio_device",
      "audio_engine",  "audio_sound",   "connection",    "deque",
      "file",          "gui",           "http_client",   "http_headers",
      "http_request",  "http_response", "image",         "intmap",
      "intset",        "json",          "json_builder",  "list",
      "listener",      "log",           "log_sink",      "mutex",
      "queue",         "renderer",      "sdl",           "stack",
      "string",        "strmap",        "timer",         "vector",
      "window"};
  return kIdempotent.count(type) != 0;
}

/// One cleanup obligation.  Identity is the (scope, position) pair it occupies
/// in `Lowering::scopes_`, never its source name: a shadowing declaration in an
/// inner scope is a *different* obligation and must be destroyed on its own.
/// Every piece of mutable per-binding state below used to live in a
/// function-wide, name-keyed set, so an inner `R x` aliased the outer `x`'s
/// moved/dropped flags.  Keeping it here makes the state die with its binding.
struct OwnedVar {
  std::string name;
  std::string type;   // resource type (for drop generation)
  std::string drop;   // destructor symbol
  bool managed = false;
  bool isDefer = false;
  std::string deferText;
  /// The handle was transferred away, by `cplus_move` or by `return owner;`.
  /// A borrow of this binding is dead from here on.  (A `return` is not a
  /// use-after-move: the token it names is the transfer itself.)
  bool moved = false;
  /// An explicit `cplus_move` named this binding, so later direct uses are
  /// use-after-move.  Tracked separately from `moved` for exactly that reason.
  bool movedByMove = false;
  /// The moved-more-than-once warning has already been issued.
  bool moveWarned = false;
  /// An explicit destructor call naming this binding was seen.  Drives the
  /// duplicate-drop and use-after-destroy diagnostics.
  bool explicitlyDropped = false;
  /// An explicit destructor call that provably dominates every later exit
  /// discharged this binding's automatic cleanup (a call on one branch only
  /// must not: the untaken path still needs the drop).
  bool dropDischarged = false;
  /// Emitted-C name of this binding's runtime drop-state flag, allocated only
  /// when a destroy cannot be proven to dominate the exits.  It records that
  /// the destructor already ran, so `if (!flag) drop(&x);` keeps cleanup
  /// exactly once on both paths (zeroing is not enough: a user destructor is
  /// not idempotent).
  std::string dropState;
  /// Offset of the statement whose re-arm already cleared `dropState`, so one
  /// use site does not emit the reset twice.
  size_t lastResetOffset = kNPos;
  /// The drop lives inside an unconditional `defer`, whose text IS the
  /// scope-exit cleanup, so the generated drop must be suppressed.
  bool deferDropped = false;
  /// Offset of the declaration's first token.  A shadowing declaration needs a
  /// saved address emitted just before it, while its name still refers to the
  /// enclosing binding.
  size_t declOffset = kNPos;
  /// Emitted-C name of the saved address for this binding when the C compiler
  /// can no longer resolve it by name (a return crossing a shadow boundary).
  std::string escapeAlias;
  /// Token index of the most recent explicit destructor call naming this
  /// binding.  Used to tell a genuine second destroy from two destroys in
  /// mutually exclusive branches (`if (c) drop(&a); else drop(&a);`).
  size_t lastDropTok = kNPos;
  unsigned line = 0;
  unsigned column = 0;
};

/// A binding's address inside `Lowering::scopes_`: scope index plus position in
/// that scope's `vars`.  Both are append-only, so a DeclId stays valid until
/// its scope closes.  Used to say "destroy everything except THIS binding",
/// which a bare name cannot express once the name is shadowed.
struct DeclId {
  size_t scope = kNPos;
  size_t var = kNPos;
  bool valid() const { return scope != kNPos; }
};

struct Scope {
  size_t closeOffset = 0;
  unsigned closeLine = 0;
  /// Token index of the opening `{`, used to resolve the block's closing brace
  /// when a `goto` leaves nested scopes.
  size_t openTok = kNPos;
  std::vector<OwnedVar> vars;
  /// `T *p = &owner;` aliases declared in this scope, mapped to the owner name
  /// they borrow.  Scoped, so a shadowed alias cannot outlive its block and a
  /// borrow in one function is never visible in a sibling function.
  std::map<std::string, std::string> borrows;
  bool functionBody = false;
  /// 0 = plain block, 1 = body of an `if`/`else`/loop, 2 = body of a `switch`
  /// (partitioned by its `case` labels).  A destroy inside one cannot discharge
  /// an obligation of a binding declared outside it: the body may be skipped or
  /// run more than once.
  int bodyKind = 0;
  /// A `try { ... }` or `catch (...) { ... }` body.  Owners declared inside
  /// one of these are skipped by a `throw` (lowered to a longjmp); owners
  /// declared before it survive and are cleaned up after the handler.
  bool exceptionBlock = false;
  /// A `catch (...) { ... }` body specifically.  A throw raised inside a
  /// catch clause is not handled by that try: it propagates to the next
  /// enclosing handler, so this scope is not an unwinding boundary for
  /// throwSkipsOwner().
  bool catchBlock = false;
};

struct LoopInfo {
  /// Index in `scopes` of the loop body block, or -1 when the body is not a
  /// compound statement.
  int bodyPos = -1;
  size_t stackSizeAtKeyword = 0;
  /// A `switch` is tracked in the same stack as loops, but `continue` must
  /// target the innermost real loop rather than the switch frame.
  bool isSwitch = false;
  /// Issue #228: do/while state is per frame.  A `do` body's closing `}` / `;`
  /// only marks `bodyClosed`; the frame stays on the stack until its trailing
  /// `while` consumes it.  A nested `while` therefore pushes its own frame
  /// instead of stealing this flag, and `break` targets the right body.
  bool isDo = false;
  bool bodyClosed = false;
};

struct Edit {
  size_t offset = 0;
  size_t length = 0;
  std::string text;
  unsigned seq = 0;
};

/// One `defer` statement.  The token range matters because a conditional
/// defer body (`defer if (c) drop(&r);`) must not suppress the automatic drop:
/// on the false branch the explicit drop never runs.
struct DeferInfo {
  size_t startTok = 0;
  size_t endTok = 0; // statement semicolon
  size_t startOffset = 0;
  size_t endOffset = 0;
  bool conditional = false;
  std::string ownerName;
};

bool startsWith(const std::string &s, const char *prefix) {
  size_t n = std::char_traits<char>::length(prefix);
  return s.size() >= n && s.compare(0, n, prefix) == 0;
}

std::string quoteFile(const std::string &file) {
  std::string out;
  for (char c : file) {
    if (c == '\\' || c == '"')
      out += '\\';
    out += c;
  }
  return out;
}

class Lowering {
public:
  Lowering(const std::string &source, std::vector<std::string> resourceTypes,
           DiagnosticEngine &diags, const std::string &filename, Mode mode,
           bool strict = false)
      : source_(source), toks_(lexCPlus(source)), diags_(diags),
        filename_(filename), mode_(mode), strict_(strict) {
    for (auto &t : resourceTypes)
      resourceTypes_.insert(t);
  }

  LoweredSource run() {
    // Plain-C raw-allocation / FILE lifetime checks.  Kept separate from the
    // ownership-lowering scan below: these patterns carry no C+ markers, so
    // they are diagnosed directly from the token stream.
    analyzePlainC();
    // Global declarations and non-local-jump/termination helpers are needed by
    // both the escape checks and the owner-aware jump checks below.  Computing
    // them once keeps the token-level scan single-pass and cheap.
    globalNames_ = collectGlobals();
    collectControlFlowHelpers();
    collectTerminationMacros();
    collectNoreturnDeclarations();
    collectFunctionPointers();
    collectExternalDeclarations();
    scan();
    applyEdits();

    LoweredSource result;
    result.text = std::move(output_);
    result.changed = !edits_.empty() || removedMarkers_ > 0;
    result.obligations = obligations_;
    return result;
  }

private:
  // --- token helpers --------------------------------------------------------

  size_t nextSig(size_t i) const {
    ++i;
    while (i < toks_.size() && isTrivia(i))
      ++i;
    return i;
  }

  size_t prevSig(size_t i) const {
    while (i > 0) {
      --i;
      if (!isTrivia(i))
        return i;
    }
    return kNPos;
  }

  bool isTrivia(size_t i) const {
    return toks_[i].kind == TokKind::Whitespace ||
           toks_[i].kind == TokKind::Comment;
  }

  bool isPunct(size_t i, const char *p) const {
    return i < toks_.size() && toks_[i].kind == TokKind::Punct &&
           toks_[i].text == p;
  }

  bool isIdent(size_t i, const char *s) const {
    return i < toks_.size() && toks_[i].kind == TokKind::Identifier &&
           toks_[i].text == s;
  }

  size_t statementEnd(size_t i) const {
    int paren = 0, bracket = 0, brace = 0;
    for (; i < toks_.size(); ++i) {
      if (toks_[i].kind != TokKind::Punct)
        continue;
      const std::string &p = toks_[i].text;
      if (p == "(")
        ++paren;
      else if (p == ")")
        --paren;
      else if (p == "[")
        ++bracket;
      else if (p == "]")
        --bracket;
      else if (p == "{")
        ++brace;
      else if (p == "}")
        --brace;
      else if (p == ";" && paren == 0 && bracket == 0 && brace == 0)
        return i;
    }
    return kNPos;
  }

  std::string joinTokens(size_t from, size_t to) const {
    std::string out;
    for (size_t k = from; k < to; ++k) {
      if (isTrivia(k))
        continue;
      if (!out.empty())
        out += " ";
      out += toks_[k].text;
    }
    return out;
  }

  /// `joinTokens` with a single insertion after token `at`.  Used to fold a
  /// zeroing guard into a defer's re-emitted text (a normal source edit would
  /// land inside the span that `defer` deletes from the output).
  std::string joinTokensWithInsert(size_t from, size_t to, size_t at,
                                   const std::string &ins) const {
    std::string out;
    for (size_t k = from; k < to; ++k) {
      if (isTrivia(k))
        continue;
      if (!out.empty())
        out += " ";
      out += toks_[k].text;
      if (k == at)
        out += ins;
    }
    return out;
  }

  /// True when `name` denotes a call that never returns (a process terminator
  /// or a non-local jump), either directly or via a helper defined in this
  /// translation unit.  A helper declared in another TU is invisible here --
  /// see the limitation documented on collectControlFlowHelpers().
  bool isTerminationName(const std::string &name) const {
    return name == "exit" || name == "_Exit" || name == "abort" ||
           name == "quick_exit" || name == "_exit" || name == "longjmp" ||
           terminationHelpers_.count(name) != 0 ||
           longjmpHelpers_.count(name) != 0;
  }

  /// Find the variable assigned by the `=` at `eq`.  Handles both the plain
  /// `fp = exit` case and the function-pointer declarator `void (*fp)(int) =
  /// exit`; kNPos when the target is not a simple identifier.
  size_t findAssignmentTarget(size_t eq) const {
    size_t p = prevSig(eq);
    if (p == kNPos)
      return kNPos;
    if (toks_[p].kind == TokKind::Identifier)
      return p;
    if (!isPunct(p, ")"))
      return kNPos;
    // Function-pointer declarator: `(*name)(...) = ...`.  The `)` immediately
    // before `=` closes the parameter list; step back over it to the `(*name)`
    // group and pull the identifier out of that group.
    size_t paramsOpen = matchingParenBackward(p);
    if (paramsOpen == kNPos)
      return kNPos;
    size_t groupClose = prevSig(paramsOpen);
    if (groupClose == kNPos || !isPunct(groupClose, ")"))
      return kNPos;
    size_t groupOpen = matchingParenBackward(groupClose);
    if (groupOpen == kNPos)
      return kNPos;
    for (size_t k = groupOpen + 1; k < groupClose; ++k)
      if (isPunct(k, "*")) {
        size_t nm = nextSig(k);
        if (nm < groupClose && toks_[nm].kind == TokKind::Identifier)
          return nm;
      }
    return kNPos;
  }

  /// Find the owner taken by address anywhere inside a destructor call.  Plain
  /// `drop(&r)`, redundant parens `drop((&r))`, casts `drop((R*)&r)` and
  /// `drop(*&r)` must all be recognised, otherwise the automatic drop still
  /// runs after the explicit one and double-frees the handle.
  size_t findDroppedOwner(size_t lp, size_t rp) const {
    size_t found = kNPos;
    for (size_t k = lp + 1; k < rp; ++k) {
      if (!isPunct(k, "&"))
        continue;
      size_t nm = nextSig(k);
      if (nm < rp && toks_[nm].kind == TokKind::Identifier &&
          hasLiveOwner(toks_[nm].text))
        found = nm; // last match wins for multi-argument calls
    }
    return found;
  }

  /// Emit the drop-state update that follows an explicit destructor call whose
  /// automatic cleanup is still emitted: `state` becomes 1 after the call so
  /// the automatic drop can tell the destructor already ran, and with
  /// `skipIfDropped` the call itself is skipped when that flag is already set.
  ///
  /// At statement level we wrap the call in a compound block and add a real
  /// second statement; this avoids introducing a comma at the top level of a
  /// macro argument (`WRAP(drop(&r))` would otherwise be parsed as two macro
  /// arguments).  Inside a parenthesis (macro argument, `for` header,
  /// expression) we instead parenthesise the comma so it stays at nesting depth
  /// 1 and the surrounding grammar is untouched.
  void emitExplicitDropState(size_t callTok, size_t rp,
                             const std::string &state, bool skipIfDropped) {
    const std::string open = skipIfDropped
                                 ? "(" + state + " ? (void)0 : ("
                                 : std::string("(");
    const std::string set = ", (" + state + " = 1)";
    if (parenDepth_ > 0) {
      // Wrap the *whole call*: wrapping only the owner token would let the
      // call's own `)` close the wrapper for cast/paren forms (`drop((R*)&r)`).
      edits_.push_back(Edit{toks_[callTok].offset, 0, open, seq_++});
      edits_.push_back(Edit{toks_[rp].offset + toks_[rp].text.size(), 0,
                            set + ")" + (skipIfDropped ? ")" : ""), seq_++});
      return;
    }
    size_t semi = statementEnd(rp + 1);
    bool callEndsStatement = semi != kNPos;
    if (callEndsStatement)
      for (size_t k = rp + 1; k < semi; ++k)
        if (!isTrivia(k)) {
          callEndsStatement = false;
          break;
        }
    if (callEndsStatement) {
      // Consume the statement's own semicolon: no stray `;` before `else`.
      std::string call = joinTokens(callTok, rp + 1);
      std::string body = call + "; (" + state + " = 1);";
      if (skipIfDropped)
        body = "if (!" + state + ") { " + body + " }";
      edits_.push_back(
          Edit{toks_[callTok].offset,
               toks_[semi].offset + toks_[semi].text.size() -
                   toks_[callTok].offset,
               "{ " + body + " }", seq_++});
      return;
    }
    // Larger expression at statement level: keep the parenthesised form.
    edits_.push_back(Edit{toks_[callTok].offset, 0, open, seq_++});
    edits_.push_back(Edit{toks_[rp].offset + toks_[rp].text.size(), 0,
                          set + ")" + (skipIfDropped ? ")" : ""), seq_++});
  }

  /// Fold the zeroing guard into a conditional `defer` body that drops `name`:
  /// the defer text is re-emitted as the cleanup, so the guard cannot be a
  /// separate source edit inside the deleted span.
  void foldConditionalDeferGuard(DeferInfo *defer, size_t rp,
                                 const std::string &name) {
    const std::string guard =
        " , (void)cplus_zero(&" + name + ", sizeof(" + name + "))";
    std::string text =
        joinTokensWithInsert(defer->startTok, defer->endTok, rp, guard);
    if (OwnedVar *guarded = ownerAt(findLiveOwner(defer->ownerName)))
      guarded->deferText = text;
  }

  /// Name the runtime drop-state flag of `id`, declaring it at the top of the
  /// binding's own block on first use.  `unsigned char` in block scope keeps it
  /// out of the C ABI and re-initialises it per loop pass.
  std::string ensureDropState(DeclId id) {
    OwnedVar *v = ownerAt(id);
    if (!v)
      return std::string();
    if (!v->dropState.empty())
      return v->dropState;
    const Scope &scope = scopes_[id.scope];
    std::string state = "__cplus_dropped_" + std::to_string(++dropStateCounter_);
    // `closeOffset` is the block's `{`; the declaration goes just after it.
    edits_.push_back(Edit{scope.closeOffset + 1, 0,
                          "\nunsigned char " + state + " = 0;\n#line " +
                              std::to_string(scope.closeLine) + " \"" +
                              quoteFile(filename_) + "\"\n",
                          seq_++});
    v->dropState = state;
    return state;
  }

  /// True when the explicit destroy at the current scan point runs on every
  /// path reaching the binding's scope exit: a whole statement of the block,
  /// every block between the binding and the call is a plain block, and no loop
  /// owns the binding from outside its body (one iteration's drop would not
  /// cover the others).
  bool dropDominatesExit(DeclId id) const {
    if (!atStmtStart_ || parenDepth_ != 0)
      return false;
    const size_t current = scopes_.size() - 1;
    // A construct body entered after the declaration (`if (c) { drop; }`) may
    // not run at all.  A drop in the binding's own block does dominate that
    // block's exit, except in a `switch` body, whose `case` labels partition it.
    for (size_t p = id.scope + 1; p <= current; ++p)
      if (scopes_[p].bodyKind != 0)
        return false;
    if (id.scope == current && scopes_[current].bodyKind == 2)
      return false;
    for (const LoopInfo &l : loops_) {
      if (l.bodyPos < 0 || static_cast<size_t>(l.bodyPos) >= scopes_.size())
        continue;
      if (id.scope < static_cast<size_t>(l.bodyPos))
        return false;
    }
    return true;
  }

  /// End token index of the statement (or braced block) that starts at
  /// `start`.  Used to bound the arms of an `if`/`else` while deciding whether
  /// two explicit destroys can execute on the same path.
  size_t controlledStatementEnd(size_t start) const {
    if (start >= toks_.size())
      return kNPos;
    if (isPunct(start, "{"))
      return matchingBrace(start);
    return statementEnd(start);
  }

  /// True when the explicit destroys at `prevTok` and `curTok` sit in
  /// opposite arms of the same `if`/`else`, so no execution reaches both.
  /// The linear token scan sees the two calls in sequence; without this check
  /// it would diagnose the second as a duplicate destroy of a still-destroyed
  /// object even though the first arm can never run alongside it.
  bool dropsInOppositeIfArms(size_t prevTok, size_t curTok) const {
    for (size_t elseTok = prevTok + 1; elseTok < curTok; ++elseTok) {
      if (!isIdent(elseTok, "else"))
        continue;
      for (size_t ifTok = prevSig(elseTok); ifTok != kNPos;
           ifTok = prevSig(ifTok)) {
        if (!isIdent(ifTok, "if"))
          continue;
        size_t lp = nextSig(ifTok);
        if (!isPunct(lp, "("))
          continue;
        size_t rp = matchingParen(lp);
        if (rp == kNPos)
          continue;
        size_t thenStart = nextSig(rp);
        if (thenStart == kNPos || thenStart >= elseTok)
          continue;
        size_t thenEnd = controlledStatementEnd(thenStart);
        if (thenEnd == kNPos || nextSig(thenEnd) != elseTok)
          continue;
        if (prevTok < thenStart || prevTok > thenEnd)
          continue;
        size_t elseStart = nextSig(elseTok);
        if (elseStart == kNPos)
          return false;
        size_t elseEnd = controlledStatementEnd(elseStart);
        if (elseEnd == kNPos)
          return false;
        return curTok >= elseStart && curTok <= elseEnd;
      }
    }
    return false;
  }

  /// Innermost enclosing `switch` body brace of `tok`, or kNPos.
  size_t enclosingSwitchBody(size_t tok) const {
    int depth = 0;
    for (size_t k = tok; k > 0;) {
      size_t p = prevSig(k);
      if (p == kNPos)
        break;
      if (isPunct(p, "}")) {
        ++depth;
      } else if (isPunct(p, "{")) {
        if (depth > 0)
          --depth;
        else if (blockKind(p) == 2)
          return p;
      }
      k = p;
    }
    return kNPos;
  }

  /// The `case`/`default` label governing `tok` inside a switch body.
  size_t switchLabelFor(size_t tok, size_t open, size_t close) const {
    int depth = 0;
    size_t label = kNPos;
    for (size_t k = open + 1; k < tok && k < close; ++k) {
      if (isPunct(k, "{"))
        ++depth;
      else if (isPunct(k, "}")) {
        if (depth > 0)
          --depth;
      } else if (depth == 0 &&
                 (isIdent(k, "case") || isIdent(k, "default")))
        label = k;
    }
    return label;
  }

  /// True when `prevTok` and `curTok` sit in different `case` arms of the
  /// same `switch` and the earlier arm terminated before falling into the
  /// later one.
  bool dropsInDifferentSwitchCases(size_t prevTok, size_t curTok) const {
    size_t open = enclosingSwitchBody(prevTok);
    if (open == kNPos)
      return false;
    size_t close = matchingBrace(open);
    if (close == kNPos || curTok <= open || curTok >= close)
      return false;
    if (enclosingSwitchBody(curTok) != open)
      return false;
    size_t prevLabel = switchLabelFor(prevTok, open, close);
    size_t curLabel = switchLabelFor(curTok, open, close);
    if (prevLabel == kNPos || curLabel == kNPos || prevLabel == curLabel)
      return false;
    int depth = 0;
    for (size_t k = prevTok + 1; k < curLabel; ++k) {
      if (isPunct(k, "{"))
        ++depth;
      else if (isPunct(k, "}")) {
        if (depth > 0)
          --depth;
      } else if (depth == 0 && toks_[k].kind == TokKind::Identifier &&
                 (toks_[k].text == "break" || toks_[k].text == "return" ||
                  toks_[k].text == "continue" || toks_[k].text == "goto"))
        return true;
    }
    return false;
  }

  /// True when the control-flow arm containing `prevTok` unconditionally
  /// leaves it (return/break/continue/goto) before closing, and `curTok` lies
  /// after that arm: no path through `prevTok` can reach `curTok`.
  bool dropArmExitsBefore(size_t prevTok, size_t curTok) const {
    int depth = 0;
    size_t open = kNPos;
    for (size_t k = prevTok; k > 0;) {
      size_t p = prevSig(k);
      if (p == kNPos)
        break;
      if (isPunct(p, "}")) {
        ++depth;
      } else if (isPunct(p, "{")) {
        if (depth > 0)
          --depth;
        else {
          open = p;
          break;
        }
      }
      k = p;
    }
    if (open == kNPos)
      return false;
    size_t close = matchingBrace(open);
    if (close == kNPos || close >= curTok || blockKind(open) == 0)
      return false;
    int d = 0;
    for (size_t k = prevTok + 1; k < close; ++k) {
      if (isPunct(k, "{"))
        ++d;
      else if (isPunct(k, "}")) {
        if (d > 0)
          --d;
      } else if (d == 0 && toks_[k].kind == TokKind::Identifier &&
                 (toks_[k].text == "return" || toks_[k].text == "break" ||
                  toks_[k].text == "continue" || toks_[k].text == "goto"))
        return true;
    }
    return false;
  }

  bool dropsMutuallyExclusive(size_t prevTok, size_t curTok) const {
    if (prevTok == kNPos || prevTok >= curTok)
      return false;
    return dropsInOppositeIfArms(prevTok, curTok) ||
           dropsInDifferentSwitchCases(prevTok, curTok) ||
           dropArmExitsBefore(prevTok, curTok);
  }

  /// Offset of the first token of the statement that contains token `i`.
  /// kNPos when it cannot be located (a macro argument, an initialiser).
  size_t statementStartOffset(size_t i) const {
    int depth = 0;
    for (size_t k = i; k != kNPos; k = prevSig(k)) {
      if (isPunct(k, ")")) {
        ++depth;
      } else if (isPunct(k, "(")) {
        if (depth == 0)
          return kNPos;
        --depth;
      } else if (depth == 0 &&
                 (isPunct(k, ";") || isPunct(k, "{") || isPunct(k, "}"))) {
        size_t first = nextSig(k);
        return first == kNPos ? kNPos : toks_[first].offset;
      }
    }
    return kNPos;
  }

  /// True when the use of a destroyed binding at `i` is an operation that can
  /// validly re-initialise it: assignment to the binding, passing its address
  /// to a function (a re-init helper), or a member call (a re-init method).
  /// A plain field read/write, a subscript, a borrow declaration or a return
  /// does not re-initialise the object and keeps it in the destroyed state.
  bool useReinitializes(size_t i) const {
    size_t next = nextSig(i);
    if (isPunct(next, "="))
      return true;
    if (isPunct(prevSig(i), "&"))
      return true;
    if (isPunct(next, ".") || isPunct(next, "->")) {
      size_t name = nextSig(next);
      size_t lp = nextSig(name);
      return isPunct(lp, "(");
    }
    return false;
  }

  /// A later use of a binding whose destructor ran may re-initialise it: a
  /// dropped `string` is a valid empty string, and append/reserve/copy_from
  /// allocate again.  Re-arm the obligation so the next destroy and the
  /// scope-exit cleanup are emitted again, and clear the runtime drop-state flag
  /// before the statement that may re-initialise the value.
  void rearmOwner(DeclId id, size_t useTok) {
    OwnedVar *v = ownerAt(id);
    if (!v)
      return;
    v->explicitlyDropped = false;
    v->dropDischarged = false;
    if (v->dropState.empty())
      return;
    size_t start = statementStartOffset(useTok);
    if (start == kNPos || start == v->lastResetOffset)
      return;
    edits_.push_back(Edit{start, 0, v->dropState + " = 0; ", seq_++});
    v->lastResetOffset = start;
  }

  /// True when the token range contains the declaration of a C+ owner.  A
  /// forward `goto` that skips such a declaration reaches the label with an
  /// uninitialised handle, so the scope-exit destructor would run on garbage.
  bool jumpSkipsOwnerInit(size_t from, size_t to) const {
    for (size_t k = from; k < to; ++k) {
      // Issue #238: a whole nested block that the jump skips dies with its
      // own scope, so an owner declared inside it is never live at the label.
      // Skip it rather than reporting a false positive.
      if (isPunct(k, "{")) {
        size_t close = matchingBrace(k);
        if (close != kNPos && close < to) {
          k = close;
          continue;
        }
        // A block that encloses the label (the jump lands inside it) cannot
        // hide the owners declared inside it before the label.
      }
      if (toks_[k].kind == TokKind::Comment) {
        if (startsWith(toks_[k].text, kOwnPrefix) ||
            startsWith(toks_[k].text, kMemPrefix))
          return true;
        continue;
      }
      if (toks_[k].kind != TokKind::Identifier)
        continue;
      if (toks_[k].text == "defer" && isDeferStatement(k))
        return true;
      if (!resourceTypes_.count(toks_[k].text))
        continue;
      size_t nm = nextSig(k);
      if (nm < to && toks_[nm].kind == TokKind::Identifier) {
        size_t after = nextSig(nm);
        if (after >= to || !isPunct(after, "(")) // not `R f(...)` declaration
          return true;
      }
    }
    return false;
  }

  /// Resolve the label of a `goto` and report whether the skipped region
  /// declares an owner that is live at the label.  Issue #238: the label may
  /// be in the enclosing scope just after a closing `}`, or inside a block the
  /// jump enters; an owner declared along the way is reached with an
  /// uninitialised handle.  Inner blocks that close before the label are
  /// skipped so owners confined to them are not blamed.
  bool gotoSkipsOwner(size_t i) const {
    size_t lbl = nextSig(i);
    if (lbl >= toks_.size() || toks_[lbl].kind != TokKind::Identifier)
      return false;
    for (size_t k = lbl + 1; k < toks_.size(); ++k) {
      if (toks_[k].kind == TokKind::Identifier &&
          toks_[k].text == toks_[lbl].text && isPunct(nextSig(k), ":"))
        return jumpSkipsOwnerInit(lbl + 1, k);
    }
    return false;
  }

  /// Token index of the label named by the `goto` at `i`, bounded by the
  /// enclosing function body so a label in a sibling function cannot match.
  size_t gotoLabelToken(size_t i) const {
    size_t lbl = nextSig(i);
    if (!inFunction_ || scopes_.empty() || lbl >= toks_.size() ||
        toks_[lbl].kind != TokKind::Identifier)
      return kNPos;
    size_t close = matchingBrace(scopes_.front().openTok);
    const size_t functionEnd =
        close != kNPos ? toks_[close].offset : scopes_.front().closeOffset;
    for (size_t k = lbl; k < toks_.size(); ++k) {
      if (toks_[k].offset > functionEnd)
        return kNPos;
      if (toks_[k].kind == TokKind::Identifier &&
          toks_[k].text == toks_[lbl].text && isPunct(nextSig(k), ":"))
        return k;
    }
    return kNPos;
  }

  /// Drops for owners in scopes that the `goto` at `i` leaves.  A scope is
  /// exited when its closing brace lies before the label; same-block and
  /// backward jumps cross no scope and return an empty string.
  std::string gotoExitDrops(size_t i) {
    if (scopes_.empty())
      return std::string();
    const size_t label = gotoLabelToken(i);
    if (label == kNPos)
      return std::string();
    const size_t labelOffset = toks_[label].offset;
    size_t from = scopes_.size();
    for (size_t p = scopes_.size(); p > 0; --p) {
      size_t close = matchingBrace(scopes_[p - 1].openTok);
      if (close == kNPos)
        break;
      if (labelOffset > toks_[close].offset)
        from = p - 1;
      else
        break;
    }
    if (from >= scopes_.size())
      return std::string();
    return dropsFor(from, scopes_.size(), {});
  }

  /// Find the compound statement controlled by the `if`/`switch`/`while`
  /// whose condition contains the `setjmp` call at `i`.  kNPos when the
  /// guarded statement is not a compound block (the live-owner half of
  /// `setjmpSkipsOwner()` still covers that spelling).
  size_t setjmpProtectedBlock(size_t i) const {
    size_t kw = kNPos;
    for (size_t k = prevSig(i); k != kNPos; k = prevSig(k)) {
      if (isIdent(k, "if") || isIdent(k, "switch") || isIdent(k, "while")) {
        kw = k;
        break;
      }
      if (isPunct(k, "{") || isPunct(k, "}") || isPunct(k, ";"))
        break;
    }
    if (kw == kNPos)
      return kNPos;
    size_t lp = nextSig(kw);
    if (!isPunct(lp, "("))
      return kNPos;
    size_t rp = matchingParen(lp);
    if (rp == kNPos || rp <= i)
      return kNPos;
    size_t body = nextSig(rp);
    return isPunct(body, "{") && matchingBrace(body) != kNPos ? body : kNPos;
  }

  /// A `setjmp` environment saves the current stack frame: a later `longjmp`
  /// resumes there *without* running the scope-exit drop of any C+ owner
  /// declared in the protected block, or already live when the environment
  /// was saved.  STRICT rejects that case from the setjmp side as well as the
  /// longjmp side (a jumping helper may live in another TU/function, where no
  /// owner is live at the jump token itself).  Plain-C setjmp/longjmp with no
  /// owners stays accepted.  The rewrite's ownership markers and resource
  /// types are still visible in this token stream, so the block scan reuses
  /// the same owner-detection predicate as the forward-`goto` check.
  bool setjmpSkipsOwner(size_t i) const {
    if (hasLiveOwners())
      return true;
    size_t body = setjmpProtectedBlock(i);
    if (body == kNPos)
      return false;
    return jumpSkipsOwnerInit(body + 1, matchingBrace(body));
  }

  /// True when the `defer` token at `i` is a C+ defer statement.  The word is
  /// an ordinary C identifier in a declaration (`int defer = 4;`), a member
  /// name, or any expression position; only a `defer` at statement start
  /// inside a function body, followed by a statement, is the keyword.  This is
  /// the same per-occurrence discipline as try/throw (issue #874), and keeps
  /// the RAII lowering from treating a file-scope identifier as a defer
  /// statement (issue #897).
  bool isDeferStatement(size_t i) const {
    if (!inFunction_ || scopes_.empty())
      return false;
    // A `defer` inside another defer's cleanup body is part of that body, not
    // a nested statement; never lower it recursively.
    for (const auto &d : defers_)
      if (toks_[i].offset >= d.startOffset && toks_[i].offset < d.endOffset)
        return false;
    size_t p = prevSig(i);
    if (p != kNPos &&
        !(isPunct(p, ";") || isPunct(p, "{") || isPunct(p, "}") ||
          isPunct(p, ":") || isPunct(p, ")") || isIdent(p, "else") ||
          isIdent(p, "do")))
      return false;
    // The deferred body may be any statement: a block, a call/assignment
    // beginning with an identifier, or a statement/expression beginning with
    // a prefix operator (`defer (cleanup());`, `defer *(&flag) = 5;`,
    // `defer ++flag;`).  A token that continues an expression whose operand is
    // `defer` itself (assignment, subscript, member access, postfix ++/--, or
    // a bare `;`) means this is an ordinary identifier instead.
    size_t body = nextSig(i);
    if (body >= toks_.size())
      return false;
    const Token &b = toks_[body];
    if (b.kind == TokKind::Identifier || isPunct(body, "{"))
      return true;
    if (b.kind != TokKind::Punct)
      return false;
    if (isPunct(body, "(") || isPunct(body, "*") || isPunct(body, "&") ||
        isPunct(body, "!") || isPunct(body, "~") || isPunct(body, "-") ||
        isPunct(body, "+"))
      return true;
    if (isPunct(body, "++") || isPunct(body, "--")) {
      size_t operand = nextSig(body);
      return operand < toks_.size() &&
             (toks_[operand].kind == TokKind::Identifier ||
              isPunct(operand, "(") || isPunct(operand, "*"));
    }
    return false;
  }

  void handleDefer(size_t i) {
    if (scopes_.empty()) {
      errorAt("defer is only allowed inside a function", toks_[i]);
      return;
    }
    // A braced cleanup body `defer { ... }` is its own statement: it ends at
    // the matching `}` (with an optional trailing `;`), not at the next
    // top-level `;`.  Scanning past the block pulled the statements that
    // followed it into the defer text, so they ran at scope exit as cleanup
    // and their source position was left empty (issue #339).
    size_t end = kNPos;
    bool braced = false;
    size_t body = nextSig(i);
    if (body != kNPos && isPunct(body, "{")) {
      size_t close = matchingBrace(body);
      if (close != kNPos) {
        braced = true;
        end = close;
      }
    }
    if (!braced) {
      end = statementEnd(i + 1);
      if (end == kNPos || end == i + 1) {
        errorAt("defer requires a statement", toks_[i]);
        return;
      }
    }
    for (size_t k = i + 1; k < end; ++k) {
      if (toks_[k].kind != TokKind::Identifier)
        continue;
      const std::string &kw = toks_[k].text;
      if (kw == "return" || kw == "break" || kw == "continue" || kw == "goto") {
        errorAt("'" + kw + "' cannot jump out of a defer cleanup", toks_[k]);
        return;
      }
      // A throw/longjmp/terminator in the body exits before the rest of the
      // defer (and any pending owner cleanups) can run.  Throwing helpers are
      // collected before scan(), so they are visible here too.
      if (mode_ != Mode::LegacyC &&
          (kw == "throw" || throwHelpers_.count(kw) != 0 ||
           isTerminationName(kw) || terminationMacros_.count(kw) != 0))
        errorAt("'" + kw + "' cannot jump out of a defer cleanup", toks_[k]);
    }
    OwnedVar v;
    v.name = "__cplus_defer_" + std::to_string(deferCounter_++);
    v.isDefer = true;
    v.deferText = braced ? joinTokens(i + 1, end + 1) : joinTokens(i + 1, end);
    v.line = toks_[i].line;
    v.column = toks_[i].column;
    registerOwned(v);

    // Detect a conditional cleanup body.  `defer if (c) drop(&r);` only drops
    // on one branch; suppressing the automatic drop would leak on the other.
    // Record the token span so the explicit-drop guard can be folded into the
    // re-emitted defer text instead of an edit inside the deleted region.
    bool conditional = false;
    for (size_t k = i + 1; k < end; ++k) {
      if (toks_[k].kind == TokKind::Identifier) {
        const std::string &s = toks_[k].text;
        if (s == "if" || s == "while" || s == "for" || s == "switch")
          conditional = true;
      } else if (isPunct(k, "?") || isPunct(k, "&&") || isPunct(k, "||")) {
        conditional = true;
      }
    }
    // A braced body is removed through its closing brace (and a trailing `;`
    // when one is written), so no stray `}` or `;` is left behind.
    const size_t spanStart = toks_[i].offset;
    size_t spanEnd = braced ? toks_[end].offset + toks_[end].text.size()
                            : toks_[end].offset;
    if (braced) {
      size_t after = nextSig(end + 1);
      if (after != kNPos && isPunct(after, ";"))
        spanEnd = toks_[after].offset + toks_[after].text.size();
    }
    defers_.push_back(DeferInfo{i + 1, braced ? end + 1 : end, spanStart,
                                spanEnd, conditional, v.name});

    edits_.push_back(Edit{spanStart, spanEnd - spanStart, std::string(),
                          seq_++});
    atStmtStart_ = true;
  }

  // --- diagnostics ----------------------------------------------------------

  void errorAt(const std::string &msg, const Token &t,
               const std::string &help = std::string()) {
    Diag d;
    d.level = DiagLevel::Error;
    d.message = msg;
    d.file = filename_;
    d.line = t.line;
    d.column = t.column;
    d.help = help;
    diags_.report(std::move(d));
  }

  void warningAt(const std::string &msg, const Token &t,
                 const std::string &help = std::string()) {
    if (mode_ == Mode::LegacyC)
      return;
    Diag d;
    d.level = DiagLevel::Warning;
    d.message = msg;
    d.file = filename_;
    d.line = t.line;
    d.column = t.column;
    d.help = help;
    diags_.report(std::move(d));
  }

  /// Diagnostics for plain-C lifetime bugs that are "strict" findings: an
  /// error in STRICT mode, a warning in the default (Safe) mode, and nothing
  /// at all in LegacyC mode.
  void strictDiag(const std::string &msg, const Token &t,
                  const std::string &help = std::string()) {
    if (mode_ == Mode::LegacyC)
      return;
    if (strict_)
      errorAt(msg, t, help);
    else
      warningAt(msg, t, help);
  }

  /// Possible leaks are reported as warnings even in STRICT: the linear scan
  /// cannot prove a leak on every path, so rejecting would create false
  /// positives on valid C with early returns or complex control flow.
  void plainWarn(const std::string &msg, const Token &t,
                 const std::string &help = std::string()) {
    if (mode_ == Mode::LegacyC)
      return;
    warningAt(msg, t, help);
  }

  /// Diagnostics for plain-C lifetime bugs that are always rejected in safe
  /// modes (double close, use-after-close, escaping stack buffers).  LegacyC
  /// mode is left untouched.
  void plainError(const std::string &msg, const Token &t,
                  const std::string &help = std::string()) {
    if (mode_ == Mode::LegacyC)
      return;
    errorAt(msg, t, help);
  }

  // --- markers --------------------------------------------------------------

  bool parseMarker(const std::string &text, OwnedVar *out) {
    if (startsWith(text, kOwnPrefix)) {
      // /*cplus$own:NAME:DROP*/
      size_t start = std::char_traits<char>::length(kOwnPrefix);
      size_t end = text.rfind("*/");
      if (end == std::string::npos || end <= start)
        return false;
      std::string body = text.substr(start, end - start);
      size_t colon = body.find(':');
      if (colon == std::string::npos)
        return false;
      out->name = body.substr(0, colon);
      out->drop = body.substr(colon + 1);
      out->managed = false;
      if (out->drop.size() > 5 &&
          out->drop.compare(out->drop.size() - 5, 5, "_drop") == 0)
        out->type = out->drop.substr(0, out->drop.size() - 5);
      return !out->name.empty() && !out->drop.empty();
    }
    if (startsWith(text, kMemPrefix)) {
      size_t start = std::char_traits<char>::length(kMemPrefix);
      size_t end = text.find("*/", start);
      if (end == std::string::npos)
        return false;
      out->name = text.substr(start, end - start);
      out->managed = true;
      return !out->name.empty();
    }
    return false;
  }

  // --- main scan ------------------------------------------------------------

  void scan() {
    bool inDirective = false;

    for (size_t i = 0; i < toks_.size(); ++i) {
      const Token &t = toks_[i];

      if (isPunct(i, "#")) {
        inDirective = true;
        continue;
      }
      if (inDirective) {
        if (t.kind == TokKind::Whitespace && t.text.find('\n') != std::string::npos)
          inDirective = false;
        continue;
      }
      if (t.kind == TokKind::Comment) {
        handleMarker(i);
        continue;
      }
      if (t.kind == TokKind::Whitespace || t.kind == TokKind::EndOfFile)
        continue;
      if (t.kind == TokKind::Punct) {
        handlePunct(i, t);
        continue;
      }
      if (t.kind == TokKind::Identifier) {
        handleIdentifier(i, t);
        continue;
      }
    }

    if (scopes_.size() != 0) {
      // Unbalanced braces: the C compiler will report it, but make sure we
      // did not silently lose an ownership obligation.
      for (const auto &s : scopes_)
        for (const auto &v : s.vars)
          strictDiag("cleanup for '" + v.name +
                         "' could not be placed in an unbalanced scope",
                     toks_[0]);
    }
  }

  void handleMarker(size_t i) {
    OwnedVar v;
    if (!parseMarker(toks_[i].text, &v))
      return;
    v.declOffset = toks_[i].offset;
    v.line = toks_[i].line;
    v.column = toks_[i].column;
    if (scopes_.empty()) {
      errorAt("ownership marker outside a function scope", toks_[i]);
      return;
    }
    registerOwned(v);
    edits_.push_back(
        Edit{toks_[i].offset, toks_[i].text.size(), std::string(), seq_++});
    ++removedMarkers_;
  }

  /// Record one cleanup obligation in the innermost scope.  A declaration can
  /// be discovered twice (resource-type scan and ownership marker), so the
  /// same *name in the same scope* must not create two obligations.  The same
  /// name in an enclosing scope is a distinct binding and is kept: that is the
  /// shadowing case this scan used to skip entirely.
  void registerOwned(const OwnedVar &v) {
    for (auto &existing : scopes_.back().vars) {
      if (existing.name != v.name)
        continue;
      // Merge rather than overwrite: the marker and the declaration each carry
      // part of the metadata, and the live per-binding flags (moved, dropped,
      // defer text) must survive a second discovery of the same declaration.
      if (existing.drop.empty())
        existing.drop = v.drop;
      if (existing.type.empty())
        existing.type = v.type;
      existing.managed = existing.managed || v.managed;
      existing.isDefer = existing.isDefer || v.isDefer;
      if (existing.deferText.empty())
        existing.deferText = v.deferText;
      if (!existing.line) {
        existing.line = v.line;
        existing.column = v.column;
      }
      return;
    }
    scopes_.back().vars.push_back(v);
    const DeclId id{scopes_.size() - 1, scopes_.back().vars.size() - 1};
    liveByName_[v.name].push_back(id);
    ++obligations_;
  }

  /// Retire the innermost loop frame whose body just closed.  A `do` frame is
  /// kept (marked `bodyClosed`) because its trailing `while` must consume that
  /// same frame instead of pushing a fresh one; all other loops die here.
  void closeLoopFrame() {
    if (loops_.empty())
      return;
    if (loops_.back().isDo)
      loops_.back().bodyClosed = true;
    else
      loops_.pop_back();
  }

  void handlePunct(size_t i, const Token &t) {
    if (t.text == "(") {
      ++parenDepth_;
      atStmtStart_ = false;
      return;
    }
    if (t.text == ")") {
      if (parenDepth_ > 0)
        --parenDepth_;
      atStmtStart_ = false;
      return;
    }
    if (t.text == "{") {
      openScope(i, t);
      return;
    }
    if (t.text == "}") {
      closeScope(i, t);
      return;
    }
    if (t.text == ";") {
      // A loop whose body is a single statement has no compound block for
      // closeScope() to retire its frame (bodyPos stays -1).  The body's `;`
      // is the end of the loop; header semicolons are excluded by parenDepth_.
      // Leaving the frame alive made a later break/continue read a stale
      // target and drop nothing.
      if (parenDepth_ == 0 && !loops_.empty() && loops_.back().bodyPos < 0)
        closeLoopFrame();
      atStmtStart_ = true;
      return;
    }
    if (t.text == ":") {
      atStmtStart_ = true;
      return;
    }
    if (t.text == "=") {
      checkAssignment(i);
      atStmtStart_ = false;
      return;
    }
    atStmtStart_ = false;
  }

  /// C+ class types, including resource classes such as string, are borrowed
  /// references when written without '*' or '&'.  The syntax rewriter lowers
  /// those signatures to a pointer parameter and adds '&' at each call site,
  /// so no owner is duplicated and no destructor is emitted for the parameter.
  /// There is no by-value resource parameter left to reject here; the former
  /// issue #48 diagnostic was a consequence of the old by-value lowering.
  /// The hook is kept (and deliberately empty) so ownership scanning still has
  /// a single, documented place where parameter borrowing is handled.
  void checkResourceParameters(size_t, size_t) {}

  void openScope(size_t i, const Token &t) {
    bool isFunction = false;
    if (!inFunction_) {
      size_t p = prevSig(i);
      if (p != kNPos && isPunct(p, ")")) {
        isFunction = true;
        inFunction_ = true;
        // All ownership state is now scoped, so entering a function needs no
        // reset: a sibling function's bindings can no longer be observed.
        // Loop frames are the exception: do/while state lives on the frame
        // (issue #228), so a new function starts with a fresh loop stack.
        loops_.clear();
        // Parameters are out-param escape targets: storing a live owner into
        // one hands its lifetime to the caller.
        currentParams_.clear();
        size_t open = matchingParenBackward(p);
        if (open != kNPos) {
          for (size_t k = open + 1; k < p; ++k)
            if (toks_[k].kind == TokKind::Identifier)
              currentParams_.insert(toks_[k].text);
          checkResourceParameters(open, p);
        }
      }
    }

    Scope s;
    s.closeOffset = t.offset;
    s.closeLine = t.line;
    s.openTok = i;
    s.functionBody = isFunction;
    s.bodyKind = isFunction ? 0 : blockKind(i);
    s.exceptionBlock = isFunction ? false : isExceptionBlockOpen(i);
    s.catchBlock = isFunction ? false : isCatchBlockOpen(i);
    scopes_.push_back(std::move(s));

    // Issue #228: a `{` inside a header/parenthesised expression (compound
    // literal, statement expression) is not a loop body.  Binding bodyPos to
    // it made the real body keep a stale target and retire the frame early.
    if (parenDepth_ == 0 && !loops_.empty() && loops_.back().bodyPos < 0)
      loops_.back().bodyPos = static_cast<int>(scopes_.size()) - 1;

    ++functionDepth_;
    atStmtStart_ = true;
  }

  void closeScope(size_t i, const Token &t) {
    if (scopes_.empty())
      return;
    Scope &s = scopes_.back();
    std::string drops = dropsFor(scopes_.size() - 1, scopes_.size(), {});
    if (!drops.empty())
      insertBefore(t, drops);

    int closedIndex = static_cast<int>(scopes_.size()) - 1;
    if (!loops_.empty() && loops_.back().bodyPos == closedIndex)
      closeLoopFrame();
    // A loop whose body is a compound statement owned by a nested construct
    // (e.g. `while (c) switch (x) { ... }`) never got a bodyPos of its own.
    // Retire that frame here too so it cannot shadow a real enclosing loop.
    if (parenDepth_ == 0 && !loops_.empty() &&
        loops_.back().bodyPos < 0 &&
        loops_.back().stackSizeAtKeyword == static_cast<size_t>(closedIndex))
      closeLoopFrame();

    // Retire the live-binding entries of every obligation in this scope so an
    // enclosing binding of the same name becomes visible again.
    for (const auto &v : s.vars) {
      auto it = liveByName_.find(v.name);
      if (it == liveByName_.end() || it->second.empty())
        continue;
      // The stack is in declaration order, so this scope's entries are on top.
      it->second.pop_back();
      if (it->second.empty())
        liveByName_.erase(it);
    }
    bool wasFunction = s.functionBody;
    scopes_.pop_back();
    if (functionDepth_ > 0)
      --functionDepth_;
    if (wasFunction)
      inFunction_ = false;
    atStmtStart_ = true;
  }

  void handleIdentifier(size_t i, const Token &t) {
    if (t.text == "defer" && isDeferStatement(i)) {
      handleDefer(i);
      return;
    }
    // Any non-call use (address taken, argument, comparison, direct call with
    // a cast) means the function-pointer binding is no longer provably the
    // non-throwing callee recorded at its assignment.
    if (nonThrowingAliases_.count(t.text) && !isPunct(nextSig(i), "("))
      nonThrowingAliases_.erase(t.text);
    // Track explicit destructors.  Historically `explicitlyDropped_` suppressed
    // the automatic drop for the whole scope, but that set is path-insensitive:
    // a drop inside `if (cond)` leaked on the fall-through path.  Zeroing the
    // handle after the call is not a fix either -- an arbitrary user destructor
    // is not idempotent and still observes a destroyed value at scope exit.
    // A drop that provably dominates every later exit now discharges the
    // obligation (the destructor is emitted once); a drop on only one path
    // keeps the automatic drop but makes it consult a per-binding drop-state
    // flag that the explicit call sets.
    if (t.text.size() > 5 &&
        t.text.compare(t.text.size() - 5, 5, "_drop") == 0) {
      size_t lp = nextSig(i);
      if (isPunct(lp, "(")) {
        size_t rp = matchingParen(lp);
        if (rp != kNPos && rp < toks_.size()) {
          size_t ownerTok = findDroppedOwner(lp, rp);
          DeferInfo *defer = nullptr;
          for (auto &d : defers_)
            if (toks_[i].offset >= d.startOffset &&
                toks_[i].offset < d.endOffset) {
              defer = &d;
              break;
            }
          if (ownerTok != kNPos) {
            const std::string &name = toks_[ownerTok].text;
            // The obligation is the innermost live binding of that name; the
            // dropped flag is per binding, so dropping an inner shadow does
            // not mark the outer owner as already released.
            const DeclId id = findLiveOwner(name);
            OwnedVar *owner = ownerAt(id);
            // Only this binding's own destructor discharges its obligation: a
            // `*_drop`-named helper that happens to take `&name` is not its
            // destructor, so `log_drop(&r)` must not suppress r's cleanup.
            // Candidate calls are still found by the `_drop` spelling; the
            // binding's declared destructor symbol confirms them, which is why
            // an unrelated helper or alias cannot false-suppress cleanup.
            const bool destructor =
                owner && !owner->drop.empty() && owner->drop == t.text;
            if (destructor) {
              // The owner argument of the destructor call itself is not a
              // use-after-destroy use.
              suppressUseCheck_ = ownerTok;
              const bool repeated =
                  owner->explicitlyDropped &&
                  !dropsMutuallyExclusive(owner->lastDropTok, i);
              owner->explicitlyDropped = true;
              owner->lastDropTok = i;
              if (repeated) {
                // A second explicit destroy of the same binding on a path that
                // reaches both calls.  Diagnosed in every safe mode (warning by
                // default, error in STRICT); safe modes also turn the repeat
                // into a deterministic no-op so a destructor that is not
                // idempotent is not invoked twice.  LegacyC is left untouched.
                const bool redundant = owner->dropDischarged;
                if (!isDocumentedIdempotentOwner(owner->type))
                  strictDiag("resource '" + name +
                                 "' is explicitly dropped more than once",
                             t, "release each owner exactly once; a second drop "
                                "may free already-freed memory");
                if (mode_ != Mode::LegacyC) {
                  if (redundant)
                    // The earlier call ran on every path that reaches this one,
                    // so this call can only destroy a destroyed value.
                    edits_.push_back(
                        Edit{toks_[i].offset,
                             toks_[rp].offset + toks_[rp].text.size() -
                                 toks_[i].offset,
                             "(void)0", seq_++});
                  else if (!owner->dropState.empty())
                    // The earlier call was conditional: skip this one when its
                    // drop-state flag shows the destructor already ran.
                    emitExplicitDropState(i, rp, owner->dropState,
                                          /*skipIfDropped=*/true);
                }
              } else if (defer && !defer->conditional) {
                // Unconditional defer: its text *is* the scope-exit cleanup, so
                // suppress the automatic drop.  No source edit is needed (the
                // defer span is deleted from the output).
                owner->deferDropped = true;
              } else if (defer) {
                // Conditional defer: the explicit drop runs on one branch only.
                // Keep the automatic drop and fold a zeroing guard into the
                // re-emitted defer text so the true branch cannot double-free.
                foldConditionalDeferGuard(defer, rp, name);
              } else if (dropDominatesExit(id)) {
                // Every path that reaches the scope exit runs this call first,
                // so the automatic destructor is not emitted for this binding.
                owner->dropDischarged = true;
              } else {
                // Reached on some paths only: keep the automatic cleanup and
                // let it observe whether this call already destroyed the value.
                std::string state = ensureDropState(id);
                emitExplicitDropState(i, rp, state, /*skipIfDropped=*/false);
              }
            }
          } else {
            size_t amp = nextSig(lp);
            if (strict_ && mode_ != Mode::LegacyC && amp < toks_.size() &&
                toks_[amp].kind == TokKind::Identifier &&
                !borrowOwner(toks_[amp].text).empty())
              errorAt("explicit drop through alias '" + toks_[amp].text +
                          "' is not supported",
                      t, "call the destructor with the owner's address "
                         "directly");
          }
        }
      }
    }
    if (t.text == "cplus_move") {
      // Per-binding transfer state (never a name-keyed global set): a second
      // cplus_move of the same owner is diagnosed via `moveWarned`, and the
      // macro itself zeroes the caller so the second call cannot hand out the
      // same handle again.
      size_t lp = nextSig(i);
      if (isPunct(lp, "(")) {
        size_t arg = nextSig(lp);
        if (arg < toks_.size() && toks_[arg].kind == TokKind::Identifier &&
            hasLiveOwner(toks_[arg].text)) {
          OwnedVar *owner = ownerAt(findLiveOwner(toks_[arg].text));
          if (owner &&
              (owner->explicitlyDropped || owner->dropDischarged))
            strictDiag("move of destroyed resource '" + toks_[arg].text + "'",
                       toks_[arg],
                       "the handle was already released by its destructor");
          if (owner && owner->moveWarned)
            strictDiag("resource '" + toks_[arg].text +
                           "' is moved more than once",
                       toks_[arg]);
          if (owner) {
            owner->moveWarned = true;
            owner->movedByMove = true;
            owner->moved = true;
          }
          skipMoveArg_ = arg;
        }
      }
      atStmtStart_ = false;
      return;
    }
    if (i == skipMoveArg_) {
      skipMoveArg_ = kNPos;
      atStmtStart_ = false;
      return;
    }
    if (i == suppressUseCheck_) {
      suppressUseCheck_ = kNPos;
      atStmtStart_ = false;
      return;
    }
    if (i == skipReinit_) {
      skipReinit_ = kNPos;
      atStmtStart_ = false;
      return;
    }
    const DeclId usedId = findLiveOwner(t.text);
    const OwnedVar *used = ownerAt(usedId);
    const bool destroyed =
        used && (used->explicitlyDropped || used->dropDischarged);
    const size_t nextAfterUse = nextSig(i);
    const bool memberAccess = isPunct(nextAfterUse, ".") ||
                              isPunct(nextAfterUse, "->");
    const bool memberCall =
        memberAccess && isPunct(nextSig(nextSig(nextAfterUse)), "(");
    if (destroyed && mode_ != Mode::LegacyC && !memberCall &&
        (memberAccess || isPunct(nextAfterUse, "["))) {
      // The destructor has run on at least one path reaching this point, so
      // this direct field read or write touches a dead value.  A method call
      // instead re-arms the obligation below: a dropped C+ class value is a
      // valid empty object that append/reserve/copy_from can re-initialise.
      if (strict_)
        errorAt("use-after-destroy: use of destroyed resource '" + t.text + "'",
                t, "use the owner only before its destructor runs");
      else
        warningAt("use of destroyed resource '" + t.text + "'", t,
                  "use the owner only before its destructor runs");
    }
    if (destroyed && useReinitializes(i))
      rearmOwner(usedId, i);
    if (used && used->movedByMove && mode_ != Mode::LegacyC) {
      if (strict_)
        errorAt("use-after-move: use of moved-from resource '" + t.text + "'",
                t, "the handle was zeroed by cplus_move");
      else
        warningAt("use of moved-from resource '" + t.text + "'", t,
                  "the handle was zeroed by cplus_move");
    }
    const std::string borrowedOwner = borrowOwner(t.text);
    if (!borrowedOwner.empty()) {
      const OwnedVar *owner = ownerAt(findLiveOwner(borrowedOwner));
      if (owner && owner->moved)
        errorAt("borrow '" + t.text + "' of '" + borrowedOwner +
                    "' is used after that resource was moved",
                t, "re-borrow the new owner instead");
      if (owner && owner->explicitlyDropped && mode_ != Mode::LegacyC)
        errorAt("borrow '" + t.text + "' of '" + borrowedOwner +
                    "' is used after that resource was destroyed",
                t, "destroy '" + borrowedOwner +
                       "' after the last use of the borrow");
    }
    if (t.text == "return") {
      std::vector<DeclId> excluded;
      checkReturnValue(i, &excluded);
      std::string drops = dropsFor(0, scopes_.size(), excluded);
      if (!drops.empty())
        insertReturnCleanup(i, drops);
      atStmtStart_ = false;
      return;
    }
    if (t.text == "break" || t.text == "continue") {
      // `continue` targets a loop; a switch frame on top of the stack must be
      // skipped or the enclosing loop's owners would not be destroyed.
      std::string drops = loopExitDrops(t.text == "continue");
      if (!drops.empty())
        insertStatementCleanup(i, drops);
      atStmtStart_ = false;
      return;
    }
    if (t.text == "goto") {
      // Issue #183: a jump that leaves a scope with live owners runs their
      // drops at the goto site, before the branch.  `insertStatementCleanup`
      // wraps the jump in a block so an `if (c) goto L;` cannot capture the
      // injected call.  STRICT diagnostics stay fail-closed.
      std::string exitDrops = gotoExitDrops(i);
      if (!exitDrops.empty())
        insertStatementCleanup(i, exitDrops);
      // STRICT fails closed when a managed/resource owner is live at the jump,
      // and also when the jump skips an owner declaration: the label is then
      // reached with an uninitialised handle that the scope-exit drop reads.
      // A plain goto with no cleanup obligations is untouched.
      if (strict_ && mode_ != Mode::LegacyC && hasLiveOwners())
        errorAt("'goto' bypasses C+ cleanup; destructors may not run", t,
                "use structured control flow or an explicit cleanup call");
      else if (strict_ && mode_ != Mode::LegacyC && gotoSkipsOwner(i))
        errorAt("'goto' jumps over the declaration of a C+ owner; cleanup may "
                "run on an uninitialised handle",
                t, "declare owners before the jump, or use structured control "
                   "flow");
      else
        warningAt("'goto' bypasses C+ cleanup; destructors may not run", t,
                  "use structured control flow or an explicit cleanup call");
      atStmtStart_ = false;
      return;
    }
    if (t.text == "longjmp" ||
        (longjmpHelpers_.count(t.text) && isPunct(nextSig(i), "("))) {
      // A longjmp across a try/catch skips the CPlusExcGuard cleanup that
      // calls cplus_exception_pop(), leaving a stale thread-local exception
      // frame: a later throw outside any try would longjmp into the dead
      // handler.  Reject it like a throw that bypasses an owner.
      if (mode_ != Mode::LegacyC && hasExceptionBlock())
        errorAt("'longjmp' bypasses C+ exception handling; a try frame would "
                "remain active",
                t, "use throw/catch, or move the non-local jump outside the "
                   "try block");
      // Match the goto rule: STRICT rejects a non-local jump while a C+ owner
      // is live.  Plain-C longjmp is untouched -- analyzePlainC keeps its own
      // live-allocation rule, so no new diagnostic is emitted without owners.
      // A helper that contains the jump (e.g. `escape()`) is collected by
      // collectControlFlowHelpers(), so it is rejected at its call site when
      // an owner is live there, even though no owner is live inside the helper.
      else if (strict_ && mode_ != Mode::LegacyC && hasLiveOwners())
        errorAt("longjmp bypasses C+ cleanup; destructors may not run", t,
                "use structured control flow or an explicit cleanup call");
      atStmtStart_ = false;
      return;
    }
    if (t.text == "setjmp") {
      // The setjmp half of the non-local-jump rule: a protected block that
      // declares (or protects an already live) C+ owner would have its
      // scope-exit drop skipped by any longjmp to this environment.  No owner
      // means ordinary C compatibility, and LegacyC/DEFAULT stay permissive.
      if (strict_ && mode_ != Mode::LegacyC && setjmpSkipsOwner(i))
        errorAt("'setjmp' protects a C+ owner whose destructor would be "
                "skipped by a longjmp",
                t, "declare owners outside the protected region, or use "
                   "structured control flow");
      atStmtStart_ = false;
      return;
    }
    if (t.text == "throw") {
      // Exception lowering rewrites `throw` into cplus_exception_raise(), which
      // longjmps to the enclosing try frame.  That non-local jump skips the
      // scope-exit destructor of every owner declared inside that try block.
      // Diagnose here, before lowerExceptions() hides the spelling.  An owner
      // declared *before* the try survives to be cleaned up after the handler
      // and is deliberately not flagged (throwSkipsOwner()).
      if (mode_ != Mode::LegacyC && throwSkipsOwner())
        errorAt("'throw' bypasses C+ cleanup; destructors may not run", t,
                "release live owners before throwing, or declare the owner "
                "outside the try region");
      atStmtStart_ = false;
      return;
    }
    // A helper that contains `throw` is a non-local jump in every caller that
    // has an owner live inside its own try region, just like longjmpHelpers_.
    if (throwHelpers_.count(t.text) && isPunct(nextSig(i), "(")) {
      if (mode_ != Mode::LegacyC && throwSkipsOwner())
        errorAt("call through '" + t.text +
                    "' may throw and bypass C+ cleanup",
                t, "release live owners before calling a throwing helper");
      atStmtStart_ = false;
      return;
    }
    // Issue #47: the same non-local jump through a function pointer.  The
    // alias is recorded when the pointer is assigned a helper whose body
    // contains `throw`, so the call site sees the same evidence as a direct
    // call and is diagnosed in every non-legacy mode.
    if (throwAliases_.count(t.text) && isPunct(nextSig(i), "(")) {
      if (mode_ != Mode::LegacyC && throwSkipsOwner())
        errorAt("call through function pointer '" + t.text +
                    "' may throw and bypass C+ cleanup",
                t, "release live owners before calling a throwing helper");
      atStmtStart_ = false;
      return;
    }
    // An indirect call whose target cannot be resolved from this translation
    // unit may also throw.  STRICT fails closed while an owner inside a try
    // region is live; DEFAULT keeps accepting ordinary callbacks because it
    // makes no soundness claim (issue #47).
    if (strict_ && mode_ != Mode::LegacyC &&
        functionPointerVars_.count(t.text) &&
        !nonThrowingAliases_.count(t.text) && isPunct(nextSig(i), "(") &&
        throwSkipsOwner()) {
      errorAt("indirect call through '" + t.text +
                  "' may throw and bypass C+ cleanup",
              t, "call a known non-throwing function, or release live owners "
                 "before the indirect call");
      atStmtStart_ = false;
      return;
    }
    // A function declared `extern` here is defined (if at all) in another
    // translation unit: its body, and so its ability to throw, is invisible.
    // STRICT rejects such a call while a try-region owner is still live;
    // DEFAULT stays permissive (issue #47).
    if (strict_ && mode_ != Mode::LegacyC &&
        externalFunctions_.count(t.text) && isPunct(nextSig(i), "(") &&
        throwSkipsOwner()) {
      errorAt("call to external function '" + t.text +
                  "' may throw and bypass C+ cleanup",
              t, "declare a non-throwing contract, or release live owners "
                 "before the call");
      atStmtStart_ = false;
      return;
    }
    if ((t.text == "exit" || t.text == "_Exit" || t.text == "abort" ||
         t.text == "quick_exit" || t.text == "_exit" ||
         (terminationHelpers_.count(t.text) && isPunct(nextSig(i), "("))) &&
        strict_ && mode_ != Mode::LegacyC && hasLiveOwners()) {
      // Terminating the process never runs scope-exit destructors.  Emit a
      // diagnostic (no new ABI/runtime call) while an owner is still live.
      errorAt("'" + t.text + "' bypasses C+ cleanup; destructors may not run",
              t, "release live owners before terminating, or use structured "
                 "control flow");
      atStmtStart_ = false;
      return;
    }
    // Indirect termination: a function pointer last assigned a terminator /
    // longjmp helper, or a macro whose body is a terminator.  The direct-name
    // checks above cannot see these spellings.  The alias set is updated in
    // checkAssignment() as the token scan advances, so a later reassignment to
    // a normal function removes the alias and avoids a false positive.
    {
      auto mit = terminationMacros_.find(t.text);
      bool indirectCall = terminationAliases_.count(t.text) != 0 ||
                          (mit != terminationMacros_.end() &&
                           (!mit->second || isPunct(nextSig(i), "(")));
      if (indirectCall && strict_ && mode_ != Mode::LegacyC &&
          hasLiveOwners()) {
        errorAt("call through '" + t.text +
                    "' may bypass C+ cleanup; destructors may not run",
                t, "release live owners before a non-returning call, or use "
                   "structured control flow");
        atStmtStart_ = false;
        return;
      }
    }
    if (t.text == "for" || t.text == "while" || t.text == "do" ||
        t.text == "switch") {
      // The `while` in `do { ... } while (c);` closes that `do` frame.  The
      // state is on the frame itself (issue #228): a nested `while` or `do`
      // inside the body cannot clear it, so it pushes its own frame and `break`
      // inside it targets the correct body.
      if (t.text == "while" && !loops_.empty() && loops_.back().isDo &&
          loops_.back().bodyClosed) {
        loops_.pop_back();
      } else {
        LoopInfo l;
        l.stackSizeAtKeyword = scopes_.size();
        l.isSwitch = t.text == "switch";
        l.isDo = t.text == "do";
        loops_.push_back(l);
      }
      atStmtStart_ = false;
      return;
    }

    if (atStmtStart_ && inFunction_ && parenDepth_ == 0) {
      size_t ownedBefore = obligations_;
      tryResourceDeclaration(i);
      if (obligations_ == ownedBefore)
        tryBorrowDeclaration(i);
    }
    atStmtStart_ = false;
  }

  void insertBefore(const Token &t, const std::string &drops) {
    std::string text = drops;
    text += "\n#line " + std::to_string(t.line) + " \"" +
            quoteFile(filename_) + "\"\n";
    edits_.push_back(Edit{t.offset, 0, text, seq_++});
  }

  /// Wrap `return`/`break`/`continue` in a compound statement so that
  /// injecting cleanup cannot change how an enclosing `if`/`else` binds.
  /// Evaluate the return expression before running cleanup: cleanup may null
  /// owning locals, so `return xs[0];` must read xs first.
  void insertReturnCleanup(size_t keywordIdx, const std::string &drops) {
    size_t semi = statementEnd(keywordIdx);
    if (semi == kNPos) {
      strictDiag("cannot place cleanup before this statement",
                 toks_[keywordIdx]);
      return;
    }
    size_t exprStart = nextSig(keywordIdx);
    if (exprStart >= semi) { // `return;`
      insertStatementCleanup(keywordIdx, drops);
      return;
    }
    std::string expr = joinTokens(exprStart, semi);
    std::string replacement = "{ __typeof__(" + expr +
                              ") __cplus_ret = (" + expr + "); " + drops +
                              " return __cplus_ret;";
    edits_.push_back(Edit{toks_[keywordIdx].offset,
                          toks_[semi].offset - toks_[keywordIdx].offset,
                          replacement, seq_++});
    edits_.push_back(
        Edit{toks_[semi].offset + toks_[semi].text.size(), 0, " }", seq_++});
  }

  void insertStatementCleanup(size_t keywordIdx, const std::string &drops) {
    size_t semi = statementEnd(keywordIdx);
    if (semi == kNPos) {
      strictDiag("cannot place cleanup before this statement",
                 toks_[keywordIdx]);
      return;
    }
    edits_.push_back(
        Edit{toks_[keywordIdx].offset, 0, "{ " + drops, seq_++});
    edits_.push_back(
        Edit{toks_[semi].offset + toks_[semi].text.size(), 0, " }", seq_++});
  }

  /// The innermost live binding named `name`, or an invalid DeclId.  The
  /// per-name stack is pushed by registerOwned() and popped by closeScope(), so
  /// a shadowing inner declaration hides the outer one exactly while its scope
  /// is open and the outer binding is visible again once it closes.
  DeclId findLiveOwner(const std::string &name) const {
    auto it = liveByName_.find(name);
    if (it == liveByName_.end() || it->second.empty())
      return DeclId{};
    return it->second.back();
  }

  /// True when a binding with the same name is live in a deeper scope, so its
  /// name no longer denotes this binding at the current point.
  bool isShadowed(DeclId id) const {
    const OwnedVar *v = ownerAt(id);
    if (!v)
      return false;
    auto it = liveByName_.find(v->name);
    if (it == liveByName_.end() || it->second.empty())
      return false;
    const DeclId top = it->second.back();
    return !(top.scope == id.scope && top.var == id.var);
  }

  /// Saved reference to a binding whose name is shadowed at the drop point.
  /// A `return` inside a shadowing block must destroy the enclosing owner, but
  /// the emitted C name resolves to the inner object, so the address is saved
  /// at the point where the name still meant the outer binding.  Returns an
  /// empty string when that is impossible (deferred cleanup text is copied
  /// verbatim and cannot be rewritten to use a saved address).
  std::string ensureEscapeAlias(DeclId id) {
    OwnedVar *v = ownerAt(id);
    if (!v)
      return std::string();
    if (!v->escapeAlias.empty())
      return v->escapeAlias;
    if (v->isDefer)
      return std::string(); // deferText is verbatim; no rewritable reference
    if (!v->managed && v->type.empty())
      return std::string(); // no type name available to declare the address
    // Emit the saved address immediately before the declaration that shadows
    // this binding: at that offset `&name` still denotes this object.
    auto it = liveByName_.find(v->name);
    if (it == liveByName_.end())
      return std::string();
    const DeclId shadow = it->second.back();
    const OwnedVar *inner = ownerAt(shadow);
    if (!inner || inner->declOffset == kNPos)
      return std::string();
    std::string alias =
        "__cplus_shadow_" + std::to_string(++shadowCounter_) + "_" + v->name;
    std::string decl = v->managed
                           ? "void *" + alias + " = (void *)" + v->name + "; "
                           : v->type + " *" + alias + " = &" + v->name + "; ";
    edits_.push_back(Edit{inner->declOffset, 0, decl, seq_++});
    v->escapeAlias = alias;
    return alias;
  }

  bool hasLiveOwner(const std::string &name) const {
    return findLiveOwner(name).valid();
  }

  const OwnedVar *ownerAt(DeclId id) const {
    if (!id.valid() || id.scope >= scopes_.size())
      return nullptr;
    const auto &vars = scopes_[id.scope].vars;
    if (id.var >= vars.size())
      return nullptr;
    return &vars[id.var];
  }

  OwnedVar *ownerAt(DeclId id) {
    return const_cast<OwnedVar *>(
        static_cast<const Lowering *>(this)->ownerAt(id));
  }

  /// The owner a `T *p = &owner;` alias in scope `scopeIdx` borrows, or empty.
  std::string borrowOwner(const std::string &alias) const {
    for (size_t p = scopes_.size(); p > 0; --p) {
      const auto &b = scopes_[p - 1].borrows;
      auto it = b.find(alias);
      if (it != b.end())
        return it->second;
    }
    return std::string();
  }

  /// `hasLiveOwners` answers "is any destructor still pending?".  The scope
  /// stack is the only record of ownership now; the old function-wide `owned_`
  /// map kept entries for bindings whose scope had already closed.
  bool hasLiveOwners() const {
    for (const auto &s : scopes_)
      if (!s.vars.empty())
        return true;
    return false;
  }

  /// Classify the block opened at `openBrace` for dropDominatesExit(): 0 = plain
  /// block, 1 = body of a control statement, 2 = body of a `switch`.
  int blockKind(size_t openBrace) const {
    size_t p = prevSig(openBrace);
    if (p == kNPos)
      return 0;
    if (isIdent(p, "else") || isIdent(p, "do"))
      return 1;
    if (!isPunct(p, ")"))
      return 0;
    size_t open = matchingParenBackward(p);
    if (open == kNPos)
      return 0;
    size_t keyword = prevSig(open);
    if (isIdent(keyword, "switch"))
      return 2;
    return isIdent(keyword, "if") || isIdent(keyword, "for") ||
                   isIdent(keyword, "while")
               ? 1
               : 0;
  }

  /// Does the `{` at `openBrace` open a try/catch body?  Exception lowering
  /// consumes these braces and turns them into a setjmp/longjmp frame, so
  /// they are the boundary a `throw` unwinds out of.
  bool isExceptionBlockOpen(size_t openBrace) const {
    size_t p = prevSig(openBrace);
    for (size_t steps = 0; p != kNPos && steps < 8; ++steps) {
      if (isIdent(p, "try") || isIdent(p, "catch"))
        return true;
      if (isPunct(p, ";") || isPunct(p, "{") || isPunct(p, "}"))
        return false;
      p = prevSig(p);
    }
    return false;
  }

  /// Does the `{` at `openBrace` open a `catch (...) { ... }` body?  A throw
  /// inside a catch clause propagates to the next enclosing try, not to the
  /// try whose handler is running, so it must not stop the boundary search.
  bool isCatchBlockOpen(size_t openBrace) const {
    size_t p = prevSig(openBrace);
    for (size_t steps = 0; p != kNPos && steps < 12; ++steps) {
      if (isIdent(p, "catch"))
        return true;
      if (isIdent(p, "try"))
        return false;
      if (isPunct(p, ";") || isPunct(p, "{") || isPunct(p, "}"))
        return false;
      p = prevSig(p);
    }
    return false;
  }

  /// True when any try/catch body encloses this point, i.e. a runtime
  /// CPlusExceptionFrame is live (or a catch handler's guard is).  A plain
  /// C `longjmp` across it skips the cleanup attribute that calls
  /// cplus_exception_pop(), leaving the thread-local frame stale.
  bool hasExceptionBlock() const {
    for (const auto &s : scopes_)
      if (s.exceptionBlock)
        return true;
    return false;
  }

  /// True when a `throw` (or a call to a throwing helper) at this point would
  /// skip a destructor that would otherwise run.  Owners declared inside the
  /// innermost enclosing try/catch block are lost to the longjmp; an owner
  /// declared before that block survives and is still cleaned up normally
  /// after the handler, so it must not trigger a diagnostic.  With no
  /// enclosing try the throw is unhandled and skips every live owner.
  /// A catch clause is not an unwinding boundary: a throw raised there is not
  /// caught by its own try, so the search continues outward past it.
  bool throwSkipsOwner() const {
    size_t boundary = 0;
    for (size_t p = scopes_.size(); p > 0; --p) {
      if (scopes_[p - 1].catchBlock)
        continue;
      if (scopes_[p - 1].exceptionBlock) {
        boundary = p - 1;
        break;
      }
    }
    for (size_t p = boundary; p < scopes_.size(); ++p)
      for (const auto &v : scopes_[p].vars)
        // Pending cleanup means the automatic drop is still emitted on some
        // path: not just a binding that was never dropped, but also one whose
        // explicit drop was conditional (a guarded drop-state cleanup remains)
        // or still inside a `defer`.
        if (!v.deferDropped && !v.dropDischarged && !v.movedByMove)
          return true;
    return false;
  }

  /// Cleanup calls for scopes [from, to), innermost first, and within one
  /// scope in reverse declaration order.  `exclude` names the bindings whose
  /// ownership has been transferred and must not be destroyed here; each is an
  /// identity, not a name, so the outer binding of a shadowed name is still
  /// destroyed by its own scope exit.  Issue #238: a non-bare return such as
  /// `return (c ? r1 : r2);` transfers one of several candidates, so more
  /// than one binding may need excluding.
  ///
  /// Issue #68: there is deliberately no translation-unit-wide set of moved
  /// *names* here.  Transfers are recorded on the binding itself (`moved` /
  /// `movedByMove`) and the caller's handle is zeroed at the transfer site, so
  /// an unrelated later binding with the same spelling still gets its drop and
  /// a move on an untaken branch cannot suppress cleanup on the other path.
  ///
  /// An explicit destructor suppresses the automatic drop only when it
  /// provably dominates every later exit (`dropDischarged`); a drop on one
  /// branch alone would leak on the other, so in that case the cleanup is kept
  /// and guarded by the binding's drop-state flag instead.  A drop embedded in
  /// `defer` needs no separate drop either, because that text is itself the
  /// scope-exit cleanup.
  std::string dropsFor(size_t from, size_t to,
                       const std::vector<DeclId> &exclude) {
    std::string out;
    for (size_t p = to; p > from; --p) {
      const auto &vars = scopes_[p - 1].vars;
      for (size_t k = vars.size(); k > 0; --k) {
        const DeclId id{p - 1, k - 1};
        const OwnedVar &v = vars[k - 1];
        // `dropDischarged`: an unconditional explicit destructor already ran,
        // so emitting the automatic one here would destroy the value twice.
        bool transferred = v.deferDropped || v.dropDischarged;
        for (const DeclId &x : exclude) {
          if (x.scope == p - 1 && x.var == k - 1) {
            transferred = true;
            break;
          }
        }
        if (transferred)
          continue;
        // At a scope exit the name may already denote an inner shadow, so the
        // drop has to go through the saved address instead.  This only matters
        // for a `return` that leaves several scopes at once; closeScope() and
        // break/continue drops never cross a shadow boundary.
        const bool shadowed = isShadowed(id);
        const std::string alias = shadowed ? ensureEscapeAlias(id) : std::string();
        if (shadowed && alias.empty()) {
          // Cannot name the object and cannot save a usable reference: emitting
          // a drop by name would destroy the INNER object.  Leak rather than
          // corrupt, and say so.
          strictDiag("cleanup for shadowed owner '" + v.name +
                         "' cannot be emitted at this exit",
                     toks_[0]);
          continue;
        }
        if (v.isDefer)
          out += v.deferText + "; ";
        else if (v.managed)
          out += shadowed ? "cplus_release(" + alias + "); "
                          : "cplus_release(" + v.name + "); " + v.name +
                                " = NULL; ";
        else if (!v.dropState.empty())
          // An explicit destroy may or may not have run on this path, so the
          // automatic one is emitted only while the drop-state flag is clear.
          out += "if (!" + v.dropState + ") " + v.drop + "(" +
                 (shadowed ? alias : "&" + v.name) + "); ";
        else
          out += v.drop + "(" + (shadowed ? alias : "&" + v.name) + "); ";
      }
    }
    return out;
  }

  std::string loopExitDrops(bool continueStmt = false) {
    if (loops_.empty())
      return std::string();
    size_t p = loops_.size() - 1;
    if (continueStmt) {
      // `continue` never targets a switch; walk past switch frames so owners
      // of the enclosing loop body still get destroyed.
      while (p > 0 && loops_[p].isSwitch)
        --p;
      if (loops_[p].isSwitch)
        return std::string(); // no enclosing loop
    }
    const LoopInfo &l = loops_[p];
    size_t from = l.bodyPos >= 0 ? static_cast<size_t>(l.bodyPos)
                                 : l.stackSizeAtKeyword;
    if (from > scopes_.size())
      from = scopes_.size();
    return dropsFor(from, scopes_.size(), {});
  }

  /// Issue #238: find the owner(s) whose value IS the result of a return
  /// expression.  A bare `return x;` is the common case, but parentheses and
  /// a conditional expression also produce the owner itself and therefore
  /// transfer it.  An expression that only reads through an owner
  /// (`return x[0];`, `return f(x);`) is not a transfer and must keep its
  /// normal scope-exit cleanup.  Nested groups are skipped when locating the
  /// top-level `? :` so a condition containing `?` cannot split the value
  /// branches incorrectly.
  void collectTransferredOwners(size_t from, size_t to,
                                std::vector<DeclId> *out) const {
    // Token ranges split at `?`/`:` land on surrounding whitespace; trim it
    // so a one-token value branch is still recognized as an identifier.
    while (from < to && isTrivia(from))
      ++from;
    while (to > from && isTrivia(to - 1))
      --to;
    while (from < to && isPunct(from, "(") && matchingParen(from) == to - 1) {
      ++from;
      --to;
    }
    if (from >= to)
      return;

    size_t question = kNPos;
    size_t colon = kNPos;
    int nested = 0;
    for (size_t k = from; k < to; ++k) {
      if (isPunct(k, "(") || isPunct(k, "[") || isPunct(k, "{")) {
        ++nested;
      } else if (isPunct(k, ")") || isPunct(k, "]") || isPunct(k, "}")) {
        if (nested > 0)
          --nested;
      } else if (nested == 0 && isPunct(k, "?")) {
        if (question == kNPos)
          question = k;
      } else if (nested == 0 && isPunct(k, ":") && question != kNPos &&
                 colon == kNPos) {
        colon = k;
      }
    }
    if (question != kNPos && colon != kNPos && colon > question + 1 &&
        colon + 1 < to) {
      collectTransferredOwners(question + 1, colon, out);
      collectTransferredOwners(colon + 1, to, out);
      return;
    }

    if (to != from + 1 || toks_[from].kind != TokKind::Identifier)
      return;
    DeclId id = findLiveOwner(toks_[from].text);
    const OwnedVar *owner = ownerAt(id);
    if (!owner || owner->managed)
      return;
    for (const DeclId &existing : *out)
      if (existing.scope == id.scope && existing.var == id.var)
        return;
    out->push_back(id);
  }

  void checkReturnValue(size_t i, std::vector<DeclId> *excluded) {
    size_t semi = statementEnd(i);
    if (semi == kNPos)
      return;
    size_t first = nextSig(i);
    if (first >= semi)
      return; // `return;`

    // Keep the direct managed-pointer escape diagnostic (issue #26).  Borrow
    // escapes through larger expressions are reported by AstSafetyCheck.
    if (nextSig(first) == semi && toks_[first].kind == TokKind::Identifier) {
      DeclId id = findLiveOwner(toks_[first].text);
      OwnedVar *owner = ownerAt(id);
      if (owner && owner->managed) {
        Diag d;
        d.level = DiagLevel::Error;
        d.message = "managed pointer '" + owner->name +
                    "' cannot escape its owning scope";
        d.file = filename_;
        d.line = toks_[first].line;
        d.column = toks_[first].column;
        d.help = "managed memory is released at scope exit; copy the data or "
                 "use an explicit resource";
        diags_.report(std::move(d));
        return;
      }
    }

    // Returning a resource local transfers ownership to the caller.  The
    // local's normal scope-exit cleanup is unreachable after the return, so
    // no move expression is needed; emitting one would only add a memset on
    // every returned value and block optimisation of the caller's loop.
    collectTransferredOwners(first, semi, excluded);
    for (const DeclId &id : *excluded) {
      OwnedVar *owner = ownerAt(id);
      if (!owner)
        continue;
      if (owner->explicitlyDropped || owner->dropDischarged)
        strictDiag("return of destroyed resource '" + owner->name + "'",
                   toks_[first],
                   "the handle was already released by its destructor");
      owner->moved = true;
    }
  }

  /// True when the assignment at `eq` is not unconditional straight-line code
  /// in the function body: it sits in a nested block or is controlled by a
  /// bare `if`/`else`/loop/`switch`/`do` header.  A typed function-pointer
  /// binding is only a proved non-throwing target when every execution path
  /// reaches the same assignment.
  bool assignmentIsConditional(size_t eq) const {
    if (scopes_.empty() || !scopes_.back().functionBody)
      return true;
    int paren = 0;
    for (size_t k = eq; k > 0;) {
      size_t p = prevSig(k);
      if (p == kNPos)
        break;
      if (isPunct(p, ")")) {
        ++paren;
      } else if (isPunct(p, "(")) {
        if (paren > 0) {
          --paren;
          if (paren == 0) {
            size_t kw = prevSig(p);
            if (kw != kNPos &&
                (isIdent(kw, "if") || isIdent(kw, "for") ||
                 isIdent(kw, "while") || isIdent(kw, "switch")))
              return true;
          }
        }
      } else if (paren == 0) {
        if (isPunct(p, ";") || isPunct(p, "{") || isPunct(p, "}"))
          return false;
        if (isIdent(p, "else") || isIdent(p, "do"))
          return true;
      }
      k = p;
    }
    return false;
  }

  /// True when the initializer or assignment source in [begin, end) can
  /// evaluate to a live resource owner by value (RES-4). Looks through
  /// parentheses, conditional arms and the right operand of a comma operator.
  /// A `cplus_move(...)` transfer, an address-of borrow and a member or
  /// subscript read are not copies.
  bool implicitCopySource(size_t begin, size_t end,
                          std::string &source) const {
    while (begin < end && isTrivia(begin))
      ++begin;
    while (begin < end && isPunct(begin, "(")) {
      size_t close = matchingParen(begin);
      if (close == kNPos || close >= end)
        break;
      if (nextSig(close) < end)
        break;
      begin = nextSig(begin);
      while (begin < end && isTrivia(begin))
        ++begin;
      end = close;
    }
    if (begin == kNPos || begin >= end)
      return false;
    if (isPunct(begin, "{"))
      return false; // GNU statement expression: not a plain copy
    int paren = 0, brack = 0, brace = 0;
    size_t qmark = kNPos, colon = kNPos, comma = kNPos;
    for (size_t k = begin; k < end; ++k) {
      const std::string &t = toks_[k].text;
      if (t == "(")
        ++paren;
      else if (t == ")" && paren > 0)
        --paren;
      else if (t == "[")
        ++brack;
      else if (t == "]" && brack > 0)
        --brack;
      else if (t == "{")
        ++brace;
      else if (t == "}" && brace > 0)
        --brace;
      if (paren || brack || brace)
        continue;
      if (t == "?" && qmark == kNPos)
        qmark = k;
      else if (t == ":" && qmark != kNPos && colon == kNPos)
        colon = k;
      else if (t == ",")
        comma = k;
    }
    if (comma != kNPos)
      return implicitCopySource(comma + 1, end, source);
    if (qmark != kNPos && colon != kNPos) {
      std::string first;
      if (implicitCopySource(qmark + 1, colon, first)) {
        source = first;
        return true;
      }
      return implicitCopySource(colon + 1, end, source);
    }
    const Token &t = toks_[begin];
    if (t.kind != TokKind::Identifier || t.text == "cplus_move")
      return false;
    size_t nxt = nextSig(begin);
    if (nxt != kNPos && nxt < end &&
        (isPunct(nxt, ".") || isPunct(nxt, "->") || isPunct(nxt, "[") ||
         isPunct(nxt, "(") || isPunct(nxt, "=") || isPunct(nxt, "+=") ||
         isPunct(nxt, "-=") || isPunct(nxt, "*=") || isPunct(nxt, "/=") ||
         isPunct(nxt, "%=") || isPunct(nxt, "&=") || isPunct(nxt, "|=") ||
         isPunct(nxt, "^=") || isPunct(nxt, "<<=") || isPunct(nxt, ">>=") ||
         isPunct(nxt, "++") || isPunct(nxt, "--")))
      return false;
    if (!hasLiveOwner(t.text))
      return false;
    source = t.text;
    return true;
  }

  void checkAssignment(size_t i) {
    // Track function-pointer aliases of process terminators / longjmp helpers.
    // A call through such an alias never returns, so any cleanup injected after
    // it is dead code.  Reassignment to a non-terminator clears the alias, so
    // this stays conservative without flagging ordinary function pointers.
    {
      size_t target = findAssignmentTarget(i);
      if (target != kNPos && toks_[target].kind == TokKind::Identifier) {
        size_t rhs = nextSig(i);
        if (isPunct(rhs, "&"))
          rhs = nextSig(rhs);
        if (rhs < toks_.size() && toks_[rhs].kind == TokKind::Identifier &&
            isTerminationName(toks_[rhs].text))
          terminationAliases_.insert(toks_[target].text);
        else
          terminationAliases_.erase(toks_[target].text);
        // A function pointer bound to a helper whose body contains `throw`
        // has the same non-local-jump effect at its call site (issue #47).
        // Only an unconditional reassignment to a normal function clears the
        // alias: a branch-local assignment leaves another path with the
        // throwing target, so the conservative flag must be retained.
        const bool conditional = assignmentIsConditional(i);
        if (rhs < toks_.size() && toks_[rhs].kind == TokKind::Identifier &&
            throwHelpers_.count(toks_[rhs].text))
          throwAliases_.insert(toks_[target].text);
        else if (!conditional)
          throwAliases_.erase(toks_[target].text);
        // A pointer assigned a non-throwing function defined in this TU has a
        // resolvable target, but only when the assignment is unconditional
        // straight-line code: a branch-local assignment leaves another path
        // with a different (or uninitialised) target, so it must fail closed.
        if (rhs < toks_.size() && toks_[rhs].kind == TokKind::Identifier &&
            definedFunctions_.count(toks_[rhs].text) &&
            !throwHelpers_.count(toks_[rhs].text) && !assignmentIsConditional(i))
          nonThrowingAliases_.insert(toks_[target].text);
        else
          nonThrowingAliases_.erase(toks_[target].text);
      }
    }

    size_t lhs = prevSig(i);
    if (lhs == kNPos || toks_[lhs].kind != TokKind::Identifier)
      return;
    DeclId lhsId = findLiveOwner(toks_[lhs].text);
    OwnedVar *lhsOwner = ownerAt(lhsId);
    if (!lhsOwner) {
      // Storing a live owner into a global or an out-parameter lets its
      // lifetime escape the scope that will release it.  `return owner;` is
      // checked separately (a return transfers ownership); an assignment does
      // not, so STRICT rejects it rather than emitting a later use-after-free.
      size_t rhs = nextSig(i);
      if (rhs < toks_.size() && toks_[rhs].kind == TokKind::Identifier &&
          hasLiveOwner(toks_[rhs].text) &&
          (globalNames_.count(toks_[lhs].text) ||
           currentParams_.count(toks_[lhs].text)) &&
          strict_ && mode_ != Mode::LegacyC)
        errorAt("resource '" + toks_[rhs].text +
                    "' escapes through global/out-parameter '" +
                    toks_[lhs].text + "'",
                toks_[lhs],
                "copy the data instead of storing the owner, or transfer it "
                "explicitly");
      return;
    }

    // `*p = ...` and `p->field = ...` modify the pointee, not the owner.
    size_t before = prevSig(lhs);
    if (before != kNPos &&
        (isPunct(before, "*") || isPunct(before, ".") ||
         isPunct(before, "->")))
      return;

    size_t rhs = nextSig(i);
    if (rhs < toks_.size() && toks_[rhs].kind == TokKind::Identifier) {
      DeclId rhsId = findLiveOwner(toks_[rhs].text);
      if (rhsId.valid()) {
        const OwnedVar *rhsOwner = ownerAt(rhsId);
        errorAt("resource '" + lhsOwner->name + "' cannot be copied from '" +
                    rhsOwner->name + "'",
                toks_[lhs],
                "transfer ownership with cplus_move(" + rhsOwner->name +
                    ")");
        return;
      }
    }
    if (toks_[i].text == "=" && rhs != kNPos) {
      size_t semi = statementEnd(i);
      std::string src;
      if (semi != kNPos && implicitCopySource(rhs, semi, src)) {
        errorAt("resource '" + lhsOwner->name + "' cannot be copied from '" +
                    src + "'",
                toks_[lhs],
                "transfer ownership with cplus_move(" + src + ")");
        return;
      }
    }
    if (lhsOwner->managed) {
      errorAt("managed pointer '" + lhsOwner->name + "' cannot be reassigned",
              toks_[lhs],
              "managed memory is released exactly once at scope exit");
      return;
    }
    if (!lhsOwner->drop.empty() &&
        lhsOwner->type.rfind("__cplus_stl_", 0) == 0 &&
        toks_[i].text == "=" &&
        (before == kNPos || isPunct(before, ";") || isPunct(before, "{") ||
         isPunct(before, "}"))) {
      size_t semi = statementEnd(i);
      bool selfRef = false;
      if (semi != kNPos) {
        for (size_t k = i + 1; k < semi; ++k) {
          if (toks_[k].kind == TokKind::Identifier &&
              toks_[k].text == lhsOwner->name) {
            selfRef = true;
            break;
          }
        }
      }
      if (semi != kNPos && !selfRef) {
        edits_.push_back(Edit{
            toks_[lhs].offset, 0,
            "{ " + lhsOwner->drop + "(&" + lhsOwner->name +
                "); (void)cplus_zero(&" + lhsOwner->name + ", sizeof(" +
                lhsOwner->name + ")); } ",
            seq_++});
      }
    }
  }

  void tryResourceDeclaration(size_t i) {
    size_t typeIdx = i;
    if (isIdent(i, "struct") || isIdent(i, "union"))
      typeIdx = nextSig(i);
    if (typeIdx >= toks_.size() || toks_[typeIdx].kind != TokKind::Identifier)
      return;
    if (!resourceTypes_.count(toks_[typeIdx].text))
      return;

    size_t nameIdx = nextSig(typeIdx);
    if (nameIdx >= toks_.size() || toks_[nameIdx].kind != TokKind::Identifier)
      return;
    size_t after = nextSig(nameIdx);
    if (isPunct(after, "("))
      return; // function returning a resource type; not a local

    // Borrowed pointers are not owned by this scope.  An array of owners is
    // not tracked either (no per-element destructor is generated), so fail
    // closed in STRICT instead of silently leaving every element undropped.
    // DEFAULT only warns: a program that drops each element by hand is still
    // accepted there, since the linear scan cannot prove the array is leaked.
    if (isPunct(after, "[")) {
      strictDiag("array of resource type '" + toks_[typeIdx].text +
                     "' has no automatic element cleanup",
                 toks_[nameIdx],
                 "drop each element explicitly, or use a managed allocation");
      return;
    }
    if (isPunct(after, "*"))
      return;

    size_t semi = statementEnd(nameIdx);
    if (semi == kNPos)
      return;

    const std::string name = toks_[nameIdx].text;
    // A constructor's return temporary transfers ownership to its caller.
    if (name == "_cplus_self") return;
    // No "already owned" early return here: a declaration may not be skipped
    // because an *enclosing* scope owns the same name.  registerOwned() still
    // deduplicates the same declaration being discovered twice (type scan and
    // ownership marker) inside one scope, so removing this guard cannot create
    // a second obligation for one binding.

    // Multi-declarator statements are rejected: each owning variable must
    // have its own declaration so cleanup order is unambiguous.
    int paren = 0, bracket = 0, brace = 0;
    size_t eq = kNPos;
    for (size_t k = nameIdx + 1; k < semi; ++k) {
      if (isPunct(k, "("))
        ++paren;
      else if (isPunct(k, ")"))
        --paren;
      else if (isPunct(k, "["))
        ++bracket;
      else if (isPunct(k, "]"))
        --bracket;
      // A comma inside an aggregate initializer (`Outer x = {{1}, 10};`) is
      // a field separator, not a second declarator.
      else if (isPunct(k, "{"))
        ++brace;
      else if (isPunct(k, "}"))
        --brace;
      else if (isPunct(k, "=") && paren == 0 && bracket == 0 && brace == 0) {
        // Record the first initializer but KEEP scanning: a comma after it
        // is still a second declarator. Breaking here let `R a={1}, b={2};`
        // through with neither destructor emitted.
        if (eq == kNPos)
          eq = k;
      } else if (isPunct(k, ",") && paren == 0 && bracket == 0 && brace == 0) {
        errorAt("declare one owning resource per statement", toks_[k]);
        return;
      }
    }

    // A resource local initialised from a call that receives a live owner by
    // value duplicates the handle (e.g. `R b = dupr(a);`): the callee's
    // parameter and the new local both own it, so two destructors run.  STRICT
    // rejects this; `cplus_move` is the only sanctioned transfer expression.
    if (eq != kNPos) {
      size_t init = nextSig(eq);
      if (init < semi && toks_[init].kind == TokKind::Identifier &&
          toks_[init].text != "cplus_move") {
        size_t lp = nextSig(init);
        if (isPunct(lp, "(")) {
          size_t rp = matchingParen(lp);
          if (rp != kNPos && rp <= semi) {
            for (size_t k = lp + 1; k < rp; ++k) {
              if (toks_[k].kind != TokKind::Identifier ||
                  !hasLiveOwner(toks_[k].text) || toks_[k].text == name)
                continue;
              size_t afterArg = nextSig(k);
              if (isPunct(afterArg, ".") || isPunct(afterArg, "->") ||
                  isPunct(afterArg, "[") || isPunct(prevSig(k), "&"))
                continue; // field read or borrow, not a by-value copy
              if (strict_ && mode_ != Mode::LegacyC)
                errorAt("resource '" + toks_[k].text +
                            "' cannot be copied into a call returning an owner",
                        toks_[k],
                        "transfer ownership with cplus_move(" +
                            toks_[k].text + ") instead");
              break;
            }
          }
        }
      }
    }

    if (eq == kNPos) {
      // A resource local without an initialiser is zero-initialised so that
      // its destructor observes a well-defined empty handle.
      edits_.push_back(Edit{toks_[semi].offset, 0, " = {0}", seq_++});
    }

    OwnedVar v;
    v.name = name;
    v.type = toks_[typeIdx].text;
    v.drop = v.type + "_drop";
    v.declOffset = toks_[typeIdx].offset;
    v.line = toks_[nameIdx].line;
    v.column = toks_[nameIdx].column;
    registerOwned(v);
  }

  /// Record `T *p = &owner;` and `T *p = managed_owner;` as borrows of a
  /// local resource or managed allocation.  This is a deliberately small
  /// borrow checker: it catches dangling escapes and use-after-move, not
  /// aliasing or general lifetime relationships.
  bool tryBorrowDeclaration(size_t i) {
    size_t star = nextSig(i);
    if (!isPunct(star, "*"))
      return false;
    size_t name = nextSig(star);
    if (name >= toks_.size() || toks_[name].kind != TokKind::Identifier)
      return false;
    size_t eq = nextSig(name);
    if (!isPunct(eq, "="))
      return false;
    size_t init = nextSig(eq);
    bool addressOf = isPunct(init, "&");
    size_t ownerIdx = addressOf ? nextSig(init) : init;
    if (ownerIdx >= toks_.size() ||
        toks_[ownerIdx].kind != TokKind::Identifier)
      return false;
    if (!hasLiveOwner(toks_[ownerIdx].text))
      return false;
    const DeclId ownerId = findLiveOwner(toks_[ownerIdx].text);
    const OwnedVar *owner = ownerAt(ownerId);
    if (addressOf && owner &&
        (owner->explicitlyDropped || owner->dropDischarged)) {
      strictDiag("borrow of destroyed resource '" + toks_[ownerIdx].text +
                     "'",
                 toks_[ownerIdx],
                 "the handle was already released by its destructor");
      // A borrow declaration is not a re-initialisation: keep the destroyed
      // state so the scope-exit drop does not destroy the value again.
      skipReinit_ = ownerIdx;
    }
    scopes_.back().borrows[toks_[name].text] = toks_[ownerIdx].text;
    return true;
  }

  // --- plain-C lifetime checks ----------------------------------------------
  //
  // The checks below cover the raw `malloc`/`fopen` patterns that occur in
  // ordinary C, where no C+ ownership marker exists.  They are deliberately
  // token-level and conservative so that valid C is never rejected:
  //
  //   * a leak is only reported at an explicit `return` that is reached while
  //     an allocation is still live on the linear token path (free/fclose
  //     removes it from the live set; a null-check guard suppresses the
  //     report), and only when the pointer is a local that neither escapes
  //     via return nor via an out-parameter;
  //   * `longjmp` is only escalated when an allocation is live;
  //   * a `FILE*` is only flagged for fclose/use when it came from `fopen`
  //     in this function and was actually tracked.
  //
  // Everything here is disabled in LegacyC mode.  STRICT mode turns the
  // leak/longjmp findings into errors; the definite-UB findings are always
  // errors in safe modes.

  enum class AllocKind { Malloc, Fopen };

  struct RawAlloc {
    AllocKind kind = AllocKind::Malloc;
    bool possiblyNull = false;
    bool escaped = false;   // returned or stored through an out-parameter
    bool reported = false;  // avoid a cascade of leak reports for one alloc
    unsigned line = 0;
    unsigned column = 0;
  };

  struct LocalVar {
    int scopeIndex = 0;  // index into the scope stack where it was declared
    bool isPointer = false;
    bool isArray = false;
    bool isStatic = false;
  };

  size_t matchingParen(size_t open) const {
    int depth = 0;
    for (size_t k = open; k < toks_.size(); ++k) {
      if (isPunct(k, "("))
        ++depth;
      else if (isPunct(k, ")")) {
        if (--depth == 0)
          return k;
      }
    }
    return kNPos;
  }

  size_t matchingParenBackward(size_t close) const {
    int depth = 0;
    for (size_t k = close + 1; k > 0;) {
      --k;
      if (isPunct(k, ")"))
        ++depth;
      else if (isPunct(k, "(")) {
        if (--depth == 0)
          return k;
      }
    }
    return kNPos;
  }

  size_t matchingBrace(size_t open) const {
    int depth = 0;
    for (size_t k = open; k < toks_.size(); ++k) {
      if (isPunct(k, "{"))
        ++depth;
      else if (isPunct(k, "}")) {
        if (--depth == 0)
          return k;
      }
    }
    return kNPos;
  }

  /// Walk backwards from `from` to the `=` that assigns to a variable.
  /// Cast spellings such as `(int*)malloc(...)` and parenthesised sub
  /// expressions are skipped so the assignment target is not hidden.
  size_t findEqBefore(size_t from) const {
    for (size_t j = from; j > 0;) {
      size_t p = prevSig(j);
      if (p == kNPos)
        return kNPos;
      if (isPunct(p, ";") || isPunct(p, "{") || isPunct(p, "}"))
        return kNPos;
      if (isPunct(p, "="))
        return p;
      if (isPunct(p, ")")) {
        // Jump over a complete parenthesised group (a cast in practice).
        // Start at depth 1 for the closing paren we are already standing on.
        size_t k = p;
        int depth = 1;
        for (; k > 0;) {
          size_t q = prevSig(k);
          if (q == kNPos)
            break;
          if (isPunct(q, ")"))
            ++depth;
          else if (isPunct(q, "(")) {
            if (--depth == 0)
              break;
          }
          k = q;
        }
        j = k;
        continue;
      }
      j = p;
    }
    return kNPos;
  }

  size_t findAssignmentLhs(size_t eq) const {
    size_t p = prevSig(eq);
    if (p == kNPos || toks_[p].kind != TokKind::Identifier)
      return kNPos;
    return p;
  }

  /// True when the identifier at `lhs` is a dereference/member/subscript
  /// (`*p`, `p->x`, `x[i]`) rather than a plain variable name.  A declaration
  /// pointer (`int *p = ...`) is *not* a dereference: the token before `*`
  /// is a type identifier.
  bool isDerefLhs(size_t lhs) const {
    size_t b = prevSig(lhs);
    if (b == kNPos)
      return false;
    if (isPunct(b, "*")) {
      size_t beforeStar = prevSig(b);
      if (beforeStar == kNPos || toks_[beforeStar].kind != TokKind::Identifier)
        return true; // `*p = ...`
      return false; // `int *p = ...`
    }
    if (isPunct(b, ".") || isPunct(b, "->") || isPunct(b, "["))
      return true;
    if (isPunct(nextSig(lhs), "["))
      return true;
    return false;
  }

  /// Recognise `!x`, `x == NULL`, `NULL == x`, `x == 0` as a null test used to
  /// guard an early return.  `x != NULL` is intentionally not a guard: a
  /// return on that branch would really leak a non-null allocation.
  bool isNullCheck(size_t from, size_t to, const std::string &name) const {
    std::vector<size_t> sig;
    for (size_t k = from; k < to; ++k)
      if (!isTrivia(k))
        sig.push_back(k);
    auto isNullConst = [&](size_t x) {
      return (toks_[x].kind == TokKind::Identifier &&
              toks_[x].text == "NULL") ||
             (toks_[x].kind == TokKind::Number && toks_[x].text == "0");
    };
    if (sig.size() == 2 && isPunct(sig[0], "!") &&
        isIdent(sig[1], name.c_str()))
      return true;
    if (sig.size() == 3 && isPunct(sig[1], "==")) {
      if (isIdent(sig[0], name.c_str()) && isNullConst(sig[2]))
        return true;
      if (isNullConst(sig[0]) && isIdent(sig[2], name.c_str()))
        return true;
    }
    // `p == (T *)0`, `(T *)0 == p`, and NULL casts: the null operand is a
    // constant wrapped in a cast (and/or parentheses).  Comparing a pointer
    // against a cast null constant IS a null check, so it must suppress the
    // leak-on-return report exactly like `!p` / `p == 0`.  Parse the RHS/LHS
    // operand of the comparison and strip any cast/paren punctuation down to a
    // single null constant token.
    auto stripNullOperand = [&](size_t a, size_t b) -> bool {
      // Accept the operand as a null constant if its LAST token is NULL/0 and
      // every preceding token is cast/paren punctuation or a type name.  A
      // type name may be a builtin keyword OR a user typedef (e.g.
      // `p == (handle_t)0`), so accept any identifier token other than the
      // guarded variable itself.  The last token is already proven to be a
      // null constant, so an identifier here can only be part of a cast.
      if (a >= b)
        return false;
      size_t last = sig[b - 1];
      if (!isNullConst(last))
        return false;
      for (size_t k = a; k + 1 < b; ++k) {
        size_t tk = sig[k];
        bool ok = isPunct(tk, "(") || isPunct(tk, ")") || isPunct(tk, "*") ||
                  isPunct(tk, "[") || isPunct(tk, "]");
        if (!ok && toks_[tk].kind == TokKind::Identifier)
          ok = (toks_[tk].text != name);
        if (!ok)
          return false;
      }
      return true;
    };
    if (sig.size() >= 3) {
      for (size_t k = 0; k + 1 < sig.size(); ++k) {
        if (!isPunct(sig[k], "=="))
          continue;
        // tokens [0, k) vs [k+1, end)
        bool lhsIsName = (k == 1 && isIdent(sig[0], name.c_str()));
        bool rhsIsName = (k + 2 == sig.size() &&
                          isIdent(sig[k + 1], name.c_str()));
        if (lhsIsName && stripNullOperand(k + 1, sig.size()))
          return true;
        if (rhsIsName && stripNullOperand(0, k))
          return true;
      }
    }
    return false;
  }

  /// Collect file-scope declarations so a global pointer assigned in a
  /// function is not mistaken for a leaking local allocation.
  std::set<std::string> collectGlobals() const {
    std::set<std::string> out;
    int depth = 0;
    bool atStart = true;
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (isTrivia(i))
        continue;
      if (isPunct(i, "{")) {
        ++depth;
        atStart = true;
        continue;
      }
      if (isPunct(i, "}")) {
        if (depth > 0)
          --depth;
        atStart = true;
        continue;
      }
      if (isPunct(i, ";") || isPunct(i, ":")) {
        atStart = true;
        continue;
      }
      if (depth == 0 && atStart) {
        size_t end = statementEnd(i);
        if (end != kNPos) {
          std::map<std::string, LocalVar> dummy;
          recordLocalDecl(i, end, dummy, &out);
        }
      }
      atStart = false;
    }
    return out;
  }

  /// True when the call at `tok` is lexically inside a `try { ... }` body
  /// (rather than a catch handler or unprotected code), so an exception it
  /// raises is handled within the same function.
  bool insideTryBody(size_t tok) const {
    int depth = 0;
    for (size_t k = tok; k > 0;) {
      size_t p = prevSig(k);
      if (p == kNPos)
        break;
      if (isPunct(p, "}")) {
        ++depth;
      } else if (isPunct(p, "{")) {
        if (depth > 0) {
          --depth;
        } else {
          size_t before = prevSig(p);
          if (before != kNPos && isIdent(before, "try"))
            return true;
        }
      }
      k = p;
    }
    return false;
  }

  /// Collect the names of functions that contain `longjmp`, `throw` or a
  /// process terminator (`exit`/`_Exit`/`abort`), directly, plus functions that
  /// call a throwing helper (transitively).  These helpers bypass the
  /// destructors of live owners in their *callers*, which a purely local scan
  /// cannot see.  The scan is deliberately token-level and conservative: a
  /// helper is only recorded when its definition is visible in this translation
  /// unit, and a throwing call made inside a `try` body is treated as handled
  /// there unless the function also throws or calls such a helper outside a
  /// try.  Termination and longjmp are not propagated through callers because
  /// a conditionally-terminating validator (e.g. `failf(...); return ok;`) is
  /// not noreturn on its success path.
  /// LIMITATION: a terminator helper defined in another TU is invisible here.
  /// A call to such a helper is reported by the driver's per-TU (MULTITU)
  /// disclosure, which is a warning; STRICT cannot prove it is `noreturn`
  /// without whole-program information.  We deliberately do not treat every
  /// unresolved call as terminating -- that would reject ordinary C+ programs
  /// that call ordinary library functions while an owner is live.
  void collectControlFlowHelpers() {
    if (mode_ == Mode::LegacyC)
      return;
    struct FnDef {
      std::string name;
      size_t bodyOpen = 0;
      size_t bodyClose = 0;
    };
    std::vector<FnDef> fns;
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (!isPunct(i, "{"))
        continue;
      size_t before = prevSig(i);
      if (before == kNPos || !isPunct(before, ")"))
        continue; // not a function body
      size_t end = matchingBrace(i);
      if (end == kNPos)
        continue;
      size_t open = matchingParenBackward(before);
      std::string name;
      if (open != kNPos && open > 0) {
        size_t nm = prevSig(open);
        if (nm != kNPos && toks_[nm].kind == TokKind::Identifier)
          name = toks_[nm].text;
      }
      if (!name.empty()) {
        fns.push_back(FnDef{name, i, end});
        definedFunctions_.insert(name);
      }
      i = end;
    }
    auto callsHelper = [&](const FnDef &fn,
                           const std::set<std::string> &helpers) {
      for (size_t k = fn.bodyOpen + 1; k < fn.bodyClose; ++k) {
        if (toks_[k].kind != TokKind::Identifier ||
            helpers.count(toks_[k].text) == 0 ||
            !isPunct(nextSig(k), "("))
          continue;
        if (!insideTryBody(k))
          return true;
      }
      return false;
    };
    for (const FnDef &fn : fns) {
      bool jumps = false, terminates = false, throws = false;
      for (size_t k = fn.bodyOpen + 1; k < fn.bodyClose; ++k) {
        if (toks_[k].kind != TokKind::Identifier)
          continue;
        if (toks_[k].text == "longjmp")
          jumps = true;
        // `throw` lowers to a longjmp as well; a helper containing one skips
        // the scope-exit destructors of owners live at its call sites.
        if (toks_[k].text == "throw")
          throws = true;
        if (toks_[k].text == "exit" || toks_[k].text == "_Exit" ||
            toks_[k].text == "abort" || toks_[k].text == "quick_exit" ||
            toks_[k].text == "_exit")
          terminates = true;
      }
      if (jumps)
        longjmpHelpers_.insert(fn.name);
      if (throws)
        throwHelpers_.insert(fn.name);
      if (terminates)
        terminationHelpers_.insert(fn.name);
    }
    // Only throwing helpers are propagated through calls: a helper that calls
    // a throwing helper can propagate an exception to its own callers.  A
    // terminating or longjmp helper may be called from a validation routine
    // that returns normally on its success path, so treating every caller as a
    // terminator would reject ordinary code; those keep their direct-body
    // classification.
    bool changed = true;
    while (changed) {
      changed = false;
      for (const FnDef &fn : fns) {
        if (!throwHelpers_.count(fn.name) && callsHelper(fn, throwHelpers_)) {
          throwHelpers_.insert(fn.name);
          changed = true;
        }
      }
    }
  }

  /// A `_Noreturn` / `__attribute__((noreturn))` prototype can be declared in
  /// a header and defined in another translation unit.  Its body is invisible
  /// to collectControlFlowHelpers(), so record the declared name here and let
  /// the existing termination check reject calls made with a live owner.
  void collectNoreturnDeclarations() {
    if (mode_ == Mode::LegacyC)
      return;
    // Marker-driven: only declarations that actually carry `noreturn` cost
    // anything, so large translation units stay linear in practice.
    for (size_t m = 0; m < toks_.size(); ++m) {
      if (toks_[m].kind != TokKind::Identifier)
        continue;
      bool marker = isIdent(m, "_Noreturn");
      if (isIdent(m, "noreturn")) {
        size_t op = prevSig(m), oop = op == kNPos ? kNPos : prevSig(op);
        marker = isPunct(op, "(") && isPunct(oop, "(") &&
                 isPunct(nextSig(m), ")");
      }
      if (!marker)
        continue;
      size_t lo = m < 32 ? 0 : m - 32;
      size_t hi = std::min(toks_.size(), m + 32);
      for (size_t k = lo; k < hi; ++k) {
        if (toks_[k].kind != TokKind::Identifier || !isPunct(nextSig(k), "("))
          continue;
        // The name must be in the same declaration as the marker.
        size_t a = std::min(k, m), b = std::max(k, m);
        bool sameDecl = true;
        for (size_t q = a; q < b; ++q)
          if (isPunct(q, ";") || isPunct(q, "{") || isPunct(q, "}")) {
            sameDecl = false;
            break;
          }
        if (sameDecl) {
          terminationHelpers_.insert(toks_[k].text);
          break;
        }
      }
    }
  }

  /// Function-pointer variables (`void (*fp)(void)`).  A call through one is
  /// indirect: in STRICT mode its callee cannot be proven non-throwing, so a
  /// call with a try-region owner still live is rejected (issue #47).  The
  /// recognizer is deliberately limited to the plain C declarator shape; an
  /// alias assigned a known throwing helper is tracked separately in
  /// checkAssignment() and diagnosed in every non-legacy mode.
  void collectFunctionPointers() {
    if (mode_ == Mode::LegacyC)
      return;
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (!isPunct(i, "("))
        continue;
      size_t star = nextSig(i);
      if (!isPunct(star, "*"))
        continue;
      size_t name = nextSig(star);
      if (name >= toks_.size() || toks_[name].kind != TokKind::Identifier)
        continue;
      size_t groupClose = nextSig(name);
      if (!isPunct(groupClose, ")") || !isPunct(nextSig(groupClose), "("))
        continue;
      functionPointerVars_.insert(toks_[name].text);
    }
  }

  /// Functions explicitly declared `extern` in this translation unit but not
  /// defined here: their bodies (and therefore their ability to throw) are
  /// invisible to collectControlFlowHelpers().  STRICT rejects a call to one
  /// while an owner inside a try region would be skipped by an exception
  /// (issue #47).  Runtime declarations emitted by the rewriter are excluded:
  /// they are not source-level calls and their behaviour is a runtime
  /// contract, not a user function.
  void collectExternalDeclarations() {
    if (mode_ == Mode::LegacyC)
      return;
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (!isIdent(i, "extern"))
        continue;
      size_t semi = statementEnd(i);
      if (semi == kNPos || semi <= i + 1)
        continue;
      bool definition = false;
      for (size_t k = i + 1; k < semi; ++k)
        if (isPunct(k, "{")) {
          definition = true;
          break;
        }
      if (definition)
        continue;
      for (size_t k = i + 1; k < semi; ++k) {
        if (!isPunct(k, "("))
          continue;
        size_t nm = prevSig(k);
        if (nm == kNPos || nm <= i ||
            toks_[nm].kind != TokKind::Identifier)
          break;
        const std::string &name = toks_[nm].text;
        if (!startsWith(name, "cplus_"))
          externalFunctions_.insert(name);
        break;
      }
    }
    // Issue #932: a file-scope prototype without `extern` (e.g.
    // `void helper(void);`) still has external linkage and no visible body.
    // Its ability to throw is unknowable, so STRICT must fail closed on a
    // call made while a try-region owner is live, just like an explicit
    // `extern` declaration.  Every declarator in a comma-separated list is
    // recorded.  `definedFunctions_` already holds every function defined in
    // this TU, so a prototype followed by its definition stays analyzable by
    // body.  Function-pointer declarations are excluded by the `(*name)`
    // shape, and generated `cplus_` runtime helpers are skipped.
    int braceDepth = 0;
    size_t stmtStart = 0;
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (isPunct(i, "{")) {
        ++braceDepth;
        stmtStart = i + 1;
        continue;
      }
      if (isPunct(i, "}")) {
        if (braceDepth > 0)
          --braceDepth;
        stmtStart = i + 1;
        continue;
      }
      if (braceDepth != 0)
        continue;
      if (isPunct(i, "#")) {
        // Preprocessor directives are not terminated by `;`. Start the next
        // statement after the whole directive so its tokens (e.g. `#define`'s
        // body) cannot poison the declaration scan that follows.
        unsigned line = toks_[i].line;
        while (i + 1 < toks_.size() && toks_[i + 1].line == line)
          ++i;
        stmtStart = i + 1;
        continue;
      }
      if (isPunct(i, ";")) {
        stmtStart = i + 1;
        continue;
      }
      if (!isPunct(i, "("))
        continue;
      size_t close = matchingParen(i);
      if (close == kNPos)
        continue;
      // Issue #944: an attribute (or other parenthesised declarator suffix
      // such as `asm("name")`) sits between the parameter list and the
      // terminating `;` or `,`.  Skip every such suffix so a bodyless
      // prototype is still recorded and STRICT fails closed on its call.
      size_t afterClose = nextSig(close);
      while (afterClose < toks_.size() &&
             toks_[afterClose].kind == TokKind::Identifier &&
             isPunct(nextSig(afterClose), "(")) {
        size_t argClose = matchingParen(nextSig(afterClose));
        if (argClose == kNPos)
          break;
        afterClose = nextSig(argClose);
      }
      if (!isPunct(afterClose, ";") && !isPunct(afterClose, ","))
        continue;
      if (isPunct(nextSig(i), "*"))
        continue;
      size_t nm = prevSig(i);
      if (nm == kNPos || nm <= stmtStart ||
          toks_[nm].kind != TokKind::Identifier)
        continue;
      bool skip = false;
      for (size_t k = stmtStart; k < nm; ++k) {
        if (isTrivia(k))
          continue;
        if (isPunct(k, "=") || isPunct(k, "#") || isIdent(k, "typedef") ||
            isIdent(k, "static")) {
          skip = true;
          break;
        }
      }
      if (skip)
        continue;
      const std::string &name = toks_[nm].text;
      if (definedFunctions_.count(name) || startsWith(name, "cplus_") ||
          startsWith(name, "__cplus_"))
        continue;
      externalFunctions_.insert(name);
    }
  }

  /// Preprocessor directives are skipped by scan(), so a macro such as
  /// `#define DIE() exit(1)` would otherwise hide the terminator from the
  /// owner-aware jump checks and leave an unreachable drop after the call.
  /// Record macro names whose replacement list contains a terminator; the bool
  /// marks a function-like macro (a bare object-like macro also counts as a
  /// call site).  Only macros with a visible terminator are recorded, so
  /// ordinary wrappers are untouched.
  void collectTerminationMacros() {
    if (mode_ == Mode::LegacyC)
      return;
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (!isPunct(i, "#"))
        continue;
      size_t def = nextSig(i);
      if (!isIdent(def, "define"))
        continue;
      size_t name = nextSig(def);
      if (name >= toks_.size() || toks_[name].kind != TokKind::Identifier)
        continue;
      bool functionLike = isPunct(nextSig(name), "(");
      bool terminates = false;
      size_t newline = kNPos;
      for (size_t k = name + 1; k < toks_.size(); ++k) {
        if (toks_[k].kind == TokKind::Whitespace &&
            toks_[k].text.find('\n') != std::string::npos) {
          newline = k;
          break;
        }
        if (toks_[k].kind == TokKind::Identifier &&
            isTerminationName(toks_[k].text))
          terminates = true;
      }
      if (terminates)
        terminationMacros_[toks_[name].text] = functionLike;
      if (newline != kNPos)
        i = newline;
    }
  }

  /// Record a simple `type *name` / `type name[N]` declaration.  Names found
  /// are added to `scope` (for locals) and, when non-null, to `out` (for
  /// file-scope declarations).
  void recordLocalDecl(size_t s, size_t e,
                       std::map<std::string, LocalVar> &scope,
                       std::set<std::string> *out = nullptr,
                       int scopeIndex = 0) const {
    if (s >= e)
      return;
    static const std::set<std::string> kNonDecl = {
        "return", "if",   "for",     "while",   "do",      "switch",
        "case",   "else", "goto",    "break",   "continue"};
    size_t k = s;
    bool isStatic = false;
    while (k < e) {
      if (isIdent(k, "static")) {
        isStatic = true;
        k = nextSig(k);
      } else if (isIdent(k, "const") || isIdent(k, "volatile") ||
                 isIdent(k, "unsigned") || isIdent(k, "signed") ||
                 isIdent(k, "struct") || isIdent(k, "union") ||
                 isIdent(k, "enum") || isIdent(k, "long") ||
                 isIdent(k, "short") || isIdent(k, "register") ||
                 isIdent(k, "extern") || isIdent(k, "inline")) {
        k = nextSig(k);
      } else {
        break;
      }
    }
    if (k >= e || toks_[k].kind != TokKind::Identifier ||
        kNonDecl.count(toks_[k].text))
      return;
    k = nextSig(k);
    bool sawStar = false;
    while (k < e && isPunct(k, "*")) {
      sawStar = true;
      k = nextSig(k);
    }
    if (k >= e || toks_[k].kind != TokKind::Identifier)
      return;
    const std::string name = toks_[k].text;
    size_t after = nextSig(k);
    bool isArray = after < e && isPunct(after, "[");
    if (out)
      out->insert(name);
    else
      scope[name] = LocalVar{scopeIndex, sawStar, isArray, isStatic};
  }

  void analyzePlainC() {
    if (mode_ == Mode::LegacyC)
      return;
    const std::set<std::string> globals = collectGlobals();

    for (size_t i = 0; i < toks_.size(); ++i) {
      if (!isPunct(i, "{"))
        continue;
      size_t before = prevSig(i);
      if (before == kNPos || !isPunct(before, ")"))
        continue; // not a function body (struct/initialiser/control block)
      // `cplus_no_cleanup` is not an implemented attribute (see LangFeatures.h)
      // and is intentionally unrecognised by the backend.  Silently honouring
      // it would hide both raw-allocation and owner cleanup failures, so STRICT
      // discloses the opt-out instead.  LegacyC is left untouched.
      bool noCleanup = false;
      size_t noCleanupTok = kNPos;
      for (size_t k = before, steps = 0;
           k != kNPos && k > 0 && steps < 32; ++steps) {
        size_t p = prevSig(k);
        if (p == kNPos || isPunct(p, ";") || isPunct(p, "}"))
          break;
        if (isIdent(p, "cplus_no_cleanup")) {
          noCleanup = true;
          noCleanupTok = p;
          break;
        }
        k = p;
      }
      size_t end = matchingBrace(i);
      if (end == kNPos)
        continue;
      if (noCleanup && strict_)
        errorAt("'cplus_no_cleanup' is not supported; cleanup analysis cannot "
                "be opted out",
                toks_[noCleanupTok == kNPos ? i : noCleanupTok]);
      if (!noCleanup)
        analyzeFunction(i, end, globals);
      i = end;
    }
  }

  void analyzeFunction(size_t openIdx, size_t closeIdx,
                       const std::set<std::string> &globals) {
    // Parameter names: an allocation stored into a parameter is an
    // out-parameter/escaping store, not a provable local leak.
    std::set<std::string> params;
    size_t closeParen = prevSig(openIdx);
    size_t openParen =
        closeParen == kNPos ? kNPos : matchingParenBackward(closeParen);
    if (openParen != kNPos) {
      for (size_t k = openParen + 1; k < closeParen; ++k)
        if (toks_[k].kind == TokKind::Identifier)
          params.insert(toks_[k].text);
    }

    std::vector<std::map<std::string, LocalVar>> scopes(1);
    std::map<std::string, RawAlloc> live;          // live on the linear path
    std::set<std::string> closedFiles;             // fopen results already closed
    std::map<std::string, size_t> closeTokenIdx;
    std::map<std::string, std::set<std::string>> fileAliases; // FILE* copies
    std::set<std::string> nullChecked;            // fopen vars with a null test
    // `p -> (inner local, scope index)` for `p = &innerLocal`.
    std::map<std::string, std::pair<std::string, int>> dangling;
    std::set<std::string> expired;                 // pointers to dead locals
    std::set<std::string> danglingReported;
    std::set<std::string> longjmpReported;
    std::set<std::string> gotoReported;
    // A `free(p)` after `longjmp` is only a resume path when this function
    // also calls setjmp; otherwise it is unreachable after the jump.
    bool hasSetjmp = false;
    for (size_t k = openIdx; k <= closeIdx; ++k)
      if (isIdent(k, "setjmp")) { hasSetjmp = true; break; }

    auto lookupLocal = [&](const std::string &n) -> LocalVar * {
      for (int s = static_cast<int>(scopes.size()) - 1; s >= 0; --s) {
        auto it = scopes[s].find(n);
        if (it != scopes[s].end())
          return &it->second;
      }
      return nullptr;
    };

    auto reportDanglingUse = [&](const Token &at, const std::string &name) {
      if (danglingReported.count(name))
        return;
      danglingReported.insert(name);
      plainError("use of pointer '" + name +
                     "' whose target local has left its scope",
                 at, "the pointed-to stack object no longer exists");
    };

    // Whether `retIdx` is immediately guarded by an `if (!x)`-style null
    // check for `name`.  Scanning backwards stops at the first statement
    // boundary so only the directly enclosing condition is considered.
    auto nullGuardedReturn = [&](size_t retIdx, const std::string &name) {
      for (size_t j = retIdx; j > openIdx;) {
        size_t p = prevSig(j);
        if (p == kNPos || p <= openIdx)
          break;
        if (isIdent(p, "return") || isIdent(p, "else"))
          break;
        // Skip over earlier statements in the guarded block (e.g. an fprintf
        // before the return) and the block's opening brace.
        if (isPunct(p, ";") || isPunct(p, "{")) {
          j = p;
          continue;
        }
        if (isIdent(p, "if")) {
          size_t lp = nextSig(p);
          if (!isPunct(lp, "("))
            return false;
          size_t rp = matchingParen(lp);
          if (rp == kNPos || rp >= retIdx)
            return false;
          return isNullCheck(lp + 1, rp, name);
        }
        j = p;
      }
      return false;
    };

    auto noteFopenNullChecks = [&](size_t ifIdx) {
      size_t lp = nextSig(ifIdx);
      if (!isPunct(lp, "("))
        return;
      size_t rp = matchingParen(lp);
      if (rp == kNPos)
        return;
      for (size_t k = lp + 1; k < rp; ++k) {
        if (toks_[k].kind == TokKind::Identifier) {
          auto it = live.find(toks_[k].text);
          if (it != live.end() && it->second.kind == AllocKind::Fopen)
            nullChecked.insert(toks_[k].text);
        }
      }
    };

    static const std::set<std::string> kFileUseFuncs = {
        "fprintf", "fputs",  "fputc",   "fwrite", "fread",  "fseek",
        "ftell",   "fflush", "rewind",  "fileno", "ferror", "feof",
        "clearerr", "setbuf", "setvbuf"};

    bool atStmtStart = true;
    for (size_t i = openIdx + 1; i < closeIdx; ++i) {
      const Token &t = toks_[i];
      if (isTrivia(i))
        continue;

      if (atStmtStart) {
        size_t end = statementEnd(i);
        if (end == kNPos || end > closeIdx)
          end = closeIdx;
        recordLocalDecl(i, end, scopes.back(), nullptr,
                        static_cast<int>(scopes.size()) - 1);
      }

      if (isPunct(i, "{")) {
        scopes.push_back(std::map<std::string, LocalVar>());
        atStmtStart = true;
        continue;
      }
      if (isPunct(i, "}")) {
        int closing = static_cast<int>(scopes.size()) - 1;
        for (const auto &kv : dangling)
          if (kv.second.second == closing)
            expired.insert(kv.first);
        if (scopes.size() > 1)
          scopes.pop_back();
        atStmtStart = true;
        continue;
      }
      if (isPunct(i, ";") || isPunct(i, ":")) {
        atStmtStart = true;
        continue;
      }
      if (isPunct(i, "=")) {
        size_t lhs = findAssignmentLhs(i);
        std::string lhsName =
            lhs == kNPos ? std::string() : toks_[lhs].text;
        size_t rhs = nextSig(i);

        // `*out = p` / `obj.field = p` / `out = p` (out a pointer parameter)
        // transfers the pointer to the caller: not a provable local leak.
        // `head = n` moves ownership into another local container/list; the
        // linear scan cannot follow it, so treat it as escaped too.
        if (!lhsName.empty() && rhs < closeIdx &&
            toks_[rhs].kind == TokKind::Identifier && lhsName != toks_[rhs].text) {
          auto rit = live.find(toks_[rhs].text);
          if (rit != live.end()) {
            // `FILE *f2 = f1;` is an alias, not an ownership transfer. Track
            // the copy so fclose through either name invalidates both.
            LocalVar *lv = lookupLocal(lhsName);
            if (rit->second.kind == AllocKind::Fopen && lv && lv->isPointer) {
              fileAliases[lhsName].insert(toks_[rhs].text);
              fileAliases[toks_[rhs].text].insert(lhsName);
            }
            rit->second.escaped = true;
          }
        }

        if (!lhsName.empty() && (isDerefLhs(lhs) || params.count(lhsName))) {
          if (rhs < closeIdx && toks_[rhs].kind == TokKind::Identifier) {
            auto it = live.find(toks_[rhs].text);
            if (it != live.end())
              it->second.escaped = true;
          }
        }

        // `p = &innerLocal` sets up a possible dangling pointer once the
        // inner scope closes.  Any other reassignment clears that state.
        if (!lhsName.empty() && isPunct(rhs, "&")) {
          size_t target = nextSig(rhs);
          if (target < closeIdx && toks_[target].kind == TokKind::Identifier) {
            LocalVar *pv = lookupLocal(lhsName);
            LocalVar *tv = lookupLocal(toks_[target].text);
            if (pv && tv && !tv->isStatic && !pv->isStatic &&
                tv->scopeIndex > pv->scopeIndex) {
              dangling[lhsName] = {toks_[target].text, tv->scopeIndex};
              expired.erase(lhsName);
            } else {
              expired.erase(lhsName);
              dangling.erase(lhsName);
            }
          }
        } else if (!lhsName.empty()) {
          expired.erase(lhsName);
          dangling.erase(lhsName);
        }
        atStmtStart = false;
        continue;
      }
      if (isPunct(i, "&")) {
        size_t arg = nextSig(i); // `f(&p)` similarly escapes p
        if (arg < closeIdx && toks_[arg].kind == TokKind::Identifier) {
          auto it = live.find(toks_[arg].text);
          if (it != live.end())
            it->second.escaped = true;
        }
        atStmtStart = false;
        continue;
      }
      if (isPunct(i, "*")) {
        size_t arg = nextSig(i);
        if (arg < closeIdx && toks_[arg].kind == TokKind::Identifier &&
            expired.count(toks_[arg].text))
          reportDanglingUse(t, toks_[arg].text);
        atStmtStart = false;
        continue;
      }
      if (t.kind != TokKind::Identifier) {
        atStmtStart = false;
        continue;
      }

      if (isIdent(i, "malloc") || isIdent(i, "fopen")) {
        size_t lp = nextSig(i);
        if (isPunct(lp, "(")) {
          size_t eq = findEqBefore(i);
          if (eq != kNPos && eq < closeIdx) {
            size_t lhs = findAssignmentLhs(eq);
            if (lhs != kNPos && lhs > openIdx && !isDerefLhs(lhs)) {
              const std::string name = toks_[lhs].text;
              if (!params.count(name) && !globals.count(name)) {
                RawAlloc a;
                a.kind = isIdent(i, "fopen") ? AllocKind::Fopen
                                             : AllocKind::Malloc;
                a.possiblyNull = a.kind == AllocKind::Fopen;
                a.line = t.line;
                a.column = t.column;
                live[name] = a;
              }
            }
          }
        }
      } else if (isIdent(i, "free") || isIdent(i, "fclose")) {
        size_t lp = nextSig(i);
        size_t arg = isPunct(lp, "(") ? nextSig(lp) : kNPos;
        if (arg < closeIdx && toks_[arg].kind == TokKind::Identifier) {
          const std::string name = toks_[arg].text;
          bool isFclose = isIdent(i, "fclose");
          auto it = live.find(name);
          // A second fclose on a mutually-exclusive path (e.g. an early
          // return inside an if) is valid C; the linear scan cannot prove a
          // double close, so only use-after-close is diagnosed.
          if (isFclose && closedFiles.count(name)) {
            // Straight-line double close is provable. If control flow occurs
            // between the closes, the paths may be mutually exclusive.
            size_t first = closeTokenIdx.count(name) ? closeTokenIdx[name] : 0;
            bool straightLine = true;
            for (size_t k = first + 1; k < i && straightLine; ++k)
              if (isIdent(k, "if") || isIdent(k, "else") ||
                  isIdent(k, "return") || isIdent(k, "goto") ||
                  isIdent(k, "while") || isIdent(k, "for"))
                straightLine = false;
            if (straightLine)
              plainError("double close of FILE* '" + name + "'", t,
                         "release the stream exactly once");
          } else if (it != live.end()) {
            if (isFclose) {
              // `fclose` on a plainly possibly-null fopen result is UB.  A
              // null test anywhere before this point suppresses the report.
              if (it->second.kind == AllocKind::Fopen &&
                  it->second.possiblyNull && !nullChecked.count(name))
                plainError("fclose on possibly null FILE* '" + name +
                               "' from fopen",
                           t, "test the fopen result before closing it");
              closedFiles.insert(name);
              closeTokenIdx[name] = i;
              auto ait = fileAliases.find(name);
              if (ait != fileAliases.end())
                for (const auto &a : ait->second)
                  closedFiles.insert(a);
            }
            live.erase(it); // freed on this path
          }
        }
      } else if (isIdent(i, "setbuf") || isIdent(i, "setvbuf")) {
        size_t lp = nextSig(i);
        if (isPunct(lp, "(")) {
          size_t comma = kNPos;
          int depth = 0;
          for (size_t k = lp; k < closeIdx; ++k) {
            if (isPunct(k, "("))
              ++depth;
            else if (isPunct(k, ")")) {
              if (--depth == 0)
                break;
            } else if (isPunct(k, ",") && depth == 1) {
              comma = k;
              break;
            }
          }
          if (comma != kNPos) {
            size_t bufArg = nextSig(comma);
            if (bufArg < closeIdx &&
                toks_[bufArg].kind == TokKind::Identifier) {
              LocalVar *lv = lookupLocal(toks_[bufArg].text);
              if (lv && lv->isArray && !lv->isStatic)
                plainError(std::string(t.text) +
                               " buffer '" + toks_[bufArg].text +
                               "' is a stack array that will dangle",
                           t, "use a buffer with static or heap lifetime");
            }
          }
        }
      } else if (isIdent(i, "return")) {
        size_t v = nextSig(i);
        std::string returned;
        if (v < closeIdx && toks_[v].kind == TokKind::Identifier) {
          size_t after = nextSig(v);
          if (after < closeIdx && isPunct(after, ";"))
            returned = toks_[v].text;
        }
        for (auto &kv : live) {
          if (kv.second.reported)
            continue;
          if (!returned.empty() && kv.first == returned) {
            kv.second.escaped = true; // ownership leaves the function
            continue;
          }
          if (kv.second.escaped || nullGuardedReturn(i, kv.first))
            continue;
          kv.second.reported = true;
          std::string msg;
          if (kv.second.kind == AllocKind::Fopen)
            msg = "FILE* '" + kv.first +
                  "' leaks on this return path (no matching fclose)";
          else
            msg = "allocation '" + kv.first +
                  "' leaks on this return path (no matching free)";
          strictDiag(msg, t,
                     "free/close the resource on every return path, or use a "
                     "C+ managed allocation");
        }
      } else if (isIdent(i, "goto")) {
        // A forward jump to a label past a free() of a live allocation skips
        // cleanup. STRICT must reject that path (a plain goto is still fine).
        if (strict_) {
          size_t target = nextSig(i);
          if (target < closeIdx && toks_[target].kind == TokKind::Identifier) {
            size_t label = kNPos;
            for (size_t k = i + 1; k < closeIdx; ++k)
              if (toks_[k].kind == TokKind::Identifier &&
                  toks_[k].text == toks_[target].text &&
                  isPunct(nextSig(k), ":")) { label = k; break; }
            if (label != kNPos)
              for (auto &kv : live) {
                if (kv.second.escaped || gotoReported.count(kv.first))
                  continue;
                for (size_t k = i + 1; k < label; ++k)
                  if ((isIdent(k, "free") || isIdent(k, "fclose"))) {
                    size_t lp = nextSig(k);
                    size_t arg = isPunct(lp, "(") ? nextSig(lp) : kNPos;
                    if (arg < label && toks_[arg].text == kv.first) {
                      gotoReported.insert(kv.first);
                      plainError("'goto' bypasses cleanup of live allocation '" +
                                     kv.first + "'",
                                 t, "free the resource before the jump or use "
                                    "structured control flow");
                      break;
                    }
                  }
              }
          }
        }
      } else if (isIdent(i, "longjmp")) {
        // The generic longjmp warning is already produced by the bounds
        // checker; STRICT mode escalates it when a live allocation exists.
        if (strict_) {
          for (auto &kv : live) {
            if (kv.second.escaped || longjmpReported.count(kv.first))
              continue;
            // The setjmp resume path may free the allocation after longjmp;
            // a forward scan for free(p) in the remaining body avoids a
            // false positive on that idiom.
            bool freedLater = false;
            for (size_t k = i + 1; hasSetjmp && k < closeIdx && !freedLater; ++k)
              if (isIdent(k, "free") || isIdent(k, "fclose")) {
                size_t lp = nextSig(k);
                size_t arg = isPunct(lp, "(") ? nextSig(lp) : kNPos;
                if (arg < closeIdx && toks_[arg].text == kv.first)
                  freedLater = true;
              }
            if (freedLater)
              continue;
            longjmpReported.insert(kv.first);
            errorAt("longjmp bypasses cleanup of live allocation '" +
                        kv.first + "'",
                    t, "the allocation is never reached by a free/fclose");
          }
        }
      } else if (kFileUseFuncs.count(t.text)) {
        // A FILE* that came from fopen and was already closed must not be
        // used again (this also catches `fclose(f); fprintf(f, ...);`).
        size_t lp = nextSig(i);
        size_t rp = isPunct(lp, "(") ? matchingParen(lp) : kNPos;
        if (rp == kNPos || rp > closeIdx)
          rp = closeIdx;
        // The FILE* is not always argument 0 (fputs(str, f), fread(..., f)).
        for (size_t k = lp + 1; k < rp; ++k) {
          if (toks_[k].kind != TokKind::Identifier)
            continue;
          const std::string &candidate = toks_[k].text;
          bool closed = closedFiles.count(candidate) != 0;
          auto ait = fileAliases.find(candidate);
          if (!closed && ait != fileAliases.end())
            for (const auto &a : ait->second)
              if (closedFiles.count(a)) { closed = true; break; }
          if (closed) {
            plainError("use of closed FILE* '" + candidate + "'", t,
                       "the stream was already closed");
            break;
          }
        }
      } else if (isIdent(i, "if")) {
        noteFopenNullChecks(i);
      } else if (toks_[i].kind == TokKind::Identifier &&
                 isPunct(nextSig(i), "(") && live.count(t.text) == 0 &&
                 !kFileUseFuncs.count(t.text)) {
        // Passing a live pointer to any other function may transfer
        // ownership (e.g. a helper that frees it). Conservatively treat it
        // as escaped so the leak analyzer does not report a false positive.
        size_t lp = nextSig(i);
        size_t rp = matchingParen(lp);
        if (rp != kNPos)
          for (size_t k = nextSig(lp); k < rp; ++k)
            if (toks_[k].kind == TokKind::Identifier) {
              auto it = live.find(toks_[k].text);
              if (it != live.end())
                it->second.escaped = true;
            }
      }

      if (expired.count(t.text)) {
        size_t after = nextSig(i);
        if (isPunct(after, "[")) // `p[0]` after the target left scope
          reportDanglingUse(t, t.text);
      }

      atStmtStart = false;
    }
  }

  // --- edit application -----------------------------------------------------

  void applyEdits() {
    std::stable_sort(edits_.begin(), edits_.end(),
                     [](const Edit &a, const Edit &b) {
                       if (a.offset != b.offset)
                         return a.offset < b.offset;
                       return a.seq < b.seq;
                     });

    output_.reserve(source_.size() + 256);
    size_t cursor = 0;
    for (const auto &e : edits_) {
      if (e.offset < cursor)
        continue; // overlapping edits cannot occur, but stay safe
      output_.append(source_, cursor, e.offset - cursor);
      output_ += e.text;
      cursor = e.offset + e.length;
    }
    output_.append(source_, cursor, source_.size() - cursor);
  }

  // --- state ----------------------------------------------------------------

  const std::string &source_;
  std::vector<Token> toks_;
  DiagnosticEngine &diags_;
  std::string filename_;
  Mode mode_;
  bool strict_ = false;

  std::set<std::string> resourceTypes_;
  // Ownership state is fully derived from `scopes_`: each Scope holds its own
  // bindings (with per-binding moved/dropped flags) and its own borrows.  There
  // is deliberately no function-wide name-keyed owner *map*: that duplication
  // was the cause of issue #28 (a shadowing inner binding was invisible).
  // This index is only a name -> live binding stack used to resolve a name to
  // the innermost declaration; it is pushed and popped with the scopes, so it
  // carries no duplicated metadata.
  std::map<std::string, std::vector<DeclId>> liveByName_;
  unsigned shadowCounter_ = 0;
  std::set<std::string> globalNames_;
  std::set<std::string> currentParams_;
  std::set<std::string> longjmpHelpers_;
  /// Functions whose definition contains `throw`; calling one is a non-local
  /// jump that skips the caller's try-region owner destructors.
  std::set<std::string> throwHelpers_;
  /// Function-pointer variables last assigned a helper containing `throw`.
  std::set<std::string> throwAliases_;
  /// Variables declared with a function-pointer declarator.  A call through
  /// one is indirect and cannot be proven non-throwing in this TU.
  std::set<std::string> functionPointerVars_;
  /// Function-pointer variables whose last visible assignment was a defined
  /// function that does not throw; another use invalidates the binding.
  std::set<std::string> nonThrowingAliases_;
  /// Functions defined in this translation unit.
  std::set<std::string> definedFunctions_;
  /// Functions declared `extern` without a definition in this TU.
  std::set<std::string> externalFunctions_;
  std::set<std::string> terminationHelpers_;
  /// Function-pointer variables whose last visible assignment was a
  /// terminator/longjmp (or a helper that contains one).
  std::set<std::string> terminationAliases_;
  /// Macro name -> function-like?  Macros hiding a terminator in their body.
  std::map<std::string, bool> terminationMacros_;
  std::vector<DeferInfo> defers_;
  size_t skipMoveArg_ = kNPos;
  /// Owner token inside a borrow declaration of a destroyed binding.  The
  /// borrow diagnostic has already been reported and must not re-arm cleanup.
  size_t skipReinit_ = kNPos;
  /// Token index of the owner argument of an explicit destructor call, which
  /// is not itself a use-after-destroy.
  size_t suppressUseCheck_ = kNPos;
  unsigned dropStateCounter_ = 0;

  std::vector<Scope> scopes_;
  std::vector<LoopInfo> loops_;
  std::vector<Edit> edits_;

  std::string output_;
  bool inFunction_ = false;
  int functionDepth_ = 0;
  int parenDepth_ = 0;
  bool atStmtStart_ = true;
  unsigned obligations_ = 0;
  unsigned deferCounter_ = 0;
  unsigned removedMarkers_ = 0;
  unsigned seq_ = 0;
};

} // namespace

LoweredSource lowerRaii(const std::string &source,
                        std::vector<std::string> resourceTypes,
                        DiagnosticEngine &diags, const std::string &filename,
                        Mode mode, bool strict) {
  Lowering lowering(source, std::move(resourceTypes), diags, filename, mode,
                    strict);
  return lowering.run();
}

} // namespace cplus
