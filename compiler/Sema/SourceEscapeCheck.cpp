//===- SourceEscapeCheck.cpp - C+ token-level out-parameter escape -*- C++ -*-===//
#include "Sema/SourceEscapeCheck.h"
#include "Sema/CPlusLexer.h"

#include <cctype>
#include <set>
#include <string>
#include <vector>

namespace cplus {
namespace {

constexpr size_t kNPos = static_cast<size_t>(-1);

bool isTypeWord(const std::string &w) {
  static const std::set<std::string> words = {
      "void",    "char",     "short",    "int",      "long",
      "float",   "double",   "signed",   "unsigned", "const",
      "volatile","restrict", "struct",   "union",    "enum",
      "static",  "register", "inline",   "extern",   "typedef",
      "_Bool",   "bool",     "auto",     "uintptr_t","intptr_t",
      "size_t",  "ssize_t",  "ptrdiff_t","uint8_t",  "uint16_t",
      "uint32_t","uint64_t", "int8_t",   "int16_t",  "int32_t",
      "int64_t", "resource", "class",    "owned",    "managed"};
  return words.count(w) != 0;
}

bool isControl(const std::string &w) {
  return w == "if" || w == "for" || w == "while" || w == "switch" ||
         w == "else" || w == "return" || w == "do" || w == "case" ||
         w == "default" || w == "goto" || w == "break" || w == "continue";
}

std::string stripDirectives(const std::string &source) {
  std::string out = source;
  size_t i = 0;
  bool continued = false;
  while (i < out.size()) {
    size_t end = out.find('\n', i);
    if (end == std::string::npos) end = out.size();
    size_t first = i;
    while (first < end && (out[first] == ' ' || out[first] == '\t')) ++first;
    bool directive = continued || (first < end && out[first] == '#');
    continued = false;
    if (directive) {
      continued = end > i && out[end - 1] == '\\';
      for (size_t k = first; k < end; ++k) out[k] = ' ';
    }
    i = end + 1;
  }
  return out;
}

class EscapeScan {
public:
  EscapeScan(const std::string &source, DiagnosticEngine &diags,
             const std::string &filename)
      : diags_(diags), filename_(filename) {
    for (const Token &t : lexCPlus(stripDirectives(source)))
      if (t.kind != TokKind::Whitespace && t.kind != TokKind::Comment &&
          t.kind != TokKind::EndOfFile)
        toks_.push_back(t);
  }

  void run() {
    int depth = 0;
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (toks_[i].text == "{" && depth == 0 && i > 0 &&
          toks_[i - 1].text == ")") {
        size_t close = matchBrace(i);
        if (close == kNPos) continue;
        scanFunction(i, close);
        i = close;
        continue;
      }
      if (toks_[i].text == "{") ++depth;
      else if (toks_[i].text == "}" && depth > 0) --depth;
    }
  }

private:
  DiagnosticEngine &diags_;
  std::string filename_;
  std::vector<Token> toks_;
  std::set<std::string> outParams_;
  std::set<std::string> outAliases_;
  std::set<std::string> locals_;
  std::set<std::string> localArrays_;
  std::set<std::string> taint_;

  size_t matchBrace(size_t open) const {
    int depth = 0;
    for (size_t i = open; i < toks_.size(); ++i) {
      if (toks_[i].text == "{") ++depth;
      else if (toks_[i].text == "}" && --depth == 0) return i;
    }
    return kNPos;
  }

  size_t matchOpenParen(size_t close) const {
    int depth = 0;
    for (size_t i = close + 1; i-- > 0;) {
      if (toks_[i].text == ")") ++depth;
      else if (toks_[i].text == "(" && --depth == 0) return i;
    }
    return kNPos;
  }

  bool isOut(const std::string &name) const {
    return outParams_.count(name) != 0 || outAliases_.count(name) != 0;
  }

