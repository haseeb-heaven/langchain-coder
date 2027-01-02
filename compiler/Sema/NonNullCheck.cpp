//===- NonNullCheck.cpp - C+ obvious-null static check -----------*- C++ -*-===//
// Safe-mode-only, token-level diagnostic for modern C+ sources.  It rejects
// only an exact null constant (NULL or integer literal 0) written into a
// binding this translation unit shows to be a raw pointer.  Syntax check,
// NOT a type system: no lowered C, no layout change, no legacy-C run.
//===----------------------------------------------------------------------===//
#include "Sema/NonNullCheck.h"
#include "Sema/CPlusLexer.h"
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>
#include <functional>
#include <cctype>
#include <cstdio>
#include <sstream>
namespace cplus {
namespace {
constexpr size_t kNPos = static_cast<size_t>(-1);
bool isMark(const Token &t) {
  return t.kind == TokKind::Identifier &&
         (t.text == "CPLUS_NULLABLE" || t.text == "cplus_nullable");
}
bool isNonNullMark(const Token &t) {
  return t.kind == TokKind::Identifier && t.text == "cplus_nonnull";
}
bool isZeroLiteral(const Token &t) {
  if (t.kind != TokKind::Number) return false;
  std::string s = t.text;
  while (!s.empty() && (s.back() == 'u' || s.back() == 'U' || s.back() == 'l' || s.back() == 'L')) s.pop_back();
  if (s.size() > 2 && (s.compare(0, 2, "0x") == 0 ||
                       s.compare(0, 2, "0X") == 0)) s = s.substr(2);
  return !s.empty() && s.find_first_not_of('0') == std::string::npos;
}
std::string maskDirectiveComments(const std::string &line, bool &inBlock) {
  std::string out;
  bool inStr = false, inChar = false;
  for (size_t i = 0; i < line.size(); ++i) {
    char c = line[i];
    if (inBlock) {
      if (c == '*' && i + 1 < line.size() && line[i + 1] == '/') {
        inBlock = false;
        ++i;
        out += "  ";
      } else {
        out += ' ';
      }
      continue;
    }
    if (inStr || inChar) {
      out += c;
      if (c == '\\' && i + 1 < line.size()) {
        out += line[++i];
        continue;
      }
      if (inStr && c == '"') inStr = false;
      if (inChar && c == '\'') inChar = false;
      continue;
    }
    if (c == '/' && i + 1 < line.size() && line[i + 1] == '/') break;
    if (c == '/' && i + 1 < line.size() && line[i + 1] == '*') {
      inBlock = true;
      ++i;
      out += "  ";
      continue;
    }
    if (c == '"') inStr = true;
    else if (c == '\'') inChar = true;
    out += c;
  }
  return out;
}
int parseArrayLen(const std::string &s) {
  if (s.empty()) return 0;
  int base = 10;
  size_t i = 0;
  if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
    base = 16;
    i = 2;
  }
  int value = 0;
  for (; i < s.size(); ++i) {
    char c = s[i];
    int digit = -1;
    if (c >= '0' && c <= '9') digit = c - '0';
    else if (base == 16 && c >= 'a' && c <= 'f') digit = c - 'a' + 10;
    else if (base == 16 && c >= 'A' && c <= 'F') digit = c - 'A' + 10;
    else if (c == 'u' || c == 'U' || c == 'l' || c == 'L') break;
    else return 0;
    if (digit >= base || value > 100000) return 0;
    value = value * base + digit;
  }
  return value;
}
bool isTagWord(const std::string &w) { return w == "struct" || w == "union" || w == "enum"; }
bool isTypeWord(const std::string &w) {
  static const std::set<std::string> words = {
      "void", "char", "short", "int", "long", "float", "double", "signed",
      "unsigned", "const", "volatile", "restrict", "__restrict",
      "__restrict__", "struct", "union", "enum", "static", "extern",
      "register", "inline", "_Atomic", "_Bool", "bool", "_Complex",
      "typedef", "auto", "resource", "class", "owned", "managed"};
  return words.count(w) != 0;
}
bool isBoundary(const Token &t) {
  return t.kind == TokKind::Punct &&
         (t.text == ";" || t.text == "," || t.text == ")" || t.text == "]" || t.text == "}");
}
struct ParamInfo {
  std::string name;
  bool pointer = false, nullable = false;
};
struct FuncInfo {
  std::string name;
  bool ptrReturn = false, nullableReturn = false;
  size_t bodyOpen = kNPos;
  std::vector<ParamInfo> params;
};
struct VarInfo { bool nullable = false; };
struct MemberInfo {
  std::string name;
  bool pointer = false;
  bool nullable = false;
  bool nonNullContract = false;
  bool aggregate = false;
  std::string aggregateName;
  int arrayDims = 0;
  std::vector<int> arrayLens;
};
struct AggregateInfo {
  std::vector<MemberInfo> members;
  bool isUnion = false;
};
struct InitTarget {
  bool pointer = false;
  bool nullable = false;
  bool nonNullContract = false;
  bool aggregate = false;
  std::string aggregateName;
  int arrayDims = 0;
  std::vector<int> arrayLens;
  std::string label;
};
struct DeclType {
  std::string name;
  bool pointer = false;
  bool nullable = false;
  bool aggregate = false;
  std::string aggregateName;
  int arrayDims = 0;
  std::vector<int> arrayLens;
  bool valid = false;
};
struct InitClause {
  size_t s = 0, e = 0;
};
bool isQualifierWord(const std::string &w) {
  return w == "const" || w == "volatile" || w == "restrict" ||
         w == "__restrict" || w == "__restrict__" || w == "static" ||
         w == "extern" || w == "register" || w == "auto" || w == "inline";
}
class Checker {
public:
  Checker(const std::string &source, DiagnosticEngine &diags,
          const std::string &filename)
      : source_(source), diags_(diags), filename_(filename) {
    for (const Token &t : lexCPlus(source))
      if (t.kind != TokKind::Whitespace && t.kind != TokKind::Comment &&
          t.kind != TokKind::EndOfFile) toks_.push_back(t);
  }
  void run() {
    collectTypedefs();
    collectAggregates();
    collectFunctions();
    collectNullMacros(source_);
    scan();
  }
private:
  void collectNullMacros(const std::string &source) {
    std::map<std::string, std::vector<Token>> defs;
    std::istringstream in(source);
    std::string raw;
    bool inBlock = false;
    struct Cond {
      bool parentSkip = false;
      bool known = false;
      bool value = true;
      bool inElse = false;
    };
    std::vector<Cond> conds;
    auto skipping = [&]() {
      if (conds.empty()) return false;
      const Cond &c = conds.back();
      return c.parentSkip || (c.known && (c.inElse ? c.value : !c.value));
    };
    auto literalCondition = [](const std::string &text) {
      size_t p = 0;
      while (p < text.size() && (text[p] == ' ' || text[p] == '\t')) ++p;
      size_t e = p;
      while (e < text.size() &&
             (std::isalnum(static_cast<unsigned char>(text[e])) ||
              text[e] == '_'))
        ++e;
      std::string word = text.substr(p, e - p);
      if (word.empty()) return -1;
      if (word.find_first_not_of("0123456789") != std::string::npos) return -1;
      // A decimal literal is nonzero exactly when one of its digits is, so a
      // value above INT_MAX can be classified without std::stoi overflow (#1095).
      return word.find_first_not_of('0') != std::string::npos ? 1 : 0;
    };
    while (std::getline(in, raw)) {
      while (!raw.empty() && raw.back() == '\\') {
        raw.pop_back();
        std::string next;
        if (!std::getline(in, next)) break;
        raw += next;
      }
      std::string line = maskDirectiveComments(raw, inBlock);
      size_t p = line.find_first_not_of(" \t\r");
      if (p == std::string::npos || line[p] != '#') continue;
      ++p;
      while (p < line.size() && (line[p] == ' ' || line[p] == '\t')) ++p;
      size_t w = p;
      while (w < line.size() &&
             (std::isalnum(static_cast<unsigned char>(line[w])) ||
              line[w] == '_'))
        ++w;
      std::string directive = line.substr(p, w - p);
      if (directive == "if") {
        int v = literalCondition(line.substr(w));
        conds.push_back({skipping(), v >= 0, v != 0, false});
      } else if (directive == "ifdef" || directive == "ifndef") {
        conds.push_back({skipping(), false, true, false});
      } else if (directive == "elif") {
        if (!conds.empty()) {
          int v = literalCondition(line.substr(w));
          conds.back().known = v >= 0;
          conds.back().value = v != 0;
          conds.back().inElse = false;
        }
      } else if (directive == "else") {
        if (!conds.empty()) conds.back().inElse = true;
      } else if (directive == "endif") {
        if (!conds.empty()) conds.pop_back();
      }
      if (skipping()) continue;
      if (directive == "undef") {
        size_t q = line.find_first_not_of(" \t", w);
        if (q != std::string::npos && q < line.size()) {
          size_t e = q;
          while (e < line.size() &&
                 (std::isalnum(static_cast<unsigned char>(line[e])) ||
                  line[e] == '_'))
            ++e;
          if (e > q) defs.erase(line.substr(q, e - q));
        }
        continue;
      }
      if (directive != "define") continue;
      size_t q = line.find_first_not_of(" \t", w);
      if (q == std::string::npos || q >= line.size()) continue;
      size_t e = q;
      while (e < line.size() &&
             (std::isalnum(static_cast<unsigned char>(line[e])) ||
              line[e] == '_'))
        ++e;
      if (e == q) continue;
      if (e < line.size() && line[e] == '(') continue; // function-like
      std::string name = line.substr(q, e - q);
      if (name == "NULL" || name == "nullptr") continue;
      std::string replacement = line.substr(e);
      std::vector<Token> rtoks;
      for (const Token &t : lexCPlus(replacement))
        if (t.kind != TokKind::Whitespace && t.kind != TokKind::Comment &&
            t.kind != TokKind::EndOfFile)
          rtoks.push_back(t);
      if (rtoks.empty())
        defs.erase(name);
      else
        defs[name] = rtoks;
    }
    bool changed = true;
    while (changed) {
      changed = false;
      for (const auto &kv : defs) {
        if (nullMacros_.count(kv.first)) continue;
        if (tokensAreNullExpr(kv.second)) {
          nullMacros_.insert(kv.first);
          changed = true;
        }
      }
    }
  }
  bool isNullToken(const Token &t) const {
    if (t.kind == TokKind::Identifier)
      return t.text == "NULL" || t.text == "nullptr" ||
             nullMacros_.count(t.text) != 0;
    return isZeroLiteral(t);
  }
  bool tokensAreNullExpr(const std::vector<Token> &ts) const {
    if (ts.empty()) return false;
    auto localMatch = [&](size_t open) {
      int depth = 0;
      for (size_t i = open; i < ts.size(); ++i) {
        if (ts[i].text == "(") ++depth;
        else if (ts[i].text == ")" && --depth == 0) return i;
      }
      return kNPos;
    };
    size_t s = 0, e = ts.size();
    while (s < e && ts[s].text == "(") {
      size_t rp = localMatch(s);
      if (rp == kNPos || rp >= e) break;
      bool looksCast = false;
      for (size_t j = s + 1; j < rp; ++j) {
        const std::string &w = ts[j].text;
        if (isTypeName(w) || isTypeWord(w) || w == "*" || isMark(ts[j]) ||
            w == "const" || w == "volatile" || w == "restrict") {
          looksCast = true;
          continue;
        }
        looksCast = false;
        break;
      }
      if (looksCast) {
        s = rp + 1;
        continue;
      }
      if (rp == e - 1) {
        ++s;
        --e;
        continue;
      }
      break;
    }
    return s < e && s + 1 == e && isNullToken(ts[s]);
  }
  bool isTypeName(const std::string &w) const { return isTypeWord(w) || typedefIsPointer_.count(w) != 0 || typedefs_.count(w) != 0; }
  bool isPointerTypedef(const std::string &w) const {
    auto it = typedefIsPointer_.find(w);
    return it != typedefIsPointer_.end() && it->second;
  }
  size_t match(size_t open) const {
    int depth = 0;
    for (size_t i = open; i < toks_.size(); ++i)
      if (toks_[i].text == "(") ++depth;
      else if (toks_[i].text == ")" && --depth == 0) return i;
    return kNPos;
  }
  void collectTypedefs() {
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (toks_[i].text != "typedef") continue;
      // The declaration ends at the top-level ';'.  Struct/union bodies
      // inside the typedef have their own semicolons and must not end it.
      size_t end = i + 1;
      int brace = 0, paren = 0, bracket = 0;
      for (; end < toks_.size(); ++end) {
        const std::string &t = toks_[end].text;
        if (t == "{") ++brace;
        else if (t == "}") { if (brace > 0) --brace; }
        else if (t == "(") ++paren;
        else if (t == ")") { if (paren > 0) --paren; }
        else if (t == "[") ++bracket;
        else if (t == "]") { if (bracket > 0) --bracket; }
        else if (t == ";" && brace == 0 && paren == 0 && bracket == 0) break;
      }
      bool hasStar = false;
      std::string alias;
      int depth = 0;
      for (size_t j = i + 1; j < end; ++j) {
        const std::string &t = toks_[j].text;
        if (t == "{") { ++depth; continue; }
        if (t == "}") { if (depth > 0) --depth; continue; }
        if (depth != 0) continue; // fields inside a struct body
        if (t == "*") { hasStar = true; continue; }
        if (toks_[j].kind != TokKind::Identifier) continue;
        if (isTypeName(t) || isMark(toks_[j])) continue;
        if (j > 0 && isTagWord(toks_[j - 1].text)) continue;
        alias = t; // the last top-level identifier is the typedef name
      }
      if (!alias.empty()) {
        typedefs_.insert(alias);
        typedefIsPointer_[alias] =
            hasStar || isPointerTypedefAliasSource(i, end);
      }
    }
  }
  bool isPointerTypedefAliasSource(size_t begin, size_t end) const {
    // Detect `typedef ExistingPtr Alias;` where ExistingPtr resolves to a
    // pointer typedef, looking only outside struct/union bodies.
    int depth = 0;
    for (size_t j = begin + 1; j < end; ++j) {
      const std::string &t = toks_[j].text;
      if (t == "{") { ++depth; continue; }
      if (t == "}") { if (depth > 0) --depth; continue; }
      if (depth != 0) continue;
      if (toks_[j].kind == TokKind::Identifier && isPointerTypedef(t))
        return true;
    }
    return false;
  }
  size_t findClose(size_t open, const char *o, const char *c) const {
    int depth = 0;
    for (size_t i = open; i < toks_.size(); ++i) {
      if (toks_[i].text == o) ++depth;
      else if (toks_[i].text == c && --depth == 0) return i;
    }
    return kNPos;
  }
  size_t findStatementEnd(size_t start) const {
    int brace = 0, paren = 0, bracket = 0;
    for (size_t i = start; i < toks_.size(); ++i) {
      const std::string &t = toks_[i].text;
      if (t == "{") ++brace;
      else if (t == "}") { if (brace > 0) --brace; }
      else if (t == "(") ++paren;
      else if (t == ")") { if (paren > 0) --paren; }
      else if (t == "[") ++bracket;
      else if (t == "]") { if (bracket > 0) --bracket; }
      else if (t == ";" && brace == 0 && paren == 0 && bracket == 0) return i;
    }
    return toks_.size();
  }
  MemberInfo parseMemberSegment(size_t s, size_t e, bool first,
                                std::string &baseAgg,
                                bool &basePtrTypedef) const {
    MemberInfo m;
    {
      int paren = 0, bracket = 0, brace = 0;
      for (size_t i = s; i < e; ++i) {
        const std::string &t = toks_[i].text;
        if (t == "(") ++paren;
        else if (t == ")") { if (paren > 0) --paren; }
        else if (t == "[") ++bracket;
        else if (t == "]") { if (bracket > 0) --bracket; }
        else if (t == "{") ++brace;
        else if (t == "}") { if (brace > 0) --brace; }
        else if (t == ":" && paren == 0 && bracket == 0 && brace == 0) {
          e = i;
          break;
        }
      }
    }
    std::vector<size_t> ids;
    {
      int paren = 0, bracket = 0, brace = 0;
      for (size_t i = s; i < e; ++i) {
        const Token &tk = toks_[i];
        const std::string &t = tk.text;
        if (t == "(") { ++paren; continue; }
        if (t == ")") { if (paren > 0) --paren; continue; }
        if (t == "[") {
          if (paren == 0 && brace == 0 && bracket == 0) {
            ++m.arrayDims;
            size_t close = findClose(i, "[", "]");
            int len = 0;
            if (close != kNPos && close == i + 2 &&
                toks_[i + 1].kind == TokKind::Number)
              len = parseArrayLen(toks_[i + 1].text);
            m.arrayLens.push_back(len);
          }
          ++bracket;
          continue;
        }
        if (t == "]") { if (bracket > 0) --bracket; continue; }
        if (t == "{") { ++brace; continue; }
        if (t == "}") { if (brace > 0) --brace; continue; }
        if (paren != 0 || bracket != 0 || brace != 0) continue;
        if (t == "*") m.pointer = true;
        if (isMark(tk)) m.nullable = true;
        if (isNonNullMark(tk)) m.nonNullContract = true;
        if (tk.kind == TokKind::Identifier && !isMark(tk) &&
            !isNonNullMark(tk))
          ids.push_back(i);
      }
    }
    std::string name;
    for (size_t idx : ids) {
      const std::string &w = toks_[idx].text;
      if (isTypeWord(w) || isPointerTypedef(w) || isNonNullMark(toks_[idx]))
        continue;
      if (idx > s && (toks_[idx - 1].text == "struct" ||
                      toks_[idx - 1].text == "union" ||
                      toks_[idx - 1].text == "enum"))
        continue;
      if (isTypeName(w) || aggregates_.count(w) || typedefAggregate_.count(w))
        continue;
      name = w;
    }
    if (first) {
      for (size_t k = 0; k < ids.size(); ++k) {
        size_t idx = ids[k];
        const std::string &w = toks_[idx].text;
        if (w == "struct" || w == "union") {
          if (idx + 1 < e && toks_[idx + 1].kind == TokKind::Identifier)
            baseAgg = toks_[idx + 1].text;
          continue;
        }
        if (w == "enum") continue;
        if (idx > s && (toks_[idx - 1].text == "struct" ||
                        toks_[idx - 1].text == "union"))
          continue;
        if (isPointerTypedef(w)) { basePtrTypedef = true; continue; }
        if (!w.empty() && w == name) continue;
        auto ta = typedefAggregate_.find(w);
        if (ta != typedefAggregate_.end()) { baseAgg = ta->second; continue; }
        if (aggregates_.count(w)) baseAgg = w;
      }
    }
    m.name = name;
    m.pointer = m.pointer || basePtrTypedef;
    if (!m.pointer && !baseAgg.empty()) {
      m.aggregate = true;
      m.aggregateName = baseAgg;
    }
    return m;
  }
  std::vector<MemberInfo> parseMembers(size_t begin, size_t end) const {
    std::vector<MemberInfo> members;
    size_t declStart = begin;
    int brace = 0, paren = 0, bracket = 0;
    auto flushDecl = [&](size_t declEnd) {
      std::string baseAgg;
      bool basePtrTypedef = false;
      bool first = true;
      size_t segStart = declStart;
      auto flushSeg = [&](size_t segEnd) {
        MemberInfo m = parseMemberSegment(segStart, segEnd, first, baseAgg,
                                          basePtrTypedef);
        first = false;
        if (!m.name.empty()) members.push_back(m);
      };
      int p = 0, b = 0, br = 0;
      for (size_t k = declStart; k < declEnd; ++k) {
        const std::string &t = toks_[k].text;
        if (t == "(") ++p;
        else if (t == ")") { if (p > 0) --p; }
        else if (t == "[") ++b;
        else if (t == "]") { if (b > 0) --b; }
        else if (t == "{") ++br;
        else if (t == "}") { if (br > 0) --br; }
        else if (t == "," && p == 0 && b == 0 && br == 0) {
          flushSeg(k);
          segStart = k + 1;
        }
      }
      flushSeg(declEnd);
    };
    for (size_t i = begin; i < end; ++i) {
      const std::string &t = toks_[i].text;
      if (t == "{") ++brace;
      else if (t == "}") { if (brace > 0) --brace; }
      else if (t == "(") ++paren;
      else if (t == ")") { if (paren > 0) --paren; }
      else if (t == "[") ++bracket;
      else if (t == "]") { if (bracket > 0) --bracket; }
      else if (t == ";" && brace == 0 && paren == 0 && bracket == 0) {
        flushDecl(i);
        declStart = i + 1;
      }
    }
    return members;
  }
  void collectAggregates() {
    for (size_t i = 0; i < toks_.size(); ++i) {
      const std::string &kw = toks_[i].text;
      if (kw != "struct" && kw != "union") continue;
      size_t j = i + 1;
      std::string tag;
      if (j < toks_.size() && toks_[j].kind == TokKind::Identifier) {
        tag = toks_[j].text;
        ++j;
      }
      if (j >= toks_.size() || toks_[j].text != "{") continue;
      size_t close = findClose(j, "{", "}");
      if (close == kNPos) continue;
      size_t declEnd = close + 1;
      while (declEnd < toks_.size() && toks_[declEnd].text != ";") ++declEnd;
      bool isTypedef = i > 0 && toks_[i - 1].text == "typedef";
      std::vector<std::string> declarators;
      {
        int bracket = 0;
        for (size_t k = close + 1; k < declEnd; ++k) {
          const std::string &s = toks_[k].text;
          if (s == "[") ++bracket;
          else if (s == "]") { if (bracket > 0) --bracket; }
          else if (bracket == 0 && toks_[k].kind == TokKind::Identifier &&
                   !isMark(toks_[k]) && !isTypeWord(s)) {
            declarators.push_back(s);
          }
        }
      }
      std::string key = tag;
      if (key.empty() && isTypedef && !declarators.empty())
        key = declarators.front();
      if (key.empty()) continue;
      AggregateInfo info;
      info.members = parseMembers(j + 1, close);
      info.isUnion = kw == "union";
      aggregates_[key] = info;
      if (isTypedef)
        for (const std::string &d : declarators) typedefAggregate_[d] = key;
    }
    for (size_t i = 0; i < toks_.size(); ++i) {
      if (toks_[i].text != "typedef") continue;
      size_t end = findStatementEnd(i + 1);
      std::string alias;
      std::string target;
      int depth = 0;
      for (size_t k = i + 1; k < end; ++k) {
        const std::string &s = toks_[k].text;
        if (s == "{") { ++depth; continue; }
        if (s == "}") { if (depth > 0) --depth; continue; }
        if (depth != 0) continue;
        if ((s == "struct" || s == "union") && k + 1 < end &&
            toks_[k + 1].kind == TokKind::Identifier) {
          if (aggregates_.count(toks_[k + 1].text)) target = toks_[k + 1].text;
          ++k;
          continue;
        }
        if (toks_[k].kind != TokKind::Identifier || isMark(toks_[k]) ||
            isTypeWord(s) || isTagWord(s))
          continue;
        if (aggregates_.count(s)) {
          if (target.empty()) target = s;
        } else if (typedefAggregate_.count(s)) {
          if (target.empty()) target = typedefAggregate_[s];
        } else if (!isTypeName(s)) {
          alias = s;
        }
      }
      if (!alias.empty() && !target.empty()) typedefAggregate_[alias] = target;
    }
  }

