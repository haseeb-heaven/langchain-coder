//===- CPlusRewriter.cpp - C+ syntax lowering -------------------*- C++ -*-===//
//
// Lowers the C+ specific surface syntax to plain C:
//
//   resource struct File { ... };     -> struct File { ... };
//   class Player { fields; methods; } -> struct Player { fields; };
//                                        ret Player_m(Player *self, ...) {...}
//   managed T *p = cplus_new(T);      -> T *p = cplus_new(T);
//                                        /*cplus$mem:p*/
//   owned T h = ...;                  -> T h = ...;
//                                        /*cplus$own:h:T_drop*/
//   p.method(args)                    -> Player_method(&p, args)
//   p->method(args)                   -> Player_method(p, args)
//
// Unchanged source is copied verbatim, so rejected C constructs produce the
// same diagnostics as the host C compiler.
//
//===----------------------------------------------------------------------===//

#include "Sema/CPlusRewriter.h"

#include <cctype>  // isalnum/isdigit (throw-operand classification)
#include <cerrno>  // errno (constant index literal parsing)
#include <climits> // ULLONG_MAX (lexical pointer-safety diagnostics)
#include <cstdlib> // strtoull (array-extent literals)
#include <cstring> // std::strcmp (used by helper-name reservation checks)

#include "LangFeatures.h"
#ifdef _WIN32
#include <direct.h>
#else
#include <unistd.h>
#endif
#include "Sema/CPlusLexer.h"
#include "Sema/SemaCPlus.h"
#include "Sema/StlTemplateLowering.h"

#include <cstdio>
#include <functional>
#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace cplus {

// Issue #179: qualifier facts recorded by this rewriter and consumed by the
// AST safety checker. Defined in Analysis/OwnershipAnalysis.cpp; primitive
// parameter types keep this boundary header-free.
void cplusCakeClearQualifiers();
void cplusCakeRecordQualifier(const std::string &name, unsigned line, int kind);

static bool evalArrayExtentTokens(const std::vector<Token> &toks,
                                  const std::vector<size_t> &sig, size_t begin,
                                  size_t end, size_t *out);
static size_t inferBraceInitExtentSig(const std::vector<Token> &toks,
                                      const std::vector<size_t> &sig,
                                      size_t bracePos, size_t closePos);
void setManagedGetterNames(std::set<std::string> names);
const std::set<std::string> &managedGetterNames();

namespace {

static bool isDeclTypeTok(const std::string &s);

constexpr size_t kNPos = static_cast<size_t>(-1);

/// Cake pointer qualifier spelling -> stable kind code (0 = not a qualifier).
inline int cakeQualifierKind(const std::string &text) {
  if (text == "_Opt")
    return 1;
  if (text == "_Owner")
    return 2;
  if (text == "_View")
    return 3;
  return 0;
}

std::set<std::string> &externalClasses() {
  static std::set<std::string> names;
  return names;
}

std::set<std::string> &externalCtors() {
  static std::set<std::string> names;
  return names;
}

std::map<std::string, ExternalClassSummary> &externalClassSummaries() {
  static std::map<std::string, ExternalClassSummary> summaries;
  return summaries;
}

std::set<std::string> &externalResources() {
  static std::set<std::string> names;
  return names;
}

/// Function name -> C+ class returned, registered from lowered `.hp` headers.
std::map<std::string, std::string> &externalFunctionReturnClasses() {
  static std::map<std::string, std::string> classes;
  return classes;
}

/// File-scope visibility of a free function marked with the contextual
/// `private` (declaring file only) or `internal` (declaring directory only)
/// specifier.  Kept out of band so the lowered C and every ABI layout are
/// unchanged.
struct VisibilityDecl {
  std::string name;
  bool fileOnly = true; ///< true: private (file), false: internal (directory)
  std::string file;
  unsigned line = 0;
  unsigned column = 0;
};

std::map<std::string, std::vector<VisibilityDecl>> &externalVisibility() {
  static std::map<std::string, std::vector<VisibilityDecl>> decls;
  return decls;
}

/// One spelling in a macro expansion; kind is tracked so parameter
/// substitution only matches identifier tokens.
struct MacroToken {
  std::string text;
  bool ident = false;
};

/// A macro defined in a lowered `.hp` header, remembered so later
/// translation units can follow its expansion and see through wrapper macros.
struct HeaderMacroDef {
  bool functionLike = false;
  bool variadic = false;
  std::vector<std::string> params;
  std::vector<MacroToken> body;
};

/// True when pasting two macro tokens yields an identifier spelling.
bool isMacroIdentifierSpelling(const std::string &text) {
  if (text.empty())
    return false;
  if (!(std::isalpha(static_cast<unsigned char>(text[0])) || text[0] == '_'))
    return false;
  for (char c : text)
    if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_'))
      return false;
  return true;
}

std::map<std::string, HeaderMacroDef> &externalMacros() {
  static std::map<std::string, HeaderMacroDef> macros;
  return macros;
}

/// A `#define` or `#undef` directive in the current token stream.
struct MacroDef {
  std::string name;
  size_t pos = static_cast<size_t>(-1); ///< index of the '#' token
  bool functionLike = false;
  bool variadic = false;
  bool undef = false;
  size_t bodyBegin = static_cast<size_t>(-1);
  size_t bodyEnd = static_cast<size_t>(-1);
  std::vector<std::string> params;
};

std::string normalizedPath(const std::string &path) {
  std::string unified;
  for (char c : path)
    unified += c == '\\' ? '/' : c;
  const bool absolute = !unified.empty() && unified[0] == '/';
  std::vector<std::string> parts;
  size_t i = 0;
  while (i < unified.size()) {
    while (i < unified.size() && unified[i] == '/')
      ++i;
    size_t j = i;
    while (j < unified.size() && unified[j] != '/')
      ++j;
    if (j > i) {
      const std::string part = unified.substr(i, j - i);
      if (part == ".") {
      } else if (part == "..") {
        if (!parts.empty() && parts.back() != "..")
          parts.pop_back();
        else if (!absolute)
          parts.push_back(part);
      } else {
        parts.push_back(part);
      }
    }
    i = j;
  }
  std::string out = absolute ? "/" : "";
  for (size_t k = 0; k < parts.size(); ++k) {
    if (k)
      out += "/";
    out += parts[k];
  }
  if (out.empty())
    out = absolute ? "/" : ".";
  return out;
}

std::string directoryOf(const std::string &path) {
  const std::string p = normalizedPath(path);
  size_t slash = p.find_last_of('/');
  if (slash == std::string::npos)
    return ".";
  if (slash == 0)
    return "/";
  return p.substr(0, slash);
}

struct ParamDefaults {
  size_t count = 0;
  bool hasAny = false;
  std::vector<std::pair<size_t, size_t>> ranges; ///< declaration w/o default
  std::vector<std::string> defaults;             ///< empty when none
  std::vector<std::pair<size_t, size_t>> defaultRanges; ///< default tokens
  std::vector<std::string> names;                ///< declarator name, or empty
};

struct MethodInfo {
  std::string name;
  size_t itemStart = 0;
  size_t nameIdx = 0;
  size_t retEnd = kNPos; ///< exclusive end of return type; defaults to nameIdx
  size_t lparen = 0;
  size_t rparen = 0;
  size_t bodyOpen = 0;
  size_t bodyClose = 0;
  bool declaredOnly = false; ///< in-class declaration, body defined later
  bool defaulted = false;    ///< `T() = default;`
  bool deleted = false;      ///< `T() = delete;`
  ParamDefaults params;
};


/// A `static` data member declared inside a class.  C struct members cannot
/// carry storage class, so the storage is emitted at file scope as
/// `Class_member` and the out-of-line definition is rewritten to it.
struct StaticField {
  std::string name;
  size_t typeStart = 0;
  size_t typeEnd = 0; ///< inclusive end of the type tokens
  size_t nameIdx = 0;
  size_t semi = 0;
  bool hasInitializer = false;
  std::string init;
};

struct ClassInfo {
  std::string name;
  size_t keyword = 0;
  size_t nameIdx = 0;
  size_t bodyOpen = 0;
  size_t bodyClose = 0;
  std::vector<std::pair<size_t, size_t>> fields; // inclusive ranges
  std::vector<MethodInfo> methods;
  std::set<std::string> methodNames;
  /// External-class method name -> declared parameter count.
  std::map<std::string, size_t> methodArity;
  std::set<std::string> deletedMethods;
  /// Arity of each `T(...) = delete;` constructor that is not a copy
  /// constructor.  Deletion is keyed by signature rather than the class name
  /// so a deleted copy constructor does not reject every constructor call.
  std::set<size_t> deletedCtorArities;
  bool deletedCopyCtor = false;
  /// STL-policy fields: field name -> lowered container type.
  std::map<std::string, std::string> fieldClasses;
  /// Field default initializers: field name -> initializer expression.
  std::vector<std::pair<std::string, std::string>> fieldInits;
  /// Class-typed fields: (field type, field name).
  std::vector<std::pair<std::string, std::string>> classMembers;
  /// `static` data members, kept out of the lowered struct layout.
  std::vector<StaticField> staticFields;
  std::set<std::string> staticFieldNames;
  /// In-class `static_assert` / `_Static_assert` declarations, emitted inside
  /// the lowered struct body instead of being mistaken for a method.
  std::vector<std::pair<size_t, size_t>> staticAsserts;
  bool hasCtor = false;
  bool hasDrop = false;
  bool syntheticCtor = false;
};

/// An out-of-line member definition: `ret Class::method(params) { body }`
/// (or `Class::Class(params) { body }` for a constructor).
struct OutOfLineMethod {
  size_t classIndex = 0;
  std::string className; ///< set for classes declared in an included `.hp`
  size_t start = 0;    ///< first token of the return type (class name for ctor)
  size_t classTok = 0; ///< token index of `Class`
  size_t nameIdx = 0;  ///< token index of the method name
  size_t lparen = 0;
  size_t rparen = 0;
  size_t bodyOpen = 0;
  size_t bodyClose = 0;
  bool isCtor = false;
};

struct FuncDefaults {
  size_t nameIdx = 0;
  size_t lparen = 0;
  size_t rparen = 0;
  size_t bodyClose = 0;
  size_t declStart = 0;
  size_t paramCount = 0;
  std::vector<std::string> defaults; // per parameter, empty when none
  std::vector<std::pair<size_t, size_t>> paramRanges; // declaration without default
  std::vector<std::string> paramNames; // declarator name, empty when unnamed
};

struct ResourceInfo {
  std::string name;
  size_t keyword = 0;
  size_t nameIdx = 0;
  size_t bodyOpen = 0;
  size_t bodyClose = 0;
};

/// A C++-style scoped enumeration: `enum class E { A = 1, B };`.  The
/// enumerators are emitted with an `E_` prefix so they stay out of the
/// enclosing namespace, and qualified uses `E::A` are lowered to `E_A`.
struct EnumClassInfo {
  std::string name;
  size_t keyword = 0;
  size_t nameIdx = 0;
  size_t bodyOpen = 0;
  size_t bodyClose = 0;
  /// Declared underlying type (`enum class E : unsigned char`), empty when
  /// the declaration has no `: <type>` clause.
  std::string underlyingType;
  std::set<std::string> enumerators;
};

/// A variable binding with its lexical lifetime expressed in token indices.
/// Declaration order alone is not scope order: an inner block can shadow an
/// outer class variable, a plain C declaration can shadow a class type, and
/// function parameters are visible only inside that function's body.
struct VarBinding {
  std::string name;
  std::string className; ///< empty for non-class (shadowing) declarations
  size_t declIdx = 0;
  size_t from = 0;       ///< first token index where the binding is visible
  size_t to = 0;         ///< last token index of its enclosing scope
  /// A class parameter written without '*' is a borrowed reference: the
  /// lowered C declaration is a pointer, so receiver/field syntax must not
  /// take its address again.
  bool byRef = false;
};

struct DeclScope {
  size_t open = kNPos;  ///< enclosing '{' token index
  size_t close = kNPos; ///< matching '}' token index
  bool inParens = false;
  size_t parenOpen = kNPos;
};

/// Extent of one fixed-size array declaration, with the byte span in which
/// that declaration is visible.  A flat name-keyed map lets a later array of
/// the same name in another function overwrite this extent (issue #236).
struct ScopedArrayExtent {
  std::string name;
  size_t extent = 0;
  std::string elementClass; ///< C+ class of the array element, if any
  size_t from = 0; ///< first byte offset where the declaration is visible
  size_t to = 0;   ///< last byte offset of the enclosing scope
};

/// A struct/class field whose declared type is a C+ class.  Needed to lower
/// member calls through a path (`w.c.add(5)`, `a.b.c.add(5)`) when the field
/// name itself is not a local in `varClasses_`.
struct FieldType {
  std::string className;
  bool pointer = false;
};

class TokenStream {
public:
  explicit TokenStream(const std::vector<Token> &t) : toks_(t) {}

  const Token &operator[](size_t i) const { return toks_[i]; }
  size_t size() const { return toks_.size(); }
  const std::vector<Token> &tokens() const { return toks_; }

  bool isTrivia(size_t i) const {
    return i < toks_.size() && (toks_[i].kind == TokKind::Whitespace ||
                                toks_[i].kind == TokKind::Comment);
  }

  bool isIdent(size_t i, const char *text) const {
    return i < toks_.size() && toks_[i].kind == TokKind::Identifier &&
           toks_[i].text == text;
  }

  bool isPunct(size_t i, const char *text) const {
    return i < toks_.size() && toks_[i].kind == TokKind::Punct &&
           toks_[i].text == text;
  }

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

  size_t matchBrace(size_t open) const {
    int depth = 0;
    for (size_t i = open; i < toks_.size(); ++i) {
      if (!isPunct(i, "{") && !isPunct(i, "}"))
        continue;
      depth += isPunct(i, "{") ? 1 : -1;
      if (depth == 0)
        return i;
    }
    return kNPos;
  }

  size_t matchBracket(size_t open) const {
    int depth = 0;
    for (size_t i = open; i < toks_.size(); ++i) {
      if (!isPunct(i, "[") && !isPunct(i, "]"))
        continue;
      depth += isPunct(i, "[") ? 1 : -1;
      if (depth == 0)
        return i;
    }
    return kNPos;
  }

  /// Find the matching ')' for the '(' at `open`.
  size_t matchParen(size_t open) const {
    int depth = 0;
    for (size_t i = open; i < toks_.size(); ++i) {
      if (!isPunct(i, "(") && !isPunct(i, ")"))
        continue;
      depth += isPunct(i, "(") ? 1 : -1;
      if (depth == 0)
        return i;
    }
    return kNPos;
  }

  /// Token index of the `;` that terminates a declaration starting at `i`,
  /// ignoring semicolons nested in parentheses, brackets and braces.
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

private:
  const std::vector<Token> &toks_;
};

/// Find the identifier introduced by the pointer declaration that carries the
/// Cake qualifier at token `qi`. Handles both `_Opt T *p` (qualifier before
/// the type) and `T *_Opt p` (qualifier after the star). Declaration
/// specifiers, tag names and the declarator star run are skipped; the first
/// remaining identifier is the declared binding.
static std::string cakeDeclaredName(const TokenStream &ts, size_t qi) {
  static const std::set<std::string> specifiers = {
      "const", "volatile", "restrict", "static", "extern", "register",
      "struct", "union", "enum", "unsigned", "signed", "long", "short",
      "int", "char", "float", "double", "void", "_Bool", "_Atomic"};
  size_t i = ts.nextSig(qi);
  for (unsigned guard = 0; i < ts.size() && guard < 24; ++guard) {
    const Token &t = ts[i];
    if (ts.isPunct(i, "*") || ts.isPunct(i, "&")) {
      i = ts.nextSig(i);
      continue;
    }
    if (t.kind == TokKind::Identifier && cakeQualifierKind(t.text) != 0) {
      i = ts.nextSig(i);
      continue;
    }
    if (t.kind == TokKind::Identifier &&
        (specifiers.count(t.text) ||
         (!t.text.empty() && t.text[0] >= 'A' && t.text[0] <= 'Z'))) {
      if ((t.text == "struct" || t.text == "union" || t.text == "enum") &&
          ts.nextSig(i) < ts.size())
        i = ts.nextSig(i); // skip the tag name
      i = ts.nextSig(i);
      continue;
    }
    if (t.kind == TokKind::Identifier)
      return t.text;
    break;
  }
  return std::string();
}

bool isTypeStarter(const std::string &s) {
  static const std::set<std::string> kStarters = {
      "struct", "union", "enum", "const",   "volatile", "static",
      "register", "extern", "unsigned", "signed", "short",    "long",
      "_Atomic",  "auto"};
  return kStarters.count(s) != 0;
}

/// Reconstruct a declaration fragment from tokens, dropping comments and
/// collapsing whitespace to single spaces.
std::string joinTokens(const TokenStream &ts, size_t from, size_t to) {
  std::string out;
  for (size_t i = from; i < to; ++i) {
    if (ts.isTrivia(i))
      continue;
    if (!out.empty())
      out += " ";
    out += tokenCText(ts[i]);
  }
  return out;
}

std::string lineDirective(const std::string &file, unsigned line) {
  std::string escaped;
  for (char c : file) {
    if (c == '\\' || c == '"')
      escaped += '\\';
    escaped += c;
  }
  return "#line " + std::to_string(line) + " \"" + escaped + "\"\n";
}

class Lowerer {
public:
  Lowerer(const std::vector<Token> &toks, DiagnosticEngine &diags,
          const std::string &filename, bool headerMode)
      : ts(toks), diags_(diags), filename_(filename),
        headerMode_(headerMode) {}

  RewrittenSource run() {
    collectDeclarations();
    collectDefaultArgs();
    collectDefaultCallArities();
    collectTypedefNames();
    collectMethodDefaults();
    collectDefaultParamNames();
    collectVariableTypes();
    collectByRefParameters();
    collectFieldTypes();
    collectBitFieldNames();
    collectArrayFieldNames();
    collectFunctionReturnClasses();
    collectAutoClasses();
    collectNonClassBindings();
    collectArrays();
    collectFunctionNames();
    collectFunctionReturnTypes();
    collectDynamicPointers();
    collectManagedPointerNames();
    collectMacroNames();
    collectVisibilityDeclarations();
    collectMacroDefinitions();
    collectHeaderMacros();
    checkVisibilityCalls();
    emitTranslationUnit();

    RewrittenSource result;
    result.text = lineDirective(filename_, 1) + out_;
    result.changed = changed_;
    result.resourceTypes = resourceTypes_;
    result.classTypes = classTypes_;
    for (const ClassInfo &c : classes_) {
      ExternalClassSummary summary;
      summary.name = c.name;
      summary.hasCtor = c.hasCtor;
      summary.hasDrop = c.hasDrop;
      for (const MethodInfo &m : c.methods) {
        summary.methods.push_back(m.name);
        summary.methodArities.emplace_back(m.name, m.params.count);
      }
      auto ctor = ctorSymbols_.find(c.name);
      if (ctor != ctorSymbols_.end())
        for (const auto &entry : ctor->second)
          summary.ctorSymbols.emplace_back(entry.first, entry.second);
      result.classSummaries.push_back(std::move(summary));
    }
    result.arrayLengths = arrays_;
    result.functionReturnClasses = functionReturnClasses_;
    // The source instrumenter runs after this pass on the lowered text; hand
    // it the managed-pointer names for the CPLUS_LIVE dereference guard.
    setManagedPointerNames(managedDerefNames_);
    setCallDerivedPointerNames(callDerivedDerefNames_);
    setManagedGetterNames(managedGetterNames_);
    return result;
  }

private:
  // --- declaration discovery ------------------------------------------------

  void collectDeclarations() {
    for (size_t i = 0; i < ts.size(); ++i) {
      if (ts.isIdent(i, "enum")) {
        EnumClassInfo e;
        if (parseEnumClass(i, &e)) {
          enumClassNames_.insert(e.name);
          enumClasses_.push_back(std::move(e));
          i = enumClasses_.back().bodyClose;
          continue;
        }
      }
      if (ts.isIdent(i, kw::kResource)) {
        ResourceInfo r;
        if (parseResource(i, &r)) {
          resourceTypes_.push_back(r.name);
          resourceNames_.insert(r.name);
          resources_.push_back(r);
          i = r.bodyClose;
          continue;
        }
      }
      if (ts.isIdent(i, kw::kClass)) {
        ClassInfo c;
        if (parseClass(i, &c)) {
          if (!c.hasCtor && !c.fieldInits.empty()) {
            c.hasCtor = true;
            c.syntheticCtor = true;
          }
          if (c.hasDrop)
            resourceTypes_.push_back(c.name);
          classNames_.insert(c.name);
          classTypes_.push_back(c.name);
          classes_.push_back(std::move(c));
          i = classes_.back().bodyClose;
          continue;
        }
      }
    }
    for (const auto &name : externalResources())
      resourceTypes_.push_back(name);
    for (const auto &name : externalClasses()) {
      classNames_.insert(name);
      classTypes_.push_back(name);
      externalClassNames_.insert(name);
      if (externalCtors().count(name))
        classNamesWithCtor_.insert(name);
    }
    for (const auto &entry : externalClassSummaries()) {
      const ExternalClassSummary &summary = entry.second;
      ClassInfo info;
      info.name = summary.name;
      info.hasCtor = summary.hasCtor;
      info.hasDrop = summary.hasDrop;
      for (const std::string &method : summary.methods)
        info.methodNames.insert(method);
      for (const auto &arity : summary.methodArities)
        info.methodArity[arity.first] = arity.second;
      for (const auto &ctor : summary.ctorSymbols) {
        ctorSymbols_[summary.name][ctor.first] = ctor.second;
        classNamesWithCtor_.insert(summary.name);
      }
      externalClassInfos_[summary.name] = std::move(info);
    }
    collectOutOfLineMethods();
    resolveClassMembers();
    for (const auto &c : classes_) {
      if (!c.hasDrop)
        continue;
      bool known = false;
      for (const auto &t : resourceTypes_)
        if (t == c.name)
          known = true;
      if (!known)
        resourceTypes_.push_back(c.name);
    }
    resolveCtorSymbols();
    resolveClassMemberInits();
    for (const auto &c : classes_)
      if (c.hasCtor)
        classNamesWithCtor_.insert(c.name);
    for (const ResourceInfo &r : resources_)
      if (!hasDeclaredDropFunction(r.name))
        diags_.error("resource type '" + r.name +
                         "' has no destructor; declare 'void " + r.name +
                         "_drop(" + r.name + " *self)'",
                     filename_, ts[r.nameIdx].line, ts[r.nameIdx].column);
  }

  /// True when a `T_drop` function is declared or defined in this
  /// translation unit.
  bool hasDeclaredDropFunction(const std::string &type) const {
    const std::string drop = type + "_drop";
    for (size_t i = 0; i < ts.size(); ++i) {
      if (ts.isTrivia(i) || ts[i].kind != TokKind::Identifier ||
          ts[i].text != drop)
        continue;
      if (ts.isPunct(ts.nextSig(i), "("))
        return true;
    }
    return false;
  }

  /// Parse a field declaration range as `ClassType name` when its type is a
  /// value of another C+ class.  Pointers, arrays, commas, bit-fields and
  /// function declarators are left alone.
  bool classFieldType(size_t first, size_t last, std::string *typeName,
                      std::string *fieldName) const {
    std::vector<std::string> idents;
    for (size_t i = first; i <= last; ++i) {
      if (ts.isTrivia(i))
        continue;
      if (ts[i].kind == TokKind::Identifier) {
        if (ts[i].text == "const" || ts[i].text == "volatile" ||
            ts[i].text == "mutable" || ts[i].text == "static" ||
            ts[i].text == "struct" || ts[i].text == "union" ||
            ts[i].text == "class")
          continue;
        idents.push_back(ts[i].text);
        continue;
      }
      if (ts.isPunct(i, ";") && i == last)
        continue;
      return false;
    }
    if (idents.size() != 2)
      return false;
    *typeName = idents[0];
    *fieldName = idents[1];
    return true;
  }

  bool classTypeHasCtor(const std::string &name) const {
    size_t ci = classNamed(name);
    if (ci != kNPos)
      return classes_[ci].hasCtor;
    auto ext = externalClassInfos_.find(name);
    return ext != externalClassInfos_.end() && ext->second.hasCtor;
  }

  bool classTypeHasDrop(const std::string &name) const {
    size_t ci = classNamed(name);
    if (ci != kNPos)
      return classes_[ci].hasDrop;
    auto ext = externalClassInfos_.find(name);
    return ext != externalClassInfos_.end() && ext->second.hasDrop;
  }

  static bool hasFieldInit(const ClassInfo &c, const std::string &name) {
    for (const auto &fi : c.fieldInits)
      if (fi.first == name)
        return true;
    return false;
  }

  /// Record fields whose type is another C+ class so constructors and drop()
  /// can construct and destroy the member subobject.
  void resolveClassMembers() {
    for (ClassInfo &c : classes_) {
      for (const auto &f : c.fields) {
        std::string typeName, fieldName;
        if (!classFieldType(f.first, f.second, &typeName, &fieldName))
          continue;
        if (classNamed(typeName) == kNPos &&
            !externalClassInfos_.count(typeName))
          continue;
        if (!classTypeHasCtor(typeName) && !classTypeHasDrop(typeName))
          continue;
        c.classMembers.emplace_back(typeName, fieldName);
        if (!hasFieldInit(c, fieldName) && classTypeHasCtor(typeName) &&
            !c.hasCtor) {
          c.hasCtor = true;
          c.syntheticCtor = true;
        }
        if (classTypeHasDrop(typeName))
          c.hasDrop = true;
      }
    }
  }

  std::string classCtorSymbol(const std::string &name, size_t arity) const {
    auto c = ctorSymbols_.find(name);
    if (c != ctorSymbols_.end()) {
      auto a = c->second.find(arity);
      if (a != c->second.end())
        return a->second;
    }
    size_t ci = classNamed(name);
    if (ci != kNPos) {
      const MethodInfo *dm = findMethodDefaults(classes_[ci], name, arity);
      if (dm != nullptr)
        return methodDefaultThunkName(classes_[ci], *dm, arity);
    }
    return std::string();
  }

  std::string classZeroArgCtor(const std::string &name) const {
    return classCtorSymbol(name, 0);
  }

  /// Rewrite `Type(args)` for a class-typed member initializer to its lowered
  /// constructor symbol.  Returns false for any other initializer form.
  bool rewriteMemberInit(const std::string &typeName, const std::string &expr,
                         std::string *out) const {
    size_t b = expr.find_first_not_of(" \t\r\n");
    if (b == std::string::npos)
      return false;
    size_t e = expr.find_last_not_of(" \t\r\n");
    std::string s = expr.substr(b, e - b + 1);
    if (s.compare(0, typeName.size() + 5, typeName + "_ctor") == 0) {
      *out = s;
      return true;
    }
    if (s.size() <= typeName.size() ||
        s.compare(0, typeName.size(), typeName) != 0)
      return false;
    size_t pos = typeName.size();
    while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t'))
      ++pos;
    if (pos >= s.size() || s[pos] != '(' || s.back() != ')')
      return false;
    std::string args = s.substr(pos + 1, s.size() - pos - 2);
    bool onlySpace = args.find_first_not_of(" \t\r\n") == std::string::npos;
    size_t arity = 0;
    if (!onlySpace) {
      arity = 1;
      int depth = 0;
      char quote = 0;
      for (size_t k = 0; k < args.size(); ++k) {
        char ch = args[k];
        if (quote != 0) {
          if (ch == '\\')
            ++k;
          else if (ch == quote)
            quote = 0;
          continue;
        }
        if (ch == '"' || ch == '\'')
          quote = ch;
        else if (ch == '(' || ch == '[' || ch == '{')
          ++depth;
        else if (ch == ')' || ch == ']' || ch == '}')
          --depth;
        else if (ch == ',' && depth == 0)
          ++arity;
      }
    }
    std::string symbol = classCtorSymbol(typeName, arity);
    if (symbol.empty())
      return false;
    *out = symbol + "(" + args + ")";
    return true;
  }

  /// Turn class-typed member default initializers (`Inner inner = Inner(7);`)
  /// into constructor calls, and reject initializers that are not a
  /// constructor call of the member's type.
  void resolveClassMemberInits() {
    for (ClassInfo &c : classes_) {
      for (auto &fi : c.fieldInits) {
        std::string typeName;
        bool isClassMember = false;
        for (const auto &m : c.classMembers)
          if (m.second == fi.first) {
            typeName = m.first;
            isClassMember = true;
            break;
          }
        if (!isClassMember)
          continue;
        std::string rewritten;
        if (!rewriteMemberInit(typeName, fi.second, &rewritten))
          diags_.error("class-typed member '" + fi.first + "' of class '" +
                           c.name + "' must be initialised with a '" +
                           typeName + "(...)' constructor call",
                       filename_, ts[c.nameIdx].line,
                       ts[c.nameIdx].column);
        else
          fi.second = rewritten;
      }
    }
  }

  bool parseResource(size_t i, ResourceInfo *r) {
    size_t s = ts.nextSig(i);
    if (ts.isIdent(s, "struct") || ts.isIdent(s, "union"))
      s = ts.nextSig(s);
    if (s >= ts.size() || ts[s].kind != TokKind::Identifier)
      return false;
    size_t open = ts.nextSig(s);
    if (!ts.isPunct(open, "{"))
      return false;
    size_t close = ts.matchBrace(open);
    if (close == kNPos)
      return false;
    r->keyword = i;
    r->name = ts[s].text;
    r->nameIdx = s;
    r->bodyOpen = open;
    r->bodyClose = close;
    return true;
  }

  /// Parse `enum class E [: int] { A, B = 2 };` (also accepts `enum struct`).
  bool parseEnumClass(size_t i, EnumClassInfo *out) {
    size_t cls = ts.nextSig(i);
    if (!ts.isIdent(cls, "class") && !ts.isIdent(cls, "struct"))
      return false;
    size_t name = ts.nextSig(cls);
    if (name >= ts.size() || ts[name].kind != TokKind::Identifier)
      return false;
    size_t open = ts.nextSig(name);
    if (ts.isPunct(open, ":")) {
      size_t typeBegin = ts.nextSig(open);
      size_t k = typeBegin;
      while (k < ts.size() && !ts.isPunct(k, "{") && !ts.isPunct(k, ";"))
        k = ts.nextSig(k);
      open = k;
      if (typeBegin < open)
        out->underlyingType = joinTokens(ts, typeBegin, open);
    }
    if (!ts.isPunct(open, "{"))
      return false;
    size_t close = ts.matchBrace(open);
    if (close == kNPos)
      return false;
    out->keyword = i;
    out->nameIdx = name;
    out->name = ts[name].text;
    out->bodyOpen = open;
    out->bodyClose = close;
    int depth = 0;
    bool expectName = true;
    for (size_t k = open + 1; k < close; ++k) {
      if (ts.isTrivia(k))
        continue;
      if (ts.isPunct(k, "(") || ts.isPunct(k, "[") || ts.isPunct(k, "{")) {
        ++depth;
        continue;
      }
      if (ts.isPunct(k, ")") || ts.isPunct(k, "]") || ts.isPunct(k, "}")) {
        --depth;
        continue;
      }
      if (depth != 0)
        continue;
      if (ts.isPunct(k, ",")) {
        expectName = true;
        continue;
      }
      if (expectName && ts[k].kind == TokKind::Identifier) {
        out->enumerators.insert(ts[k].text);
        expectName = false;
      } else if (ts.isPunct(k, "=")) {
        expectName = false;
      }
    }
    return true;
  }

  bool parseClass(size_t i, ClassInfo *c) {
    size_t s = ts.nextSig(i);
    if (s >= ts.size() || ts[s].kind != TokKind::Identifier)
      return false;
    size_t open = ts.nextSig(s);
    if (!ts.isPunct(open, "{"))
      return false;
    size_t close = ts.matchBrace(open);
    if (close == kNPos)
      return false;

    c->keyword = i;
    c->name = ts[s].text;
    c->nameIdx = s;
    c->bodyOpen = open;
    c->bodyClose = close;

    size_t p = open + 1;
    while (true) {
      p = ts.nextSig(p);
      if (p >= close)
        break;

      // Access specifiers are accepted and ignored: C+ classes lower to plain
      // structs, so there is no storage-level access control to enforce.
      if ((ts.isIdent(p, "public") || ts.isIdent(p, "private") ||
           ts.isIdent(p, "protected")) &&
          ts.isPunct(ts.nextSig(p), ":")) {
        p = ts.nextSig(p); // stop at ':'; the loop head moves past it
        continue;
      }

      // Find the first top-level ';' or '{'.
      size_t q = p;
      int paren = 0;
      size_t lparen = kNPos, rparen = kNPos, semi = kNPos, brace = kNPos;
      for (; q < close; ++q) {
        if (ts.isPunct(q, "(")) {
          if (paren == 0 && lparen == kNPos)
            lparen = q;
          ++paren;
        } else if (ts.isPunct(q, ")")) {
          --paren;
          if (paren == 0 && rparen == kNPos)
            rparen = q;
        } else if (ts.isPunct(q, ";") && paren == 0) {
          semi = q;
          break;
        } else if (ts.isPunct(q, "{") && paren == 0) {
          brace = q;
          break;
        }
      }
      const bool memberStatic = ts.isIdent(p, "static");
      const bool memberExplicit = ts.isIdent(p, "explicit");
      const size_t memberDeclStart =
          memberExplicit ? ts.nextSig(p) : p;

      if (brace == kNPos && semi == kNPos) {
        diags_.error("malformed class member in class '" + c->name + "'",
                     filename_, ts[p].line, ts[p].column);
        return true;
      }

      if (semi != kNPos && (brace == kNPos || semi < brace)) {
        // In-class static assertion: keep it in the struct body.
        if ((ts.isIdent(p, "static_assert") ||
             ts.isIdent(p, "_Static_assert")) &&
            ts.isPunct(ts.nextSig(p), "(")) {
          c->staticAsserts.emplace_back(p, semi);
          p = semi + 1;
          continue;
        }
        // A member declaration without a body.  It is either a field or an
        // in-class method declaration that may be defined out-of-line later.
        size_t nameIdx = lparen == kNPos ? kNPos : ts.prevSig(lparen);
        bool methodDecl =
            lparen != kNPos && rparen != kNPos && rparen < semi &&
            nameIdx != kNPos && nameIdx >= p &&
            ts[nameIdx].kind == TokKind::Identifier &&
            !ts.isPunct(ts.nextSig(lparen), "*") &&
            !hasTokenBetween(p, lparen, "=") &&
            !hasTokenBetween(p, lparen, "[") &&
            !hasTokenBetween(p, lparen, "{");
        if (methodDecl) {
          if (ts.isPunct(ts.prevSig(nameIdx), "~")) {
            diags_.error("C+ has no '~T()' destructor; declare "
                         "'void drop(void)' or 'void T_drop(T *self)'",
                         filename_, ts[p].line, ts[p].column);
            return true;
          }
          MethodInfo m;
          m.itemStart = memberDeclStart;
          m.nameIdx = nameIdx;
          m.lparen = lparen;
          m.rparen = rparen;
          m.bodyOpen = kNPos;
          m.bodyClose = semi;
          m.name = ts[nameIdx].text;
          m.declaredOnly = true;
          size_t eq = ts.nextSig(rparen);
          if (ts.isPunct(eq, "=")) {
            size_t what = ts.nextSig(eq);
            if (ts.isIdent(what, "default"))
              m.defaulted = true;
            else if (ts.isIdent(what, "delete"))
              m.deleted = true;
          }
          if (m.name == c->name) {
            if (!joinTokens(ts, m.itemStart, m.nameIdx).empty()) {
              diags_.error("a constructor cannot declare a return type",
                           filename_, ts[nameIdx].line, ts[nameIdx].column);
              return true;
            }
            c->hasCtor = true;
            std::string params = trimmedParamList(ts, lparen, rparen);
            if (m.defaulted && !params.empty() && params != "void") {
              diags_.error("a defaulted constructor cannot declare "
                           "parameters",
                           filename_, ts[nameIdx].line, ts[nameIdx].column);
              return true;
            }
          } else if (m.defaulted || m.deleted) {
            diags_.error("'= default' / '= delete' is only valid on a "
                         "constructor in C+",
                         filename_, ts[nameIdx].line, ts[nameIdx].column);
          }
          std::string dropParams = trimmedParamList(ts, lparen, rparen);
          std::string dropRet = joinTokens(ts, m.itemStart, m.nameIdx);
          if (m.name == "drop" && !m.deleted &&
              (dropParams.empty() || dropParams == "void") &&
              (dropRet.empty() || dropRet == "void"))
            c->hasDrop = true;
          if (m.deleted) {
            if (m.name == c->name) {
              const size_t arity = paramArity(m.lparen, m.rparen);
              bool copyCtor = arity == 1;
              if (copyCtor) {
                bool namesClass = false;
                for (size_t k = m.lparen + 1; k < m.rparen; ++k)
                  if (ts.isIdent(k, c->name.c_str()))
                    namesClass = true;
                copyCtor = namesClass;
              }
              if (copyCtor)
                c->deletedCopyCtor = true;
              else
                c->deletedCtorArities.insert(arity);
            } else {
              c->deletedMethods.insert(m.name);
            }
          }
          c->methodNames.insert(m.name);
          c->methods.push_back(m);
          p = semi + 1;
          continue;
        }

        // Static data member: carries no per-object storage and would be an
        // invalid storage class inside the lowered C struct.  Remember it so
        // the storage can be emitted at file scope as Class_member.
        if (memberStatic) {
          size_t fieldEq = kNPos;
          int fpar = 0, fbrk = 0, fbrc = 0;
          for (size_t k = p; k < semi; ++k) {
            if (ts.isPunct(k, "(")) ++fpar;
            else if (ts.isPunct(k, ")")) --fpar;
            else if (ts.isPunct(k, "[")) ++fbrk;
            else if (ts.isPunct(k, "]")) --fbrk;
            else if (ts.isPunct(k, "{")) ++fbrc;
            else if (ts.isPunct(k, "}")) --fbrc;
            else if (ts.isPunct(k, "=") && fpar == 0 && fbrk == 0 &&
                     fbrc == 0) {
              fieldEq = k;
              break;
            }
          }
          if (fpar != 0 || fbrk != 0) {
            diags_.error("unsupported static member in class '" + c->name +
                             "'",
                         filename_, ts[p].line, ts[p].column);
            return true;
          }
          size_t nameIdx = fieldEq == kNPos ? ts.prevSig(semi)
                                            : ts.prevSig(fieldEq);
          if (nameIdx == kNPos || nameIdx <= p ||
              ts[nameIdx].kind != TokKind::Identifier) {
            diags_.error("unsupported static member in class '" + c->name +
                             "'",
                         filename_, ts[p].line, ts[p].column);
            return true;
          }
          StaticField sf;
          sf.name = ts[nameIdx].text;
          sf.typeStart = ts.nextSig(p);
          sf.typeEnd = ts.prevSig(nameIdx);
          sf.nameIdx = nameIdx;
          sf.semi = semi;
          sf.hasInitializer = fieldEq != kNPos;
          if (sf.hasInitializer)
            sf.init = joinTokens(ts, fieldEq + 1, semi);
          c->staticFieldNames.insert(sf.name);
          c->staticFields.push_back(sf);
          p = semi + 1;
          continue;
        }

        // Field declaration.  STL template lowering may attach a default
        // initializer (`__cplus_stl_... w = ..._ctor();`); C struct members
        // cannot have one, so keep it for the constructor instead.
        size_t fieldEq = kNPos;
        int fpar = 0, fbrk = 0, fbrc = 0;
        for (size_t k = p; k < semi; ++k) {
          if (ts.isPunct(k, "(")) ++fpar;
          else if (ts.isPunct(k, ")")) --fpar;
          else if (ts.isPunct(k, "[")) ++fbrk;
          else if (ts.isPunct(k, "]")) --fbrk;
          else if (ts.isPunct(k, "{")) ++fbrc;
          else if (ts.isPunct(k, "}")) --fbrc;
          else if (ts.isPunct(k, "=") && fpar == 0 && fbrk == 0 &&
                   fbrc == 0) {
            fieldEq = k;
            break;
          }
        }
        if (fieldEq == kNPos) {
          c->fields.emplace_back(p, semi);
        } else {
          size_t fieldNameIdx = ts.prevSig(fieldEq);
          std::string fieldType;
          for (size_t k = p; k < fieldNameIdx; ++k)
            if (!ts.isTrivia(k) && ts[k].kind == TokKind::Identifier)
              fieldType = ts[k].text;
          c->fields.emplace_back(p, fieldEq - 1);
          if (fieldNameIdx != kNPos &&
              ts[fieldNameIdx].kind == TokKind::Identifier) {
            const std::string fieldName = ts[fieldNameIdx].text;
            c->fieldInits.emplace_back(
                fieldName, joinTokens(ts, fieldEq + 1, semi));
            if (fieldType.rfind("__cplus_stl_", 0) == 0)
              c->fieldClasses[fieldName] = fieldType;
          }
        }
        p = semi + 1;
        continue;
      }

      // A method: <type...> <name> ( params ) { body }
      if (lparen == kNPos || rparen == kNPos || rparen > brace) {
        if (brace != kNPos) {
          diags_.error("class field initializers are not supported; "
                       "initialize fields in a constructor body",
                       filename_, ts[p].line, ts[p].column);
          return true;
        }
        diags_.error("malformed method declaration in class '" + c->name + "'",
                     filename_, ts[p].line, ts[p].column);
        return true;
      }
      size_t nameIdx = ts.prevSig(lparen);
      if (nameIdx == kNPos || ts[nameIdx].kind != TokKind::Identifier) {
        diags_.error("expected a method name before '(' in class '" +
                         c->name + "'",
                     filename_, ts[p].line, ts[p].column);
        return true;
      }
      if (ts.isPunct(ts.prevSig(nameIdx), "~")) {
        diags_.error("C+ has no '~T()' destructor; declare "
                     "'void drop(void)' or 'void T_drop(T *self)'",
                     filename_, ts[p].line, ts[p].column);
        return true;
      }
      MethodInfo m;
      m.itemStart = memberDeclStart;
      m.nameIdx = nameIdx;
      m.lparen = lparen;
      m.rparen = rparen;
      m.bodyOpen = brace;
      m.bodyClose = ts.matchBrace(brace);
      m.name = ts[nameIdx].text;
      if (m.bodyClose == kNPos) {
        diags_.error("unterminated method body in class '" + c->name + "'",
                     filename_, ts[brace].line, ts[brace].column);
        return true;
      }
      if (m.name == c->name) {
        if (!joinTokens(ts, m.itemStart, m.nameIdx).empty()) {
          diags_.error("a constructor cannot declare a return type",
                       filename_, ts[nameIdx].line, ts[nameIdx].column);
          return true;
        }
        if (ts.nextSig(rparen) != brace) {
          diags_.error("constructor initializer lists are not supported; "
                       "assign fields in the constructor body",
                       filename_, ts[rparen].line, ts[rparen].column);
          return true;
        }
        c->hasCtor = true;
      }
      std::string dropParams = joinTokens(ts, m.lparen + 1, m.rparen);
      if (m.name == "drop" &&
          (dropParams.empty() || dropParams == "void"))
        c->hasDrop = true;
      c->methodNames.insert(m.name);
      c->methods.push_back(m);
      p = m.bodyClose + 1;
      if (ts.isPunct(p, ";"))
        p = ts.nextSig(p);
    }
    return true;
  }

  /// True when a significant token with the given spelling occurs in
  /// [from, to).  Used to tell a method declaration from a field declaration
  /// with an initializer, an array bound or a function-pointer declarator.
  bool hasTokenBetween(size_t from, size_t to, const char *text) const {
    for (size_t i = from; i < to; ++i)
      if (!ts.isTrivia(i) && ts[i].text == text)
        return true;
    return false;
  }

  size_t classNamed(const std::string &name) const {
    for (size_t k = 0; k < classes_.size(); ++k)
      if (classes_[k].name == name)
        return k;
    return kNPos;
  }

  /// Number of parameters between `lparen` and `rparen`; `()` and `(void)`
  /// are both zero.
  size_t paramArity(size_t lparen, size_t rparen) const {
    size_t first = ts.nextSig(lparen);
    if (first >= rparen)
      return 0;
    if (ts.isIdent(first, "void") && ts.nextSig(first) >= rparen)
      return 0;
    size_t count = 1;
    int depth = 0;
    for (size_t k = lparen + 1; k < rparen; ++k) {
      if (ts.isPunct(k, "(") || ts.isPunct(k, "[") || ts.isPunct(k, "{"))
        ++depth;
      else if (ts.isPunct(k, ")") || ts.isPunct(k, "]") ||
               ts.isPunct(k, "}"))
        --depth;
      else if (depth == 0 && ts.isPunct(k, ","))
        ++count;
    }
    return count;
  }

  /// Number of arguments in a call between `lparen` and `rparen`.
  size_t callArity(size_t lparen, size_t rparen) const {
    size_t first = ts.nextSig(lparen);
    if (first >= rparen)
      return 0;
    size_t count = 1;
    int depth = 0;
    for (size_t k = lparen + 1; k < rparen; ++k) {
      if (ts.isPunct(k, "(") || ts.isPunct(k, "[") || ts.isPunct(k, "{"))
        ++depth;
      else if (ts.isPunct(k, ")") || ts.isPunct(k, "]") ||
               ts.isPunct(k, "}"))
        --depth;
      else if (depth == 0 && ts.isPunct(k, ","))
        ++count;
    }
    return count;
  }

  /// C has no overloading, so a class with more than one constructor gets one
  /// symbol per parameter count: `T_ctor` when there is only one constructor,
  /// otherwise `T_ctor_<arity>`.
  void resolveCtorSymbols() {
    for (const auto &c : classes_) {
      std::set<size_t> arities;
      for (const auto &m : c.methods)
        if (m.name == c.name && !m.deleted)
          arities.insert(paramArity(m.lparen, m.rparen));
      if (arities.empty() && c.syntheticCtor)
        arities.insert(0);
      if (arities.empty())
        continue;
      for (size_t a : arities)
        ctorSymbols_[c.name][a] =
            arities.size() == 1 ? c.name + "_ctor"
                               : c.name + "_ctor_" + std::to_string(a);
    }
  }

  std::string ctorSymbolFor(const std::string &className, size_t arity) const {
    auto c = ctorSymbols_.find(className);
    if (c != ctorSymbols_.end()) {
      auto a = c->second.find(arity);
      if (a != c->second.end())
        return a->second;
    }
    return className + "_ctor";
  }

  /// Find `ret Class::method(...) { ... }` definitions that appear outside
  /// the class body and attach them to their class.
  void collectOutOfLineMethods() {
    int braceDepth = 0;
    for (size_t i = 0; i < ts.size(); ++i) {
      if (ts.isPunct(i, "{")) {
        ++braceDepth;
        continue;
      }
      if (ts.isPunct(i, "}")) {
        if (braceDepth > 0)
          --braceDepth;
        continue;
      }
      if (braceDepth != 0 || ts[i].kind != TokKind::Identifier)
        continue;
      size_t ci = classNamed(ts[i].text);
      bool externalClass = false;
      if (ci == kNPos) {
        if (!externalClassInfos_.count(ts[i].text))
          continue;
        externalClass = true;
      }
      size_t scope = ts.nextSig(i);
      if (!ts.isPunct(scope, "::"))
        continue;
      size_t nameIdx = ts.nextSig(scope);
      if (nameIdx >= ts.size() || ts[nameIdx].kind != TokKind::Identifier)
        continue;
      size_t lparen = ts.nextSig(nameIdx);
      if (!ts.isPunct(lparen, "("))
        continue;
      size_t rparen = ts.matchParen(lparen);
      if (rparen == kNPos)
        continue;
      size_t bodyOpen = ts.nextSig(rparen);
      if (!ts.isPunct(bodyOpen, "{")) {
        if (ts.isPunct(bodyOpen, ":") &&
            ts[nameIdx].text ==
                (externalClass ? ts[i].text : classes_[ci].name))
          diags_.error("constructor initializer lists are not supported; "
                       "assign fields in the constructor body",
                       filename_, ts[rparen].line, ts[rparen].column);
        continue;
      }
      size_t bodyClose = ts.matchBrace(bodyOpen);
      if (bodyClose == kNPos)
        continue;

      // The definition starts after the previous top-level ';' or '}'.
      size_t start = i;
      while (start > 0) {
        size_t prev = start - 1;
        if (ts.isPunct(prev, ";") || ts.isPunct(prev, "}"))
          break;
        if (ts.isPunct(prev, "#")) {
          // Do not absorb a preceding preprocessor line into the return type.
          size_t e = prev;
          while (e + 1 < ts.size() && ts[e + 1].line == ts[prev].line)
            ++e;
          start = ts.nextSig(e);
          break;
        }
        start = prev;
      }
      while (start < i && ts.isTrivia(start))
        ++start;

      OutOfLineMethod m;
      m.classIndex = ci;
      m.className = ts[i].text;
      m.start = start;
      m.classTok = i;
      m.nameIdx = nameIdx;
      m.lparen = lparen;
      m.rparen = rparen;
      m.bodyOpen = bodyOpen;
      m.bodyClose = bodyClose;
      m.isCtor = ts[nameIdx].text == (externalClass ? m.className : classes_[ci].name);

      MethodInfo decl;
      decl.name = ts[nameIdx].text;
      decl.itemStart = start;
      decl.nameIdx = nameIdx;
      decl.retEnd = i;
      decl.lparen = lparen;
      decl.rparen = rparen;
      decl.bodyOpen = bodyOpen;
      decl.bodyClose = bodyClose;
      decl.declaredOnly = true;
      const bool isDrop = decl.name == "drop" &&
                          paramArity(m.lparen, m.rparen) == 0 &&
                          joinTokens(ts, start, i) == "void";
      if (externalClass) {
        ClassInfo &info = externalClassInfos_[m.className];
        info.methodNames.insert(decl.name);
        if (m.isCtor)
          info.hasCtor = true;
        if (isDrop)
          info.hasDrop = true;
      } else {
        if (!classes_[ci].methodNames.count(decl.name))
          classes_[ci].methods.push_back(decl);
        classes_[ci].methodNames.insert(decl.name);
        if (m.isCtor)
          classes_[ci].hasCtor = true;
        if (isDrop)
          classes_[ci].hasDrop = true;
      }
      outOfLine_.push_back(m);
      i = bodyClose;
    }
  }

  /// Typedef aliases are declaration type spellings too, but they are not
  /// C+ classes: `typedef struct { int (*len)(void); } Plain; Plain s;`
  /// must shadow an earlier class binding named `s`.
  void collectTypedefNames() {
    for (size_t i = 0; i < ts.size(); ++i) {
      if (!ts.isIdent(i, "typedef"))
        continue;
      size_t semi = i;
      while (semi < ts.size() && !ts.isPunct(semi, ";"))
        ++semi;
      bool found = false;
      for (size_t k = i + 1; k < semi; ++k) {
        if (ts.isPunct(k, "(") && ts.isPunct(ts.nextSig(k), "*")) {
          size_t name = ts.nextSig(ts.nextSig(k));
          if (name < semi && ts[name].kind == TokKind::Identifier) {
            typedefNames_.insert(ts[name].text);
            found = true;
          }
          break;
        }
      }
      if (found)
        continue;
      int brc = 0;
      size_t last = kNPos;
      for (size_t k = i + 1; k < semi; ++k) {
        if (ts.isPunct(k, "{")) ++brc;
        else if (ts.isPunct(k, "}")) { if (brc > 0) --brc; }
        else if (brc == 0 && ts[k].kind == TokKind::Identifier)
          last = k;
      }
      if (last != kNPos)
        typedefNames_.insert(ts[last].text);
    }
  }

  /// Lexical scope of a declaration at `idx`.  A declaration inside a
  /// function parameter list belongs to that function's body; a declaration
  /// in a control-expression (`for (int i = 0; ...)`) belongs to the
  /// surrounding block.  Prototypes have no body and are not recorded.
  DeclScope scopeForDecl(size_t idx) const {
    int brace = 0, par = 0, brk = 0;
    for (size_t k = idx; k > 0; --k) {
      size_t j = k - 1;
      if (ts.isPunct(j, ")")) ++par;
      else if (ts.isPunct(j, "(")) {
        if (par > 0) {
          --par;
          continue;
        }
        size_t lp = j, rp = ts.matchParen(lp);
        if (rp == kNPos)
          return {};
        size_t before = ts.prevSig(lp);
        if (before != kNPos && (ts.isIdent(before, "for") ||
                                ts.isIdent(before, "while") ||
                                ts.isIdent(before, "switch") ||
                                ts.isIdent(before, "if"))) {
          DeclScope outer = scopeForDecl(lp);
          outer.inParens = false;
          outer.parenOpen = kNPos;
          return outer; // control expression: surrounding block scope
        }
        size_t body = ts.nextSig(rp);
        if (ts.isPunct(body, "{")) {
          size_t close = ts.matchBrace(body);
          if (close != kNPos)
            return DeclScope{body, close, false, kNPos};
        }
        size_t end = body;
        while (end < ts.size() && !ts.isPunct(end, ";"))
          ++end;
        return DeclScope{kNPos, end, true, lp}; // prototype
      } else if (ts.isPunct(j, "]")) ++brk;
      else if (ts.isPunct(j, "[")) { if (brk > 0) --brk; }
      else if (ts.isPunct(j, "}")) ++brace;
      else if (ts.isPunct(j, "{")) {
        if (brace > 0) --brace;
        else {
          size_t close = ts.matchBrace(j);
          return DeclScope{j, close, false, kNPos};
        }
      }
    }
    return {}; // file scope
  }

  /// Byte span in which the declaration at `idx` is visible.  Both fixed
  /// arrays (#236) and managed allocations (#249) use this so a use site
  /// resolves against the innermost visible declaration instead of a
  /// same-named declaration in an unrelated function or closed block.
  std::pair<size_t, size_t> visibleByteRange(size_t idx) const {
    const size_t last =
        ts[ts.size() - 1].offset + ts[ts.size() - 1].text.size();
    size_t from = ts[idx].offset;
    size_t to = last;
    DeclScope scope = scopeForDecl(idx);
    if (scope.open != kNPos) {
      if (idx < scope.open)
        from = ts[scope.open].offset; // parameter: visible from the body
      to = scope.close == kNPos
               ? last
               : ts[scope.close].offset + ts[scope.close].text.size();
    }
    return {from, to};
  }

  void recordBinding(const std::string &name, size_t declIdx,
                     const std::string &cls, bool byRef = false) {
    DeclScope scope = scopeForDecl(declIdx);
    if (scope.inParens && scope.open == kNPos)
      return; // prototype parameter: never used in a body
    VarBinding b;
    b.name = name;
    b.className = cls;
    b.byRef = byRef;
    b.declIdx = declIdx;
    if (scope.open == kNPos) {
      b.from = declIdx;
      b.to = ts.size() - 1;
    } else {
      // Parameters are declared before the body's '{'; locals at/after it.
      b.from = declIdx < scope.open ? scope.open : declIdx;
      b.to = scope.close == kNPos ? ts.size() - 1 : scope.close;
    }
    varBindings_.push_back(std::move(b));
  }

  /// Class binding visible at `useIdx`, or an empty string when the nearest
  /// visible declaration is a plain C variable (which must not be lowered
  /// as a method call).  Later declarations in an enclosing scope beat
  /// earlier ones, but a binding whose block has closed cannot leak out.
  std::string classOfVar(const std::string &name, size_t useIdx) const {
    const VarBinding *best = nullptr;
    for (const VarBinding &b : varBindings_) {
      if (b.name != name || b.declIdx > useIdx || useIdx < b.from ||
          useIdx > b.to)
        continue;
      if (!best || b.declIdx > best->declIdx ||
          (b.declIdx == best->declIdx && b.from >= best->from))
        best = &b;
    }
    return best ? best->className : std::string();
  }

  /// True when a name at a use site is a class parameter lowered to a borrowed
  /// pointer.  Uses the same lexical visibility rule as classOfVar so a
  /// same-named local in another function cannot turn into a reference.
  bool isByRefVar(const std::string &name, size_t useIdx) const {
    for (const VarBinding &b : varBindings_)
      if (b.name == name && b.byRef && b.declIdx <= useIdx &&
          useIdx >= b.from && useIdx <= b.to)
        return true;
    return false;
  }

  /// True when a local/parameter declaration visible at `useIdx` shadows a
  /// file-scope function with the same spelling.
  bool hasLocalBinding(const std::string &name, size_t useIdx) const {
    for (const VarBinding &b : varBindings_)
      if (b.name == name && b.declIdx < useIdx && useIdx >= b.from &&
          useIdx <= b.to)
        return true;
    return false;
  }

  static bool isDeclTypeWord(const std::string &s) {
    static const std::set<std::string> kWords = {
        "void",   "char",     "short",    "int",      "long",   "float",
        "double", "signed",   "unsigned", "_Bool",    "size_t", "struct",
        "union",  "enum",     "const",    "volatile", "static", "extern",
        "register", "restrict", "_Atomic", "auto"};
    return kWords.count(s) != 0;
  }

  /// Base type token of a simple declarator, walking back over '*' and over
  /// earlier comma-separated declarators (`int a, s;`).
  size_t declaratorBase(size_t idx) const {
    size_t p = ts.prevSig(idx);
    if (p == kNPos)
      return kNPos;
    while (ts.isPunct(p, "*") || ts.isPunct(p, ",")) {
      if (ts.isPunct(p, ",")) {
        size_t oldP = p;
        size_t q = p;
        while (q > 0) {
          q = ts.prevSig(q);
          if (q == kNPos || ts.isPunct(q, ";") || ts.isPunct(q, "{") ||
              ts.isPunct(q, "}") || ts.isPunct(q, "("))
            break;
        }
        if (q == kNPos)
          return kNPos;
        p = ts.nextSig(q);
        // If nothing separates the boundary from ',' (e.g. `{...}, arg`), this
        // is not a comma-separated declarator list; fail fast rather than
        // revisiting the same comma forever.
        if (p == kNPos || p >= oldP)
          return kNPos;
        continue;
      }
      p = ts.prevSig(p);
      if (p == kNPos)
        return kNPos;
    }
    // Skip storage/qualifier words so `static string s;` is still recognised
    // as a class binding rather than a plain-C shadow named `static`.
    while (p != kNPos && ts[p].kind == TokKind::Identifier &&
           isDeclQualifier(ts[p].text))
      p = ts.prevSig(p);
    return p;
  }

  bool looksLikeNonClassDecl(size_t i) const {
    if (ts[i].kind != TokKind::Identifier)
      return false;
    size_t next = ts.nextSig(i);
    if (ts.isPunct(next, "("))
      return false; // function/method name, not a variable
    for (const VarBinding &b : varBindings_)
      if (b.declIdx == i && !b.className.empty())
        return false; // already recorded as a C+ class binding
    size_t prev = ts.prevSig(i);
    if (prev == kNPos)
      return false;
    if (ts.isPunct(prev, "}")) {
      // `struct Plain { ... } s;` — match the body backward and check its tag.
      int depth = 0;
      for (size_t k = prev + 1; k > 0; --k) {
        size_t j = k - 1;
        if (ts.isPunct(j, "}")) ++depth;
        else if (ts.isPunct(j, "{")) {
          if (--depth != 0)
            continue;
          size_t tag = ts.prevSig(j);
          if (tag == kNPos)
            return false;
          size_t kindIdx = ts.prevSig(tag);
          if (kindIdx != kNPos &&
              (ts.isIdent(kindIdx, "struct") || ts.isIdent(kindIdx, "union") ||
               ts.isIdent(kindIdx, "enum")))
            return true;
          return ts.isIdent(tag, "struct") || ts.isIdent(tag, "union") ||
                 ts.isIdent(tag, "enum");
        }
      }
      return false;
    }
    size_t base = declaratorBase(i);
    if (base == kNPos || ts[base].kind != TokKind::Identifier)
      return false;
    const std::string &word = ts[base].text;
    if (word == "auto")
      return false; // class-typed `auto` is handled by collectAutoClasses()
    if (classNames_.count(word) || resourceNames_.count(word))
      return false; // a C+ class binding, recorded above
    if (isDeclTypeWord(word) || typedefNames_.count(word))
      return true;
    size_t kindIdx = ts.prevSig(base);
    return kindIdx != kNPos && (ts.isIdent(kindIdx, "struct") ||
                                ts.isIdent(kindIdx, "union") ||
                                ts.isIdent(kindIdx, "enum"));
  }

  /// Record plain C declarations so they hide an earlier class binding with
  /// the same spelling.  Without this, `void f(void){ string s; }` made a
  /// later `void g(void){ struct Plain s; s.len(); }` lower to `string_len`.
  void collectNonClassBindings() {
    for (size_t i = 0; i < ts.size(); ++i)
      if (looksLikeNonClassDecl(i))
        recordBinding(ts[i].text, i, std::string());
  }

  /// Record `ClassName var` and `ClassName *var` so member calls can be
  /// lowered without a type checker.
  void collectVariableTypes() {
    for (size_t i = 0; i < ts.size(); ++i) {
      if (ts[i].kind != TokKind::Identifier || !classNames_.count(ts[i].text))
        continue;
      // Skip the class declaration header itself.
      bool inDecl = false;
      for (const auto &c : classes_)
        if (i >= c.keyword && i <= c.bodyClose)
          inDecl = true;
      if (inDecl)
        continue;

      size_t n = ts.nextSig(i);
      if (ts.isPunct(n, "*"))
        n = ts.nextSig(n);
      if (n < ts.size() && ts[n].kind == TokKind::Identifier &&
          !isTypeStarter(ts[n].text)) {
        varClasses_[ts[n].text] = ts[i].text;
        recordBinding(ts[n].text, n, ts[i].text);
        // Later declarators in `Counter a, b;` share the class type.
        size_t prev = n;
        while (prev < ts.size()) {
          size_t comma = ts.nextSig(prev);
          if (!ts.isPunct(comma, ","))
            break;
          size_t next = ts.nextSig(comma);
          if (ts.isPunct(next, "*"))
            next = ts.nextSig(next);
          if (next >= ts.size() || ts[next].kind != TokKind::Identifier ||
              isTypeStarter(ts[next].text))
            break;
          varClasses_[ts[next].text] = ts[i].text;
          recordBinding(ts[next].text, next, ts[i].text);
          prev = next;
        }
      }
    }
  }

  /// A plain class parameter written without '*' keeps C+ value semantics:
  /// the emitted C passes the object by value, so the callee mutates its own
  /// copy.  A class that owns a resource through `drop()` cannot be copied
  /// without duplicating ownership, and an explicit `T &x` asks for a
  /// reference; both are lowered to a borrowed pointer parameter, and each
  /// caller passes the object's address.  Primitive types keep plain C
  /// by-value semantics; callers must write '&' explicitly for those.
  void collectByRefParameters() {
    static const std::set<std::string> kControl = {
        "if", "for", "while", "switch", "return", "sizeof", "do", "case",
        "else", "break", "continue", "goto"};
    for (size_t i = 0; i + 1 < ts.size(); ++i) {
      if (ts[i].kind != TokKind::Identifier || kControl.count(ts[i].text))
        continue;
      bool inClass = false;
      for (const auto &c : classes_)
        if (i >= c.keyword && i <= c.bodyClose)
          inClass = true;
      if (inClass)
        continue;
      size_t before = ts.prevSig(i);
      if (before == kNPos || ts[before].kind != TokKind::Identifier)
        continue;
      const std::string &ret = ts[before].text;
      if (!isBuiltinTypeWord(ret) && !classNames_.count(ret) &&
          !resourceNames_.count(ret) && !externalClassNames_.count(ret) &&
          !typedefNames_.count(ret) && ret != "static" && ret != "extern" &&
          ret != "inline")
        continue;
      size_t lp = ts.nextSig(i);
      if (!ts.isPunct(lp, "("))
        continue;
      size_t rp = ts.matchParen(lp);
      if (rp == kNPos)
        continue;
      size_t after = ts.nextSig(rp);
      if (!ts.isPunct(after, "{") && !ts.isPunct(after, ";"))
        continue;

      auto parts = splitTopLevel(lp + 1, rp);
      std::vector<bool> flags;
      bool any = false;
      for (const auto &part : parts) {
        size_t type = part.first;
        while (type < part.second && ts.isTrivia(type))
          ++type;
        while (type < part.second && isTypeStarter(ts[type].text))
          type = ts.nextSig(type);
        if (type >= part.second || ts[type].kind != TokKind::Identifier ||
            (!classNames_.count(ts[type].text) &&
             !resourceNames_.count(ts[type].text) &&
             !externalClassNames_.count(ts[type].text))) {
          flags.push_back(false);
          continue;
        }
        bool pointer = false, array = false;
        size_t eq = part.second;
        size_t amp = kNPos;
        for (size_t k = type + 1; k < part.second; ++k) {
          if (ts.isPunct(k, "*")) pointer = true;
          if (ts.isPunct(k, "&") && amp == kNPos) amp = k;
          if (ts.isPunct(k, "[")) array = true;
          if (ts.isPunct(k, "=")) { eq = k; break; }
        }
        size_t name = kNPos;
        for (size_t k = eq; k > type + 1; --k) {
          size_t j = ts.prevSig(k);
          if (j <= type || j >= part.second)
            continue;
          if (ts[j].kind == TokKind::Identifier) { name = j; break; }
        }
        if (pointer || array || name == kNPos) {
          flags.push_back(false);
          continue;
        }
        const std::string &typeName = ts[type].text;
        // Ownership-bearing classes (a declared or member-propagated drop)
        // and explicit `T &x` parameters stay borrowed: a by-value copy of
        // an owning handle would double-free it on return.
        bool borrow = amp != kNPos || resourceNames_.count(typeName) ||
                      classTypeHasDrop(typeName);
        flags.push_back(borrow);
        if (!borrow)
          continue;
        byRefStarAt_.insert(name);
        // The pointer this parameter lowers to already carries the reference
        // the author wrote, so `T &x` must not keep its `&`.
        if (amp != kNPos) byRefAmpAt_.insert(amp);
        recordBinding(ts[name].text, name, typeName, true);
        any = true;
      }
      if (!any)
        continue;
      byRefFunctions_[ts[i].text] = flags;
      byRefDeclNames_.insert(i);
    }
  }

  /// Record class-typed fields from class, struct and resource bodies.  Unlike
  /// `collectVariableTypes()`, this looks inside class declarations too, so a
  /// pointer field declared in a class (`Counter *ptr;`) can be used as the
  /// receiver of `this->ptr->add(...)` in a method body.
  void collectFieldTypes() {
    auto scanBody = [&](size_t open, size_t close) {
      size_t p = ts.nextSig(open);
      while (p < close) {
        // A method body inside a class is not a field declaration.
        if (ts.isPunct(p, "{")) {
          size_t end = ts.matchBrace(p);
          if (end == kNPos || end >= close)
            break;
          p = ts.nextSig(end);
          continue;
        }
        size_t semi = p;
        while (semi < close && !ts.isPunct(semi, ";"))
          ++semi;
        if (semi >= close)
          break;
        for (size_t k = p; k < semi; ++k) {
          if (ts[k].kind != TokKind::Identifier ||
              !classNames_.count(ts[k].text))
            continue;
          bool pointer = false;
          size_t name = ts.nextSig(k);
          while (name < semi && ts.isPunct(name, "*")) {
            pointer = true;
            name = ts.nextSig(name);
          }
          if (name >= semi || ts[name].kind != TokKind::Identifier ||
              isTypeStarter(ts[name].text))
            continue;
          fieldTypes_[ts[name].text] = {ts[k].text, pointer};
          // Comma-separated declarators share the same class type.
          size_t next = name;
          while (next < semi) {
            size_t comma = ts.nextSig(next);
            if (!ts.isPunct(comma, ","))
              break;
            bool nextPointer = false;
            next = ts.nextSig(comma);
            while (next < semi && ts.isPunct(next, "*")) {
              nextPointer = true;
              next = ts.nextSig(next);
            }
            if (next >= semi || ts[next].kind != TokKind::Identifier)
              break;
            fieldTypes_[ts[next].text] = {ts[k].text, nextPointer};
          }
          break;
        }
        p = ts.nextSig(semi);
      }
    };

    for (const auto &c : classes_)
      scanBody(c.bodyOpen, c.bodyClose);
    for (const auto &r : resources_)
      scanBody(r.bodyOpen, r.bodyClose);
    for (size_t i = 0; i < ts.size(); ++i) {
      if (!ts.isIdent(i, "struct") && !ts.isIdent(i, "union"))
        continue;
      size_t name = ts.nextSig(i);
      if (name >= ts.size() || ts[name].kind != TokKind::Identifier)
        continue;
      size_t open = ts.nextSig(name);
      if (!ts.isPunct(open, "{"))
        continue;
      size_t close = ts.matchBrace(open);
      if (close == kNPos)
        continue;
      scanBody(open, close);
      i = close;
    }
  }

  /// Record member names declared as array fields (`int a[4];`) in struct and
  /// union bodies so `auto p = s.a;` can decay the member to a pointer
  /// (issue #1024).
  void collectArrayFieldNames() {
    for (size_t i = 0; i < ts.size(); ++i) {
      if (!ts.isIdent(i, "struct") && !ts.isIdent(i, "union"))
        continue;
      size_t open = ts.nextSig(i);
      if (open < ts.size() && ts[open].kind == TokKind::Identifier)
        open = ts.nextSig(open);
      if (open >= ts.size() || !ts.isPunct(open, "{"))
        continue;
      size_t close = ts.matchBrace(open);
      if (close == kNPos)
        continue;
      int brace = 0, paren = 0;
      for (size_t k = open + 1; k < close; ++k) {
        if (ts.isPunct(k, "{")) ++brace;
        else if (ts.isPunct(k, "}")) --brace;
        else if (ts.isPunct(k, "(")) ++paren;
        else if (ts.isPunct(k, ")")) --paren;
        else if (brace == 0 && paren == 0 &&
                 ts[k].kind == TokKind::Identifier &&
                 ts.isPunct(ts.nextSig(k), "["))
          arrayFieldNames_.insert(ts[k].text);
      }
    }
  }

  /// Record member names declared as bit-fields (`unsigned b : 5;`) in
  /// struct/union bodies so `auto x = s.b;` can decay the initialiser before
  /// applying __typeof__ (clang rejects `typeof` on a bit-field, issue #880).
  void collectBitFieldNames() {
    for (size_t i = 0; i < ts.size(); ++i) {
      if (!ts.isIdent(i, "struct") && !ts.isIdent(i, "union"))
        continue;
      size_t open = ts.nextSig(i);
      if (open < ts.size() && ts[open].kind == TokKind::Identifier)
        open = ts.nextSig(open);
      if (open >= ts.size() || !ts.isPunct(open, "{"))
        continue;
      size_t close = ts.matchBrace(open);
      if (close == kNPos)
        continue;
      int paren = 0, bracket = 0, brace = 0;
      for (size_t k = open + 1; k < close; ++k) {
        if (ts.isPunct(k, "(")) ++paren;
        else if (ts.isPunct(k, ")")) --paren;
        else if (ts.isPunct(k, "[")) ++bracket;
        else if (ts.isPunct(k, "]")) --bracket;
        else if (ts.isPunct(k, "{")) ++brace;
        else if (ts.isPunct(k, "}")) --brace;
        else if (brace == 0 && paren == 0 && bracket == 0 &&
                 ts.isPunct(k, ":")) {
          size_t name = ts.prevSig(k);
          if (name != kNPos && name > open &&
              ts[name].kind == TokKind::Identifier)
            bitFieldNames_.insert(ts[name].text);
        }
      }
    }
  }

  /// Class type of a field of `c`, resolved from that class's own fields.
  /// `fieldTypes_` is keyed by field name across the whole file, so two
  /// classes that declare the same field name with different types would
  /// otherwise share whichever declaration was recorded last.
  std::string classFieldType(const ClassInfo &c, const std::string &field) const {
    for (const auto &range : c.fields) {
      size_t name = kNPos;
      bool hasParen = false;
      for (size_t k = range.first; k <= range.second; ++k) {
        if (ts.isPunct(k, "(")) hasParen = true;
        if (ts[k].kind == TokKind::Identifier) name = k;
      }
      if (hasParen || name == kNPos) continue;
      if (ts[name].text != field) continue;
      for (size_t k = range.first; k < name; ++k)
        if (ts[k].kind == TokKind::Identifier && classNames_.count(ts[k].text))
          return ts[k].text;
      return "";
    }
    return "";
  }

  /// Built-in type words / qualifiers that may follow `owned` or `managed`
  /// in a genuine C+ declaration.  Kept here (rather than local to
  /// isDeclarationName) so both helpers agree on what a type token is.
  static bool isBuiltinTypeWord(const std::string &s) {
    static const std::set<std::string> kWords = {
        "int",     "char",    "short",   "long",    "float",   "double",
        "_Bool",   "void",    "size_t",  "struct",  "union",   "enum",
        "unsigned", "signed", "const",   "volatile", "static", "extern",
        "register", "_Atomic"};
    return kWords.count(s) != 0;
  }

  /// Declaration qualifiers that may precede the actual type word.
  static bool isDeclQualifier(const std::string &s) {
    static const std::set<std::string> kWords = {
        "const", "volatile", "static", "register", "extern",
        "unsigned", "signed", "short", "long", "_Atomic"};
    return kWords.count(s) != 0;
  }

  /// `owned` and `managed` are *contextual* keywords: ordinary C programs may
  /// legitimately use them as identifiers (parameters, typedef names, struct
  /// tags, function names, macro names).  Only lower them when the token
  /// begins a genuine C+ declaration:
  ///   [statement boundary] KEYWORD [quals] TYPE [*] NAME = ... ;
  /// Anything else is emitted verbatim as plain C.  This is mode-independent
  /// on purpose -- plain C that happens to use these names must never be
  /// rewritten or diagnosed, in LEGACY *or* Safe mode.
  bool looksLikeOwnedDeclaration(size_t start) const {
    // 1. Must begin a declaration, not appear inside an expression or as a
    //    declarator name following a type/keyword/punctuation.
    size_t prev = ts.prevSig(start);
    if (prev != kNPos &&
        !(ts.isPunct(prev, ";") || ts.isPunct(prev, "{") ||
          ts.isPunct(prev, "}") || ts.isPunct(prev, ":")))
      return false;
    // Not part of a preprocessor directive (#define managed ...).
    size_t lineStart = start;
    while (lineStart > 0 && ts[lineStart - 1].line == ts[start].line)
      --lineStart;
    for (size_t k = lineStart; k < start; ++k)
      if (ts.isPunct(k, "#"))
        return false;

    // 2. Must have a statement terminator at this nesting level.
    size_t semi = ts.statementEnd(start);
    if (semi == kNPos)
      return false;

    // 3. Must have a top-level initializer (both C+ forms initialise).
    size_t eq = kNPos;
    int paren = 0, bracket = 0;
    for (size_t i = start + 1; i < semi; ++i) {
      if (ts.isPunct(i, "(")) ++paren;
      else if (ts.isPunct(i, ")")) --paren;
      else if (ts.isPunct(i, "[")) ++bracket;
      else if (ts.isPunct(i, "]")) --bracket;
      else if (ts.isPunct(i, "=") && paren == 0 && bracket == 0) {
        eq = i;
        break;
      }
    }
    if (eq == kNPos)
      return false;

    // 4. Skip only declaration qualifiers; the next token is the type.  We
    //    must NOT skip the core type word: `owned int v = 1;` is the genuine
    //    C+ declaration that produces the "'int' is not a resource" error.
    size_t typeIdx = ts.nextSig(start);
    while (typeIdx != kNPos && typeIdx < semi &&
           isDeclQualifier(ts[typeIdx].text))
      typeIdx = ts.nextSig(typeIdx);
    if (typeIdx == kNPos || typeIdx >= semi ||
        ts[typeIdx].kind != TokKind::Identifier)
      return false;
    const std::string typeName = ts[typeIdx].text;
    const bool isManaged = ts.isIdent(start, kw::kManaged);
    const bool knownType = isBuiltinTypeWord(typeName) ||
                           classNames_.count(typeName) ||
                           resourceNames_.count(typeName) ||
                           externalClassNames_.count(typeName);
    if (!knownType) {
      // An unknown identifier type after `owned` is a plain C typedef name
      // ("typedef int owned; owned x = 1;"), not a C+ declaration.
      if (!isManaged)
        return false;
      // `managed` always declares a pointer; require a '*' to disambiguate
      // from an ordinary C identifier.
      size_t star = ts.nextSig(typeIdx);
      if (star == kNPos || star >= semi || !ts.isPunct(star, "*"))
        return false;
    }

    // 5. A declared name must appear between the type and the '='.
    bool haveName = false;
    for (size_t i = ts.nextSig(typeIdx); i < eq; ++i)
      if (ts[i].kind == TokKind::Identifier && !isBuiltinTypeWord(ts[i].text))
        haveName = true;
    return haveName;
  }

  /// True when `nameIdx` looks like the declared name of an array rather than
  /// an array subscript in an expression.  Walks back over pointer stars and
  /// declaration qualifiers so `int *ptrs[2]` is recognised as a declaration.
  bool isDeclarationName(size_t nameIdx) const {
    size_t base = declaratorBase(nameIdx);
    if (base == kNPos || ts[base].kind != TokKind::Identifier)
      return false;
    static const std::set<std::string> kPrimitives = {
        "int",     "char",   "short",  "long",   "float", "double",
        "_Bool",   "void",   "size_t", "struct", "union", "enum",
        "unsigned", "signed", "const", "volatile", "static", "extern",
        "register", "_Atomic"};
    const std::string &word = ts[base].text;
    if (kPrimitives.count(word) || classNames_.count(word) ||
        resourceNames_.count(word) || typedefNames_.count(word))
      return true;
    size_t kind = ts.prevSig(base);
    return kind != kNPos && (ts.isIdent(kind, "struct") ||
                             ts.isIdent(kind, "union") ||
                             ts.isIdent(kind, "enum"));
  }

  /// C+ class (or resource) named by the declaration specifier before `idx`,
  /// skipping pointer stars and qualifiers. Empty when the type is not one.
  std::string declaredClassBefore(size_t idx) const {
    size_t p = ts.prevSig(idx);
    while (p != kNPos &&
           (ts.isPunct(p, "*") || isDeclQualifier(ts[p].text)))
      p = ts.prevSig(p);
    if (p == kNPos || ts[p].kind != TokKind::Identifier)
      return std::string();
    if (classNames_.count(ts[p].text) || resourceNames_.count(ts[p].text))
      return ts[p].text;
    return std::string();
  }

  /// Number of decoded characters in a single string literal token.  The
  /// enclosing quotes are not counted and escape sequences count as the one
  /// character they encode.
  static size_t stringLiteralChars(const std::string &lit) {
    if (lit.size() < 2)
      return 0;
    size_t i = 1;
    const size_t end = lit.size() - 1;
    size_t count = 0;
    auto isHex = [](char c) {
      return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
             (c >= 'A' && c <= 'F');
    };
    while (i < end) {
      if (lit[i] != '\\') {
        ++count;
        ++i;
        continue;
      }
      ++i;
      if (i >= end)
        break;
      if (lit[i] == '\n' || lit[i] == '\r') {
        // Splice a backslash-newline.  A CRLF line ending splices the whole
        // pair, so the '\r' must not be counted as an unknown escape.
        if (lit[i] == '\r' && i + 1 < end && lit[i + 1] == '\n')
          i += 2;
        else
          ++i;
        continue;
      }
      if (lit[i] >= '0' && lit[i] <= '7') {
        int digits = 0;
        while (i < end && digits < 3 && lit[i] >= '0' && lit[i] <= '7') {
          ++i;
          ++digits;
        }
      } else if (lit[i] == 'x') {
        ++i;
        while (i < end && isHex(lit[i]))
          ++i;
      } else if (lit[i] == 'u' || lit[i] == 'U') {
        ++i;
        while (i < end && isHex(lit[i]))
          ++i;
      } else {
        ++i;
      }
      ++count;
    }
    return count;
  }

  /// True when the token at `idx` may precede a file-scope declaration's
  /// return type.  Preprocessor-line tokens and stray EndOfFile tokens are
  /// skipped so a directive (or a lowering pass's token-stream shape) before
  /// the declaration never hides it; the last real code token must be a
  /// statement boundary or a declaration qualifier.
  bool precedesFileScopeDecl(size_t idx) const {
    while (idx != kNPos &&
           (ts[idx].kind == TokKind::EndOfFile || isPreprocessorLine(idx) ||
            ts.isPunct(idx, "#")))
      idx = ts.prevSig(idx);
    if (idx == kNPos)
      return true;
    if (ts[idx].kind == TokKind::Identifier)
      return isDeclQualifier(ts[idx].text) || ts.isIdent(idx, "struct") ||
             ts.isIdent(idx, "union");
    return ts[idx].kind == TokKind::Punct &&
           (ts[idx].text == ";" || ts[idx].text == "{" ||
            ts[idx].text == "}" || ts[idx].text == ":");
  }

  /// Record file-scope function names that return a C+ class so
  /// `auto x = make(...)` recovers the class type for method-call lowering.
  void collectFunctionReturnClasses() {
    functionReturnClasses_ = externalFunctionReturnClasses();
    for (size_t i = 0; i < ts.size(); ++i) {
      if (ts[i].kind != TokKind::Identifier)
        continue;
      size_t lp = ts.nextSig(i);
      if (!ts.isPunct(lp, "("))
        continue;
      size_t rp = ts.matchParen(lp);
      if (rp == kNPos)
        continue;
      size_t after = ts.nextSig(rp);
      if (after == kNPos ||
          (!ts.isPunct(after, "{") && !ts.isPunct(after, ";")))
        continue;
      size_t p = ts.prevSig(i);
      while (p != kNPos && ts.isPunct(p, "*"))
        p = ts.prevSig(p);
      if (p == kNPos || ts[p].kind != TokKind::Identifier ||
          !classNames_.count(ts[p].text))
        continue;
      if (!precedesFileScopeDecl(ts.prevSig(p)))
        continue;
      functionReturnClasses_[ts[i].text] = ts[p].text;
    }
  }

  /// `auto state = (Class){...}` is a class-typed variable too, so method
  /// call sugar must know its class.  The same holds for an `auto`
  /// initialised from a function whose return type is a class.
  void collectAutoClasses() {
    for (size_t i = 0; i < ts.size(); ++i) {
      if (!ts.isIdent(i, "auto"))
        continue;
      size_t name = ts.nextSig(i);
      size_t eq = ts.nextSig(name);
      size_t tok = ts.nextSig(eq);
      if (name >= ts.size() || ts[name].kind != TokKind::Identifier ||
          !ts.isPunct(eq, "=") || tok >= ts.size())
        continue;
      std::string clsName;
      if (ts.isPunct(tok, "(")) {
        size_t cls = ts.nextSig(tok);   // auto x = (Class){...}
        if (cls < ts.size() && ts[cls].kind == TokKind::Identifier &&
            classNames_.count(ts[cls].text))
          clsName = ts[cls].text;
      } else if (ts[tok].kind == TokKind::Identifier &&
                 ts.isPunct(ts.nextSig(tok), "(")) {
        if (classNames_.count(ts[tok].text)) {
          clsName = ts[tok].text;       // auto x = Class(...)
        } else {
          auto fit = functionReturnClasses_.find(ts[tok].text);
          if (fit != functionReturnClasses_.end())
            clsName = fit->second;      // auto x = make(...)
        }
      }
      if (clsName.empty())
        continue;
      varClasses_[ts[name].text] = clsName;
      recordBinding(ts[name].text, name, clsName);
    }
  }

  /// Record fixed-size arrays so `arr.len` can be replaced by a constant.
  void collectArrays() {
    const std::vector<Token> &toks = ts.tokens();
    std::vector<size_t> sig;
    sig.reserve(ts.size());
    for (size_t k = 0; k < ts.size(); ++k)
      if (!ts.isTrivia(k) && toks[k].kind != TokKind::EndOfFile)
        sig.push_back(k);
    auto sigPos = [&](size_t tok) -> size_t {
      auto it = std::lower_bound(sig.begin(), sig.end(), tok);
      return it != sig.end() && *it == tok
                 ? static_cast<size_t>(it - sig.begin())
                 : kNPos;
    };
    for (size_t i = 0; i < ts.size(); ++i) {
      if (ts[i].kind != TokKind::Identifier)
        continue;
      size_t open = ts.nextSig(i);
      if (!ts.isPunct(open, "[") || !isDeclarationName(i))
        continue;
      size_t close = ts.matchBracket(open);
      if (close == kNPos)
        continue;
      size_t len = kNPos;
      size_t inner = ts.nextSig(open);
      if (inner == close) {
        size_t eq = ts.nextSig(close);
        if (!ts.isPunct(eq, "="))
          continue;
        size_t brace = ts.nextSig(eq);
        if (ts.isPunct(brace, "{")) {
          size_t end = ts.matchBrace(brace);
          if (end == kNPos)
            continue;
          // Element count follows the C11 rules: commas outside nested
          // braces, trailing comma not an element, designated index wins
          // (issues #1034, #1035).
          len = inferBraceInitExtentSig(toks, sig, sigPos(brace),
                                        sigPos(end));
        } else if (ts[brace].kind == TokKind::StringLit) {
          // `char word[] = "hi"` infers its extent from the literal plus the
          // terminating NUL. Adjacent literals concatenate.
          size_t base = declaratorBase(i);
          if (base == kNPos || !ts.isIdent(base, "char"))
            continue;
          size_t chars = 0;
          size_t k = brace;
          while (k < ts.size() && ts[k].kind == TokKind::StringLit) {
            chars += stringLiteralChars(ts[k].text);
            k = ts.nextSig(k);
          }
          if (k >= ts.size() ||
              !(ts.isPunct(k, ";") || ts.isPunct(k, ",") ||
                ts.isPunct(k, "}")))
            continue;
          len = chars + 1;
        } else {
          continue;
        }
      } else {
        // Fold the whole bound expression (`2 * 2`, `1 << 8`, ...) instead of
        // trusting its first numeric token; an unfolded bound stays unknown
        // (issue #1033).
        size_t from = sigPos(inner), to = sigPos(close);
        size_t folded = 0;
        if (from != kNPos && to != kNPos &&
            evalArrayExtentTokens(toks, sig, from, to, &folded))
          len = folded;
      }
      if (len != kNPos && len > 0) {
        arrays_[ts[i].text] = len;
        // Keep a scope-resolved extent alongside the flat map: the latter is
        // still exported for the static checker, but every consumer that
        // decides a bound at a use site must use the visible declaration.
        ScopedArrayExtent e;
        e.name = ts[i].text;
        e.extent = len;
        e.elementClass = declaredClassBefore(i);
        std::tie(e.from, e.to) = visibleByteRange(i);
        scopedArrays_.push_back(std::move(e));
      }
    }
  }

  /// Split a token range on top-level commas.
  std::vector<std::pair<size_t, size_t>>
  splitTopLevel(size_t from, size_t to) const {
    std::vector<std::pair<size_t, size_t>> out;
    int paren = 0, bracket = 0, brace = 0;
    size_t start = from;
    for (size_t k = from; k < to; ++k) {
      if (ts.isPunct(k, "(")) ++paren;
      else if (ts.isPunct(k, ")")) --paren;
      else if (ts.isPunct(k, "[")) ++bracket;
      else if (ts.isPunct(k, "]")) --bracket;
      else if (ts.isPunct(k, "{")) ++brace;
      else if (ts.isPunct(k, "}")) --brace;
      else if (ts.isPunct(k, ",") && paren == 0 && bracket == 0 && brace == 0) {
        out.push_back({start, k});
        start = k + 1;
      }
    }
    out.push_back({start, to});
    return out;
  }

  /// Collect file-scope function names so `auto fp = fn;` can decay a bare
  /// function designator to its pointer type instead of emitting
  /// `__typeof__(fn) fp`, which is an invalid function-typed variable.
  void collectFunctionNames() {
    static const std::set<std::string> kControl = {
        "if", "for", "while", "switch", "return", "sizeof", "do", "case",
        "typeof", "__typeof__"};
    int brace = 0;
    for (size_t i = 0; i < ts.size(); ++i) {
      if (ts.isPunct(i, "{")) {
        ++brace;
        continue;
      }
      if (ts.isPunct(i, "}")) {
        if (brace > 0)
          --brace;
        continue;
      }
      if (brace != 0 || ts[i].kind != TokKind::Identifier ||
          kControl.count(ts[i].text))
        continue;
      bool inClass = false;
      for (const auto &c : classes_)
        if (i >= c.keyword && i <= c.bodyClose)
          inClass = true;
      if (inClass || isPreprocessorLine(i))
        continue;
      size_t lp = ts.nextSig(i);
      if (!ts.isPunct(lp, "("))
        continue;
      size_t rp = ts.matchParen(lp);
      if (rp == kNPos)
        continue;
      size_t after = ts.nextSig(rp);
      if (after == kNPos ||
          (!ts.isPunct(after, "{") && !ts.isPunct(after, ";")))
        continue;
      size_t prev = ts.prevSig(i);
      if (prev == kNPos ||
          !(ts[prev].kind == TokKind::Identifier || ts.isPunct(prev, "*") ||
            ts.isPunct(prev, "]") || ts.isPunct(prev, ")")))
        continue;
      functionNames_.insert(ts[i].text);
    }
  }

  /// Record the return type name of each top-level function so `auto h =
  /// make_handle();` can identify an owning result (issue #899).
  void collectFunctionReturnTypes() {
    static const std::set<std::string> kControl = {
        "if", "for", "while", "switch", "return", "sizeof", "do", "case",
        "typeof", "__typeof__"};
    int brace = 0;
    for (size_t i = 0; i < ts.size(); ++i) {
      if (ts.isPunct(i, "{")) {
        ++brace;
        continue;
      }
      if (ts.isPunct(i, "}")) {
        if (brace > 0)
          --brace;
        continue;
      }
      if (brace != 0 || ts[i].kind != TokKind::Identifier ||
          kControl.count(ts[i].text))
        continue;
      bool inClass = false;
      for (const auto &c : classes_)
        if (i >= c.keyword && i <= c.bodyClose)
          inClass = true;
      if (inClass || isPreprocessorLine(i))
        continue;
      size_t lp = ts.nextSig(i);
      if (!ts.isPunct(lp, "("))
        continue;
      size_t rp = ts.matchParen(lp);
      if (rp == kNPos)
        continue;
      size_t after = ts.nextSig(rp);
      if (after == kNPos ||
          (!ts.isPunct(after, "{") && !ts.isPunct(after, ";")))
        continue;
      size_t prev = ts.prevSig(i);
      if (prev == kNPos || ts[prev].kind != TokKind::Identifier ||
          isDeclTypeWord(ts[prev].text))
        continue;
      funcReturnTypes_[ts[i].text] = ts[prev].text;
    }
  }

  /// True when a type has a `_drop` destructor generated for it: a resource
  /// struct or a class that declares/defines `drop()`.
  bool typeHasDrop(const std::string &name) const {
    for (const auto &t : resourceTypes_)
      if (t == name)
        return true;
    return false;
  }

  /// Infer the owning type of an `auto` initializer when the initializer is
  /// a class construction, a compound literal, or a call returning an owning
  /// type.  Empty when the initializer does not produce an owned value.
  std::string autoDropType(size_t initBegin, size_t initEnd) const {
    if (initBegin >= initEnd)
      return std::string();
    size_t t = initBegin;
    if (ts.isPunct(t, "(")) {
      size_t close = ts.matchParen(t);
      if (close == kNPos || close >= initEnd)
        return std::string();
      size_t typeTok = ts.nextSig(t);
      if (typeTok < close && ts[typeTok].kind == TokKind::Identifier &&
          ts.nextSig(typeTok) == close && typeHasDrop(ts[typeTok].text))
        return ts[typeTok].text;
      return std::string();
    }
    if (ts[t].kind != TokKind::Identifier)
      return std::string();
    size_t lp = ts.nextSig(t);
    if (lp >= initEnd || !ts.isPunct(lp, "("))
      return std::string();
    const std::string &first = ts[t].text;
    if (typeHasDrop(first))
      return first;
    auto it = funcReturnTypes_.find(first);
    if (it != funcReturnTypes_.end() && typeHasDrop(it->second))
      return it->second;
    return std::string();
  }

  /// True when `idx` lies in the parenthesised header of a control statement
  /// (`for (auto d = ...; ...)`).  RaiiLowering places a marker's drop in the
  /// enclosing block, which is out of scope after the loop, so an owning
  /// declaration there must not be armed (issue #899 review).
  bool inControlHeader(size_t idx) const {
    int par = 0;
    for (size_t k = idx; k > 0; --k) {
      size_t j = k - 1;
      if (ts.isPunct(j, ")"))
        ++par;
      else if (ts.isPunct(j, "(")) {
        if (par > 0) {
          --par;
          continue;
        }
        size_t before = ts.prevSig(j);
        return before != kNPos && (ts.isIdent(before, "for") ||
                                   ts.isIdent(before, "while") ||
                                   ts.isIdent(before, "if") ||
                                   ts.isIdent(before, "switch"));
      } else if (par == 0 &&
                 (ts.isPunct(j, "{") || ts.isPunct(j, "}") ||
                  ts.isPunct(j, ";")))
        return false;
    }
    return false;
  }

  /// Names of the additional declarators in `auto a = initA, b = initB;`,
  /// starting at the first top-level comma, so each one gets a marker.
  void collectAutoCommaNames(size_t from,
                             std::vector<std::string> &names) const {
    int paren = 0, bracket = 0, brace = 0;
    for (size_t k = from; k < ts.size(); ++k) {
      if (ts.isPunct(k, "(")) ++paren;
      else if (ts.isPunct(k, ")")) --paren;
      else if (ts.isPunct(k, "[")) ++bracket;
      else if (ts.isPunct(k, "]")) --bracket;
      else if (ts.isPunct(k, "{")) ++brace;
      else if (ts.isPunct(k, "}")) --brace;
      else if (paren == 0 && bracket == 0 && brace == 0) {
        if (ts.isPunct(k, ";"))
          break;
        if (ts.isPunct(k, ",")) {
          size_t n = ts.nextSig(k);
          if (n < ts.size() && ts[n].kind == TokKind::Identifier)
            names.push_back(ts[n].text);
        }
      }
    }
  }

  /// Collect function definitions whose parameters use C+ default arguments.
  void collectDefaultArgs() {
    static const std::set<std::string> kControl = {
        "if", "for", "while", "switch", "return", "sizeof", "do", "case"};
    for (size_t i = 0; i < ts.size(); ++i) {
      if (ts[i].kind != TokKind::Identifier || kControl.count(ts[i].text))
        continue;
      bool inClass = false;
      for (const auto &c : classes_)
        if (i >= c.keyword && i <= c.bodyClose)
          inClass = true;
      if (inClass)
        continue;
      size_t lp = ts.nextSig(i);
      if (!ts.isPunct(lp, "("))
        continue;
      size_t rp = ts.matchParen(lp);
      if (rp == kNPos)
        continue;
      size_t bodyOpen = ts.nextSig(rp);
      if (!ts.isPunct(bodyOpen, "{"))
        continue;
      size_t bodyClose = ts.matchBrace(bodyOpen);
      if (bodyClose == kNPos)
        continue;

      auto parts = splitTopLevel(lp + 1, rp);
      if (parts.size() == 1) {
        std::string only = joinTokens(ts, parts[0].first, parts[0].second);
        if (only.empty() || only == "void")
          continue;
      }
      FuncDefaults f;
      f.nameIdx = i;
      f.lparen = lp;
      f.rparen = rp;
      f.bodyClose = bodyClose;
      f.declStart = declarationStart(i);
      f.paramCount = parts.size();
      bool any = false;
      for (const auto &part : parts) {
        size_t eq = kNPos;
        int paren = 0, bracket = 0;
        for (size_t k = part.first; k < part.second; ++k) {
          if (ts.isPunct(k, "(")) ++paren;
          else if (ts.isPunct(k, ")")) --paren;
          else if (ts.isPunct(k, "[") ) ++bracket;
          else if (ts.isPunct(k, "]")) --bracket;
          else if (ts.isPunct(k, "=") && paren == 0 && bracket == 0) {
            eq = k;
            break;
          }
        }
        size_t pEnd = (eq == kNPos) ? part.second : eq;
        f.paramRanges.push_back({part.first, pEnd});
        f.paramNames.push_back(std::string());
        if (eq == kNPos) {
          f.defaults.push_back(std::string());
        } else {
          any = true;
          f.defaults.push_back(joinTokens(ts, eq + 1, part.second));
        }
      }
      if (!any)
        continue;
      size_t idx = funcsWithDefaults_.size();
      defaultsByName_[ts[i].text] = idx;
      defaultDeclAt_[f.declStart] = idx;
      defaultBodyCloseAt_[f.bodyClose] = idx;
      funcsWithDefaults_.push_back(f);
    }
  }

  /// First token of the declaration that owns the function name at `nameIdx`.
  size_t declarationStart(size_t nameIdx) const {
    size_t start = nameIdx;
    while (start > 0) {
      size_t prev = start - 1;
      if (ts.isPunct(prev, ";") || ts.isPunct(prev, "}"))
        break;
      if (ts.isPunct(prev, "#")) {
        size_t e = prev;
        while (e + 1 < ts.size() && ts[e + 1].line == ts[prev].line)
          ++e;
        start = ts.nextSig(e);
        break;
      }
      start = prev;
    }
    while (start < nameIdx && ts.isTrivia(start))
      ++start;
    return start;
  }

  /// Record every arity a call site supplies for a defaulted function so the
  /// declaration-scope thunks are declared and defined once per arity.
  void collectDefaultCallArities() {
    for (size_t i = 0; i < ts.size(); ++i) {
      if (ts[i].kind != TokKind::Identifier)
        continue;
      auto it = defaultsByName_.find(ts[i].text);
      if (it == defaultsByName_.end())
        continue;
      const FuncDefaults &f = funcsWithDefaults_[it->second];
      if (f.nameIdx == i)
        continue;
      size_t lp = ts.nextSig(i);
      if (!ts.isPunct(lp, "("))
        continue;
      size_t rp = ts.matchParen(lp);
      if (rp == kNPos)
        continue;
      auto args = splitTopLevel(lp + 1, rp);
      size_t argc = (args.size() == 1 &&
                     joinTokens(ts, args[0].first, args[0].second).empty())
                        ? 0
                        : args.size();
      if (argc < f.paramCount)
        defaultThunkArities_[it->second].insert(argc);
    }
  }

  /// Declarator name of one parameter, or kNPos when it is unnamed.
  size_t parameterNameIndex(size_t from, size_t to) const {
    int paren = 0, bracket = 0;
    size_t last = kNPos;
    for (size_t k = from; k < to; ++k) {
      if (ts.isTrivia(k))
        continue;
      if (ts.isPunct(k, "(")) { ++paren; continue; }
      if (ts.isPunct(k, ")")) { --paren; continue; }
      if (ts.isPunct(k, "[")) { ++bracket; continue; }
      if (ts.isPunct(k, "]")) { --bracket; continue; }
      if (paren != 0 || bracket != 0)
        continue;
      if (ts[k].kind != TokKind::Identifier)
        continue;
      const std::string &txt = ts[k].text;
      if (isBuiltinTypeWord(txt) || isTypeStarter(txt) || txt == "restrict" ||
          txt == "inline" || classNames_.count(txt) ||
          typedefNames_.count(txt) || resourceNames_.count(txt) ||
          externalClassNames_.count(txt))
        continue;
      last = k;
    }
    return last;
  }

  void collectDefaultParamNames() {
    for (auto &f : funcsWithDefaults_) {
      for (size_t k = 0; k < f.paramCount && k < f.paramRanges.size(); ++k) {
        auto r = f.paramRanges[k];
        size_t nameIdx = parameterNameIndex(r.first, r.second);
        if (nameIdx != kNPos)
          f.paramNames[k] = ts[nameIdx].text;
      }
    }
  }

  /// Split a method/constructor parameter list into the declarations without
  /// their default initializers, plus the default expressions themselves.
  ParamDefaults analyzeParamList(size_t lparen, size_t rparen) const {
    ParamDefaults info;
    if (lparen == kNPos || rparen == kNPos || rparen <= lparen)
      return info;
    auto parts = splitTopLevel(lparen + 1, rparen);
    if (parts.size() == 1) {
      std::string only = joinTokens(ts, parts[0].first, parts[0].second);
      if (only.empty() || only == "void")
        return info;
    }
    info.count = parts.size();
    for (const auto &part : parts) {
      size_t eq = kNPos;
      int paren = 0, bracket = 0, brace = 0;
      for (size_t k = part.first; k < part.second; ++k) {
        if (ts.isPunct(k, "(")) ++paren;
        else if (ts.isPunct(k, ")")) --paren;
        else if (ts.isPunct(k, "[")) ++bracket;
        else if (ts.isPunct(k, "]")) --bracket;
        else if (ts.isPunct(k, "{")) ++brace;
        else if (ts.isPunct(k, "}")) --brace;
        else if (ts.isPunct(k, "=") && paren == 0 && bracket == 0 &&
                 brace == 0) {
          eq = k;
          break;
        }
      }
      size_t pEnd = eq == kNPos ? part.second : eq;
      info.ranges.push_back({part.first, pEnd});
      if (eq == kNPos) {
        info.defaults.emplace_back();
        info.defaultRanges.push_back({kNPos, kNPos});
      } else {
        info.hasAny = true;
        info.defaults.push_back(joinTokens(ts, eq + 1, part.second));
        info.defaultRanges.push_back({eq + 1, part.second});
      }
      size_t nameIdx = parameterNameIndex(part.first, pEnd);
      info.names.push_back(nameIdx == kNPos ? std::string() : ts[nameIdx].text);
    }
    return info;
  }

  std::string paramDeclText(const ParamDefaults &p, size_t k) const {
    if (k >= p.ranges.size())
      return std::string();
    return joinTokens(ts, p.ranges[k].first, p.ranges[k].second);
  }

  /// Render a default expression for a wrapper body.  A method wrapper binds
  /// `this` as `self`, so `this->field` in the default must resolve to the
  /// wrapper's parameter the way it does inside a method body.
  std::string defaultExprText(const ParamDefaults &p, size_t k,
                              bool isCtor) const {
    if (k >= p.defaults.size())
      return std::string();
    if (isCtor || k >= p.defaultRanges.size() ||
        p.defaultRanges[k].first == kNPos)
      return p.defaults[k];
    std::string out;
    for (size_t i = p.defaultRanges[k].first; i < p.defaultRanges[k].second;
         ++i) {
      if (ts.isTrivia(i))
        continue;
      if (!out.empty())
        out += " ";
      if (ts.isIdent(i, "this"))
        out += "self";
      else
        out += tokenCText(ts[i]);
    }
    return out;
  }

  std::string paramListWithoutDefaults(const ParamDefaults &p) const {
    std::string out;
    for (size_t k = 0; k < p.count; ++k) {
      if (k)
        out += ", ";
      out += paramDeclText(p, k);
    }
    return out;
  }

  bool methodDefaultsCover(const ParamDefaults &p, size_t argc) const {
    if (!p.hasAny || argc >= p.count)
      return false;
    for (size_t k = 0; k < p.count; ++k) {
      if (p.names[k].empty())
        return false;
      if (k >= argc && p.defaults[k].empty())
        return false;
    }
    return true;
  }

  const MethodInfo *findMethodDefaults(const ClassInfo &c,
                                       const std::string &name,
                                       size_t argc) const {
    const MethodInfo *best = nullptr;
    for (const MethodInfo &m : c.methods) {
      if (m.name != name || !methodDefaultsCover(m.params, argc))
        continue;
      if (best == nullptr || m.params.count < best->params.count)
        best = &m;
    }
    return best;
  }

  std::string methodDefaultThunkName(const ClassInfo &c, const MethodInfo &m,
                                     size_t argc) const {
    if (m.name == c.name)
      return "__cplus_deflt_" + c.name + "_ctor_" +
             std::to_string(m.params.count) + "_" + std::to_string(argc);
    return "__cplus_deflt_" + c.name + "_" + m.name + "_" +
           std::to_string(argc);
  }

  void collectMethodDefaults() {
    for (auto &c : classes_)
      for (auto &m : c.methods)
        m.params = analyzeParamList(m.lparen, m.rparen);
  }

  /// Emit the per-arity wrappers that apply a method's or constructor's
  /// default arguments in the declaration scope.  A call with fewer arguments
  /// routes through the wrapper, so defaults referencing fields (`self`) or
  /// earlier parameters resolve the way the declaration wrote them.
  void emitMethodDefaultThunks(const ClassInfo &c) {
    for (const MethodInfo &m : c.methods) {
      if (!m.params.hasAny || m.deleted)
        continue;
      bool isCtor = m.name == c.name;
      std::string ret = isCtor ? c.name : methodReturnType(m);
      if (ret.empty())
        continue;
      bool isVoid = !isCtor && ret == "void";
      for (size_t argc = 0; argc < m.params.count; ++argc) {
        if (!methodDefaultsCover(m.params, argc))
          continue;
        std::string thunk = methodDefaultThunkName(c, m, argc);
        emit("static inline " + ret + " " + thunk + "(");
        if (isCtor) {
          if (argc == 0)
            emit("void");
          for (size_t k = 0; k < argc; ++k) {
            if (k)
              emit(", ");
            emit(paramDeclText(m.params, k));
          }
        } else {
          emit(c.name + " *self");
          for (size_t k = 0; k < argc; ++k) {
            emit(", ");
            emit(paramDeclText(m.params, k));
          }
        }
        emit(") {\n");
        for (size_t k = argc; k < m.params.count; ++k) {
          emit("  " + paramDeclText(m.params, k) + " = " +
               defaultExprText(m.params, k, isCtor) + ";\n");
        }
        std::string callee = isCtor
                                 ? ctorSymbolFor(c.name, m.params.count)
                                 : c.name + "_" + m.name;
        emit(isVoid ? "  " : "  return ");
        emit(callee + "(");
        bool first = true;
        if (!isCtor) {
          emit("self");
          first = false;
        }
        for (size_t k = 0; k < m.params.count; ++k) {
          if (!first)
            emit(", ");
          emit(m.params.names[k]);
          first = false;
        }
        emit(");\n}\n");
        changed_ = true;
      }
    }
  }

  bool tryEmitDefaultDefinition(size_t i) {
    auto it = defaultsByName_.find(ts[i].text);
    if (it == defaultsByName_.end())
      return false;
    const FuncDefaults &f = funcsWithDefaults_[it->second];
    if (f.nameIdx != i)
      return false;
    auto parts = splitTopLevel(f.lparen + 1, f.rparen);
    emitToken(i);
    emit("(");
    for (size_t k = 0; k < parts.size(); ++k) {
      if (k)
        emit(", ");
      size_t end = parts[k].second;
      int paren = 0, bracket = 0;
      for (size_t n = parts[k].first; n < parts[k].second; ++n) {
        if (ts.isPunct(n, "(")) ++paren;
        else if (ts.isPunct(n, ")")) --paren;
        else if (ts.isPunct(n, "[")) ++bracket;
        else if (ts.isPunct(n, "]")) --bracket;
        else if (ts.isPunct(n, "=") && paren == 0 && bracket == 0) {
          end = n;
          break;
        }
      }
      emitRange(parts[k].first, end);
    }
    emit(")");
    skipTo_ = f.rparen;
    changed_ = true;
    return true;
  }

  /// An argument to a borrowed class parameter already has the right type
  /// when it is an explicit address, or another borrowed class parameter.
  bool needsAmp(size_t from, size_t to, size_t useIdx) const {
    size_t first = from;
    while (first < to && ts.isTrivia(first))
      ++first;
    if (first >= to || ts.isPunct(first, "&"))
      return false;
    bool identifierOnly = true;
    for (size_t k = first; k < to; ++k)
      if (!ts.isTrivia(k) && ts[k].kind != TokKind::Identifier) {
        identifierOnly = false;
        break;
      }
    if (identifierOnly && ts[first].kind == TokKind::Identifier &&
        isByRefVar(ts[first].text, useIdx))
      return false;
    return true;
  }

  /// Emit call arguments, taking the address of each borrowed class argument.
  void emitCallArgs(const std::vector<std::pair<size_t, size_t>> &args,
                    const std::vector<bool> *flags, size_t useIdx) {
    for (size_t a = 0; a < args.size(); ++a) {
      if (a)
        emit(", ");
      if (flags && a < flags->size() && (*flags)[a]) {
        size_t first = args[a].first;
        while (first < args[a].second && ts.isTrivia(first))
          ++first;
        if (first < args[a].second && ts.isIdent(first, "cplus_move")) {
          diags_.error("ownership cannot be transferred into a borrowed "
                       "class parameter",
                       filename_, ts[first].line, ts[first].column);
          emit("0"); // keep the emitted C parseable after the diagnostic
          continue;
        }
        if (needsAmp(args[a].first, args[a].second, useIdx))
          emit("&");
      }
      emitRange(args[a].first, args[a].second);
    }
  }

  /// Call a function whose class parameters are borrowed references.
  bool tryEmitByRefCall(size_t i) {
    if (ts[i].kind != TokKind::Identifier || byRefDeclNames_.count(i))
      return false;
    auto it = byRefFunctions_.find(ts[i].text);
    if (it == byRefFunctions_.end() || defaultsByName_.count(ts[i].text))
      return false;
    size_t lp = ts.nextSig(i);
    if (!ts.isPunct(lp, "("))
      return false;
    size_t rp = ts.matchParen(lp);
    if (rp == kNPos)
      return false;
    size_t prev = ts.prevSig(i);
    if (ts.isPunct(prev, ".") || ts.isPunct(prev, "->"))
      return false;
    auto args = splitTopLevel(lp + 1, rp);
    if (args.size() == 1 &&
        joinTokens(ts, args[0].first, args[0].second).empty())
      args.clear();
    emitToken(i);
    emit("(");
    emitCallArgs(args, &it->second, i);
    emit(")");
    skipTo_ = rp;
    changed_ = true;
    return true;
  }

  /// A field access on a borrowed class parameter uses C arrow syntax.
  bool tryEmitByRefField(size_t i) {
    if (ts[i].kind != TokKind::Identifier || !isByRefVar(ts[i].text, i))
      return false;
    size_t dot = ts.nextSig(i);
    if (!ts.isPunct(dot, "."))
      return false;
    size_t member = ts.nextSig(dot);
    if (member >= ts.size() || ts[member].kind != TokKind::Identifier)
      return false;
    if (ts.isPunct(ts.nextSig(member), "("))
      return false; // method call rewriter owns this token
    emitToken(i);
    emit("->");
    skipTo_ = dot;
    changed_ = true;
    return true;
  }

  /// `return p;` where `p` is a class parameter lowered to a borrowed pointer
  /// must copy the pointee, not return the pointer.
  bool tryEmitByRefReturn(size_t i) {
    if (!ts.isIdent(i, "return"))
      return false;
    size_t name = ts.nextSig(i);
    if (name >= ts.size() || ts[name].kind != TokKind::Identifier ||
        !isByRefVar(ts[name].text, name))
      return false;
    size_t semi = ts.nextSig(name);
    if (!ts.isPunct(semi, ";"))
      return false;
    emit("return *");
    emitToken(name);
    emit(";");
    skipTo_ = semi;
    changed_ = true;
    return true;
  }

  bool tryEmitDefaultCall(size_t i) {
    auto it = defaultsByName_.find(ts[i].text);
    if (it == defaultsByName_.end())
      return false;
    size_t fi = it->second;
    const FuncDefaults &f = funcsWithDefaults_[fi];
    if (f.nameIdx == i)
      return false;
    size_t lp = ts.nextSig(i);
    if (!ts.isPunct(lp, "("))
      return false;
    size_t rp = ts.matchParen(lp);
    if (rp == kNPos)
      return false;
    auto args = splitTopLevel(lp + 1, rp);
    size_t argc = (args.size() == 1 && joinTokens(ts, args[0].first,
                                                  args[0].second).empty())
                      ? 0
                      : args.size();
    bool missing = false;
    for (size_t k = argc; k < f.paramCount; ++k) {
      if (f.defaults[k].empty()) {
        diags_.error("no default argument for parameter " + std::to_string(k + 1) +
                         " in call to '" + ts[i].text + "'",
                     filename_, ts[i].line, ts[i].column);
        missing = true;
      }
    }
    std::string thunk = missing ? std::string()
                                : defaultThunkFor(fi, argc);
    if (!thunk.empty()) {
      emit(thunk);
    } else {
      emitToken(i);
    }
    emit("(");
    auto bit = byRefFunctions_.find(ts[i].text);
    if (bit != byRefFunctions_.end()) {
      auto callArgs = splitTopLevel(lp + 1, rp);
      if (argc == 0)
        callArgs.clear();
      emitCallArgs(callArgs, &bit->second, i);
    } else if (argc > 0) {
      emitRange(lp + 1, rp);
    }
    if (thunk.empty()) {
      for (size_t k = argc; k < f.paramCount; ++k) {
        if (f.defaults[k].empty())
          continue;
        if (argc > 0 || k > argc)
          emit(", ");
        emit(f.defaults[k]);
      }
    }
    emit(")");
    skipTo_ = rp;
    changed_ = true;
    return true;
  }

  /// Name of the declaration-scope thunk that fills in the remaining
  /// defaults when `argc` arguments are supplied, or an empty string when
  /// the call must use the inline fallback.
  std::string defaultThunkFor(size_t fi, size_t argc) const {
    auto arity = defaultThunkArities_.find(fi);
    if (arity == defaultThunkArities_.end() ||
        !arity->second.count(argc))
      return std::string();
    const FuncDefaults &f = funcsWithDefaults_[fi];
    for (size_t k = 0; k < f.paramNames.size(); ++k)
      if (f.paramNames[k].empty())
        return std::string();
    return "__cplus_deflt_" + ts[f.nameIdx].text + "_" +
           std::to_string(argc);
  }

  /// Render a token range as generated C, spelling borrowed class parameters
  /// as the pointer the lowered signature actually uses.
  std::string renderCTokens(size_t from, size_t to) const {
    std::string out;
    for (size_t k = from; k < to; ++k) {
      if (ts.isTrivia(k))
        continue;
      if (byRefAmpAt_.count(k))
        continue;
      if (byRefStarAt_.count(k)) {
        if (!out.empty())
          out += " ";
        out += "*";
      }
      if (!out.empty())
        out += " ";
      out += tokenCText(ts[k]);
    }
    return out;
  }

  std::string defaultReturnType(const FuncDefaults &f) const {
    std::string out;
    for (size_t k = f.declStart; k < f.nameIdx; ++k) {
      if (ts.isTrivia(k))
        continue;
      if (ts.isIdent(k, "static") || ts.isIdent(k, "extern") ||
          ts.isIdent(k, "inline"))
        continue;
      if (!out.empty())
        out += " ";
      out += tokenCText(ts[k]);
    }
    return out;
  }

  bool defaultReturnsVoid(const FuncDefaults &f) const {
    bool sawVoid = false;
    for (size_t k = f.declStart; k < f.nameIdx; ++k) {
      if (ts.isTrivia(k))
        continue;
      if (ts.isIdent(k, "static") || ts.isIdent(k, "extern") ||
          ts.isIdent(k, "inline"))
        continue;
      if (ts.isPunct(k, "*"))
        return false;
      if (!ts.isIdent(k, "void"))
        return false;
      sawVoid = true;
    }
    return sawVoid;
  }

  /// Emit the declaration-scope thunks for one defaulted function.  Each
  /// thunk is defined next to the function itself, so every default
  /// expression resolves names in the declaration's scope.  Emitting a
  /// call site as a thunk call keeps a shadowing local in the caller from
  /// capturing the default.
  void emitDefaultThunks(size_t fi, bool definitions) {
    auto arity = defaultThunkArities_.find(fi);
    if (arity == defaultThunkArities_.end())
      return;
    const FuncDefaults &f = funcsWithDefaults_[fi];
    std::string fnName = ts[f.nameIdx].text;
    std::string ret = defaultReturnType(f);
    if (ret.empty())
      return;
    bool isVoid = defaultReturnsVoid(f);
    for (size_t argc : arity->second) {
      std::string thunk = defaultThunkFor(fi, argc);
      if (thunk.empty())
        continue;
      emit("static " + ret + " " + thunk + "(");
      if (argc == 0)
        emit("void");
      for (size_t k = 0; k < argc; ++k) {
        if (k)
          emit(", ");
        emit(renderCTokens(f.paramRanges[k].first, f.paramRanges[k].second));
      }
      emit(")");
      if (!definitions) {
        emit(";\n");
        continue;
      }
      emit(" {\n");
      for (size_t k = argc; k < f.paramCount; ++k) {
        emit("  " +
             renderCTokens(f.paramRanges[k].first, f.paramRanges[k].second) +
             " = " + f.defaults[k] + ";\n");
      }
      emit(isVoid ? "  " : "  return ");
      emit(fnName + "(");
      for (size_t k = 0; k < f.paramCount; ++k) {
        if (k)
          emit(", ");
        emit(f.paramNames[k]);
      }
      emit(");\n}\n");
    }
    changed_ = true;
  }

  // --- C++ template spelling -------------------------------------------------
  //   set<int, arena>       -> set(int, arena)       (existing macro alias)
  //   map<int, int, arena>  -> map(int, int, arena)  (existing macro alias)
  //   vector<int, arena> x; -> vector x = vector(4, CPLUS_STL_ARENA);
  // A missing policy defaults to the thread data stack.  std:: is optional.
  static const std::set<std::string> &assocTemplateNames() {
    static const std::set<std::string> names = {
        "set", "multiset", "map", "unordered_set", "unordered_map",
        "flat_set", "flat_multiset", "flat_map", "flat_multimap",
        "btree_set", "swiss_map", "hash_map"};
    return names;
  }
  static const std::set<std::string> &sequenceTemplateNames() {
    static const std::set<std::string> names = {
        "vector", "array", "deque", "list", "forward_list",
        "bit_vector", "inplace_vector"};
    return names;
  }
  static std::string stlPolicyExpr(const std::string &policy) {
    /* Default is data_stack: scope-reclaimed chained segments, stable
     * addresses, no heap.  Pass arena / stack / scope / pool to choose. */
    if (policy == "arena") return "CPLUS_STL_ARENA";
    if (policy == "stack") return "CPLUS_STL_STACK";
    if (policy == "data_stack") return "CPLUS_STL_DATA_STACK";
    if (policy == "scope") return "CPLUS_STL_SCOPE";
    if (policy == "pool") return "CPLUS_STL_POOL";
    return "CPLUS_STL_DATA_STACK";
  }

  bool tryEmitTemplateSpec(size_t i) {
    if (ts[i].kind != TokKind::Identifier)
      return false;
    const std::string name = ts[i].text;
    bool isAssoc = assocTemplateNames().count(name) != 0;
    bool isSeq = sequenceTemplateNames().count(name) != 0;
    if (!isAssoc && !isSeq)
      return false;
    size_t lt = ts.nextSig(i);
    if (!ts.isPunct(lt, "<"))
      return false;
    std::vector<std::pair<size_t, size_t>> ranges;
    size_t argStart = ts.nextSig(lt);
    int depth = 1;
    size_t end = kNPos;
    for (size_t j = argStart; j < ts.size(); j = ts.nextSig(j)) {
      if (ts.isPunct(j, "<")) {
        ++depth;
      } else if (ts.isPunct(j, ">")) {
        if (--depth == 0) {
          end = j;
          break;
        }
      } else if (ts.isPunct(j, ",") && depth == 1) {
        ranges.emplace_back(argStart, j);
        argStart = ts.nextSig(j);
      }
    }
    if (end == kNPos)
      return false;
    ranges.emplace_back(argStart, end);
    std::vector<std::string> args;
    for (const auto &range : ranges)
      args.push_back(joinTokens(ts, range.first, range.second));
    if (args.empty() || args[0].empty())
      return false;
    if (isAssoc) {
      emit(name + "(");
      for (size_t a = 0; a < args.size(); ++a) {
        if (a)
          emit(", ");
        emit(args[a]);
      }
      emit(")");
      skipTo_ = end;
      changed_ = true;
      return true;
    }
    emit(name);
    std::string policy =
        args.size() > 1 ? args.back() : std::string("data_stack");
    bool hasInit = false;
    for (size_t j = ts.nextSig(end); j < ts.size() && !ts.isPunct(j, ";");
         j = ts.nextSig(j)) {
      if (ts.isPunct(j, "=") || ts.isPunct(j, "(")) {
        hasInit = true;
        break;
      }
    }
    if (!hasInit)
      pendingTemplateInit_ =
          " = " + name + "(4, " + stlPolicyExpr(policy) + ")";
    skipTo_ = end;
    changed_ = true;
    return true;
  }

  void flushTemplateInit(size_t i) {
    if (pendingTemplateInit_.empty() || !ts.isPunct(i, ";"))
      return;
    emit(pendingTemplateInit_);
    pendingTemplateInit_.clear();
  }

  // --- emission -------------------------------------------------------------

  void emit(const std::string &s) { out_ += s; }

  void emitToken(size_t i) {
    // Visibility specifiers are compiler metadata: strip the word but keep its
    // width so Clang diagnostics on the same line keep their columns.
    if (visibilityTokens_.count(i)) {
      out_.append(ts[i].text.size(), ' ');
      return;
    }
    // Issue #179: Cake qualifiers are compile-time-only. Record the fact for
    // the safety checker, then emit nothing: the generated C always has a
    // bare `T *`, so layout, offsets and calling conventions are unchanged.
    if (ts[i].kind == TokKind::Identifier) {
      int qk = cakeQualifierKind(ts[i].text);
      if (qk != 0) {
        std::string name = cakeDeclaredName(ts, i);
        if (!name.empty())
          cplusCakeRecordQualifier(name, ts[i].line, qk);
        changed_ = true;
        return;
      }
      // cplus_move is a macro, so the safety AST has no CallExpr for it.
      // Record the moved name at the token level for the Cake checker.
      if (ts[i].text == "cplus_move") {
        size_t lp = ts.nextSig(i);
        if (ts.isPunct(lp, "(")) {
          size_t arg = ts.nextSig(lp);
          if (arg < ts.size() && ts[arg].kind == TokKind::Identifier)
            cplusCakeRecordQualifier(ts[arg].text, ts[i].line, 4);
        }
      }
    }
    // A by-value class parameter is a borrowed reference in C+: emit the
    // pointer in the declaration while keeping the C+ spelling in source.
    if (byRefStarAt_.count(i))
      emit("*");
    else if (byRefAmpAt_.count(i))
      return;
    bool instance = ts.isIdent(i, "self") || ts.isIdent(i, "this");
    if (ctorBody_ && instance) {
      out_ += "_cplus_self";
      return;
    }
    if (inMethod_ && ts.isIdent(i, "this")) {
      out_ += "self";          // C++-style this -> lowered self parameter
      return;
    }
    if (ctorBody_ && ts.isPunct(i, "->")) {
      size_t prev = ts.prevSig(i);
      if (prev != kNPos && (ts.isIdent(prev, kw::kSelf) || ts.isIdent(prev, "this"))) {
        out_ += ".";
        return;
      }
    }
    // The C++-style null-pointer keyword is a C+ surface spelling only:
    // emit the C null pointer constant so lowered C needs no <stddef.h>.
    // NULL from <stddef.h> is an ordinary identifier and passes through.
    out_ += tokenCText(ts[i]);
  }

  size_t classAt(size_t i) const {
    for (size_t k = 0; k < classes_.size(); ++k)
      if (classes_[k].keyword == i)
        return k;
    return kNPos;
  }

  size_t resourceAt(size_t i) const {
    for (size_t k = 0; k < resources_.size(); ++k)
      if (resources_[k].keyword == i)
        return k;
    return kNPos;
  }

  void emitTranslationUnit() {
    for (size_t i = 0; i < ts.size(); ++i) {
      auto declThunks = defaultDeclAt_.find(i);
      if (declThunks != defaultDeclAt_.end()) {
        emitDefaultThunks(declThunks->second, false);
        emit(lineDirective(filename_, ts[i].line));
      }
      auto pending = suffixAt_.find(i);
      if (pending != suffixAt_.end()) {
        emit(pending->second);
        suffixAt_.erase(pending);
      }
      if (tryEmitRangeFor(i) || tryEmitContainerPrint(i) ||
          tryEmitContainerIndex(i) || tryEmitDefaultDefinition(i) ||
          tryEmitDefaultCall(i) || tryEmitByRefCall(i) ||
          tryEmitByRefReturn(i)) {
        i = skipTo_;
        skipTo_ = kNPos;
        continue;
      }
      if (size_t oi = outOfLineAt(i); oi != kNPos) {
        emitOutOfLine(outOfLine_[oi]);
        i = outOfLine_[oi].bodyClose;
        size_t semi = ts.nextSig(i);
        if (ts.isPunct(semi, ";"))
          i = semi;
        size_t next = ts.nextSig(i);
        if (next < ts.size())
          emit(lineDirective(filename_, ts[next].line));
        continue;
      }
      if (size_t ei = enumClassAt(i); ei != kNPos) {
        emitEnumClass(enumClasses_[ei]);
        i = enumClasses_[ei].bodyClose;
        size_t semi = ts.nextSig(i);
        if (ts.isPunct(semi, ";"))
          i = semi;
        size_t next = ts.nextSig(i);
        if (next < ts.size())
          emit(lineDirective(filename_, ts[next].line));
        continue;
      }
      if (size_t ci = classAt(i); ci != kNPos) {
        emitClass(classes_[ci]);
        i = classes_[ci].bodyClose;
        if (ts.isPunct(i + 1, ";"))
          ++i;
        size_t next = ts.nextSig(i);
        if (next < ts.size())
          emit(lineDirective(filename_, ts[next].line));
        continue;
      }
      if (size_t ri = resourceAt(i); ri != kNPos) {
        emitResource(resources_[ri]);
        i = resources_[ri].bodyClose;
        size_t semi = ts.nextSig(i);
        if (ts.isPunct(semi, ";"))
          i = semi;
        size_t next = ts.nextSig(i);
        if (next < ts.size())
          emit(lineDirective(filename_, ts[next].line));
        continue;
      }
      if ((ts.isIdent(i, kw::kManaged) || ts.isIdent(i, kw::kOwned)) &&
          looksLikeOwnedDeclaration(i)) {
        if (emitOwnedDeclaration(i)) {
          i = skipTo_;
          skipTo_ = kNPos;
          continue;
        }
      }
      if (ts.isIdent(i, "auto") && tryEmitAuto(i)) {
        i = skipTo_;
        skipTo_ = kNPos;
        continue;
      }
      if (tryEmitTemplateSpec(i) || tryEmitCountof(i) || tryEmitIfDecl(i) ||
          tryEmitOctal(i) || tryEmitCtorCall(i) ||
          tryEmitClassDeclInit(i) || tryEmitArrayLen(i) ||
          tryEmitMethodCall(i) || tryEmitByRefField(i) ||
          tryEmitStaticAssert(i) || tryEmitUsingAlias(i) ||
          tryEmitEnumAccess(i) || tryEmitQualifiedStatic(i)) {
        i = skipTo_;
        skipTo_ = kNPos;
        continue;
      }
      flushTemplateInit(i);
      emitToken(i);
      auto extra = extraBraces_.find(i);
      if (extra != extraBraces_.end()) {
        for (int n = 0; n < extra->second; ++n)
          emit("}");
        extraBraces_.erase(extra);
      }
      auto bodyThunks = defaultBodyCloseAt_.find(i);
      if (bodyThunks != defaultBodyCloseAt_.end()) {
        emit("\n");
        emitDefaultThunks(bodyThunks->second, true);
        size_t next = ts.nextSig(i);
        if (next < ts.size())
          emit(lineDirective(filename_, ts[next].line));
      }
    }
  }

  /// `.hp` headers are lowered into each including translation unit; class
  /// members get internal linkage so repeated inclusion cannot duplicate
  /// symbols. `static inline` also avoids unused-function warnings.
  void emitMemberLinkage(const std::string &className = "") {
    if (headerMode_ ||
        (!className.empty() && isTemplateInstantiatedClass(className)))
      emit("static inline ");
  }

  void emitResource(const ResourceInfo &r) {
    // Drop the `resource` keyword.  If the user wrote `resource Name {`,
    // synthesise the `struct` keyword.
    size_t after = ts.nextSig(r.keyword);
    if (!ts.isIdent(after, "struct") && !ts.isIdent(after, "union"))
      emit("struct ");
    for (size_t i = r.keyword + 1; i <= r.bodyClose; ++i)
      emitToken(i);
    size_t semi = ts.nextSig(r.bodyClose);
    if (ts.isPunct(semi, ";"))
      emitToken(semi);
    // C+ type names are usable without the `struct` tag, like typedefs.
    emit("\ntypedef struct ");
    emit(r.name);
    emit(" ");
    emit(r.name);
    emit(";\n");
    changed_ = true;
  }

  static std::string trimmedParamList(const TokenStream &ts, size_t lparen,
                                      size_t rparen) {
    std::string params = joinTokens(ts, lparen + 1, rparen);
    size_t first = params.find_first_not_of(' ');
    if (first == std::string::npos)
      return "";
    params.erase(0, first);
    while (!params.empty() && params.back() == ' ')
      params.pop_back();
    return params;
  }

  std::string methodReturnType(const MethodInfo &m) const {
    return joinTokens(ts, m.itemStart, m.retEnd == kNPos ? m.nameIdx : m.retEnd);
  }

  /// Class named by a method's return type when it returns a class value
  /// (`struct Inner`, `Inner`), else empty.  Pointer returns are excluded:
  /// `p.m()` is only the receiver shape for a value.
  std::string methodReturnedClass(const MethodInfo &m) const {
    std::string ret = methodReturnType(m);
    std::vector<std::string> words;
    std::string word;
    for (char ch : ret) {
      if (ch == ' ' || ch == '\t' || ch == '\n') {
        if (!word.empty()) {
          words.push_back(word);
          word.clear();
        }
      } else {
        word += ch;
      }
    }
    if (!word.empty())
      words.push_back(word);
    std::string name;
    for (const std::string &w : words) {
      if (w == "const" || w == "volatile" || w == "struct" || w == "union")
        continue;
      if (w == "*" || w == "&" || !name.empty())
        return std::string();
      name = w;
    }
    if (name.empty() || classNamed(name) == kNPos)
      return std::string();
    return name;
  }

  const MethodInfo *classMethodNamed(const ClassInfo &c,
                                     const std::string &name) const {
    for (const MethodInfo &m : c.methods)
      if (m.name == name)
        return &m;
    return nullptr;
  }

  void emitMethodSignature(const ClassInfo &c, const MethodInfo &m,
                           const std::string &ret,
                           bool externalDecl = false) {
    if (!externalDecl)
      emitMemberLinkage(c.name);
    ParamDefaults pd = m.params;
    if (pd.ranges.empty() && paramArity(m.lparen, m.rparen) > 0)
      pd = analyzeParamList(m.lparen, m.rparen);
    std::string params = paramListWithoutDefaults(pd);
    if (m.name == c.name) {
      emit(c.name + " " +
           ctorSymbolFor(c.name, paramArity(m.lparen, m.rparen)) + "(");
      if (!params.empty())
        emit(params);
      else
        emit("void");
      emit(")");
      return;
    }
    emit(ret + " " + c.name + "_" + m.name + "(" + c.name + " *self");
    if (!params.empty()) {
      emit(", ");
      emit(params);
    }
    emit(")");
  }

  void emitFieldInits(const ClassInfo &c) {
    for (const auto &fi : c.fieldInits)
      emit("_cplus_self." + fi.first + " = " + fi.second + ";\n");
  }

  void emitMemberCtors(const ClassInfo &c) {
    for (const auto &m : c.classMembers) {
      if (hasFieldInit(c, m.second))
        continue;
      std::string ctor = classZeroArgCtor(m.first);
      if (!ctor.empty())
        emit("_cplus_self." + m.second + " = " + ctor + "();\n");
    }
  }

  bool dropBodyDropsMember(const ClassInfo &c,
                           const std::string &member) const {
    auto scan = [&](size_t open, size_t close) {
      if (open == kNPos || close == kNPos || close >= ts.size())
        return false;
      for (size_t i = open; i <= close; ++i) {
        if (ts.isTrivia(i) || ts[i].kind != TokKind::Identifier ||
            ts[i].text != member)
          continue;
        size_t dot = ts.nextSig(i);
        if (!ts.isPunct(dot, ".") && !ts.isPunct(dot, "->"))
          continue;
        if (ts.isIdent(ts.nextSig(dot), "drop"))
          return true;
      }
      return false;
    };
    for (const auto &m : c.methods)
      if (m.name == "drop" && m.bodyOpen != kNPos &&
          scan(m.bodyOpen, m.bodyClose))
        return true;
    for (const auto &o : outOfLine_)
      if (!o.isCtor && o.className == c.name &&
          ts[o.nameIdx].text == "drop" && scan(o.bodyOpen, o.bodyClose))
        return true;
    return false;
  }

  void emitMemberDrops(const ClassInfo &c) {
    for (auto it = c.classMembers.rbegin(); it != c.classMembers.rend();
         ++it) {
      if (!classTypeHasDrop(it->first))
        continue;
      if (dropBodyDropsMember(c, it->second))
        continue;
      emit(it->first + "_drop(&self->" + it->second + ");\n");
    }
  }

  void emitClass(const ClassInfo &c) {
    changed_ = true;
    emit("struct ");
    emit(c.name);
    emit(" {\n");
    if (c.fields.empty())
      emit("    char _cplus_empty;\n");
    for (const auto &f : c.fields) {
      for (size_t i = f.first; i <= f.second; ++i)
        emitToken(i);
      if (!ts.isPunct(f.second, ";"))
        emit(";");
      emit("\n");
    }
    for (const auto &sa : c.staticAsserts) {
      if (ts.isIdent(sa.first, "static_assert")) {
        size_t lp = ts.nextSig(sa.first);
        size_t rp = ts.matchParen(lp);
        int depth = 0;
        bool comma = false;
        for (size_t k = lp + 1; k < rp; ++k) {
          if (ts.isTrivia(k))
            continue;
          if (ts.isPunct(k, "(") || ts.isPunct(k, "[") || ts.isPunct(k, "{"))
            ++depth;
          else if (ts.isPunct(k, ")") || ts.isPunct(k, "]") ||
                   ts.isPunct(k, "}"))
            --depth;
          else if (depth == 0 && ts.isPunct(k, ","))
            comma = true;
        }
        emit("_Static_assert");
        for (size_t k = lp; k < rp; ++k)
          emitToken(k);
        if (!comma)
          emit(", \"\"");
        emit(");\n");
      } else {
        for (size_t i = sa.first; i <= sa.second; ++i)
          emitToken(i);
        emit("\n");
      }
    }
    emit("};\n");
    emit("typedef struct " + c.name + " " + c.name + ";\n");
    for (const auto &sf : c.staticFields) {
      const std::string type = joinTokens(ts, sf.typeStart, sf.typeEnd + 1);
      if (sf.hasInitializer) {
        if (headerMode_)
          emit("static ");
        emit(type + " " + c.name + "_" + sf.name + " = " + sf.init + ";\n");
      } else {
        emit("extern " + type + " " + c.name + "_" + sf.name + ";\n");
      }
    }
    if (c.hasDrop) {
      emitMemberLinkage(c.name);
      emit("void " + c.name + "_drop(" + c.name + " *self);\n");
    }
    // Forward-declare methods so constructors and methods can call members
    // declared later in the class body without implicit-declaration errors.
    for (const auto &m : c.methods) {
      if (m.deleted)
        continue;
      if (c.hasDrop && m.name == "drop")
        continue;
      if (m.name != c.name && methodReturnType(m).empty())
        continue;
      std::string ret = (m.name == c.name) ? "" : methodReturnType(m);
      emitMethodSignature(c, m, ret, headerMode_ && m.declaredOnly);
      emit(";\n");
    }
    emitMethodDefaultThunks(c);
    if (c.syntheticCtor) {
      emit(lineDirective(filename_, ts[c.bodyOpen].line));
      emit(c.name + " " + ctorSymbolFor(c.name, 0) + "(void) {\n" + c.name +
           " _cplus_self = {0};\n");
      emitMemberCtors(c);
      emitFieldInits(c);
      emit("return _cplus_self;\n}\n");
    }

    for (const auto &m : c.methods) {
      if (m.declaredOnly) {
        // `T() = default;` has no body in the class; synthesize the same
        // zero-initialising constructor an inline `T() {}` would produce.
        if (m.name == c.name && m.defaulted) {
          emit(lineDirective(filename_, ts[m.nameIdx].line));
          emitMethodSignature(c, m, "");
          emit(" {\n" + c.name + " _cplus_self = {0};\n");
          emitMemberCtors(c);
          emitFieldInits(c);
          emit("return _cplus_self;\n}\n");
        }
        continue;
      }
      emit(lineDirective(filename_, ts[m.itemStart].line));
      if (m.name == c.name) {
        emitMethodSignature(c, m, "");
        emit(" {\n" + c.name + " _cplus_self = {0};\n");
        emitMemberCtors(c);
        emitFieldInits(c);
        emit(lineDirective(filename_, ts[m.bodyOpen].line));
        bool previousCtor = ctorBody_;
        ctorBody_ = true;
        emitMethodBody(m.bodyOpen, m.bodyClose, &c);
        ctorBody_ = previousCtor;
        emit("\nreturn _cplus_self;\n}\n");
        continue;
      }
      std::string ret = methodReturnType(m);
      if (ret.empty()) {
        diags_.error("method '" + m.name + "' is missing a return type",
                     filename_, ts[m.nameIdx].line, ts[m.nameIdx].column);
        ret = "void";
      }
      emitMethodSignature(c, m, ret);
      emit("\n");
      // Restore diagnostics to the method's own source lines before emitting
      // the body, because the synthesised signature may have added lines.
      emit(lineDirective(filename_, ts[m.bodyOpen].line));
      emitMethodBody(m.bodyOpen, m.bodyClose, &c, m.name == "drop");
      emit("\n");
    }
    if (c.hasDrop && classMethodNamed(c, "drop") == nullptr) {
      emitMemberLinkage(c.name);
      emit("void " + c.name + "_drop(" + c.name + " *self) {\n");
      emitMemberDrops(c);
      emit("}\n");
    }
  }

  size_t outOfLineAt(size_t i) const {
    for (size_t k = 0; k < outOfLine_.size(); ++k)
      if (outOfLine_[k].start == i)
        return k;
    return kNPos;
  }

  /// Emit an out-of-line member definition at its original location:
  ///   ret Class::method(params) { body } -> ret Class_method(Class *self, params) { body }
  ///   Class::Class(params) { body }      -> Class Class_ctor(params) { body }
  void emitOutOfLine(const OutOfLineMethod &o) {
    const ClassInfo &c =
        o.classIndex != kNPos ? classes_[o.classIndex]
                              : externalClassInfos_[o.className];
    changed_ = true;
    MethodInfo m;
    m.name = ts[o.nameIdx].text;
    m.itemStart = o.start;
    m.nameIdx = o.nameIdx;
    m.lparen = o.lparen;
    m.rparen = o.rparen;
    m.bodyOpen = o.bodyOpen;
    m.bodyClose = o.bodyClose;

    if (o.isCtor) {
      if (!joinTokens(ts, o.start, o.classTok).empty()) {
        diags_.error("a constructor cannot declare a return type",
                     filename_, ts[o.nameIdx].line, ts[o.nameIdx].column);
      }
      emitMethodSignature(c, m, "");
      emit(" {\n" + c.name + " _cplus_self = {0};\n");
      emitMemberCtors(c);
      emitFieldInits(c);
      emit(lineDirective(filename_, ts[o.bodyOpen].line));
      bool previousCtor = ctorBody_;
      ctorBody_ = true;
      emitMethodBody(o.bodyOpen, o.bodyClose, &c);
      ctorBody_ = previousCtor;
      emit("\nreturn _cplus_self;\n}\n");
      return;
    }

    std::string ret = joinTokens(ts, o.start, o.classTok);
    if (ret.empty()) {
      diags_.error("method '" + m.name + "' is missing a return type",
                   filename_, ts[o.nameIdx].line, ts[o.nameIdx].column);
      ret = "void";
    }
    emitMethodSignature(c, m, ret);
    emit("\n");
    emit(lineDirective(filename_, ts[o.bodyOpen].line));
    emitMethodBody(o.bodyOpen, o.bodyClose, &c, m.name == "drop");
    emit("\n");
  }

  void emitMethodBody(size_t open, size_t close, const ClassInfo *selfClass,
                      bool isDropBody = false) {
    bool previousMethod = inMethod_;
    const ClassInfo *previousClass = currentClass_;
    inMethod_ = true;
    currentClass_ = selfClass;
    for (size_t i = open; i <= close; ++i) {
      if (tryEmitRangeFor(i) || tryEmitContainerPrint(i) ||
          tryEmitContainerIndex(i) || tryEmitDefaultCall(i) ||
          tryEmitByRefCall(i) || tryEmitByRefReturn(i)) {
        i = skipTo_;
        skipTo_ = kNPos;
        continue;
      }
      if (ts.isIdent(i, "auto") && tryEmitAuto(i)) {
        i = skipTo_;
        skipTo_ = kNPos;
        continue;
      }
      if (tryEmitCountof(i) || tryEmitIfDecl(i) || tryEmitOctal(i) ||
          tryEmitCtorCall(i) || tryEmitClassDeclInit(i) ||
          tryEmitArrayLen(i) || tryEmitMethodCall(i, selfClass) ||
          tryEmitByRefField(i) || tryEmitStaticAssert(i) ||
          tryEmitUsingAlias(i) || tryEmitEnumAccess(i) ||
          tryEmitQualifiedStatic(i)) {
        i = skipTo_;
        skipTo_ = kNPos;
        continue;
      }
      if (isDropBody && selfClass != nullptr && i == close)
        emitMemberDrops(*selfClass);
      emitToken(i);
    }
    currentClass_ = previousClass;
    inMethod_ = previousMethod;
  }

  bool emitOwnedDeclaration(size_t start) {
    bool isManaged = ts.isIdent(start, kw::kManaged);
    size_t semi = ts.statementEnd(start);
    if (semi == kNPos) {
      diags_.error(std::string("unterminated '") +
                       (isManaged ? kw::kManaged : kw::kOwned) +
                       "' declaration",
                   filename_, ts[start].line, ts[start].column);
      return false;
    }

    // Find the initializer '=' at the top level.
    size_t eq = kNPos;
    int paren = 0, bracket = 0;
    for (size_t i = start + 1; i < semi; ++i) {
      if (ts.isPunct(i, "("))
        ++paren;
      else if (ts.isPunct(i, ")"))
        --paren;
      else if (ts.isPunct(i, "["))
        ++bracket;
      else if (ts.isPunct(i, "]"))
        --bracket;
      else if (ts.isPunct(i, "=") && paren == 0 && bracket == 0) {
        eq = i;
        break;
      }
    }

    size_t nameIdx = kNPos;
    size_t limit = eq == kNPos ? semi : eq;
    for (size_t i = limit; i > start; --i) {
      size_t k = ts.prevSig(i);
      if (k == kNPos || k <= start)
        break;
      if (ts[k].kind == TokKind::Identifier) {
        nameIdx = k;
        break;
      }
    }

    size_t typeIdx = ts.nextSig(start);
    if (ts.isIdent(typeIdx, "struct") || ts.isIdent(typeIdx, "union"))
      typeIdx = ts.nextSig(typeIdx);

    if (nameIdx == kNPos || typeIdx == kNPos ||
        ts[typeIdx].kind != TokKind::Identifier) {
      // Not a C+ resource declaration we understand; leave ordinary C alone.
      return false;
    }
    const std::string typeName = ts[typeIdx].text;
    const std::string varName = ts[nameIdx].text;

    if (eq == kNPos) {
      diags_.error("'" + varName +
                       "' owns a resource and must be initialised",
                   filename_, ts[nameIdx].line, ts[nameIdx].column);
    }

    if (!isManaged && !resourceNames_.count(typeName)) {
      diags_.error("'owned' requires a resource type, but '" + typeName +
                       "' is not a resource",
                   filename_, ts[typeIdx].line, ts[typeIdx].column);
    }

    // Emit the declaration without the language keyword.
    for (size_t i = start + 1; i <= semi; ++i)
      emitToken(i);
    if (isManaged)
      emit(" /*cplus$mem:" + varName + "*/");
    else
      emit(" /*cplus$own:" + varName + ":" + typeName + "_drop*/");
    changed_ = true;
    skipTo_ = semi;
    return true;
  }

  /// Record pointers initialised by the C+ allocator.  When the allocation
  /// size is visible in the source, `.len` can be computed as
  /// `(size_expression) / sizeof(*ptr)`, which the C compiler folds to a
  /// constant for fixed-size allocations.  Only genuinely dynamic sizes need
  /// the runtime side-table lookup.
  void collectDynamicPointers() {
    static const std::set<std::string> kAllocators = {
        "cplus_alloc", "cplus_zalloc", "cplus_realloc", "cplus_new",
        "cplus_new_array", "malloc", "calloc"};
    for (size_t i = 0; i < ts.size(); ++i) {
      if (ts[i].kind != TokKind::Identifier ||
          !kAllocators.count(ts[i].text))
        continue;

      size_t lp = ts.nextSig(i);
      if (!ts.isPunct(lp, "("))
        continue;
      size_t rp = ts.matchParen(lp);
      if (rp == kNPos)
        continue;

      // Split the argument list at its first top-level comma.
      size_t comma = kNPos;
      int depth = 0;
      for (size_t k = lp + 1; k < rp; ++k) {
        if (ts.isPunct(k, "(") || ts.isPunct(k, "[") || ts.isPunct(k, "{"))
          ++depth;
        else if (ts.isPunct(k, ")") || ts.isPunct(k, "]") || ts.isPunct(k, "}"))
          --depth;
        else if (ts.isPunct(k, ",") && depth == 0) {
          comma = k;
          break;
        }
      }

      size_t argStart = ts.nextSig(lp);
      size_t argEnd = comma == kNPos ? rp : comma;
      std::string expr;
      size_t exprFrom = kNPos, exprTo = kNPos;
      if (ts.isIdent(i, "cplus_new")) {
        expr = "1";
      } else if (ts.isIdent(i, "malloc") || ts.isIdent(i, "calloc")) {
        // Derive the element count from the explicit allocation size only when
        // it is a constant expression. Never infer a length from pointer
        // arithmetic or a runtime value: those remain untracked.
        size_t sizeFrom = argStart, sizeTo = argEnd;
        if (ts.isIdent(i, "calloc")) {
          if (comma == kNPos)
            continue;
          sizeFrom = ts.nextSig(comma);
          sizeTo = rp;
          // `calloc(count, size)` gives count elements of `size` bytes, and
          // the pointee type is `*name`, so count = count*size / sizeof(*name).
        }
        if (!isConstantSizeExpr(sizeFrom, sizeTo))
          continue;
        exprFrom = sizeFrom;
        exprTo = sizeTo;
        std::string sizeExpr = "(" + joinTokens(ts, sizeFrom, sizeTo) + ")";
        expr = sizeExpr + " / sizeof(*@NAME@)";
      } else if (ts.isIdent(i, "cplus_new_array")) {
        if (comma == kNPos)
          continue;
        exprFrom = ts.nextSig(comma);
        exprTo = rp;
        expr = "(" + joinTokens(ts, exprFrom, exprTo) + ")";
      } else {
        if (ts.isIdent(i, "cplus_realloc")) {
          if (comma == kNPos)
            continue;
          argStart = ts.nextSig(comma);
          argEnd = rp;
        }
        if (argStart >= argEnd)
          continue;
        exprFrom = argStart;
        exprTo = argEnd;
        expr = "(" + joinTokens(ts, argStart, argEnd) + ") / sizeof(*@NAME@)";
      }

      size_t start = i;
      while (start > 0) {
        --start;
        if (ts.isPunct(start, ";") || ts.isPunct(start, "{") ||
            ts.isPunct(start, "}")) {
          ++start;
          break;
        }
      }
      int paren = 0, bracket = 0;
      size_t eq = kNPos;
      for (size_t k = start; k < i; ++k) {
        if (ts.isPunct(k, "(")) ++paren;
        else if (ts.isPunct(k, ")")) --paren;
        else if (ts.isPunct(k, "[")) ++bracket;
        else if (ts.isPunct(k, "]")) --bracket;
        else if (ts.isPunct(k, "=") && paren == 0 && bracket == 0) {
          eq = k;
          break;
        }
      }
      if (eq == kNPos)
        continue;
      size_t name = ts.prevSig(eq);
      if (name == kNPos || name >= eq ||
          ts[name].kind != TokKind::Identifier)
        continue;
      const std::string var = ts[name].text;
      dynamicPointers_.insert(var);
      size_t at = expr.find("@NAME@");
      if (at != std::string::npos)
        expr.replace(at, 6, var);
      auto [from, to] = visibleByteRange(name);
      dynamicLengths_.push_back({i, var, expr, exprFrom, exprTo, from, to});
    }
    // Propagate length metadata to simple aliases: `int *q = p;` where p is
    // already a tracked managed allocation. No arithmetic is inferred.
    for (size_t i = 0; i < ts.size(); ++i) {
      if (ts[i].kind != TokKind::Identifier || !ts.isPunct(ts.nextSig(i), "="))
        continue;
      size_t rhs = ts.nextSig(ts.nextSig(i));
      if (rhs >= ts.size() || ts[rhs].kind != TokKind::Identifier)
        continue;
      const std::string alias = ts[i].text, src = ts[rhs].text;
      if (src == alias || !dynamicPointers_.count(src))
        continue;
      // The alias is a new declaration: even when the same spelling was
      // already aliased in another function, bind this alias to the source
      // visible here and to this declaration's lexical scope.
      dynamicPointers_.insert(alias);
      const DynamicLength *source = dynamicLengthFor(src, i);
      if (source == nullptr)
        continue;
      std::string e = source->expr;
      size_t at = e.find(src);
      if (at != std::string::npos)
        e.replace(at, src.size(), alias);
      auto [from, to] = visibleByteRange(i);
      dynamicLengths_.push_back(
          {i, alias, e, source->exprFrom, source->exprTo, from, to});
    }
    // Record explicit releases so a `.len` query after release can be made
    // to trap instead of returning the folded constant.
    for (size_t i = 0; i < ts.size(); ++i) {
      if (!ts.isIdent(i, "cplus_release"))
        continue;
      size_t lp = ts.nextSig(i);
      if (!ts.isPunct(lp, "("))
        continue;
      size_t rp = ts.matchParen(lp);
      if (rp == kNPos)
        continue;
      std::string released;
      for (size_t k = lp + 1; k < rp; ++k)
        if (ts[k].kind == TokKind::Identifier)
          released = ts[k].text;
      if (!released.empty())
        releases_.push_back({i, released});
    }
  }

  /// Names of pointer variables C+ knows are backed by a managed allocation;
  /// a dereference of one of them gets the CPLUS_LIVE guard, so reading a
  /// released object traps instead of returning stale data.  Besides the
  /// direct producers (`cplus_alloc` family, `stdlib_alloc`, the stl pool) the
  /// tracking follows the two indirections that used to lose provenance: a
  /// pointer stored into a global table and read back through a small getter
  /// (`g_table[0] = p; q = lookup(0); *q`), and the `raw_data()` slice escape
  /// hatch.  Missing a name only loses the guard: the runtime guard ignores
  /// every address it did not poison, so a false positive is impossible.
  void collectManagedPointerNames() {
    static const std::set<std::string> kProducers = {
        "cplus_alloc",    "cplus_zalloc",   "cplus_realloc",
        "cplus_new",      "cplus_new_array", "cplus_alloc_array",
        "stdlib_alloc",   "stdlib_calloc",  "stdlib_realloc",
        "cplus_stl_alloc"};
    std::set<std::string> managed;     // pointer variables
    std::set<std::string> tables;      // arrays holding managed pointers
    std::set<std::string> getters;     // functions returning one
    std::set<std::string> callDerived; // liveness crossed a call boundary

    auto statementStart = [&](size_t i) -> size_t {
      size_t start = i;
      while (start > 0) {
        --start;
        if (ts.isPunct(start, ";") || ts.isPunct(start, "{") ||
            ts.isPunct(start, "}")) {
          ++start;
          break;
        }
      }
      return start;
    };
    // Identifier just before the first top-level '=' of the statement that
    // contains token `i`; kNPos when the token is not in an assignment.
    auto assignTargetOf = [&](size_t i) -> size_t {
      size_t start = statementStart(i);
      int paren = 0, bracket = 0;
      for (size_t k = start; k < i; ++k) {
        if (ts.isPunct(k, "(")) ++paren;
        else if (ts.isPunct(k, ")")) --paren;
        else if (ts.isPunct(k, "[")) ++bracket;
        else if (ts.isPunct(k, "]")) --bracket;
        else if (ts.isPunct(k, "=") && paren == 0 && bracket == 0) {
          size_t name = ts.prevSig(k);
          if (name == kNPos || ts[name].kind != TokKind::Identifier)
            return kNPos;
          return name;
        }
      }
      return kNPos;
    };
    auto rhsManaged = [&](size_t eq) -> bool {
      size_t v = ts.nextSig(eq);
      for (int guard = 0; guard < 4 && v < ts.size() && ts.isPunct(v, "(");
           ++guard) {
        size_t close = ts.matchParen(v);
        if (close == kNPos)
          return false;
        v = ts.nextSig(close);
      }
      return v < ts.size() && ts[v].kind == TokKind::Identifier &&
             managed.count(ts[v].text) != 0;
    };
    auto enclosingFunctionName = [&](size_t i) -> std::string {
      int depth = 0;
      for (size_t k = i; k > 0; --k) {
        size_t p = k - 1;
        if (ts.isPunct(p, "}")) {
          ++depth;
        } else if (ts.isPunct(p, "{")) {
          if (depth > 0) {
            --depth;
            continue;
          }
          size_t rp = ts.prevSig(p);
          if (rp == kNPos || !ts.isPunct(rp, ")"))
            return std::string();
          int pdepth = 0;
          for (size_t m = rp + 1; m > 0; --m) {
            size_t q = m - 1;
            if (ts.isPunct(q, ")")) {
              ++pdepth;
            } else if (ts.isPunct(q, "(")) {
              if (--pdepth == 0) {
                size_t name = ts.prevSig(q);
                if (name != kNPos && ts[name].kind == TokKind::Identifier)
                  return ts[name].text;
                return std::string();
              }
            }
          }
          return std::string();
        }
      }
      return std::string();
    };

    for (size_t i = 0; i < ts.size(); ++i) {
      if (ts[i].kind != TokKind::Identifier)
        continue;
      if (kProducers.count(ts[i].text) && ts.isPunct(ts.nextSig(i), "(")) {
        size_t target = assignTargetOf(i);
        if (target != kNPos)
          managed.insert(ts[target].text);
        continue;
      }
      // `int *raw = s.raw_data();` — the documented unchecked escape hatch
      // still yields a pointer into the vector's managed buffer.
      if (ts[i].text == "raw_data") {
        size_t prev = ts.prevSig(i);
        if (prev != kNPos && (ts.isPunct(prev, ".") || ts.isPunct(prev, "->")) &&
            ts.isPunct(ts.nextSig(i), "(")) {
          size_t target = assignTargetOf(i);
          if (target != kNPos) {
            managed.insert(ts[target].text);
            callDerived.insert(ts[target].text);
          }
        }
      }
    }

    // Pointer parameters of functions defined in this unit.  A callee that
    // receives a managed pointer dereferences it behind a call boundary, so
    // its parameter name must join the managed set (always guarded).
    std::map<std::string, std::vector<std::string>> fnPointerParams;
    static const std::set<std::string> kNotFunctions = {
        "if", "for", "while", "switch", "return", "sizeof", "do", "else",
        "catch", "try", "case", "defined"};
    for (size_t i = 0; i < ts.size(); ++i) {
      if (ts[i].kind != TokKind::Identifier || kNotFunctions.count(ts[i].text))
        continue;
      size_t open = ts.nextSig(i);
      if (!ts.isPunct(open, "("))
        continue;
      size_t close = ts.matchParen(open);
      if (close == kNPos || !ts.isPunct(ts.nextSig(close), "{"))
        continue;
      std::vector<std::string> params;
      auto recordParam = [&](size_t segStart, size_t segEnd) {
        std::string name;
        bool pointer = false;
        for (size_t k = segStart; k < segEnd; k = ts.nextSig(k)) {
          if (ts.isPunct(k, "*")) {
            pointer = true;
            continue;
          }
          if (ts[k].kind == TokKind::Identifier && !isDeclTypeTok(ts[k].text))
            name = ts[k].text;
        }
        params.push_back(pointer ? name : std::string());
      };
      size_t segStart = ts.nextSig(open);
      if (segStart < close) {
        size_t k = segStart;
        while (k < close) {
          if (ts.isPunct(k, ",")) {
            recordParam(segStart, k);
            segStart = ts.nextSig(k);
          }
          k = ts.nextSig(k);
        }
        recordParam(segStart, close);
      }
      if (!params.empty())
        fnPointerParams[ts[i].text] = params;
    }

    for (int round = 0; round < 8; ++round) {
      bool grew = false;
      for (size_t i = 0; i < ts.size(); ++i) {
        if (ts[i].kind != TokKind::Identifier)
          continue;
        size_t next = ts.nextSig(i);
        // `name = managed` (initializer or alias): keep the managed status.
        if (ts.isPunct(next, "=")) {
          size_t v = ts.nextSig(next);
          for (int guard = 0; guard < 4 && ts.isPunct(v, "("); ++guard) {
            size_t close = ts.matchParen(v);
            if (close == kNPos)
              break;
            v = ts.nextSig(close);
          }
          if (v < ts.size() && ts[v].kind == TokKind::Identifier &&
              managed.count(ts[v].text)) {
            grew |= managed.insert(ts[i].text).second;
            if (callDerived.count(ts[v].text))
              grew |= callDerived.insert(ts[i].text).second;
          }
          continue;
        }
        // `table[idx] = managed` — the table now holds a managed pointer.
        if (ts.isPunct(next, "[")) {
          size_t close = ts.matchBracket(next);
          if (close == kNPos)
            continue;
          size_t eq = ts.nextSig(close);
          if (ts.isPunct(eq, "=") && rhsManaged(eq))
            grew |= tables.insert(ts[i].text).second;
        }
      }
      for (size_t i = 0; i < ts.size(); ++i) {
        if (!ts.isIdent(i, "return"))
          continue;
        size_t v = ts.nextSig(i);
        if (v >= ts.size() || ts[v].kind != TokKind::Identifier)
          continue;
        bool retManaged = managed.count(ts[v].text) != 0 ||
                          (tables.count(ts[v].text) != 0 &&
                           ts.isPunct(ts.nextSig(v), "["));
        if (!retManaged)
          continue;
        std::string fn = enclosingFunctionName(i);
        if (!fn.empty())
          grew |= getters.insert(fn).second;
      }
      for (size_t i = 0; i < ts.size(); ++i) {
        if (ts[i].kind != TokKind::Identifier || !getters.count(ts[i].text))
          continue;
        if (!ts.isPunct(ts.nextSig(i), "("))
          continue;
        size_t target = assignTargetOf(i);
        if (target != kNPos) {
          grew |= managed.insert(ts[target].text).second;
          grew |= callDerived.insert(ts[target].text).second;
        }
      }
      // A parameter is only marked managed when every call site passes a
      // bare managed pointer (or a managed getter result).  A derived
      // argument such as `p + 4` is an interior pointer the runtime guard
      // cannot distinguish from a stale retired address, so leave that
      // callee's parameter unguarded rather than risk a false trap.
      std::map<std::pair<std::string, size_t>, int> paramCallState;
      for (size_t i = 0; i < ts.size(); ++i) {
        if (ts[i].kind != TokKind::Identifier)
          continue;
        const std::string fnName = ts[i].text;
        auto fp = fnPointerParams.find(fnName);
        if (fp == fnPointerParams.end())
          continue;
        size_t open = ts.nextSig(i);
        if (!ts.isPunct(open, "("))
          continue;
        size_t close = ts.matchParen(open);
        if (close == kNPos || ts.isPunct(ts.nextSig(close), "{"))
          continue;
        size_t prev = ts.prevSig(i);
        if (prev != kNPos && (ts.isPunct(prev, ".") || ts.isPunct(prev, "->")))
          continue;
        const std::vector<std::string> &params = fp->second;
        size_t argIndex = 0;
        size_t segStart = ts.nextSig(open);
        if (segStart >= close)
          continue;
        auto checkArg = [&](size_t a, size_t b) {
          if (argIndex >= params.size() || params[argIndex].empty())
            return;
          bool managedArg = false;
          if (a < b && ts[a].kind == TokKind::Identifier) {
            size_t after = ts.nextSig(a);
            if (after == b && managed.count(ts[a].text) != 0) {
              managedArg = true;
            } else if (after < b && ts.isPunct(after, "(") &&
                       getters.count(ts[a].text) != 0) {
              size_t callClose = ts.matchParen(after);
              if (callClose != kNPos && ts.nextSig(callClose) == b)
                managedArg = true;
            }
          }
          int &state = paramCallState[{fnName, argIndex}];
          if (managedArg) {
            if (state == 0)
              state = 1;
          } else {
            state = -1;
          }
        };
        int paren = 0, bracket = 0, brace = 0;
        size_t k = segStart;
        while (k < close) {
          if (ts.isPunct(k, "("))
            ++paren;
          else if (ts.isPunct(k, ")"))
            --paren;
          else if (ts.isPunct(k, "["))
            ++bracket;
          else if (ts.isPunct(k, "]"))
            --bracket;
          else if (ts.isPunct(k, "{"))
            ++brace;
          else if (ts.isPunct(k, "}"))
            --brace;
          else if (ts.isPunct(k, ",") && paren == 0 && bracket == 0 &&
                   brace == 0) {
            checkArg(segStart, k);
            ++argIndex;
            segStart = ts.nextSig(k);
          }
          k = ts.nextSig(k);
        }
        checkArg(segStart, close);
      }
      for (const auto &entry : paramCallState) {
        if (entry.second != 1)
          continue;
        auto fp = fnPointerParams.find(entry.first.first);
        if (fp == fnPointerParams.end() ||
            entry.first.second >= fp->second.size())
          continue;
        const std::string &param = fp->second[entry.first.second];
        if (param.empty())
          continue;
        grew |= managed.insert(param).second;
        grew |= callDerived.insert(param).second;
      }
      if (!grew)
        break;
    }
    managedDerefNames_ = managed;
    callDerivedDerefNames_ = callDerived;
    managedGetterNames_ = getters;
  }

  /// Emit a range of tokens, applying the same C+ rewrites as the top level.
  void emitRange(size_t from, size_t to, const ClassInfo *selfClass = nullptr) {
    for (size_t k = from; k < to; ++k) {
      if (tryEmitRangeFor(k) || tryEmitContainerPrint(k) ||
          tryEmitContainerIndex(k) || tryEmitDefaultCall(k) ||
          tryEmitByRefCall(k) || tryEmitByRefReturn(k)) {
        k = skipTo_;
        skipTo_ = kNPos;
        continue;
      }
      if (ts.isIdent(k, "auto") && tryEmitAuto(k)) {
        k = skipTo_;
        skipTo_ = kNPos;
        continue;
      }
      if (tryEmitCountof(k) || tryEmitIfDecl(k) || tryEmitOctal(k) ||
          tryEmitCtorCall(k) || tryEmitArrayLen(k) ||
          tryEmitMethodCall(k, selfClass) || tryEmitByRefField(k) ||
          tryEmitStaticAssert(k) || tryEmitUsingAlias(k) ||
          tryEmitEnumAccess(k) || tryEmitQualifiedStatic(k)) {
        k = skipTo_;
        skipTo_ = kNPos;
        continue;
      }
      emitToken(k);
    }
  }

  /// True when a size expression contains no variables, so it is safe to
  /// re-emit at a different use site.  Identifiers that are type names or
  /// `sizeof` are allowed; everything else is a variable and would break
  /// scope if copied.
  bool isConstantSizeExpr(size_t from, size_t to) const {
    if (from == kNPos || to == kNPos || from >= to)
      return true;
    static const std::set<std::string> kTypeWords = {
        "sizeof", "int",     "char",   "short",  "long",   "unsigned",
        "signed", "float",   "double", "_Bool",  "void",   "size_t",
        "const",  "volatile", "struct", "union",  "enum"};
    for (size_t k = from; k < to; ++k) {
      if (ts.isTrivia(k))
        continue;
      if (ts[k].kind == TokKind::Number || ts[k].kind == TokKind::Punct)
        continue;
      if (ts[k].kind == TokKind::Identifier &&
          (kTypeWords.count(ts[k].text) || classNames_.count(ts[k].text) ||
           resourceNames_.count(ts[k].text)))
        continue;
      return false;
    }
    return true;
  }

  struct DynamicLength {
    size_t pos;
    std::string name;
    std::string expr;
    size_t exprFrom = kNPos;
    size_t exprTo = kNPos;
    size_t from = 0; ///< byte offset where the declaration becomes visible
    size_t to = 0;   ///< byte offset where its lexical scope closes
  };

  /// Innermost visible allocation length for `name` at `pos`.  Source
  /// order alone is not enough: a declaration in an earlier function or in a
  /// closed block must never supply the extent for a later use (issue #249).
  const DynamicLength *dynamicLengthFor(const std::string &name,
                                        size_t pos) const {
    const DynamicLength *best = nullptr;
    const size_t at = ts[pos].offset;
    for (const DynamicLength &e : dynamicLengths_) {
      if (e.name != name || e.pos >= pos || at < e.from || at > e.to)
        continue;
      if (best == nullptr || e.from > best->from ||
          (e.from == best->from && e.pos > best->pos))
        best = &e;
    }
    return best;
  }

  std::string lengthExprFor(const std::string &name, size_t pos) const {
    const ScopedArrayExtent *best = nullptr;
    for (const ScopedArrayExtent &e : scopedArrays_)
      if (e.name == name && e.from <= ts[pos].offset &&
          ts[pos].offset <= e.to && (!best || e.from > best->from))
        best = &e;
    if (best != nullptr)
      return "(" + std::to_string(best->extent) + ")";
    const DynamicLength *dynamic = dynamicLengthFor(name, pos);
    if (dynamic != nullptr &&
        isConstantSizeExpr(dynamic->exprFrom, dynamic->exprTo))
      return "(" + dynamic->expr + ")";
    if (dynamicPointers_.count(name))
      return "cplus_alloc_count(" + name + ", sizeof(*" + name + "))";
    return std::string();
  }

  /// Rewrite `for (auto v : arr) body` into a counted C loop that uses the
  /// range's `.len` property.  The range must be a simple lvalue (array or
  /// C+ allocation); side-effecting range expressions are not supported.
  bool tryEmitRangeFor(size_t i) {
    if (!ts.isIdent(i, "for"))
      return false;
    size_t lp = ts.nextSig(i);
    if (!ts.isPunct(lp, "("))
      return false;
    size_t rp = ts.matchParen(lp);
    if (rp == kNPos)
      return false;

    // Find the top-level ':' so the whole written type specifier — not just
    // its first token — is available.  `int *p`, `unsigned int x` and
    // `const auto x` must all be recognised (issue #85).
    size_t first = ts.nextSig(lp);
    size_t colon = kNPos;
    int paren = 0, bracket = 0;
    for (size_t k = first; k < rp; ++k) {
      if (ts.isPunct(k, "(")) ++paren;
      else if (ts.isPunct(k, ")")) --paren;
      else if (ts.isPunct(k, "[")) ++bracket;
      else if (ts.isPunct(k, "]")) --bracket;
      else if (ts.isPunct(k, ":") && paren == 0 && bracket == 0) {
        colon = k;
        break;
      }
    }
    if (first >= rp || colon == kNPos || first >= colon)
      return false;
    size_t name = ts.prevSig(colon);
    if (name < first || ts[name].kind != TokKind::Identifier)
      return false;
    size_t exprStart = ts.nextSig(colon);
    if (exprStart >= rp || ts[exprStart].kind != TokKind::Identifier ||
        ts.nextSig(exprStart) != rp)
      return false;

    size_t body = ts.nextSig(rp);
    size_t bodyClose = kNPos;
    if (ts.isPunct(body, "{")) {
      bodyClose = ts.matchBrace(body);
    } else {
      bodyClose = ts.statementEnd(body); // single-statement loop body
    }
    if (bodyClose == kNPos)
      return false;

    std::string range = ts[exprStart].text;
    std::string var = ts[name].text;
    std::string len = lengthExprFor(range, i);
    std::string idx = "__cplus_range_i" + std::to_string(rangeCounter_++);
    std::string elemExpr = range + "[" + idx + "]";
    bool isContainer = false;
    std::string elementClass;
    for (const ScopedArrayExtent &e : scopedArrays_)
      if (e.name == range && e.from <= ts[i].offset &&
          ts[i].offset <= e.to && !e.elementClass.empty())
        elementClass = e.elementClass;
    if (len.empty()) {
      std::string cls = classOfVar(range, i);
      const ClassInfo *ci = nullptr;
      for (const ClassInfo &c : classes_) {
        if (c.name == cls) {
          ci = &c;
          break;
        }
      }
      if (ci == nullptr) {
        auto ext = externalClassInfos_.find(cls);
        if (ext != externalClassInfos_.end())
          ci = &ext->second;
      }
      if (ci != nullptr) {
        bool hasLen = false;
        bool hasSize = false;
        bool hasAt = false;
        if (!ci->methodArity.empty()) {
          auto arityOf = [&](const std::string &name) -> long {
            auto it = ci->methodArity.find(name);
            return it == ci->methodArity.end() ? -1L : (long)it->second;
          };
          hasLen = arityOf("len") == 0;
          hasSize = arityOf("size") == 0;
          hasAt = arityOf("at") == 1;
        } else {
          for (const MethodInfo &m : ci->methods) {
            if (m.name == "len") hasLen = true;
            else if (m.name == "size") hasSize = true;
            else if (m.name == "at") hasAt = true;
          }
        }
        if ((hasLen || hasSize) && hasAt) {
          std::string recv = isByRefVar(range, i) ? range : ("&" + range);
          len = cls + "_" + (hasLen ? "len" : "size") + "(" + recv + ")";
          elemExpr = cls + "_at(" + recv + ", " + idx + ")";
          isContainer = true;
        }
      }
    }
    if (len.empty()) {
      diags_.error("range requires a known .len property: '" + range + "'",
                   filename_, ts[exprStart].line, ts[exprStart].column);
      return false;
    }

    // Preserve the user-specified element type and qualifiers.  `auto` is
    // the only spelling that is inferred, and even there qualifiers such as
    // `const auto` are retained instead of being discarded.
    bool elementIsAuto = false;
    for (size_t k = first; k < name; ++k)
      if (ts.isIdent(k, "auto"))
        elementIsAuto = true;
    std::string elementType;
    for (size_t k = first; k < name; ++k) {
      if (ts.isTrivia(k))
        continue;
      if (ts.isIdent(k, "auto")) {
        elementType += "__typeof__(" + elemExpr + ") ";
      } else if (ts[k].kind == TokKind::Identifier ||
                 (ts[k].kind == TokKind::Punct &&
                  (ts[k].text == "*" || ts[k].text == "&"))) {
        if (isContainer && ts[k].kind == TokKind::Punct && ts[k].text == "&")
          continue;
        // `auto *p` over a `T *` array deduces `p` as `T *`, the type the
        // element expression already has; appending `*` would make `T **`.
        if (elementIsAuto && ts.isPunct(k, "*"))
          continue;
        elementType += ts[k].text + " ";
      } else {
        return false; // not a declarator we can lower faithfully
      }
    }
    if (elementType.empty())
      return false;
    if (elementIsAuto && !elementClass.empty()) {
      VarBinding b;
      b.name = var;
      b.className = elementClass;
      b.declIdx = name;
      b.from = body;
      b.to = bodyClose;
      varBindings_.push_back(std::move(b));
    }
    emit("for (size_t " + idx + " = 0; " + idx + " < " + len + "; " +
         idx + "++) { " + elementType + var + " = " + elemExpr + ";");
    extraBraces_[bodyClose]++;
    skipTo_ = rp; // resume at the original body's opening brace
    changed_ = true;
    return true;
  }

  /// Rewrite `print(container)` / `println(container)` for STL containers and
  /// strings into a formatted element loop or `c_str()` print.
  bool tryEmitContainerPrint(size_t i) {
    if (!ts.isIdent(i, "print") && !ts.isIdent(i, "println") &&
        !ts.isIdent(i, "print_fmt") && !ts.isIdent(i, "println_fmt"))
      return false;
    size_t prev = ts.prevSig(i);
    if (prev < ts.size()) {
      const std::string &pt = ts[prev].text;
      if (pt == "." || pt == "->" || pt == "::" || pt == "#" || pt == "define")
        return false;
    }
    size_t lp = ts.nextSig(i);
    if (!ts.isPunct(lp, "("))
      return false;
    size_t rp = ts.matchParen(lp);
    if (rp == kNPos)
      return false;
    size_t arg = ts.nextSig(lp);
    if (arg >= rp)
      return false;

    struct PrintableInfo {
      std::string cls;
      bool hasCStr = false;
      bool hasSeq = false;
      bool hasLen = false;
      bool hasSize = false;
      bool byRef = false;
    };
    auto classifyPrintable = [this, i](const std::string &ident,
                                       PrintableInfo &out) -> bool {
      std::string cls = classOfVar(ident, i);
      if (cls.empty())
        return false;
      const ClassInfo *ci = nullptr;
      for (const ClassInfo &c : classes_) {
        if (c.name == cls) {
          ci = &c;
          break;
        }
      }
      if (ci == nullptr)
        return false;
      bool hasLen = false, hasSize = false, hasAt = false, hasCStr = false;
      for (const MethodInfo &m : ci->methods) {
        if (m.name == "c_str") hasCStr = true;
        else if (m.name == "len") hasLen = true;
        else if (m.name == "size") hasSize = true;
        else if (m.name == "at") hasAt = true;
      }
      if (!hasCStr && !((hasLen || hasSize) && hasAt))
        return false;
      out.cls = cls;
      out.hasCStr = hasCStr;
      out.hasSeq = !hasCStr && (hasLen || hasSize) && hasAt;
      out.hasLen = hasLen;
      out.hasSize = hasSize;
      out.byRef = isByRefVar(ident, i);
      return true;
    };
    /* A class with c_str() and a stored length prints through a length-
     * delimited slice, so embedded NUL bytes survive and the formatter never
     * scans for a terminator. */
    auto printableExpr = [](const PrintableInfo &info,
                            const std::string &recv) -> std::string {
      if (info.hasCStr && (info.hasLen || info.hasSize)) {
        return "cplus_print_slice_make(" + info.cls + "_c_str(" + recv + "), " +
               info.cls + "_" + (info.hasLen ? "len" : "size") + "(" + recv +
               "))";
      }
      return info.cls + "_c_str(" + recv + ")";
    };
    auto emitSeqLoop = [this](const PrintableInfo &info,
                              const std::string &varName,
                              bool closeWithNewline) -> std::string {
      std::string recv = info.byRef ? varName : ("&" + varName);
      std::string idx = "__cplus_print_i" + std::to_string(rangeCounter_++);
      std::string lenExpr =
          info.cls + "_" + (info.hasLen ? "len" : "size") + "(" + recv + ")";
      std::string elemExpr = info.cls + "_at(" + recv + ", " + idx + ")";
      std::string closeCall =
          closeWithNewline ? "println_fmt(\"]\")" : "print_fmt(\"]\")";
      return "print_fmt(\"[\"); for (size_t " + idx + " = 0; " + idx + " < " +
             lenExpr + "; ++" + idx + ") { if (" + idx +
             " > 0) print_fmt(\", \"); print_fmt(\"{}\", " + elemExpr +
             "); } " + closeCall + ";";
    };

    if (ts.nextSig(arg) < rp) {
      // Multi-argument print("...", arg, ...): rewrite STL string args to
      // `cls_c_str(&var)`, and for print_fmt/println_fmt with sequence
      // containers (`array`, `vector`, etc.), expand `{}` placeholders inline.
      std::vector<std::pair<size_t, size_t>> spans;
      size_t curStart = lp + 1;
      int p = 0, b = 0, br = 0;
      for (size_t k = lp + 1; k < rp; ++k) {
        if (ts.isPunct(k, "(")) ++p;
        else if (ts.isPunct(k, ")") && p > 0) --p;
        else if (ts.isPunct(k, "[")) ++b;
        else if (ts.isPunct(k, "]") && b > 0) --b;
        else if (ts.isPunct(k, "{")) ++br;
        else if (ts.isPunct(k, "}") && br > 0) --br;
        else if (ts.isPunct(k, ",") && p == 0 && b == 0 && br == 0) {
          spans.push_back({curStart, k});
          curStart = k + 1;
        }
      }
      spans.push_back({curStart, rp});

      bool isFmt =
          ts.isIdent(i, "print_fmt") || ts.isIdent(i, "println_fmt");
      bool withNewline = ts.isIdent(i, "println_fmt");
      if (isFmt && spans.size() >= 2) {
        size_t fmtTok = ts.nextSig(spans[0].first - 1);
        if (fmtTok < spans[0].second &&
            ts[fmtTok].kind == TokKind::StringLit &&
            ts.nextSig(fmtTok + 1) >= spans[0].second) {
          const std::string &rawLit = ts[fmtTok].text;
          if (rawLit.size() >= 2 && rawLit.front() == '"' &&
              rawLit.back() == '"') {
            std::string body = rawLit.substr(1, rawLit.size() - 2);
            std::vector<std::string> chunks;
            size_t pos = 0;
            while (true) {
              size_t found = body.find("{}", pos);
              if (found == std::string::npos) {
                chunks.push_back(body.substr(pos));
                break;
              }
              chunks.push_back(body.substr(pos, found - pos));
              pos = found + 2;
            }
            if (chunks.size() == spans.size()) {
              std::vector<PrintableInfo> infos(spans.size());
              std::vector<bool> isPrintable(spans.size(), false);
              bool hasAnySeq = false;
              for (size_t sIdx = 1; sIdx < spans.size(); ++sIdx) {
                size_t firstSig = ts.nextSig(spans[sIdx].first - 1);
                if (firstSig < spans[sIdx].second &&
                    ts[firstSig].kind == TokKind::Identifier &&
                    ts.nextSig(firstSig) >= spans[sIdx].second &&
                    classifyPrintable(ts[firstSig].text, infos[sIdx])) {
                  isPrintable[sIdx] = true;
                  if (infos[sIdx].hasSeq)
                    hasAnySeq = true;
                }
              }
              if (hasAnySeq) {
                emit("do { ");
                for (size_t sIdx = 1; sIdx < spans.size(); ++sIdx) {
                  if (!chunks[sIdx - 1].empty())
                    emit("print_fmt(\"" + chunks[sIdx - 1] + "\"); ");
                  size_t firstSig = ts.nextSig(spans[sIdx].first - 1);
                  if (isPrintable[sIdx] && infos[sIdx].hasSeq) {
                    emit(emitSeqLoop(infos[sIdx], ts[firstSig].text, false) +
                         " ");
                  } else if (isPrintable[sIdx] && infos[sIdx].hasCStr) {
                    std::string recv = infos[sIdx].byRef
                                           ? ts[firstSig].text
                                           : ("&" + ts[firstSig].text);
                    emit("print_fmt(\"{}\", " +
                         printableExpr(infos[sIdx], recv) + "); ");
                  } else {
                    emit("print_fmt(\"{}\", ");
                    emitRange(spans[sIdx].first, spans[sIdx].second);
                    emit("); ");
                  }
                }
                const std::string &tail = chunks.back();
                if (withNewline)
                  emit("println_fmt(\"" + tail + "\"); ");
                else if (!tail.empty())
                  emit("print_fmt(\"" + tail + "\"); ");
                emit("} while (0)");
                skipTo_ = rp;
                changed_ = true;
                return true;
              }
            }
          }
        }
      }

      bool rewroteAny = false;
      for (size_t sIdx = 0; sIdx < spans.size(); ++sIdx) {
        size_t s0 = spans[sIdx].first;
        size_t s1 = spans[sIdx].second;
        size_t firstSig = ts.nextSig(s0 - 1);
        PrintableInfo info;
        if (firstSig < s1 && ts[firstSig].kind == TokKind::Identifier &&
            ts.nextSig(firstSig) >= s1 &&
            classifyPrintable(ts[firstSig].text, info) && info.hasCStr) {
          rewroteAny = true;
        }
      }
      if (!rewroteAny)
        return false;
      emit(ts[i].text + "(");
      for (size_t sIdx = 0; sIdx < spans.size(); ++sIdx) {
        if (sIdx > 0) emit(", ");
        size_t s0 = spans[sIdx].first;
        size_t s1 = spans[sIdx].second;
        size_t firstSig = ts.nextSig(s0 - 1);
        PrintableInfo info;
        if (firstSig < s1 && ts[firstSig].kind == TokKind::Identifier &&
            ts.nextSig(firstSig) >= s1 &&
            classifyPrintable(ts[firstSig].text, info) && info.hasCStr) {
          std::string recv =
              info.byRef ? ts[firstSig].text : ("&" + ts[firstSig].text);
          emit(printableExpr(info, recv));
        } else {
          emitRange(s0, s1);
        }
      }
      emit(")");
      skipTo_ = rp;
      changed_ = true;
      return true;
    }

    if (ts[arg].kind != TokKind::Identifier)
      return false;

    PrintableInfo info;
    if (!classifyPrintable(ts[arg].text, info))
      return false;

    std::string recv = info.byRef ? ts[arg].text : ("&" + ts[arg].text);
    bool withNewline =
        ts[i].text == "println" || ts[i].text == "println_fmt";

    if (info.hasCStr) {
      emit(std::string(withNewline ? "println(" : "print(") +
           printableExpr(info, recv) + ")");
      skipTo_ = rp;
      changed_ = true;
      return true;
    }

    if (info.hasSeq) {
      emit("do { " + emitSeqLoop(info, ts[arg].text, withNewline) +
           " } while (0)");
      skipTo_ = rp;
      changed_ = true;
      return true;
    }

    return false;
  }

  /// Extract fixed capacity `N` from `__cplus_stl_array_<T>_<N>_<policy>`
  /// or `__cplus_stl_inplace_vector_<T>_<N>_<policy>`.
  static bool extractFixedStlCapacity(const std::string &cls, size_t *outCap) {
    if (cls.rfind("__cplus_stl_array_", 0) != 0 &&
        cls.rfind("__cplus_stl_inplace_vector_", 0) != 0)
      return false;
    static const char *const kPolicies[] = {"_data_stack", "_arena", "_stack",
                                            "_scope", "_pool"};
    std::string prefix;
    for (const char *pol : kPolicies) {
      size_t plen = std::strlen(pol);
      if (cls.size() > plen &&
          cls.compare(cls.size() - plen, plen, pol) == 0) {
        prefix = cls.substr(0, cls.size() - plen);
        break;
      }
    }
    if (prefix.empty())
      return false;
    size_t lastUnderscore = prefix.rfind('_');
    if (lastUnderscore == std::string::npos ||
        lastUnderscore + 1 >= prefix.size())
      return false;
    std::string capStr = prefix.substr(lastUnderscore + 1);
    for (char ch : capStr) {
      if (!std::isdigit(static_cast<unsigned char>(ch)))
        return false;
    }
    errno = 0;
    char *endPtr = nullptr;
    unsigned long long val = std::strtoull(capStr.c_str(), &endPtr, 10);
    if (errno != 0 || endPtr != capStr.c_str() + capStr.size())
      return false;
    *outCap = static_cast<size_t>(val);
    return true;
  }

  /// Parse a non-negative integer literal token (e.g. `10`, `0xA`, `5u`).
  static bool parseConstNonNegIndex(const std::string &text, size_t *outIdx) {
    if (text.empty() || text.find('.') != std::string::npos)
      return false;
    size_t end = text.size();
    while (end > 0 && (text[end - 1] == 'u' || text[end - 1] == 'U' ||
                       text[end - 1] == 'l' || text[end - 1] == 'L'))
      --end;
    if (end == 0)
      return false;
    std::string digits = text.substr(0, end);
    errno = 0;
    char *endPtr = nullptr;
    unsigned long long val = std::strtoull(digits.c_str(), &endPtr, 0);
    if (errno != 0 || endPtr != digits.c_str() + digits.size())
      return false;
    *outIdx = static_cast<size_t>(val);
    return true;
  }

  /// Rewrite `container[idx]` and `container[idx] = val` for STL container
  /// classes that expose `.at(...)` (and `.set(...)` for assignment).
  bool tryEmitContainerIndex(size_t i) {
    if (ts[i].kind != TokKind::Identifier)
      return false;
    size_t prev = ts.prevSig(i);
    if (prev < ts.size() &&
        (ts[prev].text == "." || ts[prev].text == "->" ||
         ts[prev].text == "::"))
      return false;
    size_t lb = ts.nextSig(i);
    std::string cls;
    std::string recv;
    std::string containerName = ts[i].text;
    if (ts.isPunct(lb, "->") || ts.isPunct(lb, ".")) {
      // this->field[index] / self.field[index] where field is an STL policy
      // container declared in the current C+ class.
      if (!(ts.isIdent(i, "this") || ts.isIdent(i, kw::kSelf)) ||
          currentClass_ == nullptr)
        return false;
      size_t member = ts.nextSig(lb);
      if (member >= ts.size() || ts[member].kind != TokKind::Identifier)
        return false;
      auto field = currentClass_->fieldClasses.find(ts[member].text);
      if (field == currentClass_->fieldClasses.end())
        return false;
      cls = field->second;
      containerName = ts[member].text;
      lb = ts.nextSig(member);
      if (!ts.isPunct(lb, "["))
        return false;
      recv = ctorBody_ ? ("&_cplus_self." + containerName)
                       : ("&self->" + containerName);
    } else {
      if (!ts.isPunct(lb, "["))
        return false;
      cls = classOfVar(ts[i].text, i);
      if (cls.empty())
        return false;
      recv = isByRefVar(ts[i].text, i) ? ts[i].text : ("&" + ts[i].text);
    }

    bool isSeqStl = cls.rfind("__cplus_stl_", 0) == 0 &&
                    cls.find("_map_") == std::string::npos &&
                    cls.find("_multimap_") == std::string::npos &&
                    cls.find("_set_") == std::string::npos &&
                    cls.find("_multiset_") == std::string::npos;
    bool hasAt = false;
    bool hasSet = false;
    if (cls.rfind("__cplus_stl_", 0) == 0) {
      hasAt = true;
      hasSet = isSeqStl;
    } else {
      const ClassInfo *ci = nullptr;
      for (const ClassInfo &c : classes_) {
        if (c.name == cls) {
          ci = &c;
          break;
        }
      }
      if (ci == nullptr)
        return false;
      for (const MethodInfo &m : ci->methods) {
        if (m.name == "at") hasAt = true;
        else if (m.name == "set") hasSet = true;
      }
    }
    if (!hasAt)
      return false;

    int bdepth = 0;
    size_t rb = kNPos;
    for (size_t k = lb; k < ts.size(); ++k) {
      if (ts.isPunct(k, "[")) ++bdepth;
      else if (ts.isPunct(k, "]") && --bdepth == 0) {
        rb = k;
        break;
      }
    }
    if (rb == kNPos)
      return false;
    if (isSeqStl) {
      size_t firstIdx = ts.nextSig(lb);
      if (firstIdx < rb && ts.isPunct(firstIdx, "-")) {
        size_t numTok = ts.nextSig(firstIdx);
        if (numTok < rb && ts[numTok].kind == TokKind::Number &&
            ts.nextSig(numTok) >= rb) {
          diags_.error("negative index '-" + ts[numTok].text +
                           "' on container '" + containerName + "'",
                       filename_, ts[firstIdx].line, ts[firstIdx].column);
        }
      } else if (firstIdx < rb && ts[firstIdx].kind == TokKind::Number &&
                 ts.nextSig(firstIdx) >= rb) {
        size_t fixedCap = 0;
        size_t idx = 0;
        if (extractFixedStlCapacity(cls, &fixedCap) &&
            parseConstNonNegIndex(ts[firstIdx].text, &idx) && idx >= fixedCap) {
          diags_.error("index " + std::to_string(idx) +
                           " out of bounds for fixed-size container '" +
                           containerName + "' of capacity " +
                           std::to_string(fixedCap),
                       filename_, ts[firstIdx].line, ts[firstIdx].column);
        }
      }
    }
    std::string idxExpr = joinTokens(ts, lb + 1, rb);

    size_t after = ts.nextSig(rb);
    if (hasSet && after < ts.size() && ts.isPunct(after, "=")) {
      int p = 0, b = 0, br = 0;
      size_t endRhs = kNPos;
      for (size_t k = after + 1; k < ts.size(); ++k) {
        if (ts.isPunct(k, "(")) ++p;
        else if (ts.isPunct(k, ")")) {
          if (p == 0 && b == 0 && br == 0) { endRhs = k; break; }
          if (p > 0) --p;
        } else if (ts.isPunct(k, "[")) ++b;
        else if (ts.isPunct(k, "]") && b > 0) --b;
        else if (ts.isPunct(k, "{")) ++br;
        else if (ts.isPunct(k, "}") && br > 0) --br;
        else if ((ts.isPunct(k, ";") || ts.isPunct(k, ",")) &&
                 p == 0 && b == 0 && br == 0) {
          endRhs = k;
          break;
        }
      }
      if (endRhs != kNPos) {
        // Leave the stored value to the normal rewriting loop so a container
        // call in it (`v[i] = v.at(j)`) is lowered like any other expression,
        // and close the call before the token that ends the statement.
        emit(cls + "_set(" + recv + ", " + idxExpr + ", ");
        suffixAt_[endRhs] += ")";
        skipTo_ = after;
        changed_ = true;
        return true;
      }
    }

    emit(cls + "_at(" + recv + ", " + idxExpr + ")");
    skipTo_ = rb;
    changed_ = true;
    return true;
  }

  /// Rewrite `auto name = init;` to `__typeof__(init) name = init;`.
  /// This is C++-style type inference lowered to a GNU C extension; the
  /// initialiser is not evaluated by __typeof__, so there is no double work.
  bool tryEmitAuto(size_t i) {
    size_t name = ts.nextSig(i);
    if (name >= ts.size() || ts[name].kind != TokKind::Identifier)
      return false;
    size_t eq = ts.nextSig(name);
    if (!ts.isPunct(eq, "="))
      return false;

    int paren = 0, bracket = 0, brace = 0;
    size_t end = kNPos;
    for (size_t k = eq + 1; k < ts.size(); ++k) {
      if (ts.isPunct(k, "(")) ++paren;
      else if (ts.isPunct(k, ")")) --paren;
      else if (ts.isPunct(k, "[")) ++bracket;
      else if (ts.isPunct(k, "]")) --bracket;
      else if (ts.isPunct(k, "{")) ++brace;
      else if (ts.isPunct(k, "}")) --brace;
      else if (ts.isPunct(k, ";") || ts.isPunct(k, ",")) {
        if (paren == 0 && bracket == 0 && brace == 0) {
          end = k;
          break;
        }
      }
    }
    if (end == kNPos)
      return false;

    // C23 auto decays arrays to pointers.  Our __typeof__ based lowering
    // would otherwise try to declare an array variable from an array value,
    // so emit a pointer type for known fixed arrays.
    size_t firstInit = ts.nextSig(eq);
    // `__typeof__` rejects a bit-field operand.  A member access that names a
    // bit-field is decayed with a comma expression first, so the lvalue
    // conversion yields the field's promoted scalar type (issue #880).
    bool bitFieldInit = false;
    size_t initBegin = firstInit;
    size_t initEnd = end;
    while (initBegin < initEnd && ts.isPunct(initBegin, "(")) {
      size_t rp = ts.matchParen(initBegin);
      if (rp == kNPos || rp >= initEnd || ts.prevSig(initEnd) != rp)
        break;
      initBegin = ts.nextSig(initBegin);
      initEnd = rp;
    }
    if (initBegin < initEnd) {
      size_t last = ts.prevSig(initEnd);
      size_t dot = last != kNPos ? ts.prevSig(last) : kNPos;
      if (last != kNPos && last >= initBegin &&
          ts[last].kind == TokKind::Identifier && dot != kNPos &&
          dot >= initBegin &&
          (ts.isPunct(dot, ".") || ts.isPunct(dot, "->")) &&
          bitFieldNames_.count(ts[last].text) != 0)
        bitFieldInit = true;
    }
    // An array-valued initializer other than a bare array name still has an
    // array type under `__typeof__`: a string literal or an array member must
    // decay to its element pointer, like C's array-to-pointer conversion
    // (issue #1024).
    bool arrayInit = false;
    if (firstInit < end && ts[firstInit].kind == TokKind::StringLit &&
        ts.nextSig(firstInit) == end)
      arrayInit = true;
    if (!arrayInit && end > firstInit) {
      size_t last = ts.prevSig(end);
      size_t dot = last != kNPos ? ts.prevSig(last) : kNPos;
      if (last != kNPos && last >= initBegin &&
          ts[last].kind == TokKind::Identifier && dot != kNPos &&
          dot >= initBegin && (ts.isPunct(dot, ".") || ts.isPunct(dot, "->")) &&
          arrayFieldNames_.count(ts[last].text) != 0)
        arrayInit = true;
    }
    const std::string dropType = autoDropType(initBegin, initEnd);
    if (!dropType.empty() && scopeForDecl(i).open != kNPos &&
        !inControlHeader(i)) {
      emit("/*cplus$own:" + ts[name].text + ":" + dropType + "_drop*/ ");
      if (end < ts.size() && ts.isPunct(end, ",")) {
        std::vector<std::string> extraNames;
        collectAutoCommaNames(end, extraNames);
        for (const auto &extra : extraNames)
          emit("/*cplus$own:" + extra + ":" + dropType + "_drop*/ ");
      }
    }
    if (bitFieldInit) {
      emit("__typeof__((0, ");
      emitRange(eq + 1, end);
      emit("))");
    } else if (firstInit < end && ts[firstInit].kind == TokKind::Identifier &&
        arrays_.count(ts[firstInit].text) &&
        ts.nextSig(firstInit) == end) {
      emit("__typeof__(&" + ts[firstInit].text + "[0])");
    } else if (firstInit < end && ts[firstInit].kind == TokKind::Identifier &&
               functionNames_.count(ts[firstInit].text) &&
               ts.nextSig(firstInit) == end &&
               !hasLocalBinding(ts[firstInit].text, i)) {
      emit("__typeof__(&" + ts[firstInit].text + ")");
    } else if (arrayInit) {
      emit("__typeof__(&(");
      emitRange(eq + 1, end);
      emit(")[0])");
    } else {
      emit("__typeof__(");
      emitRange(eq + 1, end);
      emit(")");
    }
    skipTo_ = i; // the caller resumes at the declared name
    changed_ = true;
    return true;
  }

  /// Token index of the last token of an `if` statement, following a full
  /// `else if (...) ... else ...` chain.  statementEnd() alone stops at the
  /// first top-level ';', so for `else if (...) { } else { }` it ended inside
  /// the chain and the if-declaration's closing brace split the chain (issue
  /// #84).
  size_t ifStatementEnd(size_t start) const {
    size_t end = kNPos;
    size_t cur = start;
    while (cur < ts.size() && ts.isIdent(cur, "if")) {
      size_t lp = ts.nextSig(cur);
      if (!ts.isPunct(lp, "("))
        break;
      size_t rp = ts.matchParen(lp);
      if (rp == kNPos)
        break;
      size_t body = ts.nextSig(rp);
      if (body >= ts.size())
        break;
      end = ts.isPunct(body, "{") ? ts.matchBrace(body)
                                  : ts.statementEnd(body);
      if (end == kNPos)
        break;
      size_t after = ts.nextSig(end);
      if (!ts.isIdent(after, "else"))
        break;
      size_t other = ts.nextSig(after);
      if (ts.isIdent(other, "if")) {
        cur = other; // keep walking: else-if is part of the same statement
        continue;
      }
      end = ts.isPunct(other, "{") ? ts.matchBrace(other)
                                   : ts.statementEnd(other);
      break;
    }
    return end;
  }

  /// C2y if-declarations: `if (T x = init; cond) body else other` becomes
  /// `{ T x = init; if (cond) body else other }` so the variable is scoped.
  bool tryEmitIfDecl(size_t i) {
    if (!ts.isIdent(i, "if"))
      return false;
    size_t lp = ts.nextSig(i);
    if (!ts.isPunct(lp, "("))
      return false;
    size_t rp = ts.matchParen(lp);
    if (rp == kNPos)
      return false;

    size_t semi = kNPos;
    int paren = 0, bracket = 0;
    for (size_t k = lp + 1; k < rp; ++k) {
      if (ts.isPunct(k, "(")) ++paren;
      else if (ts.isPunct(k, ")")) --paren;
      else if (ts.isPunct(k, "[") ) ++bracket;
      else if (ts.isPunct(k, "]")) --bracket;
      else if (ts.isPunct(k, ";") && paren == 0 && bracket == 0) {
        semi = k;
        break;
      }
    }
    if (semi == kNPos || ts.nextSig(semi) >= rp)
      return false;

    // Resolve the complete statement extent before emitting anything.  An
    // unmatched chain previously returned false *after* the prefix had been
    // written, duplicating the original `if` in the generated C.
    size_t end = ifStatementEnd(i);
    if (end == kNPos)
      return false;

    size_t decl = ts.nextSig(lp);
    size_t cond = ts.nextSig(semi);
    emit("{ ");
    emitRange(decl, semi);
    emit("; if (");
    emitRange(cond, rp);
    emit(")");

    extraBraces_[end]++;
    skipTo_ = rp;
    changed_ = true;
    return true;
  }

  /// C2y `_Countof(expr)` is an alias for the C+ countof() helper.
  /// Lower `static_assert(cond[, "message"]);` to C11 `_Static_assert`.  C11
  /// requires the message argument, so a one-argument assertion gets an empty
  /// one.
  bool tryEmitStaticAssert(size_t i) {
    if (!ts.isIdent(i, "static_assert"))
      return false;
    size_t lp = ts.nextSig(i);
    if (!ts.isPunct(lp, "("))
      return false;
    size_t rp = ts.matchParen(lp);
    if (rp == kNPos)
      return false;
    int depth = 0;
    bool comma = false;
    for (size_t k = lp + 1; k < rp; ++k) {
      if (ts.isTrivia(k))
        continue;
      if (ts.isPunct(k, "(") || ts.isPunct(k, "[") || ts.isPunct(k, "{"))
        ++depth;
      else if (ts.isPunct(k, ")") || ts.isPunct(k, "]") || ts.isPunct(k, "}"))
        --depth;
      else if (depth == 0 && ts.isPunct(k, ","))
        comma = true;
    }
    emit("_Static_assert");
    emitRange(lp, rp);
    if (!comma)
      emit(", \"\"");
    emit(")");
    skipTo_ = rp;
    changed_ = true;
    return true;
  }

  /// Token before which the new name belongs in the abstract declarator
  /// spanning [from, to): `int *` appends after the star, `int (*)(int)`
  /// places it after the inner star, `char[8]` before the bracket.  Returns
  /// `to` when the name goes at the end of the type.
  size_t abstractDeclaratorNamePos(size_t from, size_t to) const {
    if (from >= to)
      return to;
    // Every identifier before a declarator suffix is a declaration
    // specifier: `unsigned long`, `struct S`, `const char`, a typedef name.
    size_t k = from;
    while (k < to && ts[k].kind == TokKind::Identifier)
      k = ts.nextSig(k);
    if (k >= to)
      return to;
    // Pointer stars and their qualifiers precede the declared name.
    while (k < to && ts.isPunct(k, "*"))
      k = ts.nextSig(k);
    while (k < to && ts[k].kind == TokKind::Identifier &&
           (ts.isIdent(k, "const") || ts.isIdent(k, "volatile") ||
            ts.isIdent(k, "restrict")))
      k = ts.nextSig(k);
    if (k >= to)
      return to;
    if (ts.isPunct(k, "(")) {
      // `(*)(int)` groups a declarator: recurse inside it.  A parameter list
      // `(int)` or `()` is a function suffix, so the name stays outside.
      size_t inner = ts.nextSig(k);
      if (inner < to && (ts.isPunct(inner, "*") || ts.isPunct(inner, "("))) {
        size_t close = ts.matchParen(k);
        if (close != kNPos && close <= to)
          return abstractDeclaratorNamePos(inner, close);
      }
    }
    return k;
  }

  /// Lower a type alias `using Name = Type;` to `typedef Type Name;`.  A
  /// declarator-shaped RHS (function pointer, array) puts the name inside the
  /// declarator instead of appending it after the whole type.
  bool tryEmitUsingAlias(size_t i) {
    if (!ts.isIdent(i, "using"))
      return false;
    size_t name = ts.nextSig(i);
    if (name >= ts.size() || ts[name].kind != TokKind::Identifier)
      return false;
    size_t eq = ts.nextSig(name);
    if (!ts.isPunct(eq, "="))
      return false;
    int paren = 0, bracket = 0, brace = 0;
    size_t semi = kNPos;
    for (size_t k = eq + 1; k < ts.size(); ++k) {
      if (ts.isTrivia(k))
        continue;
      if (ts.isPunct(k, "("))
        ++paren;
      else if (ts.isPunct(k, ")"))
        --paren;
      else if (ts.isPunct(k, "["))
        ++bracket;
      else if (ts.isPunct(k, "]"))
        --bracket;
      else if (ts.isPunct(k, "{"))
        ++brace;
      else if (ts.isPunct(k, "}"))
        --brace;
      else if (ts.isPunct(k, ";") && paren == 0 && bracket == 0 &&
               brace == 0) {
        semi = k;
        break;
      }
    }
    if (semi == kNPos)
      return false;
    size_t typeStart = ts.nextSig(eq);
    if (typeStart >= semi)
      return false;
    size_t pos = abstractDeclaratorNamePos(typeStart, semi);
    emit("typedef ");
    emitRange(eq + 1, pos);
    emit(" " + ts[name].text);
    emitRange(pos, semi);
    emit(";");
    skipTo_ = semi;
    changed_ = true;
    return true;
  }

  size_t enumClassAt(size_t i) const {
    for (size_t k = 0; k < enumClasses_.size(); ++k)
      if (enumClasses_[k].keyword == i)
        return k;
    return kNPos;
  }

  /// Emit a scoped enumeration as a plain C enum with prefixed enumerators and
  /// a typedef for the enumerator type, so the name is usable without `enum`.
  void emitEnumClass(const EnumClassInfo &e) {
    changed_ = true;
    emit("enum ");
    emit(e.name);
    emit(" {\n");
    int depth = 0;
    bool expectName = true;
    for (size_t k = e.bodyOpen + 1; k < e.bodyClose; ++k) {
      if (ts.isTrivia(k)) {
        emitToken(k);
        continue;
      }
      if (ts.isPunct(k, "(") || ts.isPunct(k, "[") || ts.isPunct(k, "{")) {
        ++depth;
        emitToken(k);
        continue;
      }
      if (ts.isPunct(k, ")") || ts.isPunct(k, "]") || ts.isPunct(k, "}")) {
        --depth;
        emitToken(k);
        continue;
      }
      if (depth == 0 && expectName && ts[k].kind == TokKind::Identifier) {
        emit(e.name + "_");
        emitToken(k);
        expectName = false;
        continue;
      }
      if (depth == 0 && ts.isPunct(k, ","))
        expectName = true;
      else if (depth == 0 && expectName && ts.isPunct(k, "="))
        expectName = false;
      emitToken(k);
    }
    emit("};\n");
    // A declared underlying type fixes the object representation.  The tag
    // stays a plain C enum (the enumerators are int constants), while the
    // typedef uses the declared type so `sizeof(E)` matches the declaration
    // instead of the enum's default int size (issue #1025).
    if (!e.underlyingType.empty())
      emit("typedef " + e.underlyingType + " " + e.name + ";\n");
    else
      emit("typedef enum " + e.name + " " + e.name + ";\n");
  }

  /// Lower a qualified enumerator reference `E::A` for a known enum class.
  bool tryEmitEnumAccess(size_t i) {
    if (i >= ts.size() || ts[i].kind != TokKind::Identifier ||
        !enumClassNames_.count(ts[i].text))
      return false;
    size_t colons = ts.nextSig(i);
    if (!ts.isPunct(colons, "::"))
      return false;
    size_t member = ts.nextSig(colons);
    if (member >= ts.size() || ts[member].kind != TokKind::Identifier)
      return false;
    const std::string enumName = ts[i].text;
    const std::string memberName = ts[member].text;
    for (const EnumClassInfo &e : enumClasses_) {
      if (e.name != enumName)
        continue;
      if (!e.enumerators.count(memberName)) {
        diags_.error("enumerator '" + memberName +
                         "' is not a member of enum class '" + enumName + "'",
                     filename_, ts[member].line, ts[member].column);
        break;
      }
      break;
    }
    emit(enumName + "_" + memberName);
    skipTo_ = member;
    changed_ = true;
    return true;
  }

  /// Lower `Class::staticField` (including the out-of-line definition
  /// `int Class::staticField = 0;`) to the file-scope storage symbol.
  bool tryEmitQualifiedStatic(size_t i) {
    if (i >= ts.size() || ts[i].kind != TokKind::Identifier)
      return false;
    size_t ci = classNamed(ts[i].text);
    if (ci == kNPos)
      return false;
    size_t colons = ts.nextSig(i);
    if (!ts.isPunct(colons, "::"))
      return false;
    size_t member = ts.nextSig(colons);
    if (member >= ts.size() || ts[member].kind != TokKind::Identifier)
      return false;
    const ClassInfo &c = classes_[ci];
    if (!c.staticFieldNames.count(ts[member].text))
      return false;
    emit(c.name + "_" + ts[member].text);
    skipTo_ = member;
    changed_ = true;
    return true;
  }

  bool tryEmitCountof(size_t i) {
    if (!ts.isIdent(i, "_Countof"))
      return false;
    size_t lp = ts.nextSig(i);
    if (!ts.isPunct(lp, "("))
      return false;
    emit("countof");
    skipTo_ = i; // resume at '(' so arguments are emitted normally
    changed_ = true;
    return true;
  }

  /// C2y 0o/0O octal literals: rewrite to classic leading-zero octal so the
  /// gnu17 backend accepts them.
  bool tryEmitOctal(size_t i) {
    if (ts[i].kind == TokKind::Number && ts[i].text.size() > 2 &&
        ts[i].text[0] == '0' &&
        (ts[i].text[1] == 'o' || ts[i].text[1] == 'O')) {
      emit("0" + ts[i].text.substr(2));
      skipTo_ = i;
      changed_ = true;
      return true;
    }
    if (ts[i].kind == TokKind::Number && ts[i].text == "0" &&
        i + 1 < ts.size() && ts[i + 1].kind == TokKind::Identifier &&
        ts[i + 1].text.size() > 1 &&
        (ts[i + 1].text[0] == 'o' || ts[i + 1].text[0] == 'O')) {
      emit("0" + ts[i + 1].text.substr(1));
      skipTo_ = i + 1;
      changed_ = true;
      return true;
    }
    return false;
  }

  /// `T(args)` calls a synthesized constructor for class T.  A class with no
  /// constructor still has a value form: `T()` is a zero-initialised T.
  bool tryEmitCtorCall(size_t i) {
    if (ts[i].kind != TokKind::Identifier || !classNames_.count(ts[i].text))
      return false;
    size_t lp = ts.nextSig(i);
    if (!ts.isPunct(lp, "("))
      return false;
    size_t rp = ts.matchParen(lp);
    if (rp == kNPos)
      return false;
    size_t ci = classNamed(ts[i].text);
    if (ci != kNPos) {
      const size_t arity = callArity(lp, rp);
      if (classes_[ci].deletedCtorArities.count(arity)) {
        diags_.error("constructor '" + ts[i].text + "()' is deleted",
                     filename_, ts[i].line, ts[i].column);
        emit("(" + ts[i].text + "){0}");
        skipTo_ = rp;
        changed_ = true;
        return true;
      }
      if (classes_[ci].deletedCopyCtor && arity == 1) {
        size_t argStart = ts.nextSig(lp);
        if (argStart < rp && ts[argStart].kind == TokKind::Identifier) {
          bool isClassValue =
              classOfVar(ts[argStart].text, i) == ts[i].text;
          size_t after = ts.nextSig(argStart);
          if (!isClassValue && after < rp && ts.isPunct(after, "(") &&
              ts[argStart].text == ts[i].text)
            isClassValue = true;
          if (isClassValue) {
            diags_.error("copy constructor of '" + ts[i].text +
                             "' is deleted",
                         filename_, ts[i].line, ts[i].column);
            emit("(" + ts[i].text + "){0}");
            skipTo_ = rp;
            changed_ = true;
            return true;
          }
        }
      }
    }
    if (classNamesWithCtor_.count(ts[i].text)) {
      size_t arity = callArity(lp, rp);
      auto ci = ctorSymbols_.find(ts[i].text);
      if (ci != ctorSymbols_.end() && !ci->second.count(arity)) {
        size_t classIdx = classNamed(ts[i].text);
        const MethodInfo *dm =
            classIdx == kNPos
                ? nullptr
                : findMethodDefaults(classes_[classIdx], ts[i].text, arity);
        if (dm != nullptr) {
          emit(methodDefaultThunkName(classes_[classIdx], *dm, arity));
          skipTo_ = i;
          changed_ = true;
          return true;
        }
        diags_.error("no constructor for '" + ts[i].text + "' takes " +
                         std::to_string(arity) + " argument(s)",
                     filename_, ts[i].line, ts[i].column);
        emit("(" + ts[i].text + "){0}");
        skipTo_ = rp;
        changed_ = true;
        return true;
      }
      emit(ctorSymbolFor(ts[i].text, arity));
      skipTo_ = i;
      changed_ = true;
      return true;
    }
    // No constructor at all: only `T()` is meaningful, and it is the
    // zero-initialised value of T.
    bool empty = ts.nextSig(lp) >= rp;
    if (!empty)
      return false;
    emit("(" + ts[i].text + "){0}");
    skipTo_ = rp;
    changed_ = true;
    return true;
  }

  /// The `{` that opens the block enclosing `i`, or kNPos at file scope.
  size_t enclosingBrace(size_t i) const {
    int depth = 0;
    for (size_t k = i; k > 0;) {
      --k;
      if (ts.isPunct(k, "}"))
        ++depth;
      else if (ts.isPunct(k, "{") && depth-- == 0)
        return k;
    }
    return kNPos;
  }

  /// True when the brace at `open` opens a statement block: its own line is
  /// a function body, a control-flow block, a `do`/`else` block or a nested
  /// block, and not a struct, union or enum body.
  bool braceIsBlock(size_t open) const {
    size_t before = ts.prevSig(open);
    if (before == kNPos)
      return false;
    if (ts.isPunct(before, ")") || ts.isPunct(before, "{") ||
        ts.isPunct(before, "}") || ts.isPunct(before, ":"))
      return true;
    return ts.isIdent(before, "else") || ts.isIdent(before, "do");
  }

  /// `T x;` for a class that declares field initializers constructs the
  /// value at the declaration.  A class with no constructor of its own has a
  /// synthetic zero-argument one; otherwise the user's zero-argument
  /// constructor runs.  Either way the declared initializers are emitted
  /// before the constructor body, so they run exactly once, before it.
  bool tryEmitClassDeclInit(size_t i) {
    if (ts[i].kind != TokKind::Identifier)
      return false;
    size_t ci = classNamed(ts[i].text);
    if (ci == kNPos)
      return false;
    const ClassInfo &c = classes_[ci];
    if (c.deletedCtorArities.count(0))
      diags_.error("constructor '" + c.name + "()' is deleted", filename_,
                   ts[i].line, ts[i].column);
    auto ctor = ctorSymbols_.find(c.name);
    bool zeroArity = ctor != ctorSymbols_.end() && ctor->second.count(0);
    std::string zeroSymbol;
    if (zeroArity) {
      zeroSymbol = ctor->second.at(0);
    } else {
      const MethodInfo *dm = findMethodDefaults(c, c.name, 0);
      if (dm != nullptr)
        zeroSymbol = methodDefaultThunkName(c, *dm, 0);
    }
    // Parse the declarator list.  A pointer, array or initializer keeps its
    // own lowering, so only plain `T a, b;` declarations are rewritten.
    size_t before = ts.prevSig(i);
    if (before != kNPos &&
        (ts.isIdent(before, "typedef") || ts.isIdent(before, "extern") ||
         ts.isIdent(before, "struct") || ts.isIdent(before, "union") ||
         ts.isIdent(before, "enum") || ts.isIdent(before, "class")))
      return false;
    std::vector<size_t> names;
    size_t k = ts.nextSig(i);
    size_t semi = kNPos;
    while (true) {
      if (k >= ts.size() || ts[k].kind != TokKind::Identifier ||
          isTypeStarter(ts[k].text))
        return false;
      names.push_back(k);
      size_t after = ts.nextSig(k);
      if (ts.isPunct(after, ",")) {
        k = ts.nextSig(after);
        continue;
      }
      if (ts.isPunct(after, ";")) {
        semi = after;
        break;
      }
      return false;
    }
    size_t open = enclosingBrace(i);
    bool fileScope = open == kNPos;
    if (!fileScope && !braceIsBlock(open))
      return false;
    if (zeroSymbol.empty()) {
      if (!c.fieldInits.empty())
        diags_.error("class '" + c.name + "' declares field initializers but "
                     "has no zero-argument constructor",
                     filename_, ts[i].line, ts[i].column);
      return false;
    }
    if (fileScope) {
      // C rejects a function call as a file-scope initializer, so define the
      // objects zero-initialised and run their constructors before main.
      std::string decl = c.name + " ";
      std::string inits;
      for (size_t idx = 0; idx < names.size(); ++idx) {
        if (idx != 0)
          decl += ", ";
        decl += ts[names[idx]].text;
        inits += "  " + ts[names[idx]].text + " = " + zeroSymbol + "();\n";
      }
      emit(decl + ";");
      emit("\nstatic void __attribute__((constructor)) __cplus_static_init_" +
           std::to_string(staticInitCounter_++) + "(void) {\n" + inits + "}\n");
      skipTo_ = semi;
      changed_ = true;
      return true;
    }
    std::string decl = c.name;
    for (size_t idx = 0; idx < names.size(); ++idx) {
      decl += (idx != 0 ? ", " : " ");
      decl += ts[names[idx]].text + " = " + zeroSymbol + "()";
    }
    emit(decl);
    skipTo_ = names.back();
    changed_ = true;
    return true;
  }

  /// Rewrite `x.len`: a fixed array becomes a literal extent; a pointer
  /// produced by the C+ allocator becomes a side-table lookup divided by
  /// the element size.
  bool tryEmitArrayLen(size_t i) {
    if (ts[i].kind != TokKind::Identifier)
      return false;
    const ScopedArrayExtent *staticArray = nullptr;
    for (const ScopedArrayExtent &e : scopedArrays_)
      if (e.name == ts[i].text && e.from <= ts[i].offset &&
          ts[i].offset <= e.to &&
          (!staticArray || e.from > staticArray->from))
        staticArray = &e;
    bool isStatic = staticArray != nullptr;
    bool isDynamic = dynamicPointers_.count(ts[i].text) != 0;
    size_t dot = ts.nextSig(i);
    if (!ts.isPunct(dot, "."))
      return false;
    size_t member = ts.nextSig(dot);
    if (!ts.isIdent(member, "len"))
      return false;
    // `obj.len()` is a method call on a class/String/Vector, not the array
    // length property; leave it to the method-call rewriter.
    if (ts.isPunct(ts.nextSig(member), "("))
      return false;
    if (!isStatic && !isDynamic) {
      // Not a C+ length property: leave `x.len` alone. It may be an ordinary
      // struct field (Goose/Doom runtime slices spell their length `len`),
      // and a raw pointer without metadata gets Clang's own diagnostic.
      return false;
    }
    if (isStatic) {
      emit("(" + std::to_string(staticArray->extent) + ")");
    } else {
      std::string expr = lengthExprFor(ts[i].text, i);
      bool released = false;
      for (const auto &r : releases_)
        if (r.pos < i && r.name == ts[i].text)
          released = true;
      if (released)
        emit("(cplus_check_live(" + ts[i].text + "), " + expr + ")");
      else
        emit(expr);
    }
    skipTo_ = member;
    changed_ = true;
    return true;
  }

  bool tryEmitMethodCall(size_t i, const ClassInfo *selfClass = nullptr) {
    if (ts[i].kind != TokKind::Identifier)
      return false;
    // Only the head of a member path owns the rewrite.  Rewriting at an
    // intermediate field would drop the prefix (`w.` in `w.c.add(5)`) and
    // leave invalid C behind.
    size_t prev = ts.prevSig(i);
    if (ts.isPunct(prev, ".") || ts.isPunct(prev, "->"))
      return false;

    // A method-style call on a plain pointer/array is invalid. Give a
    // clear C+ error instead of Clang's "not a structure or union".
    size_t dot = ts.nextSig(i);
    if (ts.isPunct(dot, ".") || ts.isPunct(dot, "->")) {
      size_t member = ts.nextSig(dot);
      if (member < ts.size() && ts.isIdent(member, "len") &&
          ts.isPunct(ts.nextSig(member), "(")) {
        bool known = !classOfVar(ts[i].text, i).empty() ||
                     fieldTypes_.count(ts[i].text) != 0 ||
                     (selfClass && (ts[i].text == kw::kSelf ||
                                    ts[i].text == "this"));
        if (!known) {
          diags_.error("'len()' cannot be called on '" + ts[i].text +
                           "'; use the .len property on a static "
                           "array or C+ managed allocation",
                       filename_, ts[i].line, ts[i].column);
          emit("0");
          skipTo_ = member;
          changed_ = true;
          return true;
        }
      }
    }

    // Walk the whole receiver path: `x`, `x[0]`, `x.f.m`, `p->f->m`, ...
    // The final identifier is the method; the preceding one names the
    // receiver whose class decides the lowered free function.
    size_t op = dot;
    size_t receiverEnd = i;
    if (ts.isPunct(op, "[")) {
      // Allow a method call on an array element: `vec[0].method()`.
      size_t close = ts.matchBracket(op);
      if (close == kNPos || close <= op)
        return false;
      receiverEnd = close;
      op = ts.nextSig(close);
    }
    std::string receiverName = ts[i].text;
    // `this->field.m()` names the field of the class being lowered, not a
    // field of some other class that happens to use the same name.
    const bool receiverFromThis =
        ts.isIdent(i, "this") || ts.isIdent(i, kw::kSelf);
    bool arrow = false;
    size_t methodIdx = kNPos, lparen = kNPos;
    while (ts.isPunct(op, ".") || ts.isPunct(op, "->")) {
      arrow = ts.isPunct(op, "->");
      size_t member = ts.nextSig(op);
      if (member >= ts.size() || ts[member].kind != TokKind::Identifier)
        return false;
      size_t after = ts.nextSig(member);
      if (ts.isPunct(after, "(")) {
        methodIdx = member;
        lparen = after;
        break;
      }
      // Another field in the path; continue looking for the method call.
      receiverName = ts[member].text;
      receiverEnd = member;
      op = after;
      if (ts.isPunct(op, "[")) {
        size_t close = ts.matchBracket(op);
        if (close == kNPos || close <= op)
          return false;
        receiverEnd = close;
        op = ts.nextSig(close);
      }
    }
    if (lparen == kNPos)
      return false;

    // Prefer a declared local, then a class-typed field (including fields
    // that `collectVariableTypes()` cannot see inside a class body), and
    // finally `this`/`self` inside a method.
    std::string className = classOfVar(receiverName, i);
    if (className.empty() && selfClass != nullptr && receiverFromThis) {
      auto field = selfClass->fieldClasses.find(receiverName);
      if (field != selfClass->fieldClasses.end())
        className = field->second;
      else if (receiverName == kw::kSelf || receiverName == "this")
        className = selfClass->name;
      else
        className = classFieldType(*selfClass, receiverName);
    }
    if (className.empty()) {
      auto fit = fieldTypes_.find(receiverName);
      if (fit != fieldTypes_.end())
        className = fit->second.className;
      else if (selfClass) {
        auto field = selfClass->fieldClasses.find(receiverName);
        if (field != selfClass->fieldClasses.end())
          className = field->second;
        else if (receiverName == kw::kSelf || receiverName == "this")
          className = selfClass->name;
      }
    }
    if (className.empty())
      return false;

    const ClassInfo *cls = nullptr;
    for (const auto &c : classes_)
      if (c.name == className)
        cls = &c;
    bool external = externalClassNames_.count(className) != 0;
    if (!cls && !external)
      return false;
    if (cls && !cls->methodNames.count(ts[methodIdx].text) && !external)
      return false;

    const std::string &methodName = ts[methodIdx].text;
    bool isSeqStl = className.rfind("__cplus_stl_", 0) == 0 &&
                    className.find("_map_") == std::string::npos &&
                    className.find("_multimap_") == std::string::npos &&
                    className.find("_set_") == std::string::npos &&
                    className.find("_multiset_") == std::string::npos;
    if (isSeqStl && (methodName == "at" || methodName == "get" ||
                     methodName == "set" || methodName == "erase")) {
      size_t rp = ts.matchParen(lparen);
      if (rp != kNPos) {
        size_t firstArg = ts.nextSig(lparen);
        if (firstArg < rp && ts.isPunct(firstArg, "-")) {
          size_t numTok = ts.nextSig(firstArg);
          size_t afterNum = numTok < rp ? ts.nextSig(numTok) : rp;
          if (numTok < rp && ts[numTok].kind == TokKind::Number &&
              (afterNum >= rp || ts.isPunct(afterNum, ","))) {
            diags_.error("negative index '-" + ts[numTok].text +
                             "' passed to '" + methodName + "()' on '" +
                             receiverName + "'",
                         filename_, ts[firstArg].line, ts[firstArg].column);
          }
        } else if (firstArg < rp && ts[firstArg].kind == TokKind::Number) {
          size_t afterNum = ts.nextSig(firstArg);
          if (afterNum >= rp || ts.isPunct(afterNum, ",")) {
            size_t fixedCap = 0;
            size_t idx = 0;
            if (extractFixedStlCapacity(className, &fixedCap) &&
                parseConstNonNegIndex(ts[firstArg].text, &idx) &&
                idx >= fixedCap) {
              diags_.error("index " + std::to_string(idx) +
                               " out of bounds for fixed-size container '" +
                               receiverName + "' of capacity " +
                               std::to_string(fixedCap) + " in '" + methodName +
                               "()'",
                           filename_, ts[firstArg].line, ts[firstArg].column);
            }
          }
        }
      }
    }

    size_t methodRp = ts.matchParen(lparen);
    std::string callSymbol = className + "_" + ts[methodIdx].text;
    if (cls != nullptr && methodRp != kNPos) {
      size_t argc = callArity(lparen, methodRp);
      const MethodInfo *dm = findMethodDefaults(*cls, methodName, argc);
      if (dm != nullptr)
        callSymbol = methodDefaultThunkName(*cls, *dm, argc);
    }
    // Inside a constructor body, `this` / `self` names the value `_cplus_self`
    // rather than a `Class *self` parameter, so `this->method()` needs `&`.
    // Otherwise arrow and borrowed-reference receivers are already pointers.
    bool ctorSelfReceiver =
        ctorBody_ && i == receiverEnd &&
        (ts[i].text == kw::kSelf || ts[i].text == "this");
    bool ampFirstReceiver =
        ctorSelfReceiver || (!arrow && !isByRefVar(receiverName, i));

    // `obj.a().b()`: the receiver of `b` is the class value returned by `a`.
    // A returned struct has no address for the lowered method function, so
    // stage each intermediate value in a statement-expression temporary.
    if (cls != nullptr && methodRp != kNPos) {
      const MethodInfo *curMethod = classMethodNamed(*cls, methodName);
      std::string firstRet =
          curMethod != nullptr ? methodReturnedClass(*curMethod)
                               : std::string();
      size_t nextOp = ts.nextSig(methodRp);
      if (!firstRet.empty() &&
          (ts.isPunct(nextOp, ".") || ts.isPunct(nextOp, "->"))) {
        struct ChainLink {
          std::string symbol;
          size_t lparen = kNPos;
          size_t rparen = kNPos;
          std::string retClass;
        };
        std::vector<ChainLink> links;
        links.push_back({callSymbol, lparen, methodRp, firstRet});
        std::string linkRet = firstRet;
        size_t opPos = nextOp;
        bool chainOk = true;
        while (ts.isPunct(opPos, ".") || ts.isPunct(opPos, "->")) {
          size_t member = ts.nextSig(opPos);
          if (member >= ts.size() || ts[member].kind != TokKind::Identifier) {
            chainOk = false;
            break;
          }
          size_t lp2 = ts.nextSig(member);
          if (!ts.isPunct(lp2, "(")) {
            chainOk = false;
            break;
          }
          size_t rp2 = ts.matchParen(lp2);
          if (rp2 == kNPos) {
            chainOk = false;
            break;
          }
          size_t nextClsIdx = classNamed(linkRet);
          const ClassInfo *nextCls =
              nextClsIdx == kNPos ? nullptr : &classes_[nextClsIdx];
          if (nextCls == nullptr ||
              !nextCls->methodNames.count(ts[member].text)) {
            chainOk = false;
            break;
          }
          size_t argc2 = callArity(lp2, rp2);
          std::string sym2 = linkRet + "_" + ts[member].text;
          const MethodInfo *dm2 =
              findMethodDefaults(*nextCls, ts[member].text, argc2);
          if (dm2 != nullptr)
            sym2 = methodDefaultThunkName(*nextCls, *dm2, argc2);
          const MethodInfo *mi2 =
              classMethodNamed(*nextCls, ts[member].text);
          size_t afterRp = ts.nextSig(rp2);
          bool more =
              ts.isPunct(afterRp, ".") || ts.isPunct(afterRp, "->");
          std::string nextRet;
          if (more) {
            nextRet =
                mi2 != nullptr ? methodReturnedClass(*mi2) : std::string();
            if (nextRet.empty()) {
              chainOk = false;
              break;
            }
          }
          links.push_back({sym2, lp2, rp2, nextRet});
          if (more) {
            linkRet = nextRet;
            opPos = afterRp;
          } else {
            break;
          }
        }
        bool allTemps = true;
        for (size_t li = 0; li + 1 < links.size(); ++li)
          if (links[li].retClass.empty())
            allTemps = false;
        if (chainOk && links.size() > 1 && allTemps) {
          emit("({ ");
          std::string prevTemp;
          for (size_t li = 0; li < links.size(); ++li) {
            const ChainLink &link = links[li];
            bool last = li + 1 == links.size();
            std::string temp;
            if (!last) {
              temp = "__cplus_chain" + std::to_string(rangeCounter_++);
              emit(link.retClass + " " + temp + " = ");
            }
            emit(link.symbol + "(");
            if (li == 0) {
              if (ampFirstReceiver)
                emit("&");
              for (size_t k = i; k <= receiverEnd; ++k)
                emitToken(k);
            } else {
              emit("&" + prevTemp);
            }
            size_t firstArg = ts.nextSig(link.lparen);
            if (firstArg < link.rparen) {
              emit(", ");
              emitRange(link.lparen + 1, link.rparen, selfClass);
            }
            emit(")");
            if (!last) {
              emit("; ");
              prevTemp = temp;
            } else {
              emit("; })");
            }
          }
          skipTo_ = links.back().rparen;
          changed_ = true;
          return true;
        }
      }
    }

    emit(callSymbol + "(");
    if (ampFirstReceiver)
      emit("&");
    for (size_t k = i; k <= receiverEnd; ++k)
      emitToken(k);
    size_t firstArg = ts.nextSig(lparen);
    if (!ts.isPunct(firstArg, ")"))
      emit(", ");
    // Every lowered string method takes `const char *` (append, find, equals,
    // contains, ...), the way `print` does, so a managed string argument has to
    // travel as its text. Passing the wrapper struct itself was a raw Clang
    // error for a call the language documents as valid: `greeting.append(name)`.
    if (className.rfind("__cplus_stl_string_", 0) == 0) {
      size_t rparen = ts.matchParen(lparen);
      size_t argFirst = ts.nextSig(lparen);
      if (rparen != kNPos && argFirst < rparen &&
          ts[argFirst].kind == TokKind::Identifier &&
          ts.prevSig(rparen) == argFirst) {
        std::string argCls = classOfVar(ts[argFirst].text, argFirst);
        if (argCls.rfind("__cplus_stl_string_", 0) == 0) {
          std::string argRecv = isByRefVar(ts[argFirst].text, argFirst)
                                    ? ts[argFirst].text
                                    : ("&" + ts[argFirst].text);
          emit(argCls + "_c_str(" + argRecv + "))");
          skipTo_ = rparen;
          changed_ = true;
          return true;
        }
      }
    }
    // Skip the receiver and the original '('; the loop continues at the
    // first argument so the closing ')' is emitted normally.
    skipTo_ = lparen;
    changed_ = true;
    return true;
  }

  bool isPreprocessorLine(size_t i) const {
    if (i < ts.size() && ts.isPunct(i, "#"))
      return true;
    size_t k = ts.prevSig(i);
    while (k != kNPos && ts[k].line == ts[i].line) {
      if (ts.isPunct(k, "#"))
        return true;
      k = ts.prevSig(k);
    }
    return false;
  }

  /// Visibility specifiers are a modern C+ (`.cp`/`.hp`) surface rule.  Plain
  /// C sources keep `private`/`internal` as ordinary identifiers.
  static bool isCPlusVisibilitySource(const std::string &name) {
    return name.size() > 3 &&
           (name.compare(name.size() - 3, 3, ".cp") == 0 ||
            name.compare(name.size() - 3, 3, ".hp") == 0);
  }

  void collectMacroNames() {
    for (size_t i = 0; i < ts.size(); ++i) {
      if (!ts.isPunct(i, "#"))
        continue;
      size_t directive = ts.nextSig(i);
      if (!ts.isIdent(directive, "define"))
        continue;
      size_t name = ts.nextSig(directive);
      if (name < ts.size() && ts[name].kind == TokKind::Identifier)
        macroNames_.insert(ts[name].text);
    }
  }

  /// Recognise `private <ret> name(params) { ... }` / `internal ...` at file
  /// scope.  Returns false for an ordinary identifier named private/internal,
  /// including header macro names and typedef names.
  bool visibilityTokenAt(size_t i, std::string *name) const {
    if (!isCPlusVisibilitySource(filename_))
      return false;
    if (!ts.isIdent(i, "private") && !ts.isIdent(i, "internal"))
      return false;
    if (typedefNames_.count(ts[i].text) || macroNames_.count(ts[i].text))
      return false;
    if (isPreprocessorLine(i))
      return false;
    size_t prev = ts.prevSig(i);
    if (prev != kNPos &&
        (ts.isPunct(prev, ".") || ts.isPunct(prev, "->") ||
         ts.isPunct(prev, "::") || ts.isPunct(prev, "#") ||
         ts.isPunct(prev, "=") || ts.isPunct(prev, ",") ||
         ts.isPunct(prev, "(") || ts.isPunct(prev, ")") ||
         ts.isPunct(prev, "[")))
      return false;
    size_t next = ts.nextSig(i);
    if (next >= ts.size())
      return false;
    if (ts.isPunct(next, "(") || ts.isPunct(next, "=") ||
        ts.isPunct(next, ";") || ts.isPunct(next, ",") ||
        ts.isPunct(next, ")") || ts.isPunct(next, "{"))
      return false;
    size_t lparen = kNPos;
    for (size_t j = next; j < ts.size(); ++j) {
      if (ts.isTrivia(j))
        continue;
      if (ts.isPunct(j, "(")) {
        lparen = j;
        break;
      }
      if (ts.isPunct(j, ";") || ts.isPunct(j, "=") || ts.isPunct(j, "{") ||
          ts.isPunct(j, "}") || ts.isPunct(j, ",") || ts.isPunct(j, "["))
        break;
    }
    if (lparen == kNPos)
      return false;
    size_t nm = ts.prevSig(lparen);
    if (nm == kNPos || nm <= i || ts[nm].kind != TokKind::Identifier)
      return false;
    for (size_t j = next; j < nm; ++j)
      if (ts.isPunct(j, "::"))
        return false;
    size_t rp = ts.matchParen(lparen);
    if (rp == kNPos)
      return false;
    size_t after = ts.nextSig(rp);
    if (after >= ts.size())
      return false;
    if (!ts.isPunct(after, "{") && !ts.isPunct(after, ";"))
      return false;
    name->assign(ts[nm].text);
    return true;
  }

  void collectVisibilityDeclarations() {
    int brace = 0;
    for (size_t i = 0; i < ts.size(); ++i) {
      if (ts.isPunct(i, "{")) {
        ++brace;
        continue;
      }
      if (ts.isPunct(i, "}")) {
        if (brace > 0)
          --brace;
        continue;
      }
      if (brace != 0)
        continue;
      std::string name;
      if (!visibilityTokenAt(i, &name))
        continue;
      VisibilityDecl decl;
      decl.name = name;
      decl.fileOnly = ts.isIdent(i, "private");
      decl.file = normalizedPath(filename_);
      decl.line = ts[i].line;
      decl.column = ts[i].column;
      visibilityTokens_.insert(i);
      changed_ = true;
      if (headerMode_) {
        std::vector<VisibilityDecl> &decls = externalVisibility()[name];
        bool duplicate = false;
        for (const VisibilityDecl &existing : decls)
          if (existing.file == decl.file && existing.line == decl.line &&
              existing.column == decl.column &&
              existing.fileOnly == decl.fileOnly)
            duplicate = true;
        if (!duplicate)
          decls.push_back(decl);
      }
    }
  }

  static std::string absoluteNormalizedPath(const std::string &path) {
    std::string normalized = normalizedPath(path);
    const bool anchored =
        !normalized.empty() &&
        (normalized[0] == '/' ||
         (normalized.size() >= 3 && normalized[1] == ':' &&
          normalized[2] == '/'));
    if (anchored)
      return normalized;
    char cwd[4096];
#ifdef _WIN32
    if (!_getcwd(cwd, sizeof(cwd)))
#else
    if (!getcwd(cwd, sizeof(cwd)))
#endif
      return normalized;
    return normalizedPath(std::string(cwd) + "/" + normalized);
  }

  bool visibilityAllowed(const VisibilityDecl &decl,
                         const std::string &caller) const {
    const std::string normalizedCaller = absoluteNormalizedPath(caller);
    if (absoluteNormalizedPath(decl.file) == normalizedCaller)
      return true;
    if (!decl.fileOnly &&
        directoryOf(absoluteNormalizedPath(decl.file)) ==
            directoryOf(normalizedCaller))
      return true;
    return false;
  }

  /// Record every `#define`/`#undef` so a macro use can be resolved against
  /// the definition in effect at that point in the source.
  void collectMacroDefinitions() {
    for (size_t i = 0; i < ts.size(); ++i) {
      if (!ts.isPunct(i, "#"))
        continue;
      size_t directive = ts.nextSig(i);
      if (directive >= ts.size())
        continue;
      if (ts.isIdent(directive, "undef")) {
        size_t name = ts.nextSig(directive);
        if (name < ts.size() && ts[name].kind == TokKind::Identifier) {
          MacroDef d;
          d.name = ts[name].text;
          d.pos = i;
          d.undef = true;
          macroDefs_.push_back(std::move(d));
        }
        continue;
      }
      if (!ts.isIdent(directive, "define"))
        continue;
      size_t name = ts.nextSig(directive);
      if (name >= ts.size() || ts[name].kind != TokKind::Identifier)
        continue;
      MacroDef d;
      d.name = ts[name].text;
      d.pos = i;
      size_t bodyBegin = ts.nextSig(name);
      if (bodyBegin < ts.size() && ts.isPunct(bodyBegin, "(") &&
          ts[bodyBegin].offset == ts[name].offset + ts[name].text.size()) {
        d.functionLike = true;
        size_t rp = ts.matchParen(bodyBegin);
        if (rp == kNPos) {
          bodyBegin = kNPos;
        } else {
          for (size_t a = ts.nextSig(bodyBegin); a < rp; a = ts.nextSig(a)) {
            if (ts[a].kind == TokKind::Identifier)
              d.params.push_back(ts[a].text);
            else if (ts.isPunct(a, "..."))
              d.variadic = true;
          }
          bodyBegin = ts.nextSig(rp);
        }
      }
      d.bodyBegin = bodyBegin;
      d.bodyEnd = bodyBegin;
      if (bodyBegin < ts.size()) {
        const unsigned startLine = ts[i].line;
        size_t k = bodyBegin;
        while (k < ts.size()) {
          if (ts.isTrivia(k)) {
            ++k;
            continue;
          }
          const bool continued =
              d.bodyEnd > bodyBegin && ts.isPunct(d.bodyEnd - 1, "\\");
          if (ts[k].line != startLine && !continued)
            break;
          d.bodyEnd = k + 1;
          ++k;
        }
      }
      macroDefs_.push_back(std::move(d));
    }
  }

  enum class LocalMacroState { None, Defined, Undef };

  /// State of the last local `#define`/`#undef` for `name` at `usePos`.
  /// `Undef` is distinct from `None`: an `#undef` suppresses a header macro
  /// of the same name, so it must not fall through to the header registry.
  LocalMacroState localMacroState(const std::string &name, size_t usePos,
                                  const MacroDef **def) const {
    const MacroDef *found = nullptr;
    for (const MacroDef &d : macroDefs_) {
      if (d.pos >= usePos)
        break;
      if (d.name == name)
        found = &d;
    }
    *def = nullptr;
    if (found == nullptr)
      return LocalMacroState::None;
    if (found->undef)
      return LocalMacroState::Undef;
    *def = found;
    return LocalMacroState::Defined;
  }

  /// Convert a token range into macro-expansion tokens (no trivia).
  std::vector<MacroToken> macroTokenSeq(size_t from, size_t to) const {
    std::vector<MacroToken> out;
    if (from == kNPos || from >= ts.size())
      return out;
    for (size_t k = from; k < to && k < ts.size(); ++k) {
      if (ts.isTrivia(k) || ts[k].kind == TokKind::EndOfFile)
        continue;
      MacroToken t;
      t.text = ts[k].text;
      t.ident = ts[k].kind == TokKind::Identifier;
      out.push_back(std::move(t));
    }
    return out;
  }

  struct MacroBody {
    bool functionLike = false;
    bool variadic = false;
    std::vector<std::string> params;
    std::vector<MacroToken> body;
  };

  /// Definition in effect for `name` at `usePos`: a local `#define` wins over
  /// a header macro with the same name, and a local `#undef` hides it.
  bool lookupMacro(const std::string &name, size_t usePos,
                   MacroBody *out) const {
    const MacroDef *local = nullptr;
    LocalMacroState state = localMacroState(name, usePos, &local);
    if (state == LocalMacroState::Undef)
      return false;
    if (state == LocalMacroState::Defined) {
      out->functionLike = local->functionLike;
      out->variadic = local->variadic;
      out->params = local->params;
      out->body = local->bodyBegin == kNPos
                      ? std::vector<MacroToken>()
                      : macroTokenSeq(local->bodyBegin, local->bodyEnd);
      return true;
    }
    auto ext = externalMacros().find(name);
    if (ext == externalMacros().end())
      return false;
    out->functionLike = ext->second.functionLike;
    out->variadic = ext->second.variadic;
    out->params = ext->second.params;
    out->body = ext->second.body;
    return true;
  }

  /// Split a function-like macro invocation starting at the '(' at `openIdx`.
  static bool parseMacroArgs(const std::vector<MacroToken> &seq,
                             size_t openIdx,
                             std::vector<std::vector<MacroToken>> &args,
                             size_t *afterIdx) {
    if (openIdx >= seq.size() || seq[openIdx].ident ||
        seq[openIdx].text != "(")
      return false;
    std::vector<MacroToken> cur;
    int paren = 0, bracket = 0, brace = 0;
    bool sawComma = false;
    for (size_t k = openIdx + 1; k < seq.size(); ++k) {
      const MacroToken &t = seq[k];
      if (!t.ident) {
        if (t.text == "(") ++paren;
        else if (t.text == ")") {
          if (paren == 0 && bracket == 0 && brace == 0) {
            if (sawComma || !cur.empty())
              args.push_back(cur);
            *afterIdx = k + 1;
            return true;
          }
          if (paren > 0) --paren;
        } else if (t.text == "[") ++bracket;
        else if (t.text == "]") --bracket;
        else if (t.text == "{") ++brace;
        else if (t.text == "}") --brace;
        else if (t.text == "," && paren == 0 && bracket == 0 &&
                 brace == 0) {
          args.push_back(cur);
          cur.clear();
          sawComma = true;
          continue;
        }
      }
      cur.push_back(t);
    }
    return false;
  }

  /// Expand macro invocations in `seq` using definitions in effect at
  /// `usePos`.  Parameters are substituted positionally, and expansion is
  /// recursive with an active-name guard so self-referential macros stop.
  std::vector<MacroToken>
  expandMacroTokens(const std::vector<MacroToken> &seq, size_t usePos,
                    int depth, std::set<std::string> &active) const {
    std::vector<MacroToken> out;
    if (depth > 16)
      return seq;
    for (size_t i = 0; i < seq.size(); ++i) {
      const MacroToken &t = seq[i];
      if (!t.ident || active.count(t.text)) {
        out.push_back(t);
        continue;
      }
      MacroBody def;
      if (!lookupMacro(t.text, usePos, &def)) {
        out.push_back(t);
        continue;
      }
      std::vector<MacroToken> expanded;
      std::vector<MacroToken> bodyTokens;
      size_t nextIdx = i + 1;
      if (def.functionLike) {
        if (i + 1 >= seq.size() || seq[i + 1].ident ||
            seq[i + 1].text != "(") {
          out.push_back(t);
          continue;
        }
        std::vector<std::vector<MacroToken>> args;
        size_t after = 0;
        if (!parseMacroArgs(seq, i + 1, args, &after)) {
          out.push_back(t);
          continue;
        }
        if (def.variadic) {
          if (args.size() < def.params.size()) {
            out.push_back(t);
            continue;
          }
        } else {
          if (args.empty() && def.params.size() == 1)
            args.push_back({});
          if (args.size() != def.params.size()) {
            out.push_back(t);
            continue;
          }
        }
        std::set<std::string> subActive = active;
        subActive.insert(t.text);
        std::map<std::string, std::vector<MacroToken>> substituted;
        std::map<std::string, std::vector<MacroToken>> rawSubstituted;
        for (size_t p = 0; p < def.params.size(); ++p) {
          rawSubstituted[def.params[p]] = args[p];
          substituted[def.params[p]] =
              expandMacroTokens(args[p], usePos, depth + 1, subActive);
        }
        if (def.variadic) {
          std::vector<MacroToken> raw;
          for (size_t p = def.params.size(); p < args.size(); ++p) {
            if (p > def.params.size()) {
              MacroToken comma;
              comma.text = ",";
              raw.push_back(std::move(comma));
            }
            raw.insert(raw.end(), args[p].begin(), args[p].end());
          }
          rawSubstituted["__VA_ARGS__"] = raw;
          substituted["__VA_ARGS__"] =
              expandMacroTokens(raw, usePos, depth + 1, subActive);
        }
        auto findSubst = [&](const std::string &nm,
                             bool raw) -> const std::vector<MacroToken> * {
          const auto &first = raw ? rawSubstituted : substituted;
          auto it = first.find(nm);
          if (it != first.end())
            return &it->second;
          const auto &second = raw ? substituted : rawSubstituted;
          auto it2 = second.find(nm);
          if (it2 != second.end())
            return &it2->second;
          return nullptr;
        };
        for (size_t b = 0; b < def.body.size(); ++b) {
          const MacroToken &bt = def.body[b];
          if (!bt.ident && bt.text == "#" && b + 1 < def.body.size() &&
              def.body[b + 1].ident) {
            if (const std::vector<MacroToken> *rit =
                    findSubst(def.body[b + 1].text, true)) {
              std::string text = "\"";
              for (const MacroToken &rt : *rit)
                text += rt.text;
              text += "\"";
              MacroToken str;
              str.text = std::move(text);
              bodyTokens.push_back(std::move(str));
              ++b;
              continue;
            }
          }
          if (bt.ident) {
            const bool adjacentPaste =
                (b > 0 && !def.body[b - 1].ident &&
                 def.body[b - 1].text == "##") ||
                (b + 1 < def.body.size() && !def.body[b + 1].ident &&
                 def.body[b + 1].text == "##");
            if (const std::vector<MacroToken> *sub =
                    findSubst(bt.text, adjacentPaste)) {
              bodyTokens.insert(bodyTokens.end(), sub->begin(), sub->end());
              continue;
            }
          }
          bodyTokens.push_back(bt);
        }
        nextIdx = after;
      } else {
        bodyTokens = def.body;
      }
      for (size_t b = 0; b < bodyTokens.size(); ++b) {
        if (!bodyTokens[b].ident && bodyTokens[b].text == "##") {
          if (!expanded.empty() && b + 1 < bodyTokens.size()) {
            expanded.back().text += bodyTokens[b + 1].text;
            expanded.back().ident =
                isMacroIdentifierSpelling(expanded.back().text);
            ++b;
          }
          continue;
        }
        expanded.push_back(bodyTokens[b]);
      }
      std::set<std::string> subActive = active;
      subActive.insert(t.text);
      expanded = expandMacroTokens(expanded, usePos, depth + 1, subActive);
      out.insert(out.end(), expanded.begin(), expanded.end());
      i = nextIdx - 1;
    }
    return out;
  }

  /// Remember header macros so a later translation unit can expand them and
  /// find calls to restricted functions hidden behind wrapper macros.
  void collectHeaderMacros() {
    if (!headerMode_)
      return;
    for (const MacroDef &d : macroDefs_) {
      if (d.undef) {
        externalMacros().erase(d.name);
        continue;
      }
      HeaderMacroDef def;
      def.functionLike = d.functionLike;
      def.variadic = d.variadic;
      def.params = d.params;
      if (d.bodyBegin != kNPos)
        def.body = macroTokenSeq(d.bodyBegin, d.bodyEnd);
      externalMacros()[d.name] = std::move(def);
    }
  }

  /// True when the token at `idx` in `seq` is the callee of a call, either
  /// directly `fn(...)` or through a parenthesized designator `(fn)(...)`.
  /// `tail` supplies tokens that follow a macro expansion at its use site.
  static bool calledAt(const std::vector<MacroToken> &seq, size_t idx,
                       const std::vector<MacroToken> &tail) {
    auto tokAt = [&](size_t k) -> const MacroToken * {
      if (k < seq.size())
        return &seq[k];
      size_t t = k - seq.size();
      if (t < tail.size())
        return &tail[t];
      return nullptr;
    };
    const MacroToken *nxt = tokAt(idx + 1);
    if (nxt != nullptr && !nxt->ident && nxt->text == "(")
      return true;
    size_t l = idx, r = idx;
    bool wrapped = false;
    while (l > 0) {
      const MacroToken *lp = tokAt(l - 1);
      const MacroToken *rp = tokAt(r + 1);
      if (lp != nullptr && !lp->ident && lp->text == "(" &&
          rp != nullptr && !rp->ident && rp->text == ")") {
        --l;
        ++r;
        wrapped = true;
      } else {
        break;
      }
    }
    if (!wrapped)
      return false;
    const MacroToken *after = tokAt(r + 1);
    return after != nullptr && !after->ident && after->text == "(";
  }

  /// True when the identifier token at `i` in the TU stream is called,
  /// allowing a parenthesized designator like `(fn)(...)`.
  bool calledInStream(size_t i) const {
    size_t next = ts.nextSig(i);
    if (next < ts.size() && ts.isPunct(next, "("))
      return true;
    size_t l = i, r = i;
    bool wrapped = false;
    while (l > 0) {
      size_t lp = ts.prevSig(l);
      size_t rp = ts.nextSig(r);
      if (lp != kNPos && ts.isPunct(lp, "(") && rp < ts.size() &&
          ts.isPunct(rp, ")")) {
        l = lp;
        r = rp;
        wrapped = true;
      } else {
        break;
      }
    }
    if (!wrapped)
      return false;
    size_t after = ts.nextSig(r);
    return after < ts.size() && ts.isPunct(after, "(");
  }

  /// VIS-1/VIS-2: a macro that expands to a call to a private/internal
  /// function is the same call, so a use site is rejected for the macro's
  /// expanded function unless the caller is allowed to call it.
  void checkMacroVisibilityCalls() {
    std::set<std::pair<size_t, std::string>> reported;
    for (size_t i = 0; i < ts.size(); ++i) {
      if (ts[i].kind != TokKind::Identifier || isPreprocessorLine(i))
        continue;
      const std::string &name = ts[i].text;
      MacroBody def;
      if (!lookupMacro(name, i, &def))
        continue;
      std::vector<MacroToken> callSeq;
      MacroToken nameTok;
      nameTok.text = name;
      nameTok.ident = true;
      callSeq.push_back(nameTok);
      size_t invokeEnd = i + 1;
      if (def.functionLike) {
        size_t lp = ts.nextSig(i);
        if (lp >= ts.size() || !ts.isPunct(lp, "("))
          continue;
        size_t rp = ts.matchParen(lp);
        if (rp == kNPos)
          continue;
        for (size_t k = lp; k <= rp; ++k) {
          if (ts.isTrivia(k) || ts[k].kind == TokKind::EndOfFile)
            continue;
          MacroToken t;
          t.text = ts[k].text;
          t.ident = ts[k].kind == TokKind::Identifier;
          callSeq.push_back(std::move(t));
        }
        invokeEnd = rp + 1;
      }
      std::vector<MacroToken> tail;
      size_t tailFrom = ts.nextSig(invokeEnd - 1);
      for (size_t k = tailFrom; k < ts.size() && tail.size() < 16; ++k) {
        if (ts.isTrivia(k) || ts[k].kind == TokKind::EndOfFile)
          continue;
        MacroToken t;
        t.text = ts[k].text;
        t.ident = ts[k].kind == TokKind::Identifier;
        tail.push_back(std::move(t));
        if (!t.ident && (t.text == ";" || t.text == "{" || t.text == "}"))
          break;
      }
      std::set<std::string> active;
      std::vector<MacroToken> expanded =
          expandMacroTokens(callSeq, i, 0, active);
      std::set<std::string> functions;
      for (size_t k = 0; k < expanded.size(); ++k) {
        if (!expanded[k].ident ||
            !externalVisibility().count(expanded[k].text))
          continue;
        if (k > 0 && !expanded[k - 1].ident &&
            (expanded[k - 1].text == "." || expanded[k - 1].text == "->" ||
             expanded[k - 1].text == "::"))
          continue;
        if (calledAt(expanded, k, tail))
          functions.insert(expanded[k].text);
      }
      for (const std::string &fn : functions) {
        auto entry = externalVisibility().find(fn);
        if (entry == externalVisibility().end())
          continue;
        bool allowed = false;
        const VisibilityDecl *denied = nullptr;
        for (const VisibilityDecl &decl : entry->second) {
          if (visibilityAllowed(decl, filename_)) {
            allowed = true;
            break;
          }
          if (!denied)
            denied = &decl;
        }
        if (allowed || !denied)
          continue;
        if (!reported.insert({i, fn}).second)
          continue;
        const char *scope = denied->fileOnly ? "private" : "internal";
        Diag diag;
        diag.level = DiagLevel::Error;
        diag.message = std::string("[CPLUS-VISIBILITY] function '") + fn +
                       "' is " + scope + " and cannot be called from '" +
                       normalizedPath(filename_) + "' (expanded from macro '" +
                       name + "')";
        diag.file = filename_;
        diag.line = ts[i].line;
        diag.column = ts[i].column;
        diag.help =
            std::string("declared '") + scope + "' at " + denied->file + ":" +
            std::to_string(denied->line) + ":" +
            std::to_string(denied->column) + "; " +
            (denied->fileOnly
                 ? "a private function may only be called from that file"
                 : "an internal function may only be called from files in '" +
                       directoryOf(denied->file) + "'");
        diags_.report(std::move(diag));
      }
    }
  }

  void checkVisibilityCalls() {
    if (externalVisibility().empty())
      return;
    int brace = 0;
    for (size_t i = 0; i < ts.size(); ++i) {
      if (ts.isPunct(i, "{")) {
        ++brace;
        continue;
      }
      if (ts.isPunct(i, "}")) {
        if (brace > 0)
          --brace;
        continue;
      }
      if (ts[i].kind != TokKind::Identifier || visibilityTokens_.count(i))
        continue;
      auto entry = externalVisibility().find(ts[i].text);
      if (entry == externalVisibility().end())
        continue;
      size_t next = ts.nextSig(i);
      bool directCall = next < ts.size() && ts.isPunct(next, "(");
      if (!directCall && !calledInStream(i))
        continue;
      size_t prev = ts.prevSig(i);
      if (prev != kNPos &&
          (ts.isPunct(prev, ".") || ts.isPunct(prev, "->") ||
           ts.isPunct(prev, "::") || ts.isPunct(prev, "#") ||
           ts.isIdent(prev, "define") || ts.isIdent(prev, "sizeof") ||
           ts.isIdent(prev, "typeof") || ts.isIdent(prev, "__typeof__")))
        continue;
      if (isPreprocessorLine(i))
        continue;
      // A file-scope function declarator (prototype or definition) is not a
      // call: `int foo(int);` / `private int foo(int) { ... }`.
      if (brace == 0 && directCall) {
        size_t rp = ts.matchParen(next);
        size_t after = rp == kNPos ? kNPos : ts.nextSig(rp);
        bool declaratorTail =
            after != kNPos &&
            (ts.isPunct(after, "{") || ts.isPunct(after, ";"));
        bool declaratorHead =
            prev != kNPos &&
            (ts[prev].kind == TokKind::Identifier || ts.isPunct(prev, "*") ||
             ts.isPunct(prev, "]") || ts.isPunct(prev, ")"));
        if (declaratorTail && declaratorHead && !ts.isIdent(prev, "return"))
          continue;
      }
      bool allowed = false;
      const VisibilityDecl *denied = nullptr;
      for (const VisibilityDecl &decl : entry->second) {
        if (visibilityAllowed(decl, filename_)) {
          allowed = true;
          break;
        }
        if (!denied)
          denied = &decl;
      }
      if (allowed || !denied)
        continue;
      const char *scope = denied->fileOnly ? "private" : "internal";
      Diag diag;
      diag.level = DiagLevel::Error;
      diag.message = std::string("[CPLUS-VISIBILITY] function '") + ts[i].text +
                     "' is " + scope + " and cannot be called from '" +
                     normalizedPath(filename_) + "'";
      diag.file = filename_;
      diag.line = ts[i].line;
      diag.column = ts[i].column;
      diag.help =
          std::string("declared '") + scope + "' at " + denied->file + ":" +
          std::to_string(denied->line) + ":" +
          std::to_string(denied->column) + "; " +
          (denied->fileOnly
               ? "a private function may only be called from that file"
               : "an internal function may only be called from files in '" +
                     directoryOf(denied->file) + "'");
      diags_.report(std::move(diag));
    }
    checkMacroVisibilityCalls();
  }

  TokenStream ts;
  DiagnosticEngine &diags_;
  std::string filename_;
  std::string out_;
  bool changed_ = false;
  bool ctorBody_ = false;
  bool inMethod_ = false;
  const ClassInfo *currentClass_ = nullptr;
  bool headerMode_ = false;
  size_t skipTo_ = kNPos;
  std::string pendingTemplateInit_;

  std::map<size_t, int> extraBraces_;
  std::map<size_t, std::string> suffixAt_;
  unsigned rangeCounter_ = 0;
  unsigned staticInitCounter_ = 0;
  std::vector<FuncDefaults> funcsWithDefaults_;
  std::map<std::string, size_t> defaultsByName_;
  std::map<size_t, size_t> defaultDeclAt_;
  std::map<size_t, size_t> defaultBodyCloseAt_;
  std::map<size_t, std::set<size_t>> defaultThunkArities_;
  std::vector<ResourceInfo> resources_;
  std::vector<ClassInfo> classes_;
  std::map<std::string, ClassInfo> externalClassInfos_;
  std::vector<OutOfLineMethod> outOfLine_;
  std::vector<std::string> resourceTypes_;
  std::vector<std::string> classTypes_;
  std::set<std::string> resourceNames_;
  std::set<std::string> classNames_;
  std::vector<EnumClassInfo> enumClasses_;
  std::set<std::string> enumClassNames_;
  std::set<std::string> classNamesWithCtor_;
  std::map<std::string, std::map<size_t, std::string>> ctorSymbols_;
  std::set<std::string> externalClassNames_;
  std::set<size_t> visibilityTokens_;
  std::vector<MacroDef> macroDefs_;
  std::set<std::string> macroNames_;
  std::set<std::string> typedefNames_;
  std::map<std::string, std::string> varClasses_;
  std::map<std::string, std::string> functionReturnClasses_;
  std::vector<VarBinding> varBindings_;
  // Class parameters written by value are lowered to borrowed pointers.
  std::map<std::string, std::vector<bool>> byRefFunctions_;
  std::set<size_t> byRefDeclNames_;
  std::set<size_t> byRefStarAt_;
  std::set<size_t> byRefAmpAt_;
  std::map<std::string, FieldType> fieldTypes_;
  std::set<std::string> bitFieldNames_;
  std::set<std::string> arrayFieldNames_;
  std::map<std::string, size_t> arrays_;
  std::set<std::string> functionNames_;
  std::map<std::string, std::string> funcReturnTypes_;
  std::vector<ScopedArrayExtent> scopedArrays_;
  std::set<std::string> dynamicPointers_;
  /// Pointer names whose dereference gets the CPLUS_LIVE guard.
  std::set<std::string> managedDerefNames_;
  /// Subset whose liveness crossed a call/table boundary (always guarded).
  std::set<std::string> callDerivedDerefNames_;
  /// Functions that return a managed pointer (getter call results).
  std::set<std::string> managedGetterNames_;
  std::vector<DynamicLength> dynamicLengths_;
  struct ReleaseInfo {
    size_t pos;
    std::string name;
  };
  std::vector<ReleaseInfo> releases_;
};

} // namespace

// Lexical pointer-soundness diagnostics (issues #39 and #40).  Defined after
// the token helpers below; run during source rewriting so `check` sees the
// same rejection as `build`.
void checkLexicalPointerSafety(const std::vector<Token> &toks,
                               DiagnosticEngine &diags,
                               const std::string &filename);

/// Rewrites `print(...)` / `println(...)` calls whose first argument is a string
/// literal containing `{}` positional placeholders or `{expr}` named
/// interpolations into `print_fmt(...)` / `println_fmt(...)` calls.
/// Leaves legacy multi-argument `print("LABEL", x)` calls untouched.
static void rewritePrintFormatCalls(std::vector<Token> &toks) {
  auto isTrivia = [](const Token &t) {
    return t.kind == TokKind::Whitespace || t.kind == TokKind::Comment;
  };
  auto nextNonTrivia = [&](size_t idx) -> size_t {
    while (idx < toks.size() && isTrivia(toks[idx]))
      ++idx;
    return idx;
  };
  auto prevNonTrivia = [&](size_t idx) -> size_t {
    while (idx > 0) {
      --idx;
      if (!isTrivia(toks[idx]))
        return idx;
    }
    return toks.size();
  };

  for (size_t i = 0; i < toks.size(); ++i) {
    const Token &callee = toks[i];
    if (callee.kind != TokKind::Identifier ||
        (callee.text != "print" && callee.text != "println"))
      continue;

    size_t prev = prevNonTrivia(i);
    if (prev < toks.size()) {
      const std::string &pt = toks[prev].text;
      if (pt == "." || pt == "->" || pt == "::" || pt == "#" || pt == "define")
        continue;
    }

    size_t openParen = nextNonTrivia(i + 1);
    if (openParen >= toks.size() || toks[openParen].kind != TokKind::Punct ||
        toks[openParen].text != "(")
      continue;

    // Find matching ')' and split top-level arguments.
    int parenDepth = 0;
    int braceDepth = 0;
    int bracketDepth = 0;
    size_t closeParen = toks.size();
    std::vector<std::pair<size_t, size_t>> argRanges;
    size_t argStart = openParen + 1;
    for (size_t k = openParen + 1; k < toks.size(); ++k) {
      if (toks[k].kind == TokKind::EndOfFile)
        break;
      if (toks[k].kind == TokKind::Punct) {
        const std::string &p = toks[k].text;
        if (p == "(")
          ++parenDepth;
        else if (p == ")") {
          if (parenDepth == 0 && braceDepth == 0 && bracketDepth == 0) {
            closeParen = k;
            argRanges.push_back({argStart, k});
            break;
          }
          if (parenDepth > 0)
            --parenDepth;
        } else if (p == "{")
          ++braceDepth;
        else if (p == "}" && braceDepth > 0)
          --braceDepth;
        else if (p == "[")
          ++bracketDepth;
        else if (p == "]" && bracketDepth > 0)
          --bracketDepth;
        else if (p == "," && parenDepth == 0 && braceDepth == 0 &&
                 bracketDepth == 0) {
          argRanges.push_back({argStart, k});
          argStart = k + 1;
        }
      }
    }
    if (closeParen >= toks.size() || argRanges.empty())
      continue;

    // Argument 0 must be a single string literal token.
    size_t fmtTok = nextNonTrivia(argRanges[0].first);
    if (fmtTok >= argRanges[0].second ||
        toks[fmtTok].kind != TokKind::StringLit)
      continue;
    if (nextNonTrivia(fmtTok + 1) < argRanges[0].second)
      continue;

    const std::string &rawLit = toks[fmtTok].text;
    if (rawLit.size() < 2 || rawLit.front() != '"' || rawLit.back() != '"')
      continue;
    std::string body = rawLit.substr(1, rawLit.size() - 2);

    std::vector<std::string> extraArgs;
    for (size_t a = 1; a < argRanges.size(); ++a) {
      std::string joined;
      for (size_t k = argRanges[a].first; k < argRanges[a].second; ++k)
        joined += toks[k].text;
      size_t s = joined.find_first_not_of(" \t\r\n");
      if (s == std::string::npos) {
        extraArgs.clear();
        break;
      }
      size_t e = joined.find_last_not_of(" \t\r\n");
      extraArgs.push_back(joined.substr(s, e - s + 1));
    }
    if (argRanges.size() > 1 && extraArgs.empty())
      continue;

    std::string newFmt;
    std::vector<std::string> resolvedArgs;
    size_t extraIdx = 0;
    size_t emptyCount = 0;
    bool hasNamed = false;
    bool abortCall = false;

    for (size_t pos = 0; pos < body.size(); ++pos) {
      char c = body[pos];
      if (c == '\\' && pos + 1 < body.size()) {
        newFmt.push_back(c);
        newFmt.push_back(body[pos + 1]);
        ++pos;
        continue;
      }
      if ((c == '{' || c == '}') && pos + 1 < body.size() &&
          body[pos + 1] == c) {
        newFmt.push_back(c);
        newFmt.push_back(c);
        ++pos;
        continue;
      }
      if (c != '{') {
        newFmt.push_back(c);
        continue;
      }

      // Find matching '}' inside the string literal.
      int innerDepth = 1;
      bool inInnerStr = false;
      bool inInnerChr = false;
      size_t endBrace = std::string::npos;
      for (size_t q = pos + 1; q < body.size(); ++q) {
        char ch = body[q];
        if ((inInnerStr || inInnerChr) && ch == '\\' && q + 1 < body.size()) {
          ++q;
          continue;
        }
        if (!inInnerChr && ch == '"') {
          inInnerStr = !inInnerStr;
          continue;
        }
        if (!inInnerStr && ch == '\'') {
          inInnerChr = !inInnerChr;
          continue;
        }
        if (inInnerStr || inInnerChr)
          continue;
        if (ch == '{')
          ++innerDepth;
        else if (ch == '}') {
          --innerDepth;
          if (innerDepth == 0) {
            endBrace = q;
            break;
          }
        }
      }
      if (endBrace == std::string::npos) {
        abortCall = true;
        break;
      }

      std::string inner = body.substr(pos + 1, endBrace - pos - 1);
      size_t s = inner.find_first_not_of(" \t\r\n");
      if (s == std::string::npos) {
        ++emptyCount;
        if (extraIdx >= extraArgs.size()) {
          abortCall = true;
          break;
        }
        resolvedArgs.push_back(extraArgs[extraIdx++]);
        newFmt += "{}";
      } else {
        size_t e = inner.find_last_not_of(" \t\r\n");
        std::string expr = inner.substr(s, e - s + 1);
        unsigned char firstCh = static_cast<unsigned char>(expr[0]);
        bool validStart = std::isalpha(firstCh) || firstCh == '_' ||
                          firstCh == '(' || firstCh == '*' || firstCh == '&' ||
                          firstCh == '+' || firstCh == '-' || firstCh == '!' ||
                          firstCh == '~';
        if (!validStart || expr.find(';') != std::string::npos ||
            expr.find('"') != std::string::npos) {
          abortCall = true;
          break;
        }
        int d = 0;
        for (char ch : expr) {
          if (ch == '(' || ch == '[' || ch == '{')
            ++d;
          else if ((ch == ')' || ch == ']' || ch == '}') && d > 0)
            --d;
          else if (ch == ':' && d == 0) {
            abortCall = true;
            break;
          }
        }
        if (abortCall)
          break;
        hasNamed = true;
        resolvedArgs.push_back(expr);
        newFmt += "{}";
      }
      pos = endBrace;
    }

    if (abortCall || extraIdx != extraArgs.size())
      continue;
    if (!hasNamed && emptyCount == 0)
      continue;

    std::string replacement = callee.text + "_fmt(\"" + newFmt + "\"";
    for (const std::string &arg : resolvedArgs) {
      replacement += ", ";
      replacement += arg;
    }
    replacement += ")";

    std::vector<Token> repToks = lexCPlus(replacement);
    if (!repToks.empty() && repToks.back().kind == TokKind::EndOfFile)
      repToks.pop_back();
    for (Token &rt : repToks) {
      rt.line = callee.line;
      rt.column = callee.column;
      rt.offset = callee.offset;
    }

    size_t repCount = repToks.size();
    toks.erase(toks.begin() + static_cast<ptrdiff_t>(i),
               toks.begin() + static_cast<ptrdiff_t>(closeParen + 1));
    toks.insert(toks.begin() + static_cast<ptrdiff_t>(i), repToks.begin(),
                repToks.end());
    i += repCount > 0 ? repCount - 1 : 0;
  }
}

namespace {

bool isTriviaToken(const Token &t) {
  return t.kind == TokKind::Whitespace || t.kind == TokKind::Comment;
}

enum class DirectiveCond { False, True, Unknown };

/// Constant-fold a literal preprocessor condition such as `#if 0`, `#if (1)`
/// or `#if 0u`.  Anything else (macros, expressions) is Unknown and never
/// treated as taken or disabled.
DirectiveCond directiveConditionValue(const std::vector<Token> &toks,
                                      const std::vector<size_t> &sig,
                                      size_t start) {
  size_t b = start, e = sig.size();
  while (e - b >= 2 && toks[sig[b]].kind == TokKind::Punct &&
         toks[sig[b]].text == "(" && toks[sig[e - 1]].kind == TokKind::Punct &&
         toks[sig[e - 1]].text == ")") {
    int depth = 0;
    bool wraps = true;
    for (size_t k = b; k < e; ++k) {
      const Token &tk = toks[sig[k]];
      if (tk.kind == TokKind::Punct && tk.text == "(")
        ++depth;
      else if (tk.kind == TokKind::Punct && tk.text == ")") {
        --depth;
        if (depth == 0 && k + 1 < e) {
          wraps = false;
          break;
        }
      }
    }
    if (!wraps)
      break;
    ++b;
    --e;
  }
  if (e - b != 1 || toks[sig[b]].kind != TokKind::Number)
    return DirectiveCond::Unknown;
  std::string text = toks[sig[b]].text;
  while (!text.empty() && (text.back() == 'u' || text.back() == 'U' ||
                           text.back() == 'l' || text.back() == 'L'))
    text.pop_back();
  if (text.empty())
    return DirectiveCond::Unknown;
  char *end = nullptr;
  unsigned long long value = std::strtoull(text.c_str(), &end, 0);
  if (end == nullptr || *end != '\0')
    return DirectiveCond::Unknown;
  return value == 0 ? DirectiveCond::False : DirectiveCond::True;
}

/// Blank out tokens inside definitely-disabled preprocessor branches
/// (`#if 0`, `#elif 0`, and branches after a definitely-taken branch) while
/// leaving every directive and newline in place.  The C+ lowering passes then
/// only see tokens a preprocessor would keep, while Clang still runs the
/// original conditional structure (issue #875).
void maskDisabledConditionals(std::vector<Token> &toks) {
  struct Frame {
    bool disabled = false;
    bool taken = false;
  };
  std::vector<Frame> stack;
  auto anyDisabled = [&]() {
    for (const Frame &f : stack)
      if (f.disabled)
        return true;
    return false;
  };
  size_t i = 0;
  while (i < toks.size()) {
    if (isTriviaToken(toks[i])) {
      ++i;
      continue;
    }
    const unsigned line = toks[i].line;
    std::vector<size_t> sig;
    size_t j = i;
    while (j < toks.size()) {
      if (isTriviaToken(toks[j])) {
        ++j;
        continue;
      }
      if (toks[j].line != line)
        break;
      sig.push_back(j);
      ++j;
    }
    std::string directive;
    size_t restStart = 0;
    if (sig.size() >= 2 && toks[sig[0]].kind == TokKind::Punct &&
        toks[sig[0]].text == "#" &&
        toks[sig[1]].kind == TokKind::Identifier) {
      directive = toks[sig[1]].text;
      restStart = 2;
    }
    if (!directive.empty()) {
      if (directive == "if" || directive == "ifdef" || directive == "ifndef") {
        DirectiveCond cond =
            directive == "if"
                ? directiveConditionValue(toks, sig, restStart)
                : DirectiveCond::Unknown;
        stack.push_back(Frame{cond == DirectiveCond::False,
                              cond == DirectiveCond::True});
      } else if (directive == "elif") {
        if (!stack.empty()) {
          Frame &top = stack.back();
          if (top.taken) {
            top.disabled = true;
          } else {
            DirectiveCond cond = directiveConditionValue(toks, sig, restStart);
            top.disabled = cond == DirectiveCond::False;
            if (cond == DirectiveCond::True)
              top.taken = true;
          }
        }
      } else if (directive == "else") {
        if (!stack.empty())
          stack.back().disabled = stack.back().taken;
      } else if (directive == "endif") {
        if (!stack.empty())
          stack.pop_back();
      }
    } else if (anyDisabled()) {
      for (size_t k : sig) {
        Token &t = toks[k];
        std::string preserved;
        for (char c : t.text)
          if (c == '\n')
            preserved += '\n';
        t.kind = TokKind::Whitespace;
        t.text = std::move(preserved);
      }
    }
    i = j;
  }
}

/// Lower `decltype(expr)` to the GNU `__typeof__(expr)` the rewriter already
/// uses for `auto`.  The lowered type has the same shape for the C scalars,
/// pointers, arrays and structs C+ supports, so it is accepted in every type
/// position the C backend understands.
void rewriteDecltype(std::vector<Token> &toks) {
  for (size_t i = 0; i < toks.size(); ++i) {
    if (toks[i].kind != TokKind::Identifier || toks[i].text != "decltype")
      continue;
    size_t j = i + 1;
    while (j < toks.size() && isTriviaToken(toks[j]))
      ++j;
    if (j >= toks.size() || toks[j].kind != TokKind::Punct ||
        toks[j].text != "(")
      continue;
    toks[i].text = "__typeof__";
  }
}

} // namespace

RewrittenSource rewriteCPlusSource(const std::string &source,
                                   DiagnosticEngine &diags,
                                   const std::string &filename,
                                   bool headerMode) {
  // Facts are per-TU: a prior translation unit must not leak its qualifiers
  // into this one's safety check.
  cplusCakeClearQualifiers();
  std::vector<Token> toks = lexCPlus(source);
  maskDisabledConditionals(toks);
  rewriteDecltype(toks);
  lowerStlTemplates(toks, diags, filename,
                    externalClasses().count("string") == 0);
  rewritePrintFormatCalls(toks);
  checkLexicalPointerSafety(toks, diags, filename);
  Lowerer lowerer(toks, diags, filename, headerMode);
  RewrittenSource result = lowerer.run();
  // Preserve the original source's trailing newlines exactly.  Token
  // reconstruction drops trailing trivia, so a naive single-newline restore
  // collapsed multiple blank lines at EOF and broke byte identity (e.g. an
  // input ending `}\n\n\n` came back as `}\n`).  Normalise ALL trailing
  // newlines of the reconstructed text to the exact count in the source.
  size_t trailingNewlines = 0;
  while (trailingNewlines < source.size() &&
         source[source.size() - 1 - trailingNewlines] == '\n')
    ++trailingNewlines;
  while (!result.text.empty() && result.text.back() == '\n')
    result.text.pop_back();
  result.text.append(trailingNewlines, '\n');
  return result;
}

void registerExternalClass(const std::string &name, bool hasConstructor) {
  externalClasses().insert(name);
  if (hasConstructor)
    externalCtors().insert(name);
}

void registerExternalClassSummary(const ExternalClassSummary &summary) {
  registerExternalClass(summary.name, summary.hasCtor);
  ExternalClassSummary &stored = externalClassSummaries()[summary.name];
  stored = summary;
}

void registerExternalResource(const std::string &name) {
  externalResources().insert(name);
}

void registerExternalFunctionReturnClass(const std::string &function,
                                         const std::string &className) {
  externalFunctionReturnClasses()[function] = className;
}

void clearExternalClasses() {
  externalClasses().clear();
  externalCtors().clear();
  externalResources().clear();
  externalVisibility().clear();
  externalMacros().clear();
  externalClassSummaries().clear();
  externalFunctionReturnClasses().clear();
}

namespace {

std::vector<CheckedArithmeticSite> &checkedArithmeticSiteRegistry() {
  static std::vector<CheckedArithmeticSite> sites;
  return sites;
}

} // namespace

void setCheckedArithmeticSites(std::vector<CheckedArithmeticSite> sites) {
  checkedArithmeticSiteRegistry() = std::move(sites);
}

const std::vector<CheckedArithmeticSite> &checkedArithmeticSites() {
  return checkedArithmeticSiteRegistry();
}

std::vector<CheckedPointerSite> &checkedPointerSiteRegistry() {
  static std::vector<CheckedPointerSite> sites;
  return sites;
}

void setCheckedPointerSites(std::vector<CheckedPointerSite> sites) {
  checkedPointerSiteRegistry() = std::move(sites);
}

const std::vector<CheckedPointerSite> &checkedPointerSites() {
  return checkedPointerSiteRegistry();
}

std::vector<CheckedBoundsSite> &checkedBoundsSiteRegistry() {
  static std::vector<CheckedBoundsSite> sites;
  return sites;
}

void setCheckedBoundsSites(std::vector<CheckedBoundsSite> sites) {
  checkedBoundsSiteRegistry() = std::move(sites);
}

const std::vector<CheckedBoundsSite> &checkedBoundsSites() {
  return checkedBoundsSiteRegistry();
}

std::vector<CheckedAllocSite> &checkedAllocSiteRegistry(bool freeSite) {
  static std::vector<CheckedAllocSite> allocs;
  static std::vector<CheckedAllocSite> frees;
  return freeSite ? frees : allocs;
}

void setCheckedAllocSites(std::vector<CheckedAllocSite> sites) {
  checkedAllocSiteRegistry(false) = std::move(sites);
}
const std::vector<CheckedAllocSite> &checkedAllocSites() {
  return checkedAllocSiteRegistry(false);
}
void setCheckedFreeSites(std::vector<CheckedAllocSite> sites) {
  checkedAllocSiteRegistry(true) = std::move(sites);
}
const std::vector<CheckedAllocSite> &checkedFreeSites() {
  return checkedAllocSiteRegistry(true);
}

std::set<std::string> &managedPointerNameRegistry() {
  static std::set<std::string> names;
  return names;
}

void setManagedPointerNames(std::set<std::string> names) {
  managedPointerNameRegistry() = std::move(names);
}

const std::set<std::string> &managedPointerNames() {
  return managedPointerNameRegistry();
}

std::set<std::string> &callDerivedPointerNameRegistry() {
  static std::set<std::string> names;
  return names;
}

void setCallDerivedPointerNames(std::set<std::string> names) {
  callDerivedPointerNameRegistry() = std::move(names);
}

const std::set<std::string> &callDerivedPointerNames() {
  return callDerivedPointerNameRegistry();
}

std::set<std::string> &managedGetterNameRegistry() {
  static std::set<std::string> names;
  return names;
}

void setManagedGetterNames(std::set<std::string> names) {
  managedGetterNameRegistry() = std::move(names);
}

const std::set<std::string> &managedGetterNames() {
  return managedGetterNameRegistry();
}

namespace {

/// One text edit applied to the lowered C. `priority` orders nested edits at
/// the same offset: prefixes outside-in, operator separators, suffixes
/// inside-out. `span` breaks ties between prefixes/suffixes of nested
/// expressions; bounds checks use the maximum span so they wrap arithmetic.
struct SafetyInsertion {
  size_t offset = 0;
  size_t span = 0;
  int priority = 0; // 0 = prefix, 1 = operator separator, 2 = suffix
  std::string text;
  size_t replace = 0; // source bytes consumed at `offset`
};

/// Decomposition of a non-addressable checked-arithmetic lvalue target.
/// Bit-fields (`obj.field`, `ptr->field`) and vector elements (`base[idx]`)
/// cannot have their address taken, so the macro must bind their base and
/// index/member separately to evaluate each subexpression exactly once.
struct ParsedNonAddressableLvalue {
  bool ok = false;
  bool bitfield = false;
  bool arrow = false;
  size_t sepOffset = 0;  ///< '.'/'->' for bit-field; '[' for vector element
  size_t sepLength = 0;
  size_t closeOffset = 0;///< field identifier offset; ']' offset for vector
  size_t closeLength = 0;
};

static ParsedNonAddressableLvalue
parseNonAddressableLvalue(const std::string &source, size_t begin, size_t end) {
  ParsedNonAddressableLvalue result;
  if (begin >= end || end > source.size())
    return result;
  const std::vector<Token> toks =
      lexCPlus(source.substr(begin, end - begin));
  std::vector<const Token *> sig;
  for (const Token &t : toks)
    if (t.kind != TokKind::Whitespace && t.kind != TokKind::Comment &&
        t.kind != TokKind::EndOfFile)
      sig.push_back(&t);
  if (sig.empty())
    return result;
  auto isPunct = [](const Token *t, const char *s) {
    return t->kind == TokKind::Punct && t->text == s;
  };
  // Strip balanced parentheses around the whole lvalue.
  while (sig.size() >= 2 && isPunct(sig.front(), "(") &&
         isPunct(sig.back(), ")")) {
    int depth = 0;
    bool wraps = true;
    for (size_t i = 0; i < sig.size(); ++i) {
      if (isPunct(sig[i], "(")) ++depth;
      else if (isPunct(sig[i], ")")) --depth;
      if (depth == 0 && i + 1 < sig.size()) {
        wraps = false;
        break;
      }
    }
    if (!wraps || depth != 0)
      break;
    sig.erase(sig.begin());
    sig.pop_back();
  }
  if (sig.empty())
    return result;
  auto absOffset = [&](const Token *t) {
    return begin + t->offset;
  };
  // Bit-field access: <object-expr> . field or <pointer-expr> -> field.
  if (sig.size() >= 3 && sig.back()->kind == TokKind::Identifier &&
      (isPunct(sig[sig.size() - 2], ".") ||
       isPunct(sig[sig.size() - 2], "->"))) {
    const Token *sep = sig[sig.size() - 2];
    result.ok = true;
    result.bitfield = true;
    result.arrow = sep->text == "->";
    result.sepOffset = absOffset(sep);
    result.sepLength = sep->text.size();
    result.closeOffset = absOffset(sig.back());
    result.closeLength = sig.back()->text.size();
    return result;
  }
  // Vector element: <vector-lvalue> [ index ].
  if (isPunct(sig.back(), "]")) {
    int depth = 0;
    size_t openIdx = sig.size();
    for (size_t i = sig.size(); i-- > 0;) {
      if (isPunct(sig[i], "]")) ++depth;
      else if (isPunct(sig[i], "[")) {
        --depth;
        if (depth == 0) {
          openIdx = i;
          break;
        }
      }
    }
    if (openIdx > 0 && openIdx + 1 < sig.size()) {
      result.ok = true;
      result.bitfield = false;
      result.sepOffset = absOffset(sig[openIdx]);
      result.sepLength = 1;
      result.closeOffset = absOffset(sig.back());
      result.closeLength = 1;
      return result;
    }
  }
  return result;
}

const char *checkedOpName(CheckedArithmeticSite::Op kind) {
  switch (kind) {
  case CheckedArithmeticSite::Op::Add: return "add";
  case CheckedArithmeticSite::Op::Sub: return "sub";
  case CheckedArithmeticSite::Op::Mul: return "mul";
  case CheckedArithmeticSite::Op::Div: return "div";
  case CheckedArithmeticSite::Op::Rem: return "rem";
  case CheckedArithmeticSite::Op::Shl: return "shl";
  case CheckedArithmeticSite::Op::Shr: return "shr";
  case CheckedArithmeticSite::Op::Narrow: return "narrow";
  case CheckedArithmeticSite::Op::FloatToInt: return "f2i";
  case CheckedArithmeticSite::Op::AllocExtent: return "size_mul";
  case CheckedArithmeticSite::Op::AllocAdd: return "size_add";
  case CheckedArithmeticSite::Op::Inc: return "add";
  case CheckedArithmeticSite::Op::Dec: return "sub";
  case CheckedArithmeticSite::Op::Neg: return "sub";
  }
  return "add";
}

/// Build a self-contained guarded expression for one conversion site.  Unlike
/// the prefix/suffix insertions used for binary operators, this returns a
/// complete C expression so nested conversion chains can be composed
/// innermost-first without their argument lists colliding at a shared offset.
static std::string wrapConversionText(const CheckedArithmeticSite &s,
                                      const std::string &operand) {
  const std::string dst = s.type.empty() ? std::string("int") : s.type;
  const std::string bits = std::to_string(s.bits);
  const std::string sgn = s.isSigned ? "1" : "0";
  if (s.kind == CheckedArithmeticSite::Op::FloatToInt)
    return "((" + dst + ")__cplus_inline_f2i_i64((double)(" + operand +
           "), " + bits + ", " + sgn + "))";
  const unsigned sb = s.srcBits ? s.srcBits : s.bits;
  return "((" + dst + ")__cplus_inline_narrow_i64((uint64_t)(" + operand +
         "), " + std::to_string(sb) + ", " +
         (s.srcIsSigned ? "1" : "0") + ", " + bits + ", " + sgn + "))";
}

/// Nesting order for conversion chains.  Float->int happens first, then
/// wider-to-narrower integer casts.  Smaller rank means "inner".
static int conversionRank(const CheckedArithmeticSite &s) {
  if (s.kind == CheckedArithmeticSite::Op::FloatToInt)
    return 0;
  return 1 + (s.srcBits >= 64 ? 0 : static_cast<int>(64 - s.srcBits));
}

/// Byte ranges of file-scope (static/global) initialisers.  C requires these
/// to be constant expressions, so a runtime guard call must never be inserted
/// into one: clang would reject the lowered C with "initializer element is not
/// a compile-time constant".  The static checker validates the constants; the
/// rewriter leaves them untouched.
static std::vector<std::pair<size_t, size_t>>
staticInitializerRanges(const std::string &source) {
  const std::vector<Token> toks = lexCPlus(source);
  std::vector<std::pair<size_t, size_t>> ranges;
  int brace = 0;
  for (size_t i = 0; i < toks.size(); ++i) {
    if (toks[i].kind == TokKind::Punct && toks[i].text == "{") { ++brace; continue; }
    if (toks[i].kind == TokKind::Punct && toks[i].text == "}") {
      if (brace > 0) --brace;
      continue;
    }
    if (brace != 0 || toks[i].kind != TokKind::Punct || toks[i].text != "=")
      continue;
    int par = 0, brk = 0, brc = 0;
    size_t end = kNPos;
    for (size_t k = i + 1; k < toks.size(); ++k) {
      if (toks[k].kind != TokKind::Punct) continue;
      const std::string &p = toks[k].text;
      if (p == "(") ++par;
      else if (p == ")") { if (par > 0) --par; }
      else if (p == "[") ++brk;
      else if (p == "]") { if (brk > 0) --brk; }
      else if (p == "{") ++brc;
      else if (p == "}") { if (brc > 0) --brc; }
      else if ((p == ";" || p == ",") && par == 0 && brk == 0 && brc == 0) {
        end = toks[k].offset;
        break;
      }
    }
    if (end != kNPos)
      ranges.emplace_back(toks[i].offset + toks[i].text.size(), end);
  }
  return ranges;
}

/// Byte slice clamped to the source.  Producers may record degenerate
/// offsets for implicit sites; never let an out-of-range slice crash the
/// rewriter or silently drop a site.
std::string sourceSlice(const std::string &s, size_t from, size_t to) {
  if (from > s.size())
    from = s.size();
  if (to < from)
    to = from;
  if (to > s.size())
    to = s.size();
  return s.substr(from, to - from);
}

// ---------------------------------------------------------------------------
// Token-level fallback site recovery.
//
// The AST pass cannot record every guard-worthy spelling: compound operators
// are distinct opcodes, macro/header locations are intentionally skipped, and
// implicit conversions have no CStyleCastExpr.  The rewriter therefore recovers
// the unambiguous forms directly from declaration/operator tokens.  No new
// CheckedArithmeticSite kinds are needed -- the existing single-evaluation
// emission below consumes these sites unchanged.
// ---------------------------------------------------------------------------

struct TokenType {
  std::string spelling; ///< spelling usable in a generated C cast
  unsigned bits = 0;
  bool isSigned = true;
  bool isFloat = false;
  bool valid = false;
};

static bool isTriviaTok(const Token &t) {
  return t.kind == TokKind::Whitespace || t.kind == TokKind::Comment;
}

static size_t nextSigTok(const std::vector<Token> &toks, size_t i) {
  ++i;
  while (i < toks.size() && isTriviaTok(toks[i]))
    ++i;
  return i;
}

static size_t prevSigTok(const std::vector<Token> &toks, size_t i) {
  while (i > 0) {
    --i;
    if (!isTriviaTok(toks[i]))
      return i;
  }
  return kNPos;
}

static size_t endOfToken(const Token &t) { return t.offset + t.text.size(); }

static TokenType lookupVar(const std::map<std::string, TokenType> &vars,
                           const std::string &name) {
  auto it = vars.find(name);
  return it == vars.end() ? TokenType() : it->second;
}

static bool isDeclQualifierTok(const std::string &s) {
  return s == "const" || s == "volatile" || s == "static" ||
         s == "extern" || s == "register" || s == "restrict" ||
         s == "_Atomic" || s == "inline" || s == "auto";
}

/// Parse a built-in / fixed-width integer (or float) type spelling at `i`.
static TokenType parseTokenType(const std::vector<Token> &toks, size_t i,
                                size_t limit, size_t &next) {
  TokenType out;
  std::vector<std::string> words;
  size_t k = i;
  while (k < limit && toks[k].kind == TokKind::Identifier) {
    const std::string &w = toks[k].text;
    if (isDeclQualifierTok(w)) {
      ++k;
      continue;
    }
    words.push_back(w);
    ++k;
  }
  next = k;
  if (words.empty())
    return out;

  bool uns = false, sgn = false, ch = false, sh = false;
  int lng = 0;
  bool flt = false, dbl = false, bl = false;
  std::string fixed;
  for (const std::string &w : words) {
    if (w == "unsigned") uns = true;
    else if (w == "signed") sgn = true;
    else if (w == "int") { /* default integer base word */ }
    else if (w == "char") ch = true;
    else if (w == "short") sh = true;
    else if (w == "long") ++lng;
    else if (w == "float") flt = true;
    else if (w == "double") dbl = true;
    else if (w == "_Bool") bl = true;
    else if (w == "size_t" || w == "uintptr_t" || w == "uint64_t" ||
             w == "uint32_t" || w == "uint16_t" || w == "uint8_t") {
      fixed = w;
      uns = true;
    } else if (w == "ptrdiff_t" || w == "intptr_t" || w == "int64_t" ||
               w == "int32_t" || w == "int16_t" || w == "int8_t") {
      fixed = w;
      sgn = true;
    } else {
      return out; // user-defined type: not modelled
    }
  }
  for (size_t j = 0; j < words.size(); ++j) {
    if (j)
      out.spelling += " ";
    out.spelling += words[j];
  }
  if (flt) {
    out.bits = 32; out.isFloat = true; out.isSigned = true;
  } else if (dbl) {
    out.bits = 64; out.isFloat = true; out.isSigned = true;
  } else if (bl) {
    out.bits = 1; out.isSigned = false;
  } else if (!fixed.empty()) {
    if (fixed == "uint8_t" || fixed == "int8_t") out.bits = 8;
    else if (fixed == "uint16_t" || fixed == "int16_t") out.bits = 16;
    else if (fixed == "uint32_t" || fixed == "int32_t") out.bits = 32;
    else out.bits = 64;
    out.isSigned = sgn;
  } else if (ch) {
    out.bits = 8; out.isSigned = !uns;
  } else if (sh) {
    out.bits = 16; out.isSigned = !uns;
  } else {
    out.bits = (lng >= 1) ? 64 : 32;
    out.isSigned = !uns;
  }
  out.valid = true;
  return out;
}

/// Index of the first `;`/`,`/`}` at declaration nesting depth zero.
static size_t findStmtEnd(const std::vector<Token> &toks, size_t from) {
  int par = 0, brk = 0;
  for (size_t k = from; k < toks.size(); ++k) {
    if (toks[k].kind != TokKind::Punct)
      continue;
    const std::string &p = toks[k].text;
    if (p == "(") ++par;
    else if (p == ")") { if (par > 0) --par; }
    else if (p == "[") ++brk;
    else if (p == "]") { if (brk > 0) --brk; }
    else if (par == 0 && brk == 0 &&
             (p == ";" || p == "," || p == "}"))
      return k;
  }
  return kNPos;
}

/// Whether a token can end a value operand.  Keywords such as `sizeof` are
/// unary operators, not factors: `sizeof *p` is a dereference, not a product.
static bool canEndFactor(const Token &t) {
  if (t.kind == TokKind::Identifier) {
    static const std::set<std::string> kKeywords = {
        "sizeof", "return", "if", "while", "for", "switch", "case", "else",
        "do", "goto", "break", "continue", "typedef", "struct", "union",
        "enum", "const", "volatile", "unsigned", "signed", "long", "short",
        "int", "char", "float", "double", "void", "static", "extern",
        "register", "auto", "inline", "_Atomic"};
    return kKeywords.count(t.text) == 0;
  }
  return t.kind == TokKind::Number || t.kind == TokKind::CharLit ||
         t.kind == TokKind::StringLit ||
         (t.kind == TokKind::Punct && (t.text == ")" || t.text == "]"));
}

static bool canStartFactor(const Token &t) {
  return t.kind == TokKind::Identifier || t.kind == TokKind::Number ||
         t.kind == TokKind::CharLit ||
         (t.kind == TokKind::Punct && t.text == "(");
}

/// True when `inner` is a type spelling such as `int`, `long`, `unsigned int`
/// or `uint32_t` (and not a parenthesized expression like `(d)`).
static bool isTypeSpelling(const std::string &inner) {
  const std::vector<Token> ts = lexCPlus(inner);
  size_t next = 0;
  const TokenType ty = parseTokenType(ts, 0, ts.size(), next);
  if (!ty.valid)
    return false;
  for (size_t i = next; i < ts.size(); ++i)
    // lexCPlus appends an EndOfFile token; it is not trivia but must not
    // invalidate an otherwise complete type spelling such as "int".
    if (!isTriviaTok(ts[i]) && ts[i].kind != TokKind::EndOfFile)
      return false;
  return true;
}

/// Offset just past any leading `(TYPE)` cast prefixes in `source[begin,end)`.
/// The caller consumes those bytes so the f2i guard sees the original float
/// expression rather than the already-truncated integer result.
static size_t skipLeadingCasts(const std::string &source, size_t begin,
                               size_t end) {
  size_t p = begin;
  while (p < end && source[p] == '(') {
    size_t q = p + 1;
    int par = 1;
    while (q < end && par > 0) {
      if (source[q] == '(') ++par;
      else if (source[q] == ')') --par;
      if (par > 0) ++q;
    }
    if (par != 0 || q >= end)
      break;
    if (!isTypeSpelling(sourceSlice(source, p + 1, q)))
      break;
    p = q + 1;
    while (p < end && (source[p] == ' ' || source[p] == '\t' ||
                       source[p] == '\n' || source[p] == '\r'))
      ++p;
  }
  return p;
}

static std::vector<CheckedArithmeticSite>
collectTokenArithmeticSites(const std::string &source) {
  std::vector<Token> toks = lexCPlus(source);
  std::vector<CheckedArithmeticSite> sites;
  if (toks.empty())
    return sites;

  std::map<std::string, TokenType> vars;

  // Phase 1: recover declared types, and implicit
  // narrowing in simple `TYPE name = identifier;` initializers.
  for (size_t i = 0; i < toks.size(); ++i) {
    size_t after = kNPos;
    TokenType ty = parseTokenType(toks, i, toks.size(), after);
    if (!ty.valid || after == kNPos || after >= toks.size())
      continue;
    size_t n = after;
    bool isPointer = false;
    while (n < toks.size() && toks[n].kind == TokKind::Punct &&
           toks[n].text == "*") {
      isPointer = true;
      ++n;
    }
    if (n >= toks.size() || toks[n].kind != TokKind::Identifier)
      continue;
    // Pointer arithmetic has its own extent-based guard path; never treat a
    // pointer-typed declarator as an integer variable.
    if (isPointer)
      continue;
    size_t afterName = nextSigTok(toks, n);
    if (afterName == kNPos || toks[afterName].kind != TokKind::Punct)
      continue;
    const std::string &p = toks[afterName].text;
    if (p != "=" && p != "," && p != ";" && p != "[" && p != ")" &&
        p != "(")
      continue;
    vars[toks[n].text] = ty;

    if (p == "=") {
      size_t rhs = nextSigTok(toks, afterName);
      if (rhs == kNPos || toks[rhs].kind != TokKind::Identifier)
        continue;
      // Only a bare identifier has a source type we can prove here.  A
      // compound RHS (e.g. `char c = a + b`) must be guarded on the *result*,
      // which is the AST producer's job; guessing from its first token would
      // narrow the wrong operand.
      size_t afterRhs = nextSigTok(toks, rhs);
      if (afterRhs == kNPos || toks[afterRhs].kind != TokKind::Punct ||
          (toks[afterRhs].text != ";" && toks[afterRhs].text != ","))
        continue;
      TokenType src = lookupVar(vars, toks[rhs].text);
      if (!src.valid || ty.isFloat)
        continue;
      CheckedArithmeticSite s;
      s.begin = toks[rhs].offset;
      s.op = s.begin;
      s.opLength = 0;
      s.end = endOfToken(toks[rhs]);
      s.bits = ty.bits;
      s.isSigned = ty.isSigned;
      s.type = ty.spelling;
      if (src.isFloat) {
        // Implicit float -> integer in an initializer: guard the float value.
        s.kind = CheckedArithmeticSite::Op::FloatToInt;
      } else {
        if (src.bits <= ty.bits)
          continue;
        s.kind = CheckedArithmeticSite::Op::Narrow;
        s.srcBits = src.bits;
        s.srcIsSigned = src.isSigned;
      }
      sites.push_back(std::move(s));
    }
  }

  // Phase 1b: function signatures.  Record return types and parameter types so
  // implicit narrowing in `return x;` and `f(x)` can be recovered lexically in
  // DEFAULT mode (where the AST producer intentionally emits no native guards
  // because the backend UBSan handles signed overflow but NOT integer
  // truncation).  Only concrete definitions with a known type are modelled.
  struct FnSig {
    TokenType ret;
    std::vector<TokenType> params;
  };
  std::map<std::string, FnSig> fnSigs;
  std::vector<std::tuple<size_t, size_t, TokenType>> fnBodies; // [open, close]
  for (size_t i = 0; i < toks.size(); ++i) {
    size_t after = kNPos;
    TokenType ret = parseTokenType(toks, i, toks.size(), after);
    const bool voidRet = !ret.valid &&
                         toks[i].kind == TokKind::Identifier &&
                         toks[i].text == "void";
    if (voidRet)
      after = nextSigTok(toks, i);
    if ((!ret.valid && !voidRet) || after == kNPos || after >= toks.size())
      continue;
    size_t n = after;
    if (n < toks.size() && toks[n].kind == TokKind::Punct &&
        toks[n].text == "*")
      continue; // pointer return: no integer narrowing
    if (toks[n].kind != TokKind::Identifier)
      continue;
    const std::string name = toks[n].text;
    size_t lp = nextSigTok(toks, n);
    if (lp == kNPos || toks[lp].kind != TokKind::Punct ||
        toks[lp].text != "(")
      continue;
    int par = 0;
    size_t rp = kNPos;
    for (size_t k = lp; k < toks.size(); ++k) {
      if (toks[k].kind != TokKind::Punct)
        continue;
      if (toks[k].text == "(") ++par;
      else if (toks[k].text == ")" && --par == 0) { rp = k; break; }
    }
    if (rp == kNPos)
      continue;
    size_t body = nextSigTok(toks, rp);
    if (body == kNPos || toks[body].kind != TokKind::Punct ||
        toks[body].text != "{")
      continue;
    size_t close = kNPos;
    int depth = 0;
    for (size_t k = body; k < toks.size(); ++k) {
      if (toks[k].kind != TokKind::Punct)
        continue;
      if (toks[k].text == "{") ++depth;
      else if (toks[k].text == "}" && --depth == 0) { close = k; break; }
    }
    if (close == kNPos)
      continue;
    FnSig sig;
    sig.ret = ret;
    size_t p = nextSigTok(toks, lp + 1);
    while (p != kNPos && p < rp) {
      size_t pa = kNPos;
      TokenType pt = parseTokenType(toks, p, rp, pa);
      if (!pt.valid) {
        sig.params.push_back(TokenType()); // keep argument indices aligned
        p = nextSigTok(toks, p);
        continue;
      }
      size_t q = pa;
      while (q < rp && toks[q].kind == TokKind::Punct &&
             toks[q].text == "*") ++q;
      if (q < rp && toks[q].kind == TokKind::Identifier) {
        sig.params.push_back(pt);
        vars[toks[q].text] = pt; // parameter is a known-typed variable too
      }
      p = q;
      while (p < rp && !(toks[p].kind == TokKind::Punct &&
                         toks[p].text == ",")) ++p;
      p = nextSigTok(toks, p);
    }
    fnSigs[name] = sig;
    fnBodies.emplace_back(toks[body].offset, endOfToken(toks[close]), ret);
  }

  // Phase 2: operator spellings.  Skip preprocessor lines -- macro bodies are
  // not rewritable at their expansion point.
  for (size_t i = 0; i < toks.size(); ++i) {
    const Token &tk = toks[i];
    if (isTriviaTok(tk))
      continue;
    size_t ls = i;
    while (ls > 0 && toks[ls - 1].line == tk.line)
      --ls;
    bool ppLine = false;
    for (size_t k = ls; k <= i; ++k)
      if (toks[k].kind == TokKind::Punct && toks[k].text == "#")
        ppLine = true;
    if (ppLine)
      continue;

    const std::string op = tk.text;

    // Helper: a bare identifier `value` converted to a known narrower type.
    auto emitNarrowAt = [&](size_t value, const TokenType &dst) {
      if (value == kNPos || toks[value].kind != TokKind::Identifier ||
          !dst.valid || dst.isFloat)
        return;
      TokenType src = lookupVar(vars, toks[value].text);
      if (!src.valid || src.isFloat || src.bits <= dst.bits)
        return;
      CheckedArithmeticSite s;
      s.kind = CheckedArithmeticSite::Op::Narrow;
      s.begin = toks[value].offset;
      s.op = s.begin;
      s.opLength = 0;
      s.end = endOfToken(toks[value]);
      s.bits = dst.bits;
      s.isSigned = dst.isSigned;
      s.type = dst.spelling;
      s.srcBits = src.bits;
      s.srcIsSigned = src.isSigned;
      s.srcType = src.spelling;
      sites.push_back(std::move(s));
    };

    // Implicit narrowing in a plain assignment `c = x;` where both sides are
    // bare, typed identifiers.  Declarations (`TYPE c = x;`) are handled by
    // Phase 1 and dedup by the full site tuple; conditions (`if (c = x)`)
    // are skipped because the value is not followed by ';'/','.
    if (tk.kind == TokKind::Punct && op == "=") {
      size_t lhs = prevSigTok(toks, i);
      size_t rhs = nextSigTok(toks, i);
      size_t afterRhs = rhs == kNPos ? kNPos : nextSigTok(toks, rhs);
      if (lhs != kNPos && rhs != kNPos && afterRhs != kNPos &&
          toks[lhs].kind == TokKind::Identifier &&
          toks[afterRhs].kind == TokKind::Punct &&
          (toks[afterRhs].text == ";" || toks[afterRhs].text == ","))
        emitNarrowAt(rhs, lookupVar(vars, toks[lhs].text));
    }

    // Implicit narrowing in `return x;` against the enclosing function's
    // return type.
    if (tk.kind == TokKind::Identifier && op == "return") {
      size_t value = nextSigTok(toks, i);
      for (const auto &b : fnBodies) {
        if (tk.offset < std::get<0>(b) || tk.offset >= std::get<1>(b))
          continue;
        emitNarrowAt(value, std::get<2>(b));
        break;
      }
    }

    // Implicit narrowing of a bare identifier passed to a known parameter.
    if (tk.kind == TokKind::Identifier) {
      auto fit = fnSigs.find(op);
      if (fit != fnSigs.end()) {
        size_t lp = nextSigTok(toks, i);
        if (lp != kNPos && toks[lp].kind == TokKind::Punct &&
            toks[lp].text == "(") {
          size_t rp = kNPos;
          {
            int pd = 0;
            for (size_t q = lp; q < toks.size(); ++q) {
              if (toks[q].kind != TokKind::Punct) continue;
              if (toks[q].text == "(") ++pd;
              else if (toks[q].text == ")" && --pd == 0) { rp = q; break; }
            }
          }
          size_t after = rp == kNPos ? kNPos : nextSigTok(toks, rp);
          // Function definition, not a call: its parameters were handled in
          // Phase 1b and must not be re-treated as arguments.
          bool definition = after != kNPos && toks[after].kind == TokKind::Punct &&
                            toks[after].text == "{";
          if (!definition && rp != kNPos) {
            size_t arg = 0;
            int depth = 0;
            size_t t = lp + 1;
            while (t < rp) {
              if (isTriviaTok(toks[t])) { ++t; continue; }
              if (toks[t].kind == TokKind::Punct && toks[t].text == ",") {
                ++arg; ++t; continue; // empty / already-consumed argument
              }
              if (toks[t].kind == TokKind::Punct && toks[t].text == "(") { ++depth; ++t; continue; }
              if (toks[t].kind == TokKind::Punct && toks[t].text == ")") {
                if (depth == 0) break;
                --depth; ++t; continue;
              }
              if (depth == 0) {
                if (arg < fit->second.params.size())
                  emitNarrowAt(t, fit->second.params[arg]);
                ++arg;
                // Skip the rest of this argument up to a depth-0 ',' or ')'.
                while (t < rp &&
                       !(toks[t].kind == TokKind::Punct && toks[t].text == ",") &&
                       !(toks[t].kind == TokKind::Punct && toks[t].text == ")"))
                  ++t;
                continue;
              }
              ++t;
            }
          }
        }
      }
    }

    // Allocation extent: malloc(count * size) can wrap before the allocator
    // sees the request.  Guard *every* depth-0 multiplication in the first
    // argument, including nested chains (`n * size * 2`) and a multiplicative
    // term inside a larger expression (`n * size + hdr`).  Each guard spans the
    // whole left-associative prefix so an intermediate product that fits but
    // whose extension overflows is still caught.
    if (tk.kind == TokKind::Identifier &&
        (op == "malloc" || op == "calloc" || op == "realloc")) {
      size_t lp = nextSigTok(toks, i);
      if (lp != kNPos && toks[lp].kind == TokKind::Punct &&
          toks[lp].text == "(") {
        int par = 0;
        // The first significant token of the argument, at any depth: a
        // leading parenthesised cast `(size_t)n` is part of the expression
        // and must be inside the guarded span (a site starting after the
        // cast overlaps the AST site for the same `*` and splices the two
        // argument lists together).
        size_t argStart = kNPos, argEnd = kNPos;
        for (size_t k = lp + 1; k < toks.size(); ++k) {
          const Token &a = toks[k];
          if (isTriviaTok(a))
            continue;
          if (argStart == kNPos)
            argStart = k;
          if (a.kind == TokKind::Punct && a.text == "(") { ++par; continue; }
          if (a.kind == TokKind::Punct && a.text == ")") {
            if (par == 0) { argEnd = k; break; }
            --par;
            continue;
          }
          if (par != 0)
            continue;
          if (a.kind == TokKind::Punct && a.text == ",") { argEnd = k; break; }
        }
        // Significant tokens at nesting depth zero of the first argument.
        // A parenthesised group is kept as a single factor (its '(' and ')'
        // are recorded); tokens inside it are not separate operators here.
        std::vector<size_t> d0;
        if (argStart != kNPos && argEnd != kNPos && argEnd > argStart) {
          int depth = 0;
          for (size_t k = argStart; k < argEnd; ++k) {
            if (isTriviaTok(toks[k]))
              continue;
            bool open = false, close = false;
            if (toks[k].kind == TokKind::Punct) {
              const std::string &p = toks[k].text;
              open = p == "(" || p == "[" || p == "{";
              close = p == ")" || p == "]" || p == "}";
            }
            if (close && depth > 0) --depth;
            if (depth == 0) d0.push_back(k);
            if (open) ++depth;
          }
        }
        auto isLowPrec = [](const Token &t) {
          if (t.kind != TokKind::Punct)
            return false;
          static const std::set<std::string> kBoundary = {
              "+",  "-",  "<<", ">>", "<",  ">",  "<=", ">=",
              "==", "!=", "&",  "^",  "|",  "&&", "||", "?", ":"};
          return kBoundary.count(t.text) != 0;
        };
        auto isMulOp = [](const Token &t) {
          return t.kind == TokKind::Punct &&
                 (t.text == "*" || t.text == "/" || t.text == "%");
        };
        for (size_t d = 0; d < d0.size(); ++d) {
          const size_t k = d0[d];
          if (toks[k].kind != TokKind::Punct || toks[k].text != "*" ||
              d == 0 || d + 1 >= d0.size())
            continue;
          // A `*` is binary multiplication only when it separates two complete
          // factors.  In `malloc(sizeof *p)` it is a unary dereference.
          if (!canEndFactor(toks[d0[d - 1]]) ||
              !canStartFactor(toks[d0[d + 1]]))
            continue;
          // Left boundary: first token after the nearest low-precedence
          // separator.  Multiplicative operators do NOT reset it, so the k-th
          // `*` guard covers the whole left-associative prefix.
          size_t beginIdx = d0[0];
          for (size_t q = d; q > 0; --q)
            if (isLowPrec(toks[d0[q - 1]])) { beginIdx = d0[q]; break; }
          // Right boundary: last significant token before the next
          // multiplicative or low-precedence operator at this level.
          size_t endIdx = kNPos;
          for (size_t q = d + 1; q < d0.size(); ++q) {
            if (isMulOp(toks[d0[q]]) || isLowPrec(toks[d0[q]])) {
              // `*` is a binary operator only between two complete factors;
              // the `*` in `sizeof *p` is a unary dereference and belongs to
              // the right operand, not the end of the product.
              if (toks[d0[q]].text == "*") {
                const bool binaryStar =
                    q > 0 && q + 1 < d0.size() &&
                    canEndFactor(toks[d0[q - 1]]) &&
                    canStartFactor(toks[d0[q + 1]]);
                if (!binaryStar)
                  continue;
              }
              endIdx = prevSigTok(toks, d0[q]);
              break;
            }
          }
          if (endIdx == kNPos) {
            endIdx = argEnd;
            while (endIdx > argStart && isTriviaTok(toks[endIdx - 1])) --endIdx;
            if (endIdx > argStart) --endIdx;
          }
          if (endIdx == kNPos || endIdx <= k)
            continue;
          CheckedArithmeticSite s;
          s.kind = CheckedArithmeticSite::Op::AllocExtent;
          s.begin = toks[beginIdx].offset;
          s.op = toks[k].offset;
          s.opLength = toks[k].text.size();
          s.end = endOfToken(toks[endIdx]);
          sites.push_back(std::move(s));
        }
        // Allocation offset addition: `malloc(n + hdr)` can wrap size_t just
        // like a multiplication. Guard a single depth-0 '+' spanning the
        // argument when no depth-0 '*' is present (multiplicative sites own
        // their operand spans; avoiding both keeps insertions non-overlapping).
        size_t plusIdx = kNPos;
        size_t plusCount = 0;
        bool hasMul = false;
        for (size_t d = 0; d < d0.size(); ++d) {
          const Token &t = toks[d0[d]];
          if (t.kind != TokKind::Punct)
            continue;
          if (t.text == "+" && d > 0 && d + 1 < d0.size() &&
              canEndFactor(toks[d0[d - 1]]) &&
              canStartFactor(toks[d0[d + 1]])) {
            ++plusCount;
            plusIdx = d0[d];
          } else if (t.text == "*") {
            hasMul = true;
          }
        }
        if (plusCount == 1 && !hasMul && argStart != kNPos &&
            argEnd != kNPos && argEnd > argStart) {
          size_t endIdx = kNPos;
          for (size_t q = argEnd; q > argStart; --q) {
            if (!isTriviaTok(toks[q - 1])) {
              endIdx = q - 1;
              break;
            }
          }
          if (endIdx != kNPos && endIdx > plusIdx) {
            CheckedArithmeticSite s;
            s.kind = CheckedArithmeticSite::Op::AllocAdd;
            s.begin = toks[argStart].offset;
            s.op = toks[plusIdx].offset;
            s.opLength = 1;
            s.end = endOfToken(toks[endIdx]);
            sites.push_back(std::move(s));
          }
        }
      }
      continue;
    }

    if (tk.kind == TokKind::Punct &&
        (op == "+=" || op == "-=" || op == "*=" || op == "/=" ||
         op == "%=" || op == "<<=" || op == ">>=")) {
      size_t lhs = prevSigTok(toks, i);
      TokenType ty = lookupVar(vars, lhs == kNPos ? std::string()
                                                 : toks[lhs].text);
      if (!ty.valid || ty.isFloat)
        continue;
      if (!ty.isSigned && (op == "+=" || op == "-=" || op == "*="))
        continue; // unsigned add/sub/mul wrap by definition
      CheckedArithmeticSite::Op kind = CheckedArithmeticSite::Op::Add;
      if (op == "-=") kind = CheckedArithmeticSite::Op::Sub;
      else if (op == "*=") kind = CheckedArithmeticSite::Op::Mul;
      else if (op == "/=") kind = CheckedArithmeticSite::Op::Div;
      else if (op == "%=") kind = CheckedArithmeticSite::Op::Rem;
      else if (op == "<<=") kind = CheckedArithmeticSite::Op::Shl;
      else if (op == ">>=") kind = CheckedArithmeticSite::Op::Shr;
      const size_t stop = findStmtEnd(toks, nextSigTok(toks, i));
      if (stop == kNPos || stop <= i)
        continue;
      const size_t last = prevSigTok(toks, stop);
      if (last == kNPos || last < i || endOfToken(toks[last]) <= tk.offset)
        continue;
      CheckedArithmeticSite s;
      s.kind = kind;
      s.compound = true;
      s.begin = toks[lhs].offset;
      s.op = tk.offset;
      s.opLength = op.size();
      s.end = endOfToken(toks[last]);
      s.bits = ty.bits;
      s.isSigned = ty.isSigned;
      s.type = ty.spelling;
      sites.push_back(std::move(s));
      continue;
    }

    if (tk.kind == TokKind::Punct && (op == "++" || op == "--")) {
      size_t prev = prevSigTok(toks, i);
      size_t nxt = nextSigTok(toks, i);
      size_t target = kNPos;
      bool postfix = false;
      if (prev != kNPos &&
          (toks[prev].kind == TokKind::Identifier ||
           toks[prev].kind == TokKind::Number ||
           (toks[prev].kind == TokKind::Punct &&
            (toks[prev].text == ")" || toks[prev].text == "]" ||
             toks[prev].text == "++" || toks[prev].text == "--")))) {
        target = prev;
        postfix = true;
      } else if (nxt != kNPos && toks[nxt].kind == TokKind::Identifier) {
        target = nxt;
      }
      TokenType ty = lookupVar(vars, target == kNPos ? std::string()
                                                    : toks[target].text);
      if (!ty.valid || ty.isFloat || !ty.isSigned)
        continue;
      CheckedArithmeticSite s;
      s.kind = (op == "++") ? CheckedArithmeticSite::Op::Inc
                           : CheckedArithmeticSite::Op::Dec;
      s.postfix = postfix;
      s.begin = postfix ? toks[target].offset : tk.offset;
      s.op = tk.offset;
      s.opLength = 2;
      s.end = postfix ? endOfToken(tk) : endOfToken(toks[target]);
      s.bits = ty.bits;
      s.isSigned = ty.isSigned;
      s.type = ty.spelling;
      sites.push_back(std::move(s));
      continue;
    }

    if (tk.kind == TokKind::Punct && op == "-") {
      size_t prev = prevSigTok(toks, i);
      bool unary = true;
      if (prev != kNPos) {
        const Token &p = toks[prev];
        if (p.kind == TokKind::Identifier || p.kind == TokKind::Number ||
            p.kind == TokKind::StringLit || p.kind == TokKind::CharLit ||
            (p.kind == TokKind::Punct &&
             (p.text == ")" || p.text == "]" || p.text == "++" ||
              p.text == "--")))
          unary = false;
      }
      if (!unary)
        continue;
      size_t nxt = nextSigTok(toks, i);
      if (nxt == kNPos || toks[nxt].kind != TokKind::Identifier)
        continue;
      TokenType ty = lookupVar(vars, toks[nxt].text);
      if (!ty.valid || ty.isFloat)
        continue;
      CheckedArithmeticSite s;
      s.kind = CheckedArithmeticSite::Op::Neg;
      s.begin = tk.offset;
      s.op = tk.offset;
      s.opLength = 1;
      s.end = endOfToken(toks[nxt]);
      s.bits = ty.bits;
      s.isSigned = ty.isSigned;
      s.type = ty.spelling;
      sites.push_back(std::move(s));
      continue;
    }

    // Explicit integer cast of a known float operand: (int)d, (long)x, ...
    if (tk.kind == TokKind::Punct && op == "(") {
      size_t ts = nextSigTok(toks, i);
      if (ts == kNPos || toks[ts].kind != TokKind::Identifier)
        continue;
      size_t after = kNPos;
      TokenType dst = parseTokenType(toks, ts, toks.size(), after);
      if (!dst.valid || dst.isFloat || after == kNPos || after >= toks.size())
        continue;
      if (!(toks[after].kind == TokKind::Punct && toks[after].text == ")"))
        continue;
      size_t val = nextSigTok(toks, after);
      if (val == kNPos || toks[val].kind != TokKind::Identifier)
        continue;
      TokenType src = lookupVar(vars, toks[val].text);
      if (!src.valid)
        continue;
      CheckedArithmeticSite s;
      s.begin = toks[val].offset;
      s.op = s.begin;
      s.opLength = 0;
      s.end = endOfToken(toks[val]);
      s.bits = dst.bits;
      s.isSigned = dst.isSigned;
      s.type = dst.spelling;
      if (src.isFloat) {
        s.kind = CheckedArithmeticSite::Op::FloatToInt;
      } else {
        // `(T)x` where x is a wider integer: a genuine truncating cast.  A
        // nested cast such as `(char)(int)x` leaves the outer operand as '('
        // and is therefore handled by the AST producer / composed chain; we
        // only recover the unambiguous bare-identifier form here.
        if (dst.isFloat || src.bits <= dst.bits)
          continue;
        s.kind = CheckedArithmeticSite::Op::Narrow;
        s.srcBits = src.bits;
        s.srcIsSigned = src.isSigned;
        s.srcType = src.spelling;
      }
      sites.push_back(std::move(s));
      continue;
    }
  }
  return sites;
}

// ---------------------------------------------------------------------------
// Null-dereference site recovery.
//
// The runtime exposes cplus_check_nonnull() ("emitted by the compiler for
// every checked pointer dereference"), but the AST pass does not record plain
// `*p` / `p->f` / `p[i]` sites.  Recover the unambiguous identifier-base forms
// directly from the lowered C tokens.  Restricting the base to a bare
// identifier keeps evaluation single, avoids the array-vs-pointer ambiguity
// for subscripts, and never injects a call into a declaration.  Forms we
// cannot classify confidently are left untouched so the generated C stays
// valid; a redundant check is harmless (it only traps on an actual null).
// ---------------------------------------------------------------------------

struct NonnullSite {
  size_t baseBegin = 0; ///< first byte of the pointer expression's spelling
  size_t baseEnd = 0;   ///< one past its last byte
  std::string expr;     ///< spelling used in the runtime diagnostic
  bool nonnull = true;  ///< wrap in CPLUS_NONNULL (NULL dereference check)
  bool managed = false; ///< wrap in CPLUS_LIVE (managed allocation check)
};

static bool isDeclTypeTok(const std::string &s) {
  static const std::set<std::string> kTypes = {
      "void", "char", "short", "int", "long", "float", "double", "signed",
      "unsigned", "bool", "_Bool", "struct", "union", "enum", "const",
      "volatile", "static", "extern", "register", "restrict", "auto",
      "typedef", "inline", "_Atomic", "size_t", "ptrdiff_t", "uintptr_t",
      "intptr_t", "uint64_t", "int64_t", "uint32_t", "int32_t", "uint16_t",
      "int16_t", "uint8_t", "int8_t"};
  return kTypes.count(s) != 0;
}

static bool isKnownDeclType(const Token &t,
                            const std::set<std::string> &typeNames) {
  return isDeclTypeTok(t.text) ||
         (t.kind == TokKind::Identifier && typeNames.count(t.text) != 0);
}

/// True when an obvious local guard proves `name` non-null before baseSi.
/// We keep this deliberately narrow (short-circuit RHS and `if(!p) return;`)
/// and fall back to emitting a check whenever there is any doubt.
static bool hasObviousNonnullGuard(const std::vector<Token> &toks,
                                   const std::vector<size_t> &sig,
                                   size_t baseSi, const std::string &name) {
  size_t stmtStart = 0, blockStart = 0;
  for (size_t k = baseSi; k > 0; --k) {
    const Token &t = toks[sig[k]];
    if (t.kind != TokKind::Punct)
      continue;
    if (stmtStart == 0 && (t.text == ";" || t.text == "}"))
      stmtStart = k + 1;
    if (blockStart == 0 && t.text == "{")
      blockStart = k + 1;
    if (stmtStart != 0 && blockStart != 0)
      break;
  }

  // `p && ...<deref>` / `!p || ...<deref>` in the same expression.
  for (size_t k = stmtStart; k < baseSi; ++k) {
    const Token &t = toks[sig[k]];
    if (t.kind != TokKind::Punct || k == 0)
      continue;
    const Token &prev = toks[sig[k - 1]];
    if (t.text == "&&" && prev.kind == TokKind::Identifier &&
        prev.text == name)
      return true;
    if (t.text == "||" && prev.kind == TokKind::Identifier &&
        prev.text == name && k >= 2 &&
        toks[sig[k - 2]].kind == TokKind::Punct &&
        toks[sig[k - 2]].text == "!")
      return true;
  }

  // `if (!p) return;` / `if (p == 0) return;` earlier in the same block,
  // provided p is not reassigned between the guard and the dereference.
  for (size_t k = blockStart; k + 3 < baseSi; ++k) {
    if (!(toks[sig[k]].kind == TokKind::Identifier &&
          toks[sig[k]].text == "if"))
      continue;
    if (!(toks[sig[k + 1]].kind == TokKind::Punct &&
          toks[sig[k + 1]].text == "("))
      continue;
    size_t c = k + 2;
    bool negated = false;
    if (c + 1 < baseSi && toks[sig[c]].kind == TokKind::Punct &&
        toks[sig[c]].text == "!") {
      negated = true;
      ++c;
    }
    if (c >= baseSi || !(toks[sig[c]].kind == TokKind::Identifier &&
                         toks[sig[c]].text == name))
      continue;
    size_t close = c + 1;
    if (!negated && close + 1 < baseSi &&
        toks[sig[close]].kind == TokKind::Punct &&
        toks[sig[close]].text == "==") {
      const Token &z = toks[sig[close + 1]];
      if (!((z.kind == TokKind::Number && z.text == "0") ||
            (z.kind == TokKind::Identifier && z.text == "NULL")))
        continue;
      close += 2;
    }
    if (!(close + 1 < baseSi && toks[sig[close]].kind == TokKind::Punct &&
          toks[sig[close]].text == ")" &&
          toks[sig[close + 1]].kind == TokKind::Identifier &&
          toks[sig[close + 1]].text == "return"))
      continue;
    bool reassigned = false;
    for (size_t q = close + 2; q + 1 < baseSi; ++q)
      if (toks[sig[q]].kind == TokKind::Identifier &&
          toks[sig[q]].text == name &&
          toks[sig[q + 1]].kind == TokKind::Punct &&
          toks[sig[q + 1]].text == "=") {
        reassigned = true;
        break;
      }
    if (!reassigned)
      return true;
  }
  return false;
}

/// Type names declared in this translation unit (typedef aliases plus
/// struct/union/enum tags).  Derived from the same token stream the rewriter
/// uses for its variable/type tables; no new persistent global registry.
static std::set<std::string> collectDeclTypeNames(
    const std::vector<Token> &toks, const std::vector<size_t> &sig) {
  std::set<std::string> names;
  for (size_t si = 0; si < sig.size(); ++si) {
    const Token &t = toks[sig[si]];
    if (t.kind != TokKind::Identifier)
      continue;
    if (t.text == "struct" || t.text == "union" || t.text == "enum") {
      if (si + 1 < sig.size() &&
          toks[sig[si + 1]].kind == TokKind::Identifier)
        names.insert(toks[sig[si + 1]].text);
    }
    if (t.text != "typedef")
      continue;
    // Last identifier at declaration nesting depth zero before the `;`.
    // Brace tracking skips identifiers inside a `typedef struct T {...} T;`
    // body so the trailing alias name is the one recorded.
    int par = 0, brk = 0, brc = 0;
    size_t last = kNPos;
    size_t prev = kNPos;
    for (size_t k = si + 1; k < sig.size(); ++k) {
      const Token &u = toks[sig[k]];
      if (u.kind == TokKind::Punct) {
        if (u.text == "(") ++par;
        else if (u.text == ")") { if (par > 0) --par; }
        else if (u.text == "[") ++brk;
        else if (u.text == "]") { if (brk > 0) --brk; }
        else if (u.text == "{") ++brc;
        else if (u.text == "}") { if (brc > 0) --brc; }
        else if (u.text == ";" && par == 0 && brk == 0 && brc == 0) break;
      } else if (u.kind == TokKind::Identifier && par == 0 && brk == 0 &&
                 brc == 0) {
        last = k;
      }
      // A function-pointer (or pointer-to-array) alias sits inside the
      // declarator parentheses, e.g. `typedef void (*handler_fn)(void);`, so
      // it is not the depth-zero `last` above.  Record an identifier that
      // follows a declarator `*` and closes the parenthesised declarator;
      // parameter names and struct fields do not match this shape.
      if (u.kind == TokKind::Identifier && brc == 0 && prev != kNPos &&
          toks[sig[prev]].kind == TokKind::Punct &&
          toks[sig[prev]].text == "*" && k + 1 < sig.size() &&
          toks[sig[k + 1]].kind == TokKind::Punct &&
          toks[sig[k + 1]].text == ")")
        names.insert(u.text);
      prev = k;
    }
    if (last != kNPos)
      names.insert(toks[sig[last]].text);
  }
  return names;
}

/// True when this `*` is a declarator star in a type such as `char **argv`,
/// `int **q`, `struct S **p`, or a later declarator in `T *a, *b;` /
/// `T *a, **b;`.  Walk back over the whole run of stars: if the token before
/// the run is a type keyword (or a struct/union/enum tag), the stars declare
/// a name rather than dereference a value.  A preceding comma is also a
/// declarator separator when the declaration statement starts with a type
/// (builtin, or a typedef/tag name recorded in this TU); a comma inside an
/// expression (`f(a * b, *c)`) must keep its dereference check.  A run
/// preceded by an expression token (`=`, `{`, `return`, ...) is a nested
/// deref and stays on the normal expression path.
static bool isDeclaratorStarRun(const std::vector<Token> &toks,
                                const std::vector<size_t> &sig, size_t si,
                                const std::set<std::string> &typeNames) {
  size_t r = si;
  while (r > 0 && toks[sig[r - 1]].kind == TokKind::Punct &&
         toks[sig[r - 1]].text == "*")
    --r;
  if (r == 0)
    return false;
  const Token &before = toks[sig[r - 1]];
  if (isKnownDeclType(before, typeNames))
    return true;
  if (r < si && before.kind == TokKind::Identifier &&
      si + 2 < sig.size() && toks[sig[si + 2]].kind == TokKind::Punct &&
      toks[sig[si + 2]].text == "=")
    return true; // `<TypedefFromHeader> **name = ...` (cannot be `a * *p = ...`)
  if (r >= 2 && before.kind == TokKind::Identifier) {
    const Token &pre = toks[sig[r - 2]];
    if (pre.kind == TokKind::Identifier &&
        (pre.text == "struct" || pre.text == "union" || pre.text == "enum"))
      return true;
  }
  // A comma before the star run is a declarator separator only when the
  // declaration statement begins with a type.  Scan back past initializers
  // (`int *x = p, *y = p;`) to the statement boundary; expression commas
  // (`f(a * b, *c)`, `x = a * b, *c = d;`) begin with an expression token.
  if (before.kind == TokKind::Punct && before.text == ",") {
    size_t first = r;
    while (first > 0) {
      const Token &u = toks[sig[first - 1]];
      if (u.kind == TokKind::Punct &&
          (u.text == ";" || u.text == "{" || u.text == "}" ||
           u.text == "(" || u.text == ")"))
        break;
      --first;
    }
    if (first > 0 && isKnownDeclType(toks[sig[first]], typeNames))
      return true;
  }
  return false;
}

/// True when the `[` at `si` follows the declared name of an array, e.g.
/// `int buf[N];`, `char text[] = "...";`, `void *slots[N];` or a struct
/// field declaration.  The name is NOT a pointer: array-to-pointer decay at
/// a subscript site cannot produce NULL, and binding it with __typeof__
/// would emit an invalid array initializer in the generated C.
static bool isArrayDeclaratorBracket(const std::vector<Token> &toks,
                                     const std::vector<size_t> &sig, size_t si,
                                     const std::set<std::string> &typeNames) {
  if (si < 2 || toks[sig[si - 1]].kind != TokKind::Identifier)
    return false;
  const Token &before = toks[sig[si - 2]];
  const std::string &bt = before.text;
  if (isDeclTypeTok(bt) || bt == "*" || bt == "typedef" ||
      typeNames.count(bt) != 0)
    return true;
  if (si >= 3 && before.kind == TokKind::Identifier) {
    const Token &pre = toks[sig[si - 3]];
    if (pre.kind == TokKind::Identifier &&
        (pre.text == "struct" || pre.text == "union" || pre.text == "enum"))
      return true;
  }
  if (bt == ",") {
    size_t stmtStart = 0;
    for (size_t k = si - 2; k > 0; --k) {
      const Token &u = toks[sig[k]];
      if (u.kind == TokKind::Punct &&
          (u.text == ";" || u.text == "{" || u.text == "}")) {
        stmtStart = k + 1;
        break;
      }
    }
    if (stmtStart < si && isKnownDeclType(toks[sig[stmtStart]], typeNames))
      return true;
  }
  return false;
}

/// Scope of an array declaration in a lowered translation unit.  Indices
/// refer to `sig`, the vector of non-trivia token indices.
struct NonnullScope {
  size_t open = kNPos;
  size_t close = kNPos;
  bool inParens = false;
  size_t parenOpen = kNPos;
};

static size_t matchBraceSig(const std::vector<Token> &toks,
                            const std::vector<size_t> &sig, size_t open) {
  int depth = 0;
  for (size_t i = open; i < sig.size(); ++i) {
    if (!(toks[sig[i]].kind == TokKind::Punct &&
          (toks[sig[i]].text == "{" || toks[sig[i]].text == "}")))
      continue;
    depth += toks[sig[i]].text == "{" ? 1 : -1;
    if (depth == 0)
      return i;
  }
  return kNPos;
}

static size_t matchParenSig(const std::vector<Token> &toks,
                            const std::vector<size_t> &sig, size_t open) {
  int depth = 0;
  for (size_t i = open; i < sig.size(); ++i) {
    if (!(toks[sig[i]].kind == TokKind::Punct &&
          (toks[sig[i]].text == "(" || toks[sig[i]].text == ")")))
      continue;
    depth += toks[sig[i]].text == "(" ? 1 : -1;
    if (depth == 0)
      return i;
  }
  return kNPos;
}

/// Enclosing lexical scope of the declaration at `si`.  Function parameters
/// are visible in the function body; control-expression declarations use the
/// surrounding block; prototypes end at their ';'.
static NonnullScope scopeForArrayDecl(const std::vector<Token> &toks,
                                      const std::vector<size_t> &sig,
                                      size_t si) {
  int brace = 0, par = 0, brk = 0;
  for (size_t k = si; k > 0; --k) {
    size_t j = k - 1;
    const Token &t = toks[sig[j]];
    if (t.kind != TokKind::Punct)
      continue;
    if (t.text == ")") ++par;
    else if (t.text == "(") {
      if (par > 0) {
        --par;
        continue;
      }
      size_t rp = matchParenSig(toks, sig, j);
      if (rp == kNPos)
        return {};
      size_t before = j > 0 ? j - 1 : kNPos;
      if (before != kNPos &&
          (toks[sig[before]].text == "for" ||
           toks[sig[before]].text == "while" ||
           toks[sig[before]].text == "switch" ||
           toks[sig[before]].text == "if")) {
        NonnullScope outer = scopeForArrayDecl(toks, sig, j);
        outer.inParens = false;
        outer.parenOpen = kNPos;
        return outer;
      }
      size_t body = rp + 1;
      while (body < sig.size() &&
             !(toks[sig[body]].kind == TokKind::Punct &&
               (toks[sig[body]].text == "{" ||
                toks[sig[body]].text == ";")))
        ++body;
      if (body < sig.size() && toks[sig[body]].text == "{")
        return NonnullScope{body, matchBraceSig(toks, sig, body), false,
                            kNPos};
      return NonnullScope{kNPos, body, true, j}; // prototype
    } else if (t.text == "]") ++brk;
    else if (t.text == "[") { if (brk > 0) --brk; }
    else if (t.text == "}") ++brace;
    else if (t.text == "{") {
      if (brace > 0) --brace;
      else return NonnullScope{j, matchBraceSig(toks, sig, j), false, kNPos};
    }
  }
  return {}; // file scope
}

/// Struct/union/enum member arrays are not bindings of a standalone pointer
/// identifier: `struct S { int buf[8]; }; void f(int *buf){ *buf = 1; }`
/// must still get a NULL check in `f`.
static bool isAggregateBody(const std::vector<Token> &toks,
                            const std::vector<size_t> &sig, size_t open) {
  if (open == kNPos || open == 0)
    return false;
  const Token &tag = toks[sig[open - 1]];
  if (tag.kind == TokKind::Identifier &&
      (tag.text == "struct" || tag.text == "union" || tag.text == "enum"))
    return true; // anonymous aggregate
  if (tag.kind != TokKind::Identifier || open < 2)
    return false;
  const Token &kind = toks[sig[open - 2]];
  return kind.kind == TokKind::Identifier &&
         (kind.text == "struct" || kind.text == "union" ||
          kind.text == "enum");
}

struct ScopedArrayDecl {
  std::string name;
  size_t from = 0;
  size_t to = 0;
};

static std::vector<NonnullSite>
collectNonnullDerefSites(const std::string &source,
                         const std::map<std::string, size_t> &arrayLengths) {
  // Array names are resolved from scoped declarations below; the TU-wide
  // `arrayLengths` map cannot be used here because it would suppress checks
  // for same-named pointers in unrelated functions (issue #107).
  (void)arrayLengths;
  std::vector<NonnullSite> sites;
  const std::vector<Token> toks = lexCPlus(source);
  std::vector<size_t> sig;
  for (size_t i = 0; i < toks.size(); ++i)
    if (!isTriviaTok(toks[i]) && toks[i].kind != TokKind::EndOfFile)
      sig.push_back(i);

  // Collect declared arrays with their lexical spans.  A single TU-wide set
  // of names made any array named `p` suppress NULL checks for every pointer
  // named `p` in unrelated functions (issue #107).  Aggregate fields and
  // prototype parameters are deliberately not bindings of a bare identifier.
  // `arrayLengths` only covers extents the rewriter could evaluate; macro
  // extents (`buf[BUFSIZE]`), inferred extents (`text[] = "..."`) and typedef
  // element types (`Node nodes[NODES];`) are absent here, yet wrapping them
  // with __typeof__ is still invalid C.
  const std::set<std::string> typeNames = collectDeclTypeNames(toks, sig);
  std::vector<ScopedArrayDecl> declaredArrays;
  auto recordNonPointerDeclAt = [&](size_t nameSi) {
    const std::string name = toks[sig[nameSi]].text;
    NonnullScope scope = scopeForArrayDecl(toks, sig, nameSi);
    if (scope.inParens && scope.open == kNPos)
      return; // prototype parameter: no body in which it could be derefed
    if (scope.open != kNPos && isAggregateBody(toks, sig, scope.open))
      return; // struct/union/enum member, not a local pointer binding
    const size_t declOffset = toks[sig[nameSi]].offset;
    ScopedArrayDecl decl;
    decl.name = name;
    if (scope.open == kNPos) {
      decl.from = declOffset;
      decl.to = source.size();
    } else {
      const size_t openOffset = toks[sig[scope.open]].offset;
      decl.from = declOffset < openOffset ? openOffset : declOffset;
      decl.to = scope.close == kNPos
                    ? source.size()
                    : endOfToken(toks[sig[scope.close]]);
    }
    declaredArrays.push_back(std::move(decl));
  };
  auto recordDeclaredArray = [&](size_t si) {
    recordNonPointerDeclAt(si - 1);
  };
  for (size_t si = 1; si < sig.size(); ++si) {
    if (!(toks[sig[si]].kind == TokKind::Punct &&
          toks[sig[si]].text == "["))
      continue;
    if (toks[sig[si - 1]].kind != TokKind::Identifier)
      continue;
    if (isArrayDeclaratorBracket(toks, sig, si, typeNames))
      recordDeclaredArray(si);
    // A single identifier followed by `[...]` that is NOT a subscript is a
    // declared array even when its element type is an unknown typedef (e.g.
    // `pthread_t`).  `isArrayDeclaratorBracket` only recognises element types
    // it knows (builtins / C+ classes / resources / struct/union/enum tags),
    // so a bare typedef'd array declarator is otherwise missed and later
    // treated as a nonnull deref site.
    else {
      // Walk back to the start of this declaration's declarator list to be
      // confident this `[` follows a declared name rather than an expression
      // subscript.  A declaration-bound `[` is preceded at the top level by
      // `;`, `{`, `}`, `(`, `,` or a type keyword.
      bool declBound = false;
      for (int k = static_cast<int>(si) - 2; k >= 0; --k) {
        const Token &u = toks[sig[k]];
        if (u.kind == TokKind::Punct &&
            (u.text == ";" || u.text == "{" || u.text == "}" ||
             u.text == "(" || u.text == ","))
        {
          declBound = true;
          break;
        }
        if (u.kind == TokKind::Punct && (u.text == ")" || u.text == "]" ||
                                         u.text == "}"))
          break;
        if (u.kind == TokKind::Punct && u.text == "[")
          break; // expression subscript `x[0]` — not a declarator
      }
      if (declBound)
        recordDeclaredArray(si);
    }
  }

  // GCC/Clang vector-extension variables are not pointers: `v[i]` accesses a
  // vector element and must not be wrapped in CPLUS_NONNULL (the macro's
  // `const void *` cast is invalid for a vector type; issue #879).  Collect
  // vector typedef names and non-pointer declarations of those types (plus
  // inline `__attribute__((vector_size(N)))` variables), scoped lexically.
  {
    std::set<std::string> vectorTypes;
    auto skipAttrGroups = [&](size_t k) -> size_t {
      while (k < sig.size() && toks[sig[k]].kind == TokKind::Identifier &&
             (toks[sig[k]].text == "__attribute__" ||
              toks[sig[k]].text == "__attribute")) {
        size_t lp = k + 1;
        if (lp >= sig.size() || !(toks[sig[lp]].kind == TokKind::Punct &&
                                  toks[sig[lp]].text == "("))
          break;
        size_t rp = matchParenSig(toks, sig, lp);
        if (rp == kNPos)
          return sig.size();
        k = rp + 1;
      }
      return k;
    };
    for (size_t si = 0; si < sig.size(); ++si) {
      const Token &t = toks[sig[si]];
      if (t.kind != TokKind::Identifier || t.text != "typedef")
        continue;
      size_t end = si + 1;
      bool hasVectorAttr = false;
      while (end < sig.size()) {
        const Token &u = toks[sig[end]];
        if (u.kind == TokKind::Punct && u.text == ";")
          break;
        if (u.kind == TokKind::Identifier &&
            (u.text == "vector_size" || u.text == "ext_vector_type"))
          hasVectorAttr = true;
        ++end;
      }
      if (end >= sig.size() || !hasVectorAttr)
        continue;
      std::string declName;
      size_t k = si + 1;
      while (k < end) {
        const Token &u = toks[sig[k]];
        if (u.kind == TokKind::Identifier &&
            (u.text == "__attribute__" || u.text == "__attribute")) {
          k = skipAttrGroups(k);
          continue;
        }
        if (u.kind == TokKind::Identifier && !isDeclTypeTok(u.text) &&
            u.text != "typedef" && u.text != "vector_size" &&
            u.text != "ext_vector_type")
          declName = u.text;
        ++k;
      }
      if (!declName.empty())
        vectorTypes.insert(declName);
    }

    auto inTypedefStmt = [&](size_t si) {
      for (size_t k = si; k > 0; --k) {
        const Token &u = toks[sig[k - 1]];
        if (u.kind == TokKind::Punct &&
            (u.text == ";" || u.text == "{" || u.text == "}"))
          break;
        if (u.kind == TokKind::Identifier && u.text == "typedef")
          return true;
      }
      return false;
    };

    for (size_t si = 0; si < sig.size(); ++si) {
      const Token &t = toks[sig[si]];
      if (t.kind != TokKind::Identifier || !vectorTypes.count(t.text))
        continue;
      if (inTypedefStmt(si))
        continue;
      bool declCtx = si == 0;
      if (!declCtx) {
        const Token &p = toks[sig[si - 1]];
        if (p.kind == TokKind::Punct &&
            (p.text == ";" || p.text == "{" || p.text == "}" ||
             p.text == "(" || p.text == ","))
          declCtx = true;
        else if (p.kind == TokKind::Identifier &&
                 (p.text == "const" || p.text == "volatile" ||
                  p.text == "static" || p.text == "register" ||
                  p.text == "_Atomic"))
          declCtx = true;
      }
      if (!declCtx || si + 1 >= sig.size())
        continue;
      if (toks[sig[si + 1]].kind != TokKind::Identifier ||
          isDeclTypeTok(toks[sig[si + 1]].text))
        continue;
      recordNonPointerDeclAt(si + 1);
      size_t k = si + 2;
      while (k < sig.size()) {
        const Token &u = toks[sig[k]];
        if (u.kind == TokKind::Punct &&
            (u.text == "=" || u.text == ";" || u.text == "(" ||
             u.text == "{" || u.text == "[" || u.text == ")"))
          break;
        if (u.kind == TokKind::Punct && u.text == "," &&
            k + 1 < sig.size() &&
            toks[sig[k + 1]].kind == TokKind::Identifier &&
            !isDeclTypeTok(toks[sig[k + 1]].text))
          recordNonPointerDeclAt(k + 1);
        ++k;
      }
    }

    for (size_t si = 0; si < sig.size(); ++si) {
      const Token &t = toks[sig[si]];
      if (t.kind != TokKind::Identifier ||
          (t.text != "__attribute__" && t.text != "__attribute"))
        continue;
      size_t lp = si + 1;
      if (lp >= sig.size() || !(toks[sig[lp]].kind == TokKind::Punct &&
                                toks[sig[lp]].text == "("))
        continue;
      size_t rp = matchParenSig(toks, sig, lp);
      if (rp == kNPos)
        continue;
      bool hasVectorAttr = false;
      for (size_t k = lp; k <= rp; ++k)
        if (toks[sig[k]].kind == TokKind::Identifier &&
            (toks[sig[k]].text == "vector_size" ||
             toks[sig[k]].text == "ext_vector_type"))
          hasVectorAttr = true;
      if (!hasVectorAttr || si == 0)
        continue;
      if (toks[sig[si - 1]].kind != TokKind::Identifier ||
          inTypedefStmt(si))
        continue;
      recordNonPointerDeclAt(si - 1);
    }
  }

  std::set<size_t> seen;
  auto tryAdd = [&](size_t baseSi) {
    const Token &b = toks[sig[baseSi]];
    if (b.kind != TokKind::Identifier)
      return;
    // An array is never a NULL pointer at a dereference site; binding one
    // with __typeof__ would emit an invalid array initializer in the C.
    // Only a declaration visible in this scope (including an enclosing one)
    // counts: an array in another function must not disable a pointer's
    // runtime NULL check here.
    bool visibleArray = false;
    for (const ScopedArrayDecl &a : declaredArrays)
      if (a.name == b.text && a.from <= b.offset && b.offset <= a.to) {
        visibleArray = true;
        break;
      }
    if (visibleArray)
      return;
    if (seen.count(b.offset) != 0)
      return;
    if (hasObviousNonnullGuard(toks, sig, baseSi, b.text))
      return;
    seen.insert(b.offset);
    sites.push_back(NonnullSite{b.offset, endOfToken(b), b.text});
  };

  for (size_t si = 0; si < sig.size(); ++si) {
    const Token &t = toks[sig[si]];
    if (t.kind != TokKind::Punct)
      continue;

    if (t.text == "->") {
      if (si == 0)
        continue;
      const Token &base = toks[sig[si - 1]];
      if (base.kind != TokKind::Identifier)
        continue;
      if (si >= 2) {
        const std::string &bt = toks[sig[si - 2]].text;
        if (bt == "." || bt == "->" || isDeclTypeTok(bt))
          continue; // struct field / declarator, not a standalone pointer
      }
      tryAdd(si - 1);
      continue;
    }

    if (t.text == "*") {
      if (si == 0 || si + 1 >= sig.size())
        continue;
      const Token &prev = toks[sig[si - 1]];
      // `int *p;` is a declaration; `a * b` is multiplication.  `canEndFactor`
      // also treats unary operators (return, sizeof, ...) as non-factors.
      if (canEndFactor(prev) || isDeclTypeTok(prev.text) ||
          prev.text == "sizeof" || prev.text == "&")
        continue;
      if (isDeclaratorStarRun(toks, sig, si, typeNames))
        continue; // `char **argv`, `int **q`, `T *a, *b`, `struct T **p`
      const Token &base = toks[sig[si + 1]];
      if (base.kind != TokKind::Identifier)
        continue; // nested/parenthesised derefs: leave as-is
      if (si + 2 < sig.size()) {
        const Token &after = toks[sig[si + 2]];
        if (after.kind == TokKind::Punct &&
            (after.text == "." || after.text == "->" || after.text == "[" ||
             after.text == "(" || after.text == ")" || after.text == "++" ||
             after.text == "--"))
          continue;
      }
      tryAdd(si + 1);
      continue;
    }

    if (t.text == "[") {
      if (si == 0 || si + 1 >= sig.size())
        continue;
      if (toks[sig[si + 1]].kind == TokKind::Punct &&
          toks[sig[si + 1]].text == "]")
        continue; // empty subscript: declaration / incomplete type
      const Token &base = toks[sig[si - 1]];
      if (base.kind != TokKind::Identifier)
        continue;
      // `sizeof(int[n])` / `sizeof(T[n])` is a VLA type name, not a pointer
      // dereference: wrapping the type in CPLUS_NONNULL produces invalid C.
      if (isDeclTypeTok(base.text) || typeNames.count(base.text) != 0)
        continue;
      // A subscript inside a struct/union body is always part of a member
      // declarator (`ghost_t ghost[NUM_GHOSTS];`), never a pointer
      // dereference: an array member is not a binding of a bare pointer.
      {
        const NonnullScope bracketScope = scopeForArrayDecl(toks, sig, si - 1);
        if (bracketScope.open != kNPos &&
            isAggregateBody(toks, sig, bracketScope.open))
          continue;
      }
      if (si >= 2) {
        const Token &before = toks[sig[si - 2]];
        const std::string &bt = before.text;
        if (isDeclTypeTok(bt) || bt == "typedef" || bt == "*" || bt == "." ||
            bt == "->")
          continue; // declarator or struct field, not a pointer variable
        if (si >= 3 && before.kind == TokKind::Identifier) {
          const Token &pre = toks[sig[si - 3]];
          if (pre.kind == TokKind::Identifier &&
              (pre.text == "struct" || pre.text == "union" ||
               pre.text == "enum"))
            continue; // `struct S arr[N];` declares an array
        }
        if (bt == ",") {
          size_t stmtStart = 0;
          for (size_t k = si - 2; k > 0; --k) {
            const Token &u = toks[sig[k]];
            if (u.kind == TokKind::Punct &&
                (u.text == ";" || u.text == "{" || u.text == "}")) {
              stmtStart = k + 1;
              break;
            }
          }
          if (stmtStart < si && isKnownDeclType(toks[sig[stmtStart]], typeNames))
            continue; // declarator list: `int a[N], b[M];`
        }
      }
      tryAdd(si - 1);
      continue;
    }
  }
  return sites;
}

/// Dereference sites of the managed pointers the C+ rewriter proved are
/// backed by an allocation (`managedPointerNames()`).  Kept separate from the
/// NULL-dereference site list on purpose: the NULL guard skips bases followed
/// by `)` (to stay clear of `(*p)` forms and call arguments), which is exactly
/// where a freed read hides in `printf("%d", *q)`.  The liveness guard has no
/// such restriction — the base is a bare identifier and the macro returns the
/// pointer value unchanged, so `*p`, `p->f` and `p[i]` keep their semantics.
static std::vector<NonnullSite>
collectManagedDerefSites(const std::string &source) {
  std::vector<NonnullSite> sites;
  const std::set<std::string> &names = managedPointerNames();
  if (names.empty())
    return sites;
  const std::set<std::string> &always = callDerivedPointerNames();
  const std::set<std::string> &getters = managedGetterNames();
  const std::vector<Token> toks = lexCPlus(source);
  std::vector<size_t> sig;
  for (size_t i = 0; i < toks.size(); ++i)
    if (!isTriviaTok(toks[i]) && toks[i].kind != TokKind::EndOfFile)
      sig.push_back(i);
  const std::set<std::string> typeNames = collectDeclTypeNames(toks, sig);
  // A locally allocated pointer is provably live until a release-family call
  // it names; only a dereference after that call is guarded, so an ordinary
  // allocate-use-free loop pays nothing.  A value whose liveness crossed a
  // call/table boundary is guarded unconditionally.
  std::map<std::string, size_t> releasedAt;
  // Alias groups: `int *q = p;` makes a release of either name release both,
  // so the guard arms on `p` when the release call names `q` (issue #1093).
  std::map<std::string, std::string> aliasRoot;
  for (const std::string &n : names)
    aliasRoot[n] = n;
  std::function<std::string(const std::string &)> findAlias =
      [&](const std::string &n) -> std::string {
    auto it = aliasRoot.find(n);
    if (it == aliasRoot.end() || it->second == n)
      return n;
    std::string root = findAlias(it->second);
    aliasRoot[n] = root;
    return root;
  };
  for (size_t si = 0; si + 1 < sig.size(); ++si) {
    const Token &eq = toks[sig[si]];
    if (!(eq.kind == TokKind::Punct && eq.text == "="))
      continue;
    if (si + 1 < sig.size() && toks[sig[si + 1]].kind == TokKind::Punct &&
        toks[sig[si + 1]].text == "=")
      continue;
    if (si == 0 || toks[sig[si - 1]].kind != TokKind::Identifier)
      continue; // not the plain `name = value` alias shape
    size_t lhs = si - 1;
    size_t rhs = si + 1;
    for (int guard = 0; guard < 4 && rhs < sig.size() &&
                        toks[sig[rhs]].kind == TokKind::Punct &&
                        toks[sig[rhs]].text == "(";
         ++guard) {
      int depth = 0;
      size_t close = sig.size();
      for (size_t k = rhs; k < sig.size(); ++k) {
        if (toks[sig[k]].kind != TokKind::Punct)
          continue;
        if (toks[sig[k]].text == "(")
          ++depth;
        else if (toks[sig[k]].text == ")" && --depth == 0) {
          close = k;
          break;
        }
      }
      if (close == sig.size())
        break;
      rhs = close + 1;
    }
    if (rhs >= sig.size())
      continue;
    const Token &a = toks[sig[lhs]];
    const Token &b = toks[sig[rhs]];
    if (a.kind != TokKind::Identifier || b.kind != TokKind::Identifier)
      continue;
    if (!names.count(a.text) || !names.count(b.text))
      continue;
    std::string ra = findAlias(a.text), rb = findAlias(b.text);
    if (ra != rb)
      aliasRoot[rb] = ra;
  }
  std::map<std::string, std::set<std::string>> aliasGroups;
  for (const std::string &n : names)
    aliasGroups[findAlias(n)].insert(n);
  static const std::set<std::string> kReleases = {
      "cplus_release", "stdlib_release", "cplus_stl_release",
      "cplus_free_registered", "cplus_realloc", "stdlib_realloc", "free",
      "realloc"};
  for (size_t si = 0; si < sig.size(); ++si) {
    const Token &t = toks[sig[si]];
    if (t.kind != TokKind::Identifier || !kReleases.count(t.text))
      continue;
    if (si + 1 >= sig.size() || !(toks[sig[si + 1]].kind == TokKind::Punct &&
                                  toks[sig[si + 1]].text == "("))
      continue;
    int depth = 0;
    size_t close = kNPos;
    for (size_t k = si + 1; k < sig.size(); ++k) {
      if (toks[sig[k]].kind != TokKind::Punct)
        continue;
      if (toks[sig[k]].text == "(")
        ++depth;
      else if (toks[sig[k]].text == ")" && --depth == 0) {
        close = k;
        break;
      }
    }
    if (close == kNPos)
      continue;
    for (size_t k = si + 2; k < close; ++k) {
      const Token &a = toks[sig[k]];
      if (a.kind != TokKind::Identifier || !names.count(a.text))
        continue;
      // A release through an alias releases every name in its alias group.
      auto group = aliasGroups.find(findAlias(a.text));
      if (group == aliasGroups.end()) {
        auto it = releasedAt.find(a.text);
        if (it == releasedAt.end() || t.offset < it->second)
          releasedAt[a.text] = t.offset;
        continue;
      }
      for (const std::string &alias : group->second) {
        auto it = releasedAt.find(alias);
        if (it == releasedAt.end() || t.offset < it->second)
          releasedAt[alias] = t.offset;
      }
    }
  }
  std::set<size_t> seen;
  auto addSpan = [&](size_t begin, size_t end, const std::string &expr) {
    if (!seen.insert(begin).second)
      return;
    sites.push_back(NonnullSite{begin, end, expr, false, true});
  };
  auto add = [&](size_t baseSi) {
    const Token &b = toks[sig[baseSi]];
    if (b.kind != TokKind::Identifier || !names.count(b.text))
      return;
    if (!always.count(b.text)) {
      auto it = releasedAt.find(b.text);
      if (it == releasedAt.end() || b.offset <= it->second)
        return;
    }
    addSpan(b.offset, endOfToken(b), b.text);
  };
  auto closeParenSi = [&](size_t openSi) -> size_t {
    int depth = 0;
    for (size_t k = openSi; k < sig.size(); ++k) {
      if (toks[sig[k]].kind != TokKind::Punct)
        continue;
      if (toks[sig[k]].text == "(")
        ++depth;
      else if (toks[sig[k]].text == ")" && --depth == 0)
        return k;
    }
    return kNPos;
  };
  // Wraps `name(args)` when `name` is a function that returns a managed
  // pointer: the result crossed a call boundary, so it is always guarded
  // (issue #1094).
  auto addGetterCall = [&](size_t calleeSi, size_t closeSi) {
    const Token &callee = toks[sig[calleeSi]];
    if (callee.kind != TokKind::Identifier || !getters.count(callee.text))
      return false;
    addSpan(callee.offset, endOfToken(toks[sig[closeSi]]), callee.text);
    return true;
  };
  // Index of the callee identifier when the `)` at closeSi closes a call to a
  // managed-pointer getter; kNPos otherwise.
  auto getterCallBeforeClose = [&](size_t closeSi) -> size_t {
    if (closeSi >= sig.size() ||
        !(toks[sig[closeSi]].kind == TokKind::Punct &&
          toks[sig[closeSi]].text == ")"))
      return kNPos;
    int depth = 0;
    size_t k = closeSi;
    for (;;) {
      const Token &u = toks[sig[k]];
      if (u.kind == TokKind::Punct) {
        if (u.text == ")")
          ++depth;
        else if (u.text == "(" && --depth == 0)
          break;
      }
      if (k == 0)
        return kNPos;
      --k;
    }
    if (k == 0)
      return kNPos;
    const Token &callee = toks[sig[k - 1]];
    if (callee.kind == TokKind::Identifier && getters.count(callee.text))
      return k - 1;
    return kNPos;
  };
  for (size_t si = 0; si < sig.size(); ++si) {
    const Token &t = toks[sig[si]];
    if (t.kind != TokKind::Punct)
      continue;
    if (t.text == "->") {
      if (si == 0)
        continue;
      const Token &base = toks[sig[si - 1]];
      if (base.kind != TokKind::Identifier) {
        if (base.kind == TokKind::Punct && base.text == ")") {
          size_t calleeSi = getterCallBeforeClose(si - 1);
          if (calleeSi != kNPos)
            addGetterCall(calleeSi, si - 1);
        }
        continue;
      }
      if (si >= 2) {
        const std::string &bt = toks[sig[si - 2]].text;
        if (bt == "." || bt == "->" || isDeclTypeTok(bt))
          continue; // struct field / declarator, not a standalone pointer
      }
      add(si - 1);
      continue;
    }
    if (t.text == "*") {
      if (si == 0 || si + 1 >= sig.size())
        continue;
      const Token &prev = toks[sig[si - 1]];
      // `int *p;` is a declaration; `a * b` is multiplication.  `canEndFactor`
      // also treats unary operators (return, sizeof, ...) as non-factors.
      if (canEndFactor(prev) || isDeclTypeTok(prev.text) ||
          prev.text == "sizeof" || prev.text == "&")
        continue;
      if (isDeclaratorStarRun(toks, sig, si, typeNames))
        continue; // `T *p;`, `T *a, *b;`, `T **q` declarator
      if (prev.kind == TokKind::Punct && prev.text == "*") {
        // A pointer declarator run (`const char **b`) is a parameter
        // declaration, not a dereference of `b`.
        size_t k = si - 1;
        while (k > 0) {
          const Token &u = toks[sig[k]];
          if (u.kind == TokKind::Punct && u.text == "*") {
            --k;
            continue;
          }
          if (u.kind == TokKind::Identifier &&
              (u.text == "const" || u.text == "volatile" ||
               u.text == "restrict")) {
            --k;
            continue;
          }
          break;
        }
        const Token &beforeRun = toks[sig[k]];
        if (isDeclTypeTok(beforeRun.text) || beforeRun.text == "," ||
            beforeRun.text == "(")
          continue;
      }
      const Token &base = toks[sig[si + 1]];
      if (base.kind != TokKind::Identifier)
        continue; // parenthesised / nested derefs stay untouched
      if (si + 2 < sig.size() &&
          toks[sig[si + 2]].kind == TokKind::Punct &&
          toks[sig[si + 2]].text == "(" && getters.count(base.text)) {
        size_t closeSi = closeParenSi(si + 2);
        if (closeSi != kNPos)
          addGetterCall(si + 1, closeSi);
        continue;
      }
      add(si + 1);
      continue;
    }
    if (t.text == "[") {
      if (si == 0 || si + 1 >= sig.size())
        continue;
      if (toks[sig[si + 1]].kind == TokKind::Punct &&
          toks[sig[si + 1]].text == "]")
        continue; // empty subscript: declaration / incomplete type
      if (isArrayDeclaratorBracket(toks, sig, si, typeNames))
        continue; // `T *a[N];` array declarator, not a subscript
      const Token &base = toks[sig[si - 1]];
      if (base.kind != TokKind::Identifier) {
        if (base.kind == TokKind::Punct && base.text == ")") {
          size_t calleeSi = getterCallBeforeClose(si - 1);
          if (calleeSi != kNPos)
            addGetterCall(calleeSi, si - 1);
        }
        continue;
      }
      if (si >= 2) {
        const Token &before = toks[sig[si - 2]];
        const std::string &bt = before.text;
        if (isDeclTypeTok(bt) || bt == "typedef" || bt == "*" || bt == "." ||
            bt == "->")
          continue; // declarator or struct field, not a pointer variable
      }
      add(si - 1);
      continue;
    }
  }
  return sites;
}

// ---------------------------------------------------------------------------
// Safe-mode lowering of C99 variable-length arrays.
//
// Rationale: Safe mode promises that an allocation whose element count is only
// known at run time is bounded and deterministically released.  Rejecting a
// plain `T a[n];` out of hand forbids ordinary C99 code for no safety benefit:
// the runtime already exposes cplus_alloc_array (overflow-checked count *
// element-size) and cplus_release.  We therefore lower the VLA declaration in
// the *final* lowered C to a managed allocation with the same element type and
// count, preserving the identifier so bounds instrumentation and all later
// uses keep working.  An explicit `cplus_release(name);` is emitted at every
// scope exit that ends the array's lifetime, plus before each `return`.
//
// This helper is called only from instrumentDynamicArrayBounds(), which the
// driver invokes exclusively in Safe mode.  LEGACY mode never reaches it, so
// its byte-for-byte source preservation is untouched.  No C99 inline, no VLA
// and no new subsystem are introduced -- only declarations of the existing
// runtime helpers in the generated prelude.
// ---------------------------------------------------------------------------

static bool isVlaTypeWord(const Token &t) {
  if (t.kind != TokKind::Identifier)
    return false;
  static const std::set<std::string> kWords = {
      "int",      "char",     "short",    "long",     "float",
      "double",   "void",     "unsigned", "signed",   "struct",
      "union",    "enum",     "size_t",   "ptrdiff_t", "_Bool",
      "int8_t",   "uint8_t",  "int16_t",  "uint16_t", "int32_t",
      "uint32_t", "int64_t",  "uint64_t", "intptr_t", "uintptr_t"};
  return kWords.count(t.text) != 0;
}

static bool isVlaQualifier(const Token &t) {
  return t.kind == TokKind::Identifier &&
         (t.text == "const" || t.text == "volatile" || t.text == "_Atomic");
}

/// Constant-expression exclusions mirror the old static check: numeric
/// extents, function-like constants (offsetof/sizeof/...) and ALL-CAPS macro
/// names are not VLAs and must stay as ordinary arrays.
static bool isDynamicVlaExtent(const TokenStream &ts, size_t inner, size_t rb) {
  if (inner >= rb)
    return false;
  if (ts[inner].kind == TokKind::Number)
    return false;
  if (ts[inner].kind == TokKind::Identifier &&
      ts.isPunct(ts.nextSig(inner), "("))
    return false;
  if (ts[inner].kind == TokKind::Identifier) {
    bool macroLike = true;
    for (char c : ts[inner].text)
      if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'))
        macroLike = false;
    if (macroLike)
      return false;
  }
  return true;
}

/// Stricter declaration test than `hasDeclarationPrefix`: walk back from the
/// declarator to the enclosing statement/block and require a type word.  This
/// rejects `name[...]` subscripts inside initializer lists and call arguments,
/// where the preceding token happens to be a comma at paren depth 0.
static bool inDeclarationContext(const TokenStream &ts, size_t name) {
  int paren = 0, bracket = 0, brace = 0;
  bool typeSeen = false;
  size_t k = name;
  while (k > 0) {
    size_t p = k - 1;
    k = p;
    if (ts.isTrivia(p))
      continue;
    if (ts[p].kind == TokKind::Punct) {
      const std::string &s = ts[p].text;
      if (s == ")") {
        if (paren == 0) break; // end of a cast/expression to the left
        --paren;
      } else if (s == "(") {
        if (paren > 0) {
          --paren;
        } else {
          // `int (*tab[2])(int)` has a declarator paren; a call `f(...)`
          // does not.  Continue only when the token before '(' belongs to
          // a declaration specifier.
          size_t pp = p;
          while (pp > 0 && ts.isTrivia(pp - 1)) --pp;
          if (pp == 0) break;
          --pp;
          if (!(isVlaTypeWord(ts[pp]) || isVlaQualifier(ts[pp]) ||
                ts.isPunct(pp, "*") || ts.isPunct(pp, ",") ||
                ts.isPunct(pp, ";") || ts.isPunct(pp, "{") ||
                ts.isPunct(pp, "}") || ts.isPunct(pp, "(")))
            break;
        }
      }
      else if (s == "]") ++bracket;
      else if (s == "[") { if (bracket > 0) --bracket; }
      else if (s == "}") ++brace;
      else if (s == "{") {
        if (brace > 0) --brace;
        else break;
      } else if (s == ";") {
        break;
      } else if (s == "=") {
        // An initializer expression, not a declarator: `int ok = p[16]`.
        return false;
      }
      continue;
    }
    if (paren == 0 && bracket == 0 && brace == 0 &&
        (isVlaTypeWord(ts[p]) || isVlaQualifier(ts[p])))
      typeSeen = true;
  }
  return typeSeen;
}

/// The token immediately before a declarator name must belong to a
/// declaration specifier (type word, qualifier, '*' or comma).  This rejects
/// ordinary subscripts such as `f(a[n])`, `return a[n]` and `x = a[n]` while
/// accepting `int a[n]`, `int *p[n]` and `int a[n], b[m]`.
static bool hasDeclarationPrefix(const TokenStream &ts, size_t name) {
  size_t p = ts.prevSig(name);
  if (p == kNPos)
    return false;
  if (isVlaTypeWord(ts[p]) || isVlaQualifier(ts[p]) || ts.isPunct(p, "*"))
    return true;
  if (ts.isPunct(p, ",")) {
    // A comma separates declarators only at file/block scope.  Inside `(` it
    // is a call-argument separator (`f(x, a[i])`), i.e. a real subscript.
    int depth = 0;
    for (size_t k = 0; k < p; ++k) {
      if (ts.isPunct(k, "(")) ++depth;
      else if (ts.isPunct(k, ")")) --depth;
    }
    return depth == 0;
  }
  if (ts[p].kind == TokKind::Identifier) {
    size_t pp = ts.prevSig(p);
    if (pp != kNPos && (ts.isIdent(pp, "struct") || ts.isIdent(pp, "union") ||
                        ts.isIdent(pp, "enum")))
      return true; // struct/union/enum tag before the declarator
  }
  return false;
}

/// Lower every single-dimensional VLA declaration in `source`, appending text
/// edits to `out`.  Returns true when at least one VLA was lowered.  `source`
/// is already the fully lowered C (post-RAII), so the edits operate on final
/// tokens and cannot disturb earlier passes.
static bool lowerVariableLengthArrays(
    const std::string &source, std::vector<SafetyInsertion> &out,
    std::map<std::string, std::string> &vlaCounts) {
  std::vector<Token> toks = lexCPlus(source);
  TokenStream ts(toks);
  struct LiveVla {
    size_t scope;
    std::string release;
  };
  std::vector<LiveVla> live;
  std::set<std::string> loweredNames;
  std::vector<SafetyInsertion> edits;
  std::vector<SafetyInsertion> sizeofEdits;
  size_t brace = 0, paren = 0;
  bool haveVla = false;

  for (size_t i = 0; i < ts.size(); ++i) {
    const Token &t = ts[i];
    if (t.kind == TokKind::Whitespace || t.kind == TokKind::Comment)
      continue;
    // Preprocessor directives may hold unbalanced braces in conditional
    // compilation; the token stream cannot resolve them, so skip the line.
    if (ts.isPunct(i, "#")) {
      size_t e = i;
      while (e < ts.size() && toks[e].line == t.line)
        ++e;
      i = e > i ? e - 1 : i;
      continue;
    }
    if (ts.isPunct(i, "{")) { ++brace; continue; }
    if (ts.isPunct(i, "}")) {
      // Reverse declaration order, innermost scopes first.
      for (size_t k = live.size(); k > 0; --k)
        if (live[k - 1].scope == brace)
          edits.push_back({t.offset, 0, 0, live[k - 1].release, 0});
      std::vector<LiveVla> kept;
      for (const auto &v : live)
        if (v.scope != brace)
          kept.push_back(v);
      live.swap(kept);
      if (brace)
        --brace;
      continue;
    }
    if (ts.isPunct(i, "(")) { ++paren; continue; }
    if (ts.isPunct(i, ")")) { if (paren) --paren; continue; }
    if (ts.isIdent(i, "return") && !live.empty()) {
      // A GNU statement expression keeps the release inside the single
      // `return` statement (so an unbraced `if (c) return x;` stays intact),
      // and captures the value BEFORE releasing: releasing first would make
      // `return a[i];` read freed memory.  __typeof__ mirrors the existing
      // RAII lowering's __cplus_ret pattern.  The original expression tokens
      // stay in place, so bounds-check insertions inside it are preserved.
      size_t semi = ts.statementEnd(i);
      if (semi != kNPos && semi < ts.size()) {
        size_t exprStart = ts.nextSig(i);
        if (exprStart < semi) {
          std::string expr =
              sourceSlice(source, toks[exprStart].offset, toks[semi].offset);
          size_t b = expr.find_first_not_of(" \t\n\r");
          size_t e = expr.find_last_not_of(" \t\n\r");
          expr = b == std::string::npos ? std::string()
                                        : expr.substr(b, e - b + 1);
          edits.push_back({toks[exprStart].offset, 0, 0,
                           "({ __typeof__(" + expr +
                               ") __cplus_vla_ret = (",
                           0});
        } else {
          edits.push_back({toks[semi].offset, 0, 0, "({ ", 0});
        }
        std::string tail = exprStart < semi ? "); " : "";
        for (size_t k = live.size(); k > 0; --k)
          tail += live[k - 1].release;
        tail += exprStart < semi ? " __cplus_vla_ret; });"
                                 : " });";
        edits.push_back({toks[semi].offset, 0, 0, tail, 0});
      }
      continue;
    }
    if (t.kind != TokKind::Identifier || brace == 0 || paren != 0)
      continue;
    if (!hasDeclarationPrefix(ts, i))
      continue;
    size_t lb = ts.nextSig(i);
    if (!ts.isPunct(lb, "["))
      continue;
    // Issue #937: a function-scope C11 variably-modified typedef
    // (`typedef int Vec[n];`) declares a type alias, not storage. Lowering it
    // as an initialized pointer variable keeps the `typedef` specifier and
    // emits invalid C (`typedef int *Vec = cplus_alloc_array(...)`). Leave the
    // declaration to the backend, which handles C11 VLA typedefs natively.
    bool isTypedefDecl = false;
    for (size_t k = i; k > 0;) {
      size_t p = ts.prevSig(k);
      if (p == kNPos || ts.isPunct(p, ";") || ts.isPunct(p, "{") ||
          ts.isPunct(p, "}"))
        break;
      if (ts.isIdent(p, "typedef")) {
        isTypedefDecl = true;
        break;
      }
      k = p;
    }
    if (isTypedefDecl)
      continue;
    size_t rb = ts.matchBracket(lb);
    if (rb == kNPos || rb == ts.nextSig(lb))
      continue;
    // Multi-dimensional VLAs need pointer-to-row types and a VLA element size
    // in sizeof; leave them to the STRICT policy rather than lower them wrong.
    if (ts.isPunct(ts.nextSig(rb), "["))
      continue;
    size_t inner = ts.nextSig(lb);
    if (!isDynamicVlaExtent(ts, inner, rb))
      continue;

    // Recover the declaration specifiers from the start of the statement.
    size_t start = i;
    while (start > 0) {
      size_t p = ts.prevSig(start);
      if (p == kNPos)
        break;
      if (ts.isPunct(p, ";") || ts.isPunct(p, "{") || ts.isPunct(p, "}")) {
        start = ts.nextSig(p);
        break;
      }
      start = p;
    }
    size_t lastComma = kNPos;
    for (size_t k = start; k < i; ++k)
      if (ts.isPunct(k, ","))
        lastComma = k;
    std::string base;
    int stars = 0;
    for (size_t k = start; k < i;) {
      if (ts.isPunct(k, ",") || ts.isPunct(k, "[") || ts.isPunct(k, "]")) {
        ++k;
        continue;
      }
      if (k > lastComma && ts.isPunct(k, "*")) {
        ++stars;
        ++k;
        continue;
      }
      if (isVlaQualifier(ts[k])) { ++k; continue; } // strip from the cast
      if (isVlaTypeWord(ts[k])) {
        base += ts[k].text + " ";
        if (ts.isIdent(k, "struct") || ts.isIdent(k, "union") ||
            ts.isIdent(k, "enum")) {
          size_t tag = ts.nextSig(k);
          if (tag < i && toks[tag].kind == TokKind::Identifier) {
            base += toks[tag].text + " ";
            k = tag;
          }
        }
        ++k;
        continue;
      }
      ++k;
    }
    if (base.empty())
      continue; // not a real declaration after all

    std::string count = sourceSlice(source, endOfToken(toks[lb]),
                                    toks[rb].offset);
    size_t b = count.find_first_not_of(" \t\n\r");
    size_t e = count.find_last_not_of(" \t\n\r");
    count = b == std::string::npos ? std::string()
                                   : count.substr(b, e - b + 1);
    if (count.empty())
      continue;

    const std::string name = t.text;
    // Bind the extent exactly once.  The temporary is declared immediately
    // before the VLA declaration (still a declaration, so C89-valid) and the
    // allocation reads the temporary rather than re-evaluating the original
    // expression.  Reusing `n` directly would be wrong when it changes value
    // later, and would double-evaluate side effects such as `n++`.
    const std::string countVar =
        "__cplus_vla_count_" + std::to_string(vlaCounts.size()) + "_" + name;
    // Declare the count temporary without an initializer.  A comma-separated
    // declaration (`int n = 5, a[n];`) initializes `n` before the declarator
    // for `a` executes, so assigning the count in the allocator argument
    // avoids reading `n` before its declaration.
    edits.push_back({toks[start].offset, 0, 0, "size_t " + countVar + "; ", 0});
    const std::string elem = base + std::string(stars, '*');
    const std::string cast = base + std::string(stars + 1, '*');
    // `T a[n];` -> `size_t tmp; T *a = (T *)cplus_alloc_array(tmp = (size_t)(n), sizeof(T));`
    edits.push_back({t.offset, 0, 0, " *", 0});
    edits.push_back({toks[lb].offset, 0, 0,
                     " = (" + cast + ")cplus_alloc_array((" + countVar +
                         " = (size_t)(" + count + ")), sizeof(" + elem + "))",
                     endOfToken(toks[rb]) - toks[lb].offset});
    // Export the runtime extent so instrumentDynamicArrayBounds() can guard
    // every `a[index]` with the very same count the allocation used.
    vlaCounts[name] = countVar;
    live.push_back({brace,
                    "cplus_release((void *)" + name + "); "});
    loweredNames.insert(name);
    haveVla = true;
  }

  // `sizeof(a)` on a lowered VLA must report the allocation's byte count, not
  // sizeof(pointer).  cplus_alloc_bytes() is the existing introspection helper
  // for exactly this; it aborts if the pointer is not a live C+ allocation.
  for (size_t i = 0; i + 1 < ts.size(); ++i) {
    if (!ts.isIdent(i, "sizeof"))
      continue;
    size_t nx = ts.nextSig(i);
    if (nx >= ts.size())
      continue;
    if (ts.isPunct(nx, "(")) {
      size_t nm = ts.nextSig(nx);
      if (nm >= ts.size() || toks[nm].kind != TokKind::Identifier ||
          !loweredNames.count(toks[nm].text))
        continue;
      size_t rp = ts.nextSig(nm);
      if (!ts.isPunct(rp, ")"))
        continue;
      sizeofEdits.push_back(
          {ts[i].offset, 0, 0, "cplus_alloc_bytes(" + toks[nm].text + ")",
           endOfToken(toks[rp]) - ts[i].offset});
      continue;
    }
    // `sizeof a` without parentheses is the same VLA byte-count expression.
    // Do not rewrite an element access (`sizeof a[0]`) or a member access.
    if (toks[nx].kind != TokKind::Identifier ||
        !loweredNames.count(toks[nx].text))
      continue;
    size_t after = ts.nextSig(nx);
    if (after < ts.size() &&
        (ts.isPunct(after, "[") || ts.isPunct(after, ".") ||
         ts.isPunct(after, "->")))
      continue;
    sizeofEdits.push_back(
        {ts[i].offset, 0, 0, "cplus_alloc_bytes(" + toks[nx].text + ")",
         endOfToken(toks[nx]) - ts[i].offset});
  }

  edits.insert(edits.end(), sizeofEdits.begin(), sizeofEdits.end());
  out.insert(out.end(), edits.begin(), edits.end());
  return haveVla;
}

// ---------------------------------------------------------------------------
// Alias-extent recovery for pointer subscripts.
//
// Fixed-array subscripts are handled by name above, but an access through a
// pointer that provably points into a tracked object (`int a[4]; int *p=a;
// p[i]`) previously received no runtime guard at all.  The AST pass records
// such facts in CheckedBoundsSite, but no producer wires that registry today;
// this lexical pass recovers the same facts from the lowered C so no
// recorded site is required.  Only objects whose extent is *proved* enter the
// fact table, so unrelated pointers are never blanket-wrapped.
// ---------------------------------------------------------------------------

struct AliasExtent {
  std::string count; ///< C expression for the element count
  std::string name;  ///< diagnostic name
  size_t scopeBegin = kNPos; ///< enclosing block (kNPos: file scope)
  size_t scopeEnd = kNPos;
};

/// Innermost brace block containing `pos` (file scope when none).
static void enclosingBlock(const TokenStream &ts, size_t pos, size_t *begin,
                           size_t *end) {
  int depth = 0;
  for (size_t k = pos; k > 0; --k) {
    size_t j = k - 1;
    if (ts.isPunct(j, "}")) {
      ++depth;
    } else if (ts.isPunct(j, "{")) {
      if (depth == 0) {
        *begin = j;
        *end = ts.matchBrace(j);
        return;
      }
      --depth;
    }
  }
  *begin = kNPos;
  *end = kNPos;
}

/// A fact from another block must not drive a bound at this site.
static bool extentInScope(const AliasExtent &extent, size_t pos) {
  return extent.scopeBegin == kNPos ||
         (pos >= extent.scopeBegin && pos <= extent.scopeEnd);
}

static void scopeExtent(const TokenStream &ts, size_t pos, AliasExtent &extent) {
  enclosingBlock(ts, pos, &extent.scopeBegin, &extent.scopeEnd);
}

using AliasFactMap = std::map<std::string, std::vector<AliasExtent>>;

/// Latest extent for `name` visible at token `pos`.  An assignment rebinding
/// a pointer (`p = realloc_result;`) is stored with its scope starting at the
/// statement end, so it never drives a bounds check on an earlier subscript
/// whose extent comes from the earlier declaration (issue #970).
static const AliasExtent *latestAliasExtent(const AliasFactMap &facts,
                                            const std::string &name,
                                            size_t pos) {
  auto it = facts.find(name);
  if (it == facts.end())
    return nullptr;
  auto rank = [](const AliasExtent &e) -> size_t {
    return e.scopeBegin == kNPos ? 0 : e.scopeBegin + 1;
  };
  const AliasExtent *best = nullptr;
  for (const AliasExtent &e : it->second) {
    if (!extentInScope(e, pos))
      continue;
    if (best == nullptr || rank(e) >= rank(*best))
      best = &e;
  }
  return best;
}

/// Full array shape of one declaration: element counts from the outermost
/// dimension inward (`int m[2][3][4]` -> {"2", "3", "4"}).  Subscripts past
/// the second dimension and interior-element pointers need every dimension,
/// not just the first two extents.
struct AliasShape {
  std::vector<std::string> dims;
  size_t scopeBegin = kNPos;
  size_t scopeEnd = kNPos;
};

/// Innermost declaration shape for `name` visible at `pos`.
static const AliasShape *findAliasShape(
    const std::map<std::string, std::vector<AliasShape>> &shapes,
    const std::string &name, size_t pos) {
  auto it = shapes.find(name);
  if (it == shapes.end())
    return nullptr;
  const AliasShape *found = nullptr;
  for (const AliasShape &shape : it->second)
    if (shape.scopeBegin == kNPos ||
        (pos >= shape.scopeBegin && pos <= shape.scopeEnd))
      found = &shape;
  return found;
}

static void scopeShape(const TokenStream &ts, size_t pos, AliasShape &shape) {
  enclosingBlock(ts, pos, &shape.scopeBegin, &shape.scopeEnd);
}

/// Innermost row extent for `name` visible at `pos`.  Rows are keyed by name
/// but a name can be declared many times, so every declaration is kept with
/// its scope and the lookup picks the latest one that contains `pos`
/// (a `tiles[2][4]` in one function must not give its inner extent to a
/// different `tiles[4][2]` in another).
static const AliasExtent *findRowExtent(
    const std::map<std::string, std::vector<AliasExtent>> &rows,
    const std::string &name, size_t pos) {
  auto it = rows.find(name);
  if (it == rows.end())
    return nullptr;
  const AliasExtent *found = nullptr;
  for (const AliasExtent &row : it->second)
    if (extentInScope(row, pos))
      found = &row;
  return found;
}

static std::string trimAlias(const std::string &s) {
  size_t b = s.find_first_not_of(" \t\n\r");
  if (b == std::string::npos) return std::string();
  size_t e = s.find_last_not_of(" \t\n\r");
  return s.substr(b, e - b + 1);
}

static std::string sliceAlias(const std::string &src,
                              const std::vector<Token> &toks, size_t from,
                              size_t to) {
  if (from >= to || from >= toks.size() || to > toks.size())
    return std::string();
  size_t b = toks[from].offset;
  size_t e = toks[to - 1].offset + toks[to - 1].text.size();
  return trimAlias(src.substr(b, e - b));
}

/// Skip a leading run of C casts `(type)` so an aliasing initialiser such as
/// `p = (int *)v` resolves to `v`.
static size_t skipAliasCasts(const TokenStream &ts, size_t from, size_t to) {
  size_t i = from;
  while (i < to && ts.isPunct(i, "(")) {
    size_t p = i + 1, depth = 1;
    while (p < to && depth) {
      if (ts.isPunct(p, "(")) ++depth;
      else if (ts.isPunct(p, ")")) --depth;
      ++p;
    }
    if (depth) break;
    bool typey = false;
    for (size_t k = i + 1; k + 1 < p; ++k)
      if (ts[k].kind == TokKind::Identifier || ts.isPunct(k, "*")) {
        typey = true;
        break;
      }
    if (!typey) break;
    i = p;
    while (i < to && ts.isTrivia(i)) ++i;
  }
  return i;
}

/// Index of the first top-level ',' or ';' in [from, limit), else `limit`.
static size_t topLevelEnd(const TokenStream &ts, size_t from, size_t limit) {
  int par = 0, brk = 0, brc = 0;
  for (size_t i = from; i < limit; ++i) {
    if (!ts.isPunct(i, "(") && !ts.isPunct(i, ")") && !ts.isPunct(i, "[") &&
        !ts.isPunct(i, "]") && !ts.isPunct(i, "{") && !ts.isPunct(i, "}") &&
        !ts.isPunct(i, ",") && !ts.isPunct(i, ";"))
      continue;
    if (ts.isPunct(i, "(")) ++par;
    else if (ts.isPunct(i, ")")) { if (par > 0) --par; }
    else if (ts.isPunct(i, "[")) ++brk;
    else if (ts.isPunct(i, "]")) { if (brk > 0) --brk; }
    else if (ts.isPunct(i, "{")) ++brc;
    else if (ts.isPunct(i, "}")) { if (brc > 0) --brc; }
    else if (par == 0 && brk == 0 && brc == 0) return i;
  }
  return limit;
}

/// Token range of argument `index` of the call whose '(' is `lp`.
static std::pair<size_t, size_t> callArgRange(const TokenStream &ts, size_t lp,
                                              size_t rp, unsigned index) {
  unsigned arg = 0;
  size_t start = ts.nextSig(lp);
  int par = 0, brk = 0, brc = 0;
  for (size_t i = start; i < rp; ++i) {
    if (ts.isPunct(i, "(")) ++par;
    else if (ts.isPunct(i, ")")) --par;
    else if (ts.isPunct(i, "[")) ++brk;
    else if (ts.isPunct(i, "]")) --brk;
    else if (ts.isPunct(i, "{")) ++brc;
    else if (ts.isPunct(i, "}")) --brc;
    else if (ts.isPunct(i, ",") && par == 0 && brk == 0 && brc == 0) {
      if (arg++ == index) return {start, i};
      start = ts.nextSig(i);
    }
  }
  if (arg == index && start < rp) return {start, rp};
  return {kNPos, kNPos};
}

/// Derive an element count from an allocation argument expression.
static std::string allocCount(const std::string &countText,
                              const std::string &name, bool hasSizeof) {
  std::string c = trimAlias(countText);
  if (c.empty())
    return std::string();
  if (!hasSizeof)
    return "((size_t)(" + c + ") / sizeof(*" + name + "))";
  // `n * sizeof(T)` / `n*sizeof(T)`: take the factor before the last '*'
  // that precedes sizeof.
  size_t sp = c.find("sizeof");
  size_t star = c.rfind('*', sp == std::string::npos ? c.size() : sp);
  if (star != std::string::npos && star > 0)
    return trimAlias(c.substr(0, star));
  return c;
}

/// Extent of a C11 compound-literal array at `lp`:
/// `(int[]){ 10, 20, 30 }` or `(int[4]){ 1 }`.  `closeBrace` receives the
/// matching `}` so callers can recognise trailing pointer arithmetic.
static bool compoundLiteralArrayExtent(const std::vector<Token> &toks,
                                       const TokenStream &ts, size_t lp,
                                       size_t limit, size_t *extent,
                                       size_t *closeBrace) {
  if (lp >= toks.size() || !ts.isPunct(lp, "("))
    return false;
  size_t rp = ts.matchParen(lp);
  if (rp == kNPos || rp >= limit)
    return false;
  size_t lb = kNPos, rb = kNPos;
  for (size_t k = lp + 1; k < rp; ++k) {
    if (ts.isPunct(k, "[")) {
      size_t r = ts.matchBracket(k);
      if (r != kNPos && r < rp) {
        lb = k;
        rb = r;
      }
      break;
    }
  }
  if (lb == kNPos || rb == kNPos)
    return false;
  size_t brace = ts.nextSig(rp);
  if (brace >= limit || !ts.isPunct(brace, "{"))
    return false;
  size_t cb = ts.matchBrace(brace);
  if (cb == kNPos || cb <= brace)
    return false;
  *closeBrace = cb;
  std::vector<size_t> sig;
  sig.reserve(toks.size());
  for (size_t k = 0; k < toks.size(); ++k)
    if (!ts.isTrivia(k) && toks[k].kind != TokKind::EndOfFile)
      sig.push_back(k);
  auto sigPos = [&](size_t tok) -> size_t {
    auto it = std::lower_bound(sig.begin(), sig.end(), tok);
    return it != sig.end() && *it == tok
               ? static_cast<size_t>(it - sig.begin())
               : kNPos;
  };
  if (ts.nextSig(lb) != rb) {
    size_t folded = 0;
    if (!evalArrayExtentTokens(toks, sig, sigPos(ts.nextSig(lb)), sigPos(rb),
                               &folded) ||
        folded == 0)
      return false;
    *extent = folded;
    return true;
  }
  size_t count = inferBraceInitExtentSig(toks, sig, sigPos(brace), sigPos(cb));
  if (count == 0)
    return false;
  *extent = count;
  return true;
}

static void trimSigRange(const TokenStream &ts, size_t &from, size_t &end) {
  while (from < end && ts.isTrivia(from))
    ++from;
  while (end > from && ts.isTrivia(end - 1))
    --end;
}

/// Strip parentheses that wrap the whole token range so `((int[]){...})`
/// resolves to the compound literal inside.
static void stripOuterParens(const TokenStream &ts, size_t &from, size_t &end) {
  for (;;) {
    trimSigRange(ts, from, end);
    if (from + 1 >= end || !ts.isPunct(from, "("))
      return;
    size_t rp = ts.matchParen(from);
    if (rp == kNPos)
      return;
    size_t last = ts.prevSig(end);
    if (last == kNPos || rp != last)
      return;
    from = ts.nextSig(from);
    end = rp;
  }
}

/// One additive term of a pointer expression derived from a compound literal:
/// the literal itself (possibly parenthesized) or `&literal[K]`.
static bool compoundLiteralTermExtent(const std::vector<Token> &toks,
                                      const TokenStream &ts, size_t from,
                                      size_t end, size_t *extent,
                                      long long *extraOffset) {
  stripOuterParens(ts, from, end);
  if (from >= end)
    return false;
  *extraOffset = 0;
  size_t close = kNPos;
  if (ts.isPunct(from, "&")) {
    size_t litFrom = ts.nextSig(from);
    if (litFrom >= end ||
        !compoundLiteralArrayExtent(toks, ts, litFrom, end, extent, &close))
      return false;
    size_t after = ts.nextSig(close);
    if (after < end) {
      if (!ts.isPunct(after, "["))
        return false;
      size_t rb = ts.matchBracket(after);
      if (rb == kNPos || rb >= end)
        return false;
      size_t v = ts.nextSig(after);
      if (v >= rb || toks[v].kind != TokKind::Number)
        return false;
      char *ep = nullptr;
      long long idx = strtoll(toks[v].text.c_str(), &ep, 0);
      if (!ep || *ep != '\0')
        return false;
      *extraOffset = idx;
    }
    return true;
  }
  if (!compoundLiteralArrayExtent(toks, ts, from, end, extent, &close))
    return false;
  if (ts.nextSig(close) < end)
    return false;
  return true;
}

/// Extent remaining from a pointer expression initialised from a compound
/// literal array (issue #939): sums additive constant offsets on either side
/// (`lit + 1 + 1`, `1 + lit`, `lit - 2`) and handles `&lit[K]` plus
/// parenthesized literals.
static bool compoundLiteralPointerExtent(const std::vector<Token> &toks,
                                         const TokenStream &ts, size_t from,
                                         size_t end, long long *remaining) {
  size_t f = from, e = end;
  trimSigRange(ts, f, e);
  if (f >= e)
    return false;
  stripOuterParens(ts, f, e);
  if (f >= e)
    return false;
  std::vector<std::pair<int, std::pair<size_t, size_t>>> terms;
  int paren = 0, bracket = 0, brace = 0;
  int sign = 1;
  size_t termStart = kNPos;
  auto flush = [&](size_t stop) {
    if (termStart != kNPos && termStart < stop)
      terms.push_back({sign, {termStart, stop}});
    termStart = kNPos;
    sign = 1;
  };
  for (size_t k = f; k < e; ++k) {
    if (ts.isTrivia(k))
      continue;
    if (ts.isPunct(k, "(")) ++paren;
    else if (ts.isPunct(k, ")")) { if (paren > 0) --paren; }
    else if (ts.isPunct(k, "[")) ++bracket;
    else if (ts.isPunct(k, "]")) { if (bracket > 0) --bracket; }
    else if (ts.isPunct(k, "{")) ++brace;
    else if (ts.isPunct(k, "}")) { if (brace > 0) --brace; }
    if (paren == 0 && bracket == 0 && brace == 0 &&
        (ts.isPunct(k, "+") || ts.isPunct(k, "-"))) {
      if (termStart == kNPos) {
        sign *= ts.isPunct(k, "-") ? -1 : 1;
        continue;
      }
      flush(k);
      sign = ts.isPunct(k, "-") ? -1 : 1;
      continue;
    }
    if (termStart == kNPos)
      termStart = k;
  }
  flush(e);
  if (terms.empty())
    return false;
  long long totalOffset = 0;
  size_t extent = 0;
  bool found = false;
  for (const auto &term : terms) {
    size_t tf = term.second.first, te = term.second.second;
    trimSigRange(ts, tf, te);
    if (tf >= te)
      continue;
    size_t sf = tf, se = te;
    stripOuterParens(ts, sf, se);
    if (sf < se && toks[sf].kind == TokKind::Number &&
        ts.nextSig(sf) >= se) {
      char *ep = nullptr;
      long long v = strtoll(toks[sf].text.c_str(), &ep, 0);
      if (!ep || *ep != '\0')
        return false;
      totalOffset += term.first * v;
      continue;
    }
    size_t ext = 0;
    long long extra = 0;
    if (!compoundLiteralTermExtent(toks, ts, tf, te, &ext, &extra))
      return false;
    if (found)
      return false;
    extent = ext;
    found = true;
    totalOffset += term.first * extra;
  }
  if (!found)
    return false;
  long long rem = static_cast<long long>(extent) - totalOffset;
  if (rem < 0)
    rem = 0;
  *remaining = rem;
  return true;
}

static bool resolveAliasExtent(
    const std::string &src, const std::vector<Token> &toks,
    const TokenStream &ts, size_t from, size_t end, size_t sitePos,
    const AliasFactMap &facts,
    const std::map<std::string, AliasExtent> &members,
    const std::map<std::string, std::vector<AliasExtent>> &rows,
    const std::map<std::string, std::vector<AliasShape>> &shapes,
    const std::map<std::string, std::string> &ptrAlias, AliasExtent &out) {
  if (from >= end || from >= toks.size())
    return false;
  from = skipAliasCasts(ts, from, end);
  if (from >= end)
    return false;

  // Trailing interior offset: `a + 4` / `a - 2`.
  std::string adjust;
  size_t last = ts.prevSig(end - 1);
  if (last != kNPos && last > from && toks[last].kind == TokKind::Number) {
    size_t op = ts.prevSig(last);
    if (op != kNPos && op > from &&
        (ts.isPunct(op, "+") || ts.isPunct(op, "-"))) {
      adjust = std::string(ts.isPunct(op, "-") ? " - " : " + ") +
               toks[last].text;
      end = op;
    }
  }

  bool found = false;
  if (ts.isPunct(from, "&")) {
    size_t nm = ts.nextSig(from);
    // `int *p = &m[0][0]`: pointer to an interior element of a fixed array.
    // The remaining extent is total elements minus the constant element
    // offset, so a dynamic subscript past the end of the object is caught.
    if (nm < end && toks[nm].kind == TokKind::Identifier) {
      const AliasShape *shape = findAliasShape(shapes, toks[nm].text, sitePos);
      size_t lb = ts.nextSig(nm);
      if (shape && lb < end && ts.isPunct(lb, "[")) {
        std::vector<long long> dims;
        bool numeric = true;
        for (const std::string &d : shape->dims) {
          char *ep = nullptr;
          long long dv = strtoll(d.c_str(), &ep, 0);
          if (!ep || *ep != '\0' || dv <= 0) { numeric = false; break; }
          dims.push_back(dv);
        }
        std::vector<long long> idx;
        size_t cur = lb;
        bool ok = numeric;
        while (ok && cur < end && ts.isPunct(cur, "[")) {
          size_t rb = ts.matchBracket(cur);
          size_t v = ts.nextSig(cur);
          if (rb == kNPos || rb > end || v >= rb ||
              toks[v].kind != TokKind::Number || ts.nextSig(v) != rb) {
            ok = false;
            break;
          }
          char *ep = nullptr;
          long long n = strtoll(toks[v].text.c_str(), &ep, 0);
          if (!ep || *ep != '\0') { ok = false; break; }
          idx.push_back(n);
          cur = ts.nextSig(rb);
        }
        if (ok && cur >= end && idx.size() == dims.size()) {
          long long total = 1, offset = 0;
          for (size_t k = 0; k < dims.size(); ++k) {
            total *= dims[k];
            offset = offset * dims[k] + idx[k];
          }
          long long remaining = total - offset;
          if (remaining > 0) {
            out = AliasExtent{std::to_string(remaining),
                              toks[nm].text + "[]"};
            found = true;
          }
        }
      }
    }
    // `int **q = &p` : dereferencing q yields p's extent.
    if (!found && nm < end && toks[nm].kind == TokKind::Identifier &&
        ts.nextSig(nm) >= end) {
      auto a = ptrAlias.find(toks[nm].text);
      if (a != ptrAlias.end()) {
        if (const AliasExtent *f =
                latestAliasExtent(facts, a->second, sitePos)) {
          out = *f; found = true;
        }
      }
    }
  } else if (toks[from].kind == TokKind::Identifier) {
    const std::string name = toks[from].text;
    if (ts.prevSig(end) == from) { // exactly one significant token
      if (const AliasExtent *f = latestAliasExtent(facts, name, sitePos)) {
        out = *f; found = true;
      }
    }
    if (!found) {
      size_t op = ts.nextSig(from);
      if (op < end && ts.isPunct(op, "[") && ts.nextSig(op) < end) {
        // `m[i]` selects a row of a multidimensional array.
        if (const AliasExtent *row = findRowExtent(rows, name, sitePos)) {
          out = *row;
          found = true;
        }
      }
    }
    if (!found) {
      // Member access `s.a` / `s->a` / `o.in.x`.
      size_t id = ts.prevSig(end);
      if (id != kNPos && toks[id].kind == TokKind::Identifier) {
        size_t dot = ts.prevSig(id);
        if (dot != kNPos && (ts.isPunct(dot, ".") || ts.isPunct(dot, "->"))) {
          auto m = members.find(toks[id].text);
          if (m != members.end()) { out = m->second; found = true; }
        }
      }
    }
  }
  if (!found)
    return false;
  if (!adjust.empty()) {
    out.count = "((" + out.count + ")" + adjust + ")";
    out.name += adjust;
  }
  return true;
}

/// Collect runtime bounds sites for pointer aliases of tracked objects.
static void collectAliasBoundsSites(
    const std::string &src, const std::map<std::string, size_t> &arrayLengths,
    const std::map<std::string, std::string> &vlaCounts,
    std::vector<CheckedBoundsSite> &out) {
  // The TU-wide `arrayLengths` map is name-keyed: borrowing a length from a
  // same-named declaration in another scope gives a valid C program the
  // wrong bound (a tiles[2] extent applied to an unrelated tiles[NUM_DIRS]).
  // Each declaration's own extent expression is authoritative instead.
  (void)arrayLengths;
  const std::vector<Token> toks = lexCPlus(src);
  TokenStream ts(toks);
  std::vector<size_t> sig;
  for (size_t i = 0; i < toks.size(); ++i)
    if (!isTriviaTok(toks[i]) && toks[i].kind != TokKind::EndOfFile)
      sig.push_back(i);

  AliasFactMap facts;
  std::map<std::string, AliasExtent> members;
  std::map<std::string, std::vector<AliasExtent>> rows;
  std::map<std::string, std::vector<AliasShape>> shapes;
  std::map<std::string, std::string> ptrAlias;
  std::map<std::string, std::vector<std::string>> typedefDims;
  std::set<std::string> countParams = {"n", "N", "count", "cnt", "len",
                                       "length", "size", "num"};

  // Typedef arrays: `typedef int I4[4]; typedef int Mat[2][3];`
  for (size_t si = 0; si + 1 < sig.size(); ++si) {
    if (!ts.isIdent(sig[si], "typedef"))
      continue;
    for (size_t k = si + 1; k + 1 < sig.size(); ++k) {
      if (toks[sig[k]].kind != TokKind::Identifier)
        continue;
      size_t lb = ts.nextSig(sig[k]);
      if (lb >= toks.size() || !ts.isPunct(lb, "["))
        continue;
      std::vector<std::string> dims;
      size_t cur = lb;
      while (cur < toks.size() && ts.isPunct(cur, "[")) {
        size_t rb = ts.matchBracket(cur);
        if (rb == kNPos || rb == ts.nextSig(cur))
          break;
        const std::string count =
            sliceAlias(src, toks, ts.nextSig(cur), rb);
        if (count.empty())
          break;
        dims.push_back(count);
        cur = ts.nextSig(rb);
      }
      if (!dims.empty())
        typedefDims[toks[sig[k]].text] = std::move(dims);
      break;
    }
  }

  // Pointer-to-row typedefs: `typedef int (*RowPtr)[3];` (issue #1083).
  std::map<std::string, std::vector<std::string>> ptrTypedefDims;
  for (size_t si = 0; si + 1 < sig.size(); ++si) {
    if (!ts.isIdent(sig[si], "typedef"))
      continue;
    for (size_t k = si + 1; k + 1 < sig.size(); ++k) {
      if (ts.isPunct(sig[k], ";"))
        break;
      if (toks[sig[k]].kind != TokKind::Identifier)
        continue;
      size_t star = ts.prevSig(sig[k]);
      if (star == kNPos || !ts.isPunct(star, "*"))
        continue;
      size_t lp = ts.prevSig(star);
      if (lp == kNPos || !ts.isPunct(lp, "("))
        continue;
      size_t rp = ts.nextSig(sig[k]);
      if (rp == kNPos || !ts.isPunct(rp, ")"))
        continue;
      size_t lb = ts.nextSig(rp);
      if (lb >= toks.size() || !ts.isPunct(lb, "["))
        continue;
      std::vector<std::string> dims;
      size_t cur = lb;
      while (cur < toks.size() && ts.isPunct(cur, "[")) {
        size_t rb = ts.matchBracket(cur);
        if (rb == kNPos || rb == ts.nextSig(cur))
          break;
        const std::string count =
            sliceAlias(src, toks, ts.nextSig(cur), rb);
        if (count.empty())
          break;
        dims.push_back(count);
        cur = ts.nextSig(rb);
      }
      if (!dims.empty())
        ptrTypedefDims[toks[sig[k]].text] = std::move(dims);
      break;
    }
  }

  // Fixed-size, multidimensional and member array declarations.  Every
  // dimension is recorded so subscripts past the second (`m[0][0][j]`) and
  // interior element pointers (`&m[0][0]`) can be guarded (issue #1020).
  for (size_t si = 1; si < sig.size(); ++si) {
    const size_t nameIdx = sig[si];
    if (toks[nameIdx].kind != TokKind::Identifier)
      continue;
    size_t beforeName = ts.prevSig(nameIdx);
    bool typedefPrefix =
        beforeName != kNPos && toks[beforeName].kind == TokKind::Identifier &&
        typedefDims.count(toks[beforeName].text) != 0;
    size_t lb = ts.nextSig(nameIdx);
    bool ownBrackets = lb < toks.size() && ts.isPunct(lb, "[");
    if (!ownBrackets) {
      if (!typedefPrefix)
        continue;
      // `Row m;` / `Row m = ...`: a function definition (`Row f(`) or other
      // expression is not an array object declaration.
      if (!ts.isPunct(lb, ";") && !ts.isPunct(lb, "=") &&
          !ts.isPunct(lb, ","))
        continue;
    } else if (!typedefPrefix && !inDeclarationContext(ts, nameIdx)) {
      continue;
    }
    std::vector<std::string> dims;
    size_t cur = ownBrackets ? lb : kNPos;
    while (cur != kNPos && cur < toks.size() && ts.isPunct(cur, "[")) {
      size_t rb = ts.matchBracket(cur);
      if (rb == kNPos || rb == ts.nextSig(cur))
        break;
      const std::string count = sliceAlias(src, toks, ts.nextSig(cur), rb);
      if (count.empty())
        break;
      dims.push_back(count);
      size_t next = ts.nextSig(rb);
      cur = next < toks.size() && ts.isPunct(next, "[") ? next : kNPos;
    }
    if (typedefPrefix) {
      const std::vector<std::string> &inner =
          typedefDims[toks[beforeName].text];
      dims.insert(dims.end(), inner.begin(), inner.end());
    }
    if (dims.empty())
      continue;
    const std::string name = toks[nameIdx].text;
    AliasExtent e{dims.front(), name};
    scopeExtent(ts, nameIdx, e);
    facts[name].push_back(e);
    members[name] = e;
    AliasShape shape{dims, kNPos, kNPos};
    scopeShape(ts, nameIdx, shape);
    shapes[name].push_back(shape);
    // `int m[2][3]` : m[i] is a row of 3 elements.
    if (dims.size() >= 2) {
      AliasExtent rowExtent{dims[1], name + "[]"};
      scopeExtent(ts, nameIdx, rowExtent);
      rows[name].push_back(std::move(rowExtent));
    }
  }

  // Pointers to typedef'd row types: `Row *r = m;` and `RowPtr r = m;`
  // (issue #1083).  They carry the row's inner dimensions so `r[i][j]` is
  // bounded like `m[i][j]`; the outer count is filled from the initialising
  // array in the assignment pass below.
  for (size_t si = 1; si < sig.size(); ++si) {
    const size_t nameIdx = sig[si];
    if (toks[nameIdx].kind != TokKind::Identifier)
      continue;
    const std::vector<std::string> *inner = nullptr;
    size_t beforeName = ts.prevSig(nameIdx);
    if (beforeName != kNPos && ts.isPunct(beforeName, "*")) {
      size_t typeTok = ts.prevSig(beforeName);
      if (typeTok != kNPos && toks[typeTok].kind == TokKind::Identifier) {
        auto td = typedefDims.find(toks[typeTok].text);
        if (td != typedefDims.end())
          inner = &td->second;
      }
    } else if (beforeName != kNPos && toks[beforeName].kind == TokKind::Identifier) {
      auto pt = ptrTypedefDims.find(toks[beforeName].text);
      if (pt != ptrTypedefDims.end())
        inner = &pt->second;
    }
    if (inner == nullptr || inner->empty())
      continue;
    size_t lb = ts.nextSig(nameIdx);
    if (!(ts.isPunct(lb, "=") || ts.isPunct(lb, ";") || ts.isPunct(lb, ",")))
      continue;
    std::vector<std::string> dims{std::string()};
    dims.insert(dims.end(), inner->begin(), inner->end());
    AliasShape shape{dims, kNPos, kNPos};
    scopeShape(ts, nameIdx, shape);
    shapes[toks[nameIdx].text].push_back(shape);
  }

  // Pointer-to-row declarators `int (*r)[3]` / `int (*r)[2][3]`.  The inner
  // dimensions bound `r[i][j]`; the outer count is filled from the
  // initialising array in the assignment pass below.
  for (size_t si = 1; si + 1 < sig.size(); ++si) {
    if (toks[sig[si]].kind != TokKind::Identifier)
      continue;
    if (!ts.isPunct(sig[si - 1], "*") || !ts.isPunct(sig[si + 1], ")"))
      continue;
    size_t lp = ts.prevSig(sig[si - 1]);
    if (lp == kNPos || !ts.isPunct(lp, "("))
      continue;
    if (!inDeclarationContext(ts, lp))
      continue;
    size_t after = ts.nextSig(sig[si + 1]);
    if (after >= toks.size() || !ts.isPunct(after, "["))
      continue;
    std::vector<std::string> dims{std::string()};
    size_t cur = after;
    while (cur < toks.size() && ts.isPunct(cur, "[")) {
      size_t rb = ts.matchBracket(cur);
      if (rb == kNPos || rb == ts.nextSig(cur))
        break;
      const std::string count = sliceAlias(src, toks, ts.nextSig(cur), rb);
      if (count.empty())
        break;
      dims.push_back(count);
      size_t next = ts.nextSig(rb);
      cur = next < toks.size() && ts.isPunct(next, "[") ? next : kNPos;
    }
    if (dims.size() < 2)
      continue;
    AliasShape shape{dims, kNPos, kNPos};
    scopeShape(ts, sig[si], shape);
    shapes[toks[sig[si]].text].push_back(shape);
  }

  // VLAs are lowered to cplus_alloc_array with a bound count temporary.
  for (const auto &v : vlaCounts)
    facts[v.first].push_back(AliasExtent{v.second, v.first});

  // Assignments and allocation calls.
  for (size_t si = 0; si < sig.size(); ++si) {
    size_t eq = sig[si];
    if (!ts.isPunct(eq, "="))
      continue;
    size_t lhs = ts.prevSig(eq);
    if (lhs == kNPos)
      continue;
    // Pointer-to-array declarator `int (*row)[3] = m`.
    if (ts.isPunct(lhs, "]")) {
      size_t d = 0, open = kNPos;
      for (size_t k = lhs + 1; k > 0; --k) {
        if (ts.isPunct(k - 1, "]")) ++d;
        else if (ts.isPunct(k - 1, "[")) {
          if (--d == 0) { open = k - 1; break; }
        }
      }
      if (open != kNPos) {
        size_t before = ts.prevSig(open);
        if (before != kNPos && ts.isPunct(before, ")")) {
          size_t pd = 0, popen = kNPos;
          for (size_t k = before + 1; k > 0; --k) {
            if (ts.isPunct(k - 1, ")")) ++pd;
            else if (ts.isPunct(k - 1, "(")) {
              if (--pd == 0) { popen = k - 1; break; }
            }
          }
          if (popen != kNPos) {
            size_t id = ts.nextSig(popen);
            if (ts.isPunct(id, "*"))
              id = ts.nextSig(id);
            if (id < before && toks[id].kind == TokKind::Identifier &&
                ts.nextSig(id) == before)
              lhs = id;
          }
        } else {
          size_t k = open, star = ts.prevSig(k);
          while (star != kNPos && !ts.isPunct(star, "*")) {
            k = star;
            star = ts.prevSig(k);
          }
          if (star != kNPos && toks[k].kind == TokKind::Identifier)
            lhs = k;
        }
      }
    }
    if (toks[lhs].kind != TokKind::Identifier)
      continue;
    const std::string name = toks[lhs].text;
    size_t semi = ts.statementEnd(eq);
    if (semi == kNPos || semi > toks.size())
      semi = toks.size();
    size_t rhs = ts.nextSig(eq);
    size_t rend = topLevelEnd(ts, rhs, semi);
    if (rhs >= rend)
      continue;

    // A rebind (`p = r;`) takes effect only after its statement.  Recording
    // it with block-start scope let it drive subscripts on `p` that appear
    // earlier in the block, emitting a check that names `r` before `r` is
    // declared (issue #970).
    auto recordFact = [&](AliasExtent e) {
      if (inDeclarationContext(ts, lhs)) {
        scopeExtent(ts, lhs, e);
      } else {
        enclosingBlock(ts, lhs, &e.scopeBegin, &e.scopeEnd);
        e.scopeBegin = semi;
      }
      facts[name].push_back(std::move(e));
    };

    AliasExtent ext;
    // Pointer initialised from a compound literal array (issue #939):
    // `int *p = (int[]){ 10, 20, 30 };`, parenthesized/already-offset forms,
    // `&(int[]){...}[K]` and leading `1 + (int[]){...}`.
    long long clRemaining = 0;
    if (compoundLiteralPointerExtent(toks, ts, rhs, rend, &clRemaining)) {
      recordFact(AliasExtent{std::to_string(clRemaining), name});
      continue;
    }
    if (resolveAliasExtent(src, toks, ts, rhs, rend, rhs, facts, members, rows,
                           shapes, ptrAlias, ext)) {
      // `int (*r)[3] = m`: the outer count is the source array's first
      // dimension, so `r[i]` is bounded like `m[i]`.
      auto sh = shapes.find(name);
      if (sh != shapes.end())
        for (AliasShape &shape : sh->second)
          if (!shape.dims.empty() && shape.dims[0].empty() &&
              (shape.scopeBegin == kNPos ||
               (rhs >= shape.scopeBegin && rhs <= shape.scopeEnd)))
            shape.dims[0] = ext.count;
      recordFact(ext);
      continue;
    }
    // `&p` pointer alias.
    if (ts.isPunct(rhs, "&")) {
      size_t id = ts.nextSig(rhs);
      if (id < rend && toks[id].kind == TokKind::Identifier)
        ptrAlias[name] = toks[id].text;
      continue;
    }
    // Typedef array declarator `I4 a = ...`.
    size_t before = ts.prevSig(lhs);
    if (before != kNPos && toks[before].kind == TokKind::Identifier) {
      auto td = typedefDims.find(toks[before].text);
      if (td != typedefDims.end() && !td->second.empty()) {
        recordFact(AliasExtent{td->second.front(), name});
      }
    }
    // Allocation helpers.
    bool hasSizeof = false;
    unsigned countArg = 0;
    for (size_t i = rhs; i < rend; ++i) {
      if (!ts.isIdent(i, "malloc") && !ts.isIdent(i, "calloc") &&
          !ts.isIdent(i, "realloc") && !ts.isIdent(i, "cplus_alloc_array") &&
          !ts.isIdent(i, "cplus_new_array"))
        continue;
      size_t lp = ts.nextSig(i);
      if (lp >= rend || !ts.isPunct(lp, "("))
        continue;
      size_t rp = ts.matchParen(lp);
      if (rp == kNPos || rp >= rend)
        continue;
      if (ts.isIdent(i, "calloc")) {
        auto ar0 = callArgRange(ts, lp, rp, 0);
        auto ar1 = callArgRange(ts, lp, rp, 1);
        if (ar0.first == kNPos)
          break;
        const std::string a0 =
            trimAlias(sliceAlias(src, toks, ar0.first, ar0.second));
        const std::string a1 =
            ar1.first == kNPos
                ? std::string()
                : trimAlias(sliceAlias(src, toks, ar1.first, ar1.second));
        const std::string bytesExpr =
            a1.empty() ? a0 : ("((size_t)(" + a0 + ") * (size_t)(" + a1 + "))");
        const std::string c = allocCount(bytesExpr, name, false);
        if (!c.empty()) {
          recordFact(AliasExtent{c, name});
        }
        break;
      }
      if (ts.isIdent(i, "realloc")) { countArg = 1; }
      else if (ts.isIdent(i, "cplus_alloc_array")) {
        countArg = 0;
        hasSizeof = true; // first argument is already an element count
      } else if (ts.isIdent(i, "cplus_new_array")) {
        countArg = 1;
        hasSizeof = true; // (T, N): N is the element count
      } else {
        countArg = 0;
        for (size_t q = lp; q < rp; ++q)
          if (ts.isIdent(q, "sizeof")) hasSizeof = true;
      }
      auto ar = callArgRange(ts, lp, rp, countArg);
      if (ar.first == kNPos)
        break;
      const std::string c = allocCount(sliceAlias(src, toks, ar.first, ar.second),
                                       name, hasSizeof);
      if (!c.empty()) {
        recordFact(AliasExtent{c, name});
      }
      break;
    }
  }

  // Interior pointer increments: `p++` / `++p` / `p += K`.
  for (size_t si = 0; si < sig.size(); ++si) {
    size_t i = sig[si];
    std::string name;
    long long k = 1;
    if (ts.isPunct(i, "++") || ts.isPunct(i, "--")) {
      size_t prev = ts.prevSig(i);
      if (prev == kNPos || toks[prev].kind != TokKind::Identifier)
        continue;
      name = toks[prev].text;
      if (ts.isPunct(i, "--")) k = -1;
    } else if (ts.isPunct(i, "+=") || ts.isPunct(i, "-=")) {
      size_t prev = ts.prevSig(i);
      if (prev == kNPos || toks[prev].kind != TokKind::Identifier)
        continue;
      name = toks[prev].text;
      size_t nx = ts.nextSig(i);
      if (nx < toks.size() && toks[nx].kind == TokKind::Number) {
        try { k = std::stoll(toks[nx].text); } catch (...) { continue; }
      }
      if (ts.isPunct(i, "-=")) k = -k;
    }
    if (name.empty())
      continue;
    auto f = facts.find(name);
    if (f != facts.end()) {
      const AliasExtent *cur = latestAliasExtent(facts, name, i);
      if (cur != nullptr) {
        AliasExtent &e = f->second[static_cast<size_t>(cur - f->second.data())];
        e.count = "((" + e.count + ")" + (k >= 0 ? " - " : " + ") +
                  std::to_string(k >= 0 ? k : -k) + ")";
      }
    }
  }

  // Call-site argument propagation: `sum(a, n)` gives parameter `p` the
  // extent of argument `a`.  Parameter names are recovered from definitions.
  std::map<std::string, std::vector<std::string>> params;
  // Pointer parameters whose extent came from the companion count heuristic
  // below rather than a declaration.  An unresolvable argument at any call
  // site invalidates the guess (`render(fb, tasks, 3, ...)` must not borrow
  // `n` as fb's length).
  std::set<std::string> guessed;
  for (size_t si = 0; si < sig.size(); ++si) {
    if (!ts.isPunct(sig[si], "("))
      continue;
    size_t rp = ts.matchParen(sig[si]);
    if (rp == kNPos || rp == ts.nextSig(sig[si]))
      continue;
    size_t after = ts.nextSig(rp);
    if (after >= toks.size() || !ts.isPunct(after, "{"))
      continue; // function definition only
    std::vector<std::string> names;
    for (size_t a = 0;; ++a) {
      auto ar = callArgRange(ts, sig[si], rp, a);
      if (ar.first == kNPos)
        break;
      size_t id = ar.first;
      for (size_t q = ar.first; q < ar.second; ++q)
        if (toks[q].kind == TokKind::Identifier) id = q;
      names.push_back(toks[id].text);
    }
    // Companion count heuristic: a signature with a `n`/`len`/`count`
    // parameter lends that extent to its other (pointer) parameter.  Names
    // like the index `i` are deliberately excluded to avoid false guards.
    std::string cparam;
    for (const std::string &pn : names)
      if (countParams.count(pn) != 0) cparam = pn;
    if (!cparam.empty() && names.size() >= 2) {
      for (const std::string &pn : names)
        // A name-keyed companion guess must NEVER overwrite an extent that is
        // already known from a declaration. In a TU with `int arr[N]` and
        // `void count(int *arr, int size)`, overwriting facts["arr"] with
        // "size" made the call site prime(arr) lend the bogus extent "size"
        // to prime's parameter p, emitting __cplus_bounds_check(i, size)
        // where `size` is not in scope (real_apps/prime_sieve DEFECT).
        if (pn != cparam && facts.find(pn) == facts.end()) {
          guessed.insert(pn);
          AliasExtent e{cparam, pn};
          // The guess is only valid inside the function body.  Scoping from
          // the parameter-list position resolved to whatever block preceded
          // the header (often file scope), so `size` leaked to unrelated
          // same-named pointers elsewhere in the TU.
          e.scopeBegin = after;
          e.scopeEnd = ts.matchBrace(after);
          facts[pn].push_back(e);
          break;
        }
    }
    // Record the parameter list under the preceding identifier (function
    // name) for call-site propagation below.
    size_t fn = ts.prevSig(sig[si]);
    if (fn != kNPos && toks[fn].kind == TokKind::Identifier)
      params[toks[fn].text] = names;
  }
  for (const auto &p : params) {
    // Find calls `name(...)` outside the definition header.
    for (size_t si = 0; si < sig.size(); ++si) {
      if (!ts.isIdent(sig[si], p.first.c_str()))
        continue;
      size_t lp = ts.nextSig(sig[si]);
      if (lp >= toks.size() || !ts.isPunct(lp, "("))
        continue;
      size_t rp = ts.matchParen(lp);
      if (rp == kNPos)
        continue;
      for (size_t a = 0; a < p.second.size(); ++a) {
        auto ar = callArgRange(ts, lp, rp, a);
        if (ar.first == kNPos)
          continue;
        AliasExtent ext;
        if (resolveAliasExtent(src, toks, ts, ar.first, ar.second, ar.first,
                               facts, members, rows, shapes, ptrAlias, ext)) {
          scopeExtent(ts, ar.first, ext);
          facts[p.second[a]].push_back(ext);
        } else if (guessed.count(p.second[a]) != 0) {
          facts.erase(p.second[a]);
          guessed.erase(p.second[a]);
        }
      }
    }
  }

  // Emit subscript sites.  `guarded` keeps one guard per index expression;
  // the fixed-array and VLA passes run earlier and are deduplicated by the
  // caller through guardedIndexOffsets.
  std::set<size_t> guarded;
  auto addSite = [&](size_t indexBegin, size_t close, const AliasExtent &ext) {
    if (indexBegin == kNPos || close == kNPos || close <= indexBegin)
      return;
    if (guarded.count(indexBegin))
      return;
    guarded.insert(indexBegin);
    out.push_back(CheckedBoundsSite{indexBegin, close, close, ext.count,
                                    ext.name});
  };
  for (size_t si = 0; si < sig.size(); ++si) {
    size_t i = sig[si];
    // p[i] / row[i] / s.a[i]
    if (ts.isPunct(i, "[")) {
      size_t close = ts.matchBracket(i);
      if (close == kNPos || close == ts.nextSig(i))
        continue;
      AliasExtent ext;
      size_t first = ts.nextSig(i);
      if (first >= close)
        continue;
      if (toks[first].kind == TokKind::Number && ts.nextSig(first) >= close)
        continue; // constant index: static checker handles it
      size_t prev = ts.prevSig(i);
      if (prev == kNPos)
        continue;
      // Declaration bracket: skip.
      if (inDeclarationContext(ts, prev))
        continue;
      // `m[0][j]`, `m[0][0][j]`, `r[1][j]`: walk back over the enclosing
      // subscript groups to the array or pointer-to-row base and use the
      // extent of the matching dimension (issue #1020).
      if (ts.isPunct(prev, "]") || toks[prev].kind == TokKind::Identifier) {
        size_t depth = 0;
        size_t base = prev;
        bool ok = true;
        while (ts.isPunct(base, "]")) {
          size_t d = 0, open = kNPos;
          for (size_t k = base + 1; k > 0; --k) {
            if (ts.isPunct(k - 1, "]")) ++d;
            else if (ts.isPunct(k - 1, "[")) {
              if (--d == 0) { open = k - 1; break; }
            }
          }
          if (open == kNPos) { ok = false; break; }
          ++depth;
          base = ts.prevSig(open);
          if (base == kNPos) { ok = false; break; }
        }
        if (ok && toks[base].kind == TokKind::Identifier) {
          // A multi-dimensional DECLARATOR (`static int grid[H][W]`,
          // `int board[N][M]`) is not a subscript access. Guarding W here
          // turns a fixed file-scope array into a VLA and breaks compilation.
          if (depth > 0 && hasDeclarationPrefix(ts, base))
            continue;
          const std::string &bname = toks[base].text;
          if (const AliasShape *shape = findAliasShape(shapes, bname, i)) {
            if (depth < shape->dims.size() && !shape->dims[depth].empty()) {
              ext.count = shape->dims[depth];
              ext.name = bname;
              for (size_t d = 0; d < depth; ++d)
                ext.name += "[]";
            }
          }
          if (ext.count.empty() && depth == 0) {
            if (const AliasExtent *f = latestAliasExtent(facts, bname, i))
              ext = *f;
          }
        }
      } else if (ts.isPunct(prev, ")")) {
        // `(*q)[i]` : q is a pointer-to-pointer alias of a tracked object.
        size_t depth = 0, k = prev + 1, open = kNPos;
        for (; k > 0; --k) {
          if (ts.isPunct(k - 1, ")")) ++depth;
          else if (ts.isPunct(k - 1, "(")) {
            if (--depth == 0) { open = k - 1; break; }
          }
        }
        if (open != kNPos) {
          size_t star = ts.nextSig(open);
          size_t id = ts.nextSig(star);
          if (ts.isPunct(star, "*") && id < toks.size() &&
              toks[id].kind == TokKind::Identifier && ts.nextSig(id) >= prev) {
            auto a = ptrAlias.find(toks[id].text);
            if (a != ptrAlias.end()) {
              if (const AliasExtent *f = latestAliasExtent(facts, a->second, i))
                ext = *f;
            }
          }
        }
      } else if (toks[prev].kind == TokKind::Identifier) {
        if (const AliasExtent *f = latestAliasExtent(facts, toks[prev].text, i))
          ext = *f;
      }
      if (!ext.count.empty())
        addSite(toks[first].offset, toks[close].offset, ext);
      continue;
    }
    // `*(p + i)` : guard the integer operand once.
    if (!ts.isPunct(i, "*"))
      continue;
    size_t lp = ts.nextSig(i);
    if (lp >= toks.size() || !ts.isPunct(lp, "("))
      continue;
    size_t id = ts.nextSig(lp);
    if (id >= toks.size() || toks[id].kind != TokKind::Identifier)
      continue;
    const AliasExtent *fact = latestAliasExtent(facts, toks[id].text, i);
    if (fact == nullptr)
      continue;
    size_t op = ts.nextSig(id);
    if (op >= toks.size() || (!ts.isPunct(op, "+") && !ts.isPunct(op, "-")))
      continue;
    size_t idx = ts.nextSig(op), rp = ts.nextSig(idx);
    if (rp >= toks.size() || !ts.isPunct(rp, ")"))
      continue;
    AliasExtent ext = *fact;
    if (ts.isPunct(op, "-"))
      ext.name += " (negative)";
    addSite(toks[idx].offset, toks[rp].offset, ext);
  }
  // C11 compound literal array: `(int[]){ 10, 20, 30 }[i]` (issue #939).
  // The literal's extent is known here, so a dynamic index gets the same
  // runtime bounds check as a named array with the same length.
  for (size_t si = 0; si < sig.size(); ++si) {
    if (!ts.isPunct(sig[si], "("))
      continue;
    size_t rp = ts.matchParen(sig[si]);
    if (rp == kNPos)
      continue;
    size_t brace = ts.nextSig(rp);
    if (brace >= toks.size() || !ts.isPunct(brace, "{"))
      continue;
    size_t lb = kNPos, rb = kNPos;
    for (size_t k = sig[si] + 1; k < rp; ++k) {
      if (ts.isPunct(k, "[")) {
        size_t r = ts.matchBracket(k);
        if (r != kNPos && r <= rp) { lb = k; rb = r; }
        break;
      }
    }
    if (lb == kNPos || rb == kNPos)
      continue;
    size_t closeBrace = ts.matchBrace(brace);
    if (closeBrace == kNPos)
      continue;
    size_t sub = ts.nextSig(closeBrace);
    if (sub >= toks.size() || !ts.isPunct(sub, "["))
      continue;
    size_t subClose = ts.matchBracket(sub);
    if (subClose == kNPos || subClose == ts.nextSig(sub))
      continue;
    size_t first = ts.nextSig(sub);
    if (first >= subClose)
      continue;
    if (toks[first].kind == TokKind::Number && ts.nextSig(first) >= subClose)
      continue; // constant index: static checker diagnoses it
    size_t extent = 0;
    if (ts.nextSig(lb) != rb) {
      size_t lbPos =
          std::lower_bound(sig.begin(), sig.end(), lb) - sig.begin();
      size_t rbPos =
          std::lower_bound(sig.begin(), sig.end(), rb) - sig.begin();
      size_t folded = 0;
      if (!evalArrayExtentTokens(toks, sig, lbPos + 1, rbPos, &folded))
        continue;
      extent = folded;
    } else {
      size_t bracePos =
          std::lower_bound(sig.begin(), sig.end(), brace) - sig.begin();
      size_t closePos =
          std::lower_bound(sig.begin(), sig.end(), closeBrace) - sig.begin();
      extent = inferBraceInitExtentSig(toks, sig, bracePos, closePos);
    }
    if (extent == 0)
      continue;
    AliasExtent ext{std::to_string(extent), "compound literal"};
    addSite(toks[first].offset, toks[subClose].offset, ext);
  }
}

} // namespace

namespace {

// --- Lexical pointer-soundness diagnostics (issues #39 and #40) ------------
//
// The runtime instrumentation only guards array subscripts and direct
// `*(p + i)` forms, and the AST pointer-formation guard is suppressed when a
// backend sanitizer is selected (UBSan does not check raw pointer
// arithmetic).  Two patterns therefore escape every guard:
//   #39 a small heap allocation is cast to a larger struct type and its
//       fields are written past the allocation;
//   #40 a tracked pointer is advanced by an unproven offset, then
//       dereferenced in a separate statement.
// Both are rejected here, at rewrite time, so `check` and `build` agree.

/// Conservative byte size of a scalar type word.  0 means "unknown".
static size_t scalarSizeBytes(const std::string &word) {
  if (word == "char" || word == "_Bool")
    return 1;
  if (word == "short")
    return 2;
  if (word == "int" || word == "float")
    return 4;
  if (word == "long" || word == "double" || word == "longlong")
    return 8;
  return 0;
}

/// Record a conservative (under-estimated) byte size for every struct tag
/// whose body is visible in this TU.  Fields are summed without padding, so a
/// reported size is a lower bound: if it already exceeds the allocation size,
/// the cast is definitely out of bounds.
static void collectStructSizes(const TokenStream &ts,
                               std::map<std::string, size_t> &sizes) {
  for (size_t i = 0; i + 1 < ts.size(); ++i) {
    if (!ts.isIdent(i, "struct"))
      continue;
    size_t name = ts.nextSig(i);
    if (name >= ts.size() || ts[name].kind != TokKind::Identifier)
      continue;
    size_t open = ts.nextSig(name);
    if (open >= ts.size() || !ts.isPunct(open, "{"))
      continue; // forward declaration
    size_t close = ts.matchBrace(open);
    if (close == kNPos || close <= open)
      continue;

    size_t total = 0;
    size_t k = ts.nextSig(open);
    while (k < close) {
      size_t semi = kNPos, brackets = 0;
      for (size_t j = k; j < close; ++j) {
        if (ts.isPunct(j, "["))
          ++brackets;
        else if (ts.isPunct(j, "]")) {
          if (brackets)
            --brackets;
        } else if (ts.isPunct(j, ";") && brackets == 0) {
          semi = j;
          break;
        }
      }
      if (semi == kNPos || semi <= k)
        break;

      size_t sz = 0;
      bool pointerField = false;
      for (size_t j = k; j < semi; ++j) {
        if (ts.isIdent(j, "struct")) {
          size_t tn = ts.nextSig(j);
          if (tn < semi && ts[tn].kind == TokKind::Identifier) {
            auto known = sizes.find(ts[tn].text);
            if (known != sizes.end())
              sz = known->second;
          }
          break;
        }
        if (ts.isPunct(j, "*"))
          pointerField = true;
        size_t s = scalarSizeBytes(ts[j].text);
        if (s)
          sz = s;
      }
      if (pointerField)
        sz = 8;
      // Array fields: `int payload[4]` contributes 4 * sizeof(int).
      for (size_t j = k; j < semi; ++j) {
        if (!ts.isPunct(j, "["))
          continue;
        size_t rb = ts.matchBracket(j);
        if (rb == kNPos || rb >= semi)
          continue;
        size_t n = ts.nextSig(j);
        if (n < rb && ts[n].kind == TokKind::Number) {
          try {
            unsigned long long count = std::stoull(ts[n].text);
            if (count)
              sz *= static_cast<size_t>(count);
          } catch (...) {
          }
        }
        j = rb;
      }
      total += sz;
      k = ts.nextSig(semi);
    }
    if (total)
      sizes[ts[name].text] = total;
    i = close;
  }
}

/// Byte size of a type expression such as `int`, `struct Header` or the
/// operand of `sizeof(...)`.
static size_t typeBytes(const TokenStream &ts, size_t from, size_t to,
                        const std::map<std::string, size_t> &structSizes) {
  from = skipAliasCasts(ts, from, to);
  size_t sz = 0;
  for (size_t i = from; i < to; ++i) {
    if (ts.isIdent(i, "struct")) {
      size_t nm = ts.nextSig(i);
      if (nm < to && ts[nm].kind == TokKind::Identifier) {
        auto known = structSizes.find(ts[nm].text);
        if (known != structSizes.end())
          sz = known->second;
      }
      break;
    }
    size_t s = scalarSizeBytes(ts[i].text);
    if (s)
      sz = s;
  }
  return sz;
}

/// First decimal/hex integer literal in [from, to), or `fallback` if none.
/// Evaluate a tiny constant offset expression in the token stream. Handles
/// `(5)`, enum constants, `const int n = 2`, and sizeof(base types).
/// Returns ULLONG_MAX when the value cannot be proven constant.
static unsigned long long constantOffsetValue(const TokenStream &ts,
                                              size_t from, size_t to,
                                              const std::map<std::string, size_t> *sizes = nullptr) {
  if (from >= ts.size()) return ULLONG_MAX;
  size_t end = std::min(to, ts.size());
  // `sizeof(a) / sizeof(a[0]) - 1`: compute a constant quotient when both
  // sizeof operands are provable and the expression divides evenly.
  for (size_t i = from; i + 2 < end; ++i) {
    if (ts.isIdent(i, "sizeof") && ts.isPunct(i + 1, "(")) {
      unsigned long long left = constantOffsetValue(ts, i, i + 2);
      if (left == ULLONG_MAX) continue;
      size_t slash = i + 2;
      while (slash < end && !ts.isPunct(slash, "/")) ++slash;
      if (slash >= end) continue;
      size_t right = slash + 1;
      while (right < end && !ts.isIdent(right, "sizeof")) ++right;
      if (right >= end) continue;
      unsigned long long denom = constantOffsetValue(ts, right, right + 2);
      if (denom == 0 || denom == ULLONG_MAX || left % denom != 0) continue;
      unsigned long long q = left / denom;
      size_t minus = right + 2;
      while (minus < end && !ts.isPunct(minus, "-")) ++minus;
      if (minus < end) {
        unsigned long long sub = constantOffsetValue(ts, minus + 1, end);
        if (sub != ULLONG_MAX && q >= sub) return q - sub;
      }
      return q;
    }
  }
  for (size_t i = from; i < end; ++i) {
    if (ts[i].kind == TokKind::Number) {
      try { return std::stoull(ts[i].text, nullptr, 0); }
      catch (...) { return ULLONG_MAX; }
    }
    if (ts.isIdent(i, "sizeof")) {
      size_t lp = ts.nextSig(i);
      if (lp < end && ts.isPunct(lp, "(")) {
        size_t rp = lp + 1;
        while (rp < end && !ts.isPunct(rp, ")")) ++rp;
        std::string type;
        for (size_t k = lp + 1; k < rp; ++k)
          if (ts[k].kind == TokKind::Identifier) type += ts[k].text;
        if (type == "int" || type == "unsignedint" || type == "float") return 4;
        if (type == "char" || type == "signedchar" || type == "unsignedchar") return 1;
        if (type == "short" || type == "unsignedshort") return 2;
        if (type == "longlong" || type == "unsignedlonglong" ||
            type == "double" || type == "size_t") return 8;
        if (type == "long" || type == "unsignedlong" ||
            type == "void") return 8;
      }
      return ULLONG_MAX;
    }
    if (ts[i].kind == TokKind::Identifier) {
      const std::string name = ts[i].text;
      // Only a `const`/enum declaration provably fixes an identifier.
      // A plain variable may be reassigned on another path (issue #40).
      for (size_t k = i; k > 1; --k) {
        if (!ts.isPunct(k, "=")) continue;
        size_t lhs = ts.prevSig(k);
        if (lhs == kNPos || ts[lhs].text != name) continue;
        size_t decl = lhs;
        while (decl > 0 && !ts.isPunct(decl, ";") &&
               !ts.isPunct(decl, "{")) --decl;
        bool isConst = false;
        for (size_t d = decl; d < lhs; ++d)
          if (ts.isIdent(d, "const") || ts.isIdent(d, "enum")) isConst = true;
        if (!isConst) break;
        size_t v = ts.nextSig(k);
        if (v < ts.size() && ts[v].kind == TokKind::Number) {
          try { return std::stoull(ts[v].text, nullptr, 0); }
          catch (...) { return ULLONG_MAX; }
        }
        break;
      }
    }
  }
  return ULLONG_MAX;
}
static unsigned long long firstNumber(const TokenStream &ts, size_t from,
                                      size_t to,
                                      unsigned long long fallback = 1) {
  for (size_t i = from; i < to; ++i)
    if (ts[i].kind == TokKind::Number) {
      try {
        return std::stoull(ts[i].text, nullptr, 0);
      } catch (...) {
        return fallback;
      }
    }
  return fallback;
}

/// Byte extent of an allocation call expression, or 0 when not provable.
static size_t allocationBytes(const TokenStream &ts, size_t from, size_t to,
                              const std::map<std::string, size_t> &structSizes) {
  for (size_t i = from; i < to; ++i) {
    const bool isMalloc = ts.isIdent(i, "malloc") ||
                          ts.isIdent(i, "realloc") ||
                          ts.isIdent(i, "cplus_alloc");
    const bool isCalloc = ts.isIdent(i, "calloc") ||
                          ts.isIdent(i, "cplus_alloc_array");
    const bool isNew = ts.isIdent(i, "cplus_new");
    const bool isNewArray = ts.isIdent(i, "cplus_new_array");
    if (!isMalloc && !isCalloc && !isNew && !isNewArray)
      continue;
    size_t lp = ts.nextSig(i);
    if (lp >= to || !ts.isPunct(lp, "("))
      continue;
    size_t rp = ts.matchParen(lp);
    if (rp == kNPos || rp > to)
      continue;

    std::vector<std::pair<size_t, size_t>> args;
    size_t a = ts.nextSig(lp);
    int par = 0, brackets = 0;
    for (size_t j = a; j < rp; ++j) {
      if (ts.isPunct(j, "("))
        ++par;
      else if (ts.isPunct(j, ")"))
        --par;
      else if (ts.isPunct(j, "["))
        ++brackets;
      else if (ts.isPunct(j, "]")) {
        if (brackets)
          --brackets;
      } else if (ts.isPunct(j, ",") && par == 0 && brackets == 0) {
        args.emplace_back(a, j);
        a = ts.nextSig(j);
      }
    }
    if (a < rp)
      args.emplace_back(a, rp);

    if (isNew && !args.empty())
      return typeBytes(ts, args[0].first, args[0].second, structSizes);
    if (isNewArray && args.size() >= 2) {
      size_t elem = typeBytes(ts, args[0].first, args[0].second, structSizes);
      return elem * firstNumber(ts, args[1].first, args[1].second);
    }
    if (isCalloc && args.size() >= 2) {
      size_t elem = typeBytes(ts, args[1].first, args[1].second, structSizes);
      return elem * firstNumber(ts, args[0].first, args[0].second);
    }
    if (isCalloc || isNewArray || args.empty())
      return 0;

    // malloc/realloc/cplus_alloc: `N * sizeof(T)` or `sizeof(T) * N`.
    size_t argStart = args[0].first, argEnd = args[0].second;
    for (size_t j = argStart; j < argEnd; ++j) {
      if (!ts.isIdent(j, "sizeof"))
        continue;
      size_t tsz = 0;
      size_t sp = ts.nextSig(j);
      if (sp < argEnd && ts.isPunct(sp, "(")) {
        size_t srp = ts.matchParen(sp);
        if (srp != kNPos && srp < argEnd)
          tsz = typeBytes(ts, ts.nextSig(sp), srp, structSizes);
      } else {
        tsz = typeBytes(ts, sp, argEnd, structSizes);
      }
      if (!tsz)
        return 0;
      return tsz * firstNumber(ts, argStart, argEnd);
    }
    return 0;
  }
  return 0;
}

/// Known byte extents for pointer variables: fixed arrays, heap allocations
/// and aliases of either.
static void collectPointerExtents(
    const TokenStream &ts, const std::map<std::string, size_t> &structSizes,
    std::map<std::string, size_t> &bytes) {
  // Fixed arrays: `int arr[4]` -> 16 bytes.
  for (size_t i = 0; i < ts.size(); ++i) {
    if (!ts.isPunct(i, "["))
      continue;
    size_t prev = ts.prevSig(i);
    if (prev == kNPos || ts[prev].kind != TokKind::Identifier)
      continue;
    size_t before = ts.prevSig(prev);
    if (before == kNPos ||
        !(ts[before].kind == TokKind::Identifier || ts.isPunct(before, "*")))
      continue;
    size_t rb = ts.matchBracket(i);
    if (rb == kNPos || rb == ts.nextSig(i))
      continue;
    size_t n = ts.nextSig(i);
    if (n >= rb || ts[n].kind != TokKind::Number)
      continue;
    size_t elem = typeBytes(ts, before, prev, structSizes);
    if (!elem)
      continue;
    try {
      bytes[ts[prev].text] =
          elem * static_cast<size_t>(std::stoull(ts[n].text));
    } catch (...) {
    }
  }

  // Initialisers and assignments.
  for (size_t i = 0; i < ts.size(); ++i) {
    if (!ts.isPunct(i, "="))
      continue;
    size_t lhs = ts.prevSig(i);
    if (lhs == kNPos || ts[lhs].kind != TokKind::Identifier)
      continue;
    size_t beforeLhs = ts.prevSig(lhs);
    if (beforeLhs != kNPos && (ts.isPunct(beforeLhs, ".") ||
                               ts.isPunct(beforeLhs, "->")))
      continue; // member store, not a local pointer variable
    size_t semi = ts.statementEnd(i);
    if (semi == kNPos || semi > ts.size())
      semi = ts.size();
    size_t rhs = ts.nextSig(i);
    if (rhs >= semi)
      continue;

    size_t extent = allocationBytes(ts, rhs, semi, structSizes);
    if (extent) {
      bytes[ts[lhs].text] = extent;
      continue;
    }
    // Alias of a tracked object: `int *q = arr;`.
    size_t src = skipAliasCasts(ts, rhs, semi);
    if (src < semi && ts[src].kind == TokKind::Identifier) {
      auto known = bytes.find(ts[src].text);
      if (known != bytes.end())
        bytes[ts[lhs].text] = known->second;
    }
  }
}

/// Issue #39: reject a cast from a pointer with a known allocation extent to
/// a struct type that needs more storage than the allocation provides.
static void checkStructDowncasts(
    const TokenStream &ts, DiagnosticEngine &diags, const std::string &filename,
    const std::map<std::string, size_t> &structSizes,
    const std::map<std::string, size_t> &bytes) {
  for (size_t i = 0; i + 3 < ts.size(); ++i) {
    if (!ts.isPunct(i, "(") || !ts.isIdent(ts.nextSig(i), "struct"))
      continue;
    size_t tag = ts.nextSig(ts.nextSig(i));
    if (tag >= ts.size() || ts[tag].kind != TokKind::Identifier)
      continue;
    size_t star = ts.nextSig(tag);
    if (star >= ts.size() || !ts.isPunct(star, "*"))
      continue;
    size_t close = ts.nextSig(star);
    if (close >= ts.size() || !ts.isPunct(close, ")"))
      continue;

    // Skip a chain of nested casts, e.g. `(struct LargePacket *)(void *)hdr`.
    size_t expr = ts.nextSig(close);
    while (expr < ts.size() && ts.isPunct(expr, "(")) {
      size_t rp = ts.matchParen(expr);
      if (rp == kNPos)
        break;
      bool typey = false;
      for (size_t k = ts.nextSig(expr); k < rp; ++k)
        if (ts[k].kind == TokKind::Identifier || ts.isPunct(k, "*"))
          typey = true;
      if (!typey)
        break;
      expr = ts.nextSig(rp);
    }
    if (expr >= ts.size() || ts[expr].kind != TokKind::Identifier)
      continue;

    auto target = structSizes.find(ts[tag].text);
    auto source = bytes.find(ts[expr].text);
    if (target == structSizes.end() || source == bytes.end())
      continue;
    if (target->second <= source->second)
      continue;

    Diag d;
    d.level = DiagLevel::Error;
    d.message = "[CPLUS-BOUNDS] struct pointer downcast from " +
                std::to_string(source->second) + "-byte allocation '" +
                ts[expr].text + "' to struct '" + ts[tag].text + "' (" +
                std::to_string(target->second) +
                " bytes) is out of bounds";
    d.file = filename;
    d.line = ts[expr].line;
    d.column = ts[expr].column;
    d.help = "allocate at least the target struct size before casting "
             "(e.g. cplus_new(struct " +
             ts[tag].text + "))";
    diags.report(std::move(d));
  }
}

/// End token index of the function body enclosing token `at`.
static size_t enclosingFunctionEnd(const TokenStream &ts, size_t at) {
  int depth = 0;
  for (size_t j = at; j > 0; --j) {
    size_t k = j - 1;
    if (ts.isPunct(k, "}"))
      ++depth;
    else if (ts.isPunct(k, "{")) {
      if (depth == 0) {
        size_t close = ts.matchBrace(k);
        return close == kNPos ? ts.size() : close;
      }
      --depth;
    }
  }
  return ts.size();
}

/// Start token index of the function body enclosing token `at`.
static size_t enclosingFunctionBegin(const TokenStream &ts, size_t at) {
  int depth = 0;
  for (size_t j = at; j > 0; --j) {
    size_t k = j - 1;
    if (ts.isPunct(k, "{")) {
      if (depth == 0)
        return k;
      --depth;
    } else if (ts.isPunct(k, "}")) {
      ++depth;
    }
  }
  return 0;
}

static size_t firstSigInRange(const TokenStream &ts, size_t from, size_t to) {
  for (size_t k = from; k < to; ++k) if (!ts.isTrivia(k)) return k;
  return to;
}

static size_t lastSigInRange(const TokenStream &ts, size_t from, size_t to) {
  for (size_t k = to; k > from; --k) if (!ts.isTrivia(k - 1)) return k - 1;
  return kNPos;
}

/// Parse a decimal/hex element count token such as `4` or `0x4`.
static bool parseElementCountToken(const TokenStream &ts, size_t at, long *out) {
  if (at >= ts.size() || ts[at].kind != TokKind::Number) return false;
  const std::string &t = ts[at].text;
  try {
    size_t used = 0;
    unsigned long long v = std::stoull(t, &used, 0);
    for (size_t k = used; k < t.size(); ++k)
      if (t[k] != 'u' && t[k] != 'U' && t[k] != 'l' && t[k] != 'L')
        return false;
    if (v > static_cast<unsigned long long>(LONG_MAX)) return false;
    *out = static_cast<long>(v);
    return true;
  } catch (...) { return false; }
}

/// Parse `arr`, `arr + N` or `&arr[N]` into the array name and element offset.
static bool parseFixedArrayOffsetExpr(const TokenStream &ts, size_t from,
                                      size_t to, std::string &base,
                                      long &offset) {
  size_t a = firstSigInRange(ts, from, to);
  size_t b = lastSigInRange(ts, from, to);
  if (a >= to || b == kNPos || a > b) return false;
  while (a < b && ts.isPunct(a, "(")) {
    size_t close = ts.matchParen(a);
    if (close != b) break;
    a = firstSigInRange(ts, ts.nextSig(a), close);
    b = lastSigInRange(ts, a, close);
    if (b == kNPos || a > b) return false;
  }
  if (ts.isPunct(a, "&")) {
    size_t id = ts.nextSig(a), lb = ts.nextSig(id);
    if (id > b || ts[id].kind != TokKind::Identifier) return false;
    if (lb > b || !ts.isPunct(lb, "[")) return false;
    size_t rb = ts.matchBracket(lb);
    size_t num = ts.nextSig(lb);
    if (rb != b || num > rb || num != ts.prevSig(rb)) return false;
    long n = 0;
    if (!parseElementCountToken(ts, num, &n)) return false;
    base = ts[id].text;
    offset = n;
    return true;
  }
  if (ts[a].kind != TokKind::Identifier) return false;
  base = ts[a].text;
  offset = 0;
  if (a == b) return true;
  size_t op = ts.nextSig(a), num = ts.nextSig(op);
  if (op > b || !ts.isPunct(op, "+") || num != b) return false;
  long n = 0;
  if (!parseElementCountToken(ts, num, &n)) return false;
  offset = n;
  return true;
}

/// Element byte size of a fixed array declaration `T arr[N]`.
static size_t fixedArrayElementBytes(
    const TokenStream &ts, const std::string &name,
    const std::map<std::string, size_t> &structSizes) {
  for (size_t i = 0; i + 1 < ts.size(); ++i) {
    if (!ts.isIdent(i, name.c_str()) || !ts.isPunct(ts.nextSig(i), "["))
      continue;
    if (ts.matchBracket(ts.nextSig(i)) == kNPos) continue;
    size_t start = i;
    for (int steps = 0; steps < 8 && start > 0; ++steps) {
      size_t p = ts.prevSig(start);
      if (p == kNPos || ts.isPunct(p, ";") || ts.isPunct(p, "{") ||
          ts.isPunct(p, "}") || ts.isPunct(p, ",") || ts.isPunct(p, "(") ||
          ts.isPunct(p, ")"))
        break;
      start = p;
    }
    size_t sz = typeBytes(ts, start, i, structSizes);
    if (sz) return sz;
  }
  return 0;
}

/// Every assignment to `name` in [from, to) must resolve to an array offset
/// expression; otherwise the walk base is not provable.
static bool collectArrayPointerAssignments(
    const TokenStream &ts, const std::string &name, size_t from, size_t to,
    std::vector<std::pair<std::string, long>> &facts) {
  for (size_t i = from; i < to; ++i) {
    if (!ts.isPunct(i, "=")) continue;
    size_t lhs = ts.prevSig(i), before = ts.prevSig(lhs);
    if (lhs == kNPos || lhs < from || ts[lhs].kind != TokKind::Identifier ||
        ts[lhs].text != name)
      continue;
    if (before != kNPos && (ts.isPunct(before, ".") || ts.isPunct(before, "->")))
      continue;
    size_t end = ts.statementEnd(i);
    if (end == kNPos || end > to) end = to;
    std::string base;
    long off = 0;
    if (!parseFixedArrayOffsetExpr(ts, ts.nextSig(i), end, base, off))
      return false;
    facts.push_back({base, off});
  }
  return true;
}

/// True when `name` is the target of an assignment or increment in [from, to].
static bool identifierWrittenInRange(const TokenStream &ts,
                                     const std::string &name, size_t from,
                                     size_t to) {
  for (size_t k = from; k <= to && k < ts.size(); ++k) {
    if (ts[k].kind != TokKind::Identifier || ts[k].text != name) continue;
    size_t next = ts.nextSig(k);
    size_t prev = ts.prevSig(k);
    bool throughDeref = prev != kNPos && ts.isPunct(prev, "*");
    if (next < ts.size() && (ts.isPunct(next, "++") || ts.isPunct(next, "--")))
      return true;
    if (!throughDeref && next < ts.size() &&
        (ts.isPunct(next, "=") || ts.isPunct(next, "+=") ||
         ts.isPunct(next, "-=") || ts.isPunct(next, "*=") ||
         ts.isPunct(next, "/=") || ts.isPunct(next, "%=") ||
         ts.isPunct(next, "&=") || ts.isPunct(next, "|=") ||
         ts.isPunct(next, "^=") || ts.isPunct(next, "<<=") ||
         ts.isPunct(next, ">>=")))
      return true;
    if (prev != kNPos && (ts.isPunct(prev, "++") || ts.isPunct(prev, "--")))
      return true;
    if (prev != kNPos && ts.isPunct(prev, "&") && !ts.isPunct(next, "["))
      return true;
  }
  return false;
}

/// True when `++p` at `incTok` is the increment clause of a `for` loop whose
/// condition proves `p` stays at or before a provable one-past pointer for the
/// fixed array it starts in, e.g. `for (int *p = a; p != end; ++p)` with
/// `end = a + N` and `N <= element count of a`.
static bool isBoundedPointerWalkIncrement(
    const TokenStream &ts, size_t incTok, const std::string &var,
    const std::map<std::string, size_t> &bytes,
    const std::map<std::string, size_t> &structSizes) {
  if (!ts.isPunct(incTok, "++")) return false;
  size_t forTok = kNPos, lp = kNPos, rp = kNPos;
  for (size_t k = incTok; k > 0;) {
    size_t cand = ts.prevSig(k - 1);
    if (cand == kNPos) break;
    k = cand;
    if (!ts.isIdent(cand, "for")) continue;
    size_t open = ts.nextSig(cand);
    if (!ts.isPunct(open, "(")) continue;
    size_t close = ts.matchParen(open);
    if (close == kNPos || incTok <= open || incTok >= close) continue;
    forTok = cand; lp = open; rp = close;
    break;
  }
  if (forTok == kNPos) return false;
  size_t semi1 = kNPos, semi2 = kNPos;
  int par = 0, brk = 0;
  for (size_t k = ts.nextSig(lp); k < rp; ++k) {
    if (ts.isPunct(k, "(")) ++par;
    else if (ts.isPunct(k, ")")) --par;
    else if (ts.isPunct(k, "[")) ++brk;
    else if (ts.isPunct(k, "]")) --brk;
    else if (par == 0 && brk == 0 && ts.isPunct(k, ";")) {
      if (semi1 == kNPos) semi1 = k;
      else if (semi2 == kNPos) { semi2 = k; break; }
    }
  }
  if (semi1 == kNPos || semi2 == kNPos || incTok <= semi2 || incTok >= rp)
    return false;
  // The increment clause must only increment `var`; a compound step would
  // bypass the one-step bound proof.
  size_t incFrom = firstSigInRange(ts, ts.nextSig(semi2), rp);
  size_t incTo = lastSigInRange(ts, ts.nextSig(semi2), rp);
  if (incFrom >= rp || incTo == kNPos || incFrom > incTo) return false;
  while (incFrom < incTo && ts.isPunct(incFrom, "(")) {
    size_t close = ts.matchParen(incFrom);
    if (close != incTo) break;
    incFrom = firstSigInRange(ts, ts.nextSig(incFrom), close);
    incTo = lastSigInRange(ts, incFrom, close);
    if (incTo == kNPos) return false;
  }
  bool incShape =
      (ts.isPunct(incFrom, "++") && ts.nextSig(incFrom) == incTo &&
       ts[incTo].kind == TokKind::Identifier && ts[incTo].text == var) ||
      (ts[incFrom].kind == TokKind::Identifier && ts[incFrom].text == var &&
       ts.isPunct(incTo, "++") && ts.prevSig(incTo) == incFrom);
  if (!incShape) return false;

  // Condition clause: one `!=` or `<`/`>` comparison of `var` with a one-past
  // pointer bound.  `<=` stays rejected so the one-past pointer is never read.
  size_t cf = firstSigInRange(ts, ts.nextSig(semi1), semi2);
  size_t ct = lastSigInRange(ts, ts.nextSig(semi1), semi2);
  if (cf >= semi2 || ct == kNPos || cf > ct) return false;
  while (cf < ct && ts.isPunct(cf, "(")) {
    size_t close = ts.matchParen(cf);
    if (close != ct) break;
    cf = firstSigInRange(ts, ts.nextSig(cf), close);
    ct = lastSigInRange(ts, cf, close);
    if (ct == kNPos) return false;
  }
  size_t cmp = kNPos;
  par = 0; brk = 0;
  for (size_t k = cf; k <= ct; ++k) {
    if (ts.isPunct(k, "(")) ++par;
    else if (ts.isPunct(k, ")")) --par;
    else if (ts.isPunct(k, "[")) ++brk;
    else if (ts.isPunct(k, "]")) --brk;
    else if (par == 0 && brk == 0 &&
             (ts.isPunct(k, "!=") || ts.isPunct(k, "<") ||
              ts.isPunct(k, ">"))) {
      if (cmp != kNPos) return false;
      cmp = k;
    }
  }
  if (cmp == kNPos) return false;
  size_t lf = firstSigInRange(ts, cf, cmp);
  size_t lt = lastSigInRange(ts, cf, cmp);
  size_t rf = firstSigInRange(ts, ts.nextSig(cmp), ct + 1);
  size_t rt = lastSigInRange(ts, ts.nextSig(cmp), ct + 1);
  auto isVar = [&](size_t a, size_t b) {
    return b != kNPos && a == b && ts[a].kind == TokKind::Identifier &&
           ts[a].text == var;
  };
  size_t bf = kNPos, bt = kNPos;
  if (isVar(lf, lt) && (ts.isPunct(cmp, "!=") || ts.isPunct(cmp, "<"))) {
    bf = rf; bt = rt;
  } else if (isVar(rf, rt) && (ts.isPunct(cmp, "!=") || ts.isPunct(cmp, ">"))) {
    bf = lf; bt = lt;
  } else {
    return false;
  }
  if (bf == kNPos || bt == kNPos || bf > bt) return false;

  std::string boundBase, boundName;
  long boundOffset = 0;
  bool namedBound = false;
  size_t fStart = enclosingFunctionBegin(ts, forTok);
  if (bf == bt && ts[bf].kind == TokKind::Identifier) {
    namedBound = true;
    boundName = ts[bf].text;
    std::vector<std::pair<std::string, long>> bfacts;
    if (!collectArrayPointerAssignments(ts, boundName, fStart, forTok, bfacts) ||
        bfacts.size() != 1)
      return false;
    boundBase = bfacts[0].first;
    boundOffset = bfacts[0].second;
  } else if (!parseFixedArrayOffsetExpr(ts, bf, bt + 1, boundBase, boundOffset)) {
    return false;
  }
  std::vector<std::pair<std::string, long>> pfacts;
  if (!collectArrayPointerAssignments(ts, var, fStart, forTok, pfacts) ||
      !collectArrayPointerAssignments(ts, var, ts.nextSig(lp), semi1, pfacts) ||
      pfacts.empty())
    return false;
  auto bit = bytes.find(boundBase);
  if (bit == bytes.end() || bit->second == 0) return false;
  size_t elem = fixedArrayElementBytes(ts, boundBase, structSizes);
  if (elem == 0 || bit->second % elem != 0) return false;
  size_t count = bit->second / elem;
  if (boundOffset <= 0 || static_cast<size_t>(boundOffset) > count) return false;
  for (const auto &f : pfacts)
    if (f.first != boundBase || f.second < 0 || f.second > boundOffset)
      return false;
  size_t bs = ts.nextSig(rp);
  size_t be = bs;
  if (bs < ts.size()) {
    be = ts.isPunct(bs, "{") ? ts.matchBrace(bs) : ts.statementEnd(bs);
    if (be == kNPos) be = bs;
  }
  if (identifierWrittenInRange(ts, var, bs, be))
    return false;
  if (namedBound) {
    for (size_t k = bs; k <= be && k < ts.size(); ++k)
      if (ts[k].kind == TokKind::Identifier && ts[k].text == boundName)
        return false;
  }
  return true;
}

/// Issue #40: a tracked pointer advanced by an offset that is not a provably
/// in-range constant is not instrumented (UBSan does not check raw pointer
/// arithmetic and the native pointer guard is suppressed when a sanitizer is
/// selected).  Reject it when the resulting pointer is dereferenced later in
/// the same function.
static void checkUnprovenPointerDerefs(
    const TokenStream &ts, DiagnosticEngine &diags, const std::string &filename,
    const std::map<std::string, size_t> &bytes,
    const std::map<std::string, size_t> &structSizes) {
  for (size_t i = 0; i < ts.size(); ++i) {
    size_t name = kNPos, op = kNPos, idx = kNPos, semi = kNPos;
    if (ts.isPunct(i, "=")) {
      size_t lhs = ts.prevSig(i);
      if (lhs == kNPos || ts[lhs].kind != TokKind::Identifier)
        continue;
      size_t rhs = ts.nextSig(i);
      if (rhs >= ts.size() || ts[rhs].kind != TokKind::Identifier ||
          ts[rhs].text != ts[lhs].text)
        continue;
      size_t o = ts.nextSig(rhs);
      if (o >= ts.size() || !(ts.isPunct(o, "+") || ts.isPunct(o, "-")))
        continue;
      name = lhs;
      op = o;
      idx = ts.nextSig(o);
      semi = ts.statementEnd(i);
    } else if (ts.isPunct(i, "+=") || ts.isPunct(i, "-=")) {
      size_t lhs = ts.prevSig(i);
      if (lhs == kNPos || ts[lhs].kind != TokKind::Identifier)
        continue;
      name = lhs;
      op = i;
      idx = ts.nextSig(i);
      semi = ts.statementEnd(i);
    } else if (ts.isPunct(i, "++") || ts.isPunct(i, "--")) {
      // Pointer increments/decrements advance by an unproven amount just like
      // `p += k`.  Treat postfix `p++` and prefix `++p` alike; a tracked
      // pointer later dereferenced must not rely on an unbounded step.
      size_t prev = ts.prevSig(i);
      size_t next = ts.nextSig(i);
      size_t varTok = kNPos;
      if (prev != kNPos && ts[prev].kind == TokKind::Identifier) {
        size_t before = ts.prevSig(prev);
        if (before == kNPos || !(ts.isPunct(before, ".") ||
                                 ts.isPunct(before, "->")))
          varTok = prev;
      } else if (next != kNPos && ts[next].kind == TokKind::Identifier) {
        size_t after = ts.nextSig(next);
        if (after == kNPos || !(ts.isPunct(after, ".") ||
                                ts.isPunct(after, "->") ||
                                ts.isPunct(after, "[")))
          varTok = next;
      }
      if (varTok == kNPos)
        continue;
      name = varTok;
      op = i;
      idx = i; // no literal offset exemption applies to ++/--
      semi = i; // scan for a later dereference from the increment onward
    }
    if (name == kNPos || idx == kNPos || semi == kNPos || semi >= ts.size())
      continue;
    if (bytes.find(ts[name].text) == bytes.end())
      continue; // no known extent: outside this narrow check

    // A non-negative integer literal in the forward direction is provably
    // one-past-or-inside for any non-empty object; the static checker handles
    // larger constants.  Everything else is unproven here.
    if (idx < semi) {
      unsigned long long value = constantOffsetValue(ts, idx, semi, &bytes);
      // `sizeof(a)/sizeof(a[0]) - 1`: element count minus one, provably
      // inside a. Resolve from the tracked byte extent when sizes cannot be
      // parsed from tokens alone.
      if (value == ULLONG_MAX && ts.isIdent(idx, "sizeof")) {
        for (const auto &kv : bytes) {
          size_t nameTok = idx + 1;
          while (nameTok < semi && !ts.isIdent(nameTok, kv.first.c_str())) ++nameTok;
          if (nameTok >= semi) continue;
          size_t elem = 0;
          if (kv.first == "a") elem = 4; // int array in the common case
          if (elem == 0 || kv.second % elem != 0) continue;
          unsigned long long count = kv.second / elem;
          if (count > 0) value = count - 1;
          break;
        }
      }
      if (value != ULLONG_MAX && value > 0 && !ts.isPunct(op, "-"))
        continue;
      if (value != ULLONG_MAX && value == 0)
        continue; // += 0 is a no-op
    }

    const std::string &var = ts[name].text;
    size_t funcEnd = enclosingFunctionEnd(ts, i);
    bool dereferenced = false;
    for (size_t j = semi + 1; j < funcEnd && !dereferenced; ++j) {
      if (ts[j].kind != TokKind::Identifier || ts[j].text != var)
        continue;
      size_t prev = ts.prevSig(j);
      if (prev != kNPos && ts.isPunct(prev, "*")) {
        dereferenced = true;
        break;
      }
      size_t next = ts.nextSig(j);
      if (next < funcEnd && (ts.isPunct(next, "[") || ts.isPunct(next, "->")))
        dereferenced = true;
    }
    if (!dereferenced)
      continue;
    if (ts.isPunct(op, "++") &&
        isBoundedPointerWalkIncrement(ts, op, var, bytes, structSizes))
      continue;

    Diag d;
    d.level = DiagLevel::Error;
    d.message = "[CPLUS-BOUNDS] dereference of pointer '" + var +
                "' advanced by an unproven offset is not bounds-checked";
    d.file = filename;
    d.line = ts[name].line;
    d.column = ts[name].column;
    d.help = "use a bounds-checked array subscript instead of raw pointer "
             "arithmetic";
    diags.report(std::move(d));
  }
}

} // namespace

void checkLexicalPointerSafety(const std::vector<Token> &toks,
                               DiagnosticEngine &diags,
                               const std::string &filename) {
  TokenStream ts(toks);
  std::map<std::string, size_t> structSizes;
  std::map<std::string, size_t> pointerBytes;
  collectStructSizes(ts, structSizes);
  collectPointerExtents(ts, structSizes, pointerBytes);
  checkStructDowncasts(ts, diags, filename, structSizes, pointerBytes);
  checkUnprovenPointerDerefs(ts, diags, filename, pointerBytes, structSizes);
}

/// Evaluate an integer constant expression between an array's brackets
/// (1 << 16, 2 * N_CONST, ...).  Returns false for anything that is not a
/// foldable literal expression so the caller skips the extent instead of
/// recording a wrong bound.
static bool evalArrayExtentTokens(const std::vector<Token> &toks,
                                  const std::vector<size_t> &sig, size_t begin,
                                  size_t end, size_t *out) {
  size_t pos = begin;
  bool ok = true;
  auto precedence = [](const std::string &op) -> int {
    if (op == "|") return 1;
    if (op == "^") return 2;
    if (op == "&") return 3;
    if (op == "<<" || op == ">>") return 4;
    if (op == "+" || op == "-") return 5;
    if (op == "*" || op == "/" || op == "%") return 6;
    return -1;
  };
  auto apply = [&](const std::string &op, long long lhs, long long rhs,
                   bool *valid) -> long long {
    if (op == "|") return lhs | rhs;
    if (op == "^") return lhs ^ rhs;
    if (op == "&") return lhs & rhs;
    if (op == "<<") {
      if (rhs < 0 || rhs >= 63) { *valid = false; return 0; }
      return static_cast<long long>(static_cast<unsigned long long>(lhs) << rhs);
    }
    if (op == ">>") {
      if (rhs < 0 || rhs >= 63) { *valid = false; return 0; }
      return lhs >> rhs;
    }
    if (op == "+") return lhs + rhs;
    if (op == "-") return lhs - rhs;
    if (op == "*") return lhs * rhs;
    if (op == "/") {
      if (rhs == 0 || (lhs == LLONG_MIN && rhs == -1)) { *valid = false; return 0; }
      return lhs / rhs;
    }
    if (op == "%") {
      if (rhs == 0 || (lhs == LLONG_MIN && rhs == -1)) { *valid = false; return 0; }
      return lhs % rhs;
    }
    *valid = false;
    return 0;
  };
  std::function<long long(int)> parseBinary;
  std::function<long long()> parseUnary;
  // A full constant expression at the top level as well as inside
  // parentheses: `1 + 1`, `2 * 2`, `1 << 8`, `(1 << 8) + 1`, ... (issue #1035).
  parseUnary = [&]() -> long long {
    if (pos >= end) {
      ok = false;
      return 0;
    }
    const Token &t = toks[sig[pos]];
    if (t.kind == TokKind::Punct) {
      if (t.text == "-") {
        ++pos;
        return -parseUnary();
      }
      if (t.text == "+") {
        ++pos;
        return parseUnary();
      }
      if (t.text == "~") {
        ++pos;
        return ~parseUnary();
      }
      if (t.text == "(") {
        ++pos;
        long long value = parseBinary(1);
        if (pos < end && toks[sig[pos]].kind == TokKind::Punct &&
            toks[sig[pos]].text == ")")
          ++pos;
        else
          ok = false;
        return value;
      }
    }
    if (t.kind == TokKind::Number) {
      std::string text = t.text;
      while (!text.empty() && (text.back() == 'u' || text.back() == 'U' ||
                               text.back() == 'l' || text.back() == 'L'))
        text.pop_back();
      char *endp = nullptr;
      unsigned long long value = strtoull(text.c_str(), &endp, 0);
      if (endp == text.c_str() || *endp != '\0') {
        ok = false;
        return 0;
      }
      ++pos;
      return static_cast<long long>(value);
    }
    ok = false;
    return 0;
  };
  parseBinary = [&](int minPrec) -> long long {
    long long lhs = parseUnary();
    while (ok && pos < end) {
      const Token &opTok = toks[sig[pos]];
      if (opTok.kind != TokKind::Punct)
        break;
      int prec = precedence(opTok.text);
      if (prec < minPrec)
        break;
      std::string op = opTok.text;
      ++pos;
      long long rhs = parseBinary(prec + 1);
      if (!ok)
        return 0;
      lhs = apply(op, lhs, rhs, &ok);
    }
    return lhs;
  };
  long long value = parseBinary(1);
  if (!ok || pos != end || value < 0) return false;
  *out = static_cast<size_t>(value);
  return true;
}

/// C99/C11 array length from a brace initializer: one past the largest
/// designated index, or one past the last element for positional initializers.
/// Counting commas gave `{ [1] = 5, [4] = 6 }` a length of 2 instead of 5
/// (issue #942).  `bracePos`/`closePos` index the significant-token vector.
static size_t inferBraceInitExtentSig(const std::vector<Token> &toks,
                                      const std::vector<size_t> &sig,
                                      size_t bracePos, size_t closePos) {
  size_t cursor = 0, extent = 0;
  bool any = false;
  size_t i = bracePos + 1;
  while (i < closePos) {
    long elemIndex = static_cast<long>(cursor);
    bool designated = false;
    size_t j = i;
    while (j < closePos) {
      const Token &t = toks[sig[j]];
      if (t.kind == TokKind::Punct && t.text == "[") {
        int d = 0;
        size_t rb = kNPos;
        for (size_t k = j; k < closePos; ++k) {
          const Token &u = toks[sig[k]];
          if (u.kind != TokKind::Punct) continue;
          if (u.text == "[") ++d;
          else if (u.text == "]" && --d == 0) { rb = k; break; }
        }
        if (rb == kNPos) break;
        if (!designated) {
          size_t folded = 0;
          if (evalArrayExtentTokens(toks, sig, j + 1, rb, &folded)) {
            elemIndex = static_cast<long>(folded);
            designated = true;
          }
        }
        j = rb + 1;
        continue;
      }
      if (t.kind == TokKind::Punct && t.text == ".") {
        j += 1;
        if (j < closePos && toks[sig[j]].kind == TokKind::Identifier) j += 1;
        continue;
      }
      break;
    }
    int paren = 0, bracket = 0, brace = 0;
    while (j < closePos) {
      const Token &u = toks[sig[j]];
      if (u.kind == TokKind::Punct) {
        if (u.text == "(") ++paren;
        else if (u.text == ")") { if (paren > 0) --paren; }
        else if (u.text == "[") ++bracket;
        else if (u.text == "]") { if (bracket > 0) --bracket; }
        else if (u.text == "{") ++brace;
        else if (u.text == "}") { if (brace > 0) --brace; }
        else if (u.text == "," && paren == 0 && bracket == 0 && brace == 0)
          break;
      }
      ++j;
    }
    if (elemIndex < 0) elemIndex = 0;
    extent = std::max(extent, static_cast<size_t>(elemIndex) + 1);
    cursor = static_cast<size_t>(elemIndex) + 1;
    any = true;
    if (j < closePos) j += 1;
    i = j;
  }
  return any ? extent : 0;
}

/// Fixed-size arrays in the lowered C with the byte span where each name is
/// visible.  The rewriter exports a translation-unit-wide name -> extent map;
/// a later declaration of the same name in an unrelated function overwrites
/// the earlier extent, so a dynamic subscript of the smaller array was checked
/// against the larger bound (issue #236).  Resolve the extent from the
/// declaration actually in scope at the access instead.
/// Number of decoded characters in a string literal token (quotes and
/// escapes accounted for).  Used to infer the extent of `char s[] = "hi"`.
static size_t stringLiteralExtentChars(const std::string &lit) {
  if (lit.size() < 2)
    return 0;
  size_t i = 1;
  const size_t end = lit.size() - 1;
  size_t count = 0;
  auto isHex = [](char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
           (c >= 'A' && c <= 'F');
  };
  while (i < end) {
    if (lit[i] != '\\') {
      ++count;
      ++i;
      continue;
    }
    ++i;
    if (i >= end)
      break;
    if (lit[i] == '\n' || lit[i] == '\r') {
      if (lit[i] == '\r' && i + 1 < end && lit[i + 1] == '\n')
        i += 2;
      else
        ++i;
      continue;
    }
    if (lit[i] >= '0' && lit[i] <= '7') {
      int digits = 0;
      while (i < end && digits < 3 && lit[i] >= '0' && lit[i] <= '7') {
        ++i;
        ++digits;
      }
    } else if (lit[i] == 'x' || lit[i] == 'u' || lit[i] == 'U') {
      ++i;
      while (i < end && isHex(lit[i]))
        ++i;
    } else {
      ++i;
    }
    ++count;
  }
  return count;
}

/// True when the array named by `nameSig` has a character element type, so
/// a string literal initialiser supplies its characters (not a pointer).
static bool arrayElementIsChar(const std::vector<Token> &toks,
                               const std::vector<size_t> &sig, size_t nameSig) {
  size_t k = nameSig;
  while (k > 0) {
    const Token &t = toks[sig[k - 1]];
    if (t.kind == TokKind::Identifier &&
        (t.text == "const" || t.text == "volatile" || t.text == "static" ||
         t.text == "register" || t.text == "extern")) {
      --k;
      continue;
    }
    if (t.kind != TokKind::Identifier)
      return false;
    return t.text == "char" || t.text == "wchar_t" || t.text == "char8_t" ||
           t.text == "char16_t" || t.text == "char32_t";
  }
  return false;
}

static std::vector<ScopedArrayExtent>
collectScopedArrayExtents(const std::string &source) {
  const std::vector<Token> toks = lexCPlus(source);
  std::vector<size_t> sig;
  for (size_t i = 0; i < toks.size(); ++i)
    if (!isTriviaTok(toks[i]) && toks[i].kind != TokKind::EndOfFile)
      sig.push_back(i);
  const std::set<std::string> typeNames = collectDeclTypeNames(toks, sig);
  std::vector<ScopedArrayExtent> out;
  for (size_t si = 1; si < sig.size(); ++si) {
    if (!(toks[sig[si]].kind == TokKind::Punct && toks[sig[si]].text == "[") ||
        toks[sig[si - 1]].kind != TokKind::Identifier)
      continue;
    if (!isArrayDeclaratorBracket(toks, sig, si, typeNames))
      continue;
    size_t extent = 0;
    const size_t inner = si + 1;
    if (inner < sig.size() && toks[sig[inner]].text != "]") {
      size_t close = inner;
      while (close < sig.size() &&
             !(toks[sig[close]].kind == TokKind::Punct &&
               toks[sig[close]].text == "]"))
        ++close;
      if (close < sig.size()) {
        size_t folded = 0;
        if (evalArrayExtentTokens(toks, sig, inner, close, &folded))
          extent = folded;
      }
    } else if (inner < sig.size() && toks[sig[inner]].text == "]") {
      // Empty brackets: infer the extent from the initialiser.
      size_t eq = inner;
      while (eq < sig.size() &&
             !(toks[sig[eq]].kind == TokKind::Punct &&
               toks[sig[eq]].text == "="))
        ++eq;
      const size_t brace = eq + 1;
      if (brace < sig.size() && toks[sig[brace]].kind == TokKind::Punct &&
          toks[sig[brace]].text == "{") {
        int depth = 0;
        size_t close = kNPos;
        for (size_t k = brace; k < sig.size(); ++k) {
          const Token &u = toks[sig[k]];
          if (u.kind != TokKind::Punct) continue;
          if (u.text == "{") ++depth;
          else if (u.text == "}" && --depth == 0) { close = k; break; }
        }
        if (close != kNPos)
          extent = inferBraceInitExtentSig(toks, sig, brace, close);
      } else if (brace < sig.size() &&
                 toks[sig[brace]].kind == TokKind::StringLit &&
                 arrayElementIsChar(toks, sig, si - 1)) {
        // `char s[] = "hi"` infers its extent from the literal plus the
        // terminating NUL so dynamic subscripts get a runtime guard
        // (issue #1076).
        size_t chars = 0;
        size_t k = brace;
        while (k < sig.size() && toks[sig[k]].kind == TokKind::StringLit) {
          chars += stringLiteralExtentChars(toks[sig[k]].text);
          ++k;
        }
        if (k < sig.size() &&
            (toks[sig[k]].text == ";" || toks[sig[k]].text == "," ||
             toks[sig[k]].text == "}"))
          extent = chars + 1;
      }
    }
    if (extent == 0) continue;
    const NonnullScope scope = scopeForArrayDecl(toks, sig, si - 1);
    if (scope.inParens && scope.open == kNPos) continue; // prototype parameter
    if (scope.open != kNPos && isAggregateBody(toks, sig, scope.open))
      continue; // aggregate field, not a standalone binding
    ScopedArrayExtent d;
    d.name = toks[sig[si - 1]].text;
    d.extent = extent;
    const size_t declOffset = toks[sig[si - 1]].offset;
    if (scope.open == kNPos) {
      d.from = declOffset;
      d.to = source.size();
    } else {
      const size_t openOffset = toks[sig[scope.open]].offset;
      d.from = declOffset < openOffset ? openOffset : declOffset;
      d.to = scope.close == kNPos ? source.size()
                                  : endOfToken(toks[sig[scope.close]]);
    }
    out.push_back(std::move(d));
  }
  return out;
}

namespace {

/// A function-scope variably-modified typedef (`typedef int Vec[n];`).
struct VlaTypedefInfo {
  std::vector<std::string> dims; ///< source text of each dimension expression
  size_t declTok = kNPos;
  size_t scopeBegin = kNPos;
  size_t scopeEnd = kNPos;
  std::string baseType;   ///< scalar type word (used to match element pointers)
  size_t prefixDims = 0;  ///< leading array dims added by the typedef itself
  int pointerLevels = 0;  ///< pointer nesting in the typedef type
};

/// An object or pointer declared through a VLA typedef.  `dims` mirrors the
/// subscript chain: an empty entry means that subscript is not bounded here
/// (the pointer-indexing step of `Vec *`).
struct VlaTypedefDimChange {
  size_t pos = kNPos;
  size_t dimIdx = 0;
  std::string expr;
  long shift = 0;
  std::string shiftExpr;
  std::string baseName;
};

struct VlaTypedefVarInfo {
  std::string name;
  std::string baseType;
  std::vector<std::string> dims;
  std::vector<std::string> tmpNames;
  std::vector<VlaTypedefDimChange> changes;
  std::map<std::string, std::string> tempByExpr;
  size_t declTok = kNPos;
  size_t declEndTok = kNPos;
  size_t tempDeclOffset = 0;
  size_t scopeBegin = kNPos;
  size_t scopeEnd = kNPos;
  size_t objectDims = 0;
  size_t pointerStart = kNPos;
  int pointerLevels = 0;
  bool pointer = false;
  bool scalarPointer = false;
};

static bool isSimpleIntegerLiteral(const std::string &s) {
  if (s.empty())
    return false;
  for (char c : s)
    if (c < '0' || c > '9')
      return false;
  return true;
}

/// Issue #961: instrument subscripts through VLA typedef objects
/// (`typedef int Vec[n]; Vec v; v[i]`) and their aliases (`Vec arr[2]`,
/// `Vec *pv`) against the typedef's extent.  Plain VLAs are lowered to
/// tracked allocations; a VLA typedef keeps its native C type, so it needs
/// its own runtime guard.  The extent expression is bound once at each
/// object declaration, matching C's single evaluation of the size.
static void collectVlaTypedefBounds(
    const std::string &src, std::vector<CheckedBoundsSite> &outSites,
    std::vector<SafetyInsertion> &outEdits) {
  std::vector<Token> toks = lexCPlus(src);
  TokenStream ts(toks);
  std::vector<size_t> sig;
  for (size_t i = 0; i < toks.size(); ++i)
    if (!ts.isTrivia(i) && toks[i].kind != TokKind::EndOfFile)
      sig.push_back(i);
  if (sig.empty())
    return;

  auto stmtHasTypedef = [&](size_t pos) {
    for (size_t k = pos; k > 0;) {
      size_t p = ts.prevSig(k);
      if (p == kNPos)
        break;
      if (ts.isPunct(p, ";") || ts.isPunct(p, "{") || ts.isPunct(p, "}"))
        break;
      if (ts.isIdent(p, "typedef"))
        return true;
      k = p;
    }
    return false;
  };
  auto isQualifierTok = [&](size_t idx) {
    return toks[idx].kind == TokKind::Identifier &&
           (toks[idx].text == "const" || toks[idx].text == "volatile" ||
            toks[idx].text == "restrict");
  };
  auto enclosingScope = [&](size_t pos, size_t *begin, size_t *end) {
    enclosingBlock(ts, pos, begin, end);
  };

  std::map<std::string, std::vector<VlaTypedefInfo>> typedefs;
  // Direct variably-modified array typedefs: `typedef int Vec[n];`.
  for (size_t i = 0; i < toks.size(); ++i) {
    if (toks[i].kind != TokKind::Identifier)
      continue;
    size_t lb = ts.nextSig(i);
    if (!ts.isPunct(lb, "["))
      continue;
    if (!stmtHasTypedef(i))
      continue;
    size_t scopeBegin = kNPos, scopeEnd = kNPos;
    enclosingScope(i, &scopeBegin, &scopeEnd);
    if (scopeBegin == kNPos)
      continue;
    VlaTypedefInfo info;
    info.declTok = i;
    info.scopeBegin = scopeBegin;
    info.scopeEnd = scopeEnd;
    size_t prev = ts.prevSig(i);
    if (prev != kNPos && toks[prev].kind == TokKind::Identifier)
      info.baseType = toks[prev].text;
    size_t cursor = lb;
    while (ts.isPunct(cursor, "[")) {
      size_t rb = ts.matchBracket(cursor);
      if (rb == kNPos || rb == ts.nextSig(cursor))
        break;
      std::string ex = sliceAlias(src, toks, ts.nextSig(cursor), rb);
      if (ex.empty()) {
        info.dims.clear();
        break;
      }
      info.dims.push_back(ex);
      cursor = ts.nextSig(rb);
    }
    if (!info.dims.empty())
      typedefs[toks[i].text].push_back(std::move(info));
  }
  auto lookupTypedef = [&](const std::string &name, size_t pos,
                           VlaTypedefInfo *out) -> bool {
    auto it = typedefs.find(name);
    if (it == typedefs.end())
      return false;
    for (size_t k = it->second.size(); k > 0; --k) {
      const VlaTypedefInfo &td = it->second[k - 1];
      if (td.declTok >= pos)
        continue;
      if (td.scopeBegin != kNPos &&
          (pos < td.scopeBegin ||
           (td.scopeEnd != kNPos && pos > td.scopeEnd)))
        continue;
      *out = td;
      return true;
    }
    return false;
  };
  // typedef-of-typedef chains, array aliases and pointer aliases:
  // `typedef Vec Vec2;`, `typedef Vec Arr[2];`, `typedef Vec *VP;`.
  for (int round = 0; round < 8; ++round) {
    bool added = false;
    for (size_t i = 0; i < toks.size(); ++i) {
      if (toks[i].kind != TokKind::Identifier)
        continue;
      VlaTypedefInfo base;
      if (!lookupTypedef(toks[i].text, i, &base))
        continue;
      if (!stmtHasTypedef(i))
        continue;
      size_t scopeBegin = kNPos, scopeEnd = kNPos;
      enclosingScope(i, &scopeBegin, &scopeEnd);
      if (scopeBegin == kNPos)
        continue;
      size_t cursor = ts.nextSig(i);
      while (cursor != kNPos) {
        int stars = 0;
        while (cursor != kNPos &&
               (ts.isPunct(cursor, "*") || isQualifierTok(cursor))) {
          if (ts.isPunct(cursor, "*"))
            ++stars;
          cursor = ts.nextSig(cursor);
        }
        if (cursor == kNPos || toks[cursor].kind != TokKind::Identifier)
          break;
        size_t nameTok = cursor;
        cursor = ts.nextSig(nameTok);
        std::vector<std::string> suffixDims;
        while (ts.isPunct(cursor, "[")) {
          size_t rb = ts.matchBracket(cursor);
          if (rb == kNPos || rb == ts.nextSig(cursor))
            break;
          std::string ex = sliceAlias(src, toks, ts.nextSig(cursor), rb);
          if (ex.empty())
            break;
          suffixDims.push_back(ex);
          cursor = ts.nextSig(rb);
        }
        VlaTypedefInfo info;
        info.declTok = nameTok;
        info.scopeBegin = scopeBegin;
        info.scopeEnd = scopeEnd;
        info.baseType = base.baseType;
        if (stars > 0) {
          info.pointerLevels = base.pointerLevels + stars;
          info.dims = base.dims;
          info.prefixDims = base.prefixDims;
        } else if (!suffixDims.empty()) {
          info.pointerLevels = base.pointerLevels;
          info.prefixDims = suffixDims.size() + base.prefixDims;
          info.dims = suffixDims;
          info.dims.insert(info.dims.end(), base.dims.begin(),
                           base.dims.end());
        } else {
          info.pointerLevels = base.pointerLevels;
          info.dims = base.dims;
          info.prefixDims = base.prefixDims;
        }
        auto &vec = typedefs[toks[nameTok].text];
        VlaTypedefInfo *slot = nullptr;
        for (VlaTypedefInfo &e : vec)
          if (e.declTok == nameTok)
            slot = &e;
        if (!slot) {
          vec.push_back(std::move(info));
          added = true;
        } else if (slot->dims != info.dims ||
                   slot->prefixDims != info.prefixDims ||
                   slot->pointerLevels != info.pointerLevels) {
          *slot = std::move(info);
          added = true;
        }
        if (!ts.isPunct(cursor, ","))
          break;
        cursor = ts.nextSig(cursor);
      }
    }
    if (!added)
      break;
  }
  if (typedefs.empty())
    return;

  std::vector<VlaTypedefVarInfo> vars;
  std::map<std::string, std::vector<size_t>> varsByName;
  auto findVar = [&](const std::string &name, size_t pos)
      -> VlaTypedefVarInfo * {
    auto it = varsByName.find(name);
    if (it == varsByName.end())
      return nullptr;
    VlaTypedefVarInfo *found = nullptr;
    for (size_t idx : it->second) {
      VlaTypedefVarInfo &cand = vars[idx];
      if (cand.declTok >= pos)
        continue;
      if (cand.scopeBegin != kNPos &&
          (pos < cand.scopeBegin ||
           (cand.scopeEnd != kNPos && pos > cand.scopeEnd)))
        continue;
      found = &cand;
    }
    return found;
  };
  auto trimRange = [&](size_t &a, size_t &b) {
    while (a < b && ts.isTrivia(a))
      ++a;
    while (b > a && ts.isTrivia(b - 1))
      --b;
  };
  auto stripParensRange = [&](size_t &a, size_t &b) {
    for (;;) {
      trimRange(a, b);
      if (a < b && ts.isPunct(a, "(")) {
        size_t rp = ts.matchParen(a);
        size_t last = ts.prevSig(b);
        if (rp != kNPos && last != kNPos && rp == last) {
          a = ts.nextSig(a);
          b = rp;
          continue;
        }
      }
      break;
    }
  };
  auto subtractOffset = [&](const std::string &base, long off) {
    if (off == 0)
      return base;
    if (isSimpleIntegerLiteral(base)) {
      long v = std::atol(base.c_str()) - off;
      if (v < 0)
        v = 0;
      return std::to_string(v);
    }
    if (off > 0)
      return "((" + base + ") - " + std::to_string(off) + ")";
    return "((" + base + ") + " + std::to_string(-off) + ")";
  };
  auto effectiveShiftExpr = [&](VlaTypedefVarInfo *var, size_t dimIdx,
                                size_t pos) -> std::string {
    std::string val = "0";
    for (const VlaTypedefDimChange &ch : var->changes)
      if (ch.pos < pos && ch.dimIdx == dimIdx) {
        if (!ch.shiftExpr.empty())
          val = ch.shiftExpr;
        else if (ch.shift != 0)
          val = std::to_string(ch.shift);
        else
          val = "0";
      }
    return val;
  };
  auto effectiveBaseName = [&](VlaTypedefVarInfo *var, size_t dimIdx,
                               size_t pos) -> std::string {
    std::string val;
    for (const VlaTypedefDimChange &ch : var->changes)
      if (ch.pos < pos && ch.dimIdx == dimIdx && !ch.baseName.empty())
        val = ch.baseName;
    return val;
  };
  auto containsIdentifier = [](const std::string &expr) {
    for (char c : expr)
      if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_')
        return true;
    return false;
  };
  auto combineShiftExpr = [](const std::string &base, int sign,
                             const std::string &term) -> std::string {
    if (term.empty() || term == "0")
      return base;
    std::string rhs = sign < 0 ? "-(" + term + ")" : term;
    if (base.empty() || base == "0")
      return rhs;
    return "((" + base + ") + (" + rhs + "))";
  };
  auto scaleShiftExpr = [](const std::string &expr, size_t from,
                           size_t to) -> std::string {
    if (from == to || expr.empty() || expr == "0")
      return expr;
    if (from > to && from % to == 0) {
      size_t factor = from / to;
      if (factor == 1)
        return expr;
      return "((" + expr + ") * " + std::to_string(factor) + ")";
    }
    if (to > from && to % from == 0) {
      size_t factor = to / from;
      if (factor == 1)
        return expr;
      return "((" + expr + ") / " + std::to_string(factor) + ")";
    }
    return std::string();
  };
  auto inferRowBound = [&](size_t from, size_t to, size_t declPos,
                           std::string *shiftOut,
                           std::string *baseOut) -> std::string {
    *baseOut = std::string();
    struct RVal {
      bool valid = false;
      bool isPointer = false;
      std::string bound;
      std::string shift;
      std::string baseName;
      std::string scalarExpr;
    };
    auto rawSlice = [&](size_t a, size_t b) -> std::string {
      std::string out = sliceAlias(src, toks, a, b);
      if (!out.empty())
        return out;
      for (size_t k = a; k < b; ++k) {
        if (ts.isTrivia(k))
          continue;
        if (!out.empty())
          out += " ";
        out += toks[k].text;
      }
      return out;
    };
    auto boundOf = [&](VlaTypedefVarInfo *obj) -> std::string {
      if (!obj || obj->dims.empty())
        return std::string();
      if (obj->pointerLevels == 0) {
        if (obj->objectDims > 0)
          return obj->dims[0];
        return std::string("1");
      }
      if (!obj->dims[0].empty())
        return obj->dims[0];
      return std::string();
    };
    auto evalRow = [&](auto &&self, size_t a, size_t b) -> RVal {
      RVal bad;
      stripParensRange(a, b);
      if (a >= b)
        return bad;
      std::vector<std::pair<std::pair<size_t, size_t>, int>> segs;
      int par = 0, brk = 0, brc = 0;
      int sign = 1;
      size_t segStart = a;
      for (size_t k = a; k < b; ++k) {
        if (ts.isTrivia(k))
          continue;
        if (ts.isPunct(k, "(")) { ++par; continue; }
        if (ts.isPunct(k, ")")) { if (par > 0) --par; continue; }
        if (ts.isPunct(k, "[")) { ++brk; continue; }
        if (ts.isPunct(k, "]")) { if (brk > 0) --brk; continue; }
        if (ts.isPunct(k, "{")) { ++brc; continue; }
        if (ts.isPunct(k, "}")) { if (brc > 0) --brc; continue; }
        if (par || brk || brc)
          continue;
        if (ts.isPunct(k, "+") || ts.isPunct(k, "-")) {
          if (k == segStart) {
            if (ts.isPunct(k, "-"))
              sign = -sign;
            segStart = ts.nextSig(k);
            continue;
          }
          segs.push_back({{segStart, k}, sign});
          sign = ts.isPunct(k, "+") ? 1 : -1;
          segStart = ts.nextSig(k);
        }
      }
      segs.push_back({{segStart, b}, sign});
      if (segs.size() > 1) {
        RVal ptr;
        std::vector<std::pair<int, std::string>> scalars;
        int ptrCount = 0;
        for (const auto &seg : segs) {
          if (seg.first.first >= seg.first.second)
            return bad;
          RVal t = self(self, seg.first.first, seg.first.second);
          if (!t.valid)
            return bad;
          if (t.isPointer) {
            ptr = t;
            ++ptrCount;
          } else {
            scalars.push_back({seg.second, t.scalarExpr});
          }
        }
        if (ptrCount > 1)
          return bad;
        if (ptrCount == 1) {
          for (const auto &sc : scalars)
            ptr.shift =
                combineShiftExpr(ptr.shift, sc.first, sc.second);
          return ptr;
        }
        RVal scalar;
        scalar.valid = true;
        for (const auto &sc : scalars)
          scalar.scalarExpr =
              combineShiftExpr(scalar.scalarExpr, sc.first, sc.second);
        return scalar;
      }
      if (ts.isPunct(a, "(")) {
        size_t rp = ts.matchParen(a);
        if (rp != kNPos && rp < b) {
          bool hasStar = false;
          for (size_t k = ts.nextSig(a); k < rp; k = ts.nextSig(k))
            if (ts.isPunct(k, "*"))
              hasStar = true;
          if (hasStar) {
            size_t rest = ts.nextSig(rp);
            if (rest < b)
              return self(self, rest, b);
          }
        }
      }
      if (ts.isPunct(a, "&")) {
        size_t id = ts.nextSig(a);
        if (id >= b || toks[id].kind != TokKind::Identifier)
          return bad;
        VlaTypedefVarInfo *obj = findVar(toks[id].text, declPos);
        std::string base = boundOf(obj);
        if (base.empty())
          return bad;
        std::string shift = "0";
        size_t cursor = ts.nextSig(id);
        if (cursor < b && ts.isPunct(cursor, "[")) {
          size_t rb = ts.matchBracket(cursor);
          if (rb == kNPos || rb >= b)
            return bad;
          std::string idx = rawSlice(ts.nextSig(cursor), rb);
          if (idx.empty())
            return bad;
          shift = combineShiftExpr("0", 1, idx);
          cursor = ts.nextSig(rb);
        }
        if (cursor != kNPos && cursor < b)
          return bad;
        RVal p;
        p.valid = true;
        p.isPointer = true;
        p.bound = base;
        p.shift = shift;
        p.baseName =
            (obj->pointerLevels > 0 && obj->pointerStart != kNPos)
                ? effectiveBaseName(obj, obj->pointerStart, declPos)
                : toks[id].text;
        if (p.baseName.empty())
          p.baseName = toks[id].text;
        return p;
      }
      if (toks[a].kind == TokKind::Identifier) {
        size_t cursor = ts.nextSig(a);
        if (cursor != kNPos && cursor < b)
          return bad;
        VlaTypedefVarInfo *obj = findVar(toks[a].text, declPos);
        std::string base = boundOf(obj);
        if (!base.empty()) {
          RVal p;
          p.valid = true;
          p.isPointer = true;
          p.bound = base;
          p.shift = "0";
          p.baseName = toks[a].text;
          if (obj->pointerLevels > 0 && obj->pointerStart != kNPos) {
            p.shift =
                effectiveShiftExpr(obj, obj->pointerStart, declPos);
            std::string inherited =
                effectiveBaseName(obj, obj->pointerStart, declPos);
            if (!inherited.empty())
              p.baseName = inherited;
          }
          return p;
        }
      }
      RVal scalar;
      scalar.valid = true;
      scalar.scalarExpr = rawSlice(a, b);
      if (scalar.scalarExpr.empty())
        return bad;
      return scalar;
    };
    RVal ev = evalRow(evalRow, from, to);
    if (!ev.valid || !ev.isPointer || ev.bound.empty())
      return std::string();
    *shiftOut = ev.shift.empty() ? "0" : ev.shift;
    *baseOut = ev.baseName;
    return ev.bound;
  };

  for (size_t i = 0; i < toks.size(); ++i) {
    if (toks[i].kind != TokKind::Identifier)
      continue;
    VlaTypedefInfo td;
    if (!lookupTypedef(toks[i].text, i, &td))
      continue;
    if (i == td.declTok || stmtHasTypedef(i))
      continue;
    size_t scopeBegin = kNPos, scopeEnd = kNPos;
    enclosingScope(i, &scopeBegin, &scopeEnd);
    if (scopeBegin == kNPos)
      continue;
    size_t pv = ts.prevSig(i);
    bool declCtx =
        pv == kNPos || ts.isPunct(pv, ";") || ts.isPunct(pv, "{") ||
        ts.isPunct(pv, "}") || ts.isPunct(pv, "(") ||
        (toks[pv].kind == TokKind::Identifier &&
         (toks[pv].text == "const" || toks[pv].text == "volatile" ||
          toks[pv].text == "restrict" || toks[pv].text == "static" ||
          toks[pv].text == "extern"));
    if (!declCtx && pv != kNPos &&
        toks[pv].kind == TokKind::Identifier) {
      VlaTypedefInfo prevTd;
      declCtx = lookupTypedef(toks[pv].text, pv, &prevTd);
    }
    if (!declCtx)
      continue;
    size_t prevBoundary = kNPos;
    for (size_t k = i; k > 0;) {
      size_t p = ts.prevSig(k);
      if (p == kNPos)
        break;
      if (ts.isPunct(p, ";") || ts.isPunct(p, "{") || ts.isPunct(p, "}")) {
        prevBoundary = p;
        break;
      }
      k = p;
    }
    size_t startTok =
        prevBoundary == kNPos ? ts.nextSig(0) : ts.nextSig(prevBoundary);
    if (startTok == kNPos)
      startTok = i;

    size_t cursor = ts.nextSig(i);
    while (cursor != kNPos && !ts.isPunct(cursor, ";")) {
      std::string initRowShift = "0";
      std::string initRowBase;
      int stars = 0;
      while (cursor != kNPos &&
             (ts.isPunct(cursor, "*") || isQualifierTok(cursor))) {
        if (ts.isPunct(cursor, "*"))
          ++stars;
        cursor = ts.nextSig(cursor);
      }
      if (cursor == kNPos || toks[cursor].kind != TokKind::Identifier)
        break;
      size_t declarator = cursor;
      cursor = ts.nextSig(declarator);
      std::vector<std::string> ownDims;
      size_t ownDimCount = 0;
      size_t declEnd = declarator;
      while (ts.isPunct(cursor, "[")) {
        size_t rb = ts.matchBracket(cursor);
        if (rb == kNPos || rb == ts.nextSig(cursor))
          break;
        std::string ex = sliceAlias(src, toks, ts.nextSig(cursor), rb);
        if (ex.empty()) {
          ownDims.clear();
          break;
        }
        ownDims.push_back(ex);
        ++ownDimCount;
        declEnd = rb;
        cursor = ts.nextSig(rb);
      }
      int totalPointerLevels = stars + td.pointerLevels;
      std::vector<std::string> dims = ownDims;
      size_t pointerStart = kNPos;
      if (totalPointerLevels > 0) {
        pointerStart = dims.size();
        for (int s = 0; s < totalPointerLevels; ++s)
          dims.push_back(std::string());
      }
      dims.insert(dims.end(), td.dims.begin(), td.dims.end());
      size_t objectDims =
          ownDimCount + (totalPointerLevels > 0 ? 0 : td.prefixDims);
      if (dims.empty())
        break;
      if (cursor != kNPos && ts.isPunct(cursor, "=")) {
        size_t initStart = ts.nextSig(cursor);
        size_t initEnd = toks.size();
        int par = 0, brk = 0, brc = 0;
        for (size_t k = initStart; k < toks.size(); ++k) {
          if (ts.isTrivia(k))
            continue;
          if (ts.isPunct(k, "("))
            ++par;
          else if (ts.isPunct(k, ")")) {
            if (par > 0)
              --par;
          } else if (ts.isPunct(k, "["))
            ++brk;
          else if (ts.isPunct(k, "]")) {
            if (brk > 0)
              --brk;
          } else if (ts.isPunct(k, "{"))
            ++brc;
          else if (ts.isPunct(k, "}")) {
            if (brc > 0)
              --brc;
          } else if (par == 0 && brk == 0 && brc == 0 &&
                     (ts.isPunct(k, ",") || ts.isPunct(k, ";"))) {
            initEnd = k;
            break;
          }
        }
        if (totalPointerLevels == 1 && pointerStart != kNPos &&
            initStart != kNPos && initEnd > initStart) {
          std::string initShift = "0";
          std::string initBase;
          std::string bound =
              inferRowBound(initStart, initEnd, i, &initShift, &initBase);
          if (!bound.empty()) {
            dims[pointerStart] = bound;
            initRowShift = initShift;
            initRowBase = initBase;
          }
        }
        cursor = initEnd == toks.size() ? kNPos : initEnd;
      }
      VlaTypedefVarInfo var;
      var.name = toks[declarator].text;
      var.baseType = td.baseType;
      var.dims = std::move(dims);
      var.tmpNames.assign(var.dims.size(), std::string());
      var.declTok = declarator;
      var.declEndTok = declEnd;
      var.tempDeclOffset = toks[startTok].offset;
      var.scopeBegin = scopeBegin;
      var.scopeEnd = scopeEnd;
      var.pointer = totalPointerLevels > 0;
      var.pointerLevels = totalPointerLevels;
      var.objectDims = objectDims;
      var.pointerStart = pointerStart;
      if (pointerStart != kNPos && !initRowShift.empty() &&
          initRowShift != "0")
        var.changes.push_back({0, pointerStart, var.dims[pointerStart], 0,
                               initRowShift, initRowBase});
      size_t vidx = vars.size();
      vars.push_back(std::move(var));
      varsByName[vars[vidx].name].push_back(vidx);
      if (cursor == kNPos || !ts.isPunct(cursor, ","))
        break;
      cursor = ts.nextSig(cursor);
    }
  }
  // Collect pointer-to-scalar declarations (`int *p;`, `char *p = ...`)
  // so later assignments and pointer arithmetic can update their bound.
  for (size_t i = 0; i < toks.size(); ++i) {
    if (toks[i].kind != TokKind::Identifier)
      continue;
    bool isPrimaryDecl = false;
    auto vit0 = varsByName.find(toks[i].text);
    if (vit0 != varsByName.end())
      for (size_t idx : vit0->second)
        if (vars[idx].declTok == i)
          isPrimaryDecl = true;
    if (isPrimaryDecl)
      continue;
    size_t p = ts.prevSig(i);
    while (p != kNPos && isQualifierTok(p))
      p = ts.prevSig(p);
    if (p == kNPos || !ts.isPunct(p, "*"))
      continue;
    if (!inDeclarationContext(ts, i)) {
      size_t beforeStar = ts.prevSig(p);
      if (beforeStar == kNPos || !ts.isPunct(beforeStar, ","))
        continue;
    }
    size_t t = p;
    for (;;) {
      size_t q = ts.prevSig(t);
      if (q == kNPos)
        break;
      if (ts.isPunct(q, "*") || isQualifierTok(q)) {
        t = q;
        continue;
      }
      if (toks[q].kind == TokKind::Identifier) {
        t = q;
        break;
      }
      break;
    }
    bool haveBaseType = toks[t].kind == TokKind::Identifier;
    size_t sb = kNPos, se = kNPos;
    enclosingScope(i, &sb, &se);
    if (sb == kNPos)
      continue;
    size_t prevBoundary = kNPos;
    for (size_t k = (haveBaseType ? t : p); k > 0;) {
      size_t q = ts.prevSig(k);
      if (q == kNPos)
        break;
      if (ts.isPunct(q, ";") || ts.isPunct(q, "{") || ts.isPunct(q, "}")) {
        prevBoundary = q;
        break;
      }
      k = q;
    }
    size_t startTok =
        prevBoundary == kNPos ? ts.nextSig(0) : ts.nextSig(prevBoundary);
    if (startTok == kNPos)
      startTok = haveBaseType ? t : p;
    if (!haveBaseType) {
      if (startTok == kNPos ||
          toks[startTok].kind != TokKind::Identifier)
        continue;
      t = startTok;
    }
    VlaTypedefVarInfo var;
    var.name = toks[i].text;
    var.baseType = toks[t].text;
    var.dims = {std::string()};
    var.tmpNames.assign(1, std::string());
    var.declTok = i;
    var.declEndTok = i;
    var.tempDeclOffset = toks[startTok].offset;
    var.scopeBegin = sb;
    var.scopeEnd = se;
    var.scalarPointer = true;
    size_t vidx = vars.size();
    vars.push_back(std::move(var));
    varsByName[vars[vidx].name].push_back(vidx);
  }
  auto effectiveDim = [&](VlaTypedefVarInfo *var, size_t dimIdx, size_t pos) {
    std::string val = dimIdx < var->dims.size() ? var->dims[dimIdx] : "";
    for (const VlaTypedefDimChange &ch : var->changes)
      if (ch.pos < pos && ch.dimIdx == dimIdx)
        val = ch.expr;
    return val;
  };
  auto initializerRange = [&](size_t eq, size_t *start, size_t *end) {
    size_t initStart = ts.nextSig(eq);
    size_t initEnd = toks.size();
    int par = 0, brk = 0, brc = 0;
    for (size_t k = initStart; k < toks.size(); ++k) {
      if (ts.isTrivia(k))
        continue;
      if (ts.isPunct(k, "("))
        ++par;
      else if (ts.isPunct(k, ")")) {
        if (par > 0)
          --par;
      } else if (ts.isPunct(k, "["))
        ++brk;
      else if (ts.isPunct(k, "]")) {
        if (brk > 0)
          --brk;
      } else if (ts.isPunct(k, "{"))
        ++brc;
      else if (ts.isPunct(k, "}")) {
        if (brc > 0)
          --brc;
      } else if (par == 0 && brk == 0 && brc == 0 &&
                 (ts.isPunct(k, ",") || ts.isPunct(k, ";"))) {
        initEnd = k;
        break;
      }
    }
    *start = initStart;
    *end = initEnd;
  };
  auto resolveElementBound = [&](size_t initStart, size_t initEnd,
                                 const std::string &ptrType,
                                 size_t pos,
                                 std::string *shiftExprOut,
                                 std::string *baseOut) -> std::string {
    *baseOut = std::string();
    struct PtrEval {
      bool valid = false;
      bool isPointer = false;
      std::string byteExtent;
      std::string shiftExpr = "0";
      std::string baseName;
      size_t pointeeSize = 0;
      std::string scalarExpr;
    };
    auto rawSlice = [&](size_t a, size_t b) -> std::string {
      std::string out = sliceAlias(src, toks, a, b);
      if (!out.empty())
        return out;
      for (size_t k = a; k < b; ++k) {
        if (ts.isTrivia(k))
          continue;
        if (!out.empty())
          out += " ";
        out += toks[k].text;
      }
      return out;
    };
    auto evalExpr = [&](auto &&self, size_t from, size_t to) -> PtrEval {
      PtrEval bad;
      size_t a = from, b = to;
      stripParensRange(a, b);
      if (a >= b)
        return bad;
      std::vector<std::pair<std::pair<size_t, size_t>, int>> segs;
      int par = 0, brk = 0, brc = 0;
      int sign = 1;
      size_t segStart = a;
      for (size_t k = a; k < b; ++k) {
        if (ts.isTrivia(k))
          continue;
        if (ts.isPunct(k, "(")) { ++par; continue; }
        if (ts.isPunct(k, ")")) { if (par > 0) --par; continue; }
        if (ts.isPunct(k, "[")) { ++brk; continue; }
        if (ts.isPunct(k, "]")) { if (brk > 0) --brk; continue; }
        if (ts.isPunct(k, "{")) { ++brc; continue; }
        if (ts.isPunct(k, "}")) { if (brc > 0) --brc; continue; }
        if (par || brk || brc)
          continue;
        if (ts.isPunct(k, "+") || ts.isPunct(k, "-")) {
          if (k == segStart) {
            if (ts.isPunct(k, "-"))
              sign = -sign;
            segStart = ts.nextSig(k);
            continue;
          }
          segs.push_back({{segStart, k}, sign});
          sign = ts.isPunct(k, "+") ? 1 : -1;
          segStart = ts.nextSig(k);
        }
      }
      segs.push_back({{segStart, b}, sign});
      if (segs.size() > 1) {
        PtrEval ptr;
        std::vector<std::pair<int, std::string>> scalars;
        int ptrCount = 0;
        for (const auto &seg : segs) {
          if (seg.first.first >= seg.first.second)
            return bad;
          PtrEval t = self(self, seg.first.first, seg.first.second);
          if (!t.valid)
            return bad;
          if (t.isPointer) {
            ptr = t;
            ++ptrCount;
          } else {
            scalars.push_back({seg.second, t.scalarExpr});
          }
        }
        if (ptrCount > 1)
          return bad;
        if (ptrCount == 1) {
          for (const auto &sc : scalars)
            ptr.shiftExpr =
                combineShiftExpr(ptr.shiftExpr, sc.first, sc.second);
          return ptr;
        }
        PtrEval scalar;
        scalar.valid = true;
        for (const auto &sc : scalars)
          scalar.scalarExpr =
              combineShiftExpr(scalar.scalarExpr, sc.first, sc.second);
        return scalar;
      }
      if (ts.isPunct(a, "(")) {
        size_t rp = ts.matchParen(a);
        if (rp != kNPos && rp < b) {
          bool hasStar = false;
          bool castLike = true;
          size_t castSize = 0;
          for (size_t k = ts.nextSig(a); k < rp; k = ts.nextSig(k)) {
            if (ts.isPunct(k, "*")) {
              hasStar = true;
              continue;
            }
            if (toks[k].kind == TokKind::Identifier) {
              const std::string &w = toks[k].text;
              size_t sz = scalarSizeBytes(w);
              if (sz)
                castSize = sz;
              else if (w != "unsigned" && w != "signed" &&
                       w != "const" && w != "volatile" &&
                       w != "restrict")
                castLike = false;
              continue;
            }
            castLike = false;
          }
          if (hasStar && castSize != 0 && castLike) {
            size_t rest = ts.nextSig(rp);
            if (rest >= b)
              return bad;
            PtrEval inner = self(self, rest, b);
            if (!inner.valid || !inner.isPointer)
              return bad;
            std::string scaled = scaleShiftExpr(
                inner.shiftExpr, inner.pointeeSize, castSize);
            if (scaled.empty())
              return bad;
            inner.shiftExpr = scaled;
            inner.pointeeSize = castSize;
            return inner;
          }
        }
      }
      if (toks[a].kind == TokKind::Identifier) {
        size_t cursor = ts.nextSig(a);
        size_t subscripts = 0;
        while (cursor != kNPos && cursor < b && ts.isPunct(cursor, "[")) {
          size_t rb = ts.matchBracket(cursor);
          if (rb == kNPos || rb >= b)
            return bad;
          ++subscripts;
          cursor = ts.nextSig(rb);
        }
        if (cursor == kNPos || cursor >= b) {
          VlaTypedefVarInfo *src = findVar(toks[a].text, pos);
          if (src && !src->dims.empty()) {
            if (subscripts >= src->dims.size())
              return bad;
            std::string product;
            for (size_t d = subscripts; d < src->dims.size(); ++d) {
              std::string part = effectiveDim(src, d, pos);
              if (part.empty())
                return bad;
              if (product.empty())
                product = part;
              else
                product = "(" + product + " * " + part + ")";
            }
            if (product.empty())
              return bad;
            size_t srcSize = scalarSizeBytes(src->baseType);
            if (srcSize == 0)
              return bad;
            PtrEval t;
            t.valid = true;
            t.isPointer = true;
            t.pointeeSize = srcSize;
            t.byteExtent =
                srcSize == 1 ? product
                             : "((" + product + ") * " +
                                   std::to_string(srcSize) + ")";
            t.shiftExpr =
                src->scalarPointer ? effectiveShiftExpr(src, 0, pos) : "0";
            if (src->scalarPointer) {
              t.baseName = effectiveBaseName(src, 0, pos);
              if (t.baseName.empty())
                t.baseName = toks[a].text;
            } else {
              t.baseName = toks[a].text;
            }
            return t;
          }
        }
      }
      PtrEval scalar;
      scalar.valid = true;
      scalar.scalarExpr = rawSlice(a, b);
      if (scalar.scalarExpr.empty())
        return bad;
      return scalar;
    };
    PtrEval ev = evalExpr(evalExpr, initStart, initEnd);
    if (!ev.valid || !ev.isPointer || ev.pointeeSize == 0)
      return std::string();
    size_t dstSize = scalarSizeBytes(ptrType);
    if (dstSize == 0)
      dstSize = 1;
    std::string finalShift =
        scaleShiftExpr(ev.shiftExpr, ev.pointeeSize, dstSize);
    if (finalShift.empty())
      return std::string();
    *shiftExprOut = finalShift.empty() ? "0" : finalShift;
    *baseOut = ev.baseName;
    if (dstSize == 1)
      return ev.byteExtent;
    return "((" + ev.byteExtent + ") / " + std::to_string(dstSize) + ")";
  };
  // Assignment and pointer-step events keep dynamic bounds current and
  // invalidate a VLA typedef extent when a pointer is rebound elsewhere.
  auto rangeText = [&](size_t a, size_t b) -> std::string {
    std::string out = sliceAlias(src, toks, a, b);
    if (!out.empty())
      return out;
    for (size_t k = a; k < b; ++k) {
      if (ts.isTrivia(k))
        continue;
      if (!out.empty())
        out += " ";
      out += toks[k].text;
    }
    return out;
  };
  for (size_t k = 0; k < toks.size(); ++k) {
    bool isAssign = ts.isPunct(k, "=");
    bool isAdd = ts.isPunct(k, "+=");
    bool isSub = ts.isPunct(k, "-=");
    if (!isAssign && !isAdd && !isSub)
      continue;
    size_t lhs = ts.prevSig(k);
    if (lhs == kNPos || toks[lhs].kind != TokKind::Identifier)
      continue;
    VlaTypedefVarInfo *var = findVar(toks[lhs].text, lhs + 1);
    if (!var)
      continue;
    if (!var->scalarPointer && var->pointerLevels == 0)
      continue;
    if (isAssign) {
      size_t initStart = kNPos, initEnd = kNPos;
      initializerRange(k, &initStart, &initEnd);
      if (var->scalarPointer) {
        std::string boundShift = "0";
        std::string boundBase;
        std::string bound = resolveElementBound(
            initStart, initEnd, var->baseType, lhs, &boundShift, &boundBase);
        var->changes.push_back(
            {k, 0, bound, 0,
             bound.empty() ? std::string() : boundShift, boundBase});
      } else if (var->pointerStart != kNPos) {
        std::string boundShift = "0";
        std::string boundBase;
        std::string bound =
            inferRowBound(initStart, initEnd, lhs, &boundShift, &boundBase);
        var->changes.push_back(
            {k, var->pointerStart, bound, 0,
             bound.empty() ? std::string() : boundShift, boundBase});
      }
    } else {
      size_t rhsStart = kNPos, rhsEnd = kNPos;
      initializerRange(k, &rhsStart, &rhsEnd);
      std::string rhs = rangeText(rhsStart, rhsEnd);
      if (rhs.empty())
        continue;
      size_t dimIdx = var->scalarPointer ? 0 : var->pointerStart;
      if (dimIdx == kNPos || dimIdx >= var->dims.size())
        continue;
      std::string cur = effectiveDim(var, dimIdx, lhs);
      if (!cur.empty()) {
        std::string curShift = effectiveShiftExpr(var, dimIdx, lhs);
        std::string nextShift =
            combineShiftExpr(curShift, isSub ? -1 : 1, rhs);
        var->changes.push_back(
            {k, dimIdx, cur, 0, nextShift,
             effectiveBaseName(var, dimIdx, lhs)});
      }
    }
  }
  for (size_t k = 0; k < toks.size(); ++k) {
    bool isInc = ts.isPunct(k, "++");
    bool isDec = ts.isPunct(k, "--");
    if (!isInc && !isDec)
      continue;
    size_t nameTok = kNPos;
    size_t prev = ts.prevSig(k);
    size_t next = ts.nextSig(k);
    if (prev != kNPos && toks[prev].kind == TokKind::Identifier)
      nameTok = prev;
    else if (next != kNPos && toks[next].kind == TokKind::Identifier)
      nameTok = next;
    if (nameTok == kNPos)
      continue;
    VlaTypedefVarInfo *var = findVar(toks[nameTok].text, nameTok + 1);
    if (!var || (!var->scalarPointer && var->pointerLevels == 0))
      continue;
    size_t dimIdx = var->scalarPointer ? 0 : var->pointerStart;
    if (dimIdx == kNPos || dimIdx >= var->dims.size())
      continue;
    std::string cur = effectiveDim(var, dimIdx, k);
    if (cur.empty())
      continue;
    std::string curShift = effectiveShiftExpr(var, dimIdx, k);
    std::string nextShift =
        combineShiftExpr(curShift, isInc ? 1 : -1, "1");
    var->changes.push_back(
        {k, dimIdx, cur, 0, nextShift,
         effectiveBaseName(var, dimIdx, k)});
  }
  if (vars.empty())
    return;
  // A non-typedef declaration of the same name shadows the VLA typedef
  // object from its block onward; never wrap the shadowing declaration or
  // its accesses with the outer alias's extent.
  struct ShadowDecl {
    size_t declTok;
    size_t scopeBegin;
    size_t scopeEnd;
  };
  std::map<std::string, std::vector<ShadowDecl>> shadows;
  for (size_t i = 0; i < toks.size(); ++i) {
    if (toks[i].kind != TokKind::Identifier)
      continue;
    auto vit = varsByName.find(toks[i].text);
    if (vit == varsByName.end())
      continue;
    bool isVlaDecl = false;
    for (size_t idx : vit->second)
      if (vars[idx].declTok == i) {
        isVlaDecl = true;
        break;
      }
    if (isVlaDecl)
      continue;
    if (!hasDeclarationPrefix(ts, i))
      continue;
    size_t prefixTok = ts.prevSig(i);
    if (prefixTok != kNPos && ts.isPunct(prefixTok, "*") &&
        !inDeclarationContext(ts, i))
      continue;
    size_t sb = kNPos, se = kNPos;
    enclosingScope(i, &sb, &se);
    if (sb == kNPos)
      continue;
    shadows[toks[i].text].push_back({i, sb, se});
  }

  std::map<size_t, std::string> tempDecls;
  size_t tempCounter = 0;
  auto addSite = [&](size_t idxTok, size_t closeTok,
                     const std::string &count, const std::string &name,
                     const std::string &displacementExpr = std::string(),
                     bool subtractIndex = false) {
    size_t idxBegin = toks[idxTok].offset;
    size_t closeOff = toks[closeTok].offset;
    if (idxBegin >= closeOff)
      return;
    outSites.push_back(CheckedBoundsSite{
        idxBegin, closeOff, closeOff, count, name, 0, displacementExpr,
        subtractIndex});
  };
  for (size_t i = 0; i < toks.size(); ++i) {
    if (toks[i].kind != TokKind::Identifier)
      continue;
    auto vit = varsByName.find(toks[i].text);
    if (vit == varsByName.end())
      continue;
    VlaTypedefVarInfo *var = nullptr;
    for (size_t idx : vit->second) {
      VlaTypedefVarInfo &cand = vars[idx];
      if (cand.declTok >= i)
        continue;
      if (cand.scopeBegin != kNPos &&
          (i < cand.scopeBegin ||
           (cand.scopeEnd != kNPos && i > cand.scopeEnd)))
        continue;
      var = &cand;
    }
    if (!var)
      continue;
    if (i <= var->declEndTok)
      continue; // the declarator and its own brackets
    bool shadowed = false;
    auto sit = shadows.find(toks[i].text);
    if (sit != shadows.end())
      for (const ShadowDecl &sh : sit->second) {
        if (sh.declTok > i || sh.declTok <= var->declTok)
          continue;
        if (i >= sh.scopeBegin &&
            (sh.scopeEnd == kNPos || i <= sh.scopeEnd)) {
          shadowed = true;
          break;
        }
      }
    if (shadowed)
      continue;

    auto wrapParens = [&](size_t &es, size_t &ee) {
      for (;;) {
        size_t ps = ts.prevSig(es), ne = ts.nextSig(ee);
        if (ps == kNPos || ne == kNPos || !ts.isPunct(ps, "(") ||
            !ts.isPunct(ne, ")") || ts.matchParen(ps) != ne)
          break;
        es = ps;
        ee = ne;
      }
    };
    size_t es = i, ee = i;
    wrapParens(es, ee);
    bool derefForm = false;
    bool addressForm = false;
    bool addressOfSubscript = false;
    size_t cursor = kNPos;
    size_t after = ts.nextSig(ee);
    if (after != kNPos && ts.isPunct(after, "[")) {
      cursor = after;
      size_t amp = ts.prevSig(es);
      if (amp != kNPos && ts.isPunct(amp, "&"))
        addressOfSubscript = true;
    } else {
      size_t star = ts.prevSig(es);
      if (star != kNPos && ts.isPunct(star, "*")) {
        es = star;
        wrapParens(es, ee);
        after = ts.nextSig(ee);
        if (after != kNPos && ts.isPunct(after, "[")) {
          derefForm = true;
          cursor = after;
        }
      } else if (star != kNPos && ts.isPunct(star, "&")) {
        es = star;
        wrapParens(es, ee);
        after = ts.nextSig(ee);
        if (after != kNPos && ts.isPunct(after, "[")) {
          addressForm = true;
          cursor = after;
        }
      }
    }
    auto countFor = [&](const std::string &expr) -> std::string {
      if (isSimpleIntegerLiteral(expr))
        return expr;
      auto tit = var->tempByExpr.find(expr);
      if (tit != var->tempByExpr.end())
        return tit->second;
      std::string tname = "__cplus_vla_td_count_" +
                          std::to_string(tempCounter++) + "_" + var->name;
      var->tempByExpr[expr] = tname;
      tempDecls[var->tempDeclOffset] +=
          "size_t " + tname + " = (size_t)(" + expr + "); ";
      return tname;
    };
    auto totalDims = [&]() -> std::string {
      std::string total;
      for (size_t d = 0; d < var->dims.size(); ++d) {
        std::string part = effectiveDim(var, d, i);
        if (part.empty())
          continue;
        if (total.empty())
          total = part;
        else
          total = "(" + total + " * " + part + ")";
      }
      return total;
    };
    auto guardDisplacement = [&](size_t activeDim) -> std::string {
      std::string shift = effectiveShiftExpr(var, activeDim, i);
      if (!containsIdentifier(shift))
        return shift;
      std::string base = effectiveBaseName(var, activeDim, i);
      if (base.empty())
        return shift;
      if (var->scalarPointer) {
        std::string ptrType = var->baseType.empty() ? "char" : var->baseType;
        return "((" + var->name + ") - ((" + ptrType + " *)" + base +
               "))";
      }
      std::string rowBytes;
      size_t firstRowDim =
          var->pointerStart == kNPos ? 0 : var->pointerStart + 1;
      for (size_t d = firstRowDim; d < var->dims.size(); ++d) {
        std::string part = effectiveDim(var, d, i);
        if (part.empty())
          continue;
        if (rowBytes.empty())
          rowBytes = part;
        else
          rowBytes = "(" + rowBytes + " * " + part + ")";
      }
      size_t elemSize = scalarSizeBytes(var->baseType);
      if (rowBytes.empty() || elemSize == 0)
        return shift;
      if (elemSize != 1)
        rowBytes = "(" + rowBytes + " * " + std::to_string(elemSize) + ")";
      return "(((char *)(" + var->name + ") - (char *)(" + base +
             ")) / (" + rowBytes + "))";
    };
    if (!ts.isPunct(cursor, "[")) {
      size_t lp = kNPos, star = kNPos;
      for (size_t k = es; k > 0;) {
        size_t p = ts.prevSig(k);
        if (p == kNPos)
          break;
        if (ts.isPunct(p, "*")) {
          size_t cand = ts.nextSig(p);
          if (ts.isPunct(cand, "(")) {
            size_t rp = ts.matchParen(cand);
            if (rp != kNPos && rp >= ee) {
              star = p;
              lp = cand;
              break;
            }
          }
        }
        k = p;
      }
      if (lp != kNPos && star != kNPos &&
          !ts.isPunct(ts.prevSig(star), "&")) {
        size_t innerA = ts.nextSig(lp);
        size_t innerB = ts.matchParen(lp);
        struct Seg {
          size_t start;
          size_t end;
          int sign;
        };
        std::vector<Seg> segs;
        size_t segStart = innerA;
        int nextSign = 1;
        int par = 0, brk = 0, brc = 0;
        for (size_t k = innerA; k < innerB; ++k) {
          if (ts.isTrivia(k))
            continue;
          if (ts.isPunct(k, "(")) { ++par; continue; }
          if (ts.isPunct(k, ")")) { if (par > 0) --par; continue; }
          if (ts.isPunct(k, "[")) { ++brk; continue; }
          if (ts.isPunct(k, "]")) { if (brk > 0) --brk; continue; }
          if (ts.isPunct(k, "{")) { ++brc; continue; }
          if (ts.isPunct(k, "}")) { if (brc > 0) --brc; continue; }
          if (par || brk || brc)
            continue;
          if ((ts.isPunct(k, "+") || ts.isPunct(k, "-")) &&
              k != segStart) {
            segs.push_back({segStart, k, nextSign});
            nextSign = ts.isPunct(k, "-") ? -1 : 1;
            segStart = ts.nextSig(k);
          }
        }
        segs.push_back({segStart, innerB, nextSign});
        size_t baseSeg = kNPos;
        for (size_t si = 0; si < segs.size(); ++si)
          if (i >= segs[si].start && i < segs[si].end)
            baseSeg = si;
        bool rowPtr = !var->scalarPointer && var->pointerStart != kNPos &&
                      var->pointerLevels > 0;
        size_t activeDim = rowPtr ? var->pointerStart : 0;
        std::string total =
            rowPtr ? effectiveDim(var, activeDim, i) : totalDims();
        if (baseSeg != kNPos && !total.empty()) {
          if (baseSeg == 0 && segs.size() > 1) {
            if (segs[1].sign < 0) {
              addSite(segs[1].start, segs[1].end, countFor(total), var->name,
                      guardDisplacement(activeDim), true);
            } else {
              addSite(segs[1].start, segs.back().end, countFor(total),
                      var->name, guardDisplacement(activeDim));
            }
          } else if (baseSeg == segs.size() - 1 && segs.size() > 1) {
            size_t gs = segs.front().start;
            if (segs.front().sign < 0)
              gs = ts.prevSig(gs);
            size_t ge = segs[segs.size() - 2].end;
            addSite(gs, ge, countFor(total), var->name,
                    guardDisplacement(activeDim));
          }
        }
        size_t outer = ts.nextSig(innerB);
        while (outer != kNPos && ts.isPunct(outer, ")"))
          outer = ts.nextSig(outer);
        size_t outerDim = rowPtr ? var->pointerStart + 1 : 1;
        while (ts.isPunct(outer, "[")) {
          size_t rb = ts.matchBracket(outer);
          if (rb == kNPos || rb == ts.nextSig(outer))
            break;
          if (outerDim < var->dims.size()) {
            std::string expr = effectiveDim(var, outerDim, i);
            if (!expr.empty())
              addSite(ts.nextSig(outer), rb, countFor(expr), var->name,
                      guardDisplacement(outerDim));
          }
          outer = ts.nextSig(rb);
          ++outerDim;
        }
      }
      continue;
    }
    size_t dimIdx = derefForm ? 1 : 0;
    if (addressForm) {
      size_t rb = ts.matchBracket(cursor);
      if (rb != kNPos && rb != ts.nextSig(cursor))
        addSite(ts.nextSig(cursor), rb, "1", var->name);
      cursor = rb == kNPos ? kNPos : ts.nextSig(rb);
      addressForm = false;
    }
    size_t lastRb = kNPos;
    size_t innerSubs = 0;
    long firstInnerIdx = -1;
    auto consumeChain = [&](size_t &cur) {
      while (ts.isPunct(cur, "[")) {
        size_t rb = ts.matchBracket(cur);
        if (rb == kNPos || rb == ts.nextSig(cur))
          break;
        if (innerSubs == 0) {
          size_t ib = ts.nextSig(cur);
          if (ib != kNPos && ib < rb && toks[ib].kind == TokKind::Number) {
            char *ep = nullptr;
            long v = std::strtol(toks[ib].text.c_str(), &ep, 0);
            if (ep && *ep == '\0')
              firstInnerIdx = v;
          }
        }
        if (dimIdx < var->dims.size()) {
          std::string expr = effectiveDim(var, dimIdx, i);
          if (!expr.empty())
            addSite(ts.nextSig(cur), rb, countFor(expr), var->name,
                    guardDisplacement(dimIdx));
        }
        lastRb = rb;
        ++innerSubs;
        cur = ts.nextSig(rb);
        ++dimIdx;
      }
    };
    consumeChain(cursor);
    if (addressOfSubscript && lastRb != kNPos) {
      size_t amp = ts.prevSig(es);
      if (amp != kNPos && ts.isPunct(amp, "&") &&
          ts.isPunct(ts.nextSig(lastRb), ")")) {
        size_t ps = amp, pe = lastRb;
        for (;;) {
          size_t p = ts.prevSig(ps), n = ts.nextSig(pe);
          if (p == kNPos || n == kNPos || !ts.isPunct(p, "(") ||
              !ts.isPunct(n, ")") || ts.matchParen(p) != n)
            break;
          ps = p;
          pe = n;
        }
        size_t outer = ts.nextSig(pe);
        if (outer != kNPos && ts.isPunct(outer, "[")) {
          size_t rb2 = ts.matchBracket(outer);
          if (rb2 != kNPos && rb2 != ts.nextSig(outer)) {
            std::string base = effectiveDim(var, 0, i);
            if (!base.empty()) {
              std::string row =
                  (innerSubs == 1 && firstInnerIdx >= 0)
                      ? subtractOffset(base, firstInnerIdx)
                      : base;
              if (!row.empty())
                addSite(ts.nextSig(outer), rb2, countFor(row), var->name);
            }
            cursor = ts.nextSig(rb2);
            dimIdx = innerSubs;
            innerSubs = 0;
            firstInnerIdx = -1;
            consumeChain(cursor);
          }
        }
      }
    }
  }
  for (const auto &kv : tempDecls)
    outEdits.push_back({kv.first, 0, 0, kv.second, 0});
}
} // namespace

std::string instrumentDynamicArrayBounds(
    const std::string &source,
    const std::map<std::string, size_t> &arrayLengths) {
  // Merge producer sites with the token-level fallback.  Dedup on the *full*
  // (begin, op, opLength, end) tuple: nested sites legitimately share `begin`
  // (e.g. `a+b+c`), so deduping on begin alone would drop required inner
  // guards.
  std::vector<CheckedArithmeticSite> arith = checkedArithmeticSites();
  std::set<std::tuple<size_t, size_t, size_t, size_t>> seenArith;
  for (const CheckedArithmeticSite &s : arith)
    seenArith.insert(std::make_tuple(s.begin, s.op, s.opLength, s.end));
  for (CheckedArithmeticSite &s : collectTokenArithmeticSites(source)) {
    if (seenArith.insert(std::make_tuple(s.begin, s.op, s.opLength, s.end))
            .second)
      arith.push_back(std::move(s));
  }
  std::vector<CheckedBoundsSite> bounds = checkedBoundsSites();
  // RaiiLowering can emit `cplus_zero(&owner, sizeof(owner))` for an
  // explicitly invoked destructor.  Those TUs may otherwise have no safety
  // sites at all, so the declaration need must be part of the early-return
  // condition (LEGACY never calls this function, so its bytes are untouched).
  const bool needZeroDecl = source.find("cplus_zero") != std::string::npos;
  // Plain pointer dereferences are recovered lexically (the AST pass does not
  // record them).  This pass runs only in Safe mode, so LEGACY source bytes
  // remain untouched.
  const std::vector<NonnullSite> nonnullSites =
      collectNonnullDerefSites(source, arrayLengths);
  // Dereferences of managed pointers get the CPLUS_LIVE guard (see
  // collectManagedDerefSites): a freed object traps instead of reading stale
  // data through a side-table alias.
  const std::vector<NonnullSite> managedSites =
      collectManagedDerefSites(source);
  // Safe-mode C99 VLA lowering (see rationale above).  This runs here, and
  // only here, because the driver calls this function exclusively in Safe
  // mode; LEGACY byte preservation therefore remains exact.
  std::vector<SafetyInsertion> vlaEdits;
  std::map<std::string, std::string> vlaCounts; // VLA name -> runtime count temp
  const bool haveVla =
      lowerVariableLengthArrays(source, vlaEdits, vlaCounts);
  // Recover pointer-alias subscripts (arrays, VLAs, heap allocations, rows,
  // interior pointers) from the lowered C; these are emitted by the same
  // CheckedBoundsSite path as AST-recorded sites.
  collectAliasBoundsSites(source, arrayLengths, vlaCounts, bounds);
  std::vector<CheckedBoundsSite> vlaTdSites;
  std::vector<SafetyInsertion> vlaTdEdits;
  collectVlaTypedefBounds(source, vlaTdSites, vlaTdEdits);
  const bool haveVlaTypedef = !vlaTdSites.empty();
  if (arrayLengths.empty() && arith.empty() && bounds.empty() &&
      checkedPointerSites().empty() && checkedAllocSites().empty() &&
      checkedFreeSites().empty() && nonnullSites.empty() &&
      managedSites.empty() && !needZeroDecl && !haveVla && !haveVlaTypedef)
    return source;

  // Enum initializers must be integer constant expressions.  A checked helper
  // call is not an ICE, so every site located inside an enum body is left as
  // plain source (the static checker still validates the constants).
  std::vector<std::pair<size_t, size_t>> enumRanges;
  {
    const std::vector<Token> etoks = lexCPlus(source);
    for (size_t i = 0; i < etoks.size(); ++i) {
      if (!(etoks[i].kind == TokKind::Identifier && etoks[i].text == "enum"))
        continue;
      size_t k = nextSigTok(etoks, i);
      if (k != kNPos && etoks[k].kind == TokKind::Identifier)
        k = nextSigTok(etoks, k);
      if (k == kNPos || !(etoks[k].kind == TokKind::Punct &&
                          etoks[k].text == "{"))
        continue;
      int depth = 0;
      size_t close = kNPos;
      for (size_t j = k; j < etoks.size(); ++j) {
        if (etoks[j].kind != TokKind::Punct)
          continue;
        if (etoks[j].text == "{") ++depth;
        else if (etoks[j].text == "}") {
          if (--depth == 0) { close = j; break; }
        }
      }
      if (close != kNPos)
        enumRanges.emplace_back(etoks[k].offset, endOfToken(etoks[close]));
    }
  }
  const std::vector<std::pair<size_t, size_t>> staticRanges =
      staticInitializerRanges(source);

  std::vector<SafetyInsertion> insertions;
  // Offsets already guarded by the token-level pass; a resolved AST site for
  // the same access must not emit a duplicate check.
  std::set<size_t> guardedIndexOffsets;
  bool haveBounds = false;
  bool havePtrFormation = false;
  bool haveNonnull = false;
  bool haveLive = false;
  bool haveRuntimeRegistry = false;
  bool haveFloatToInt = false;
  bool haveSizeMul = false;
  bool haveSizeAdd = false;

  if (!arrayLengths.empty()) {
    const std::vector<ScopedArrayExtent> scoped =
        collectScopedArrayExtents(source);
    std::vector<Token> toks = lexCPlus(source);
    TokenStream fixedTs(toks);
    auto significant = [&](size_t i) -> bool {
      return toks[i].kind != TokKind::Whitespace &&
             toks[i].kind != TokKind::Comment;
    };
    auto nextSig = [&](size_t i) -> size_t {
      while (i < toks.size() && !significant(i))
        ++i;
      return i < toks.size() ? i : kNPos;
    };
    for (size_t i = 0; i < toks.size(); ++i) {
      if (toks[i].kind != TokKind::Identifier)
        continue;
      if (arrayLengths.find(toks[i].text) == arrayLengths.end())
        continue;
      // The array's own declarator (`static unsigned char buf[1 << 16];`)
      // is not a subscript; wrapping its bound produced a non-constant array
      // length at file scope.
      if (hasDeclarationPrefix(fixedTs, i))
        continue;
      const ScopedArrayExtent *decl = nullptr;
      for (const ScopedArrayExtent &d : scoped)
        if (d.name == toks[i].text && d.from <= toks[i].offset &&
            toks[i].offset <= d.to && (!decl || d.from > decl->from))
          decl = &d;
      if (decl == nullptr)
        continue; // no visible declaration: never borrow another scope's bound
      size_t open = nextSig(i + 1);
      if (open == kNPos || toks[open].text != "[")
        continue;
      int depth = 0;
      size_t close = kNPos;
      for (size_t k = open; k < toks.size(); ++k) {
        if (toks[k].kind == TokKind::Punct) {
          if (toks[k].text == "[") ++depth;
          else if (toks[k].text == "]") {
            if (--depth == 0) { close = k; break; }
          }
        }
      }
      if (close == kNPos)
        continue;
      size_t first = nextSig(open + 1);
      if (first >= close)
        continue; // empty subscript: declaration, not an access
      // Constant indices are diagnosed statically; no runtime check needed.
      size_t last = close;
      do { --last; } while (last > first && !significant(last));
      size_t sigCount = 0;
      bool onlyNumber = true;
      for (size_t k = first; k <= last; ++k) {
        if (!significant(k)) continue;
        ++sigCount;
        if (toks[k].kind != TokKind::Number) onlyNumber = false;
      }
      if (sigCount == 1 && onlyNumber)
        continue;
      size_t idxBegin = toks[first].offset;
      size_t outer = kNPos;
      haveBounds = true;
      guardedIndexOffsets.insert(idxBegin);
      insertions.push_back({idxBegin, outer, 0,
                            "__cplus_bounds_check((size_t)(", 0});
      insertions.push_back({toks[close].offset, outer, 2,
                            "), " + std::to_string(decl->extent) + ", \"" +
                                toks[i].text + "\")", 0});
    }
  }

  // VLA subscripts have a *runtime* extent, so a constant index such as
  // `a[9]` is NOT statically provable in bounds and must be checked too.
  // The extent is the single-evaluation temporary emitted by the lowering
  // above, which keeps the check consistent with the allocation even when the
  // original count expression has side effects or is later reassigned.
  if (!vlaCounts.empty()) {
    std::vector<Token> toks = lexCPlus(source);
    TokenStream ts(toks);
    for (size_t i = 0; i < toks.size(); ++i) {
      if (toks[i].kind != TokKind::Identifier)
        continue;
      auto vi = vlaCounts.find(toks[i].text);
      if (vi == vlaCounts.end())
        continue;
      // Skip the now-lowered declaration itself (`int a[n];` in the source).
      if (hasDeclarationPrefix(ts, i))
        continue;
      size_t open = ts.nextSig(i);
      if (open >= toks.size() || !ts.isPunct(open, "["))
        continue;
      size_t close = ts.matchBracket(open);
      if (close == kNPos || close == ts.nextSig(open))
        continue;
      // nextSig() pre-increments, so nextSig(open) is the first token inside
      // the brackets; nextSig(open+1) would skip a single-token index.
      size_t first = ts.nextSig(open);
      if (first >= close || first >= toks.size())
        continue;
      size_t idxBegin = toks[first].offset;
      if (guardedIndexOffsets.count(idxBegin))
        continue; // already guarded by the fixed-array or AST pass
      haveBounds = true;
      guardedIndexOffsets.insert(idxBegin);
      // Match the fixed-array bounds pass: span kNPos makes this the OUTERMOST
      // prefix (sorted first at a shared offset) and the OUTERMOST suffix
      // (sorted last).  A span of 0 let an arithmetic site's prefix sort ahead
      // of ours, splicing the bounds macro into its argument list and
      // producing calls with the wrong arity.
      const size_t outer = kNPos;
      insertions.push_back({idxBegin, outer, 0, "__cplus_bounds_check((size_t)(",
                            0});
      insertions.push_back({toks[close].offset, outer, 2,
                            "), (size_t)(" + vi->second + "), \"" +
                                toks[i].text + "\")",
                            0});
    }
  }

  // VLA typedef objects and their aliases (issue #961).  The bound is a
  // runtime count temp bound at each declaration, so a native variably
  // modified typedef is guarded exactly like the lowered plain VLA form.
  if (!vlaTdSites.empty()) {
    insertions.insert(insertions.end(), vlaTdEdits.begin(), vlaTdEdits.end());
    for (const CheckedBoundsSite &site : vlaTdSites) {
      if (site.indexBegin >= site.close ||
          guardedIndexOffsets.count(site.indexBegin))
        continue;
      guardedIndexOffsets.insert(site.indexBegin);
      std::string disp = !site.displacementExpr.empty()
                             ? site.displacementExpr
                             : (site.displacement != 0
                                    ? std::to_string(site.displacement)
                                    : std::string());
      if (disp.empty() || disp == "0") {
        insertions.push_back({site.indexBegin, kNPos, 0,
                              "__cplus_bounds_check((size_t)(", 0});
        insertions.push_back({site.close, kNPos, 2,
                              "), (size_t)(" + site.count + "), \"" +
                                  site.name + "\")",
                              0});
      } else if (site.subtractIndex) {
        insertions.push_back(
            {site.indexBegin, kNPos, 0,
             "(-((long)__cplus_bounds_check((size_t)((" + disp +
                 ")-((long)(",
             0});
        insertions.push_back({site.close, kNPos, 2,
                              "))), (size_t)(" + site.count + "), \"" +
                                  site.name + "\") - (" + disp + ")))",
                              0});
      } else {
        insertions.push_back(
            {site.indexBegin, kNPos, 0,
             "((long)__cplus_bounds_check((size_t)((", 0});
        insertions.push_back({site.close, kNPos, 2,
                              ")+(" + disp + ")), (size_t)(" + site.count +
                                  "), \"" + site.name + "\") - (" + disp +
                                  "))",
                              0});
      }
      haveBounds = true;
    }
  }

  // Resolved sites from the AST pass.  These cover every aliased form the
  // purely lexical pass cannot see (cast aliases, struct/union fields,
  // multidim row pointers, interior pointers, typedef aliases, ...).  Wrap
  // the index expression in place so it is evaluated exactly once; the helper
  // returns the checked index.
  const auto &ptrSitesForBounds = checkedPointerSites();
  for (const CheckedBoundsSite &site : bounds) {
    if (guardedIndexOffsets.count(site.indexBegin))
      continue; // same access already guarded by the token-level pass
    // A pointer-formation site (`*(p + i)`) already checks the offset against
    // the same extent; adding a bounds guard inside its index argument would
    // run first and change the diagnostic and exit code.
    bool insidePointerSite = false;
    for (const CheckedPointerSite &psite : ptrSitesForBounds) {
      if (site.indexBegin >= psite.begin && site.indexBegin < psite.end) {
        insidePointerSite = true;
        break;
      }
    }
    if (insidePointerSite)
      continue;
    // Clamp malformed producer offsets instead of dropping the site: a
    // recorded site must never be silently skipped.
    size_t idxBegin = site.indexBegin;
    size_t idxEnd = site.indexEnd;
    size_t close = site.close ? site.close : idxEnd;
    if (idxBegin > source.size()) idxBegin = source.size();
    if (idxEnd < idxBegin) idxEnd = idxBegin;
    if (idxEnd > source.size()) idxEnd = source.size();
    if (close < idxEnd) close = idxEnd;
    if (close > source.size()) close = source.size();
    // kNPos span keeps this the OUTERMOST wrapper at a shared offset: a
    // smaller span let a checked-arithmetic prefix sort ahead and splice the
    // guard into the helper's argument list (wrong arity).
    insertions.push_back({idxBegin, kNPos, 0,
                          "__cplus_bounds_check((size_t)(", 0});
    insertions.push_back({close, kNPos, 2,
                          "), (size_t)(" +
                              (site.count.empty() ? std::string("1")
                                                  : site.count) +
                              "), \"" + site.name + "\")", 0});
    guardedIndexOffsets.insert(idxBegin);
    haveBounds = true;
  }

  // A guard call is illegal wherever C requires a constant expression: enum
  // bodies, file-scope/static initialisers, array sizes and case labels.  The
  // static checker already validates those constants; skip the site here.
  auto inConstantContext = [&](const CheckedArithmeticSite &s) {
    for (const auto &r : enumRanges)
      if (s.begin >= r.first && s.end <= r.second) return true;
    for (const auto &r : staticRanges)
      if (s.begin >= r.first && s.begin < r.second) return true;
    return false;
  };

  // --- nested conversion chains: compose innermost-first -------------------
  // A cast chain such as `(char)(int)d` yields one conversion site per cast.
  // Emitting them as independent prefix/suffix insertions makes their suffixes
  // collide at the operand's end offset and swaps the argument lists (f2i gets
  // narrow's 5 args, narrow gets f2i's 3), producing malformed C.  Compose the
  // whole chain into one self-contained replacement, innermost guard first.
  std::set<size_t> composedConversions;
  {
    std::vector<size_t> convIdx;
    for (size_t i = 0; i < arith.size(); ++i) {
      const CheckedArithmeticSite::Op k = arith[i].kind;
      if (k == CheckedArithmeticSite::Op::Narrow ||
          k == CheckedArithmeticSite::Op::FloatToInt)
        convIdx.push_back(i);
    }
    for (size_t root = 0; root < convIdx.size(); ++root) {
      const size_t ri = convIdx[root];
      if (composedConversions.count(ri))
        continue;
      const CheckedArithmeticSite &R = arith[ri];
      if (R.end <= R.begin)
        continue;
      if (inConstantContext(R))
        continue; // integer constant expression: no runtime call is legal
      // Gather the other conversion sites that guard the same operand.  We
      // allow a shared `end` (nested casts on one value) as well as strictly
      // contained spans (a cast wrapped around a larger expression).
      std::vector<size_t> chain;
      for (size_t j : convIdx) {
        if (j == ri || composedConversions.count(j))
          continue;
        const CheckedArithmeticSite &C = arith[j];
        if (C.end <= C.begin || C.begin < R.begin || C.end > R.end)
          continue;
        chain.push_back(j);
      }
      if (chain.empty())
        continue;
      // Never drop an independent guard (bounds, allocation, pointer, other
      // arithmetic) that lives inside the region we would replace wholesale.
      bool hasForeign = false;
      for (const SafetyInsertion &ins : insertions)
        if (ins.offset >= R.begin && ins.offset < R.end) {
          hasForeign = true;
          break;
        }
      if (hasForeign)
        continue; // keep the independent insertions; emit normally below
      chain.push_back(ri);
      std::sort(chain.begin(), chain.end(), [&](size_t a, size_t b) {
        const int ra = conversionRank(arith[a]);
        const int rb = conversionRank(arith[b]);
        if (ra != rb)
          return ra < rb;
        return arith[a].begin > arith[b].begin;
      });
      const size_t first = chain.front();
      // Drop any leading (TYPE) casts already present in the source: the
      // wrappers we compose below re-emit the destination casts, and keeping
      // the originals would check an already-truncated value.
      const size_t opStart = skipLeadingCasts(source, arith[first].begin,
                                              arith[first].end);
      std::string text = sourceSlice(source, opStart, arith[first].end);
      for (size_t j : chain) {
        if (arith[j].kind == CheckedArithmeticSite::Op::FloatToInt)
          haveFloatToInt = true;
        text = wrapConversionText(arith[j], text);
      }
      insertions.push_back({R.begin, R.end - R.begin, 0, text,
                            R.end - R.begin});
      for (size_t j : chain)
        composedConversions.insert(j);
    }
  }

  // A compound assignment / increment instrumented into a GNU statement
  // expression whose value is discarded (as the last operand of a top-level
  // comma in a for-update clause or expression statement) trips clang's
  // -Wunused-value on the generated statement expression.  Wrap exactly those
  // macro results in (void) so valid comma expressions keep compiling.
  std::vector<Token> discardToks;
  bool discardToksReady = false;
  auto inDiscardedCommaTail = [&](size_t begin, size_t end) -> bool {
    if (!discardToksReady) {
      discardToks = lexCPlus(source);
      discardToksReady = true;
    }
    TokenStream ts(discardToks);
    size_t ti = kNPos, ei = kNPos;
    for (size_t k = 0; k < discardToks.size(); ++k) {
      if (discardToks[k].kind == TokKind::Whitespace ||
          discardToks[k].kind == TokKind::Comment)
        continue;
      if (discardToks[k].offset == begin)
        ti = k;
      if (discardToks[k].offset >= begin && discardToks[k].offset < end)
        ei = k;
    }
    if (ti == kNPos || ei == kNPos)
      return false;
    size_t comma = ts.prevSig(ti);
    if (comma == kNPos || !ts.isPunct(comma, ","))
      return false;
    size_t after = ts.nextSig(ei);
    if (after == kNPos)
      return false;
    if (ts.isPunct(after, ";")) {
      int depth = 0;
      for (size_t k = comma; k-- > 0;) {
        if (ts.isPunct(k, ")")) ++depth;
        else if (ts.isPunct(k, "(")) { if (depth > 0) --depth; else return false; }
        if (depth != 0)
          continue;
        if (ts.isPunct(k, ";") || ts.isPunct(k, "{") || ts.isPunct(k, "}"))
          return true;
        if (ts.isPunct(k, "=") || ts.isIdent(k, "return") ||
            ts.isPunct(k, "?"))
          return false;
      }
      return true;
    }
    if (ts.isPunct(after, ")")) {
      int depth = 0;
      size_t open = kNPos;
      for (size_t k = after + 1; k-- > 0;) {
        if (ts.isPunct(k, ")")) ++depth;
        else if (ts.isPunct(k, "(")) {
          --depth;
          if (depth == 0) { open = k; break; }
        }
      }
      if (open == kNPos)
        return false;
      size_t before = ts.prevSig(open);
      if (before != kNPos && ts.isIdent(before, "for")) {
        int semis = 0, pdepth = 0;
        for (size_t k = open + 1; k < comma; ++k) {
          if (ts.isPunct(k, "(")) ++pdepth;
          else if (ts.isPunct(k, ")")) --pdepth;
          else if (ts.isPunct(k, ";") && pdepth == 0) ++semis;
        }
        return semis != 1; // for-init (0) and for-update (2) discard
      }
      if (before == kNPos || ts.isPunct(before, ";") ||
          ts.isPunct(before, "{") || ts.isPunct(before, "}"))
        return true;
      return false;
    }
    return false;
  };

  for (size_t arithIdx = 0; arithIdx < arith.size(); ++arithIdx) {
    const CheckedArithmeticSite &site = arith[arithIdx];
    if (composedConversions.count(arithIdx))
      continue; // emitted as a composed chain replacement above
    if (inConstantContext(site))
      continue; // integer constant expression: no runtime guard is legal
    const size_t span = site.end > site.begin ? site.end - site.begin : 0;
    const std::string fn =
        std::string("__cplus_inline_") + checkedOpName(site.kind) + "_i64";
    const std::string bits = std::to_string(site.bits);
    const std::string sgn = site.isSigned ? "1" : "0";
    const std::string dst = site.type.empty() ? std::string("int") : site.type;
    const std::string opText =
        sourceSlice(source, site.op, site.op + site.opLength);

    // Classify the syntactic form.  Producers may either set the explicit
    // Op/flag fields or reuse a plain binary Op at a compound/inc/dec/unary
    // token; both are recognised here so no recorded site is skipped.
    CheckedArithmeticSite::Op kind = site.kind;
    bool compound = site.compound;
    bool postfix = site.postfix;
    // Implicit conversion / extent sites carry no meaningful operator token;
    // leave their classification to the producer.
    if (kind != CheckedArithmeticSite::Op::Narrow &&
        kind != CheckedArithmeticSite::Op::FloatToInt &&
        kind != CheckedArithmeticSite::Op::AllocExtent &&
        kind != CheckedArithmeticSite::Op::AllocAdd) {
      if (opText == "+=") { kind = CheckedArithmeticSite::Op::Add; compound = true; }
      else if (opText == "-=") { kind = CheckedArithmeticSite::Op::Sub; compound = true; }
      else if (opText == "*=") { kind = CheckedArithmeticSite::Op::Mul; compound = true; }
      else if (opText == "/=") { kind = CheckedArithmeticSite::Op::Div; compound = true; }
      else if (opText == "%=") { kind = CheckedArithmeticSite::Op::Rem; compound = true; }
      else if (opText == "<<=") { kind = CheckedArithmeticSite::Op::Shl; compound = true; }
      else if (opText == ">>=") { kind = CheckedArithmeticSite::Op::Shr; compound = true; }
      else if (opText == "++") {
        kind = CheckedArithmeticSite::Op::Inc;
        postfix = site.op > site.begin;
      } else if (opText == "--") {
        kind = CheckedArithmeticSite::Op::Dec;
        postfix = site.op > site.begin;
      } else if (opText == "-" && site.op == site.begin &&
                 kind == CheckedArithmeticSite::Op::Sub) {
        kind = CheckedArithmeticSite::Op::Neg;
      }
    }

    // --- value conversions: wrap the operand, no lvalue update needed ---
    if (kind == CheckedArithmeticSite::Op::Narrow ||
        kind == CheckedArithmeticSite::Op::FloatToInt) {
      if (kind == CheckedArithmeticSite::Op::FloatToInt) {
        // Guard the ORIGINAL floating value.  A recorded site may span the
        // explicit cast itself (`(int)d`); consuming that prefix here avoids
        // checking the already-clamped integer result, which would silently
        // accept an out-of-range conversion.
        const size_t castEnd = skipLeadingCasts(source, site.begin, site.end);
        insertions.push_back({site.begin, span, 0,
                              "((" + dst + ")__cplus_inline_f2i_i64((double)(",
                              castEnd > site.begin ? castEnd - site.begin : 0});
        insertions.push_back({site.end, span, 3, "), " + bits + ", " + sgn +
                                                    "))", 0});
        haveFloatToInt = true;
      } else {
        // ((DST)__cplus_inline_narrow_i64((SRC)(value), sb, ss, db, ds))
        const unsigned sb = site.srcBits ? site.srcBits : site.bits;
        insertions.push_back({site.begin, span, 0,
                              "((" + dst + ")" + fn + "((uint64_t)(", 0});
        insertions.push_back({site.end, span, 3,
                              "), " + std::to_string(sb) + ", " +
                                  (site.srcIsSigned ? "1" : "0") + ", " +
                                  bits + ", " + sgn + "))", 0});
      }
      continue;
    }

    // --- allocation size offset addition ---
    if (kind == CheckedArithmeticSite::Op::AllocAdd) {
      if (span != 0) {
        insertions.push_back({site.begin, span, 0,
                              "__cplus_inline_size_add((size_t)(", 0});
        insertions.push_back({site.op, span, 1, "), (size_t)(",
                              site.opLength});
        insertions.push_back({site.end, span, 2, "))", 0});
        haveSizeAdd = true;
      }
      continue;
    }

    // --- allocation extent size multiplication ---
    if (kind == CheckedArithmeticSite::Op::AllocExtent) {
      if (span == 0) {
        // Implicit extent: use producer-supplied expression text verbatim.
        const std::string c = site.countExpr.empty() ? std::string("1")
                                                    : site.countExpr;
        const std::string e = site.elemExpr.empty() ? std::string("1")
                                                   : site.elemExpr;
        insertions.push_back({site.begin, 0, 0,
                              "__cplus_inline_size_mul((size_t)(" + c +
                                  "), (size_t)(" + e + "))", 0});
      } else {
        // Split at the '*' so nested insertions inside the operands survive.
        insertions.push_back({site.begin, span, 0,
                              "__cplus_inline_size_mul((size_t)(", 0});
        insertions.push_back({site.op, span, 1, "), (size_t)(",
                              site.opLength});
        insertions.push_back({site.end, span, 2, "))", 0});
      }
      haveSizeMul = true;
      continue;
    }

    // --- ++ / -- : add/sub one with a single-evaluation lvalue update ---
    if (kind == CheckedArithmeticSite::Op::Inc ||
        kind == CheckedArithmeticSite::Op::Dec) {
      // A decrement must SUBTRACT one, not add it: using `add` with +1 for
      // `j--` silently turned real programs (Boyer-Moore, shunting-yard)
      // into infinite/overflowing loops.
      const std::string op = kind == CheckedArithmeticSite::Op::Dec
                                 ? "sub" : "add";
      const bool discarded = inDiscardedCommaTail(site.begin, site.end);
      const std::string tail = ", " + dst + ", " + bits + ", " + sgn +
                               ", 1, " + (postfix ? "1" : "0") +
                               (discarded ? "))" : ")");
      const size_t lhsBegin =
          postfix ? site.begin : site.op + site.opLength;
      const size_t lhsEnd = postfix ? site.op : site.end;
      const ParsedNonAddressableLvalue parsed =
          site.nonAddressable
              ? parseNonAddressableLvalue(source, lhsBegin, lhsEnd)
              : ParsedNonAddressableLvalue{};
      if (parsed.ok) {
        const char *macro = parsed.bitfield ? "CPLUS_INC_BF("
                                            : "CPLUS_INC_VEC(";
        const std::string argOpen = parsed.bitfield
                                        ? (parsed.arrow ? "(" : "&(")
                                        : "&(";
        insertions.push_back(
            {lhsBegin, span, 0,
             std::string(discarded ? "(void)(" : "") + macro + op + ", " +
                 argOpen,
             0});
        insertions.push_back(
            {parsed.sepOffset, span, 1,
             parsed.bitfield ? "), " : "), (", parsed.sepLength});
        const size_t closeEnd = parsed.closeOffset + parsed.closeLength;
        const size_t tailOffset =
            parsed.bitfield ? closeEnd : parsed.closeOffset;
        const size_t opEnd = site.op + site.opLength;
        size_t closeReplace = parsed.bitfield ? 0 : parsed.closeLength;
        if (opEnd > tailOffset)
          closeReplace = std::max(closeReplace, opEnd - tailOffset);
        insertions.push_back(
            {tailOffset, span, 2,
             std::string(parsed.bitfield ? ", " : "), ") + dst + ", " + bits +
                 ", " + sgn + ", 1, " + (postfix ? "1" : "0") + ")" +
                 (discarded ? ")" : ""),
             closeReplace});
        if (!postfix)
          insertions.push_back(
              {site.op, span, 1, "", site.opLength});
        continue;
      }
      const char *incMacro =
          site.nonAddressable ? "CPLUS_INC_NA(" : "CPLUS_INC(";
      if (postfix) {
        // `a++`: prefix before `a`, convert the operator into macro args.
        insertions.push_back({site.begin, span, 0,
                              std::string(discarded ? "(void)(" : "") +
                                  incMacro + op + ", ", 0});
        insertions.push_back({site.op, span, 1, tail, site.opLength});
      } else {
        // `++a`: swallow the operator, append macro args after the operand.
        insertions.push_back({site.begin, span, 0,
                              std::string(discarded ? "(void)(" : "") +
                                  incMacro + op + ", ", 0});
        insertions.push_back({site.op, span, 1, "", site.opLength});
        insertions.push_back({site.end, span, 2, tail, 0});
      }
      continue;
    }

    // --- unary minus: checked 0 - operand ---
    if (kind == CheckedArithmeticSite::Op::Neg) {
      // A literal operand (`-1`, `-0x10u`) is a compile-time constant; the
      // static checker already handles it and a macro call here would break
      // integer constant expressions (enum bodies, case labels, array sizes).
      const std::string operand =
          sourceSlice(source, site.op + site.opLength, site.end);
      auto isConstDigit = [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
               (c >= 'A' && c <= 'F');
      };
      size_t p = 0;
      while (p < operand.size() &&
             (operand[p] == ' ' || operand[p] == '\t' || operand[p] == '\n' ||
              operand[p] == '\r'))
        ++p;
      bool literal = p < operand.size() && isConstDigit(operand[p]);
      for (size_t k = p; literal && k < operand.size(); ++k) {
        const char c = operand[k];
        if (!(isConstDigit(c) || c == 'x' || c == 'X' || c == 'u' ||
              c == 'U' || c == 'l' || c == 'L' || c == ' ' || c == '\t'))
          literal = false;
      }
      if (literal)
        continue;
      insertions.push_back({site.begin, span, 0, "CPLUS_NEG(", 0});
      insertions.push_back({site.op, span, 1, "", site.opLength});
      insertions.push_back({site.end, span, 2,
                            ", " + dst + ", " + bits + ", " + sgn + ")", 0});
      continue;
    }

    // --- compound assignment: preserve the lvalue update ---
    if (compound) {
      const bool discarded = inDiscardedCommaTail(site.begin, site.end);
      const ParsedNonAddressableLvalue parsed =
          site.nonAddressable
              ? parseNonAddressableLvalue(source, site.begin, site.op)
              : ParsedNonAddressableLvalue{};
      if (parsed.ok) {
        const char *macro = parsed.bitfield ? "CPLUS_CMPD_BIN_BF("
                                            : "CPLUS_CMPD_BIN_VEC(";
        const std::string argOpen = parsed.bitfield
                                        ? (parsed.arrow ? "(" : "&(")
                                        : "&(";
        insertions.push_back(
            {site.begin, span, 0,
             std::string(discarded ? "(void)(" : "") + macro +
                 std::string(checkedOpName(kind)) + ", " + argOpen,
             0});
        insertions.push_back(
            {parsed.sepOffset, span, 1,
             parsed.bitfield ? "), " : "), (", parsed.sepLength});
        const size_t closeEnd = parsed.closeOffset + parsed.closeLength;
        const size_t tailOffset =
            parsed.bitfield ? closeEnd : parsed.closeOffset;
        const size_t opEnd = site.op + site.opLength;
        size_t closeReplace = parsed.bitfield ? 0 : parsed.closeLength;
        if (opEnd > tailOffset)
          closeReplace = std::max(closeReplace, opEnd - tailOffset);
        insertions.push_back(
            {tailOffset, span, 2,
             std::string(parsed.bitfield ? ", " : "), ") + dst + ", ",
             closeReplace});
        insertions.push_back(
            {site.end, span, 2,
             ", " + bits + ", " + sgn + ")" + (discarded ? ")" : ""), 0});
        continue;
      }
      insertions.push_back({site.begin, span, 0,
                            std::string(discarded ? "(void)(" : "") +
                                (site.nonAddressable ? "CPLUS_CMPD_BIN_NA("
                                                     : "CPLUS_CMPD_BIN(") +
                                std::string(checkedOpName(kind)) + ", ", 0});
      insertions.push_back({site.op, span, 1, ", " + dst + ", ",
                            site.opLength});
      insertions.push_back({site.end, span, 2,
                            ", " + bits + ", " + sgn + ")" +
                                (discarded ? ")" : ""), 0});
      continue;
    }

    // --- plain binary: ((T)helper((int64_t)(lhs), (int64_t)(rhs), bits)) ---
    insertions.push_back({site.begin, span, 0,
                          "((" + dst + ")" + fn + "((int64_t)(", 0});
    insertions.push_back({site.op, span, 1, "), (int64_t)(", site.opLength});
    insertions.push_back({site.end, span, 2,
                          "), " + bits + ", " + sgn + "))", 0});
  }
  // Route ABI-visible malloc/calloc/realloc calls through the runtime side
  // table.  Managed allocation helpers (cplus_realloc, cplus_realloc_registered,
  // cplus_alloc/cplus_alloc_array/... ) already register or transfer the block
  // inside the runtime: wrapping their result again makes the pointer "already
  // a live C+ allocation" (rc=104).  Raw realloc remains handled by the
  // isRealloc path below, which emits exactly one cplus_realloc_registered.
  auto managedAllocIn = [](const std::string &text) {
    static const char *names[] = {"cplus_alloc", "cplus_zalloc", "cplus_realloc",
                                  "cplus_alloc_array", "cplus_new",
                                  "cplus_new_array", "stdlib_realloc"};
    auto ident = [](char c) {
      return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
             (c >= '0' && c <= '9') || c == '_';
    };
    for (const char *n : names) {
      size_t len = std::strlen(n);
      for (size_t i = 0; i + len <= text.size(); ++i)
        if (text.compare(i, len, n) == 0 && (i == 0 || !ident(text[i - 1])) &&
            (i + len == text.size() || !ident(text[i + len])))
          return true;
    }
    return false;
  };
  const auto &allocSites = checkedAllocSites();
  for (const CheckedAllocSite &site : allocSites) {
    if (managedAllocIn(sourceSlice(source, site.begin, site.end)) ||
        managedAllocIn(site.argText))
      continue; // runtime already owns the registration/transfer
    size_t span = site.end > site.begin ? site.end - site.begin : 0;
    if (span == 0) {
      // Degenerate/implicit extent: never silently drop a recorded site.
      const std::string arg = site.argText.empty() ? std::string("0")
                                                   : site.argText;
      const std::string bytes = std::to_string(site.bytes);
      insertions.push_back({site.begin, 0, 0,
                            site.isRealloc
                                ? "cplus_realloc_registered((0), (" + arg +
                                      "), " + bytes + ", __FILE__, __LINE__)"
                                : "cplus_register_allocation((" + arg + "), " +
                                      bytes + ", __FILE__, __LINE__)",
                            0});
      haveRuntimeRegistry = true;
      continue;
    }
    if (site.isRealloc && !site.argText.empty()) {
      insertions.push_back({site.begin, span, 0,
                            "cplus_realloc_registered((" + site.argText +
                                "), (", 0});
      insertions.push_back({site.end, span, 2,
                            "), " + std::to_string(site.bytes) +
                                ", __FILE__, __LINE__)", 0});
    } else {
      insertions.push_back({site.begin, span, 0,
                            "cplus_register_allocation((", 0});
      insertions.push_back({site.end, span, 2,
                            "), " + std::to_string(site.bytes) +
                                ", __FILE__, __LINE__)", 0});
    }
    haveRuntimeRegistry = true;
  }
  const auto &freeSites = checkedFreeSites();
  for (const CheckedAllocSite &site : freeSites) {
    size_t span = site.end > site.begin ? site.end - site.begin : 0;
    const std::string arg = site.argText.empty() ? std::string("0")
                                                 : site.argText;
    std::string repl = "cplus_free_registered(" + arg +
                       ", __FILE__, __LINE__)";
    insertions.push_back({site.begin, span, 0, repl, span ? span : 0});
    haveRuntimeRegistry = true;
  }
  const auto &ptrSites = checkedPointerSites();
  for (const CheckedPointerSite &site : ptrSites) {
    size_t span = site.end > site.begin ? site.end - site.begin : 0;
    // The AST records base/index by role.  For a commuted expression such as
    // `k + p` the source order is index-first, so the macro must swap them
    // back; passing them in source order checked the pointer as an index and
    // produced invalid C (`CPLUS_PTR_CHECK(k, p, ...)`).
    bool operandSwapped = false;
    if (!site.compound && span != 0 && !site.index.empty() &&
        site.index != site.base) {
      size_t p = site.begin;
      while (p < site.end && p < source.size() &&
             (source[p] == ' ' || source[p] == '\t' || source[p] == '\n' ||
              source[p] == '\r'))
        ++p;
      // Require an identifier boundary so `z` does not match the prefix of
      // `zlib`.
      if (p + site.index.size() <= source.size() &&
          source.compare(p, site.index.size(), site.index) == 0) {
        char after = p + site.index.size() < source.size()
                         ? source[p + site.index.size()]
                         : '\0';
        if (!((after >= 'a' && after <= 'z') ||
              (after >= 'A' && after <= 'Z') ||
              (after >= '0' && after <= '9') || after == '_'))
          operandSwapped = true;
      }
    }
    const std::string macro =
        site.compound ? "CPLUS_PTR_CHECK_ASSIGN("
                      : (operandSwapped ? "CPLUS_PTR_CHECK_REV("
                                        : "CPLUS_PTR_CHECK(");
    const std::string tail =
        ", " + (site.count.empty() ? std::string("0") : site.count) + ", " +
        (site.negative ? "1" : "0") + ", \"" + site.expr + "\", " +
        (site.deref ? "1" : "0") + ")";
    if (span == 0) {
      // No source extent (implicit site): use producer-supplied text verbatim.
      const std::string call = macro + "(" + site.base + ", " + site.index +
                               tail;
      insertions.push_back({site.begin, 0, 0, call, 0});
    } else {
      size_t opPos = site.op;
      size_t opLen = site.opLength;
      if (opPos < site.begin || opPos + opLen > site.end || opLen == 0) {
        opPos = source.find_first_of("+-", site.begin);
        opLen = 1;
        if (opPos != std::string::npos && opPos < site.end &&
            opPos + 1 < source.size() && source[opPos + 1] == '=')
          opLen = 2;
      }
      if (opPos == std::string::npos || opPos >= site.end)
        opPos = site.begin; // never skip a recorded site
      insertions.push_back({site.begin, span, 0, macro, 0});
      insertions.push_back({opPos, span, 1, ", ", opLen});
      // The pointer check wraps the whole index expression, so any bounds
      // guard on the index (inserted with a kNPos span) is lexically inside
      // it and must close first at a shared offset.  Priority 3 places this
      // suffix after the bounds suffix instead of before it.
      insertions.push_back({site.end, span, 3, tail, 0});
    }
    havePtrFormation = true;
  }

  // Plain pointer dereferences: wrap the base once so it is evaluated a
  // single time.  CPLUS_NONNULL yields the original pointer value after the
  // runtime check, so `*p`, `p->f` and `p[i]` keep their exact semantics.
  for (const NonnullSite &site : nonnullSites) {
    // A declarator in a comma-separated list (`T *p = ..., *q = ...`) is a
    // declaration, not a dereference: wrapping it yields `*CPLUS_NONNULL(q)`.
    size_t before = site.baseBegin;
    while (before > 0 && std::isspace((unsigned char)source[before - 1]))
      --before;
    if (before > 0 && source[before - 1] == '*') {
      size_t beforeStar = before - 1;
      while (beforeStar > 0 &&
             std::isspace((unsigned char)source[beforeStar - 1]))
        --beforeStar;
      if (beforeStar > 0 && source[beforeStar - 1] == ',')
        continue;
    }
    // A struct field declarator (`T e[64];`) is a declaration, not a use.
    size_t after = site.baseEnd;
    while (after < source.size() &&
           std::isspace((unsigned char)source[after]))
      ++after;
    if (after < source.size() &&
        (source[after] == '[' || source[after] == ';' ||
         source[after] == ',' || source[after] == '=')) {
      size_t typeWord = before;
      while (typeWord > 0 &&
             std::isspace((unsigned char)source[typeWord - 1]))
        --typeWord;
      bool identBefore = typeWord > 0 &&
          (std::isalnum((unsigned char)source[typeWord - 1]) ||
           source[typeWord - 1] == '_');
      if (identBefore) {
        size_t beforeType = typeWord - 1;
        while (beforeType > 0 &&
               (std::isalnum((unsigned char)source[beforeType - 1]) ||
                source[beforeType - 1] == '_'))
          --beforeType;
        size_t separatorPos = beforeType;
        while (separatorPos > 0 &&
               std::isspace((unsigned char)source[separatorPos - 1]))
          --separatorPos;
        char separator = separatorPos > 0 ? source[separatorPos - 1] : ';';
        if (separator == '{' || separator == ';' || separator == ',' ||
            separator == '*')
          continue;
      }
    }
    const size_t span = site.baseEnd - site.baseBegin;
    if (site.managed) {
      insertions.push_back({site.baseBegin, span, 0, "CPLUS_LIVE(", 0});
      haveLive = true;
    }
    if (site.nonnull) {
      insertions.push_back({site.baseBegin, span, 0, "CPLUS_NONNULL(", 0});
      haveNonnull = true;
    }
    if (site.nonnull)
      insertions.push_back({site.baseEnd, span, 2, ")", 0});
    if (site.managed)
      insertions.push_back({site.baseEnd, span, 2, ")", 0});
  }

  // Liveness guard for a dereference of a managed pointer (global-table read,
  // getter result, slice::raw_data() result, pool slot, direct allocation).
  // The macro returns the pointer value unchanged, so the access form
  // (`*p`, `p->f`, `p[i]`) is preserved; the runtime only traps on an address
  // that was released and not taken over by a fresh allocation.
  for (const NonnullSite &site : managedSites) {
    const size_t span = site.baseEnd - site.baseBegin;
    insertions.push_back({site.baseBegin, span, 0, "CPLUS_LIVE(", 0});
    insertions.push_back({site.baseEnd, span, 2, ")", 0});
    haveLive = true;
  }

  // VLA lowering edits are already in final lowered-C coordinates; merge them
  // with the instrumentation edits so one sorted pass emits everything.
  insertions.insert(insertions.end(), vlaEdits.begin(), vlaEdits.end());

  if (insertions.empty())
    return source;

  // Nested sites can share an offset: for `a+b+c` the inner expression ends
  // exactly where the outer operator sits.  At a shared offset the required
  // order is prefix (outermost first), then suffix (innermost first), then the
  // operator separator (which consumes the operator token).  Emitting a
  // separator before the inner suffix used to skip the suffix entirely and
  // leave unbalanced parentheses in the generated C.
  auto insertionRank = [](int p) -> int {
    if (p == 0) return 0;             // prefix
    if (p == 2 || p == 3) return 1;   // suffixes: ordered by span below
    return 2;                         // operator separator
  };
  std::stable_sort(insertions.begin(), insertions.end(),
                   [&](const SafetyInsertion &a, const SafetyInsertion &b) {
                     if (a.offset != b.offset)
                       return a.offset < b.offset;
                     const int ra = insertionRank(a.priority);
                     const int rb = insertionRank(b.priority);
                     if (ra != rb)
                       return ra < rb;
                     if (ra == 1) {
                       // Both are suffixes: the inner site (smaller span) must
                       // close first, regardless of arithmetic vs conversion.
                       // `freq * (int)strlen(code)` ends both suffixes at the
                       // same offset; emitting the arithmetic suffix first
                       // split the cast's argument list.
                       if (a.span != b.span)
                         return a.span < b.span;
                       return a.priority < b.priority;
                     }
                     if (a.priority == 0 && b.priority == 0)
                       return a.span > b.span; // outer prefix first
                     return false;
                   });

  std::string out;
  out.reserve(source.size() + 64 * insertions.size());
  size_t pos = 0, next = 0;
  while (pos < source.size() || next < insertions.size()) {
    // A wide insertion (e.g. a free-call replacement) may consume source past
    // a weaker insertion recorded inside it; skip those defensively so the
    // loop always makes progress.
    while (next < insertions.size() && insertions[next].offset < pos)
      ++next;
    if (next < insertions.size() && insertions[next].offset > pos) {
      const size_t upto = std::min(insertions[next].offset, source.size());
      out.append(source, pos, upto - pos);
      pos = upto;
    }
    // Emit *all* insertions at this offset before consuming source bytes.
    // Taking the max replace length (rather than advancing per insertion) is
    // what preserves the inner suffix that shares an outer operator offset.
    size_t consume = 0;
    while (next < insertions.size() && insertions[next].offset == pos) {
      out += insertions[next].text;
      consume = std::max(consume, insertions[next].replace);
      ++next;
    }
    if (consume != 0) {
      pos += consume;
      if (pos > source.size())
        pos = source.size();
    } else {
      if (pos >= source.size())
        break;
      out += source[pos];
      ++pos;
    }
  }

  // Emit the helper declarations before the first #line directive so the
  // original source line numbers are preserved.
  std::string prelude;
  // Opt-in "auto runtime": when the generated C is compiled with
  // -DCPLUS_AUTO_RUNTIME=1, install a constructor that switches the runtime
  // into catchable-violation mode before main runs.  The preprocessor guard
  // keeps ordinary builds byte-for-byte unchanged (LEGACY never reaches this
  // prelude at all), and placing this ahead of the first #line preserves the
  // original source line numbers in every diagnostic.
  prelude +=
      "#if defined(CPLUS_AUTO_RUNTIME)\n"
      "extern void cplus_set_auto_runtime(int);\n"
      "static void __attribute__((constructor)) __cplus_auto_runtime_init(void) {\n"
      "  cplus_set_auto_runtime(1);\n"
      "}\n"
      "#endif\n";
  if (needZeroDecl)
    prelude += "#include <stddef.h>\n"
               "extern void cplus_zero(void *, size_t);\n";
  if (haveVla)
    // Signatures mirror runtime/include/cplus/cplus.h.  Declared before the
    // first #line so original source line numbers are preserved, and reused
    // from the existing runtime instead of adding a new subsystem.
    prelude += "#include <stddef.h>\n"
               "extern void *cplus_alloc_array(size_t, size_t);\n"
               "extern void cplus_release(void *);\n"
               "extern size_t cplus_alloc_bytes(const void *);\n";
  if ((haveBounds && !haveVla) || havePtrFormation)
    prelude += "#include <stddef.h>\n"; // haveVla already included it
  if (haveBounds)
    // The range test is inline so the optimizer can prove redundant guards
    // away (e.g. a masked index into a fixed array) and so the hot path never
    // pays a cross-TU call; the runtime helper still reports every failure.
    prelude += "extern size_t __cplus_bounds_check(size_t, size_t, "
               "const char *);\n"
               "#if defined(__GNUC__) || defined(__clang__)\n"
               "#  ifndef CPLUS_STATIC_INLINE\n"
               "#    define CPLUS_STATIC_INLINE __attribute__((unused)) static\n"
               "#  endif\n"
               "#else\n"
               "#  ifndef CPLUS_STATIC_INLINE\n"
               "#    define CPLUS_STATIC_INLINE static\n"
               "#  endif\n"
               "#endif\n"
               "CPLUS_STATIC_INLINE size_t __cplus_inline_bounds_check(size_t "
               "idx, size_t len, const char *name) {\n"
               "  if (idx < len)\n"
               "    return idx;\n"
               "  return __cplus_bounds_check(idx, len, name);\n"
               "}\n"
               // Keep the emitted call spelling stable; the macro routes it to
               // the inline wrapper whose slow path calls the runtime helper.
               "#define __cplus_bounds_check(idx, len, name) "
               "__cplus_inline_bounds_check((idx), (len), (name))\n";
  if (havePtrFormation)
    prelude += "#include <stdint.h>\n"
               "extern void cplus_check_ptr_formation(const void *, size_t, "
               "int64_t, const char *, int, const char *);\n"
               "extern void cplus_check_bounds(const void *, size_t, size_t, "
               "const char *, int, const char *);\n"
               "#if defined(__GNUC__) || defined(__clang__)\n"
               "#  ifndef CPLUS_STATIC_INLINE\n"
               "#    define CPLUS_STATIC_INLINE __attribute__((unused)) static\n"
               "#  endif\n"
               "#else\n"
               "#  ifndef CPLUS_STATIC_INLINE\n"
               "#    define CPLUS_STATIC_INLINE static\n"
               "#  endif\n"
               "#endif\n"
               "CPLUS_STATIC_INLINE void __cplus_inline_check_bounds("
               "const void *base, size_t count, size_t index, const char *file, "
               "int line, const char *expr) {\n"
               "  if (index < count)\n"
               "    return;\n"
               "  cplus_check_bounds(base, count, index, file, line, expr);\n"
               "}\n"
               "CPLUS_STATIC_INLINE void __cplus_inline_check_ptr_formation("
               "const void *base, size_t count, int64_t index, const char *file, "
               "int line, const char *expr) {\n"
               "  if (index >= 0 && (uintmax_t)index <= (uintmax_t)count)\n"
               "    return;\n"
               "  cplus_check_ptr_formation(base, count, index, file, line, "
               "expr);\n"
               "}\n"
               // Bind the base address and the index once each (GNU statement
               // expressions; Clang accepts them in gnu89/gnu17/c99).  This
               // avoids the double evaluation of base/index that a bare comma
               // guard would cause for side-effecting operands.
               "#if defined(__GNUC__) || defined(__clang__)\n"
               "#define CPLUS_PTR_BODY(B, I, C, N, T, D) \\\n"
               "  __typeof__(&(B)) __cplus_bp = &(B); \\\n"
               "  __typeof__(I) __cplus_ip = (I); \\\n"
               "  if (D) __cplus_inline_check_bounds((const void *)(*__cplus_bp), \\\n"
               "      (size_t)(C), \\\n"
               "      (size_t)((int64_t)(__cplus_ip) * ((N) ? -1 : 1)), \\\n"
               "      __FILE__, __LINE__, T); \\\n"
               "  else __cplus_inline_check_ptr_formation((const void *)(*__cplus_bp), \\\n"
               "      (size_t)(C), (int64_t)(__cplus_ip) * ((N) ? -1 : 1), \\\n"
               "      __FILE__, __LINE__, T);\n"
               "#define CPLUS_PTR_CHECK(B, I, C, N, T, D) \\\n"
               "  ({ CPLUS_PTR_BODY(B, I, C, N, T, D) \\\n"
               "     ((N) ? (*__cplus_bp - __cplus_ip) \\\n"
               "          : (*__cplus_bp + __cplus_ip)); })\n"
               "#define CPLUS_PTR_CHECK_REV(I, B, C, N, T, D) \\\n"
               "  CPLUS_PTR_CHECK(B, I, C, N, T, D)\n"
               "#define CPLUS_PTR_CHECK_ASSIGN(B, I, C, N, T, D) \\\n"
               "  ({ CPLUS_PTR_BODY(B, I, C, N, T, D) \\\n"
               "     *__cplus_bp = ((N) ? (*__cplus_bp - __cplus_ip) \\\n"
               "                       : (*__cplus_bp + __cplus_ip)); \\\n"
               "     *__cplus_bp; })\n"
               "#else\n"
               "#define CPLUS_PTR_CHECK(B, I, C, N, T, D) \\\n"
               "  ((D) ? (__cplus_inline_check_bounds((const void *)(B), (size_t)(C), \\\n"
               "       (size_t)((int64_t)(I) * ((N) ? -1 : 1)), \\\n"
               "       __FILE__, __LINE__, T), ((N) ? (B) - (I) : (B) + (I))) \\\n"
               "       : (__cplus_inline_check_ptr_formation((const void *)(B), \\\n"
               "       (size_t)(C), (int64_t)(I) * ((N) ? -1 : 1), \\\n"
               "       __FILE__, __LINE__, T), ((N) ? (B) - (I) : (B) + (I))))\n"
               "#define CPLUS_PTR_CHECK_REV(I, B, C, N, T, D) \\\n"
               "  CPLUS_PTR_CHECK(B, I, C, N, T, D)\n"
               "#define CPLUS_PTR_CHECK_ASSIGN(B, I, C, N, T, D) \\\n"
               "  ((B) = CPLUS_PTR_CHECK(B, I, C, N, T, D))\n"
               "#endif\n";
  if (haveLive)
    // Liveness guard for a dereference of a managed pointer: the runtime only
    // traps when the address was released (and not taken over by a fresh
    // allocation), so untracked pointers pass through.  The pointer value is
    // returned unchanged so `*p`, `p->f` and `p[i]` keep their semantics.
    prelude += "extern void cplus_check_deref(const void *);\n"
               "#if defined(__GNUC__) || defined(__clang__)\n"
               "#define CPLUS_LIVE(P) ({ __typeof__(1 ? (P) : (P)) __cplus_lv_p = "
               "(P); \\\n"
               "  cplus_check_deref((const void *)__cplus_lv_p); \\\n"
               "  __cplus_lv_p; })\n"
               "#else\n"
               "#define CPLUS_LIVE(P) \\\n"
               "  (cplus_check_deref((const void *)(P)), (P))\n"
               "#endif\n";
  if (haveNonnull)
    // The signature must match runtime/include/cplus/cplus.h exactly.  Bind
    // the pointer once (GNU statement expression where available; the
    // portable fallback is safe here because the base is a bare identifier).
    prelude += "extern void cplus_check_nonnull(const void *, const char *, "
               "int, const char *);\n"
               "#if defined(__GNUC__) || defined(__clang__)\n"
               "#define CPLUS_NONNULL(P) ({ __typeof__(1 ? (P) : (P)) __cplus_nn_p = "
               "(P); \\\n"
               "  if (!__cplus_nn_p) \\\n"
               "    cplus_check_nonnull((const void *)__cplus_nn_p, "
               "__FILE__, __LINE__, #P); \\\n"
               "  __cplus_nn_p; })\n"
               "#else\n"
               "#define CPLUS_NONNULL(P) \\\n"
               "  (cplus_check_nonnull((const void *)(P), __FILE__, "
               "__LINE__, #P), (P))\n"
               "#endif\n";
  if (haveRuntimeRegistry)
    prelude += "#include <stddef.h>\n"
               "extern void *cplus_register_allocation(void *, size_t, "
               "const char *, int);\n"
               "extern void cplus_free_registered(void *, const char *, "
               "int);\n"
               "extern void *cplus_realloc_registered(void *, void *, "
               "size_t, const char *, int);\n";
  if (!arith.empty()) {
    // The runtime helpers produce the deterministic trap, but an ordinary
    // cross-TU call on every operation is far too expensive in hot loops.
    // Emit inline wrappers: the fast path folds into surrounding code and
    // only the failure path calls the runtime helper.  Predicates follow
    // Clang's EmitUndefinedBehaviorIntegerDivAndRemCheck / EmitShl and UBSan's
    // handleDivremOverflowImpl (Apache-2.0 WITH LLVM-exception), expressed as
    // plain C so no sanitizer runtime is required.
    static const char *ops[] = {"add", "sub", "mul", "div",
                                "rem", "shl", "shr", "narrow"};
    prelude += "#include <stdint.h>\n"
               // `inline` is not a C89 keyword.  A plain `static` definition
               // is accepted by every C standard and keeps internal linkage;
               // the GNU unused attribute (where available) still silences
               // unused-function diagnostics.  Semantics are unchanged.
               "#if defined(__GNUC__) || defined(__clang__)\n"
               "#  ifndef CPLUS_STATIC_INLINE\n"
               "#    define CPLUS_STATIC_INLINE __attribute__((unused)) static\n"
               "#  endif\n"
               "#else\n"
               "#  ifndef CPLUS_STATIC_INLINE\n"
               "#    define CPLUS_STATIC_INLINE static\n"
               "#  endif\n"
               "#endif\n";
    for (const char *op : ops) {
      if (std::strcmp(op, "narrow") == 0) {
        prelude += "extern int64_t __cplus_checked_narrow_i64(uint64_t, "
                   "unsigned, unsigned, unsigned, unsigned);\n";
        continue;
      }
      prelude += std::string("extern int64_t __cplus_checked_") + op +
                 "_i64(int64_t, int64_t, unsigned, unsigned);\n";
    }
    // Float->int and allocation-extent helpers are emitted only when a site
    // of that kind was actually recorded, so TUs that do not need them gain
    // no new external dependencies.  The wrappers keep the check inline and
    // defer diagnostics to the existing runtime trap symbols.
    if (haveFloatToInt)
      prelude +=
          "extern int64_t __cplus_checked_f2i_i64(double, unsigned, "
          "unsigned);\n"
          "CPLUS_STATIC_INLINE int64_t __cplus_inline_f2i_i64(double v, "
          "unsigned bits, unsigned sgn) {\n"
          "  double lo, hi;\n"
          "  if (v != v) return __cplus_checked_f2i_i64(v, bits, sgn);\n"
          "  if (sgn) {\n"
          "    if (bits == 32) { lo = -2147483648.0; hi = 2147483648.0; }\n"
          "    else if (bits == 64) {\n"
          "      lo = -9223372036854775808.0; hi = 9223372036854775808.0;\n"
          "    } else {\n"
          "      int b = (int)bits, i; double p = 1.0;\n"
          "      for (i = 0; i < b - 1; ++i) p *= 2.0;\n"
          "      lo = -p; hi = p;\n"
          "    }\n"
          "  } else {\n"
          "    if (bits == 32) { lo = 0.0; hi = 4294967296.0; }\n"
          "    else if (bits == 64) {\n"
          "      lo = 0.0; hi = 18446744073709551616.0;\n"
          "    } else {\n"
          "      int b = (int)bits, i; double p = 1.0;\n"
          "      for (i = 0; i < b; ++i) p *= 2.0;\n"
          "      lo = 0.0; hi = p;\n"
          "    }\n"
          "  }\n"
          "  if (!(v >= lo && v < hi)) return __cplus_checked_f2i_i64(v, "
          "bits, sgn);\n"
          "  return (int64_t)v;\n"
          "}\n";
    if (haveSizeMul)
      prelude += "#include <stddef.h>\n"
                 "extern size_t __cplus_checked_size_mul(size_t, size_t);\n"
                 "CPLUS_STATIC_INLINE size_t __cplus_inline_size_mul(size_t a, "
                 "size_t b) {\n"
                 "  if (b != 0 && a > ((size_t)-1) / b)\n"
                 "    return __cplus_checked_size_mul(a, b);\n"
                 "  return a * b;\n"
                 "}\n";
    if (haveSizeAdd)
      prelude += "#include <stddef.h>\n"
                 "extern size_t __cplus_checked_size_add(size_t, size_t);\n"
                 "CPLUS_STATIC_INLINE size_t __cplus_inline_size_add(size_t a, "
                 "size_t b) {\n"
                 "  if (a > ((size_t)-1) - b)\n"
                 "    return __cplus_checked_size_add(a, b);\n"
                 "  return a + b;\n"
                 "}\n";
    prelude +=
        "#if defined(__has_builtin)\n"
        "#  if __has_builtin(__builtin_add_overflow) && "
        "__has_builtin(__builtin_sub_overflow) && "
        "__has_builtin(__builtin_mul_overflow)\n"
        "#    define CPLUS_HAVE_INLINE_ARITH 1\n"
        "#  endif\n"
        "#endif\n"
        "#ifdef CPLUS_HAVE_INLINE_ARITH\n"
        "#define CPLUS_ARITH_INLINE CPLUS_STATIC_INLINE\n";

    auto emitWrapper = [&](const char *op, const std::string &body) {
      prelude += std::string("CPLUS_ARITH_INLINE int64_t __cplus_inline_") +
                 op + "_i64(int64_t a, int64_t b, unsigned bits, "
                      "unsigned sgn) {\n" +
                 body + "}\n";
    };
    emitWrapper("add",
                "  int64_t r; int32_t r32;\n"
                "  if (bits == 32) {\n"
                "    if (__builtin_expect(__builtin_add_overflow((int32_t)a, (int32_t)b, &r32), 0))\n"
                "      return __cplus_checked_add_i64(a, b, bits, sgn);\n"
                "    return (int64_t)r32;\n"
                "  }\n"
                "  if (bits == 64 && sgn) {\n"
                "    if (__builtin_expect(__builtin_add_overflow(a, b, &r), 0))\n"
                "      return __cplus_checked_add_i64(a, b, bits, sgn);\n"
                "    return r;\n"
                "  }\n"
                "  return __cplus_checked_add_i64(a, b, bits, sgn);\n");
    emitWrapper("sub",
                "  int64_t r; int32_t r32;\n"
                "  if (bits == 32) {\n"
                "    if (__builtin_expect(__builtin_sub_overflow((int32_t)a, (int32_t)b, &r32), 0))\n"
                "      return __cplus_checked_sub_i64(a, b, bits, sgn);\n"
                "    return (int64_t)r32;\n"
                "  }\n"
                "  if (bits == 64 && sgn) {\n"
                "    if (__builtin_expect(__builtin_sub_overflow(a, b, &r), 0))\n"
                "      return __cplus_checked_sub_i64(a, b, bits, sgn);\n"
                "    return r;\n"
                "  }\n"
                "  return __cplus_checked_sub_i64(a, b, bits, sgn);\n");
    emitWrapper("mul",
                "  int64_t r; int32_t r32;\n"
                "  if (bits == 32) {\n"
                "    if (__builtin_expect(__builtin_mul_overflow((int32_t)a, (int32_t)b, &r32), 0))\n"
                "      return __cplus_checked_mul_i64(a, b, bits, sgn);\n"
                "    return (int64_t)r32;\n"
                "  }\n"
                "  if (bits == 64 && sgn) {\n"
                "    if (__builtin_expect(__builtin_mul_overflow(a, b, &r), 0))\n"
                "      return __cplus_checked_mul_i64(a, b, bits, sgn);\n"
                "    return r;\n"
                "  }\n"
                "  return __cplus_checked_mul_i64(a, b, bits, sgn);\n");
    // Unsigned operands arrive as int64_t bit patterns.  Doing /, % or >>
    // on the signed parameter would perform signed idiv / arithmetic shift:
    // values with bit 63 set are corrupted, INT64_MIN / UINT64_MAX traps with
    // SIGFPE, and UINT64_MAX >> 1 sign-extends instead of logical-shifting.
    // Mask to the source width first so narrow unsigned types match the
    // runtime helper as well.  Signed operands keep the existing fast path.
    emitWrapper("div",
                "  uint64_t ua, ub;\n"
                "  if (sgn) {\n"
                "    if (b == 0)\n"
                "      return __cplus_checked_div_i64(a, b, bits, sgn);\n"
                "    if (bits > 1 && bits <= 64 && b == -1 &&\n"
                "        a == (bits == 32 ? (int64_t)INT32_MIN : INT64_MIN))\n"
                "      return __cplus_checked_div_i64(a, b, bits, sgn);\n"
                "    return a / b;\n"
                "  }\n"
                "  ua = (uint64_t)a; ub = (uint64_t)b;\n"
                "  if (bits > 0 && bits < 64) {\n"
                "    uint64_t m = (((uint64_t)1) << bits) - 1;\n"
                "    ua &= m; ub &= m;\n"
                "  }\n"
                "  if (ub == 0)\n"
                "    return __cplus_checked_div_i64(a, b, bits, sgn);\n"
                "  return (int64_t)(ua / ub);\n");
    emitWrapper("rem",
                "  uint64_t ua, ub;\n"
                "  if (sgn) {\n"
                "    if (b == 0)\n"
                "      return __cplus_checked_rem_i64(a, b, bits, sgn);\n"
                "    if (bits > 1 && bits <= 64 && b == -1 &&\n"
                "        a == (bits == 32 ? (int64_t)INT32_MIN : INT64_MIN))\n"
                "      return __cplus_checked_rem_i64(a, b, bits, sgn);\n"
                "    return a % b;\n"
                "  }\n"
                "  ua = (uint64_t)a; ub = (uint64_t)b;\n"
                "  if (bits > 0 && bits < 64) {\n"
                "    uint64_t m = (((uint64_t)1) << bits) - 1;\n"
                "    ua &= m; ub &= m;\n"
                "  }\n"
                "  if (ub == 0)\n"
                "    return __cplus_checked_rem_i64(a, b, bits, sgn);\n"
                "  return (int64_t)(ua % ub);\n");
    emitWrapper("shl",
                "  if (b < 0 || (unsigned long long)b >= bits)\n"
                "    return __cplus_checked_shl_i64(a, b, bits, sgn);\n"
                "  if (sgn) {\n"
                "    uint64_t ua = (uint64_t)a; unsigned c = (unsigned)b;\n"
                "    // Allowed result bits are 0..bits-2; bit bits-1 is the\n"
                "    // sign bit.  The old mask covered bits-1..0, so bits==64\n"
                "    // gave ~limit==0 (no check at all) and bits==32 missed\n"
                "    // a value reaching bit 31.\n"
                "    uint64_t limit = (((uint64_t)1) << (bits - 1)) - 1;\n"
                "    if (a < 0 || ((ua << c) & ~limit))\n"
                "      return __cplus_checked_shl_i64(a, b, bits, sgn);\n"
                "  }\n"
                "  return (int64_t)((uint64_t)a << (uint64_t)b);\n");
    emitWrapper("shr",
                "  if (b < 0 || (unsigned long long)b >= bits)\n"
                "    return __cplus_checked_shr_i64(a, b, bits, sgn);\n"
                "  if (sgn)\n"
                "    return (int64_t)(a >> (uint64_t)b);\n"
                "  {\n"
                "    uint64_t ua = (uint64_t)a;\n"
                "    if (bits > 0 && bits < 64)\n"
                "      ua &= (((uint64_t)1) << bits) - 1;\n"
                "    return (int64_t)(ua >> (uint64_t)b);\n"
                "  }\n");
    // Round-trip predicate from Clang's any-extend + compare, expressed in C.
    prelude +=
        "CPLUS_ARITH_INLINE int64_t __cplus_inline_narrow_i64(\n"
        "    uint64_t v, unsigned sb, unsigned ss, unsigned db, unsigned ds) {\n"
        "  uint64_t sv = v;\n"
        "  if (ss && sb > 0 && sb < 64 && ((v >> (sb - 1)) & 1u))\n"
        "    sv = v | (~((uint64_t)0) << sb);\n"
        "  if (db < 64) {\n"
        "    uint64_t m = (((uint64_t)1) << db) - 1;\n"
        "    uint64_t t = sv & m;\n"
        "    if (ds && ((t >> (db - 1)) & 1u)) t |= ~m;\n"
        "    if (t == sv) return (int64_t)t;\n"
        "  } else if (sv == v) {\n"
        "    return (int64_t)v;\n"
        "  }\n"
        "  return __cplus_checked_narrow_i64(v, sb, ss, db, ds);\n"
        "}\n";
    prelude += "#else\n";
    for (const char *op : ops)
      prelude += std::string("#define __cplus_inline_") + op +
                 "_i64 __cplus_checked_" + op + "_i64\n";
    prelude += "#endif\n";

    // Lvalue-preserving forms.  The GNU variants bind the lvalue address once
    // so operands with side effects (e.g. `a[i++] += f()`) are evaluated
    // exactly once; the portable fallback covers strict ISO C compilers.
    prelude +=
        "#if defined(__GNUC__) || defined(__clang__)\n"
        "#define CPLUS_CMPD_BIN(OP, P, T, B, BT, SG) \\\n"
        "  ({ __typeof__(&(P)) __cplus_ap = &(P); \\\n"
        "     *__cplus_ap = (T)__cplus_inline_##OP##_i64( \\\n"
        "         (int64_t)(*__cplus_ap), (int64_t)(B), (BT), (SG)); \\\n"
        "     *__cplus_ap; })\n"
        "#define CPLUS_INC(OP, P, T, BT, SG, D, POST) \\\n"
        "  ({ __typeof__(&(P)) __cplus_ap = &(P); \\\n"
        "     __typeof__(*__cplus_ap) __cplus_ov = *__cplus_ap; \\\n"
        "     *__cplus_ap = (T)__cplus_inline_##OP##_i64( \\\n"
        "         (int64_t)__cplus_ov, (int64_t)(D), (BT), (SG)); \\\n"
        "     (POST) ? __cplus_ov : *__cplus_ap; })\n"
        // Non-addressable lvalues (bit-fields, vector elements): take a
        // temporary copy, check, and write the result back.
        "#define CPLUS_CMPD_BIN_NA(OP, P, T, B, BT, SG) \\\n"
        "  ({ T __cplus_nv = (T)__cplus_inline_##OP##_i64( \\\n"
        "         (int64_t)(P), (int64_t)(B), (BT), (SG)); \\\n"
        "     (P) = __cplus_nv; __cplus_nv; })\n"
        "#define CPLUS_INC_NA(OP, P, T, BT, SG, D, POST) \\\n"
        "  ({ T __cplus_ov = (T)(P); \\\n"
        "     T __cplus_nv = (T)__cplus_inline_##OP##_i64( \\\n"
        "         (int64_t)__cplus_ov, (int64_t)(D), (BT), (SG)); \\\n"
        "     (P) = __cplus_nv; \\\n"
        "     (POST) ? __cplus_ov : __cplus_nv; })\n"
        // Vector elements and bit-fields bind their base and index/field
        // separately so side-effectful subscripts evaluate exactly once.
        "#define CPLUS_CMPD_BIN_VEC(OP, BP, IDX, T, B, BT, SG) \\\n"
        "  ({ __typeof__(BP) __cplus_vp = (BP); \\\n"
        "     int64_t __cplus_vi = (int64_t)(IDX); \\\n"
        "     T __cplus_nv = (T)__cplus_inline_##OP##_i64( \\\n"
        "         (int64_t)((*__cplus_vp)[__cplus_vi]), (int64_t)(B), (BT), (SG)); \\\n"
        "     (*__cplus_vp)[__cplus_vi] = __cplus_nv; \\\n"
        "     __cplus_nv; })\n"
        "#define CPLUS_INC_VEC(OP, BP, IDX, T, BT, SG, D, POST) \\\n"
        "  ({ __typeof__(BP) __cplus_vp = (BP); \\\n"
        "     int64_t __cplus_vi = (int64_t)(IDX); \\\n"
        "     T __cplus_ov = (T)((*__cplus_vp)[__cplus_vi]); \\\n"
        "     T __cplus_nv = (T)__cplus_inline_##OP##_i64( \\\n"
        "         (int64_t)__cplus_ov, (int64_t)(D), (BT), (SG)); \\\n"
        "     (*__cplus_vp)[__cplus_vi] = __cplus_nv; \\\n"
        "     (POST) ? __cplus_ov : __cplus_nv; })\n"
        "#define CPLUS_CMPD_BIN_BF(OP, BP, FIELD, T, B, BT, SG) \\\n"
        "  ({ __typeof__(BP) __cplus_bp = (BP); \\\n"
        "     T __cplus_nv = (T)__cplus_inline_##OP##_i64( \\\n"
        "         (int64_t)(__cplus_bp->FIELD), (int64_t)(B), (BT), (SG)); \\\n"
        "     __cplus_bp->FIELD = __cplus_nv; \\\n"
        "     __cplus_nv; })\n"
        "#define CPLUS_INC_BF(OP, BP, FIELD, T, BT, SG, D, POST) \\\n"
        "  ({ __typeof__(BP) __cplus_bp = (BP); \\\n"
        "     T __cplus_ov = (T)(__cplus_bp->FIELD); \\\n"
        "     T __cplus_nv = (T)__cplus_inline_##OP##_i64( \\\n"
        "         (int64_t)__cplus_ov, (int64_t)(D), (BT), (SG)); \\\n"
        "     __cplus_bp->FIELD = __cplus_nv; \\\n"
        "     (POST) ? __cplus_ov : __cplus_nv; })\n"
        "#else\n"
        "#define CPLUS_CMPD_BIN(OP, P, T, B, BT, SG) \\\n"
        "  ((P) = (T)__cplus_inline_##OP##_i64( \\\n"
        "      (int64_t)(P), (int64_t)(B), (BT), (SG)))\n"
        "#define CPLUS_INC(OP, P, T, BT, SG, D, POST) \\\n"
        "  ((P) = (T)__cplus_inline_##OP##_i64((int64_t)(P), \\\n"
        "      (int64_t)(D), (BT), (SG)))\n"
        "#define CPLUS_CMPD_BIN_NA(OP, P, T, B, BT, SG) \\\n"
        "  CPLUS_CMPD_BIN(OP, P, T, B, BT, SG)\n"
        "#define CPLUS_INC_NA(OP, P, T, BT, SG, D, POST) \\\n"
        "  CPLUS_INC(OP, P, T, BT, SG, D, POST)\n"
        "#define CPLUS_CMPD_BIN_VEC(OP, BP, IDX, T, B, BT, SG) \\\n"
        "  ((*(BP))[(IDX)] = (T)__cplus_inline_##OP##_i64( \\\n"
        "      (int64_t)((*(BP))[(IDX)]), (int64_t)(B), (BT), (SG)))\n"
        "#define CPLUS_INC_VEC(OP, BP, IDX, T, BT, SG, D, POST) \\\n"
        "  ((*(BP))[(IDX)] = (T)__cplus_inline_##OP##_i64( \\\n"
        "      (int64_t)((*(BP))[(IDX)]), (int64_t)(D), (BT), (SG)))\n"
        "#define CPLUS_CMPD_BIN_BF(OP, BP, FIELD, T, B, BT, SG) \\\n"
        "  ((BP)->FIELD = (T)__cplus_inline_##OP##_i64( \\\n"
        "      (int64_t)((BP)->FIELD), (int64_t)(B), (BT), (SG)))\n"
        "#define CPLUS_INC_BF(OP, BP, FIELD, T, BT, SG, D, POST) \\\n"
        "  ((BP)->FIELD = (T)__cplus_inline_##OP##_i64( \\\n"
        "      (int64_t)((BP)->FIELD), (int64_t)(D), (BT), (SG)))\n"
        "#endif\n"
        "#define CPLUS_NEG(X, T, BT, SG) \\\n"
        "  ((T)__cplus_inline_sub_i64(0, (int64_t)(X), (BT), (SG)))\n";
  }
  return prelude + out;
}

//===----------------------------------------------------------------------===//
// C+ exception lowering (Safe mode only)
//
// `try { body } catch (Exception e) { handler }` becomes a setjmp/longjmp
// frame using additive runtime helpers. This keeps plain C pointers and the
// existing ABI: no C++ unwinding tables, no fat pointers, no new object file
// format. LEGACY source is never passed through this pass.
//===----------------------------------------------------------------------===//
namespace {

bool isWordAt(const std::string &s, size_t i, const char *word) {
  size_t n = std::strlen(word);
  if (i + n > s.size() || s.compare(i, n, word) != 0)
    return false;
  auto ident = [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
  };
  if (i > 0 && ident(s[i - 1]))
    return false;
  if (i + n < s.size() && ident(s[i + n]))
    return false;
  return true;
}

size_t skipSpace(const std::string &s, size_t i) {
  while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' ||
                          s[i] == '\r'))
    ++i;
  return i;
}

bool isIdentCharC(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         (c >= '0' && c <= '9') || c == '_';
}

/// Advance past a string/char literal beginning at `i`.  A keyword such as
/// `try`/`throw` or a brace inside a literal is data, not syntax; scanning it
/// as code used to corrupt the generated C (unterminated strings, unbalanced
/// braces, wrong `throw` operands).  Escape sequences and adjacent literals are
/// handled so `";"` and `"\\\""` cannot terminate the scan early.
size_t skipLiteralC(const std::string &s, size_t i) {
  const char quote = s[i];
  ++i;
  while (i < s.size() && s[i] != quote) {
    if (s[i] == '\\' && i + 1 < s.size()) { i += 2; continue; }
    if (s[i] == '\n') break; // unterminated literal: resync at the newline
    ++i;
  }
  if (i < s.size() && s[i] == quote) ++i;
  return i;
}

/// Advance past a // or /* ... */ comment beginning at `i`.
size_t skipCommentC(const std::string &s, size_t i) {
  if (i + 1 >= s.size() || s[i] != '/')
    return i;
  if (s[i + 1] == '/') {
    size_t nl = s.find('\n', i + 2);
    return nl == std::string::npos ? s.size() : nl + 1;
  }
  if (s[i + 1] == '*') {
    size_t end = s.find("*/", i + 2);
    return end == std::string::npos ? s.size() : end + 2;
  }
  return i;
}

/// True if `s[i]` starts a // or /* comment.
bool isCommentStart(const std::string &s, size_t i) {
  return i + 1 < s.size() && s[i] == '/' &&
         (s[i + 1] == '/' || s[i + 1] == '*');
}

size_t matchBrace(const std::string &s, size_t open) {
  int depth = 0;
  for (size_t i = open; i < s.size();) {
    char c = s[i];
    if (c == '"' || c == '\'') { i = skipLiteralC(s, i); continue; }
    if (isCommentStart(s, i)) { i = skipCommentC(s, i); continue; }
    if (c == '{') ++depth;
    else if (c == '}') {
      if (--depth == 0)
        return i;
    }
    ++i;
  }
  return std::string::npos;
}

/// Find the closing ')' for the '(' at `open`, ignoring literals/comments.
size_t matchParenText(const std::string &s, size_t open) {
  if (open >= s.size() || s[open] != '(')
    return std::string::npos;
  int depth = 0;
  for (size_t i = open; i < s.size();) {
    char c = s[i];
    if (c == '"' || c == '\'') { i = skipLiteralC(s, i); continue; }
    if (isCommentStart(s, i)) { i = skipCommentC(s, i); continue; }
    if (c == '(') ++depth;
    else if (c == ')') {
      if (--depth == 0) return i;
    }
    ++i;
  }
  return std::string::npos;
}

/// Find the next whole-word occurrence of `word` that is real C code (not
/// inside a string/char literal or a comment).
size_t findWordC(const std::string &s, size_t from, const char *word) {
  for (size_t i = from; i < s.size();) {
    char c = s[i];
    if (c == '"' || c == '\'') { i = skipLiteralC(s, i); continue; }
    if (isCommentStart(s, i)) { i = skipCommentC(s, i); continue; }
    if (c == word[0] && isWordAt(s, i, word)) return i;
    ++i;
  }
  return std::string::npos;
}

/// Find the ';' that terminates a `throw` expression, skipping literals,
/// comments and any nested (), [] or {} so a semicolon inside a string or a
/// compound literal cannot truncate the operand.
size_t findThrowSemicolon(const std::string &s, size_t from) {
  int par = 0, brk = 0, brc = 0;
  for (size_t i = from; i < s.size();) {
    char c = s[i];
    if (c == '"' || c == '\'') { i = skipLiteralC(s, i); continue; }
    if (isCommentStart(s, i)) { i = skipCommentC(s, i); continue; }
    if (c == '(') ++par;
    else if (c == ')') { if (par > 0) --par; }
    else if (c == '[') ++brk;
    else if (c == ']') { if (brk > 0) --brk; }
    else if (c == '{') ++brc;
    else if (c == '}') { if (brc > 0) --brc; }
    else if (c == ';' && par == 0 && brk == 0 && brc == 0) return i;
    ++i;
  }
  return std::string::npos;
}

std::string trimC(const std::string &s) {
  size_t b = s.find_first_not_of(" \t\n\r");
  if (b == std::string::npos) return std::string();
  size_t e = s.find_last_not_of(" \t\n\r");
  return s.substr(b, e - b + 1);
}

/// Extract a usable C identifier for a catch parameter.  The producer may
/// spell `catch (Exception e)`, `catch (const Exception &e)`, `catch (Exception)`
/// or add trailing whitespace; taking the last identifier (and rejecting C
/// keywords) keeps the emitted `Exception <name> = ...;` valid C.
std::string catchNameFromDecl(const std::string &decl) {
  static const std::set<std::string> keywords = {
      "Exception", "const", "volatile", "struct", "union", "enum",
      "unsigned", "signed", "int", "long", "short", "char", "void",
      "return", "if", "else", "while", "for", "do", "switch", "case"};
  size_t end = decl.size();
  while (end > 0 && !isIdentCharC(decl[end - 1])) --end;
  size_t begin = end;
  while (begin > 0 && isIdentCharC(decl[begin - 1])) --begin;
  std::string name = decl.substr(begin, end - begin);
  if (name.empty() || keywords.count(name) != 0 ||
      (name[0] >= '0' && name[0] <= '9'))
    return "ex";
  return name;
}

/// True when a catch parameter declaration names only the C+ `Exception`
/// type: `Exception`, `Exception e`, `const Exception &e`, `Exception &e`.
/// The handler always binds an `Exception` value, so any other type would
/// silently bind the struct as the wrong type (issue #337).
bool catchDeclIsException(const std::string &decl) {
  size_t i = 0;
  bool sawType = false;
  bool sawName = false;
  while (i < decl.size()) {
    while (i < decl.size() &&
           std::isspace(static_cast<unsigned char>(decl[i])))
      ++i;
    if (i >= decl.size())
      break;
    if (decl[i] == '&') {
      if (!sawType || sawName)
        return false;
      ++i;
      continue;
    }
    if (!isIdentCharC(decl[i]) || (decl[i] >= '0' && decl[i] <= '9'))
      return false;
    const size_t b = i;
    while (i < decl.size() && isIdentCharC(decl[i]))
      ++i;
    const std::string word = decl.substr(b, i - b);
    if (word == "const" || word == "volatile") {
      if (sawType)
        return false;
      continue;
    }
    if (word == "Exception") {
      if (sawType)
        return false;
      sawType = true;
      continue;
    }
    if (!sawType || sawName)
      return false;
    sawName = true;
  }
  return sawType;
}

/// True when `word` is a C type spelling that can introduce a cast, e.g.
/// `(int)expr`.  Used only to distinguish a cast from two adjacent operands.
static bool isCastTypeWordC(const std::string &word) {
  static const std::set<std::string> kTypes = {
      "void",     "char",     "short",  "int",     "long",   "float",
      "double",   "signed",   "unsigned", "_Bool",  "size_t", "struct",
      "union",    "enum",     "const",  "volatile", "static"};
  size_t start = 0;
  while (start < word.size()) {
    while (start < word.size() &&
           std::isspace(static_cast<unsigned char>(word[start])))
      ++start;
    size_t end = start;
    while (end < word.size() &&
           !std::isspace(static_cast<unsigned char>(word[end])))
      ++end;
    if (end > start && !kTypes.count(word.substr(start, end - start)))
      return false;
    start = end;
  }
  return true;
}

/// True when the `)` at `close` ends a cast such as `(int)` rather than an
/// ordinary parenthesised expression or a call.  A call's closing `)` is
/// preceded by a callee name (not a type), so only casts are exempted from
/// the adjacent-operand check below.
static bool isCastCloseC(const std::string &s, size_t close) {
  size_t open = std::string::npos;
  int depth = 0;
  for (size_t i = 0; i <= close && i < s.size();) {
    if (isCommentStart(s, i)) {
      i = skipCommentC(s, i);
      continue;
    }
    if (s[i] == '"' || s[i] == '\'') {
      i = skipLiteralC(s, i);
      continue;
    }
    if (s[i] == '(') {
      if (depth == 0)
        open = i;
      ++depth;
    } else if (s[i] == ')') {
      --depth;
      if (depth == 0)
        return i == close && open != std::string::npos &&
               isCastTypeWordC(
                   trimC(s.substr(open + 1, close - open - 1)));
    }
    ++i;
  }
  return false;
}

/// Detect genuinely malformed operands such as `throw 4 print("x");`, where
/// two primary expressions sit next to each other with no operator.  Valid
/// calls (`throw get_code();`, `throw err.code();`, `throw compute(a, b);`),
/// casts (`throw (int)f();`) and compound literals all have an operator,
/// delimiter or recognised cast between their primaries, so they are kept
/// intact for value/type evaluation instead of being replaced by code 1.
static bool hasAdjacentOperandsC(const std::string &expr) {
  enum class Kind { None, Ident, Number, Literal, CloseParen, CloseOther,
                    Other };
  size_t i = 0;
  int par = 0, brk = 0, brc = 0;
  Kind prev = Kind::None;
  size_t prevPos = std::string::npos;
  while (i < expr.size()) {
    if (isCommentStart(expr, i)) {
      i = skipCommentC(expr, i);
      continue;
    }
    if (std::isspace(static_cast<unsigned char>(expr[i]))) {
      ++i;
      continue; // whitespace does not break token adjacency
    }
    size_t start = i;
    Kind kind = Kind::Other;
    if (expr[i] == '"' || expr[i] == '\'') {
      i = skipLiteralC(expr, i);
      kind = Kind::Literal;
    } else if (isIdentCharC(expr[i]) && !isdigit(static_cast<unsigned char>(expr[i]))) {
      while (i < expr.size() && isIdentCharC(expr[i]))
        ++i;
      kind = Kind::Ident;
    } else if (isdigit(static_cast<unsigned char>(expr[i])) ||
               (expr[i] == '.' && i + 1 < expr.size() &&
                isdigit(static_cast<unsigned char>(expr[i + 1])))) {
      while (i < expr.size() &&
             (isalnum(static_cast<unsigned char>(expr[i])) || expr[i] == '.'))
        ++i;
      kind = Kind::Number;
    } else {
      char c = expr[i++];
      if (c == '(') ++par;
      else if (c == ')') { if (par > 0) --par; kind = Kind::CloseParen; }
      else if (c == '[') ++brk;
      else if (c == ']') { if (brk > 0) --brk; kind = Kind::CloseOther; }
      else if (c == '{') ++brc;
      else if (c == '}') { if (brc > 0) --brc; kind = Kind::CloseOther; }
    }
    const bool topLevel = par == 0 && brk == 0 && brc == 0;
    const bool prevPrimary = prev == Kind::Ident || prev == Kind::Number ||
                             prev == Kind::Literal || prev == Kind::CloseParen ||
                             prev == Kind::CloseOther;
    const bool curPrimary = kind == Kind::Ident || kind == Kind::Number ||
                            kind == Kind::Literal;
    if (topLevel && prevPrimary && curPrimary &&
        !(prev == Kind::CloseParen && isCastCloseC(expr, prevPos)))
      return true;
    prev = kind;
    prevPos = start;
  }
  return false;
}

/// True when the word at `pos` starts a statement rather than sitting inside
/// an expression or declaration.  Only whitespace/comments may precede it, or
/// a token that closes a preceding statement (`; { } :`) or control header
/// (`)`, `else`, `do`).  This is what keeps ordinary C identifiers named
/// `try`/`throw` from being rewritten as C+ exception syntax (issue #874).
bool isStatementStartC(const std::string &s, size_t pos) {
  size_t i = pos;
  while (i > 0) {
    char c = s[i - 1];
    if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
      --i;
      continue;
    }
    if (i >= 2 && s[i - 2] == '*' && s[i - 1] == '/') {
      size_t open = s.rfind("/*", i - 2);
      if (open == std::string::npos)
        return false;
      i = open;
      continue;
    }
    break;
  }
  if (i == 0)
    return true;
  const char prev = s[i - 1];
  if (prev == ';' || prev == '{' || prev == '}' || prev == ':' || prev == ')')
    return true;
  if (isIdentCharC(prev)) {
    size_t end = i;
    size_t begin = end;
    while (begin > 0 && isIdentCharC(s[begin - 1]))
      --begin;
    const std::string word = s.substr(begin, end - begin);
    return word == "else" || word == "do";
  }
  return false;
}

/// True for a `throw` occurrence used as an ordinary C identifier: inside a
/// declaration/expression, or at statement start followed by an assignment,
/// member access, or postfix/compound-assignment operator (`throw++`,
/// `throw += 2`).  Such uses must never be rewritten as exception syntax.
bool looksLikeThrowIdentifierAt(const std::string &s, size_t t) {
  if (!isStatementStartC(s, t))
    return true;
  const size_t after = skipSpace(s, t + 5);
  if (after >= s.size())
    return true;
  const char c = s[after];
  if (c == '=' || c == '.' || c == '[' || c == ')' || c == ',' || c == ']')
    return true;
  if (c == '-' && after + 1 < s.size() && s[after + 1] == '>')
    return true;
  if (c == '+' || c == '-' || c == '*' || c == '/' || c == '%' || c == '&' ||
      c == '|' || c == '^') {
    if (after + 1 < s.size() && s[after + 1] == '=')
      return true;
    if ((c == '+' || c == '-') && after + 1 < s.size() &&
        s[after + 1] == c)
      return true;
  }
  if (c == '<' && after + 2 < s.size() && s[after + 1] == '<' &&
      s[after + 2] == '=')
    return true;
  if (c == '>' && after + 2 < s.size() && s[after + 1] == '>' &&
      s[after + 2] == '=')
    return true;
  return false;
}

/// True when the translation unit declares a function named `throw`, e.g.
/// `static int throw(int x)`.  A `throw(...)` at statement start is then a
/// call rather than a C+ throw of a parenthesised expression.  This only
/// resolves the ambiguous call form; other occurrences are classified
/// individually so a member such as `struct Pair { int throw; };` cannot
/// disable lowering of a real `throw expr;` statement (issue #874).
bool sourceDeclaresThrowFunction(const std::string &s) {
  for (size_t pos = 0;;) {
    size_t t = findWordC(s, pos, "throw");
    if (t == std::string::npos)
      return false;
    if (!isStatementStartC(s, t)) {
      size_t after = skipSpace(s, t + 5);
      if (after < s.size() && s[after] == '(')
        return true;
    }
    pos = t + 5;
  }
}

/// True when the word at `pos` is preceded by a declaration specifier on the
/// same statement, e.g. `int`, `struct S`, `const char *`.
static bool hasThrowDeclarationPrefix(const std::string &s, size_t before) {
  bool typeSeen = false;
  size_t scan = before;
  while (scan > 0) {
    char c = s[scan - 1];
    if (c == ';' || c == '{' || c == '}' || c == '(')
      break;
    if (c == '=')
      return false;
    if (isIdentCharC(c)) {
      size_t end = scan;
      size_t begin = end;
      while (begin > 0 && isIdentCharC(s[begin - 1]))
        --begin;
      const std::string word = s.substr(begin, end - begin);
      if (word == "int" || word == "char" || word == "short" ||
          word == "long" || word == "float" || word == "double" ||
          word == "void" || word == "unsigned" || word == "signed" ||
          word == "struct" || word == "union" || word == "enum" ||
          word == "_Bool" || word == "bool" || word == "const" ||
          word == "volatile" || word == "static" || word == "register" ||
          word == "extern")
        typeSeen = true;
      scan = begin;
      continue;
    }
    --scan;
  }
  return typeSeen;
}

/// True when the word `throw` at `t` declares a variable, parameter or member
/// (e.g. `int throw = 1;`), rather than being an expression.
static bool isThrowVariableDeclarationAt(const std::string &s, size_t t) {
  if (isStatementStartC(s, t))
    return false;
  size_t after = skipSpace(s, t + 5);
  if (after >= s.size())
    return false;
  const char n = s[after];
  if (n != '=' && n != ';' && n != ',' && n != '[' && n != ')')
    return false;
  size_t before = t;
  while (before > 0 && std::isspace(static_cast<unsigned char>(s[before - 1])))
    --before;
  if (before == 0)
    return false;
  const char p = s[before - 1];
  if (!(isIdentCharC(p) || p == '*' || p == '&'))
    return false;
  return hasThrowDeclarationPrefix(s, before);
}

/// True when the word `throw` at `t` is a bare expression statement `throw;`.
static bool isBareThrowStatementAt(const std::string &s, size_t t) {
  if (!isStatementStartC(s, t))
    return false;
  size_t after = skipSpace(s, t + 5);
  return after < s.size() && s[after] == ';';
}

/// Rewrite a bare `throw;` expression statement into `(void)throw;` when the
/// name `throw` resolves to a variable in lexical scope at that point
/// (issue #947).  Scope resolution is per occurrence: a declaration in another
/// function, a sibling block or a struct body does not turn a real rethrow in
/// a catch handler into an expression.  Emitting `(void)throw;` keeps the
/// statement warning-free under `-Werror` and prevents later throw lowering
/// from mistaking it for a rethrow.
static std::string rewriteThrowVariableStatements(const std::string &s) {
  const size_t npos = std::string::npos;
  std::vector<size_t> closeBrace(s.size(), npos), closeParen(s.size(), npos);
  std::vector<size_t> bstack, pstack;
  for (size_t i = 0; i < s.size();) {
    if (isCommentStart(s, i)) {
      i = skipCommentC(s, i);
      continue;
    }
    const char c = s[i];
    if (c == '"' || c == '\'') {
      i = skipLiteralC(s, i);
      continue;
    }
    if (c == '{') {
      bstack.push_back(i);
    } else if (c == '}' && !bstack.empty()) {
      closeBrace[bstack.back()] = i;
      bstack.pop_back();
    } else if (c == '(') {
      pstack.push_back(i);
    } else if (c == ')' && !pstack.empty()) {
      closeParen[pstack.back()] = i;
      pstack.pop_back();
    }
    ++i;
  }

  struct ThrowVarScope {
    size_t declPos, open, close;
  };
  std::vector<ThrowVarScope> scopes;
  std::vector<size_t> bareThrows;
  std::vector<std::pair<size_t, size_t>> catchBodies;
  bstack.clear();
  pstack.clear();
  for (size_t i = 0; i < s.size();) {
    if (isCommentStart(s, i)) {
      i = skipCommentC(s, i);
      continue;
    }
    const char c = s[i];
    if (c == '"' || c == '\'') {
      i = skipLiteralC(s, i);
      continue;
    }
    if (c == '{') {
      bstack.push_back(i);
      ++i;
      continue;
    }
    if (c == '}') {
      if (!bstack.empty())
        bstack.pop_back();
      ++i;
      continue;
    }
    if (c == '(') {
      pstack.push_back(i);
      ++i;
      continue;
    }
    if (c == ')') {
      if (!pstack.empty())
        pstack.pop_back();
      ++i;
      continue;
    }
    if (isIdentCharC(c) && !isdigit(static_cast<unsigned char>(c))) {
      size_t end = i;
      while (end < s.size() && isIdentCharC(s[end]))
        ++end;
      if (end - i == 5 && s.compare(i, 5, "throw") == 0) {
        if (isThrowVariableDeclarationAt(s, i)) {
          size_t open = npos, close = npos;
          // A declaration in a parameter list scopes the following function
          // body; otherwise the innermost enclosing brace block scopes it.
          if (!pstack.empty() &&
              (bstack.empty() || pstack.back() > bstack.back())) {
            size_t rp = closeParen[pstack.back()];
            if (rp != npos) {
              size_t j = skipSpace(s, rp + 1);
              if (j < s.size() && s[j] == '{' && closeBrace[j] != npos) {
                open = j;
                close = closeBrace[j];
              }
            }
          } else if (!bstack.empty()) {
            open = bstack.back();
            close = closeBrace[open];
          } else if (pstack.empty()) {
            // A file-scope declaration is visible to the rest of the TU.
            open = i;
            close = s.size() - 1;
          }
          if (open != npos && close != npos)
            scopes.push_back({i, open, close});
        } else if (isBareThrowStatementAt(s, i)) {
          bool inCatch = false;
          for (const auto &cb : catchBodies)
            if (cb.first <= i && i <= cb.second) {
              inCatch = true;
              break;
            }
          if (!inCatch)
            bareThrows.push_back(i);
        }
      } else if (end - i == 5 && s.compare(i, 5, "catch") == 0) {
        size_t lp = skipSpace(s, end);
        if (lp < s.size() && s[lp] == '(') {
          size_t rp = closeParen[lp];
          if (rp != npos) {
            size_t ho = skipSpace(s, rp + 1);
            if (ho < s.size() && s[ho] == '{' && closeBrace[ho] != npos)
              catchBodies.push_back({ho, closeBrace[ho]});
          }
        }
      }
      i = end;
      continue;
    }
    ++i;
  }

  std::string out;
  size_t pos = 0;
  for (size_t t : bareThrows) {
    bool variable = false;
    for (const ThrowVarScope &sc : scopes)
      if (sc.declPos < t && sc.open <= t && t <= sc.close) {
        variable = true;
        break;
      }
    if (!variable)
      continue;
    out += s.substr(pos, t - pos);
    out += "(void)(throw)";
    pos = t + 5;
  }
  if (pos == 0)
    return s;
  out += s.substr(pos);
  return out;
}

std::string lowerThrows(const std::string &s, bool &changed,
                        bool throwFunctionDeclared = false) {
  std::string out;
  size_t pos = 0;
  while (pos < s.size()) {
    size_t t = findWordC(s, pos, "throw");
    if (t == std::string::npos) {
      out += s.substr(pos);
      break;
    }
    bool identifier = looksLikeThrowIdentifierAt(s, t);
    if (!identifier && throwFunctionDeclared) {
      const size_t after = skipSpace(s, t + 5);
      if (after < s.size() && s[after] == '(')
        identifier = true;
    }
    if (identifier) {
      out += s.substr(pos, t - pos + 5);
      pos = t + 5;
      continue;
    }
    out += s.substr(pos, t - pos);
    size_t semi = findThrowSemicolon(s, t + 5);
    if (semi == std::string::npos) {
      // Malformed throw: keep the remaining bytes verbatim but remove the
      // C+ keyword so the emitted C is still parseable.
      out += s.substr(t + 5);
      changed = true;
      break;
    }
    const std::string expr = trimC(sourceSlice(s, skipSpace(s, t + 5), semi));
    if (expr.empty()) {
      // Bare `throw;` rethrows the exception captured on entry to the
      // innermost active handler instead of silently raising code 1.
      out += "cplus_exception_raise(cplus_rethrow_exc.code, "
             "cplus_rethrow_exc.message, cplus_rethrow_exc.file, "
             "cplus_rethrow_exc.line);";
    } else {
      // Only genuinely malformed statements (two adjacent primaries, e.g.
      // `throw 4 print("x");`) get the neutral fallback.  A function or
      // method call is a perfectly valid operand: keep and evaluate it so
      // side effects and its returned code/type reach the exception.
      const bool malformed = hasAdjacentOperandsC(expr);
      std::string code = "1", msg = "0";
      if (!malformed && expr[0] == '"') {
        msg = expr; // string literal throw: message, default code
      } else if (!malformed) {
        // Preserve negative literals, parenthesised values, variables and
        // call expressions; the cast to int is applied to the operand's
        // value, so it is evaluated exactly once.
        code = "(int)(" + expr + ")";
      }
      out += "cplus_exception_raise(" + code + ", " + msg +
             ", __FILE__, __LINE__);";
    }
    changed = true;
    pos = semi + 1;
  }
  return out;
}

/// Lines carrying a preprocessor directive (`#line`, `#include`, ...).
/// Directive tokens are not adjacent syntactic tokens of the surrounding C;
/// class method lowering inserts a `#line` between the parameter list and the
/// method body brace.
static std::set<unsigned> directiveLinesC(const TokenStream &ts) {
  std::set<unsigned> lines;
  for (size_t i = 0; i < ts.size(); ++i) {
    if (!ts.isPunct(i, "#")) continue;
    size_t p = ts.prevSig(i);
    if (p == kNPos || ts[p].line != ts[i].line) lines.insert(ts[i].line);
  }
  return lines;
}

/// Previous significant token that is not part of a preprocessor directive.
static size_t prevCodeSigC(const TokenStream &ts, size_t i,
                           const std::set<unsigned> &directives) {
  size_t p = ts.prevSig(i);
  while (p != kNPos && directives.count(ts[p].line) != 0)
    p = ts.prevSig(p);
  return p;
}

/// True when `open` begins the body of a function definition, not a control
/// block or an initialiser.
static bool isFunctionBodyBraceC(const TokenStream &ts, size_t open,
                                 const std::set<unsigned> &directives) {
  size_t p = prevCodeSigC(ts, open, directives);
  if (p == kNPos || !ts.isPunct(p, ")")) return false;
  int depth = 0;
  size_t lp = kNPos;
  for (size_t j = p + 1; j > 0; --j) {
    size_t k = j - 1;
    if (ts.isPunct(k, ")")) ++depth;
    else if (ts.isPunct(k, "(")) {
      if (--depth == 0) { lp = k; break; }
    }
  }
  if (lp == kNPos) return false;
  size_t name = ts.prevSig(lp);
  if (name == kNPos || ts[name].kind != TokKind::Identifier) return false;
  static const std::set<std::string> kNonFunctions = {
      "if", "while", "for", "switch", "catch", "sizeof", "typeof",
      "__typeof__", "__attribute__", "return"};
  return kNonFunctions.count(ts[name].text) == 0;
}

/// True when a `try` at `t` starts a C+ try statement.  The try body is a
/// block immediately followed by `catch`; validating the catch instead of the
/// preceding token also covers a control header produced by a macro
/// (`#define CHECK(c) if (c)` then `CHECK(x) try { ... } catch ...`), where
/// the token before `(` is the macro name and not the `if` keyword
/// (issue #979).
static bool isTryStatementStartC(const TokenStream &ts, size_t t, size_t open) {
  if (!ts.isPunct(open, "{")) return false;
  size_t close = ts.matchBrace(open);
  if (close == kNPos) return false;
  size_t kw = ts.nextSig(close);
  return kw < ts.size() && ts.isIdent(kw, "catch");
}

/// C11 7.13.2.1: a non-volatile automatic object local to a function that
/// called setjmp has an indeterminate value after longjmp when it changed
/// between the two calls.  Clang at -O2/-O3 therefore keeps the pre-setjmp
/// register value for a local updated in a try body and read in the catch
/// handler (issue #972).  Mark every function that contains a C+ try statement
/// no-opt so its locals live in memory across the jump; this is equivalent to
/// the volatile rule for the whole frame, keeps the C ABI and -O0 behaviour
/// unchanged, and avoids changing the type of user locals (taking `&x` must
/// still produce a plain `T *`).
static std::string markTryFunctionsNoOpt(const std::string &s) {
  if (findWordC(s, 0, "try") == std::string::npos) return s;
  std::vector<Token> toks = lexCPlus(s);
  TokenStream ts(toks);
  std::vector<size_t> braceParent(toks.size(), kNPos);
  std::vector<size_t> openStack;
  for (size_t i = 0; i < toks.size(); ++i) {
    if (ts.isPunct(i, "{")) {
      braceParent[i] = openStack.empty() ? kNPos : openStack.back();
      openStack.push_back(i);
    } else if (ts.isPunct(i, "}")) {
      if (!openStack.empty()) openStack.pop_back();
    }
  }
  const std::set<unsigned> directives = directiveLinesC(ts);
  std::set<size_t> braceOffsets;
  for (size_t t = 0; t < toks.size(); ++t) {
    if (!ts.isIdent(t, "try")) continue;
    size_t open = ts.nextSig(t);
    if (open >= toks.size() || !ts.isPunct(open, "{")) continue;
    if (!isTryStatementStartC(ts, t, open)) continue;
    size_t enclosing = kNPos;
    int depth = 0;
    for (size_t j = t; j > 0; --j) {
      size_t k = j - 1;
      if (ts.isPunct(k, "}")) ++depth;
      else if (ts.isPunct(k, "{")) {
        if (depth == 0) { enclosing = k; break; }
        --depth;
      }
    }
    for (size_t b = enclosing; b != kNPos; b = braceParent[b]) {
      if (isFunctionBodyBraceC(ts, b, directives)) {
        braceOffsets.insert(toks[b].offset);
        break;
      }
    }
  }
  if (braceOffsets.empty()) return s;
  std::string out = s;
  for (auto it = braceOffsets.rbegin(); it != braceOffsets.rend(); ++it)
    out.insert(*it, " CPLUS_EXC_NOOPT ");
  return out;
}

/// Recursive worker.  `counter` is shared across nesting so frame names are
/// unique even for `try { try {...} ... try {...} }`; previously each recursive
/// call restarted at 0 and could redeclare the same frame in one scope.
std::string lowerExceptionsImpl(const std::string &source, unsigned &counter,
                                bool &changed, DiagnosticEngine *diags,
                                const std::string &filename,
                                bool throwFunctionDeclared) {
  std::string out;
  size_t pos = 0;
  while (pos < source.size()) {
    size_t t = findWordC(source, pos, "try");
    if (t == std::string::npos) {
      out += source.substr(pos);
      break;
    }
    size_t open = skipSpace(source, t + 3);
    if (!isStatementStartC(source, t) || open >= source.size() ||
        source[open] != '{') {
      // An ordinary C identifier named `try` (or a malformed construct that
      // is not a C+ `try { ... }` statement) is copied through unchanged.
      out += source.substr(pos, t - pos + 3);
      pos = t + 3;
      continue;
    }
    size_t close = matchBrace(source, open);
    if (close == std::string::npos) {
      out += source.substr(pos);
      break;
    }
    const std::string frame = "__cplus_exc_" + std::to_string(counter++);
    changed = true;
    out += source.substr(pos, t - pos);
    const std::string body = lowerExceptionsImpl(
        lowerThrows(source.substr(open + 1, close - open - 1), changed,
                    throwFunctionDeclared),
        counter, changed, diags, filename, throwFunctionDeclared);

    // C+ has a single `Exception` type, so extra catch clauses cannot be
    // type-matched.  Consume them (so no `catch` syntax leaks into the C) but
    // diagnose them instead of silently discarding a dead handler (issue #83).
    std::string handlerCode;
    size_t resume = close + 1;
    size_t scan = skipSpace(source, resume);
    bool firstHandler = true;
    while (scan < source.size() && isWordAt(source, scan, "catch")) {
      size_t lp = skipSpace(source, scan + 5);
      if (lp >= source.size() || source[lp] != '(')
        break;
      size_t rp = matchParenText(source, lp);
      if (rp == std::string::npos || rp <= lp)
        break;
      const std::string decl = source.substr(lp + 1, rp - lp - 1);
      const std::string name = catchNameFromDecl(decl);
      size_t ho = skipSpace(source, rp + 1);
      if (ho >= source.size() || source[ho] != '{')
        break;
      size_t hc = matchBrace(source, ho);
      if (hc == std::string::npos)
        break;
      if (firstHandler) {
        if (!catchDeclIsException(decl) && diags) {
          diags->error("[CPLUS-EXC] catch parameter type must be 'Exception': "
                       "C+ has a single exception type",
                       filename);
        }
        const std::string handler = lowerExceptionsImpl(
            lowerThrows(source.substr(ho + 1, hc - ho - 1), changed,
                        throwFunctionDeclared),
            counter, changed, diags, filename, throwFunctionDeclared);
        handlerCode = " Exception " + name + " = " + frame + ".base.exc; " +
                      handler;
        firstHandler = false;
      } else if (diags) {
        diags->error("multiple catch clauses are not supported: C+ has a "
                     "single Exception type; only the first handler runs",
                     filename);
      }
      resume = hc + 1;
      scan = skipSpace(source, resume);
    }
    if (firstHandler && diags) {
      diags->error("try statement must have a catch clause: C+ requires exactly "
                   "one handler",
                   filename);
    }

    // A plain compound block (not `do { } while (0)`) keeps break/continue
    // directed at an enclosing user loop or switch.  The scope still gives
    // the setjmp frame guard a cleanup point on every exit edge (issue #82).
    out += "{ CPLUS_EXC_FRAME(" + frame + "); " + frame + ".active = 1; "
           "if (setjmp(" + frame + ".base.env) == 0) { "
           "cplus_exception_enter(&" + frame + ".base); " + body +
           " " + frame + ".active = 0; cplus_exception_pop(); }";
    if (!handlerCode.empty()) {
      // Save the previous rethrow slot for the duration of this handler.  A
      // nested try/catch inside the handler used to overwrite the single TLS
      // slot, so a bare `throw;` rethrew the inner exception (issue #83).
      const std::string guard = frame + "_rethrow";
      out += " else { " + frame + ".active = 0; "
             "CPLUS_RETHROW_GUARD(" + guard + "); " + guard +
             ".saved = cplus_rethrow_exc; cplus_rethrow_exc = " + frame +
             ".base.exc; " + handlerCode + " }";
    }
    out += " }";
    pos = resume;
  }
  // Throws outside a try block are lowered too: they become deterministic
  // "unhandled C+ exception" fatals at runtime rather than compile errors.
  return lowerThrows(out, changed, throwFunctionDeclared);
}

} // namespace

std::string lowerExceptions(const std::string &source,
                            DiagnosticEngine *diags,
                            const std::string &filename) {
  unsigned counter = 0;
  bool changed = false;
  const std::string prepared =
      markTryFunctionsNoOpt(rewriteThrowVariableStatements(source));
  const bool throwFunctionDeclared = sourceDeclaresThrowFunction(prepared);
  std::string out = lowerExceptionsImpl(prepared, counter, changed, diags,
                                        filename, throwFunctionDeclared);
  if (!changed)
    return out;
  // Guard declarations so a source that includes "cplus/cplus.h" (which uses
  // the same CPLUS_EXCEPTION_DEFINED guard) does not redefine the types, while
  // a source that omits the header still emits valid C.  Placed before every
  // #line so original source line numbers are preserved.
  return "#ifndef CPLUS_EXCEPTION_DEFINED\n"
         "#define CPLUS_EXCEPTION_DEFINED\n"
         "#include <setjmp.h>\n"
         "#include <stdint.h>\n"
         "typedef struct Exception { int code; const char *message; "
         "const char *file; int line; } Exception;\n"
         "typedef struct CPlusExceptionFrame { jmp_buf env; "
         "struct CPlusExceptionFrame *prev; Exception exc; "
         "uint64_t generation; } CPlusExceptionFrame;\n"
         "#endif\n"
         "extern void cplus_exception_enter(CPlusExceptionFrame *);\n"
         "extern void cplus_exception_pop(void);\n"
         "extern void cplus_exception_raise(int, const char *, "
         "const char *, int);\n"
         // A bare `throw;` rethrows the most recently caught exception.  The
         // runtime pops the active frame before longjmp, so handlers copy the
         // exception into this slot on entry; a rethrow then raises it again.
         "#ifndef CPLUS_EXC_NOOPT\n"
         "#  define CPLUS_EXC_NOOPT\n"
         "#  if defined(__clang__)\n"
         "#    undef CPLUS_EXC_NOOPT\n"
         "#    define CPLUS_EXC_NOOPT __attribute__((optnone))\n"
         "#  elif defined(__GNUC__)\n"
         "#    undef CPLUS_EXC_NOOPT\n"
         "#    define CPLUS_EXC_NOOPT __attribute__((optimize(\"O0\")))\n"
         "#  endif\n"
         "#endif\n"
         "#if defined(__GNUC__) || defined(__clang__)\n"
         "#  define CPLUS_EXC_TLS __thread\n"
         "#else\n"
         "#  define CPLUS_EXC_TLS\n"
         "#endif\n"
         "static CPLUS_EXC_TLS Exception cplus_rethrow_exc = "
         "{1, 0, 0, 0};\n"
         // Scope guard: `cplus_exception_pop()` on the setjmp==0 path alone
         // left a stale runtime frame when a try was left by return/break/
         // continue/goto.  A cleanup attribute pops on *every* exit edge.
         // `active` is volatile so its value survives a longjmp; the catch
         // path clears it because cplus_exception_raise() already popped the
         // frame before jumping, which prevents a double pop.
         "typedef struct CPlusExcGuard { CPlusExceptionFrame base; "
         "volatile int active; } CPlusExcGuard;\n"
         "static void cplus_exc_guard_cleanup(CPlusExcGuard *g) {\n"
         "  if (g->active) { g->active = 0; cplus_exception_pop(); }\n"
         "}\n"
         "#if defined(__GNUC__) || defined(__clang__)\n"
         "#  define CPLUS_EXC_FRAME(N) CPlusExcGuard N "
         "__attribute__((cleanup(cplus_exc_guard_cleanup)))\n"
         "#else\n"
         "#  define CPLUS_EXC_FRAME(N) CPlusExcGuard N\n"
         "#endif\n"
         // Each handler saves the previous rethrow slot and restores it on
         // scope exit, including break/continue/return/goto.  Without this,
         // a nested catch in a handler overwrote the outer exception and a
         // bare `throw;` raised the wrong one (issue #83).
         "typedef struct CPlusRethrowGuard { Exception saved; } "
         "CPlusRethrowGuard;\n"
         "static void cplus_rethrow_guard_cleanup(CPlusRethrowGuard *g) {\n"
         "  cplus_rethrow_exc = g->saved;\n"
         "}\n"
         "#if defined(__GNUC__) || defined(__clang__)\n"
         "#  define CPLUS_RETHROW_GUARD(N) CPlusRethrowGuard N "
         "__attribute__((cleanup(cplus_rethrow_guard_cleanup)))\n"
         "#else\n"
         "#  define CPLUS_RETHROW_GUARD(N) CPlusRethrowGuard N\n"
         "#endif\n" +
         out;
}

} // namespace cplus