  bool isDecl(const std::vector<std::string> &lhs) const {
    bool allIdent = true;
    int identCount = 0;
    for (const std::string &t : lhs) {
      if (isTypeWord(t)) return true;
      if (t.empty()) continue;
      if (!(isalpha(static_cast<unsigned char>(t[0])) || t[0] == '_'))
        allIdent = false;
      else
        ++identCount;
    }
    if (allIdent && identCount >= 2) return true;
    // Unknown typedef pointer declarator: `MyType *p` / `MyType **p`.
    if (lhs.size() >= 3 && isalpha(static_cast<unsigned char>(lhs[0][0]))) {
      size_t k = 1;
      while (k < lhs.size() && lhs[k] == "*") ++k;
      if (k >= 2 && k + 1 == lhs.size() &&
          isalpha(static_cast<unsigned char>(lhs[k][0])))
        return true;
    }
    return false;
  }

  std::string lastIdent(size_t begin, size_t end) const {
    for (size_t i = end; i-- > begin;) {
      if (toks_[i].kind == TokKind::Identifier && !isTypeWord(toks_[i].text))
        return toks_[i].text;
    }
    return "";
  }

  void collectDecl(size_t begin, size_t end) {
    std::string name = lastIdent(begin, end);
    if (name.empty()) return;
    locals_.insert(name);
    for (size_t i = begin; i < end; ++i)
      if (toks_[i].text == "[") {
        localArrays_.insert(name);
        break;
      }
  }

  void parseParams(size_t begin, size_t end) {
    size_t start = begin;
    int depth = 0;
    for (size_t i = begin; i <= end; ++i) {
      const std::string &s = i < end ? toks_[i].text : ",";
      if (s == "(") ++depth;
      else if (s == ")") --depth;
      if (s != "," || depth != 0) continue;
      bool pointer = false;
      for (size_t k = start; k < i; ++k)
        if (toks_[k].text == "*") pointer = true;
      std::string name = lastIdent(start, i);
      if (!name.empty() && !isTypeWord(name)) {
        locals_.erase(name);
        if (pointer) outParams_.insert(name);
      }
      start = i + 1;
    }
  }

  void scanFunction(size_t bodyOpen, size_t bodyClose) {
    outParams_.clear();
    outAliases_.clear();
    locals_.clear();
    localArrays_.clear();
    taint_.clear();
    size_t openP = matchOpenParen(bodyOpen - 1);
    if (openP == kNPos) return;
    size_t closeP = bodyOpen - 1;
    parseParams(openP + 1, closeP);

    size_t stmtStart = bodyOpen + 1;
    int paren = 0, brack = 0;
    for (size_t i = bodyOpen + 1; i < bodyClose; ++i) {
      const std::string &s = toks_[i].text;
      if (s == "(") ++paren;
      else if (s == ")" && paren > 0) --paren;
      else if (s == "[") ++brack;
      else if (s == "]" && brack > 0) --brack;
      else if (s == ";" && paren == 0 && brack == 0) {
        processStmt(stmtStart, i);
        stmtStart = i + 1;
      }
    }
  }