  DeclType parseDeclarationBefore(size_t eqIdx) const {
    DeclType out;
    size_t start = 0;
    for (size_t k = eqIdx; k > 0; --k) {
      const std::string &p = toks_[k - 1].text;
      if (p == ";" || p == "{" || p == "}" || p == ":") { start = k; break; }
    }
    size_t i = start;
    bool sawType = false;
    std::string baseAgg;
    bool basePtrTypedef = false;
    bool pointer = false, nullable = false;
    int arrayDims = 0;
    std::vector<int> arrayLens;
    std::string name;
    while (i < eqIdx) {
      const Token &tk = toks_[i];
      const std::string &t = tk.text;
      if (t == ",") {
        pointer = false; nullable = false; arrayDims = 0; name.clear();
        ++i;
        continue;
      }
      if (isMark(tk)) { nullable = true; ++i; continue; }
      if (isNonNullMark(tk)) { ++i; continue; }
      if (isQualifierWord(t)) { ++i; continue; }
      if (!sawType) {
        if (t == "struct" || t == "union") {
          if (i + 1 < eqIdx && toks_[i + 1].kind == TokKind::Identifier) {
            baseAgg = toks_[i + 1].text;
            sawType = true;
            i += 2;
            continue;
          }
          return out;
        }
        if (t == "enum") {
          if (i + 1 < eqIdx && toks_[i + 1].kind == TokKind::Identifier) {
            sawType = true;
            i += 2;
            continue;
          }
          return out;
        }
        if (isTypeWord(t)) { sawType = true; ++i; continue; }
        if (tk.kind == TokKind::Identifier &&
            (typedefAggregate_.count(t) || aggregates_.count(t) ||
             typedefs_.count(t) || isPointerTypedef(t))) {
          sawType = true;
          if (isPointerTypedef(t)) basePtrTypedef = true;
          auto ta = typedefAggregate_.find(t);
          if (ta != typedefAggregate_.end()) baseAgg = ta->second;
          else if (aggregates_.count(t)) baseAgg = t;
          ++i;
          continue;
        }
        return out;
      }
      if (t == "struct" || t == "union" || t == "enum") return out;
      if (isTypeWord(t)) { ++i; continue; }
      if (t == "*") { pointer = true; ++i; continue; }
      if (t == "[") {
        size_t close = findClose(i, "[", "]");
        if (close == kNPos || close >= eqIdx) return out;
        ++arrayDims;
        int len = 0;
        if (close == i + 2 && toks_[i + 1].kind == TokKind::Number)
          len = parseArrayLen(toks_[i + 1].text);
        arrayLens.push_back(len);
        i = close + 1;
        continue;
      }
      if (tk.kind == TokKind::Identifier && name.empty()) {
        name = t;
        ++i;
        continue;
      }
      return out;
    }
    if (!sawType || name.empty()) return out;
    out.name = name;
    out.pointer = pointer || basePtrTypedef;
    out.nullable = nullable;
    out.aggregate = !out.pointer && !baseAgg.empty();
    out.aggregateName = baseAgg;
    out.arrayDims = arrayDims;
    out.arrayLens = arrayLens;
    out.valid = true;
    return out;
  }

