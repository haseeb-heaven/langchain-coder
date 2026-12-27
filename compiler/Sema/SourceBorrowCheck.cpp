//===- SourceBorrowCheck.cpp - C+ token-level borrow/thread checks -*- C++ -*-===//
#include "Sema/SourceBorrowCheck.h"
#include "Sema/CPlusLexer.h"

#include <cctype>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace cplus {
namespace {

constexpr size_t kNPos = static_cast<size_t>(-1);

bool isAssignOp(const std::string &s) {
  return s == "=" || s == "+=" || s == "-=" || s == "*=" || s == "/=" ||
         s == "%=" || s == "&=" || s == "|=" || s == "^=" || s == "<<=" ||
         s == ">>=";
}

bool isTypeWord(const std::string &w) {
  static const std::set<std::string> words = {
      "void",    "char",   "short",  "int",      "long",     "float",
      "double",  "signed", "unsigned", "const",  "volatile", "restrict",
      "struct",  "union",  "enum",   "static",   "register", "inline",
      "extern",  "typedef","_Bool",  "bool",     "auto",     "size_t",
      "uintptr_t","intptr_t","resource","class", "owned",    "managed"};
  return words.count(w) != 0;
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

std::vector<Token> lex(const std::string &source) {
  std::vector<Token> toks;
  for (const Token &t : lexCPlus(stripDirectives(source)))
    if (t.kind != TokKind::Whitespace && t.kind != TokKind::Comment &&
        t.kind != TokKind::EndOfFile)
      toks.push_back(t);
  return toks;
}

size_t matchForward(const std::vector<Token> &toks, size_t open,
                    const std::string &openCh, const std::string &closeCh) {
  int depth = 0;
  for (size_t i = open; i < toks.size(); ++i) {
    if (toks[i].text == openCh) ++depth;
    else if (toks[i].text == closeCh && --depth == 0) return i;
  }
  return kNPos;
}

size_t matchBack(const std::vector<Token> &toks, size_t close,
                 const std::string &openCh, const std::string &closeCh) {
  int depth = 0;
  for (size_t i = close + 1; i-- > 0;) {
    if (toks[i].text == closeCh) ++depth;
    else if (toks[i].text == openCh && --depth == 0) return i;
  }
  return kNPos;
}

struct Summary {
  std::vector<std::string> params;
  std::set<int> written; // parameter indices written through
};

void splitParams(const std::vector<Token> &toks, size_t begin, size_t end,
                 Summary &out) {
  size_t start = begin;
  int depth = 0;
  for (size_t i = begin; i <= end; ++i) {
    const std::string &s = i < end ? toks[i].text : ",";
    if (s == "(") ++depth;
    else if (s == ")" && depth > 0) --depth;
    if (s != "," || depth != 0) continue;
    bool pointer = false;
    std::string name;
    for (size_t k = start; k < i; ++k) {
      if (toks[k].text == "*") pointer = true;
      if (toks[k].kind == TokKind::Identifier && !isTypeWord(toks[k].text))
        name = toks[k].text;
    }
    out.params.push_back(pointer ? name : "");
    start = i + 1;
  }
}

/// True when `name` is a parameter and the tokens in [begin, end) write
/// through it (`*name = ...`, `name->f = ...`, `name[i] = ...`).
int writtenParamIndex(const std::vector<Token> &toks, size_t begin, size_t end,
                      const Summary &summary) {
  size_t op = kNPos;
  int paren = 0, brack = 0;
  for (size_t i = begin; i < end; ++i) {
    const std::string &s = toks[i].text;
    if (s == "(") ++paren;
    else if (s == ")" && paren > 0) --paren;
    else if (s == "[") ++brack;
    else if (s == "]" && brack > 0) --brack;
    else if (paren == 0 && brack == 0 && isAssignOp(s)) {
      op = i;
      break;
    }
  }
  if (op == kNPos) {
    // `++*p` / `--*p` / `p[i]++` write through the operand.
    for (size_t i = begin; i < end; ++i)
      if (toks[i].text == "++" || toks[i].text == "--") {
        op = i;
        break;
      }
    if (op == kNPos) return -1;
  }
  size_t target = begin;
  if (op < end) {
    // Find the target base in the left-hand / operand tokens.
    if (op == kNPos || op == begin) return -1;
    if (toks[begin].text == "(" && toks[begin + 1].text == "*") target = begin + 2;
    else if (toks[begin].text == "*") target = begin + 1;
    else if (toks[begin].kind == TokKind::Identifier) target = begin;
    else return -1;
  }
  if (target >= end || toks[target].kind != TokKind::Identifier) return -1;
  if (isTypeWord(toks[target].text)) return -1;
  for (size_t k = 0; k < summary.params.size(); ++k)
    if (!summary.params[k].empty() && summary.params[k] == toks[target].text) {
      if (toks[begin].text == "*" || (toks[begin].text == "(" && begin + 1 < end &&
                                      toks[begin + 1].text == "*"))
        return static_cast<int>(k);
      if (target + 1 < end &&
          (toks[target + 1].text == "->" || toks[target + 1].text == "[" ||
           toks[target + 1].text == "."))
        return static_cast<int>(k);
      if (op < end && (toks[op].text == "++" || toks[op].text == "--") &&
          toks[begin].text == "*")
        return static_cast<int>(k);
    }
  return -1;
}

bool isDeclarator(const std::vector<Token> &toks, size_t nameIdx) {
  size_t j = nameIdx;
  while (j > 0 && (toks[j - 1].text == "*" || toks[j - 1].text == "&")) --j;
  if (j == 0) return false;
  const Token &prev = toks[j - 1];
  if (prev.kind != TokKind::Identifier) return false;
  if (isTypeWord(prev.text)) return true;
  static const std::set<std::string> keywords = {
      "return", "if", "while", "for", "switch", "else", "do", "case",
      "goto", "sizeof"};
  if (keywords.count(prev.text) != 0) return false;
  if (j - 1 == 0) return true;
  const std::string &before = toks[j - 2].text;
  return before == ";" || before == "{" || before == "}" ||
         before == "static" || before == "extern" || before == "struct" ||
         before == "union" || before == "enum";
}

std::string normalizeArg(const std::vector<Token> &toks, size_t begin,
                         size_t end) {
  while (begin < end && (toks[begin].text == "(" || toks[begin].text == ")"))
    ++begin;
  while (end > begin && (toks[end - 1].text == ")")) --end;
  std::string key;
  for (size_t i = begin; i < end; ++i) {
    if (toks[i].kind == TokKind::Identifier || toks[i].kind == TokKind::Number)
      key += toks[i].text;
    else
      key += toks[i].text;
  }
  return key;
}

void collectSummaries(const std::vector<Token> &toks,
                      std::map<std::string, Summary> &summaries) {
  int depth = 0;
  for (size_t i = 0; i < toks.size(); ++i) {
    if (toks[i].text == "{" && depth == 0 && i > 0 &&
        toks[i - 1].text == ")") {
      size_t close = matchForward(toks, i, "{", "}");
      if (close == kNPos) return;
      size_t openP = matchBack(toks, i - 1, "(", ")");
      if (openP == kNPos || openP == 0 ||
          toks[openP - 1].kind != TokKind::Identifier) {
        i = close;
        continue;
      }
      std::string name = toks[openP - 1].text;
      Summary summary;
      splitParams(toks, openP + 1, i - 1, summary);
      size_t stmt = i + 1;
      int paren = 0, brack = 0;
      for (size_t k = i + 1; k < close; ++k) {
        const std::string &s = toks[k].text;
        if (s == "(") ++paren;
        else if (s == ")" && paren > 0) --paren;
        else if (s == "[") ++brack;
        else if (s == "]" && brack > 0) --brack;
        else if (s == ";" && paren == 0 && brack == 0) {
          int idx = writtenParamIndex(toks, stmt, k, summary);
          if (idx >= 0) summary.written.insert(idx);
          stmt = k + 1;
        }
      }
      summaries[name] = summary;
      i = close;
      continue;
    }
    if (toks[i].text == "{") ++depth;
    else if (toks[i].text == "}" && depth > 0) --depth;
  }
}

} // namespace

void checkUnsupportedThreads(const std::string &source, DiagnosticEngine &diags,
                             const std::string &filename) {
  std::vector<Token> toks = lex(source);
  for (size_t i = 0; i < toks.size(); ++i) {
    const std::string &s = toks[i].text;
    if (s == "pthread_create" || s == "thrd_create") {
      Diag d;
      d.level = DiagLevel::Error;
      d.file = filename;
      d.line = toks[i].line;
      d.column = toks[i].column;
      d.message = "[CPLUS-WASM] thread support is unavailable in the "
                  "single-threaded WebAssembly target; data-race analysis is "
                  "native-only";
      d.help = "run the native c+ compiler for threaded programs";
      diags.report(std::move(d));
      return;
    }
  }
}

void checkSameCallAliasing(const std::string &source, DiagnosticEngine &diags,
                           const std::string &filename) {
  std::vector<Token> toks = lex(source);
  std::map<std::string, Summary> summaries;
  collectSummaries(toks, summaries);
  for (size_t i = 0; i + 1 < toks.size(); ++i) {
    if (toks[i].kind != TokKind::Identifier) continue;
    auto sit = summaries.find(toks[i].text);
    if (sit == summaries.end() || toks[i + 1].text != "(") continue;
    if (isDeclarator(toks, i)) continue;
    size_t close = matchForward(toks, i + 1, "(", ")");
    if (close == kNPos || (close + 1 < toks.size() && toks[close + 1].text == "{"))
      continue;
    if (sit->second.written.size() < 2) continue;
    std::vector<std::pair<int, std::string>> args;
    size_t start = i + 2;
    int depth = 0, argIdx = 0;
    for (size_t k = i + 2; k <= close; ++k) {
      const std::string &s = k < close ? toks[k].text : ",";
      if (s == "(") ++depth;
      else if (s == ")" && depth > 0) --depth;
      if (s != "," || depth != 0) continue;
      if (start < k) args.push_back({argIdx, normalizeArg(toks, start, k)});
      ++argIdx;
      start = k + 1;
    }
    for (const auto &a : args) {
      if (!sit->second.written.count(a.first)) continue;
      for (const auto &b : args) {
        if (b.first <= a.first || !sit->second.written.count(b.first)) continue;
        if (a.second == b.second && !a.second.empty()) {
          Diag d;
          d.level = DiagLevel::Warning;
          d.file = filename;
          d.line = toks[i].line;
          d.column = toks[i].column;
          d.message = "[CPLUS-BORROW] exclusive mutable borrow violated: "
                      "arguments " + std::to_string(a.first) + " and " +
                      std::to_string(b.first) +
                      " both borrow the same object passed to '" +
                      toks[i].text + "'";
          d.help = "suggested correction: pass distinct objects or make the "
                   "helper take one object";
          diags.report(std::move(d));
        }
      }
    }
  }
}

} // namespace cplus