  void processStmt(size_t begin, size_t end) {
    while (begin < end && (toks_[begin].text == "}" || toks_[begin].text == "{" ||
                           toks_[begin].text == ";"))
      ++begin;
    if (begin >= end) return;
    if (toks_[begin].text == "return") {
      if (taintedRhs(begin + 1, end)) {
        Diag d;
        const Token &at = toks_[begin];
        d.level = DiagLevel::Error;
        d.file = filename_;
        d.line = at.line;
        d.column = at.column;
        d.message = "[CPLUS-PROVENANCE] local-address escape: returned "
                    "pointer is the address of stack memory associated with "
                    "a local variable";
        d.help = "suggested correction: return a heap allocation or a "
                 "caller-owned pointer instead of a frame-local address";
        diags_.report(std::move(d));
      }
      return;
    }
    if (isControl(toks_[begin].text)) return;
    size_t eq = kNPos;
    int paren = 0, brack = 0;
    for (size_t i = begin; i < end; ++i) {
      const std::string &s = toks_[i].text;
      if (s == "(") ++paren;
      else if (s == ")" && paren > 0) --paren;
      else if (s == "[") ++brack;
      else if (s == "]" && brack > 0) --brack;
      else if (s == "=" && paren == 0 && brack == 0) {
        eq = i;
        break;
      }
    }
    if (eq == kNPos) {
      collectDecl(begin, end);
      return;
    }
    std::vector<std::string> lhs;
    for (size_t i = begin; i < eq; ++i) lhs.push_back(toks_[i].text);
    bool decl = isDecl(lhs);
    size_t rhsBegin = eq + 1;

    std::string base;
    bool targetOut = false;
    if (decl) {
      collectDecl(begin, eq);
      base = lastIdent(begin, eq);
      targetOut = false;
    } else if (!lhs.empty() && lhs[0] == "*" && lhs.size() >= 2 &&
               toks_[begin + 1].kind == TokKind::Identifier) {
      base = toks_[begin + 1].text;
      targetOut = isOut(base);
    } else if (!lhs.empty() && toks_[begin].kind == TokKind::Identifier) {
      base = toks_[begin].text;
      targetOut = isOut(base) ||
                  (!locals_.count(base) && !localArrays_.count(base));
    }
    if (base.empty()) return;

    bool paramAlias = rhsIsParamAlias(rhsBegin, end);
    if (paramAlias && (decl || locals_.count(base) != 0))
      outAliases_.insert(base);
    if (taintedRhs(rhsBegin, end)) {
      if (targetOut) {
        Diag d;
        const Token &at = toks_[begin];
        d.level = DiagLevel::Error;
        d.file = filename_;
        d.line = at.line;
        d.column = at.column;
        d.message = "[CPLUS-LIFETIME] address of local escapes through "
                    "out-parameter";
        d.help = "suggested correction: store the value through the "
                 "out-parameter instead of the address of a frame-local "
                 "object";
        diags_.report(std::move(d));
      } else {
        taint_.insert(base);
      }
    }
  }

  bool rhsIsParamAlias(size_t begin, size_t end) const {
    bool saw = false;
    for (size_t i = begin; i < end; ++i) {
      if (toks_[i].kind != TokKind::Identifier) {
        const std::string &s = toks_[i].text;
        if (s != "(" && s != ")" && s != "*" && s != "&") return false;
        continue;
      }
      const std::string &w = toks_[i].text;
      if (isStructTag(i)) continue;
      if (isOut(w)) {
        saw = true;
        continue;
      }
      if (isTypeWord(w)) continue;
      return false;
    }
    return saw;
  }

  bool isStructTag(size_t i) const {
    return i > 0 && (toks_[i - 1].text == "struct" ||
                     toks_[i - 1].text == "union" ||
                     toks_[i - 1].text == "enum");
  }

  bool taintedRhs(size_t begin, size_t end) const {
    for (size_t i = begin; i < end; ++i) {
      const Token &t = toks_[i];
      if (t.text == "&" && i + 1 < end &&
          toks_[i + 1].kind == TokKind::Identifier) {
        if (locals_.count(toks_[i + 1].text) != 0 &&
            outParams_.count(toks_[i + 1].text) == 0)
          return true;
      }
      if (t.kind != TokKind::Identifier) continue;
      if (i > begin && (toks_[i - 1].text == "." || toks_[i - 1].text == "->"))
        continue;
      if (taint_.count(t.text) != 0) return true;
      if (localArrays_.count(t.text) != 0 &&
          (i + 1 >= end || toks_[i + 1].text != "["))
        return true;
    }
    return false;
  }
};

} // namespace

void checkSourceEscapes(const std::string &source, DiagnosticEngine &diags,
                        const std::string &filename) {
  EscapeScan scan(source, diags, filename);
  scan.run();
}

} // namespace cplus