  std::vector<ParamInfo> parseParams(size_t begin, size_t end) const {
    std::vector<ParamInfo> out;
    if (end <= begin) return out;
    if (end == begin + 1 && toks_[begin].text == "void") return out;
    size_t start = begin;
    int paren = 0, bracket = 0;
    for (size_t i = begin; i <= end; ++i) {
      bool split = i == end;
      if (!split) {
        const std::string &s = toks_[i].text;
        if (s == "(") ++paren;
        else if (s == ")") --paren;
        else if (s == "[") ++bracket;
        else if (s == "]") --bracket;
        else if (s == "," && paren == 0 && bracket == 0) split = true;
      }
      if (!split) continue;
      ParamInfo p;
      for (size_t j = start; j < i; ++j) {
        const Token &t = toks_[j];
        if (t.text == "*") p.pointer = true;
        if (isMark(t)) p.nullable = true;
        if (t.kind == TokKind::Identifier && isPointerTypedef(t.text))
          p.pointer = true;
        if (t.kind == TokKind::Identifier && !isTypeName(t.text) &&
            !isMark(t) && !(j > start && isTagWord(toks_[j - 1].text)))
          p.name = t.text;
      }
      out.push_back(p);
      start = i + 1;
    }
    return out;
  }
  void collectFunctions() {
    for (size_t lp = 0; lp < toks_.size(); ++lp) {
      if (toks_[lp].text != "(" || lp == 0 ||
          toks_[lp - 1].kind != TokKind::Identifier) continue;
      const std::string &name = toks_[lp - 1].text;
      if (name == "if" || name == "while" || name == "for" ||
          name == "switch" || name == "return" || name == "sizeof") continue;
      size_t s = lp - 1;
      bool sawType = false, nullable = false;
      while (s > 0) {
        const Token &t = toks_[s - 1];
        if (t.text == "*") { --s; continue; }
        if (isMark(t)) { nullable = true; --s; continue; }
        if (t.kind == TokKind::Identifier && isTypeName(t.text)) {
          sawType = true;
          if (isTagWord(t.text) && s >= 2 &&
              toks_[s - 2].kind == TokKind::Identifier) s -= 2;
          else --s;
          continue;
        }
        if (t.kind == TokKind::Identifier && s >= 2 &&
            isTagWord(toks_[s - 2].text)) { --s; continue; }
        break;
      }
      if (!sawType) continue;
      size_t rp = match(lp);
      if (rp == kNPos) continue;
      FuncInfo f;
      f.name = name;
      f.nullableReturn = nullable;
      for (size_t q = s; q + 1 < lp; ++q) {
        if (toks_[q].text == "*") f.ptrReturn = true;
        if (toks_[q].kind == TokKind::Identifier && isPointerTypedef(toks_[q].text)) f.ptrReturn = true;
      }
      f.params = parseParams(lp + 1, rp);
      if (rp + 1 < toks_.size() && toks_[rp + 1].text == "{") f.bodyOpen = rp + 1;
      funcs_[name] = f;
    }
  }
  // True when nameIdx names a declarator with an explicit `*` and a visible
  // type word (or declared typedef) in front of it.
  bool declInfo(size_t nameIdx, bool &nullable) const {
    size_t k = nameIdx;
    nullable = false;
    bool hasStar = false;
    bool hasPtrTypedef = false;
    while (k > 0 && (toks_[k - 1].text == "*" || isMark(toks_[k - 1]))) {
      if (isMark(toks_[k - 1])) nullable = true;
      if (toks_[k - 1].text == "*") hasStar = true;
      --k;
    }
    size_t s = k;
    bool sawType = false;
    while (s > 0) {
      const Token &u = toks_[s - 1];
      if (isMark(u)) { nullable = true; --s; continue; }
      if (u.kind == TokKind::Identifier && isTypeName(u.text)) {
        sawType = true;
        if (isPointerTypedef(u.text)) hasPtrTypedef = true;
        if (isTagWord(u.text) && s >= 2 &&
            toks_[s - 2].kind == TokKind::Identifier) s -= 2;
        else --s;
        continue;
      }
      if (u.kind == TokKind::Identifier && s >= 2 &&
          isTagWord(toks_[s - 2].text)) { --s; continue; }
      break;
    }
    return sawType && (hasStar || hasPtrTypedef);
  }
  void report(size_t idx, const std::string &msg) {
    diags_.error("[CPLUS-NONNULL] " + msg, filename_, toks_[idx].line,
                 toks_[idx].column);
  }

