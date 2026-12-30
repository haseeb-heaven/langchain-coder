//===- Format.cpp - C+ source formatter -------------------------*- C++ -*-===//
//
// The formatter is deliberately token-based and conservative: it only decides
// where whitespace goes. Every non-whitespace token from the C+ lexer is
// emitted verbatim and in source order, so comments, string literals,
// preprocessor lines and template brackets are never rewritten.
//
// Layout rules:
//   * brace nesting sets the block indentation (4 spaces per level);
//   * `}` at the start of a line and `case`/`default`/access labels sit one
//     level out from their block;
//   * lines that continue an open `(`/`[` get one extra level;
//   * preprocessor directives and lines touched by a multi-line comment or
//     string are copied verbatim (trailing whitespace removed);
//   * runs of blank lines collapse to one.
//
//===----------------------------------------------------------------------===//

#include "Format.h"

#include "Sema/CPlusLexer.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

#include "llvm/Support/raw_ostream.h"

namespace cplus {
namespace {

constexpr unsigned kIndentWidth = 4;

bool isKeyword(const std::string &s) {
  static const std::unordered_set<std::string> kKeywords = {
      "auto",       "break",     "case",      "char",       "const",
      "continue",   "default",   "do",        "double",     "else",
      "enum",       "extern",    "float",     "for",        "goto",
      "if",         "inline",    "int",       "long",       "register",
      "restrict",   "return",    "short",     "signed",     "sizeof",
      "static",     "struct",    "switch",    "typedef",    "union",
      "unsigned",   "void",      "volatile",  "while",      "_Alignas",
      "_Alignof",   "_Atomic",   "_Bool",     "_Complex",   "_Generic",
      "_Imaginary", "_Noreturn", "_Static_assert", "_Thread_local",
      "alignas",    "alignof",   "bool",      "constexpr",  "static_assert",
      "thread_local", "typeof",  "__typeof__", "__attribute__", "__extension__",
      "asm",        "__asm",     "typename",  "template",   "class",
      "resource",   "managed",   "owned",     "move",       "borrow",
      "defer",      "self",      "cplus_new", "cplus_dealloc",
      "namespace",  "using"};
  return kKeywords.count(s) != 0;
}

/// Literal-spelling identifiers that can end an expression even though they
/// are spelled like keywords.
bool isLiteralWord(const std::string &s) {
  return s == "true" || s == "false" || s == "nullptr";
}

bool canEndExpression(const Token &t) {
  switch (t.kind) {
  case TokKind::Number:
  case TokKind::StringLit:
  case TokKind::CharLit:
    return true;
  case TokKind::Identifier:
    return !isKeyword(t.text) || isLiteralWord(t.text);
  case TokKind::Punct:
    return t.text == ")" || t.text == "]" || t.text == "++" || t.text == "--";
  default:
    return false;
  }
}

bool isUnaryOpToken(const std::string &s) {
  return s == "!" || s == "~" || s == "++" || s == "--" || s == "*" ||
         s == "&" || s == "+" || s == "-";
}

/// True when code[i] is a prefix operator rather than a binary/postfix one:
/// anything that cannot follow a complete expression is a prefix operator.
bool isPrefixUnary(const std::vector<Token> &code, size_t i) {
  const std::string &s = code[i].text;
  if (s == "!" || s == "~")
    return true;
  if (i == 0)
    return true;
  return !canEndExpression(code[i - 1]);
}

/// Marks aligned with `code`: a `<` that opens a template argument list and
/// the `>` (or `>>`) that closes it. Angle brackets not marked stay ordinary
/// comparison operators and get operator spacing.
struct TemplateMarks {
  std::vector<bool> open;
  std::vector<bool> close;
};

constexpr size_t kNpos = static_cast<size_t>(-1);

/// Scan from `open` (a `<`) for the matching `>`. Only type-ish tokens are
/// accepted inside; anything that looks like an expression (`+`, `?`, `;`,
/// `(`, an assignment, a shift) rejects the candidate so `a < b` stays a
/// comparison.
size_t findTemplateClose(const std::vector<Token> &code, size_t open) {
  int depth = 0;
  for (size_t j = open; j < code.size(); ++j) {
    const Token &t = code[j];
    if (t.kind == TokKind::Comment || t.kind == TokKind::Identifier ||
        t.kind == TokKind::Number || t.kind == TokKind::StringLit ||
        t.kind == TokKind::CharLit)
      continue;
    if (t.kind != TokKind::Punct)
      return kNpos;
    if (t.text == "<") {
      ++depth;
      continue;
    }
    if (t.text == ">") {
      if (--depth == 0)
        return j;
      if (depth < 0)
        return kNpos;
      continue;
    }
    if (t.text == ">>") {
      if (depth < 2)
        return kNpos;
      depth -= 2;
      if (depth == 0)
        return j;
      continue;
    }
    if (t.text == "::" || t.text == "," || t.text == "*" || t.text == "&" ||
        t.text == "..." || t.text == "[" || t.text == "]")
      continue;
    return kNpos;
  }
  return kNpos;
}

TemplateMarks markTemplates(const std::vector<Token> &code) {
  TemplateMarks marks;
  marks.open.assign(code.size(), false);
  marks.close.assign(code.size(), false);
  for (size_t i = 0; i < code.size(); ++i) {
    const Token &t = code[i];
    if (t.kind != TokKind::Punct || t.text != "<" || i == 0 ||
        i + 1 >= code.size())
      continue;
    const Token &prev = code[i - 1];
    if (prev.kind != TokKind::Identifier)
      continue;
    if (isKeyword(prev.text) && prev.text != "template")
      continue;
    const Token &next = code[i + 1];
    if (next.kind != TokKind::Identifier && next.kind != TokKind::Number)
      continue;
    size_t close = findTemplateClose(code, i);
    if (close == kNpos)
      continue;
    marks.open[i] = true;
    marks.close[close] = true;
  }
  return marks;
}

bool isLabelColon(const std::vector<Token> &code, size_t i, size_t lineBegin) {
  const Token &prev = code[i - 1];
  if (prev.kind == TokKind::Identifier &&
      (prev.text == "public" || prev.text == "private" ||
       prev.text == "protected"))
    return true;
  if (code[lineBegin].kind == TokKind::Identifier &&
      (code[lineBegin].text == "case" || code[lineBegin].text == "default"))
    return true;
  // A bare `label:` at the start of a line.
  return i == lineBegin + 1 && prev.kind == TokKind::Identifier;
}

/// Whether one space is emitted between code[i-1] and code[i].
bool spaceBefore(const std::vector<Token> &code, const TemplateMarks &marks,
                 size_t i, size_t lineBegin) {
  const Token &prev = code[i - 1];
  const Token &cur = code[i];
  const std::string &p = prev.text;
  const std::string &c = cur.text;

  if (cur.kind == TokKind::Comment || prev.kind == TokKind::Comment)
    return true;

  if (c == "," || c == ";")
    return false;
  if (c == ")" || c == "]" || c == "}")
    return false;
  if (p == "," || p == ";")
    return true;
  if (p == "(" || p == "[" || p == "{")
    return false;
  if (c == "(") {
    if (p == "sizeof" || p == "alignof" || p == "_Alignof" || p == "typeof" ||
        p == "__typeof__")
      return false;
    // A call/declarator hugs its `(`; control keywords and operators do not.
    if (prev.kind == TokKind::Identifier &&
        (!isKeyword(p) || isLiteralWord(p)))
      return false;
    if (p == ")" || p == "]")
      return false;
    return true;
  }
  if (c == "[")
    return !(canEndExpression(prev) || p == "]" || p == ")");
  if (c == "{")
    return true;
  if (p == "." || p == "->" || p == "::" || p == ".*" || p == "->*")
    return false;
  if (c == "." || c == "->" || c == "::" || c == ".*" || c == "->*")
    return false;
  if (c == ":")
    return !isLabelColon(code, i, lineBegin);
  if (p == ":")
    return true;

  // Template brackets hug their arguments: `map<string<arena>, int>`.
  if (marks.open[i] || marks.close[i])
    return false;
  if (marks.open[i - 1])
    return false;
  if (marks.close[i - 1])
    return true;

  if (c == "++" || c == "--")
    return !canEndExpression(prev);
  if (isUnaryOpToken(c) && isPrefixUnary(code, i))
    return true;
  if (isUnaryOpToken(p))
    return !isPrefixUnary(code, i - 1);
  return true;
}

std::string rstrip(const std::string &line) {
  size_t end = line.size();
  while (end > 0 && (line[end - 1] == ' ' || line[end - 1] == '\t' ||
                     line[end - 1] == '\r' || line[end - 1] == '\f' ||
                     line[end - 1] == '\v'))
    --end;
  return line.substr(0, end);
}

bool isDirectiveLine(const std::string &line) {
  for (char ch : line) {
    if (ch == ' ' || ch == '\t')
      continue;
    return ch == '#';
  }
  return false;
}

bool endsWithSplice(const std::string &line) {
  size_t end = line.size();
  while (end > 0 && (line[end - 1] == '\r' || line[end - 1] == ' ' ||
                     line[end - 1] == '\t'))
    --end;
  return end > 0 && line[end - 1] == '\\';
}

struct LineTokens {
  size_t begin = 0;
  size_t end = 0;
};

} // namespace

std::string formatCPlusSource(const std::string &source) {
  if (source.empty())
    return source;
  std::vector<Token> all = lexCPlus(source);
  std::vector<Token> code;
  code.reserve(all.size());
  for (auto &t : all)
    if (t.kind != TokKind::Whitespace)
      code.push_back(t);
  TemplateMarks marks = markTemplates(code);

  // Physical source lines without the trailing newline terminator.
  std::vector<std::string> raw;
  {
    size_t start = 0;
    for (size_t i = 0; i < source.size(); ++i) {
      if (source[i] == '\n') {
        raw.push_back(source.substr(start, i - start));
        start = i + 1;
      }
    }
    if (start < source.size())
      raw.push_back(source.substr(start));
  }
  const size_t nLines = raw.size();

  std::vector<LineTokens> lines(nLines + 1);
  std::vector<bool> verbatim(nLines + 1, false);
  for (size_t i = 0; i < code.size(); ++i) {
    unsigned line = code[i].line;
    if (line == 0 || line > nLines)
      continue;
    if (lines[line].begin == 0 && lines[line].end == 0)
      lines[line].begin = i;
    lines[line].end = i + 1;
    // A token spanning several lines (block comment, spliced string) keeps
    // every line it touches verbatim.
    unsigned extra = 0;
    for (char ch : code[i].text)
      if (ch == '\n')
        ++extra;
    if (extra > 0) {
      for (unsigned k = 0; k <= extra; ++k) {
        unsigned l = line + k;
        if (l <= nLines)
          verbatim[l] = true;
      }
    }
  }
  // Preprocessor directives (including continuations) stay verbatim.
  for (size_t l = 1; l <= nLines; ++l) {
    if (l > 1 && endsWithSplice(raw[l - 2])) {
      verbatim[l] = true;
      continue;
    }
    if (isDirectiveLine(raw[l - 1]))
      verbatim[l] = true;
  }

  std::string out;
  int depth = 0;
  int parenDepth = 0;
  bool prevBlank = false;
  for (size_t line = 1; line <= nLines; ++line) {
    LineTokens span = lines[line];
    if (verbatim[line]) {
      std::string text = rstrip(raw[line - 1]);
      out += text;
      out += '\n';
      prevBlank = text.empty();
    } else if (span.begin == span.end) {
      if (!prevBlank)
        out += '\n';
      prevBlank = true;
    } else {
      size_t i = span.begin;
      // A leading `}` closes its block on this line: indent one level out.
      int leadingClose = 0;
      while (i < span.end && code[i].text == "}") {
        ++leadingClose;
        ++i;
      }
      size_t j = span.begin;
      int leadingParenClose = 0;
      while (j < span.end &&
             (code[j].text == ")" || code[j].text == "]")) {
        ++leadingParenClose;
        ++j;
      }
      int level = depth - std::min(depth, leadingClose);
      int paren = parenDepth - std::min(parenDepth, leadingParenClose);
      if (paren > 0)
        ++level;
      const Token &first = code[span.begin];
      bool label = first.kind == TokKind::Identifier &&
                   (first.text == "case" || first.text == "default");
      if (!label && span.end - span.begin >= 2 &&
          first.kind == TokKind::Identifier &&
          code[span.begin + 1].text == ":")
        label = true;
      if (label && level > 0)
        --level;
      if (level < 0)
        level = 0;
      out.append(static_cast<size_t>(level) * kIndentWidth, ' ');
      for (size_t k = span.begin; k < span.end; ++k) {
        if (k > span.begin && spaceBefore(code, marks, k, span.begin))
          out += ' ';
        out += code[k].text;
      }
      out += '\n';
      prevBlank = false;
    }
    for (size_t k = span.begin; k < span.end; ++k) {
      const std::string &s = code[k].text;
      if (s == "{") {
        ++depth;
      } else if (s == "}") {
        if (depth > 0)
          --depth;
      } else if (s == "(" || s == "[") {
        ++parenDepth;
      } else if (s == ")" || s == "]") {
        if (parenDepth > 0)
          --parenDepth;
      }
    }
  }
  return out;
}

int runFormatCommand(int argc, char **argv, llvm::raw_ostream &out,
                     llvm::raw_ostream &err) {
  bool inPlace = false;
  bool check = false;
  std::vector<std::string> files;
  for (int i = 0; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "-i" || a == "--in-place") {
      inPlace = true;
    } else if (a == "--check") {
      check = true;
    } else if (a == "-h" || a == "--help") {
      out << "usage: c+ fmt [options] file...\n\n";
      out << "  (no options)  write the formatted source to stdout\n";
      out << "  -i, --in-place  rewrite each file in place\n";
      out << "  --check       exit 1 when a file is not formatted\n";
      out << "  -             read from stdin\n";
      return 0;
    } else if (a == "-") {
      files.push_back(a);
    } else if (a.size() > 1 && a[0] == '-') {
      err << "error: unknown option '" << a << "' for fmt\n";
      return 1;
    } else {
      files.push_back(a);
    }
  }
  if (files.empty()) {
    err << "error: fmt: no input files\n";
    return 1;
  }
  if (inPlace && check) {
    err << "error: --check cannot be combined with --in-place\n";
    return 1;
  }
  int rc = 0;
  for (const std::string &file : files) {
    std::string src;
    if (file == "-") {
      if (inPlace) {
        err << "error: stdin ('-') cannot be rewritten in place\n";
        return 1;
      }
      std::ostringstream buf;
      buf << std::cin.rdbuf();
      src = buf.str();
    } else {
      std::ifstream in(file, std::ios::binary);
      if (!in) {
        err << "error: cannot read '" << file << "'\n";
        rc = 1;
        continue;
      }
      std::ostringstream buf;
      buf << in.rdbuf();
      src = buf.str();
    }
    std::string formatted = formatCPlusSource(src);
    if (check) {
      if (formatted != src) {
        err << file
            << ": error: [CPLUS-FMT] file is not formatted; run 'c+ fmt -i "
            << file << "'\n";
        rc = 1;
      }
    } else if (inPlace) {
      if (formatted != src) {
        std::ofstream os(file, std::ios::binary | std::ios::trunc);
        os << formatted;
        if (!os) {
          err << "error: cannot write '" << file << "'\n";
          rc = 1;
        }
      }
    } else {
      out << formatted;
    }
  }
  return rc;
}

} // namespace cplus