  bool isNullExpr(size_t start, size_t end) const {
    while (start < end && toks_[start].text == "(") {
      size_t rp = match(start);
      if (rp == kNPos || rp >= end) break;
      bool looksCast = false;
      for (size_t j = start + 1; j < rp; ++j) {
        const std::string &w = toks_[j].text;
        if (isTypeName(w) || isTypeWord(w) || w == "*" || isMark(toks_[j]) ||
            w == "const" || w == "volatile" || w == "restrict") { looksCast = true; continue; }
        looksCast = false; break;
      }
      if (looksCast) { start = rp + 1; continue; }
      if (rp == end - 1) { ++start; --end; continue; }
      break;
    }
    size_t i = start;
    bool isNull = i < end && isNullToken(toks_[i]);
    return isNull && (i + 1 == end || isBoundary(toks_[i + 1]));
  }


  bool isBraceRange(size_t begin, size_t end) const {
    return begin < end && toks_[begin].text == "{" &&
           findClose(begin, "{", "}") == end - 1;
  }
  bool isZeroInitList(size_t begin, size_t end) const {
    if (!isBraceRange(begin, end)) return false;
    size_t s = begin + 1, e = end - 1;
    if (s < e && toks_[e - 1].text == ",") --e;
    return e == s + 1 && isZeroLiteral(toks_[s]);
  }
  bool isEmptyInitList(size_t begin, size_t end) const {
    if (!isBraceRange(begin, end)) return false;
    size_t s = begin + 1, e = end - 1;
    if (s < e && toks_[e - 1].text == ",") --e;
    return e == s;
  }
  size_t findTopLevelComma(size_t start, size_t end) const {
    int paren = 0, bracket = 0, brace = 0;
    for (size_t i = start; i < end; ++i) {
      const std::string &s = toks_[i].text;
      if (s == "(") ++paren;
      else if (s == ")") { if (paren > 0) --paren; }
      else if (s == "[") ++bracket;
      else if (s == "]") { if (bracket > 0) --bracket; }
      else if (s == "{") ++brace;
      else if (s == "}") { if (brace > 0) --brace; }
      else if (s == "," && paren == 0 && bracket == 0 && brace == 0) return i;
    }
    return end;
  }
  size_t findTopLevelEquals(size_t start, size_t end) const {
    int paren = 0, bracket = 0, brace = 0;
    for (size_t i = start; i < end; ++i) {
      const std::string &s = toks_[i].text;
      if (s == "(") ++paren;
      else if (s == ")") { if (paren > 0) --paren; }
      else if (s == "[") ++bracket;
      else if (s == "]") { if (bracket > 0) --bracket; }
      else if (s == "{") ++brace;
      else if (s == "}") { if (brace > 0) --brace; }
      else if (s == "=" && paren == 0 && bracket == 0 && brace == 0) return i;
    }
    return kNPos;
  }
  InitTarget memberTarget(const MemberInfo &m) const {
    InitTarget t;
    t.pointer = m.pointer;
    t.nullable = m.nullable;
    t.nonNullContract = m.nonNullContract;
    t.aggregate = m.aggregate;
    t.aggregateName = m.aggregateName;
    t.arrayDims = m.arrayDims;
    t.arrayLens = m.arrayLens;
    t.label = m.name;
    return t;
  }
  void reportPointerInit(size_t begin, size_t end, const std::string &label) {
    size_t at = begin;
    for (size_t i = begin; i < end; ++i)
      if (isNullToken(toks_[i])) { at = i; break; }
    report(at, "null constant assigned to non-nullable pointer" +
                   (label.empty() ? std::string() : " '" + label + "'"));
  }
  void checkPointerValue(const InitTarget &t, size_t begin, size_t end) {
    if (t.nullable || !t.nonNullContract || begin >= end) return;
    if (!isNullExpr(begin, end)) return;
    reportPointerInit(begin, end, t.label);
  }
  void checkValue(const InitTarget &target, size_t begin, size_t end) {
    if (begin >= end) return;
    if (isBraceRange(begin, end)) {
      if (target.arrayDims > 0 || target.aggregate) {
        checkInitializer(target, begin, end);
        return;
      }
      checkValue(target, begin + 1, end - 1);
      return;
    }
    if (target.arrayDims > 0 || target.aggregate) return;
    if (target.pointer) checkPointerValue(target, begin, end);
  }
  bool resolveDesignator(const InitTarget &base, size_t s, size_t end,
                         InitTarget &out, int &topMemberIdx) const {
    InitTarget cur = base;
    topMemberIdx = -1;
    size_t i = s;
    while (i < end) {
      const std::string &t = toks_[i].text;
      if (t == ".") {
        if (i + 1 >= end || toks_[i + 1].kind != TokKind::Identifier)
          return false;
        if (cur.arrayDims > 0 || !cur.aggregate) return false;
        auto it = aggregates_.find(cur.aggregateName);
        if (it == aggregates_.end()) return false;
        int idx = -1;
        for (size_t k = 0; k < it->second.members.size(); ++k)
          if (it->second.members[k].name == toks_[i + 1].text) {
            idx = static_cast<int>(k);
            break;
          }
        if (idx < 0) return false;
        if (topMemberIdx < 0) topMemberIdx = idx;
        cur = memberTarget(it->second.members[static_cast<size_t>(idx)]);
        i += 2;
      } else if (t == "[") {
        size_t close = findClose(i, "[", "]");
        if (close == kNPos || close >= end) return false;
        if (cur.arrayDims <= 0) return false;
        --cur.arrayDims;
        if (!cur.arrayLens.empty()) cur.arrayLens.erase(cur.arrayLens.begin());
        i = close + 1;
      } else {
        return false;
      }
    }
    out = cur;
    return true;
  }
  std::vector<InitClause> splitClauses(size_t begin, size_t end) const {
    std::vector<InitClause> clauses;
    size_t pos = begin;
    while (pos < end) {
      size_t comma = findTopLevelComma(pos, end);
      if (pos < comma) clauses.push_back({pos, comma});
      pos = (comma < end) ? comma + 1 : end;
    }
    return clauses;
  }
  size_t consumePositional(const InitTarget &target,
                           const std::vector<InitClause> &clauses, size_t idx,
                           int depth) {
    if (idx >= clauses.size() || depth > 24) return 0;
    const InitClause &c = clauses[idx];
    if (toks_[c.s].text == "." || toks_[c.s].text == "[") return 0;
    if (isBraceRange(c.s, c.e)) {
      checkInitializer(target, c.s, c.e);
      return 1;
    }
    if (target.arrayDims > 0) {
      int count = target.arrayLens.empty() ? 1 : target.arrayLens.front();
      if (count <= 0) count = 1;
      InitTarget elem = target;
      --elem.arrayDims;
      if (!elem.arrayLens.empty()) elem.arrayLens.erase(elem.arrayLens.begin());
      size_t consumed = 0;
      int elements = 0;
      while (idx + consumed < clauses.size() && elements < count) {
        size_t step = consumePositional(elem, clauses, idx + consumed, depth + 1);
        if (step == 0) break;
        consumed += step;
        ++elements;
      }
      return consumed;
    }
    if (target.aggregate) {
      auto it = aggregates_.find(target.aggregateName);
      if (it == aggregates_.end()) return 0;
      const std::vector<MemberInfo> &members = it->second.members;
      if (it->second.isUnion) {
        if (members.empty()) return 0;
        return consumePositional(memberTarget(members.front()), clauses, idx,
                                 depth + 1);
      }
      size_t consumed = 0;
      for (size_t m = 0; m < members.size() && idx + consumed < clauses.size();
           ++m) {
        if (toks_[clauses[idx + consumed].s].text == "." ||
            toks_[clauses[idx + consumed].s].text == "[")
          break;
        size_t step = consumePositional(memberTarget(members[m]), clauses,
                                        idx + consumed, depth + 1);
        if (step == 0) break;
        consumed += step;
      }
      return consumed;
    }
    if (target.pointer) checkPointerValue(target, c.s, c.e);
    return 1;
  }
  bool zeroInitNeedsNonNull(const InitTarget &t) const {
    if (t.nullable) return false;
    if (t.arrayDims > 0) {
      InitTarget elem = t;
      --elem.arrayDims;
      if (!elem.arrayLens.empty()) elem.arrayLens.erase(elem.arrayLens.begin());
      return zeroInitNeedsNonNull(elem);
    }
    if (t.pointer) return t.nonNullContract;
    if (!t.aggregate) return false;
    auto memo = zeroInitMemo_.find(t.aggregateName);
    if (memo != zeroInitMemo_.end()) return memo->second;
    if (!zeroInitVisiting_.insert(t.aggregateName).second) return false;
    bool result = false;
    auto it = aggregates_.find(t.aggregateName);
    if (it != aggregates_.end() && !it->second.members.empty()) {
      if (it->second.isUnion) {
        result =
            zeroInitNeedsNonNull(memberTarget(it->second.members.front()));
      } else {
        for (const MemberInfo &m : it->second.members)
          if (zeroInitNeedsNonNull(memberTarget(m))) {
            result = true;
            break;
          }
      }
    }
    zeroInitVisiting_.erase(t.aggregateName);
    zeroInitMemo_[t.aggregateName] = result;
    return result;
  }
  void reportImplicitZero(const InitTarget &t, size_t at,
                          const std::string &memberName) {
    if (!zeroInitNeedsNonNull(t)) return;
    std::string label = memberName.empty() ? t.label : memberName;
    report(at, "zero-initialization of non-nullable pointer" +
                   (label.empty() ? std::string() : " '" + label + "'"));
  }
  void checkAggregateElements(const std::string &aggName, size_t begin,
                              size_t end, size_t bracePos) {
    auto it = aggregates_.find(aggName);
    if (it == aggregates_.end()) return;
    const std::vector<MemberInfo> &members = it->second.members;
    if (members.empty()) return;
    std::vector<InitClause> clauses = splitClauses(begin, end);
    std::vector<bool> initialized(members.size(), false);
    size_t current = 0;
    for (size_t idx = 0; idx < clauses.size(); ++idx) {
      const InitClause &c = clauses[idx];
      if (toks_[c.s].text == "." || toks_[c.s].text == "[") {
        size_t eq = findTopLevelEquals(c.s, c.e);
        if (eq != kNPos) {
          InitTarget base;
          base.aggregate = true;
          base.aggregateName = aggName;
          InitTarget tgt;
          int memberIdx = -1;
          if (resolveDesignator(base, c.s, eq, tgt, memberIdx)) {
            checkValue(tgt, eq + 1, c.e);
            if (memberIdx >= 0) {
              initialized[static_cast<size_t>(memberIdx)] = true;
              current = static_cast<size_t>(memberIdx) + 1;
            }
          }
        }
        continue;
      }
      if (current >= members.size()) continue;
      initialized[current] = true;
      InitTarget tgt = memberTarget(members[current]);
      size_t used = consumePositional(tgt, clauses, idx, 0);
      if (used > 0) idx += used - 1;
      ++current;
    }
    if (!it->second.isUnion)
      for (size_t m = 0; m < members.size(); ++m)
        if (!initialized[m])
          reportImplicitZero(memberTarget(members[m]), bracePos, members[m].name);
  }
  void checkArrayElements(const InitTarget &target, size_t begin, size_t end,
                          size_t bracePos) {
    InitTarget elem = target;
    --elem.arrayDims;
    if (!elem.arrayLens.empty()) elem.arrayLens.erase(elem.arrayLens.begin());
    int len = target.arrayLens.empty() ? 0 : target.arrayLens.front();
    std::vector<bool> initialized(len > 0 ? static_cast<size_t>(len) : 0,
                                  false);
    std::vector<InitClause> clauses = splitClauses(begin, end);
    size_t current = 0;
    for (size_t idx = 0; idx < clauses.size(); ++idx) {
      const InitClause &c = clauses[idx];
      if (toks_[c.s].text == "[" || toks_[c.s].text == ".") {
        size_t eq = findTopLevelEquals(c.s, c.e);
        if (eq != kNPos) {
          if (toks_[c.s].text == "[") {
            size_t close = findClose(c.s, "[", "]");
            if (close == c.s + 2 && toks_[c.s + 1].kind == TokKind::Number) {
              int k = parseArrayLen(toks_[c.s + 1].text);
              if (k >= 0 && k < len) initialized[static_cast<size_t>(k)] = true;
              current = static_cast<size_t>(k) + 1;
            }
          }
          InitTarget tgt;
          int memberIdx = -1;
          if (resolveDesignator(target, c.s, eq, tgt, memberIdx))
            checkValue(tgt, eq + 1, c.e);
        }
        continue;
      }
      if (len > 0 && current < static_cast<size_t>(len))
        initialized[current] = true;
      size_t used = consumePositional(elem, clauses, idx, 0);
      if (used > 1) idx += used - 1;
      ++current;
    }
    if (zeroInitNeedsNonNull(elem))
      for (int k = 0; k < len; ++k)
        if (!initialized[static_cast<size_t>(k)])
          reportImplicitZero(elem, bracePos, "");
  }
  void checkInitializer(const InitTarget &target, size_t begin, size_t end) {
    if (begin >= end) return;
    if (target.arrayDims > 0) {
      if (!isBraceRange(begin, end)) return;
      if (isZeroInitList(begin, end) || isEmptyInitList(begin, end)) {
        reportImplicitZero(target, begin, target.label);
        return;
      }
      checkArrayElements(target, begin + 1, end - 1, begin);
      return;
    }
    if (target.aggregate) {
      if (!isBraceRange(begin, end)) return;
      if (isZeroInitList(begin, end) || isEmptyInitList(begin, end)) {
        reportImplicitZero(target, begin, target.label);
        return;
      }
      checkAggregateElements(target.aggregateName, begin + 1, end - 1, begin);
      return;
    }
    if (target.pointer) checkValue(target, begin, end);
  }

  void scan() {
    std::map<size_t, const FuncInfo *> bodies;
    for (const auto &entry : funcs_)
      if (entry.second.bodyOpen != kNPos) bodies[entry.second.bodyOpen] = &entry.second;
    std::vector<std::map<std::string, VarInfo>> scopes(1);
    std::vector<const FuncInfo *> active;
    for (size_t i = 0; i < toks_.size(); ++i) {
      const Token &t = toks_[i];
      if (t.text == "{") {
        scopes.emplace_back();
        auto it = bodies.find(i);
        if (it != bodies.end()) {
          active.push_back(it->second);
          for (const ParamInfo &p : it->second->params)
            if (p.pointer && !p.name.empty())
              scopes.back()[p.name] = VarInfo{p.nullable};
        }
        continue;
      }
      if (t.text == "}") {
        if (scopes.size() > 1) scopes.pop_back();
        if (!active.empty() && active.back()->bodyOpen == i) active.pop_back();
        continue;
      }
      if (t.text == ";") {
        bool nullable = false;
        if (i > 1 && toks_[i - 1].kind == TokKind::Identifier &&
            declInfo(i - 1, nullable))
          scopes.back()[toks_[i - 1].text] = VarInfo{nullable};
        continue;
      }
      if (t.text == "=" && i > 0 && i + 1 < toks_.size()) {
        DeclType dt = parseDeclarationBefore(i);
        if (dt.valid && (dt.arrayDims > 0 || dt.aggregate)) {
          size_t rhsEnd = i + 1;
          int p = 0, b = 0, br = 0;
          for (; rhsEnd < toks_.size(); ++rhsEnd) {
            const std::string &s = toks_[rhsEnd].text;
            if (s == "(") ++p; else if (s == ")") { if (p==0) break; --p; }
            else if (s == "[") ++b; else if (s == "]") --b;
            else if (s == "{") ++br; else if (s == "}") { if (br==0) break; --br; }
            else if ((s == ";" || s == ",") && p == 0 && b == 0 && br == 0) break;
          }
          InitTarget target;
          target.pointer = dt.pointer;
          target.nullable = dt.nullable;
          target.aggregate = dt.aggregate;
          target.aggregateName = dt.aggregateName;
          target.arrayDims = dt.arrayDims;
          target.arrayLens = dt.arrayLens;
          target.label = dt.name;
          checkInitializer(target, i + 1, rhsEnd);
        }
      }
      if (t.text == "=" && i > 0 && i + 1 < toks_.size() &&
          toks_[i - 1].kind == TokKind::Identifier) {
        size_t rhsEnd = i + 1;
        int p = 0, b = 0, br = 0;
        for (; rhsEnd < toks_.size(); ++rhsEnd) {
          const std::string &s = toks_[rhsEnd].text;
          if (s == "(") ++p; else if (s == ")") { if (p==0) break; --p; }
          else if (s == "[") ++b; else if (s == "]") --b;
          else if (s == "{") ++br; else if (s == "}") { if (br==0) break; --br; }
          else if ((s == ";" || s == ",") && p == 0 && b == 0 && br == 0) break;
        }
        if (isNullExpr(i + 1, rhsEnd)) {
          const std::string &name = toks_[i - 1].text;
          bool nullable = false;
          if (declInfo(i - 1, nullable)) {
            if (!nullable)
              report(i + 1, "null constant assigned to non-nullable pointer '" +
                             name + "'");
            scopes.back()[name] = VarInfo{nullable};
            continue;
          }
          if (!(i >= 2 && (toks_[i - 2].text == "." ||
                           toks_[i - 2].text == "->" ||
                           toks_[i - 2].text == "*"))) {
            for (auto s = scopes.rbegin(); s != scopes.rend(); ++s) {
              auto v = s->find(name);
              if (v == s->end()) continue;
              if (!v->second.nullable)
                report(i + 1, "null constant assigned to non-nullable pointer '" +
                               name + "'");
              break;
            }
          }
          continue;
        }
      }
      if (t.text == "return" && i + 1 < toks_.size() && !active.empty()) {
        size_t rhsEnd = i + 1;
        int p = 0, b = 0, br = 0;
        for (; rhsEnd < toks_.size(); ++rhsEnd) {
          const std::string &s = toks_[rhsEnd].text;
          if (s == "(") ++p; else if (s == ")") { if (p==0) break; --p; }
          else if (s == "[") ++b; else if (s == "]") --b;
          else if (s == "{") ++br; else if (s == "}") { if (br==0) break; --br; }
          else if (s == ";" && p == 0 && b == 0 && br == 0) break;
        }
        if (isNullExpr(i + 1, rhsEnd)) {
          const FuncInfo *f = active.back();
          if (f->ptrReturn && !f->nullableReturn)
            report(i + 1, "null constant returned from non-nullable pointer function '" +
                           f->name + "'");
          continue;
        }
      }
      if (t.text == "(" && i > 0 && toks_[i - 1].kind == TokKind::Identifier) {
        auto it = funcs_.find(toks_[i - 1].text);
        if (it == funcs_.end() || it->second.params.empty()) continue;
        size_t rp = match(i);
        if (rp == kNPos) continue;
        size_t arg = 0, start = i + 1;
        int paren = 0, bracket = 0;
        for (size_t j = i + 1; j <= rp; ++j) {
          bool split = j == rp;
          if (!split) {
            const std::string &s = toks_[j].text;
            if (s == "(") ++paren;
            else if (s == ")") --paren;
            else if (s == "[") ++bracket;
            else if (s == "]") --bracket;
            else if (s == "," && paren == 0 && bracket == 0) split = true;
          }
          if (!split) continue;
          if (arg < it->second.params.size()) {
            const ParamInfo &p = it->second.params[arg];
            if (p.pointer && !p.nullable && isNullExpr(start, j))
              report(start, "null constant passed to non-nullable pointer parameter" +
                             (p.name.empty() ? std::string() : " '" + p.name + "'"));
          }
          ++arg;
          start = j + 1;
        }
      }
    }
  }
  std::vector<Token> toks_;
  std::string source_;
  std::set<std::string> nullMacros_;
  std::set<std::string> typedefs_;
  std::map<std::string, bool> typedefIsPointer_;
  std::map<std::string, AggregateInfo> aggregates_;
  mutable std::map<std::string, bool> zeroInitMemo_;
  mutable std::set<std::string> zeroInitVisiting_;
  std::map<std::string, std::string> typedefAggregate_;
  std::map<std::string, FuncInfo> funcs_;
  DiagnosticEngine &diags_;
  std::string filename_;
};
} // namespace
void checkNonNullAssignments(const std::string &source,
                             DiagnosticEngine &diags,
                             const std::string &filename) {
  Checker checker(source, diags, filename);
  checker.run();
}
} // namespace cplus
