#include "Sema/StlTemplateLowering.h"

#include "Sema/CPlusLexer.h"
#include "Diagnostics.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <functional>
#include <limits>
#include <set>
#include <map>
#include <sstream>

namespace cplus {

namespace {

std::set<std::string> &templateInstantiatedClassNames() {
  static std::set<std::string> names;
  return names;
}

} // namespace

bool isTemplateInstantiatedClass(const std::string &name) {
  return templateInstantiatedClassNames().count(name) != 0;
}

namespace {

bool trivia(const Token &token) {
  return token.kind == TokKind::Whitespace || token.kind == TokKind::Comment;
}

size_t next(const std::vector<Token> &tokens, size_t index) {
  while (index < tokens.size() && trivia(tokens[index])) ++index;
  return index;
}

bool punct(const std::vector<Token> &tokens, size_t index, const char *text) {
  return index < tokens.size() && tokens[index].kind == TokKind::Punct &&
         tokens[index].text == text;
}

std::string spelling(const std::vector<Token> &tokens, size_t begin, size_t end) {
  std::string out;
  for (size_t i = begin; i < end; ++i) {
    if (trivia(tokens[i])) continue;
    if (!out.empty()) out += ' ';
    out += tokens[i].text;
  }
  return out;
}

std::string identifier(const std::string &text) {
  std::string out;
  for (unsigned char c : text)
    out += std::isalnum(c) ? static_cast<char>(c) : '_';
  return out;
}

bool stlTemplateName(const std::string &name) {
  static const std::set<std::string> names = {
      "vector", "string", "map", "array", "deque", "list", "forward_list",
      "inplace_vector", "bit_vector", "set", "multiset", "unordered_set",
      "unordered_map", "stack", "queue", "priority_queue", "btree_set",
      "flat_set", "flat_multiset", "flat_map", "flat_multimap", "hive",
      "span", "string_view", "swiss_map", "hash_map", "datastack", "pool"};
  return names.count(name) != 0;
}

std::string policyCRef(const std::string &policy) {
  return policy == "arena" ? "cplus_stl_policy_arena" : policy;
}

bool isFloatingKeyType(const std::string &type) {
  return type == "float" || type == "double" || type == "long double";
}

bool isIntegerKeyType(const std::string &type) {
  static const std::set<std::string> integers = {
      "bool", "_bool", "char", "signed char", "unsigned char", "int",
      "signed", "unsigned", "signed int", "unsigned int", "short",
      "unsigned short", "short int", "unsigned short int", "long",
      "unsigned long", "long int", "unsigned long int", "long long",
      "unsigned long long", "long long int", "unsigned long long int",
      "signed short int", "signed long int", "signed long long int",
      "int8_t", "uint8_t", "int16_t", "uint16_t", "int32_t", "uint32_t",
      "int64_t", "uint64_t", "size_t", "intptr_t", "uintptr_t", "ptrdiff_t",
      "ssize_t"};
  std::string normalized = type;
  for (char &c : normalized) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  std::istringstream stream(normalized);
  std::string token;
  std::vector<std::string> tokens;
  while (std::getline(stream, token, ' ')) {
    if (!token.empty()) tokens.push_back(token);
  }
  if (tokens.empty()) return false;
  for (const std::string &candidate : tokens) {
    if (integers.count(candidate) == 0) return false;
  }
  return true;
}

/// Build FNV-1a hash body for a supported scalar key expression (`expr`).
/// Canonicalizes IEEE -0.0 to +0.0 so hash matches C `==` equality.
std::string scalarHashBody(const std::string &type, const std::string &expr) {
  if (isFloatingKeyType(type)) {
    const std::string zero =
        type == "float" ? "0.0f" : (type == "long double" ? "0.0L" : "0.0");
    return type + " keyValue = " + expr + "; if (keyValue == " + zero +
           ") keyValue = " + zero +
           "; const unsigned char *bytes = (const unsigned char*)&keyValue; "
           "size_t hash = (size_t)1469598103934665603ull; size_t len = sizeof(" +
           type + "); if (len > 8u) { len = 10u; } size_t i; for (i = 0u; i < len; ++i) "
           "{ hash ^= bytes[i]; hash *= (size_t)1099511628211ull; } return hash;";
  }
  return "const unsigned char *bytes = (const unsigned char*)&(" + expr +
         "); size_t hash = (size_t)1469598103934665603ull; size_t i; "
         "for (i = 0u; i < sizeof(" + type + "); ++i) "
         "{ hash ^= bytes[i]; hash *= (size_t)1099511628211ull; } return hash;";
}

void splitNestedTemplateClosers(std::vector<Token> &tokens) {
  std::vector<Token> output;
  int depth = 0;
  for (size_t i = 0; i < tokens.size(); ++i) {
    const Token &token = tokens[i];
    if (token.kind == TokKind::Identifier &&
        stlTemplateName(token.text) &&
        punct(tokens, next(tokens, i + 1), "<"))
      ++depth;
    if (token.kind == TokKind::Punct && token.text == ">>" && depth >= 2) {
      Token first = token;
      Token second = token;
      first.text = ">";
      second.text = ">";
      ++second.offset;
      ++second.column;
      output.push_back(first);
      output.push_back(second);
      depth -= 2;
      continue;
    }
    if (token.kind == TokKind::Punct && token.text == ">" && depth > 0)
      --depth;
    output.push_back(token);
  }
  tokens.swap(output);
}

std::string renderType(const std::vector<Token> &tokens, size_t begin, size_t end,
                       std::vector<std::string> &generated,
                       const std::string &filename, DiagnosticEngine &diags,
                       const Token &site);

static std::string extractTrailingStlPolicy(const std::string &typeName,
                                            const std::string &fallback) {
  static const char *const kPolicies[] = {"_data_stack", "_arena", "_stack",
                                          "_scope", "_pool"};
  for (const char *pol : kPolicies) {
    size_t plen = std::strlen(pol);
    if (typeName.size() > plen &&
        typeName.compare(typeName.size() - plen, plen, pol) == 0) {
      return std::string(pol + 1);
    }
  }
  return fallback;
}

std::string renderVector(const std::vector<Token> &tokens, size_t begin, size_t end,
                         std::vector<std::string> &generated,
                         const std::string &filename, DiagnosticEngine &diags,
                         const Token &site) {
  size_t depth = 0;
  std::vector<size_t> commas;
  for (size_t i = begin; i < end; ++i) {
    if (punct(tokens, i, "<")) ++depth;
    else if (punct(tokens, i, ">")) --depth;
    else if (punct(tokens, i, ",") && depth == 0) commas.push_back(i);
  }
  if (commas.size() > 1) {
    diags.error("std::vector requires an element type and at most one memory policy",
                filename, site.line, site.column);
    return {};
  }
  size_t elementEnd = commas.empty() ? end : commas[0];
  std::string element = renderType(tokens, begin, elementEnd, generated, filename,
                                   diags, site);
  std::string policy = commas.empty() ? "data_stack" :
                       spelling(tokens, commas[0] + 1, end);
  while (!policy.empty() &&
         (policy.back() == ' ' || policy.back() == '\t' || policy.back() == '\n'))
    policy.pop_back();
  if (policy == "datastack")
    policy = "data_stack";
  if (policy == "forward" || policy == "backward" || policy == "bidirectional" ||
      policy == "unordered" || policy == "hashed" || policy == "flat" ||
      policy == "sorted" || policy == "tree" || policy == "btree" ||
      policy == "swiss" || policy == "hash" || policy == "multi" || policy == "ring")
    policy = "data_stack";
  if (policy != "arena" && policy != "stack" && policy != "data_stack" &&
      policy != "scope" && policy != "pool") {
    diags.error("unknown STL memory policy '" + policy + "'", filename, site.line,
                site.column);
    return {};
  }
  bool stringElem = element.rfind("__cplus_stl_string_", 0) == 0;
  bool vecElem = element.rfind("__cplus_stl_vector_", 0) == 0;
  if (!stringElem && !vecElem && element.rfind("__cplus_stl_", 0) == 0) {
    diags.error("nested owning STL values are not supported in std::vector",
                filename, site.line, site.column);
    return {};
  }
  std::string tag = "__cplus_stl_vector_" + identifier(element + "_" + policy);
  std::string storage = stringElem ? "cplus_stl_string_state *"
                        : (vecElem ? (element + "_state *") : element);
  /* Element wrappers with a `magic` field must be tagged whenever a clone is
   * stored in them, so a later drop()/find()/values() can release it. */
  std::string elemMagic = vecElem ? " out.magic = 0x43504C53u;" : "";
    std::string elemField = stringElem ? "impl" : "data";
  std::string code =
      "CPLUS_STL_VECTOR_DEFINE(" + storage + ", " + tag + ", " + policyCRef(policy) + ")\n";
  if (stringElem || vecElem) {
    std::string elemPolicy = policyCRef(extractTrailingStlPolicy(element, policy));
    std::string cloneOwnedBody = stringElem
        ? "return src == (cplus_stl_string_state*)0 ? cplus_stl_string_create_owned(policy, \"\") : cplus_stl_string_create_owned(policy, cplus_stl_string_c_str(src));"
        : "return " + element + "_rt_deep_clone_owned_in(src, policy);";
    std::string cloneStandaloneBody = stringElem
        ? "return src == (cplus_stl_string_state*)0 ? cplus_stl_string_create(" + elemPolicy + ", \"\") : cplus_stl_string_create(" + elemPolicy + ", cplus_stl_string_c_str(src));"
        : "return " + element + "_rt_deep_clone_in(src, " + elemPolicy + ");";
    std::string releaseBody = stringElem
        ? "cplus_stl_string_release(p);"
        : element + "_rt_deep_release(p);";
    code += "static " + storage + " " + tag + "_elem_clone_owned(" + storage + " src, int policy) { " + cloneOwnedBody + " }\n"
            "static " + storage + " " + tag + "_elem_clone_standalone(" + storage + " src) { " + cloneStandaloneBody + " }\n"
            "static void " + tag + "_elem_release(" + storage + " p) { " + releaseBody + " }\n"
            "static void " + tag + "_deep_release(" + tag + "_state *s) { if (s == (" + tag + "_state*)0 || s->released) return; size_t i = " + tag + "_size(s); while (i > 0u) { --i; " + tag + "_elem_release(" + tag + "_at(s, i)); } " + tag + "_release(s); }\n"
            "static " + tag + "_state *" + tag + "_deep_clone_owned_in(" + tag + "_state *src, int policy) { " + tag + "_state *dst = " + tag + "_create_owned_in(policy); size_t i; size_t n; if (dst == (" + tag + "_state*)0) return (" + tag + "_state*)0; if (src == (" + tag + "_state*)0 || src->released) return dst; n = " + tag + "_size(src); for (i = 0u; i < n; ++i) { " + storage + " c = " + tag + "_elem_clone_owned(" + tag + "_at(src, i), policy); if (c == (" + storage + ")0) { " + tag + "_deep_release(dst); return (" + tag + "_state*)0; } if (" + tag + "_push(dst, c) != 0) { " + tag + "_elem_release(c); " + tag + "_deep_release(dst); return (" + tag + "_state*)0; } } return dst; }\n"
            "static " + tag + "_state *" + tag + "_deep_clone_in(" + tag + "_state *src, int policy) { " + tag + "_state *dst = " + tag + "_create_in(policy); size_t i; size_t n; if (dst == (" + tag + "_state*)0) return (" + tag + "_state*)0; if (src == (" + tag + "_state*)0 || src->released) return dst; n = " + tag + "_size(src); for (i = 0u; i < n; ++i) { " + storage + " c = " + tag + "_elem_clone_owned(" + tag + "_at(src, i), policy); if (c == (" + storage + ")0) { " + tag + "_deep_release(dst); return (" + tag + "_state*)0; } if (" + tag + "_push(dst, c) != 0) { " + tag + "_elem_release(c); " + tag + "_deep_release(dst); return (" + tag + "_state*)0; } } return dst; }\n"
            "static " + tag + "_state *" + tag + "_deep_clone(" + tag + "_state *src) { int pol = (src != (" + tag + "_state*)0 && !src->released) ? src->policy : " + policyCRef(policy) + "; return " + tag + "_deep_clone_in(src, pol); }\n"
            "class " + tag + " {\n"
            "  " + tag + "_state *data;\n"
            "  unsigned magic;\n"
            "  " + tag + "() { this->data = " + tag + "_create(); this->magic = 0x43504C53u; }\n"
            "  size_t size(void) { return " + tag + "_size(this->data); }\n"
            "  size_t len(void) { return " + tag + "_size(this->data); }\n"
            "  size_t length(void) { return " + tag + "_size(this->data); }\n"
            "  bool empty(void) { return " + tag + "_size(this->data) == 0u; }\n"
            "  bool is_empty(void) { return " + tag + "_size(this->data) == 0u; }\n"
            "  int is_full(void) { return 0; }\n"
            "  int push(" + element + " value) { if (this->data == (" + tag + "_state*)0 || this->data->released) return -1; cplus_stl_mark_node *saved_marks = this->data->owner.marks; if (cplus_stl_owner_extend(&this->data->owner) != STDLIB_OK) return -1; " + storage + " c = " + tag + "_elem_clone_owned(value." + elemField + ", this->data->policy); if (c == (" + storage + ")0) { cplus_ctl_owner_rollback(&this->data->owner, saved_marks); return -1; } if (" + tag + "_push(this->data, c) != 0) { " + tag + "_elem_release(c); cplus_ctl_owner_rollback(&this->data->owner, saved_marks); return -1; } return 0; }\n"
            "  int push_back(" + element + " value) { return this->push(value); }\n"
            "  int push_front(" + element + " value) { return this->insert(0u, value); }\n"
            "  int add(" + element + " value) { return this->push(value); }\n"
            "  " + element + " pop(void) { " + element + " out = {0}; if (this->data == (" + tag + "_state*)0 || " + tag + "_size(this->data) == 0u) return out; " + storage + " raw = " + tag + "_at(this->data, " + tag + "_size(this->data) - 1u); if (raw != (" + storage + ")0) { out." + elemField + " = " + tag + "_elem_clone_standalone(raw); if (out." + elemField + " == (" + storage + ")0) return out;" + elemMagic + " } (void)" + tag + "_pop(this->data); " + tag + "_elem_release(raw); return out; }\n"
            "  " + element + " pop_back(void) { return this->pop(); }\n"
            "  " + element + " pop_front(void) { " + element + " out = {0}; if (this->data == (" + tag + "_state*)0 || " + tag + "_size(this->data) == 0u) return out; " + storage + " raw = " + tag + "_at(this->data, 0u); if (raw != (" + storage + ")0) { out." + elemField + " = " + tag + "_elem_clone_standalone(raw); if (out." + elemField + " == (" + storage + ")0) return out;" + elemMagic + " } " + tag + "_erase(this->data, 0u); " + tag + "_elem_release(raw); return out; }\n"
            "  " + element + " at(size_t index) { " + element + " out = {0}; " + storage + " raw = " + tag + "_at(this->data, index); if (raw != (" + storage + ")0) { out." + elemField + " = " + tag + "_elem_clone_standalone(raw); if (out." + elemField + " != (" + storage + ")0) {" + elemMagic + " } } return out; }\n"
            "  " + element + " get(size_t index) { return this->at(index); }\n"
            "  void set(size_t index, " + element + " value) { if (this->data == (" + tag + "_state*)0 || this->data->released) return; " + storage + " old = " + tag + "_at(this->data, index); cplus_stl_mark_node *saved_marks = this->data->owner.marks; if (cplus_stl_owner_extend(&this->data->owner) != STDLIB_OK) return; " + storage + " c = " + tag + "_elem_clone_owned(value." + elemField + ", this->data->policy); if (c == (" + storage + ")0) { cplus_ctl_owner_rollback(&this->data->owner, saved_marks); return; } " + tag + "_set(this->data, index, c); " + tag + "_elem_release(old); }\n"
            "  " + element + " first(void) { return this->at(0u); }\n"
            "  " + element + " last(void) { size_t n = " + tag + "_size(this->data); cplus_stl_require(n > 0u, \"vector empty\"); return this->at(n - 1u); }\n"
            "  " + element + " front(void) { return this->at(0u); }\n"
            "  " + element + " back(void) { size_t n = " + tag + "_size(this->data); cplus_stl_require(n > 0u, \"vector empty\"); return this->at(n - 1u); }\n"
            "  " + element + " peek(void) { return this->at(0u); }\n"
            "  int insert(size_t index, " + element + " value) { if (this->data == (" + tag + "_state*)0 || this->data->released || index > " + tag + "_size(this->data)) return -1; cplus_stl_mark_node *saved_marks = this->data->owner.marks; if (cplus_stl_owner_extend(&this->data->owner) != STDLIB_OK) return -1; " + storage + " c = " + tag + "_elem_clone_owned(value." + elemField + ", this->data->policy); if (c == (" + storage + ")0) { cplus_ctl_owner_rollback(&this->data->owner, saved_marks); return -1; } if (" + tag + "_insert(this->data, index, c) != 0) { " + tag + "_elem_release(c); cplus_ctl_owner_rollback(&this->data->owner, saved_marks); return -1; } return 0; }\n"
            "  int erase(size_t index) { if (this->data == (" + tag + "_state*)0 || index >= " + tag + "_size(this->data)) return -1; " + storage + " old = " + tag + "_at(this->data, index); if (" + tag + "_erase(this->data, index) != 0) return -1; " + tag + "_elem_release(old); return 0; }\n"
            "  int remove_back(void) { size_t n = this->size(); if (n == 0u) return 0; return this->erase(n - 1u) == 0 ? 1 : 0; }\n"
            "  int remove_front(void) { if (this->size() == 0u) return 0; return this->erase(0u) == 0 ? 1 : 0; }\n"
            "  void clear(void) { if (this->data == (" + tag + "_state*)0) return; size_t i = " + tag + "_size(this->data); while (i > 0u) { --i; " + tag + "_elem_release(" + tag + "_at(this->data, i)); } " + tag + "_clear(this->data); }\n"
            "  size_t capacity(void) { return " + tag + "_capacity(this->data); }\n"
      "  int reserve(size_t want) { return " + tag + "_reserve(this->data, want); }\n"
      "  int resize(size_t n, " + element + " value) { while (" + tag + "_size(this->data) > n) { " + storage + " raw = " + tag + "_at(this->data, " + tag + "_size(this->data) - 1u); if (raw != (" + storage + ")0) " + tag + "_elem_release(raw); (void)" + tag + "_pop(this->data); } while (" + tag + "_size(this->data) < n) { if (this->push(value) != 0) return -1; } return 0; }\n"
      "  int emplace_back(" + element + " value) { return this->push(value); }\n"
      "  int swap(" + tag + " *other) { " + tag + "_state *t; if (other == (" + tag + "*)0) return -1; t = this->data; this->data = other->data; other->data = t; return 0; }\n"
      "  void drop(void) { this->clear(); " + tag + "_release(this->data); this->data = (" + tag + "_state*)0; this->magic = 0u; }\n"
            "};\n";
  } else {
    code +=
      "static void " + tag + "_deep_release(" + tag + "_state *s) { " + tag + "_release(s); }\n"
      "static " + tag + "_state *" + tag + "_deep_clone_owned_in(" + tag + "_state *src, int policy) { return " + tag + "_clone_owned_in(src, policy); }\n"
      "static " + tag + "_state *" + tag + "_deep_clone_in(" + tag + "_state *src, int policy) { return " + tag + "_clone_in(src, policy); }\n"
      "static " + tag + "_state *" + tag + "_deep_clone(" + tag + "_state *src) { return " + tag + "_clone(src); }\n"
      "class " + tag + " {\n"
      "  " + tag + "_state *data;\n"
      "  unsigned magic;\n"
      "  " + tag + "() { this->data = " + tag + "_create(); this->magic = 0x43504C53u; }\n"
      "  size_t size(void) { return " + tag + "_size(this->data); }\n"
      "  size_t len(void) { return " + tag + "_size(this->data); }\n"
      "  size_t length(void) { return " + tag + "_size(this->data); }\n"
      "  bool empty(void) { return " + tag + "_size(this->data) == 0u; }\n"
      "  bool is_empty(void) { return " + tag + "_size(this->data) == 0u; }\n"
      "  int is_full(void) { return 0; }\n"
      "  int push(" + element + " value) { return " + tag + "_push(this->data, value); }\n"
      "  int push_back(" + element + " value) { return this->push(value); }\n"
      "  int push_front(" + element + " value) { return this->insert(0u, value); }\n"
      "  int add(" + element + " value) { return " + tag + "_push(this->data, value); }\n"
      "  " + element + " pop(void) { return " + tag + "_pop(this->data); }\n"
      "  " + element + " pop_back(void) { return this->pop(); }\n"
      "  " + element + " pop_front(void) { " + element + " v = this->at(0u); this->erase(0u); return v; }\n"
      "  " + element + " at(size_t index) { return " + tag + "_at(this->data, index); }\n"
      "  " + element + " get(size_t index) { return " + tag + "_at(this->data, index); }\n"
      "  void set(size_t index, " + element + " value) { " + tag + "_set(this->data, index, value); }\n"
      "  " + element + " first(void) { return " + tag + "_at(this->data, 0u); }\n"
      "  " + element + " last(void) { size_t n = " + tag + "_size(this->data); cplus_stl_require(n > 0u, \"vector empty\"); return " + tag + "_at(this->data, n - 1u); }\n"
      "  " + element + " front(void) { return " + tag + "_at(this->data, 0u); }\n"
      "  " + element + " back(void) { size_t n = " + tag + "_size(this->data); cplus_stl_require(n > 0u, \"vector empty\"); return " + tag + "_at(this->data, n - 1u); }\n"
      "  " + element + " peek(void) { return " + tag + "_at(this->data, 0u); }\n"
      "  int insert(size_t index, " + element + " value) { return " + tag + "_insert(this->data, index, value); }\n"
      "  int erase(size_t index) { return " + tag + "_erase(this->data, index); }\n"
      "  int remove(" + element + " value) { return " + tag + "_remove(this->data, value); }\n"
      "  int remove_back(void) { if (this->size() == 0u) return 0; this->pop(); return 1; }\n"
      "  int remove_front(void) { if (this->size() == 0u) return 0; this->erase(0u); return 1; }\n"
      "  int contains(" + element + " value) { return " + tag + "_contains(this->data, value); }\n"
      "  long find(" + element + " value) { return " + tag + "_find(this->data, value); }\n"
      "  void clear(void) { " + tag + "_clear(this->data); }\n"
      "  size_t capacity(void) { return " + tag + "_capacity(this->data); }\n"
      "  int reserve(size_t want) { return " + tag + "_reserve(this->data, want); }\n"
      "  int resize(size_t n, " + element + " value) { while (" + tag + "_size(this->data) > n) (void)this->pop(); while (" + tag + "_size(this->data) < n) { if (this->push(value) != 0) return -1; } return 0; }\n"
      "  int emplace_back(" + element + " value) { return this->push(value); }\n"
      "  int swap(" + tag + " *other) { " + tag + "_state *t; if (other == (" + tag + "*)0) return -1; t = this->data; this->data = other->data; other->data = t; return 0; }\n"
      "  void drop(void) { " + tag + "_release(this->data); this->data = (" + tag + "_state*)0; this->magic = 0u; }\n"
      "};\n";
  }
  for (size_t pos = 0; (pos = code.find(tag + "_", pos)) != std::string::npos;) {
    code.replace(pos, tag.size() + 1, tag + "_rt_");
    pos += tag.size() + 4;
  }
  size_t state = 0;
  while ((state = code.find(tag + "_rt_state", state)) != std::string::npos)
    code.erase(state + tag.size() + 1, 3);
  size_t node = 0;
  while ((node = code.find(tag + "_rt_node", node)) != std::string::npos)
    code.erase(node + tag.size() + 1, 3);
  if (std::find(generated.begin(), generated.end(), code) == generated.end())
    generated.push_back(std::move(code));
  return tag;
}

std::string renderDataStackApi(const std::vector<Token> &tokens, size_t begin,
                                size_t end,
                                std::vector<std::string> &generated,
                                const std::string &filename,
                                DiagnosticEngine &diags, const Token &site) {
  int depth = 0;
  for (size_t i = begin; i < end; ++i) {
    if (punct(tokens, i, "<")) ++depth;
    else if (punct(tokens, i, ">")) --depth;
    else if (punct(tokens, i, ",") && depth == 0) {
      diags.error("std::datastack requires exactly one element type", filename,
                  site.line, site.column);
      return {};
    }
  }
  std::string type = renderType(tokens, begin, end, generated, filename, diags, site);
  if (type.empty()) return {};
  std::string tag = "__cplus_datastack_" + identifier(type);
  std::string code =
      "class " + tag + " {\n"
      "  stdlib_datastack impl;\n"
      "  unsigned char *last_ptr;\n"
      "  int initialized;\n"
      "  " + tag + "() { this->initialized = 0; this->last_ptr = (unsigned char*)0; }\n"
      "  int open(size_t reserve) {\n"
      "    Error e = Error();\n"
      "    if (this->initialized != 0) return -1;\n"
      "    if (stdlib_datastack_init_vm(&this->impl, reserve == 0u ? (size_t)1048576u : reserve, &e) != STDLIB_OK) return -1;\n"
      "    this->initialized = 1;\n"
      "    return 0;\n"
      "  }\n"
      "  int init(size_t reserve) { return this->open(reserve); }\n"
      "  " + type + "* allocate(void) {\n"
      "    Error e = Error();\n"
      "    unsigned char *prev_top;\n"
      "    unsigned char *prev_last;\n"
      "    unsigned char *raw;\n"
      "    if (this->initialized == 0 && this->open(0u) != 0) return (" + type + "*)0;\n"
      "    prev_top = this->impl.top;\n"
      "    prev_last = this->last_ptr;\n"
      "    raw = (unsigned char*)stdlib_datastack_alloc(&this->impl, sizeof(" + type + ") + 32u, 16u, &e);\n"
      "    if (raw == (unsigned char*)0) return (" + type + "*)0;\n"
      "    memcpy(raw, &prev_top, sizeof(prev_top));\n"
      "    memcpy(raw + sizeof(prev_top), &prev_last, sizeof(prev_last));\n"
      "    this->last_ptr = raw + 32u;\n"
      "    return (" + type + "*)(raw + 32u);\n"
      "  }\n"
      "  int deallocate(" + type + "* ptr) {\n"
      "    unsigned char *user;\n"
      "    unsigned char *prev_top;\n"
      "    unsigned char *prev_last;\n"
      "    if (this->initialized == 0 || ptr == (" + type + "*)0) return -1;\n"
      "    user = (unsigned char*)ptr;\n"
      "    if (user != this->last_ptr) return -1;\n"
      "    prev_top = (unsigned char*)0;\n"
      "    prev_last = (unsigned char*)0;\n"
      "    memcpy(&prev_top, user - 32u, sizeof(prev_top));\n"
      "    memcpy(&prev_last, user - 32u + sizeof(prev_top), sizeof(prev_last));\n"
      "    stdlib_datastack_retire_rewound(prev_top, this->impl.top);\n"
      "    stdlib_datastack_poison(prev_top, this->impl.top);\n"
      "    this->impl.top = prev_top;\n"
      "    this->last_ptr = prev_last;\n"
      "    return 0;\n"
      "  }\n"
      "  size_t capacity(void) { return this->initialized != 0 ? this->impl.capacity : 0u; }\n"
      "  size_t used(void) { return this->initialized != 0 ? (size_t)(this->impl.top - this->impl.base) : 0u; }\n"
      "  void drop(void) {\n"
      "    Error e = Error();\n"
      "    if (this->initialized != 0) { stdlib_datastack_destroy(&this->impl, &e); this->initialized = 0; }\n"
      "    this->last_ptr = (unsigned char*)0;\n"
      "  }\n"
      "};\n";
  if (std::find(generated.begin(), generated.end(), code) == generated.end())
    generated.push_back(std::move(code));
  return tag;
}

std::string renderPoolApi(const std::vector<Token> &tokens, size_t begin,
                          size_t end, std::vector<std::string> &generated,
                          const std::string &filename, DiagnosticEngine &diags,
                          const Token &site) {
  int depth = 0;
  for (size_t i = begin; i < end; ++i) {
    if (punct(tokens, i, "<")) ++depth;
    else if (punct(tokens, i, ">")) --depth;
    else if (punct(tokens, i, ",") && depth == 0) {
      diags.error("std::pool requires exactly one element type", filename,
                  site.line, site.column);
      return {};
    }
  }
  std::string type = renderType(tokens, begin, end, generated, filename, diags, site);
  if (type.empty()) return {};
  std::string tag = "__cplus_pool_" + identifier(type);
  std::string code =
      "class " + tag + " {\n"
      "  stdlib_mem_pool impl;\n"
      "  int initialized;\n"
      "  size_t max_live;\n"
      "  " + tag + "() { this->initialized = 0; this->max_live = 0u; }\n"
      "  int open(size_t max_slots) {\n"
      "    Error e = Error();\n"
      "    if (this->initialized != 0) return -1;\n"
      "    if (stdlib_mem_pool_init(&this->impl, sizeof(" + type + "), 16u, &e) != STDLIB_OK) return -1;\n"
      "    this->max_live = max_slots;\n"
      "    this->initialized = 1;\n"
      "    return 0;\n"
      "  }\n"
      "  int init(size_t max_slots) { return this->open(max_slots); }\n"
      "  " + type + "* allocate(void) {\n"
      "    Error e = Error();\n"
      "    if (this->initialized == 0 && this->open(0u) != 0) return (" + type + "*)0;\n"
      "    if (this->max_live != 0 && this->impl.live >= this->max_live) return (" + type + "*)0;\n"
      "    return (" + type + "*)stdlib_mem_pool_alloc(&this->impl, &e);\n"
      "  }\n"
      "  int deallocate(" + type + "* ptr) {\n"
      "    Error e = Error();\n"
      "    if (this->initialized == 0) return -1;\n"
      "    stdlib_mem_pool_release(&this->impl, (void*)ptr, &e);\n"
      "    return e.failed_now() ? -1 : 0;\n"
      "  }\n"
      "  size_t live(void) { return this->initialized != 0 ? this->impl.live : 0u; }\n"
      "  void drop(void) {\n"
      "    Error e = Error();\n"
      "    if (this->initialized != 0) { stdlib_mem_pool_destroy(&this->impl, &e); this->initialized = 0; }\n"
      "  }\n"
      "};\n";
  if (std::find(generated.begin(), generated.end(), code) == generated.end())
    generated.push_back(std::move(code));
  return tag;
}

/* Container variants change the underlying structure, not the memory policy:
 *   list<int, arena, forward>  == forward_list<int, arena>
 *   set<int, stack, unordered> == unordered_set<int, stack>
 * They are accepted in the trailing argument position so a program states the
 * shape it wants without a second container name. */
static std::string stripTypePrefix(std::string word) {
  while (!word.empty() &&
         (word.back() == ' ' || word.back() == '\t' || word.back() == '\n'))
    word.pop_back();
  size_t start = word.find_first_not_of(" \t\n");
  if (start == std::string::npos)
    return std::string();
  word = word.substr(start);
  if (word.rfind("type", 0) == 0) {
    size_t p = 4;
    while (p < word.size() && (word[p] == ' ' || word[p] == '\t'))
      ++p;
    if (p + 1 < word.size() && word[p] == ':' && word[p + 1] == ':') {
      p += 2;
      while (p < word.size() && (word[p] == ' ' || word[p] == '\t'))
        ++p;
      return word.substr(p);
    }
  }
  return word;
}

bool stlVariantName(const std::string &name) {
  std::string norm = stripTypePrefix(name);
  static const std::set<std::string> names = {
      "forward", "backward", "bidirectional", "doubly", "unordered",
      "hashed", "hash", "flat", "sorted", "tree", "ordered", "btree",
      "swiss", "multi", "ring", "priority", "fifo"};
  return names.count(norm) != 0;
}

/* Map <container, variant> to the concrete container spelling.  An empty
 * result means "no mapping needed"; a non-empty one is the container to
 * render.  This is the single place the variant vocabulary lives. */
std::string variantContainer(const std::string &container,
                             const std::string &variant) {
  std::string v = stripTypePrefix(variant);
  if (v.empty()) return std::string();
  if (v == "forward" || v == "backward") {
    if (container == "list") return "forward_list";
    return std::string();
  }
  if (v == "doubly" || v == "bidirectional") {
    if (container == "list") return "list";
    return std::string();
  }
  if (v == "unordered" || v == "hashed" || v == "hash") {
    if (container == "set") return "unordered_set";
    if (container == "map") return "unordered_map";
    if (container == "multiset") return "unordered_set";
    return std::string();
  }
  if (v == "swiss") {
    if (container == "map") return "swiss_map";
    return std::string();
  }
  if (v == "flat") {
    if (container == "set") return "flat_set";
    if (container == "map") return "flat_map";
    if (container == "multiset") return "flat_multiset";
    if (container == "multimap") return "flat_multimap";
    return std::string();
  }
  if (v == "sorted" || v == "tree" || v == "ordered") {
    if (container == "set") return "set";
    if (container == "map") return "map";
    return std::string();
  }
  if (v == "btree") {
    if (container == "set") return "btree_set";
    return std::string();
  }
  if (v == "multi") {
    if (container == "set") return "multiset";
    if (container == "map") return "flat_multimap";
    return std::string();
  }
  if (v == "priority") {
    if (container == "queue") return "priority_queue";
    return std::string();
  }
  if (v == "fifo") {
    if (container == "queue") return "queue";
    return std::string();
  }
  return std::string();
}

std::string policyName(const std::vector<Token> &tokens, size_t begin, size_t end,
                       const std::string &filename, DiagnosticEngine &diags,
                       const Token &site) {
  std::string policy = begin >= end ? "data_stack" : stripTypePrefix(spelling(tokens, begin, end));
  if (policy == "datastack")
    policy = "data_stack";
  /* A variant word where a policy is expected selects the default policy. */
  if (stlVariantName(policy)) return "data_stack";
  if (policy != "arena" && policy != "stack" && policy != "data_stack" &&
      policy != "scope" && policy != "pool") {
    diags.error("unknown STL memory policy '" + policy + "'", filename, site.line,
                site.column);
    return {};
  }
  return policy;
}

std::string renderString(const std::vector<Token> &tokens, size_t begin, size_t end,
                         std::vector<std::string> &generated,
                         const std::string &filename, DiagnosticEngine &diags,
                         const Token &site) {
  int depth = 0;
  for (size_t i = begin; i < end; ++i) {
    if (punct(tokens, i, "<")) ++depth;
    else if (punct(tokens, i, ">")) --depth;
    else if (punct(tokens, i, ",") && depth == 0) {
      diags.error("std::string requires at most one memory policy", filename,
                  site.line, site.column);
      return {};
    }
  }
  std::string policy = policyName(tokens, begin, end, filename, diags, site);
  if (policy.empty()) return {};
  std::string tag = "__cplus_stl_string_" + policy;
  std::string code =
      "class " + tag + " {\n"
      "  cplus_stl_string_state *impl;\n"
      "  " + tag + "(const char *text) { this->impl = cplus_stl_string_create(" + policyCRef(policy) + ", text); }\n"
      "  size_t size(void) { return cplus_stl_string_size(this->impl); }\n"
      "  size_t len(void) { return cplus_stl_string_size(this->impl); }\n"
      "  size_t length(void) { return cplus_stl_string_size(this->impl); }\n"
      "  bool empty(void) { return cplus_stl_string_size(this->impl) == 0u; }\n"
      "  bool is_empty(void) { return cplus_stl_string_size(this->impl) == 0u; }\n"
      "  bool is_full(void) { return this->impl != (cplus_stl_string_state*)0 && this->impl->region.stack.capacity == this->impl->region.stack.top - this->impl->region.stack.base; }\n"
      "  size_t capacity(void) { return cplus_stl_string_capacity(this->impl); }\n"
      "  int reserve(size_t want) { return cplus_stl_string_reserve(this->impl, want); }\n"
      "  int shrink_to_fit(void) { return cplus_stl_string_shrink_to_fit(this->impl); }\n"
      "  int append(const char *text) { return cplus_stl_string_append_checked(this->impl, text); }\n"
      "  int assign(const char *text) { return cplus_stl_string_assign(this->impl, text); }\n"
      "  int insert(size_t index, const char *text) { return cplus_stl_string_insert(this->impl, index, text); }\n"
      "  int resize(size_t n, char fill) { return cplus_stl_string_resize(this->impl, n, fill); }\n"
      "  int push(char value) { cplus_stl_string_push(this->impl, value); return 0; }\n"
      "  int push_back(char value) { cplus_stl_string_push(this->impl, value); return 0; }\n"
      "  char pop(void) { return cplus_stl_string_pop(this->impl); }\n"
      "  char pop_back(void) { return cplus_stl_string_pop(this->impl); }\n"
      "  char get(size_t index) { return cplus_stl_string_get(this->impl, index); }\n"
      "  char at(size_t index) { return cplus_stl_string_get(this->impl, index); }\n"
      "  void set(size_t index, char value) { cplus_stl_string_set(this->impl, index, value); }\n"
      "  char first(void) { return cplus_stl_string_get(this->impl, 0u); }\n"
      "  char last(void) { return cplus_stl_string_last(this->impl); }\n"
      "  char front(void) { return cplus_stl_string_get(this->impl, 0u); }\n"
      "  char back(void) { return cplus_stl_string_last(this->impl); }\n"
      "  char peek(void) { return cplus_stl_string_last(this->impl); }\n"
      "  long find(const char *text) { return cplus_stl_string_find(this->impl, text); }\n"
      "  long find_from(const char *text, size_t pos) { return cplus_stl_string_find_from(this->impl, text, pos); }\n"
      "  long rfind(const char *text) { return cplus_stl_string_rfind(this->impl, text); }\n"
      "  bool equals(const char *text) { const char *left = cplus_stl_string_c_str(this->impl); if (left == (const char*)0 || text == (const char*)0) return left == text; return strcmp(left, text) == 0; }\n"
      "  bool compare(const char *text) { return this->equals(text); }\n"
      "  bool contains(const char *text) { return cplus_stl_string_contains(this->impl, text) != 0; }\n"
      "  bool has(const char *text) { return cplus_stl_string_contains(this->impl, text) != 0; }\n"
      "  bool starts_with(const char *text) { return cplus_stl_string_starts_with(this->impl, text) != 0; }\n"
      "  bool ends_with(const char *text) { return cplus_stl_string_ends_with(this->impl, text) != 0; }\n"
      "  void trim(void) { cplus_stl_string_trim(this->impl); }\n"
      "  int replace(const char *before, const char *after) { long idx = cplus_stl_string_find(this->impl, before); if (idx < 0) return 0; cplus_stl_string_replace(this->impl, before, after); return 1; }\n"
      "  int remove(const char *text) { long idx = cplus_stl_string_find(this->impl, text); if (idx < 0) return 0; cplus_stl_string_remove(this->impl, (size_t)idx, strlen(text)); return 1; }\n"
      "  int remove_back(void) { if (cplus_stl_string_size(this->impl) == 0u) return 0; cplus_stl_string_pop(this->impl); return 1; }\n"
      "  void erase(size_t index, size_t count) { cplus_stl_string_remove(this->impl, index, count); }\n"
      "  " + tag + " substr(size_t index, size_t count) { " + tag + " out = " + tag + "(\"\"); cplus_stl_string_substr_clone(out.impl, this->impl, index, count); return out; }\n"
      "  int read_line(void) { return cplus_stl_string_read_line(this->impl); }\n"
      "  int read(void) { return this->read_line(); }\n"
      "  cplus_stl_split_result split(void) { return cplus_stl_string_split(this->impl, \"\"); }\n"
      "  cplus_stl_split_result split_by(const char *delim) { return cplus_stl_string_split(this->impl, delim); }\n"
      "  void clear(void) { cplus_stl_string_clear(this->impl); }\n"
      "  void drop(void) { cplus_stl_string_release(this->impl); this->impl = (cplus_stl_string_state*)0; }\n"
      "  const char *c_str(void) { return cplus_stl_string_c_str(this->impl); }\n"
      "  char *data(void) { return cplus_stl_string_data(this->impl); }\n"
      "};\n";
  if (std::find(generated.begin(), generated.end(), code) == generated.end())
    generated.push_back(std::move(code));
  return tag;
}

std::string renderMap(const std::vector<Token> &tokens, size_t begin, size_t end,
                      std::vector<std::string> &generated,
                      const std::string &filename, DiagnosticEngine &diags,
                      const Token &site, const std::string &name = "map",
                      const std::string *forcedPolicy = nullptr) {
  int depth = 0;
  std::vector<size_t> commas;
  for (size_t i = begin; i < end; ++i) {
    if (punct(tokens, i, "<")) ++depth;
    else if (punct(tokens, i, ">")) --depth;
    else if (punct(tokens, i, ",") && depth == 0) commas.push_back(i);
  }
  if (commas.size() != 1 && commas.size() != 2) {
    diags.error("std::" + name + " requires a key type, a value type, and at most one memory policy",
                filename, site.line, site.column);
    return {};
  }
  size_t keyEnd = commas[0];
  size_t valueEnd = commas.size() == 2 ? commas[1] : end;
  std::string key = renderType(tokens, begin, keyEnd, generated, filename, diags, site);
  std::string value = renderType(tokens, keyEnd + 1, valueEnd, generated, filename,
                                 diags, site);
  std::string policy = forcedPolicy
      ? *forcedPolicy
      : policyName(tokens, commas.size() == 2 ? commas[1] + 1 : end,
                   end, filename, diags, site);
  if (key.empty() || value.empty() || policy.empty()) return {};
  if (key == "string") key = "const char *";
  bool stringValue = value.rfind("__cplus_stl_string_", 0) == 0;
  bool vecValue = value.rfind("__cplus_stl_vector_", 0) == 0;
  if (!stringValue && !vecValue && value.rfind("__cplus_stl_", 0) == 0) {
    diags.error("nested map values must be scalar types, std::string, or std::vector",
                filename, site.line, site.column);
    return {};
  }
  std::string tag = "__cplus_stl_" + name + "_" + identifier(key + "_" + value + "_" + policy);
  std::string entry = tag + "_entry";
  bool flat = name == "flat_map" || name == "flat_multimap";
  bool hashed = name == "unordered_map" || name == "swiss_map" ||
                name == "hash_map";
  std::string tree = (hashed ? "umap_" : "map_") + entry;
  std::string header = hashed ? "unordered_map" : "map";
  std::string node = hashed ? "" : tree + "_node";
  std::string iterator = tree + "_it";
  std::string storage = stringValue ? "cplus_stl_string_state *"
                        : (vecValue ? (value + "_state *") : value);
  std::string valuePolicy = stringValue ? value.substr(std::string("__cplus_stl_string_").size()) : "";
  std::string zero = stringValue ? "(cplus_stl_string_state*)0"
                     : (vecValue ? ("(" + value + "_state*)0") : "0");
  /* A managed string key is stored as a pointer to a copy of its text: the
   * comparator and hash below already work on content, and the copy is charged
   * to the key's own policy, so the map's policy never pays for keys. */
  std::string keyPolicy;
  if (key.rfind("__cplus_stl_string_", 0) == 0) {
    keyPolicy = key.substr(std::string("__cplus_stl_string_").size());
    key = "const char *";
  }
  std::string code =
      "typedef struct " + entry + " { " + key + " key; " + storage + " value; } " + entry + ";\n";
  bool stringKey = key.find("char") != std::string::npos &&
                   key.find('*') != std::string::npos;
  if (hashed) {
    if (!stringKey && !isFloatingKeyType(key) && !isIntegerKeyType(key)) {
      diags.error("hashed STL map key type '" + key +
                      "' is not supported for hashing; use a string or an integer/floating-point scalar key",
                  filename, site.line, site.column);
      return {};
    }
    std::string hashBody = stringKey ?
        "const unsigned char *p = (const unsigned char*)value->key; size_t hash = (size_t)1469598103934665603ull; if (p == (const unsigned char*)0) return hash; while (*p) { hash ^= *p++; hash *= (size_t)1099511628211ull; } return hash;" :
        scalarHashBody(key, "value->key");
    std::string equalBody = stringKey ?
        "const char *left = a->key; const char *right = b->key; return left == right || (left != (const char*)0 && right != (const char*)0 && strcmp(left, right) == 0);" :
        "return a->key == b->key;";
    code += "static size_t " + entry + "_hash(" + entry + " *value) { " + hashBody + " }\n"
            "static int " + entry + "_compare(" + entry + " *a, " + entry + " *b) { " + equalBody + " }\n";
  } else if (stringKey) {
    if (name == "flat_multimap")
      code += "static int " + entry + "_compare(" + entry + " *a, " + entry + " *b) { const char *l = a->key ? a->key : \"\"; const char *r = b->key ? b->key : \"\"; return strcmp(l, r) < 0; }\n";
    else
      code += "static int " + entry + "_compare(" + entry + " *a, " + entry + " *b) { const char *l = a->key ? a->key : \"\"; const char *r = b->key ? b->key : \"\"; return strcmp(l, r); }\n";
  } else if (name == "flat_multimap")
    code += "static int " + entry + "_compare(" + entry + " *a, " + entry + " *b) { return a->key < b->key; }\n";
  else
    code += "static int " + entry + "_compare(" + entry + " *a, " + entry + " *b) { return (a->key > b->key) - (a->key < b->key); }\n";
  std::string vecValuePolicy = vecValue ? extractTrailingStlPolicy(value, policy) : "";
  if (stringValue) {
    code += "static void " + entry + "_free(" + entry + " *v) { cplus_stl_string_release(v->value); }\n"
            "static " + entry + " " + entry + "_copy(" + entry + " *v) { " + entry + " out = *v; out.value = cplus_stl_string_clone(v->value); return out; }\n";
  } else if (vecValue) {
    code += "static void " + entry + "_free(" + entry + " *v) { " + value + "_rt_deep_release(v->value); }\n"
            "static " + entry + " " + entry + "_copy(" + entry + " *v) { " + entry + " out = *v; int pol = (cplus_stl_ctl_current >= cplus_stl_policy_arena && cplus_stl_ctl_current <= pool) ? cplus_stl_ctl_current : " + policyCRef(policy) + "; out.value = " + value + "_rt_deep_clone_owned_in(v->value, pol); return out; }\n";
  } else {
    code += "static void " + entry + "_free(" + entry + " *v) { (void)v; }\n"
            "static " + entry + " " + entry + "_copy(" + entry + " *v) { return *v; }\n";
  }
  code += "#define T " + entry + "\n" +
          (hashed ? ((stringValue || vecValue) ? "#define NOT_INTEGRAL\n" : "#define POD\n#define NOT_INTEGRAL\n") : "") +
          (name == "flat_multimap" ? "#define CTL_SET_MULTI\n" : "") +
          "#pragma push_macro(\"malloc\")\n"
          "#pragma push_macro(\"calloc\")\n"
          "#pragma push_macro(\"realloc\")\n"
          "#pragma push_macro(\"free\")\n"
          "#undef malloc\n#undef calloc\n#undef realloc\n#undef free\n"
          "#define CTL_MALLOC(...) cplus_stl_map_alloc(__VA_ARGS__)\n"
          "#define CTL_CALLOC(...) cplus_stl_ctl_calloc(__VA_ARGS__)\n"
          "#define CTL_REALLOC(...) cplus_stl_ctl_realloc(__VA_ARGS__)\n"
          "#define CTL_FREE(...) cplus_stl_map_dealloc(__VA_ARGS__)\n"
          "#include <ctl/" + header + ".h>\n"
          "#undef CTL_MALLOC\n"
          "#undef CTL_CALLOC\n"
          "#undef CTL_REALLOC\n"
          "#undef CTL_FREE\n"
          "#pragma pop_macro(\"free\")\n"
          "#pragma pop_macro(\"realloc\")\n"
          "#pragma pop_macro(\"calloc\")\n"
          "#pragma pop_macro(\"malloc\")\n"
          "#undef POD\n"
          "#undef NOT_INTEGRAL\n"
          "#undef CTL_SET_MULTI\n"
          "#undef T\n";
  if (name != "map" && stringValue) {
    diags.error("nested map values must be scalar types or std::string in std::map",
                filename, site.line, site.column);
    return {};
  }
  /* Managed string keys: the map owns one copy of each key's text, charged to
   * the key's policy.  Every key handed out (first/last/pop/keys) therefore
   * stays readable for as long as the map holds the entry, and the comparator
   * and hash above already look at the bytes rather than at the pointer. */
  std::string keyCopyDecl, keyEntryExpr = "key", keyCopyFail, keyCopyKept;
  if (!keyPolicy.empty()) {
    std::string storedLookup = (flat || hashed)
        ? ("it = " + tree + "_find(self, q); if (" + iterator + "_done(&it)) return (const char*)0; return " + iterator + "_ref(&it)->key;")
        : ("n = (" + node + "*)" + tree + "_find_node(self, q); if (n == (" + node + "*)0) return (const char*)0; return n->value.key;");
    code += "static const char *" + tag + "_key_copy(const char *text) { Error e = Error(); size_t bytes; char *copy; if (text == (const char*)0) return (const char*)0; bytes = strlen(text) + 1u; copy = (char*)cplus_stl_alloc(" + policyCRef(keyPolicy) + ", bytes, 1u, &e); if (copy == (char*)0) return (const char*)0; memcpy(copy, text, bytes); return copy; }\n"
            "static void " + tag + "_key_free(const char *text) { Error e = Error(); if (text == (const char*)0) return; cplus_stl_release(" + policyCRef(keyPolicy) + ", (void*)text, strlen(text) + 1u, &e); }\n"
            "static const char *" + tag + "_key_stored(" + tree + " *self, const char *key) { " + entry + " q = {key, " + zero + "}; " + iterator + " it; " + (flat || hashed ? "" : node + " *n; ") + storedLookup + " }\n"
            "static void " + tag + "_key_free_all(" + tree + " *self) { " + iterator + " it; if (self == (" + tree + "*)0) return; for (it = " + tree + "_begin(self); !" + iterator + "_done(&it); " + iterator + "_next(&it)) " + tag + "_key_free(" + iterator + "_ref(&it)->key); }\n";
    keyCopyDecl = "const char *previousKey = " + tag + "_key_stored(&this->data, key); const char *keyOwned = " + tag + "_key_copy(key); if (keyOwned == (const char*)0) { cplus_ctl_owner_rollback(&this->owner, saved_marks); return 0; } ";
    keyEntryExpr = "keyOwned";
    keyCopyFail = tag + "_key_free(keyOwned); ";
    keyCopyKept = name == "flat_multimap" ? std::string() :
        "const char *keptKey = " + tag + "_key_stored(&this->data, key); if (keptKey != keyOwned) " + tag + "_key_free(keyOwned); if (previousKey != (const char*)0 && previousKey != keptKey) " + tag + "_key_free(previousKey); ";
  }
  if (flat || hashed) {
    std::string lookup = iterator + " it; it = " + tree + "_find(self, q); if (" +
                         iterator + "_done(&it)) return 0; *out = " + iterator +
                         "_ref(&it)->value; return 1;";
    code += "static int " + tag + "_find_value(" + tree + " *self, " + key + " key, " + storage + " *out) { " + entry + " q = {key, " + zero + "}; " + lookup + " }\n"
            "static " + storage + " " + tag + "_checked_get(" + tree + " *self, " + key + " key) { " + storage + " out = " + zero + "; cplus_stl_require(" + tag + "_find_value(self, key, &out), \"map key not found\"); return out; }\n";
  } else if (stringValue) {
    code += "static const char *" + tag + "_checked_get(" + tree + " *self, " + key + " key) { " + entry + " q = {key, " + zero + "}; " + node + " *n; n = (" + node + "*)" + tree + "_find_node(self, q); cplus_stl_map_require(n, \"map key not found\"); return cplus_stl_string_c_str(n->value.value); }\n"
            "static int " + tag + "_find_value(" + tree + " *self, " + key + " key, cplus_stl_string_state **out) { " + entry + " q = {key, " + zero + "}; " + node + " *n; n = (" + node + "*)" + tree + "_find_node(self, q); if (n == (" + node + "*)0) return 0; *out = n->value.value; return 1; }\n";
  } else {
    code += "static " + storage + " " + tag + "_checked_get(" + tree + " *self, " + key + " key) { " + entry + " q = {key, " + zero + "}; " + node + " *n; n = (" + node + "*)" + tree + "_find_node(self, q); cplus_stl_map_require(n, \"map key not found\"); return n->value.value; }\n"
            "static int " + tag + "_find_value(" + tree + " *self, " + key + " key, " + storage + " *out) { " + entry + " q = {key, " + zero + "}; " + node + " *n; n = (" + node + "*)" + tree + "_find_node(self, q); if (n == (" + node + "*)0) return 0; *out = n->value.value; return 1; }\n";
  }
  code += "class " + tag + " {\n"
          "  " + tree + " data;\n"
          "  cplus_stl_owner owner;\n"
          "  int policy;\n"
          "  int released;\n"
          "  unsigned magic;\n"
          "  " + tag + "() { Error e = Error(); cplus_stl_mark mark = {0}; __builtin_memset(&this->data, 0, sizeof(this->data)); __builtin_memset(&this->owner, 0, sizeof(this->owner)); this->policy = " + policyCRef(policy) + "; this->released = 0; this->magic = 0x43504C53u; mark = cplus_stl_enter(this->policy, &e); if (mark.policy < 0 || cplus_stl_owner_init(&this->owner, this->policy, mark, &e) != STDLIB_OK) { if (mark.policy >= 0) cplus_stl_leave(this->policy, mark, &e); this->released = 1; } else { cplus_stl_ctl_current = this->policy; this->data = " + tree + "_init(" + (hashed ? entry + "_hash, " : "") + entry + "_compare); cplus_stl_ctl_current = -1; } }\n"
          "  size_t size(void) { return this->released ? 0u : this->data.size; }\n"
          "  size_t len(void) { return this->released ? 0u : this->data.size; }\n"
          "  size_t length(void) { return this->released ? 0u : this->data.size; }\n"
          "  bool empty(void) { return this->released || this->data.size == 0u; }\n"
          "  bool is_empty(void) { return this->released || this->data.size == 0u; }\n"
          "  int is_full(void) { return 0; }\n";
  std::string assign = name == "flat_multimap" ? "insert_multi" : "insert_or_assign";
  std::string inserted = flat || hashed ? "!" + iterator + "_done(&it)" :
                        "it.node != (" + node + "*)0";
  if (stringValue) {
    code += "  int set(" + key + " key, const char *text) { if (this->released) return 0; cplus_stl_mark_node *saved_marks = this->owner.marks; if (cplus_stl_owner_extend(&this->owner) != STDLIB_OK) return 0; " + keyCopyDecl + "cplus_stl_string_state *owned = cplus_stl_string_create(" + policyCRef(valuePolicy) + ", text); if (owned == (cplus_stl_string_state*)0) { " + keyCopyFail + "cplus_ctl_owner_rollback(&this->owner, saved_marks); return 0; } " + entry + " v = {" + keyEntryExpr + ", cplus_stl_string_adopt(owned, this->policy)}; if (v.value == (cplus_stl_string_state*)0) { " + keyCopyFail + "cplus_stl_string_release(owned); cplus_ctl_owner_rollback(&this->owner, saved_marks); return 0; } " + iterator + " it; cplus_stl_ctl_current = this->policy; it = " + tree + "_" + assign + "(&this->data, v); cplus_stl_ctl_current = -1; if (!(" + inserted + ")) { " + keyCopyFail + "cplus_stl_string_release(v.value); cplus_ctl_owner_rollback(&this->owner, saved_marks); return 0; } " + keyCopyKept + "return 1; }\n"
            "  int add(" + key + " key, const char *text) { return this->set(key, text); }\n"
            "  int insert(" + key + " key, const char *text) { return this->set(key, text); }\n"
            "  const char *get(" + key + " key) { cplus_stl_require(!this->released, \"map key not found\"); return " + tag + "_checked_get(&this->data, key); }\n"
            "  const char *at(" + key + " key) { return this->get(key); }\n"
            "  int find(" + key + " key, const char **out) { if (this->released || out == (const char**)0) return 0; cplus_stl_string_state *value = (cplus_stl_string_state*)0; int found = " + tag + "_find_value(&this->data, key, &value); if (found) *out = cplus_stl_string_c_str(value); return found; }\n";
  } else if (vecValue) {
    code += "  int set(" + key + " key, " + value + " val) { if (this->released) return 0; cplus_stl_mark_node *saved_marks = this->owner.marks; if (cplus_stl_owner_extend(&this->owner) != STDLIB_OK) return 0; " + keyCopyDecl + storage + " owned = " + value + "_rt_deep_clone_owned_in(val.data, this->policy); if (owned == (" + storage + ")0) { " + keyCopyFail + "cplus_ctl_owner_rollback(&this->owner, saved_marks); return 0; } " + entry + " v = {" + keyEntryExpr + ", owned}; " + iterator + " it; cplus_stl_ctl_current = this->policy; it = " + tree + "_" + assign + "(&this->data, v); cplus_stl_ctl_current = -1; if (!(" + inserted + ")) { " + keyCopyFail + value + "_rt_deep_release(owned); cplus_ctl_owner_rollback(&this->owner, saved_marks); return 0; } " + keyCopyKept + "return 1; }\n"
            "  int add(" + key + " key, " + value + " val) { return this->set(key, val); }\n"
            "  int insert(" + key + " key, " + value + " val) { return this->set(key, val); }\n"
            "  " + value + " get(" + key + " key) { " + value + " out = {0}; cplus_stl_require(!this->released, \"map key not found\"); " + storage + " raw = " + tag + "_checked_get(&this->data, key); if (raw != (" + storage + ")0) { out.data = " + value + "_rt_deep_clone_in(raw, " + policyCRef(vecValuePolicy) + "); if (out.data != (" + storage + ")0) out.magic = 0x43504C53u; } return out; }\n"
            "  " + value + " at(" + key + " key) { return this->get(key); }\n"
            "  /* Ownership contract: `out` is NULL, a zero-initialised wrapper (magic 0),\n"
            "   * or a live wrapper created by this generator (magic tag).  An unknown\n"
            "   * magic is rejected before out->data is touched, so an indeterminate slot\n"
            "   * can never be dereferenced.  A live wrapper's previous value is released\n"
            "   * only after the clone succeeds.  On success the clone is owned by the\n"
            "   * caller and must be drop()ed. */\n"
            "  int find(" + key + " key, " + value + " *out) { if (this->released || out == (" + value + "*)0) return 0; if (out->magic != 0u && out->magic != 0x43504C53u) return 0; " + storage + " raw = (" + storage + ")0; if (!" + tag + "_find_value(&this->data, key, &raw)) return 0; if (raw == (" + storage + ")0) return 0; " + storage + " cloned = " + value + "_rt_deep_clone_in(raw, " + policyCRef(vecValuePolicy) + "); if (cloned == (" + storage + ")0) return 0; if (out->magic == 0x43504C53u && out->data != (" + storage + ")0) " + value + "_rt_deep_release(out->data); out->data = cloned; out->magic = 0x43504C53u; return 1; }\n";
  } else {
    code += "  int set(" + key + " key, " + value + " value) { if (this->released) return 0; cplus_stl_mark_node *saved_marks = this->owner.marks; if (cplus_stl_owner_extend(&this->owner) != STDLIB_OK) return 0; " + keyCopyDecl + entry + " v = {" + keyEntryExpr + ", value}; " + iterator + " it; cplus_stl_ctl_current = this->policy; it = " + tree + "_" + assign + "(&this->data, v); cplus_stl_ctl_current = -1; if (!(" + inserted + ")) { " + keyCopyFail + "cplus_ctl_owner_rollback(&this->owner, saved_marks); return 0; } " + keyCopyKept + "return 1; }\n"
            "  int add(" + key + " key, " + value + " value) { return this->set(key, value); }\n"
            "  int insert(" + key + " key, " + value + " value) { return this->set(key, value); }\n"
            "  " + value + " get(" + key + " key) { cplus_stl_require(!this->released, \"map key not found\"); return " + tag + "_checked_get(&this->data, key); }\n"
            "  " + value + " at(" + key + " key) { return this->get(key); }\n"
            "  int find(" + key + " key, " + value + " *out) { if (this->released || out == (" + value + "*)0) return 0; return " + tag + "_find_value(&this->data, key, out); }\n";
  }
  std::string popErase = name == "flat_multimap" ? tree + "_erase_it(&it);" :
      entry + " q = {key, " + zero + "}; " + tree + "_erase(&this->data, q);";
  std::string removeErase = name == "flat_multimap"
      ? "int found = (int)" + tree + "_erase_key(&this->data, q);"
      : "int found = " + tree + "_contains(&this->data, q); " + tree + "_erase(&this->data, q);";
  std::string keyFreeRemoved = keyPolicy.empty() ? "" :
      " const char *removedKey = " + tag + "_key_stored(&this->data, key);";
  std::string keyFreeRemovedAfter = keyPolicy.empty() ? "" :
      " if (removedKey != (const char*)0) " + tag + "_key_free(removedKey);";
  code += "  int contains(" + key + " key) { if (this->released) return 0; " + entry + " q = {key, " + zero + "}; return " + tree + "_contains(&this->data, q); }\n"
          "  int remove(" + key + " key) { if (this->released) return 0;" + keyFreeRemoved + " " + entry + " q = {key, " + zero + "}; " + removeErase + keyFreeRemovedAfter + " return found; }\n"
          "  int erase(" + key + " key) { return this->remove(key); }\n"
          "  void clear(void) { if (this->released) return; " + (keyPolicy.empty() ? std::string() : tag + "_key_free_all(&this->data); ") + tree + "_clear(&this->data); }\n"
          "  " + key + " first(void) { cplus_stl_require(!this->released, \"map key not found\"); " + iterator + " it; it = " + tree + "_begin(&this->data); cplus_stl_require(!" + iterator + "_done(&it), \"map key not found\"); return " + iterator + "_ref(&it)->key; }\n"
          "  " + key + " last(void) { cplus_stl_require(!this->released, \"map key not found\"); " + iterator + " it; " + key + " key; it = " + tree + "_begin(&this->data); cplus_stl_require(!" + iterator + "_done(&it), \"map key not found\"); key = " + iterator + "_ref(&it)->key; while (!" + iterator + "_done(&it)) { key = " + iterator + "_ref(&it)->key; " + iterator + "_next(&it); } return key; }\n"
          "  " + key + " peek(void) { return this->first(); }\n"
          "  " + key + " pop(void) { cplus_stl_require(!this->released, \"map key not found\"); " + iterator + " it; it = " + tree + "_begin(&this->data); cplus_stl_require(!" + iterator + "_done(&it), \"map key not found\"); " + key + " key = " + iterator + "_ref(&it)->key; " + popErase + " return key; }\n";
  code += "  size_t keys(" + key + " *out, size_t capacity) { if (this->released || out == (" + key + "*)0 || capacity == 0u) return 0u; " + iterator + " it; it = " + tree + "_begin(&this->data); size_t n = 0u; while (!" + iterator + "_done(&it) && n < capacity) { *out = " + iterator + "_ref(&it)->key; ++out; " + iterator + "_next(&it); ++n; } return n; }\n";
  if (stringValue)
    code += "  size_t values(const char **out, size_t capacity) { if (this->released || out == (const char**)0 || capacity == 0u) return 0u; " + iterator + " it; it = " + tree + "_begin(&this->data); size_t n = 0u; while (!" + iterator + "_done(&it) && n < capacity) { *out = cplus_stl_string_c_str(" + iterator + "_ref(&it)->value); ++out; " + iterator + "_next(&it); ++n; } return n; }\n";
  else if (vecValue)
    code += "  /* Ownership contract: `out` is NULL (capacity must be 0) or an array of\n"
            "   * capacity zero-initialised or live wrappers.  An unknown magic stops the\n"
            "   * walk before its slot is touched; a live slot's previous value is released\n"
            "   * only after the clone succeeds.  Each produced clone in out[0..n-1] is owned\n"
            "   * by the caller and must be drop()ed.  On partial clone failure it stops and\n"
            "   * returns n, so cleanup is always exactly out[0..n-1]. */\n"
            "  size_t values(" + value + " *out, size_t capacity) { if (this->released || out == (" + value + "*)0 || capacity == 0u) return 0u; " + iterator + " it; it = " + tree + "_begin(&this->data); size_t n = 0u; while (!" + iterator + "_done(&it) && n < capacity) { if (out->magic != 0u && out->magic != 0x43504C53u) break; " + storage + " src = " + iterator + "_ref(&it)->value; if (src == (" + storage + ")0) break; " + storage + " cloned = " + value + "_rt_deep_clone_in(src, " + policyCRef(vecValuePolicy) + "); if (cloned == (" + storage + ")0) break; if (out->magic == 0x43504C53u && out->data != (" + storage + ")0) " + value + "_rt_deep_release(out->data); out->data = cloned; out->magic = 0x43504C53u; ++out; " + iterator + "_next(&it); ++n; } return n; }\n";
  else
    code += "  size_t values(" + value + " *out, size_t capacity) { if (this->released || out == (" + value + "*)0 || capacity == 0u) return 0u; " + iterator + " it; it = " + tree + "_begin(&this->data); size_t n = 0u; while (!" + iterator + "_done(&it) && n < capacity) { *out = " + iterator + "_ref(&it)->value; ++out; " + iterator + "_next(&it); ++n; } return n; }\n";
  code += "  void drop(void) { Error e = Error(); if (this->released) return; this->released = 1; " + (keyPolicy.empty() ? std::string() : tag + "_key_free_all(&this->data); ") + "cplus_stl_ctl_current = this->policy; " + tree + "_free(&this->data); cplus_stl_ctl_current = -1; cplus_stl_owner_release(&this->owner, &e); }\n"
          "};\n";
  if (std::find(generated.begin(), generated.end(), code) == generated.end())
    generated.push_back(std::move(code));
  return tag;
}

std::vector<size_t> templateCommas(const std::vector<Token> &tokens,
                                   size_t begin, size_t end) {
  std::vector<size_t> commas;
  int depth = 0;
  for (size_t i = begin; i < end; ++i) {
    if (punct(tokens, i, "<")) ++depth;
    else if (punct(tokens, i, ">")) --depth;
    else if (punct(tokens, i, ",") && depth == 0) commas.push_back(i);
  }
  return commas;
}

void appendGenerated(std::vector<std::string> &generated, std::string code) {
  if (std::find(generated.begin(), generated.end(), code) == generated.end())
    generated.push_back(std::move(code));
}

std::string ctlDefine(const std::string &tag, const std::string &type,
                      const std::string &header,
                      const std::string &before = "",
                      const std::string &after = "") {
  return "typedef " + type + " " + tag + "_element;\n" + before +
         "#define T " + tag + "_element\n"
         "#define POD\n"
         "#pragma push_macro(\"malloc\")\n"
         "#pragma push_macro(\"calloc\")\n"
         "#pragma push_macro(\"realloc\")\n"
         "#pragma push_macro(\"free\")\n"
         "#undef malloc\n#undef calloc\n#undef realloc\n#undef free\n"
         "#define CTL_MALLOC(...) cplus_stl_ctl_alloc(__VA_ARGS__)\n"
         "#define CTL_CALLOC(...) cplus_stl_ctl_calloc(__VA_ARGS__)\n"
         "#define CTL_REALLOC(...) cplus_stl_ctl_realloc(__VA_ARGS__)\n"
         "#define CTL_FREE(...) cplus_stl_ctl_dealloc(__VA_ARGS__)\n"
         "#include <ctl/" + header + ".h>\n"
         "#undef CTL_MALLOC\n"
         "#undef CTL_CALLOC\n"
         "#undef CTL_REALLOC\n"
         "#undef CTL_FREE\n"
         "#pragma pop_macro(\"free\")\n"
         "#pragma pop_macro(\"realloc\")\n"
         "#pragma pop_macro(\"calloc\")\n"
         "#pragma pop_macro(\"malloc\")\n"
         "#undef POD\n"
         "#undef T\n" + after;
}

struct CtlSequenceSpec {
  std::string name;
  std::string header;
  std::string prefix;
  std::string before;
  std::string init;
  std::string size;
  std::string push;
  std::string pop;
  std::string valueAt;
  std::string insert;
  std::string erase;
  std::string peek;
  int fixed = -1;
  bool bounded = false;
  bool frontPush = false;
  bool adaptor = false;
  bool compare = false;
  bool compareInit = true;
  bool reverseCompare = false;
  bool iteratorPop = false;
  bool frontOnly = false;
  bool keyed = false;
  bool multiKey = false;
  bool pointerFind = false;
  bool hash = false;
  int compareMode = 0;
  std::string access;
  std::string begin;
  std::string clear;
  std::string pushFront;
  std::string popFront;
  std::string valueFront;
  bool top = false;
  bool indexFind = false;
  std::string assign;
};

std::string renderCtlSequence(const std::vector<Token> &tokens, size_t begin,
                              size_t end, const CtlSequenceSpec &spec,
                              std::vector<std::string> &generated,
                              const std::string &filename,
                              DiagnosticEngine &diags, const Token &site,
                              const std::string *forcedType = nullptr,
                              const std::string *forcedPolicy = nullptr) {
  std::vector<size_t> commas = templateCommas(tokens, begin, end);

  /* Classify each template argument once.  A container takes, in order,
   *   <type>                     element or key type
   *   [<count>]                  fixed capacity for array / inplace_vector
   *   [<key>, <value>]           assoc value type
   *   [<policy>]                 arena | stack | data_stack | scope | pool
   *   [<variant>]                forward | unordered | flat | sorted | ...
   * Policy and variant are optional and may appear in either order, so
   * everything that is neither is treated as the memory policy. */
  std::string variant;
  if (!forcedType) {
    size_t typeArgs = spec.fixed >= 0 ? 1u : (spec.keyed ? 2u : 1u);
    std::vector<size_t> keep;
    for (size_t a = 0; a < commas.size(); ++a) {
      if (a + 1 < typeArgs) { keep.push_back(commas[a]); continue; }
      std::string word = spelling(tokens, commas[a] + 1,
                                  a + 1 < commas.size() ? commas[a + 1] : end);
      while (!word.empty() &&
             (word.back() == ' ' || word.back() == '\t' || word.back() == '\n'))
        word.pop_back();
      if (stlVariantName(word) && variant.empty()) variant = word;
      else keep.push_back(commas[a]);
    }
    commas = keep;
  }
  if (!forcedType && ((spec.fixed >= 0 && commas.size() != 1 && commas.size() != 2) ||
      (spec.fixed < 0 && commas.size() > 1))) {
    diags.error("std::" + spec.name + " has invalid template arguments",
                filename, site.line, site.column);
    return {};
  }
  size_t typeEnd = commas.empty() ? end : commas[0];
  std::string type = forcedType ? *forcedType :
                     renderType(tokens, begin, typeEnd, generated, filename, diags, site);
  size_t policyBegin = spec.fixed >= 0 ? (commas.size() == 2 ? commas[1] + 1 : end)
                                       : (commas.empty() ? end : commas[0] + 1);
  std::string policy = forcedPolicy ? *forcedPolicy :
                       policyName(tokens, forcedType ? begin : policyBegin, end, filename, diags, site);
  if (type.empty() || policy.empty()) return {};
  /* A managed string element in a set is stored as a pointer to a copy of its
   * text: the comparator below orders by content, and each copy is charged to
   * the element's own policy so the container's policy never pays for it. */
  std::string elementName = type;
  std::string elementPolicy;
  std::string elementSpelling;
  for (size_t k = begin; !forcedType && k < typeEnd; ++k)
    if (!trivia(tokens[k])) elementSpelling += tokens[k].text;
  if (spec.keyed && !forcedType && type.rfind("__cplus_stl_string_", 0) == 0) {
    elementPolicy = type.substr(std::string("__cplus_stl_string_").size());
    type = "const char *";
  }
  if (type.rfind("__cplus_stl_", 0) == 0 &&
      type.find("string_view") == std::string::npos &&
      type.find("_span_") == std::string::npos) {
    diags.error("nested owning STL values are not supported in std::" + spec.name,
                filename, site.line, site.column);
    return {};
  }
  /* A variant selects the concrete container (list<int, arena, forward>). */
  CtlSequenceSpec container = spec;
  if (!variant.empty()) {
    std::string mapped = variantContainer(container.name, variant);
    if (mapped.empty()) {
      diags.error("container '" + container.name + "' has no '" + variant +
                      "' variant; name the container explicitly instead",
                  filename, site.line, site.column);
      return {};
    }
    container.name = mapped;
  }
  std::string tag = "__cplus_stl_" + container.name + "_" +
                    identifier(elementName + "_" + (container.fixed >= 0 ? std::to_string(container.fixed) + "_" : "") + policy);
  std::string ctl = container.prefix + tag + "_element";
  std::string it = ctl + "_it";
  auto expand = [&ctl](std::string text) {
    const std::string marker = "%CTL%";
    size_t pos = 0;
    while ((pos = text.find(marker, pos)) != std::string::npos) {
      text.replace(pos, marker.size(), ctl);
      pos += ctl.size();
    }
    return text;
  };
  std::string init = expand(container.init);
  if (container.compare && init.empty()) init = tag + "_compare";
  std::string size = expand(container.size);
  std::string capacityCheck;
  if (container.name == "bit_vector")
    capacityCheck = "if (!cplus_stl_ctl_can_alloc(sizeof(" + ctl + "_node))) { cplus_stl_ctl_current = -1; return -1; } ";
  std::string push = capacityCheck + expand(container.push);
  std::string pop = expand(container.pop);
  std::string valueAt = expand(container.valueAt);
  std::string insert = capacityCheck + expand(container.insert);
  std::string erase = expand(container.erase);
  std::string access = expand(container.access);
  std::string beginExpr = expand(container.begin);
  std::string clear = expand(container.clear.empty() ? "%CTL%_clear(&s->value)" : container.clear);
  std::string pushFront = expand(container.pushFront);
  std::string popFront = expand(container.popFront);
  std::string valueFront = expand(container.valueFront);
  std::string before = container.before + (container.fixed >= 0 ? "#define N " + std::to_string(container.fixed) + "\n" : "");
  std::string after = container.name == "multiset" || container.name == "flat_multiset" ? "#undef CTL_SET_MULTI\n" : "";
  after += container.fixed >= 0 ? "#undef N\n" : "";
  if (container.hash) {
    if (!elementPolicy.empty()) {
      diags.error("hashed STL container element type '" + elementSpelling +
                      "' is not supported for hashing; use an ordered container such as std::set for a managed string element",
                  filename, site.line, site.column);
      return {};
    }
    if (!isFloatingKeyType(type) && !isIntegerKeyType(type)) {
      diags.error("hashed STL container element type '" + type +
                      "' is not supported for hashing; use an integer or floating-point scalar type",
                  filename, site.line, site.column);
      return {};
    }
    before += "static size_t " + tag + "_hash(" + type + " *value) { " +
              scalarHashBody(type, "*value") + " }\n"
              "static int " + tag + "_equal(" + type + " *a, " + type + " *b) { return *a == *b; }\n"
              "#define CTL_USET_HASH(value) " + tag + "_hash(value)\n";
    after += "#undef CTL_USET_HASH\n";
    init = tag + "_equal";
  }
  std::string code = ctlDefine(tag, type, container.header, before, after);
  if (container.compare) {
    if (!elementPolicy.empty())
      code += "static int " + tag + "_compare(" + type + " *a, " + type + " *b) { return strcmp(*a, *b) < 0; }\n";
    else if (container.compareMode == 2)
      code += "static int " + tag + "_compare(" + type + " *a, " + type + " *b) { return *a < *b; }\n";
    else {
      std::string first = container.reverseCompare ? "*a < *b" : "*a > *b";
      std::string second = container.reverseCompare ? "*a > *b" : "*a < *b";
      code += "static int " + tag + "_compare(" + type + " *a, " + type + " *b) { if (" + first + ") return 1; if (" + second + ") return -1; return 0; }\n";
    }
  }
  code += "typedef struct " + tag + "_state { " + ctl + " value; cplus_stl_owner owner; int policy; int released; } " + tag + "_state;\n";
  if (!elementPolicy.empty())
    code += "static const char *" + tag + "_elem_copy(const char *text) { Error e = Error(); size_t bytes; char *copy; if (text == (const char*)0) return (const char*)0; bytes = strlen(text) + 1u; copy = (char*)cplus_stl_alloc(" + policyCRef(elementPolicy) + ", bytes, 1u, &e); if (copy == (char*)0) return (const char*)0; memcpy(copy, text, bytes); return copy; }\n"
            "static void " + tag + "_elem_free(const char *text) { Error e = Error(); if (text == (const char*)0) return; cplus_stl_release(" + policyCRef(elementPolicy) + ", (void*)text, strlen(text) + 1u, &e); }\n"
            "static int " + tag + "_elem_equal(const char *a, const char *b) { if (a == b) return 1; if (a == (const char*)0 || b == (const char*)0) return 0; return strcmp(a, b) == 0; }\n"
            "static int " + tag + "_elem_same(" + type + " *a, " + type + " *b) { return " + tag + "_elem_equal(*a, *b); }\n"
            "static void " + tag + "_elem_free_all(" + tag + "_state *s) { " + it + " it; if (s == (" + tag + "_state*)0) return; for (it = " + ctl + "_begin(&s->value); !" + it + "_done(&it); " + it + "_next(&it)) " + tag + "_elem_free(*" + it + "_ref(&it)); }\n";
  code += "static " + tag + "_state *" + tag + "_create(void) { Error e = Error(); cplus_stl_mark mark = {0}; " + tag + "_state *s; mark = cplus_stl_enter(" + policyCRef(policy) + ", &e); if (mark.policy < 0) return (" + tag + "_state*)0; s = (" + tag + "_state*)cplus_stl_alloc(" + policyCRef(policy) + ", sizeof(" + tag + "_state), (size_t)_Alignof(" + tag + "_state), &e); if (s == (" + tag + "_state*)0) { cplus_stl_leave(" + policyCRef(policy) + ", mark, &e); return s; } memset(s, 0, sizeof(*s)); s->policy = " + policyCRef(policy) + "; if (cplus_stl_owner_init(&s->owner, " + policyCRef(policy) + ", mark, &e) != STDLIB_OK) return (" + tag + "_state*)0; cplus_stl_ctl_current = s->policy; s->value = " + ctl + "_init(" + (container.compare && !container.compareInit ? "" : init) + "); " + (container.compare ? "s->value.compare = " + tag + "_compare; " : "") + (elementPolicy.empty() ? std::string() : "s->value.equal = " + tag + "_elem_same; ") + "cplus_stl_ctl_current = -1; return s; }\n";
  code += "static size_t " + tag + "_impl_size(" + tag + "_state *s) { return s == (" + tag + "_state*)0 ? 0u : " + size + "; }\n";
  if (access.empty()) {
    code += "static " + type + " " + tag + "_impl_at(" + tag + "_state *s, size_t index) { " + it + " it; size_t i = 0u; cplus_stl_require(s != (" + tag + "_state*)0 && index < " + tag + "_impl_size(s), \"STL container index out of bounds\"); it = " + ctl + "_begin(&s->value); while (i < index) { " + it + "_next(&it); ++i; } return *" + it + "_ref(&it); }\n";
    code += "static void " + tag + "_impl_set(" + tag + "_state *s, size_t index, " + type + " value) { " + it + " it; size_t i = 0u; cplus_stl_require(s != (" + tag + "_state*)0 && index < " + tag + "_impl_size(s), \"STL container index out of bounds\"); it = " + ctl + "_begin(&s->value); while (i < index) { " + it + "_next(&it); ++i; } *" + it + "_ref(&it) = value; }\n";
  } else {
    code += "static " + type + " " + tag + "_impl_at(" + tag + "_state *s, size_t index) { cplus_stl_require(s != (" + tag + "_state*)0 && index < " + tag + "_impl_size(s), \"STL container index out of bounds\"); return " + access + "; }\n";
    code += "static void " + tag + "_impl_set(" + tag + "_state *s, size_t index, " + type + " value) { cplus_stl_require(s != (" + tag + "_state*)0 && index < " + tag + "_impl_size(s), \"STL container index out of bounds\"); " + (container.assign.empty() ? access + " = value;" : expand(container.assign) + ";") + " }\n";
  }
  if (container.fixed < 0 || container.bounded) {
    code += "static int " + tag + "_impl_push(" + tag + "_state *s, " + type + " value) { if (s == (" + tag + "_state*)0) return -1; if (cplus_stl_owner_extend(&s->owner) != STDLIB_OK) return -1; cplus_stl_ctl_current = s->policy; " + push + "; cplus_stl_ctl_current = -1; return 0; }\n";
    code += "static " + type + " " + tag + "_impl_pop(" + tag + "_state *s) { " + type + " zero = {0}; " + (container.iteratorPop ? it + " it; " : "") + "if (s == (" + tag + "_state*)0 || " + tag + "_impl_size(s) == 0u) return zero; " + (container.iteratorPop ? "it = " + ctl + "_begin(&s->value); " : "") + "zero = " + valueAt + "; cplus_stl_ctl_current = s->policy; " + pop + "; cplus_stl_ctl_current = -1; return zero; }\n";
    if (!container.adaptor) {
    if (container.keyed) {
      if (!elementPolicy.empty())
        code += "static int " + tag + "_impl_insert(" + tag + "_state *s, " + type + " value) { " + (container.multiKey ? "" : it + " it; ") + "const char *copy; if (s == (" + tag + "_state*)0) return -1; " + (container.multiKey ? "" : "it = " + ctl + "_find(&s->value, value); if (!" + it + "_done(&it)) return 0; ") + "if (cplus_stl_owner_extend(&s->owner) != STDLIB_OK) return -1; copy = " + tag + "_elem_copy(value); if (copy == (const char*)0) return -1; value = copy; cplus_stl_ctl_current = s->policy; " + insert + "; cplus_stl_ctl_current = -1; return 0; }\n";
      else
        code += "static int " + tag + "_impl_insert(" + tag + "_state *s, " + type + " value) { if (s == (" + tag + "_state*)0) return -1; if (cplus_stl_owner_extend(&s->owner) != STDLIB_OK) return -1; cplus_stl_ctl_current = s->policy; " + insert + "; cplus_stl_ctl_current = -1; return 0; }\n";
      if (container.multiKey)
        code += "static int " + tag + "_impl_erase(" + tag + "_state *s, " + type + " value) { if (s == (" + tag + "_state*)0) return 0; cplus_stl_ctl_current = s->policy; int removed = (int)" + erase + "; cplus_stl_ctl_current = -1; return removed; }\n";
      else if (container.pointerFind)
        code += "static int " + tag + "_impl_erase(" + tag + "_state *s, " + type + " value) { " + (elementPolicy.empty() ? std::string() : "const char *stored; ") + "if (s == (" + tag + "_state*)0) return 0; cplus_stl_ctl_current = s->policy; if (" + (elementPolicy.empty() ? ctl + "_find_value(&s->value, value)" : "(stored = *" + ctl + "_find_value(&s->value, value))") + " == (" + type + "*)0) { cplus_stl_ctl_current = -1; return 0; } " + erase + "; cplus_stl_ctl_current = -1; " + (elementPolicy.empty() ? std::string() : tag + "_elem_free(stored); ") + "return 1; }\n";
      else
        code += "static int " + tag + "_impl_erase(" + tag + "_state *s, " + type + " value) { " + it + " it; " + (elementPolicy.empty() ? std::string() : "const char *stored; ") + "if (s == (" + tag + "_state*)0) return 0; cplus_stl_ctl_current = s->policy; it = " + ctl + "_find(&s->value, value); if (" + it + "_done(&it)) { cplus_stl_ctl_current = -1; return 0; } " + (elementPolicy.empty() ? std::string() : "stored = *" + it + "_ref(&it); ") + erase + "; cplus_stl_ctl_current = -1; " + (elementPolicy.empty() ? std::string() : tag + "_elem_free(stored); ") + "return 1; }\n";
    } else {
    code += "static int " + tag + "_impl_insert(" + tag + "_state *s, size_t index, " + type + " value) { " + (container.indexFind ? "" : it + " it; ") + "size_t i = 0u; if (s == (" + tag + "_state*)0 || index > " + tag + "_impl_size(s)) return -1; if (cplus_stl_owner_extend(&s->owner) != STDLIB_OK) return -1; cplus_stl_ctl_current = s->policy; " + insert + "; cplus_stl_ctl_current = -1; return 0; }\n";
    code += "static int " + tag + "_impl_erase(" + tag + "_state *s, size_t index) { " + (container.indexFind ? "" : it + " it; ") + "size_t i = 0u; if (s == (" + tag + "_state*)0 || index >= " + tag + "_impl_size(s)) return -1; " + (container.indexFind ? "" : "it = " + ctl + "_begin(&s->value); while (i < index) { " + it + "_next(&it); ++i; } ") + "cplus_stl_ctl_current = s->policy; " + erase + "; cplus_stl_ctl_current = -1; return 0; }\n";
    }
    }
  }
  if (container.indexFind)
    code += "static long " + tag + "_impl_find(" + tag + "_state *s, " + type + " value) { size_t index; if (s == (" + tag + "_state*)0) return -1; for (index = 0u; index < " + tag + "_impl_size(s); ++index) { if (" + access + " == value) return (long)index; } return -1; }\n";
  else
  code += "static long " + tag + "_impl_find(" + tag + "_state *s, " + type + " value) { " + it + " it; size_t index = 0u; if (s == (" + tag + "_state*)0) return -1; it = " + (beginExpr.empty() ? ctl + "_begin(&s->value)" : beginExpr) + "; while (!" + it + "_done(&it)) { if (" + (elementPolicy.empty() ? "*" + it + "_ref(&it) == value" : tag + "_elem_equal(*" + it + "_ref(&it), value)") + ") return (long)index; " + it + "_next(&it); ++index; } return -1; }\n";
  code += "static int " + tag + "_impl_contains(" + tag + "_state *s, " + type + " value) { return " + tag + "_impl_find(s, value) >= 0; }\n";
  if (!container.adaptor && (container.fixed < 0 || container.bounded)) {
    if (container.keyed)
      code += "static int " + tag + "_impl_remove(" + tag + "_state *s, " + type + " value) { return " + tag + "_impl_erase(s, value); }\n";
    else
      code += "static int " + tag + "_impl_remove(" + tag + "_state *s, " + type + " value) { long index; int removed = 0; while ((index = " + tag + "_impl_find(s, value)) >= 0) { if (" + tag + "_impl_erase(s, (size_t)index) != 0) break; ++removed; } return removed; }\n";
  }
  code += "static void " + tag + "_impl_clear(" + tag + "_state *s) { if (s == (" + tag + "_state*)0) return; " + (elementPolicy.empty() ? std::string() : tag + "_elem_free_all(s); ") + "cplus_stl_ctl_current = s->policy; " + clear + "; cplus_stl_ctl_current = -1; }\n";
  code += "static void " + tag + "_impl_release(" + tag + "_state *s) { Error e = Error(); if (s == (" + tag + "_state*)0 || s->released) return; s->released = 1; " + (elementPolicy.empty() ? std::string() : tag + "_elem_free_all(s); ") + "cplus_stl_ctl_current = s->policy; " + ctl + "_free(&s->value); cplus_stl_ctl_current = -1; cplus_stl_owner_release(&s->owner, &e); }\n";
  if (container.frontPush) {
    code += "static int " + tag + "_impl_push_front(" + tag + "_state *s, " + type + " value) { if (s == (" + tag + "_state*)0) return -1; if (cplus_stl_owner_extend(&s->owner) != STDLIB_OK) return -1; cplus_stl_ctl_current = s->policy; " + pushFront + "; cplus_stl_ctl_current = -1; return 0; }\n";
    code += "static " + type + " " + tag + "_impl_pop_front(" + tag + "_state *s) { " + type + " zero = {0}; if (s == (" + tag + "_state*)0 || " + tag + "_impl_size(s) == 0u) return zero; zero = " + valueFront + "; cplus_stl_ctl_current = s->policy; " + popFront + "; cplus_stl_ctl_current = -1; return zero; }\n";
  }
  code += "class " + tag + " {\n  " + tag + "_state *data;\n  unsigned magic;\n"
          "  " + tag + "() { this->data = " + tag + "_create(); this->magic = 0x43504C53u; }\n"
          "  size_t size(void) { return " + tag + "_impl_size(this->data); }\n"
          "  size_t len(void) { return " + tag + "_impl_size(this->data); }\n"
          "  size_t length(void) { return " + tag + "_impl_size(this->data); }\n"
          "  bool empty(void) { return " + tag + "_impl_size(this->data) == 0u; }\n"
          "  bool is_empty(void) { return " + tag + "_impl_size(this->data) == 0u; }\n"
          "  bool is_full(void) { return " + (container.fixed >= 0 ? tag + "_impl_size(this->data) >= " + std::to_string(container.fixed) + "u" : "false") + "; }\n"
          "  " + type + " at(size_t index) { return " + tag + "_impl_at(this->data, index); }\n"
          "  " + type + " get(size_t index) { return " + tag + "_impl_at(this->data, index); }\n"
          "  void set(size_t index, " + type + " value) { " + tag + "_impl_set(this->data, index, value); }\n"
          "  " + type + " first(void) { return " + tag + "_impl_at(this->data, 0u); }\n"
          "  " + type + " last(void) { return " + tag + "_impl_at(this->data, " + tag + "_impl_size(this->data) - 1u); }\n"
          "  " + type + " front(void) { return " + tag + "_impl_at(this->data, 0u); }\n"
          "  " + type + " back(void) { return " + tag + "_impl_at(this->data, " + tag + "_impl_size(this->data) - 1u); }\n"
          "  " + type + " peek(void) { return " + tag + "_impl_at(this->data, " + (container.peek == "last" ? tag + "_impl_size(this->data) - 1u" : "0u") + "); }\n"
          "  bool contains(" + type + " value) { return " + tag + "_impl_contains(this->data, value) != 0; }\n"
          "  bool has(" + type + " value) { return " + tag + "_impl_contains(this->data, value) != 0; }\n"
          "  long find(" + type + " value) { return " + tag + "_impl_find(this->data, value); }\n"
          "  void clear(void) { " + tag + "_impl_clear(this->data); }\n"
          "  void drop(void) { " + tag + "_impl_release(this->data); this->data = (" + tag + "_state*)0; this->magic = 0u; }\n";
  if (container.fixed < 0 || container.bounded) {
    code += "  int push(" + type + " value) { return " + tag + "_impl_push(this->data, value); }\n"
            "  int add(" + type + " value) { return " + tag + "_impl_push(this->data, value); }\n";
    code += "  " + type + " pop(void) { return " + tag + "_impl_pop(this->data); }\n";
    if (!container.frontOnly) {
      code += "  int push_back(" + type + " value) { return this->push(value); }\n"
              "  " + type + " pop_back(void) { return this->pop(); }\n"
              "  int remove_back(void) { if (" + tag + "_impl_size(this->data) == 0u) return 0; " + tag + "_impl_pop(this->data); return 1; }\n";
    }
    if (!container.adaptor) {
      if (container.keyed)
        code += "  int insert(" + type + " value) { return " + tag + "_impl_insert(this->data, value); }\n"
                "  int erase(" + type + " value) { return " + tag + "_impl_erase(this->data, value); }\n";
      else
        code += "  int insert(size_t index, " + type + " value) { return " + tag + "_impl_insert(this->data, index, value); }\n"
                "  int erase(size_t index) { return " + tag + "_impl_erase(this->data, index); }\n";
      code += "  int remove(" + type + " value) { return " + tag + "_impl_remove(this->data, value); }\n";
    }
    if (!container.frontPush && !container.keyed && !container.adaptor) {
      code += "  int push_front(" + type + " value) { return this->insert(0u, value); }\n"
              "  " + type + " pop_front(void) { " + type + " v = this->at(0u); this->erase(0u); return v; }\n"
              "  int remove_front(void) { if (" + tag + "_impl_size(this->data) == 0u) return 0; this->erase(0u); return 1; }\n";
    }
  } else {
    code += "  void fill(" + type + " value) { if (this->data != (" + tag + "_state*)0) " + ctl + "_fill(&this->data->value, value); }\n";
  }
  if (container.frontPush) {
    code += "  int push_front(" + type + " value) { return " + tag + "_impl_push_front(this->data, value); }\n"
            "  " + type + " pop_front(void) { return " + tag + "_impl_pop_front(this->data); }\n"
            "  int remove_front(void) { if (" + tag + "_impl_size(this->data) == 0u) return 0; " + tag + "_impl_pop_front(this->data); return 1; }\n";
  }
  if (container.keyed)
    code += "  " + type + " min(void) { return this->first(); }\n"
            "  " + type + " max(void) { return this->last(); }\n";
  if (container.name == "queue")
    code += "  int enqueue(" + type + " value) { return this->push(value); }\n"
            "  " + type + " dequeue(void) { return this->pop(); }\n";
  if (container.top)
    code += "  " + type + " top(void) { return " + (container.name == "stack" ? "this->last()" : tag + "_impl_at(this->data, 0u)") + "; }\n";
  code += "  int swap(" + tag + " *other) { " + tag + "_state *t; if (other == (" + tag + "*)0) return -1; t = this->data; this->data = other->data; other->data = t; return 0; }\n";
  if (!container.keyed && !container.adaptor && (container.fixed < 0 || container.bounded))
    code += "  int resize(size_t n, " + type + " value) { while (" + tag + "_impl_size(this->data) > n) " + tag + "_impl_pop(this->data); while (" + tag + "_impl_size(this->data) < n) { if (" + tag + "_impl_push(this->data, value) != 0) return -1; } return 0; }\n"
            "  int emplace_back(" + type + " value) { return this->push(value); }\n";
  if (container.name == "priority_queue")
    code += "  " + type + " max(void) { return this->top(); }\n";
  code += "};\n";
  appendGenerated(generated, std::move(code));
  return tag;
}

std::string renderBorrowedView(const std::vector<Token> &tokens, size_t begin,
                               size_t end, const std::string &name,
                               std::vector<std::string> &generated,
                               const std::string &filename, DiagnosticEngine &diags,
                               const Token &site) {
  int depth = 0;
  for (size_t i = begin; i < end; ++i) {
    if (punct(tokens, i, "<")) ++depth;
    else if (punct(tokens, i, ">")) --depth;
    else if (punct(tokens, i, ",") && depth == 0) {
      diags.error("std::" + name + " is a borrowed view and takes no memory policy",
                  filename, site.line, site.column);
      return {};
    }
  }
  bool stringView = name == "string_view";
  std::string type = stringView ? "char" :
      renderType(tokens, begin, end, generated, filename, diags, site);
  if (type.empty()) return {};
  if (!stringView && type.rfind("__cplus_stl_", 0) == 0) {
    diags.error("nested owning STL values are not supported in std::span", filename,
                site.line, site.column);
    return {};
  }
  std::string tag = "__cplus_stl_" + name + "_" + identifier(type);
  std::string code = "class " + tag + " {\n  " +
      (stringView ? "const char *elements;\n  size_t length;" : type + " *elements;\n  size_t length;") +
      "\n  " + tag + "(" + (stringView ? "const char *text" : type + " *values, size_t count") +
      ") { " + (stringView ? "this->elements = text; this->length = text == (const char*)0 ? 0u : strlen(text);" :
                              "this->elements = values; this->length = values == (" + type + "*)0 ? 0u : count;") + " }\n"
      "  size_t size(void) { return this->length; }\n"
      "  size_t len(void) { return this->length; }\n"
      "  size_t length(void) { return this->length; }\n"
      "  bool empty(void) { return this->length == 0u; }\n"
      "  bool is_empty(void) { return this->length == 0u; }\n"
      "  int is_full(void) { return 0; }\n";
  if (stringView) {
    code += "  char at(size_t index) { cplus_stl_require(index < this->length, \"view index out of bounds\"); return this->elements[index]; }\n"
            "  char get(size_t index) { return this->at(index); }\n"
            "  char first(void) { return this->at(0u); }\n"
            "  char last(void) { return this->at(this->length - 1u); }\n"
            "  char front(void) { return this->at(0u); }\n"
            "  char back(void) { return this->at(this->length - 1u); }\n"
            "  char peek(void) { return this->at(0u); }\n"
            "  long find(const char *text) { size_t i; size_t n; if (text == (const char*)0) return -1; n = strlen(text); if (n > this->length) return -1; for (i = 0u; i + n <= this->length; ++i) { if (memcmp(this->elements + i, text, n) == 0) return (long)i; } return -1; }\n"
            "  int contains(const char *text) { return this->find(text) >= 0; }\n"
            "  int starts_with(const char *text) { size_t n; if (text == (const char*)0) return 0; n = strlen(text); if (n > this->length) return 0; return memcmp(this->elements, text, n) == 0; }\n"
            "  int ends_with(const char *text) { size_t n; if (text == (const char*)0) return 0; n = strlen(text); if (n > this->length) return 0; return memcmp(this->elements + this->length - n, text, n) == 0; }\n"
            "  const char *c_str(void) { return this->elements == (const char*)0 ? \"\" : this->elements; }\n"
            "  const char *data(void) { return this->elements; }\n";
  } else {
    code += "  " + type + " at(size_t index) { cplus_stl_require(index < this->length, \"view index out of bounds\"); return this->elements[index]; }\n"
            "  " + type + " get(size_t index) { return this->at(index); }\n"
            "  void set(size_t index, " + type + " value) { cplus_stl_require(index < this->length, \"view index out of bounds\"); this->elements[index] = value; }\n"
            "  " + type + " first(void) { return this->at(0u); }\n"
            "  " + type + " last(void) { return this->at(this->length - 1u); }\n"
            "  " + type + " front(void) { return this->at(0u); }\n"
            "  " + type + " back(void) { return this->at(this->length - 1u); }\n"
            "  " + type + " peek(void) { return this->at(0u); }\n"
            "  long find(" + type + " value) { size_t i; for (i = 0u; i < this->length; ++i) { if (this->elements[i] == value) return (long)i; } return -1; }\n"
            "  int contains(" + type + " value) { return this->find(value) >= 0; }\n"
            "  " + type + " *data(void) { return this->elements; }\n";
  }
  code += "  void drop(void) { this->elements = (" +
      (stringView ? "const char*" : type + "*") + ")0; this->length = 0u; }\n};\n";
  appendGenerated(generated, std::move(code));
  return tag;
}

std::string renderFixedSequence(const std::vector<Token> &tokens, size_t begin,
                                size_t end, const std::string &name,
                                const std::string &header,
                                const std::string &prefix,
                                std::vector<std::string> &generated,
                                const std::string &filename,
                                DiagnosticEngine &diags, const Token &site) {
  std::vector<size_t> commas = templateCommas(tokens, begin, end);
  if (commas.size() != 1 && commas.size() != 2) {
    diags.error("std::" + name + " requires an element type and fixed capacity",
                filename, site.line, site.column);
    return {};
  }
  std::string type = renderType(tokens, begin, commas[0], generated, filename,
                                diags, site);
  std::string count = spelling(tokens, commas[0] + 1,
                               commas.size() == 2 ? commas[1] : end);
  std::string policy = policyName(tokens, commas.size() == 2 ? commas[1] + 1 : end,
                                  end, filename, diags, site);
  if (count.empty() || !std::all_of(count.begin(), count.end(),
                                    [](unsigned char c) { return std::isdigit(c); }) ||
      count == "0") {
    diags.error("std::" + name + " capacity must be a positive integer literal",
                filename, site.line, site.column);
    return {};
  }
  if (type.rfind("__cplus_stl_", 0) == 0 && type.find("string_view") == std::string::npos && type.find("_span_") == std::string::npos) {
    diags.error("nested owning STL values are not supported in std::" + name,
                filename, site.line, site.column);
    return {};
  }
  // The digit string is already validated; its range is not. A capacity the
  // fixed-size lowering cannot hold is a diagnostic, never an exception.
  unsigned long long parsedCapacity = 0;
  bool capacityOverflow = false;
  for (char c : count) {
    parsedCapacity =
        parsedCapacity * 10u + static_cast<unsigned long long>(c - '0');
    if (parsedCapacity >
        static_cast<unsigned long long>(std::numeric_limits<int>::max())) {
      capacityOverflow = true;
      break;
    }
  }
  if (capacityOverflow) {
    diags.error("std::" + name + " capacity " + count +
                    " is out of range (maximum " +
                    std::to_string(std::numeric_limits<int>::max()) + ")",
                filename, site.line, site.column);
    return {};
  }
  int fixed = static_cast<int>(parsedCapacity);
  CtlSequenceSpec spec;
  spec.name = name;
  spec.header = header;
  spec.prefix = prefix + count + "_";
  spec.size = "%CTL%_size(&s->value)";
  spec.fixed = fixed;
  spec.bounded = name == "inplace_vector";
  if (spec.bounded) {
    spec.push = "if (%CTL%_size(&s->value) >= " + std::to_string(fixed) + "u) { cplus_stl_ctl_current = -1; return -1; } %CTL%_push_back(&s->value, value)";
    spec.pop = "%CTL%_pop_back(&s->value)";
    spec.valueAt = "*%CTL%_back(&s->value)";
    spec.insert = "if (index > %CTL%_size(&s->value) || %CTL%_size(&s->value) >= " + std::to_string(fixed) + "u) { cplus_stl_ctl_current = -1; return -1; } %CTL%_insert_index(&s->value, index, value)";
    spec.erase = "%CTL%_erase_index(&s->value, index)";
  }
  return renderCtlSequence(tokens, begin, end, spec, generated, filename, diags, site);
}

std::string renderBitVector(const std::vector<Token> &tokens, size_t begin,
                            size_t end, std::vector<std::string> &generated,
                            const std::string &filename, DiagnosticEngine &diags,
                            const Token &site) {
  CtlSequenceSpec spec;
  spec.name = "bit_vector";
  spec.header = "list";
  spec.prefix = "list_";
  spec.size = "s->value.size";
  spec.push = "%CTL%_push_back(&s->value, value)";
  spec.pop = "%CTL%_pop_back(&s->value)";
  spec.valueAt = "*%CTL%_back(&s->value)";
  spec.insert = "if (index == s->value.size) { %CTL%_push_back(&s->value, value); } else { it = %CTL%_begin(&s->value); while (i < index) { %CTL%_it_next(&it); ++i; } %CTL%_insert(&it, value); }";
  spec.erase = "%CTL%_erase(&it)";
  std::string type = "bool";
  std::string policy = policyName(tokens, begin, end, filename, diags, site);
  if (policy.empty()) return {};
  return renderCtlSequence(tokens, begin, end, spec, generated, filename, diags,
                          site, &type, &policy);
}

struct ResolvedPolicyVariant {
  size_t typeEnd = 0;
  std::string policy = "data_stack";
  std::string effectiveName;
  bool ok = true;
};

static ResolvedPolicyVariant resolvePolicyAndVariant(
    const std::vector<Token> &tokens, size_t begin, size_t end,
    size_t numTypeArgs, const std::string &baseName,
    const std::string &filename, DiagnosticEngine &diags, const Token &site) {
  ResolvedPolicyVariant res;
  res.typeEnd = end;
  res.effectiveName = baseName;
  std::vector<size_t> commas = templateCommas(tokens, begin, end);
  if (commas.size() < numTypeArgs)
    return res;

  res.typeEnd = commas[numTypeArgs - 1];
  std::string policyWord;
  std::string variantWord;
  for (size_t a = numTypeArgs - 1; a < commas.size(); ++a) {
    size_t argEnd = (a + 1 < commas.size()) ? commas[a + 1] : end;
    std::string word = stripTypePrefix(spelling(tokens, commas[a] + 1, argEnd));
    if (word.empty()) continue;
    if (stlVariantName(word) && variantWord.empty()) {
      variantWord = word;
    } else if (policyWord.empty()) {
      policyWord = word;
      std::string checked = policyName(tokens, commas[a] + 1, argEnd, filename, diags, site);
      if (checked.empty()) { res.ok = false; return res; }
      res.policy = checked;
    } else {
      diags.error("std::" + baseName + " has invalid template arguments",
                  filename, site.line, site.column);
      res.ok = false;
      return res;
    }
  }
  if (!variantWord.empty()) {
    std::string mapped = variantContainer(baseName, variantWord);
    if (mapped.empty()) {
      diags.error("container '" + baseName + "' has no '" + variantWord +
                      "' variant; name the container explicitly instead",
                  filename, site.line, site.column);
      res.ok = false;
      return res;
    }
    res.effectiveName = mapped;
  }
  return res;
}

std::string renderType(const std::vector<Token> &tokens, size_t begin, size_t end,
                       std::vector<std::string> &generated,
                       const std::string &filename, DiagnosticEngine &diags,
                       const Token &site) {
  size_t limit = end;
  begin = next(tokens, begin);
  end = limit;
  while (end > begin && trivia(tokens[end - 1])) --end;
  size_t name = begin;
  if (tokens[name].kind == TokKind::Identifier && tokens[name].text == "std" &&
      punct(tokens, next(tokens, name + 1), "::"))
    name = next(tokens, name + 2);
  if (name >= end || tokens[name].kind != TokKind::Identifier) return spelling(tokens, begin, end);
  size_t open = next(tokens, name + 1);
  if (open >= end || !punct(tokens, open, "<")) return spelling(tokens, begin, end);
  int depth = 0;
  size_t close = open;
  for (; close < end; ++close) {
    if (punct(tokens, close, "<")) ++depth;
    else if (punct(tokens, close, ">") && --depth == 0) break;
  }
  if (close >= end) return spelling(tokens, begin, end);
  if (tokens[name].text == "vector")
    return renderVector(tokens, open + 1, close, generated, filename, diags, site);
  if (tokens[name].text == "string")
    return renderString(tokens, open + 1, close, generated, filename, diags, site);
  if (tokens[name].text == "datastack")
    return renderDataStackApi(tokens, open + 1, close, generated, filename, diags, site);
  if (tokens[name].text == "pool")
    return renderPoolApi(tokens, open + 1, close, generated, filename, diags, site);

  if (tokens[name].text == "map" || tokens[name].text == "unordered_map" ||
      tokens[name].text == "flat_map" || tokens[name].text == "flat_multimap" ||
      tokens[name].text == "swiss_map" || tokens[name].text == "hash_map") {
    ResolvedPolicyVariant rv = resolvePolicyAndVariant(
        tokens, open + 1, close, 2, tokens[name].text, filename, diags, site);
    if (!rv.ok) return {};
    return renderMap(tokens, open + 1, rv.typeEnd, generated, filename, diags, site,
                     rv.effectiveName, &rv.policy);
  }
  if (tokens[name].text == "span" || tokens[name].text == "string_view")
    return renderBorrowedView(tokens, open + 1, close, tokens[name].text,
                              generated, filename, diags, site);
  if (tokens[name].text == "bit_vector")
    return renderBitVector(tokens, open + 1, close, generated, filename, diags, site);
  if (tokens[name].text == "array")
    return renderFixedSequence(tokens, open + 1, close, "array", "array", "arr",
                               generated, filename, diags, site);
  if (tokens[name].text == "inplace_vector")
    return renderFixedSequence(tokens, open + 1, close, "inplace_vector",
                               "inplace_vector", "inplace_vec", generated,
                               filename, diags, site);
  if (tokens[name].text == "set" || tokens[name].text == "multiset" ||
      tokens[name].text == "flat_set" || tokens[name].text == "flat_multiset" ||
      tokens[name].text == "btree_set" || tokens[name].text == "unordered_set") {
    ResolvedPolicyVariant rv = resolvePolicyAndVariant(
        tokens, open + 1, close, 1, tokens[name].text, filename, diags, site);
    if (!rv.ok) return {};
    CtlSequenceSpec spec;
    spec.name = rv.effectiveName;
    spec.keyed = true;
    spec.iteratorPop = true;
    spec.size = "s->value.size";
    spec.push = "%CTL%_insert(&s->value, value)";
    spec.valueAt = "*%CTL%_it_ref(&it)";
    spec.insert = "%CTL%_insert(&s->value, value)";
    spec.erase = "%CTL%_erase(&s->value, value)";
    if (spec.name == "set") {
      spec.header = "set";
      spec.prefix = "set_";
      spec.compare = true;
      spec.compareMode = 2;
    } else if (spec.name == "multiset" || spec.name == "flat_multiset") {
      spec.header = "set";
      spec.multiKey = true;
      spec.prefix = "set_";
      spec.compare = true;
      spec.compareMode = 2;
      spec.before = "#define CTL_SET_MULTI\n";
      spec.push = "%CTL%_insert_multi(&s->value, value)";
      spec.insert = "%CTL%_insert_multi(&s->value, value)";
    } else if (spec.name == "flat_set") {
      spec.header = "set";
      spec.prefix = "set_";
      spec.compare = true;
      spec.compareMode = 2;
    } else if (spec.name == "btree_set") {
      spec.header = "btree_set";
      spec.prefix = "btset_";
      spec.compare = true;
      spec.pointerFind = true;
    } else {
      spec.header = "unordered_set";
      spec.prefix = "uset_";
      spec.hash = true;
    }
    spec.pop = spec.multiKey ? "%CTL%_erase_it(&it)" : "%CTL%_erase(&s->value, zero)";
    if (spec.multiKey) spec.erase = "%CTL%_erase_key(&s->value, value)";
    return renderCtlSequence(tokens, open + 1, rv.typeEnd, spec, generated, filename,
                             diags, site, nullptr, &rv.policy);
  }
  if (tokens[name].text == "deque" || tokens[name].text == "list" ||
      tokens[name].text == "forward_list" || tokens[name].text == "stack" ||
      tokens[name].text == "queue" ||
      tokens[name].text == "priority_queue" || tokens[name].text == "hive") {
    ResolvedPolicyVariant rv = resolvePolicyAndVariant(
        tokens, open + 1, close, 1, tokens[name].text, filename, diags, site);
    if (!rv.ok) return {};
    CtlSequenceSpec spec;
    spec.name = rv.effectiveName;
    spec.adaptor = spec.name == "stack" || spec.name == "queue" ||
                   spec.name == "priority_queue";
    if (spec.name == "forward_list") {
      spec.frontOnly = true;
      spec.header = "forward_list";
      spec.prefix = "slist_";
      spec.size = "%CTL%_size(&s->value)";
      spec.push = "%CTL%_push_front(&s->value, value)";
      spec.pop = "%CTL%_pop_front(&s->value)";
      spec.valueAt = "*%CTL%_front(&s->value)";
      spec.insert = "if (index == 0u) { %CTL%_push_front(&s->value, value); } else { it = %CTL%_begin(&s->value); while (i + 1u < index) { %CTL%_it_next(&it); ++i; } %CTL%_insert_after(&it, value); }";
      spec.erase = "if (index == 0u) { %CTL%_pop_front(&s->value); } else { it = %CTL%_begin(&s->value); while (i + 1u < index) { %CTL%_it_next(&it); ++i; } %CTL%_erase_after(&s->value, it.node); }";
      spec.frontPush = true;
      spec.pushFront = "%CTL%_push_front(&s->value, value)";
      spec.popFront = "%CTL%_pop_front(&s->value)";
      spec.valueFront = "*%CTL%_front(&s->value)";
    } else if (spec.name == "deque" || spec.name == "list") {
      spec.header = spec.name;
      spec.prefix = spec.name == "deque" ? "deq_" : "list_";
      spec.size = "s->value.size";
      spec.push = "%CTL%_push_back(&s->value, value)";
      spec.pop = "%CTL%_pop_back(&s->value)";
      spec.valueAt = "*%CTL%_back(&s->value)";
      spec.insert = "if (index == s->value.size) { %CTL%_push_back(&s->value, value); } else { it = %CTL%_begin(&s->value); while (i < index) { %CTL%_it_next(&it); ++i; } %CTL%_insert(&it, value); }";
      spec.erase = "%CTL%_erase(&it)";
      spec.frontPush = true;
      spec.pushFront = "%CTL%_push_front(&s->value, value)";
      spec.popFront = "%CTL%_pop_front(&s->value)";
      spec.valueFront = "*%CTL%_front(&s->value)";
    } else if (spec.name == "stack" || spec.name == "queue") {
      spec.header = spec.name;
      spec.prefix = spec.name + "_";
      spec.size = "s->value.size";
      spec.push = "%CTL%_push(&s->value, value)";
      spec.pop = "%CTL%_pop(&s->value)";
      spec.valueAt = spec.name == "stack" ? "*%CTL%_top(&s->value)" :
                                           "*%CTL%_front(&s->value)";
      spec.access = "*%CTL%___AT(&s->value, index)";
      spec.begin = "%CTL%___BEGIN(&s->value)";
      spec.clear = "%CTL%___CLEAR(&s->value)";
      if (spec.name == "stack") spec.top = true;
    } else if (spec.name == "priority_queue") {
      spec.header = "priority_queue";
      spec.prefix = "pqu_";
      spec.init = "0";
      spec.compare = true;
      spec.reverseCompare = true;
      spec.size = "s->value.size";
      spec.push = "%CTL%_push(&s->value, value)";
      spec.pop = "%CTL%_pop(&s->value)";
      spec.valueAt = "*%CTL%_top(&s->value)";
      spec.access = "*%CTL%___AT(&s->value, index)";
      spec.begin = "%CTL%___BEGIN(&s->value)";
      spec.clear = "%CTL%___CLEAR(&s->value)";
      spec.top = true;
    } else {
      spec.header = "hive";
      spec.prefix = "hive_";
      spec.compare = true;
      spec.compareInit = false;
      spec.size = "%CTL%_size(&s->value)";
      spec.push = "%CTL%_insert(&s->value, value)";
      spec.pop = "%CTL%_erase_it(&it)";
      spec.iteratorPop = true;
      spec.valueAt = "*%CTL%_it_ref(&it)";
      spec.insert = "%CTL%_insert(&s->value, value)";
      spec.erase = "%CTL%_erase_it(&it)";
    }
    return renderCtlSequence(tokens, open + 1, rv.typeEnd, spec, generated, filename,
                             diags, site, nullptr, &rv.policy);
  }
  return spelling(tokens, begin, end);
}

void rewriteInsertBracedPairs(std::vector<Token> &tokens) {
  for (size_t i = 0; i < tokens.size(); ++i) {
    if (tokens[i].kind != TokKind::Identifier || tokens[i].text != "insert")
      continue;
    size_t prev = i;
    while (prev > 0 && trivia(tokens[prev - 1])) --prev;
    if (prev == 0 || (!punct(tokens, prev - 1, ".") && !punct(tokens, prev - 1, "->")))
      continue;
    size_t lp = next(tokens, i + 1);
    if (!punct(tokens, lp, "("))
      continue;
    size_t lb = next(tokens, lp + 1);
    if (!punct(tokens, lb, "{"))
      continue;
    int bdepth = 0;
    size_t rb = lb;
    for (; rb < tokens.size(); ++rb) {
      if (punct(tokens, rb, "{")) ++bdepth;
      else if (punct(tokens, rb, "}") && --bdepth == 0) break;
    }
    if (rb >= tokens.size())
      continue;
    size_t rp = next(tokens, rb + 1);
    if (!punct(tokens, rp, ")"))
      continue;
    tokens.erase(tokens.begin() + static_cast<ptrdiff_t>(rb));
    tokens.erase(tokens.begin() + static_cast<ptrdiff_t>(lb));
  }
}

} // namespace

struct TemplateParam {
  bool isType = true;
  std::string typeName;
  std::string name;
};

struct FunctionTemplate {
  std::string name;
  std::vector<TemplateParam> params;
  std::vector<Token> tokens;
  std::string ownerClass; ///< set when declared inside a class body
};

/// A `template <typename T> class|struct Name { ... };` declaration, kept as
/// written so each use can be monomorphised by token substitution.
struct ClassTemplate {
  std::string name;
  std::vector<TemplateParam> params;
  std::vector<Token> tokens; ///< from the class/struct keyword through `}`
};

static bool isIdentTok(const Token &t, const char *s) {
  return t.kind == TokKind::Identifier && t.text == s;
}

static std::string mangleTemplateName(const std::string &name, const std::vector<std::string> &args) {
  std::string out = name + "__cpt";
  for (const auto &a : args) {
    out += "_";
    for (unsigned char c : a) {
      if (std::isalnum(c)) out += (char)c;
      else out += '_';
    }
  }
  return out;
}

/// A parameter or declared type split into the pieces template deduction needs:
/// the written type name, its template arguments, and any `*`/`&` suffix.
struct TypeNode {
  std::string name;
  std::vector<TypeNode> args;
  std::string suffix;
};

static bool scalarTypeWord(const std::string &word) {
  static const std::set<std::string> prim = {"int","char","float","double","void","long","short","signed","unsigned","size_t","bool","_Bool",
    "int8_t","uint8_t","int16_t","uint16_t","int32_t","uint32_t","int64_t","uint64_t","ssize_t","ptrdiff_t","intptr_t","uintptr_t"};
  return prim.count(word) != 0;
}

static void skipTypeSpaces(const std::string &text, size_t &pos) {
  while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\t' ||
                               text[pos] == '\n' || text[pos] == '\r'))
    ++pos;
}

/// Parse `name[<arg, ...>][*&]` into a node so a policy-container pattern and a
/// declared argument type can be compared structurally.
static bool parseTypeNode(const std::string &text, size_t &pos, TypeNode &node) {
  skipTypeSpaces(text, pos);
  std::string name;
  for (;;) {
    size_t start = pos;
    while (pos < text.size() &&
           (std::isalnum((unsigned char)text[pos]) || text[pos] == '_'))
      ++pos;
    if (pos == start) break;
    if (!name.empty()) name += ' ';
    name += text.substr(start, pos - start);
    if (pos + 1 < text.size() && text[pos] == ':' && text[pos + 1] == ':') {
      pos += 2;
      name += "::";
      continue;
    }
    size_t after = pos;
    skipTypeSpaces(text, pos);
    if (pos < text.size() &&
        (std::isalnum((unsigned char)text[pos]) || text[pos] == '_'))
      continue;
    pos = after;
    break;
  }
  if (name.empty()) return false;
  node.name = name;
  skipTypeSpaces(text, pos);
  if (pos < text.size() && text[pos] == '<') {
    ++pos;
    for (;;) {
      TypeNode arg;
      if (!parseTypeNode(text, pos, arg)) return false;
      node.args.push_back(arg);
      skipTypeSpaces(text, pos);
      if (pos < text.size() && text[pos] == ',') { ++pos; continue; }
      break;
    }
    skipTypeSpaces(text, pos);
    if (pos >= text.size() || text[pos] != '>') return false;
    ++pos;
  }
  while (pos < text.size() && (text[pos] == '*' || text[pos] == '&')) {
    node.suffix += text[pos];
    ++pos;
  }
  return true;
}

static bool parseTypeText(const std::string &text, TypeNode &node) {
  size_t pos = 0;
  if (!parseTypeNode(text, pos, node)) return false;
  skipTypeSpaces(text, pos);
  return pos == text.size();
}

static std::string renderTypeNode(const TypeNode &node) {
  std::string out = node.name;
  if (!node.args.empty()) {
    out += "<";
    for (size_t i = 0; i < node.args.size(); ++i) {
      if (i != 0) out += ",";
      out += renderTypeNode(node.args[i]);
    }
    out += ">";
  }
  return out + node.suffix;
}

static bool typeMentionsParam(const TypeNode &node, const std::string &paramName) {
  if (node.name == paramName) return true;
  for (const TypeNode &arg : node.args)
    if (typeMentionsParam(arg, paramName)) return true;
  return false;
}

/// Bind `paramName` by matching the parameter pattern against the declared type
/// of the argument.  A trailing `&`/`*` on either side does not take part: a
/// container parameter is passed by reference, and callers may pass an address.
static bool matchTypeParam(const TypeNode &pattern, const TypeNode &concrete,
                           const std::string &paramName, std::string &binding) {
  if (pattern.name == paramName && pattern.args.empty()) {
    TypeNode rest = concrete;
    if (!pattern.suffix.empty() && rest.suffix.size() >= pattern.suffix.size() &&
        rest.suffix.compare(rest.suffix.size() - pattern.suffix.size(),
                            pattern.suffix.size(), pattern.suffix) == 0)
      rest.suffix.resize(rest.suffix.size() - pattern.suffix.size());
    binding = renderTypeNode(rest);
    return !binding.empty();
  }
  if (pattern.name != concrete.name) return false;
  if (pattern.args.size() != concrete.args.size()) return false;
  for (size_t i = 0; i < pattern.args.size(); ++i)
    if (!matchTypeParam(pattern.args[i], concrete.args[i], paramName, binding))
      return false;
  return true;
}

/// Type text with punctuation tight and one space between words:
/// `vector < int , data_stack > &` becomes `vector<int,data_stack>&`.
static std::string canonicalTypeText(const std::vector<Token> &toks, size_t begin,
                                     size_t end) {
  std::string out;
  bool prevWord = false;
  for (size_t i = begin; i < end; ++i) {
    if (trivia(toks[i])) continue;
    bool word = toks[i].kind == TokKind::Identifier || toks[i].kind == TokKind::Number;
    if (word && prevWord) out += ' ';
    out += toks[i].text;
    prevWord = word;
  }
  return out;
}

/// Split a parameter declaration into its type and declarator name.  `typeEnd`
/// is left unchanged when the parameter has no name of its own.
static void splitParamDecl(const std::vector<Token> &toks, size_t begin, size_t end,
                           size_t &typeEnd) {
  typeEnd = end;
  size_t count = 0, last = end;
  for (size_t k = begin; k < end; ++k)
    if (!trivia(toks[k])) { ++count; last = k; }
  if (count < 2 || last >= end || toks[last].kind != TokKind::Identifier) return;
  if (scalarTypeWord(toks[last].text)) return;
  size_t prev = begin;
  for (size_t k = begin; k < last; ++k)
    if (!trivia(toks[k])) prev = k;
  if (punct(toks, prev, "::")) return;
  typeEnd = last;
}

/// One declared variable together with the source range over which its type is
/// visible.  A flat name->type map for the whole translation unit let a later
/// declaration with the same name hijack an earlier use (issue #1023).
struct ScopedVarType {
  std::string name;
  std::string type;
  size_t declOffset = 0;
  size_t scopeEnd = 0;
};

static std::string lookupVarType(const std::vector<ScopedVarType> &vars,
                                 const std::string &name, size_t offset) {
  const ScopedVarType *best = nullptr;
  for (const ScopedVarType &v : vars) {
    if (v.name != name || offset < v.declOffset || offset > v.scopeEnd)
      continue;
    if (!best || v.declOffset >= best->declOffset)
      best = &v;
  }
  return best ? best->type : std::string();
}

static std::vector<ScopedVarType> collectSimpleVarTypes(const std::vector<Token> &toks) {
  std::vector<ScopedVarType> vars;
  const size_t n = toks.size();
  const size_t kNil = std::string::npos;
  std::vector<size_t> matchBrace(n, kNil), matchParen(n, kNil);
  {
    std::vector<size_t> braces, parens;
    for (size_t k = 0; k < n; ++k) {
      if (toks[k].kind != TokKind::Punct) continue;
      if (punct(toks, k, "{")) braces.push_back(k);
      else if (punct(toks, k, "}") && !braces.empty()) {
        matchBrace[braces.back()] = k;
        braces.pop_back();
      } else if (punct(toks, k, "(")) parens.push_back(k);
      else if (punct(toks, k, ")") && !parens.empty()) {
        matchParen[parens.back()] = k;
        parens.pop_back();
      }
    }
  }
  // Innermost enclosing brace and paren of every token.
  std::vector<size_t> encBrace(n, kNil), encParen(n, kNil);
  {
    std::vector<size_t> braces, parens;
    for (size_t k = 0; k < n; ++k) {
      if (punct(toks, k, "}") && !braces.empty()) braces.pop_back();
      if (punct(toks, k, ")") && !parens.empty()) parens.pop_back();
      encBrace[k] = braces.empty() ? kNil : braces.back();
      encParen[k] = parens.empty() ? kNil : parens.back();
      if (punct(toks, k, "{")) braces.push_back(k);
      else if (punct(toks, k, "(")) parens.push_back(k);
    }
  }
  auto prevSig = [&](size_t k) {
    while (k > 0) {
      --k;
      if (!trivia(toks[k])) return k;
    }
    return kNil;
  };
  auto nextSig = [&](size_t k) {
    size_t j = next(toks, k + 1);
    return j < n && !trivia(toks[j]) ? j : kNil;
  };
  static const std::set<std::string> notParenOwners = {
      "return", "case", "goto", "if", "while", "for", "switch", "sizeof",
      "else", "do", "typedef"};
  auto isParamListParen = [&](size_t parenIdx) {
    size_t owner = prevSig(parenIdx);
    if (owner == kNil || toks[owner].kind != TokKind::Identifier) return false;
    return notParenOwners.count(toks[owner].text) == 0;
  };
  auto scopeEndOffset = [&](size_t at) {
    size_t endIdx = kNil;
    if (encParen[at] != kNil && isParamListParen(encParen[at])) {
      // A parameter is visible in the function body that follows its list.
      size_t close = matchParen[encParen[at]];
      if (close != kNil) {
        size_t body = nextSig(close);
        if (body != kNil && punct(toks, body, "{") && matchBrace[body] != kNil)
          endIdx = matchBrace[body];
        else
          // A bodyless declaration (a prototype): the parameter names end
          // with the declaration instead of leaking to the end of the
          // translation unit and hijacking template deduction (issue #1082).
          endIdx = close;
      }
    }
    if (endIdx == kNil && encBrace[at] != kNil && matchBrace[encBrace[at]] != kNil)
      endIdx = matchBrace[encBrace[at]];
    if (endIdx == kNil)
      return n ? toks.back().offset + toks.back().text.size() : 0;
    return toks[endIdx].offset + toks[endIdx].text.size();
  };
  auto addVar = [&](size_t typeIdx, const std::string &name, const std::string &type) {
    ScopedVarType v;
    v.name = name;
    v.type = type;
    v.declOffset = toks[typeIdx].offset;
    v.scopeEnd = scopeEndOffset(typeIdx);
    vars.push_back(std::move(v));
  };
  static const std::set<std::string> banned = {"return","case","goto","if","while","for","switch","sizeof","else","do","typedef","struct","union","enum"};
  for (size_t i=0;i<toks.size();i++) {
    if (trivia(toks[i]) || toks[i].kind != TokKind::Identifier) continue;
    if (banned.count(toks[i].text)) continue;
    std::string base = toks[i].text;
    bool isPrim = scalarTypeWord(base);
    bool isTypeLike = isPrim || std::isupper((unsigned char)base[0]) || base.find("_t")!=std::string::npos;
    if (!isTypeLike) continue;
    // A struct/union/enum tag is part of the type name in C: remember the
    // keyword so a deduced `T` substitutes the whole `struct Point`, not the
    // bare tag that the backend rejects.
    std::string tag;
    for (size_t prev = i; prev > 0;) {
      --prev;
      if (trivia(toks[prev])) continue;
      if (toks[prev].kind == TokKind::Identifier) {
        if (toks[prev].text == "struct") tag = "struct ";
        else if (toks[prev].text == "union") tag = "union ";
        else if (toks[prev].text == "enum") tag = "enum ";
      }
      break;
    }
    size_t j = next(toks, i+1);
    std::string type = tag + base;
    if (isPrim) {
      while (j < toks.size() && toks[j].kind==TokKind::Identifier && scalarTypeWord(toks[j].text)) { type += " " + toks[j].text; j = next(toks,j+1); }
    }
    std::string ptrType = type;
    size_t k=j;
    while (k < toks.size() && punct(toks,k,"*")) { ptrType += "*"; k = next(toks,k+1); }
    if (k >= toks.size() || toks[k].kind != TokKind::Identifier) continue;
    std::string name = toks[k].text;
    size_t after = next(toks,k+1);
    if (punct(toks,after,";") || punct(toks,after,"=") || punct(toks,after,",") || punct(toks,after,")") || punct(toks,after,"[")) {
      // An array declaration decays to a pointer in an expression.
      if (punct(toks, after, "["))
        ptrType += "*";
      addVar(i, name, ptrType);
    }
  }
  // Policy containers: `vector<int, data_stack> integers;` and parameters.
  // The full type is recorded so a `vector<T, policy> &` template parameter can
  // be matched against it during deduction.
  for (size_t i=0;i<toks.size();i++) {
    if (toks[i].kind != TokKind::Identifier || !stlTemplateName(toks[i].text)) continue;
    size_t open = next(toks, i+1);
    if (!punct(toks, open, "<")) continue;
    int depth = 0; size_t close = open;
    for (; close < toks.size(); ++close) {
      if (punct(toks, close, "<")) ++depth;
      else if (punct(toks, close, ">")) { if (--depth == 0) break; }
    }
    if (close >= toks.size()) continue;
    size_t name = next(toks, close+1);
    while (name < toks.size() && (punct(toks,name,"*") || punct(toks,name,"&")))
      name = next(toks, name+1);
    if (name >= toks.size() || toks[name].kind != TokKind::Identifier) continue;
    if (scalarTypeWord(toks[name].text)) continue;
    size_t after = next(toks, name+1);
    if (!(punct(toks,after,";") || punct(toks,after,"=") || punct(toks,after,",") ||
          punct(toks,after,")") || punct(toks,after,"[") || punct(toks,after,"{")))
      continue;
    addVar(i, toks[name].text, canonicalTypeText(toks, i, close+1));
  }
  return vars;
}

static std::string trimType(std::string s) {
  size_t b = 0, e = s.size();
  while (b < e && s[b] == ' ') ++b;
  while (e > b && s[e - 1] == ' ') --e;
  return s.substr(b, e - b);
}

static bool isPointerTypeName(const std::string &type) {
  std::string s = trimType(type);
  return !s.empty() && s.back() == '*';
}

static std::string elementTypeOf(const std::string &type) {
  std::string s = trimType(type);
  if (!s.empty() && s.back() == '*') { s.pop_back(); return trimType(s); }
  size_t lb = s.find('[');
  return lb == std::string::npos ? "" : trimType(s.substr(0, lb));
}

/// Rank of an integer arithmetic type (0 unknown, 2 char/bool, 3 short,
/// 4 int, 5 long, 6 long long); `isUnsigned` receives the signedness.
static int integerTypeRank(const std::string &type, bool &isUnsigned) {
  isUnsigned = false;
  std::istringstream ss(type);
  std::string word;
  int rank = 0;
  while (ss >> word) {
    if (word == "const" || word == "volatile" || word == "signed") continue;
    if (word == "unsigned") { isUnsigned = true; continue; }
    if (word == "uchar" || word == "char" || word == "bool" || word == "_Bool" ||
        word == "int8_t" || word == "uint8_t") {
      if (word == "uint8_t") isUnsigned = true;
      rank = std::max(rank, 2);
    } else if (word == "short" || word == "int16_t" || word == "uint16_t") {
      if (word == "uint16_t") isUnsigned = true;
      rank = std::max(rank, 3);
    } else if (word == "int" || word == "int32_t" || word == "uint32_t" ||
               word == "size_t") {
      if (word == "uint32_t" || word == "size_t") isUnsigned = true;
      rank = std::max(rank, 4);
    } else if (word == "long" || word == "int64_t" || word == "uint64_t" ||
               word == "ptrdiff_t" || word == "ssize_t" || word == "intptr_t" ||
               word == "uintptr_t") {
      if (word == "uint64_t" || word == "uintptr_t") isUnsigned = true;
      rank = rank >= 5 ? 6 : 5;
    } else {
      return 0;
    }
  }
  return rank;
}

static std::string integerTypeName(int rank, bool isUnsigned) {
  if (rank < 4) rank = 4;
  std::string base = rank >= 6 ? "long long" : (rank == 5 ? "long" : "int");
  return isUnsigned ? "unsigned " + base : base;
}

static int floatTypeRank(const std::string &type) {
  std::string s = trimType(type);
  return s == "long double" ? 3 : (s == "double" ? 2 : (s == "float" ? 1 : 0));
}

static std::string promotedType(const std::string &type) {
  int f = floatTypeRank(type);
  if (f) return f == 3 ? "long double" : (f == 2 ? "double" : "float");
  bool isUnsigned = false;
  int rank = integerTypeRank(type, isUnsigned);
  return rank ? integerTypeName(rank, isUnsigned) : type;
}

static std::string usualArithmeticType(const std::string &a, const std::string &b) {
  int fa = floatTypeRank(a), fb = floatTypeRank(b);
  if (fa || fb)
    return (fa == 3 || fb == 3) ? "long double" : ((fa == 2 || fb == 2) ? "double" : "float");
  bool ua = false, ub = false;
  int ra = integerTypeRank(a, ua), rb = integerTypeRank(b, ub);
  if (!ra || !rb) return "";
  if (ra == rb) return integerTypeName(ra, ua || ub);
  return ra > rb ? integerTypeName(ra, ua) : integerTypeName(rb, ub);
}

static std::string numberLiteralType(const std::string &text) {
  bool hex = text.size() > 1 && text[0] == '0' &&
             (text[1] == 'x' || text[1] == 'X');
  bool real = text.find('.') != std::string::npos ||
              (hex ? text.find_first_of("pP") : text.find_first_of("eE")) != std::string::npos;
  int longs = 0;
  bool suffixFloat = false, suffixUnsigned = false;
  for (size_t k = text.size(); k > 0 && std::isalpha((unsigned char)text[k - 1]); --k) {
    char c = (char)std::tolower((unsigned char)text[k - 1]);
    if (c == 'u') suffixUnsigned = true;
    else if (c == 'l') ++longs;
    else if (c == 'f' && (real || !hex)) suffixFloat = true;
    else break;
  }
  if (real)
    return suffixFloat ? "float" : (longs ? "long double" : "double");
  return integerTypeName(4 + (longs >= 2 ? 2 : longs), suffixUnsigned);
}

static int binaryPrecedence(const std::string &op) {
  static const std::pair<const char *, int> table[] = {
      {"||", 4}, {"&&", 5}, {"|", 6}, {"^", 7}, {"&", 8}, {"==", 9}, {"!=", 9},
      {"<", 10}, {">", 10}, {"<=", 10}, {">=", 10}, {"<<", 11}, {">>", 11},
      {"+", 12}, {"-", 12}, {"*", 13}, {"/", 13}, {"%", 13}};
  for (const auto &e : table)
    if (op == e.first) return e.second;
  return 0;
}

static std::string combineBinaryTypes(const std::string &lhs, const std::string &op,
                                      const std::string &rhs) {
  int prec = binaryPrecedence(op);
  if (prec >= 9 && prec <= 10) return "int";
  if (prec == 4 || prec == 5) return "int";
  if (op == "<<" || op == ">>") return lhs.empty() ? "" : promotedType(lhs);
  bool lhsPtr = isPointerTypeName(lhs), rhsPtr = isPointerTypeName(rhs);
  if (lhsPtr && rhsPtr) return op == "-" ? "long" : "";
  if (lhsPtr && (op == "+" || op == "-")) return lhs;
  if (rhsPtr && op == "+") return rhs;
  if (lhs.empty() || rhs.empty()) return lhs == rhs ? lhs : "";
  return usualArithmeticType(lhs, rhs);
}

/// Infers the type of a template argument expression using C's usual
/// arithmetic conversions.  The previous version read only the first token,
/// so `1 + 2.5` deduced `int` (issue #1023).
class ArgTypeInfer {
public:
  ArgTypeInfer(const std::vector<Token> &toks, const std::vector<ScopedVarType> &vars,
               size_t begin, size_t end)
      : t(toks), vars(vars), pos(begin), end(end) {}
  std::string run() { return parseExpr(1); }

private:
  const std::vector<Token> &t;
  const std::vector<ScopedVarType> &vars;
  size_t pos, end;
  int depth = 0;

  size_t skip(size_t p) const {
    while (p < end && trivia(t[p])) ++p;
    return p;
  }

  size_t closeOf(size_t p, const char *open, const char *close) const {
    int d = 0;
    for (size_t k = p; k < end; ++k) {
      if (punct(t, k, open)) ++d;
      else if (punct(t, k, close) && --d == 0) return k;
    }
    return std::string::npos;
  }

  /// A parenthesised type name followed by an operand is a cast.
  bool castAt(size_t lp, size_t &rp, std::string &typeText) const {
    rp = closeOf(lp, "(", ")");
    if (rp == std::string::npos) return false;
    bool sawName = false;
    for (size_t k = lp + 1; k < rp; ++k) {
      if (trivia(t[k])) continue;
      if (t[k].kind == TokKind::Identifier) {
        const std::string &w = t[k].text;
        if (!scalarTypeWord(w) && w != "const" && w != "volatile" &&
            w != "struct" && w != "union" && w != "enum" &&
            !std::isupper((unsigned char)w[0]) && w.find("_t") == std::string::npos)
          return false;
        sawName = true;
      } else if (!punct(t, k, "*")) {
        return false;
      }
    }
    if (!sawName || skip(rp + 1) >= end) return false;
    typeText = canonicalTypeText(t, lp + 1, rp);
    return true;
  }

  std::string parsePostfix(std::string type) {
    for (;;) {
      size_t p = skip(pos);
      if (p >= end || t[p].kind != TokKind::Punct) return type;
      if ((t[p].text == "[" && (type = elementTypeOf(type), true))) {
        size_t close = closeOf(p, "[", "]");
        if (close == std::string::npos) return "";
        pos = close + 1;
      } else if (t[p].text == "(") {
        size_t close = closeOf(p, "(", ")");
        if (close == std::string::npos) return "";
        pos = close + 1;
        type.clear();
      } else if (t[p].text == "." || t[p].text == "->" || t[p].text == "::") {
        size_t m = skip(p + 1);
        if (m >= end || t[m].kind != TokKind::Identifier) return "";
        pos = m + 1;
        type.clear();
      } else if (t[p].text == "++" || t[p].text == "--") {
        pos = p + 1;
      } else {
        return type;
      }
    }
  }

  std::string parseUnary() {
    size_t p = skip(pos);
    if (p >= end) { pos = p; return ""; }
    const Token &tok = t[p];
    if (tok.kind == TokKind::Punct) {
      size_t rp = std::string::npos;
      std::string castType;
      if (tok.text == "(") {
        if (castAt(p, rp, castType)) { pos = rp + 1; parseUnary(); return trimType(castType); }
        pos = p + 1;
        std::string inner = parseExpr(1);
        size_t q = skip(pos);
        if (q < end && punct(t, q, ")")) pos = q + 1;
        else return "";
        return parsePostfix(inner);
      }
      if (tok.text == "+" || tok.text == "-" || tok.text == "~") {
        pos = p + 1;
        return promotedType(parseUnary());
      }
      if (tok.text == "!" || tok.text == "++" || tok.text == "--") {
        pos = p + 1;
        std::string inner = parseUnary();
        return tok.text == "!" ? "int" : inner;
      }
      if (tok.text == "*") { pos = p + 1; return elementTypeOf(parseUnary()); }
      if (tok.text == "&") {
        pos = p + 1;
        std::string inner = parseUnary();
        return inner.empty() ? "" : inner + "*";
      }
      return "";
    }
    if (tok.kind == TokKind::Number) { pos = p + 1; return parsePostfix(numberLiteralType(tok.text)); }
    if (tok.kind == TokKind::StringLit) { pos = p + 1; return parsePostfix("const char*"); }
    if (tok.kind == TokKind::CharLit) { pos = p + 1; return parsePostfix("char"); }
    if (tok.kind == TokKind::Identifier) {
      pos = p + 1;
      if (tok.text == "true" || tok.text == "false") return parsePostfix("bool");
      return parsePostfix(lookupVarType(vars, tok.text, tok.offset));
    }
    return "";
  }

  std::string parseExpr(int minPrec) {
    if (++depth > 40) return "";
    std::string lhs = parseUnary();
    while (!lhs.empty()) {
      size_t p = skip(pos);
      if (p >= end || t[p].kind != TokKind::Punct) break;
      int prec = binaryPrecedence(t[p].text);
      if (prec == 0 || prec < minPrec) break;
      std::string op = t[p].text;
      pos = p + 1;
      std::string rhs = parseExpr(prec + 1);
      lhs = combineBinaryTypes(lhs, op, rhs);
    }
    --depth;
    return lhs;
  }
};

static std::string deduceArgType(const std::vector<Token> &argToks,
                                 const std::vector<ScopedVarType> &vars) {
  size_t b=0; while(b<argToks.size() && trivia(argToks[b])) b++;
  size_t e=argToks.size(); while(e>b && trivia(argToks[e-1])) e--;
  if (b>=e) return "";
  ArgTypeInfer infer(argToks, vars, b, e);
  return infer.run();
}

static std::vector<std::vector<Token>> splitCallArgs(const std::vector<Token> &toks, size_t lp, size_t rp) {
  std::vector<std::vector<Token>> args; std::vector<Token> cur;
  int p=0,b=0,br=0,ang=0;
  size_t first = next(toks, lp+1);
  if (first >= rp) return args;
  for (size_t k=first; k<rp; k++) {
    const auto &t=toks[k];
    if (t.kind==TokKind::Punct) {
      if (t.text=="(") p++; else if (t.text==")") p--;
      else if (t.text=="[") b++; else if (t.text=="]") b--;
      else if (t.text=="{") br++; else if (t.text=="}") br--;
      else if (t.text=="<") ang++; else if (t.text==">" && ang>0) ang--;
      if (t.text=="," && p==0&&b==0&&br==0&&ang==0) { args.push_back(cur); cur.clear(); continue; }
    }
    cur.push_back(t);
  }
  args.push_back(cur);
  return args;
}

static bool parseTemplateParamsList(const std::vector<Token> &toks, size_t lt, size_t gt,
                                    std::vector<TemplateParam> &params, std::string &err) {
  params.clear();
  size_t i = next(toks, lt+1);
  while (i < gt) {
    if (punct(toks,i,",")) { i = next(toks,i+1); continue; }
    if (toks[i].kind != TokKind::Identifier) { err="expected template parameter"; return false; }
    TemplateParam p;
    if (isIdentTok(toks[i],"typename") || isIdentTok(toks[i],"class")) {
      p.isType = true;
      size_t n = next(toks,i+1);
      if (n>=gt || toks[n].kind!=TokKind::Identifier) { err="expected type parameter name"; return false; }
      p.name = toks[n].text;
      params.push_back(p);
      i = next(toks,n+1);
      continue;
    }
    p.isType = false;
    p.typeName = toks[i].text;
    size_t j = next(toks,i+1);
    while (j < gt && toks[j].kind==TokKind::Identifier) {
      size_t j2 = next(toks,j+1);
      if (punct(toks,j2,",") || j2>=gt) { p.name = toks[j].text; i = j2; goto push_nt; }
      p.typeName += " " + toks[j].text;
      j = j2;
    }
    err = "expected non-type template parameter name"; return false;
    push_nt:
    params.push_back(p);
  }
  return !params.empty();
}

/// Name the template parameter forms the lowering cannot instantiate, so a user
/// who writes one learns which construct is missing instead of getting a
/// generic rejection or a backend error at the call site.
static std::string unsupportedParamForm(const std::vector<Token> &toks, size_t lt,
                                        size_t gt) {
  for (size_t i = next(toks, lt + 1); i < gt; i = next(toks, i + 1)) {
    if (punct(toks, i, "..."))
      return "variadic template parameters are not supported";
    if (toks[i].kind == TokKind::Identifier && toks[i].text == "template")
      return "template template parameters are not supported";
    if (punct(toks, i, "="))
      return "default template arguments are not supported";
  }
  size_t first = next(toks, lt + 1);
  if (first < gt && toks[first].kind == TokKind::Identifier &&
      toks[first].text != "typename" && toks[first].text != "class")
    return "non-type template parameters are not supported";
  return "";
}

static std::vector<Token> substituteTemplateTokens(const std::vector<Token> &in,
                                                   const std::map<std::string,std::string> &subs) {
  std::vector<Token> out; out.reserve(in.size());
  for (size_t i=0;i<in.size();i++) {
    const Token &t = in[i];
    if (t.kind == TokKind::Identifier) {
      if (t.text == "bool") { Token nt=t; nt.text="_Bool"; out.push_back(nt); continue; }
      if (t.text == "true") { Token nt=t; nt.text="1"; nt.kind=TokKind::Number; out.push_back(nt); continue; }
      if (t.text == "false") { Token nt=t; nt.text="0"; nt.kind=TokKind::Number; out.push_back(nt); continue; }
      auto it = subs.find(t.text);
      if (it != subs.end()) {
        std::string rep = it->second;
        // A function-pointer or array type argument needs a grouped
        // type-name: substituting `double(*)(double)` directly into `F f`
        // yields the invalid declaration `double(*)(double) f`.
        if (rep.find('(') != std::string::npos ||
            rep.find('[') != std::string::npos)
          rep = "__typeof__(" + rep + ")";
        // A multi-word type argument (`unsigned int`, `long long`,
        // `struct X`) must keep the words separated when the substituted
        // tokens are emitted; without a whitespace token the rewriter glues
        // them into one identifier (`unsignedint`).
        bool havePiece = false;
        bool prevWord = false;
        auto pushPiece = [&](const std::string &text, TokKind kind) {
          std::string piece = text;
          if (kind == TokKind::Identifier && piece == "bool")
            piece = "_Bool";
          bool word = (kind == TokKind::Identifier || kind == TokKind::Number);
          if (havePiece && prevWord && word) {
            Token ws = t;
            ws.kind = TokKind::Whitespace;
            ws.text = " ";
            out.push_back(ws);
          }
          Token nt = t;
          nt.text = piece;
          nt.kind = kind;
          out.push_back(nt);
          havePiece = true;
          prevWord = word;
        };
        std::string cur;
        for (size_t c=0;c<=rep.size();c++) {
          char ch = (c<rep.size()?rep[c]:' ');
          bool split = c==rep.size() || ch==' ' || ch=='*' || ch=='<' || ch=='>' ||
                       ch==',' || ch=='&';
          if (split) {
            if (!cur.empty()) { pushPiece(cur, TokKind::Identifier); cur.clear(); }
            if (c<rep.size() && ch!=' ') pushPiece(std::string(1,ch), TokKind::Punct);
          } else cur += ch;
        }
        continue;
      }
    }
    out.push_back(t);
  }
  return out;
}

static void replaceFunctionNameInTokens(std::vector<Token> &fnToks, const std::string &oldName, const std::string &newName) {
  for (size_t i=0;i<fnToks.size();i++) {
    if (fnToks[i].kind!=TokKind::Identifier || fnToks[i].text!=oldName) continue;
    size_t n = next(fnToks,i+1);
    if (!punct(fnToks,n,"(")) continue;
    // A call through `.`, `->` or `::` names a different function.
    size_t prev = i;
    while (prev > 0) { --prev; if (!trivia(fnToks[prev])) break; }
    if (prev < i && (punct(fnToks,prev,".") || punct(fnToks,prev,"->") || punct(fnToks,prev,"::")))
      continue;
    fnToks[i].text = newName;
  }
}

/// Rename every bare occurrence of `oldName` in an instantiated class body.
/// `Name<...>` uses have already been rewritten to their mangled spelling by
/// the caller, so what is left is the constructor, the destructor and types
/// written without template arguments.
static void renameClassTypeName(std::vector<Token> &body, const std::string &oldName,
                               const std::string &newName) {
  for (size_t i = 0; i < body.size(); ++i) {
    if (body[i].kind != TokKind::Identifier || body[i].text != oldName) continue;
    if (punct(body, next(body, i + 1), "<")) continue;
    body[i].text = newName;
  }
}

/// Previous non-trivia token index, or `tokens.size()` at the start.
static size_t previousSig(const std::vector<Token> &tokens, size_t index) {
  while (index > 0) {
    --index;
    if (!trivia(tokens[index])) return index;
  }
  return tokens.size();
}

/// `>>` closes two template argument lists.  Split it so the argument scanner
/// can see the inner closer, the way `splitNestedTemplateClosers` does for the
/// standard container names.
static void splitDoubleCloserAt(std::vector<Token> &toks, size_t index) {
  if (!punct(toks, index, ">>")) return;
  Token first = toks[index];
  Token second = toks[index];
  first.text = ">";
  second.text = ">";
  ++second.column;
  second.offset = first.offset + 1;
  toks[index] = first;
  toks.insert(toks.begin() + static_cast<ptrdiff_t>(index + 1), second);
}

/// Consume `template <...> class|struct Name { ... };`, starting at the
/// `class`/`struct` keyword.  `end` receives the index just past the trailing
/// `;` so the caller can continue scanning after the declaration.
static bool parseClassTemplate(const std::vector<Token> &tokens, size_t keyword,
                               const std::vector<TemplateParam> &params, ClassTemplate &ct,
                               size_t &end, DiagnosticEngine &diags,
                               const std::string &filename) {
  const Token &at = tokens[keyword];
  size_t name = next(tokens, keyword + 1);
  if (name >= tokens.size() || tokens[name].kind != TokKind::Identifier) {
    diags.error("unsupported template declaration: missing class name", filename,
                at.line, at.column);
    return false;
  }
  size_t after = next(tokens, name + 1);
  if (punct(tokens, after, "<")) {
    diags.error("class template partial specialisations are not supported", filename,
                tokens[name].line, tokens[name].column);
    return false;
  }
  if (punct(tokens, after, ":")) {
    diags.error("class template inheritance is not supported", filename,
                tokens[name].line, tokens[name].column);
    return false;
  }
  if (!punct(tokens, after, "{")) {
    diags.error("unsupported template declaration: expected class body", filename,
                at.line, at.column);
    return false;
  }
  size_t close = after;
  int depth = 0;
  for (; close < tokens.size(); ++close) {
    if (punct(tokens, close, "{")) ++depth;
    else if (punct(tokens, close, "}") && --depth == 0) break;
  }
  if (close >= tokens.size()) {
    diags.error("unterminated template class body", filename, at.line, at.column);
    return false;
  }
  ct.name = tokens[name].text;
  ct.params = params;
  ct.tokens.assign(tokens.begin() + static_cast<ptrdiff_t>(keyword),
                   tokens.begin() + static_cast<ptrdiff_t>(close) + 1);
  end = close + 1;
  size_t semi = next(tokens, end);
  if (punct(tokens, semi, ";")) end = semi + 1;
  return true;
}

/// A template argument written with a declarator the simple TypeNode grammar
/// does not cover: a function pointer (`double (*)(double)`) or an array
/// (`int[4]`).  Such types are valid template arguments and are substituted as
/// grouped `__typeof__` type-names.
static bool complexTemplateArgType(const std::string &arg) {
  return arg.find("(*") != std::string::npos ||
         (arg.find('[') != std::string::npos &&
          arg.find(']') != std::string::npos);
}

/// First token of the top-level declaration that contains `use`, scanning from
/// `begin`.  Falls back to `begin` when `use` is not inside a declaration.
static void declStartAtTopLevel(const std::vector<Token> &tokens, size_t begin,
                                size_t use, size_t &out) {
  out = begin;
  int depth = 0;
  bool boundary = true;
  for (size_t k = begin; k < use && k < tokens.size(); ++k) {
    if (trivia(tokens[k])) continue;
    if (boundary) { out = k; boundary = false; }
    if (tokens[k].kind != TokKind::Punct) continue;
    if (tokens[k].text == "{") {
      ++depth;
    } else if (tokens[k].text == "}") {
      if (depth > 0) --depth;
      if (depth == 0) boundary = true;
    } else if (tokens[k].text == ";" && depth == 0) {
      boundary = true;
    }
  }
}

/// Name of the class whose body directly contains `at`, or empty at file
/// scope.  A template declared in a class body is a member template and is
/// instantiated with an explicit receiver parameter.
static std::string enclosingClassName(const std::vector<Token> &tokens,
                                      size_t at) {
  int depth = 0;
  for (size_t k = at; k > 0; --k) {
    size_t j = k - 1;
    if (punct(tokens, j, "}")) {
      ++depth;
    } else if (punct(tokens, j, "{")) {
      if (depth > 0) { --depth; continue; }
      size_t name = previousSig(tokens, j);
      if (name >= tokens.size() || tokens[name].kind != TokKind::Identifier)
        return "";
      size_t kw = previousSig(tokens, name);
      if (kw < tokens.size() && tokens[kw].kind == TokKind::Identifier &&
          (tokens[kw].text == "class" || tokens[kw].text == "struct" ||
           tokens[kw].text == "resource"))
        return tokens[name].text;
      return "";
    }
  }
  return "";
}

static bool lowerFunctionTemplates(std::vector<Token> &tokens, DiagnosticEngine &diags,
                                   const std::string &filename) {
  templateInstantiatedClassNames().clear();
  std::vector<FunctionTemplate> templates;
  std::vector<ClassTemplate> classTemplates;
  std::vector<Token> out;
  out.reserve(tokens.size());
  for (size_t i=0;i<tokens.size();) {
    if (tokens[i].kind==TokKind::Identifier && tokens[i].text=="template") {
      size_t lt = next(tokens,i+1);
      if (!punct(tokens,lt,"<")) { out.push_back(tokens[i++]); continue; }
      if (punct(tokens, next(tokens, lt+1), ">")) {
        diags.error("explicit template specialisation is not supported", filename, tokens[i].line, tokens[i].column);
        return false;
      }
      int depth=0; size_t gt=lt;
      for (; gt<tokens.size(); ++gt) { if(punct(tokens,gt,"<")) depth++; else if(punct(tokens,gt,">")) { depth--; if(depth==0) break; } }
      if (gt>=tokens.size()) { diags.error("unterminated template parameter list", filename, tokens[i].line, tokens[i].column); return false; }
      std::string err = unsupportedParamForm(tokens, lt, gt);
      if (!err.empty()) {
        diags.error(err, filename, tokens[i].line, tokens[i].column);
        return false;
      }
      std::vector<TemplateParam> params;
      if (!parseTemplateParamsList(tokens, lt, gt, params, err)) {
        diags.error("unsupported template declaration: " + err, filename, tokens[i].line, tokens[i].column);
        return false;
      }
      for (const TemplateParam &p : params) {
        if (p.isType) continue;
        diags.error("non-type template parameters are not supported", filename, tokens[i].line, tokens[i].column);
        return false;
      }
      size_t fnStart = next(tokens, gt+1);
      if (fnStart < tokens.size() && tokens[fnStart].kind==TokKind::Identifier &&
          tokens[fnStart].text=="concept") {
        diags.error("concepts are not supported in C+", filename,
                    tokens[i].line, tokens[i].column);
        return false;
      }
      if (fnStart < tokens.size() && tokens[fnStart].kind==TokKind::Identifier &&
          tokens[fnStart].text=="using") {
        diags.error("alias templates are not supported (only class/struct and function templates)", filename, tokens[i].line, tokens[i].column);
        return false;
      }
      if (fnStart < tokens.size() && tokens[fnStart].kind==TokKind::Identifier &&
          (tokens[fnStart].text=="class" || tokens[fnStart].text=="struct")) {
        ClassTemplate ct;
        size_t end = fnStart;
        if (!parseClassTemplate(tokens, fnStart, params, ct, end, diags, filename))
          return false;
        classTemplates.push_back(std::move(ct));
        i = end;
        continue;
      }
      size_t scan = fnStart; size_t parenPos = fnStart; bool foundParen=false;
      while (scan < tokens.size()) {
        if (punct(tokens,scan,"(")) { parenPos=scan; foundParen=true; break; }
        if (punct(tokens,scan,";") || punct(tokens,scan,"{")) break;
        scan = next(tokens, scan+1);
      }
      if (!foundParen) { diags.error("unsupported template declaration: expected function", filename, tokens[i].line, tokens[i].column); return false; }
      size_t nameTok = parenPos;
      do { if (nameTok==0) break; nameTok--; } while (nameTok>fnStart && trivia(tokens[nameTok]));
      if (tokens[nameTok].kind != TokKind::Identifier) { diags.error("unsupported template declaration: missing function name", filename, tokens[i].line, tokens[i].column); return false; }
      std::string fname = tokens[nameTok].text;
      int pd=0; size_t rp=parenPos;
      for (; rp<tokens.size(); rp++){ if(punct(tokens,rp,"(")) pd++; else if(punct(tokens,rp,")")) { pd--; if(pd==0) break; } }
      if (rp>=tokens.size()) { diags.error("unterminated template function parameter list", filename, tokens[i].line, tokens[i].column); return false; }
      size_t bodyStart = next(tokens,rp+1);
      while (bodyStart < tokens.size() && !punct(tokens,bodyStart,"{") && !punct(tokens,bodyStart,";")) bodyStart = next(tokens, bodyStart+1);
      if (bodyStart>=tokens.size()) { diags.error("unterminated template function", filename, tokens[i].line, tokens[i].column); return false; }
      size_t fnEnd = bodyStart;
      if (punct(tokens,bodyStart,"{")) {
        int bd=0; for(; fnEnd<tokens.size(); fnEnd++){ if(punct(tokens,fnEnd,"{")) bd++; else if(punct(tokens,fnEnd,"}")) { bd--; if(bd==0){ fnEnd++; break; } } }
      } else { fnEnd = bodyStart+1; }
      FunctionTemplate ft; ft.name=fname; ft.params=params; ft.tokens.assign(tokens.begin()+fnStart, tokens.begin()+fnEnd);
      ft.ownerClass = enclosingClassName(tokens, i);
      templates.push_back(std::move(ft));
      i = fnEnd;
      continue;
    }
    out.push_back(tokens[i++]);
  }
  if (templates.empty() && classTemplates.empty()) { tokens.swap(out); return true; }

  std::vector<Token> instantiatedDefs;
  std::vector<Token> classDefs;
  std::set<std::string> instantiatedNames;
  std::set<std::string> classInstantiated;
  std::map<std::string, std::string> classMangled;
  size_t classFirstUse = std::string::npos;

  auto classKey = [](const std::string &name, const std::vector<std::string> &args) {
    std::string key = name;
    for (const std::string &a : args) { key += '|'; key += a; }
    return key;
  };
  auto classTemplateByName = [&](const std::string &name) -> const ClassTemplate * {
    for (const ClassTemplate &ct : classTemplates)
      if (ct.name == name) return &ct;
    return nullptr;
  };

  std::function<bool(std::vector<Token> &, size_t &)> expandClassUses;
  std::function<bool(const ClassTemplate &, const std::vector<std::string> &, size_t, size_t)>
      instantiateClass;

  instantiateClass = [&](const ClassTemplate &ct, const std::vector<std::string> &args,
                         size_t useLine, size_t useColumn) -> bool {
    if (args.size() != ct.params.size()) {
      diags.error("template argument count mismatch for '" + ct.name + "'", filename,
                  (unsigned)useLine, (unsigned)useColumn);
      return false;
    }
    std::string key = classKey(ct.name, args);
    std::string mangled = mangleTemplateName(ct.name, args);
    if (!classInstantiated.insert(key).second) return true;
    templateInstantiatedClassNames().insert(mangled);
    classMangled[key] = mangled;
    std::map<std::string, std::string> subs;
    for (size_t p = 0; p < ct.params.size(); ++p) subs[ct.params[p].name] = args[p];
    std::vector<Token> body = substituteTemplateTokens(ct.tokens, subs);
    // A templated struct is lowered with class semantics: its body may carry
    // member functions and the drop() convention, exactly like `class`.
    if (!body.empty() && body[0].kind == TokKind::Identifier) body[0].text = "class";
    size_t nested = std::string::npos;
    if (!expandClassUses(body, nested)) return false;
    renameClassTypeName(body, ct.name, mangled);
    Token nl; nl.kind = TokKind::Whitespace; nl.text = "\n";
    classDefs.push_back(nl);
    classDefs.insert(classDefs.end(), body.begin(), body.end());
    return true;
  };

  /// Rewrite every `Name<args>` use in `stream` to its monomorphised struct,
  /// instantiating on first sight.  `firstUse` reports the index of the first
  /// rewritten use so the definition can be placed ahead of it.
  expandClassUses = [&](std::vector<Token> &stream, size_t &firstUse) -> bool {
    if (classTemplates.empty()) return true;
    for (size_t i = 0; i < stream.size(); ++i) {
      if (stream[i].kind != TokKind::Identifier) continue;
      const ClassTemplate *ct = classTemplateByName(stream[i].text);
      if (ct == nullptr) continue;
      size_t prev = previousSig(stream, i);
      if (prev < stream.size() &&
          (punct(stream, prev, ".") || punct(stream, prev, "->") || punct(stream, prev, "::")))
        continue;
      size_t lt = next(stream, i + 1);
      if (!punct(stream, lt, "<")) continue;
      std::vector<std::string> args;
      int depth = 1;
      int parens = 0;
      size_t start = lt + 1;
      size_t gt = std::string::npos;
      bool wellFormed = true;
      for (size_t k = lt + 1; k < stream.size(); ++k) {
        if (trivia(stream[k])) continue;
        if (punct(stream, k, ">>")) splitDoubleCloserAt(stream, k);
        if (punct(stream, k, "<")) { ++depth; continue; }
        if (punct(stream, k, ">")) {
          if (parens == 0 && --depth == 0) {
            args.push_back(canonicalTypeText(stream, start, k));
            gt = k;
            break;
          }
          continue;
        }
        if (punct(stream, k, "(")) { ++parens; continue; }
        if (punct(stream, k, ")")) { if (parens > 0) --parens; continue; }
        if (parens == 0 && punct(stream, k, ",") && depth == 1) {
          args.push_back(canonicalTypeText(stream, start, k));
          start = k + 1;
          continue;
        }
        if (parens == 0 &&
            (punct(stream, k, ";") || punct(stream, k, "{"))) {
          wellFormed = false;
          break;
        }
      }
      if (!wellFormed || gt == std::string::npos) continue;
      bool typeArgs = !args.empty();
      for (const std::string &a : args) {
        TypeNode node;
        if (a.empty() || (!parseTypeText(a, node) &&
                          !complexTemplateArgType(a))) {
          typeArgs = false;
          break;
        }
      }
      if (!typeArgs) continue;
      if (firstUse == std::string::npos) firstUse = i;
      if (!instantiateClass(*ct, args, stream[i].line, stream[i].column)) return false;
      Token rep = stream[i];
      rep.text = classMangled[classKey(ct->name, args)];
      // Inside the struct definition its typedef is not complete yet, so a
      // pointer member to the instantiation needs the `struct` tag to be
      // valid C (`Node__cpt_int *next` is incomplete until the closing });
      // prefixing `struct` whenever a pointer follows is valid everywhere.
      size_t afterGt = next(stream, gt + 1);
      bool pointerUse = punct(stream, afterGt, "*");
      Token structTok = rep;
      structTok.kind = TokKind::Identifier;
      structTok.text = "struct";
      Token spaceTok = rep;
      spaceTok.kind = TokKind::Whitespace;
      spaceTok.text = " ";
      stream.erase(stream.begin() + static_cast<ptrdiff_t>(i),
                   stream.begin() + static_cast<ptrdiff_t>(gt) + 1);
      stream.insert(stream.begin() + static_cast<ptrdiff_t>(i), rep);
      if (pointerUse) {
        stream.insert(stream.begin() + static_cast<ptrdiff_t>(i), spaceTok);
        stream.insert(stream.begin() + static_cast<ptrdiff_t>(i), structTok);
      }
    }
    return true;
  };

  if (!expandClassUses(out, classFirstUse)) return false;

  auto vars = collectSimpleVarTypes(out);

  auto ensureInstantiation = [&](const FunctionTemplate &ft, const std::vector<std::string> &args, size_t callLine, size_t callCol)->std::string {
    if (args.size() != ft.params.size()) {
      diags.error("template argument count mismatch for '" + ft.name + "'", filename, (unsigned)callLine, (unsigned)callCol);
      return "";
    }
    std::string mangled = mangleTemplateName(ft.name, args);
    if (!ft.ownerClass.empty())
      mangled = ft.ownerClass + "_" + mangled;
    if (instantiatedNames.insert(mangled).second) {
      std::map<std::string,std::string> subs;
      for (size_t p=0;p<ft.params.size();p++) subs[ft.params[p].name] = args[p];
      std::vector<Token> body = substituteTemplateTokens(ft.tokens, subs);
      replaceFunctionNameInTokens(body, ft.name, mangled);
      if (!ft.ownerClass.empty()) {
        for (Token &bt : body)
          if (bt.kind == TokKind::Identifier && bt.text == "this")
            bt.text = "self";
        for (size_t k = 0; k < body.size(); ++k) {
          if (body[k].kind != TokKind::Identifier || body[k].text != mangled)
            continue;
          size_t lp = next(body, k + 1);
          if (!punct(body, lp, "(")) break;
          std::string param = ft.ownerClass + " *self";
          size_t afterLp = next(body, lp + 1);
          if (!punct(body, afterLp, ")")) param += ", ";
          std::vector<Token> pToks = lexCPlus(param);
          if (!pToks.empty() && pToks.back().kind == TokKind::EndOfFile)
            pToks.pop_back();
          for (Token &pt : pToks) {
            pt.line = body[lp].line;
            pt.column = body[lp].column;
          }
          body.insert(body.begin() + static_cast<ptrdiff_t>(lp + 1),
                      pToks.begin(), pToks.end());
          break;
        }
      }
      if (!body.empty()) {
        // Instantiations are per translation unit; internal linkage keeps
        // two TUs that instantiate the same specialisation linkable.
        std::vector<Token> prefix = lexCPlus("static inline ");
        if (!prefix.empty() && prefix.back().kind == TokKind::EndOfFile)
          prefix.pop_back();
        for (Token &pt : prefix) {
          pt.line = body.front().line;
          pt.column = body.front().column;
        }
        body.insert(body.begin(), prefix.begin(), prefix.end());
      }
      Token nl; nl.kind=TokKind::Whitespace; nl.text="\n"; instantiatedDefs.push_back(nl);
      instantiatedDefs.insert(instantiatedDefs.end(), body.begin(), body.end());
      instantiatedDefs.push_back(nl);
    }
    return mangled;
  };

  auto processStream = [&](std::vector<Token> &stream, std::vector<Token> &result,
                           const std::vector<ScopedVarType> &varTypes,
                           size_t &firstCall) -> bool {
    auto rewriteMemberCall = [&](size_t nameIdx, size_t openParen,
                                 const std::string &mangled,
                                 bool hasArgs) -> bool {
      size_t dot = previousSig(stream, nameIdx);
      size_t recv = previousSig(stream, dot);
      if (dot >= stream.size() || recv >= stream.size() ||
          stream[recv].kind != TokKind::Identifier) {
        diags.error("member template call requires an object receiver",
                    filename, stream[nameIdx].line, stream[nameIdx].column);
        return false;
      }
      bool arrow = punct(stream, dot, "->");
      size_t recvOffset = stream[recv].offset;
      while (!result.empty()) {
        Token last = result.back();
        result.pop_back();
        if (last.offset == recvOffset && last.kind == TokKind::Identifier)
          break;
      }
      Token rep = stream[nameIdx];
      rep.text = mangled;
      result.push_back(rep);
      result.push_back(stream[openParen]);
      std::string self = arrow ? stream[recv].text : ("&" + stream[recv].text);
      std::vector<Token> chunk = lexCPlus(self);
      if (!chunk.empty() && chunk.back().kind == TokKind::EndOfFile)
        chunk.pop_back();
      for (Token &ct : chunk) {
        ct.line = stream[nameIdx].line;
        ct.column = stream[nameIdx].column;
      }
      result.insert(result.end(), chunk.begin(), chunk.end());
      if (hasArgs) {
        Token comma = stream[nameIdx];
        comma.kind = TokKind::Punct;
        comma.text = ",";
        result.push_back(comma);
      }
      return true;
    };
    for (size_t i=0;i<stream.size();i++) {
      bool handled=false;
      if (stream[i].kind==TokKind::Identifier) {
        for (const auto &ft : templates) {
          if (stream[i].text != ft.name) continue;
          size_t la = next(stream,i+1);
          if (punct(stream,la,"<")) {
            int d=0; size_t gt=la;
            for (; gt<stream.size(); ++gt){ if(punct(stream,gt,"<")) d++; else if(punct(stream,gt,">")) { d--; if(d==0) break; } }
            size_t lp = next(stream, gt+1);
            if (gt < stream.size() && punct(stream,lp,"(")) {
              std::vector<std::string> args;
              std::string cur;
              int p2=0,b2=0,br2=0,a2=0;
              for(size_t k=next(stream,la+1); k<gt; k++){
                const auto &tk=stream[k];
                if(tk.kind==TokKind::Punct){ if(tk.text=="(")p2++; else if(tk.text==")")p2--; else if(tk.text=="[")b2++; else if(tk.text=="]")b2--; else if(tk.text=="{")br2++; else if(tk.text=="}")br2--; else if(tk.text=="<")a2++; else if(tk.text==">"&&a2>0)a2--; if(tk.text==","&&p2==0&&b2==0&&br2==0&&a2==0){ while(!cur.empty()&&cur.back()==' ')cur.pop_back(); size_t s=0; while(s<cur.size()&&cur[s]==' ')s++; args.push_back(cur.substr(s)); cur.clear(); continue; } }
                if(trivia(tk)){ if(!cur.empty()&&cur.back()!=' ') cur+=' '; continue; }
                if(!cur.empty() && (std::isalnum((unsigned char)cur.back())||cur.back()=='_') && (std::isalnum((unsigned char)tk.text[0])||tk.text[0]=='_')) cur+=' ';
                cur+=tk.text;
              }
              while(!cur.empty()&&cur.back()==' ')cur.pop_back(); size_t s0=0; while(s0<cur.size()&&cur[s0]==' ')s0++; if(s0<cur.size()) args.push_back(cur.substr(s0));
              std::string mangled = ensureInstantiation(ft, args, stream[i].line, stream[i].column);
              if (mangled.empty()) return false;
              if (firstCall == std::string::npos) firstCall = result.size();
              size_t prev1 = previousSig(stream, i);
              bool memberCall = prev1 < stream.size() &&
                  (punct(stream, prev1, ".") || punct(stream, prev1, "->"));
              if (memberCall && !ft.ownerClass.empty()) {
                bool hasArgs = !punct(stream, next(stream, lp + 1), ")");
                if (!rewriteMemberCall(i, lp, mangled, hasArgs)) return false;
                i = lp;
              } else {
                Token rep = stream[i]; rep.text = mangled; result.push_back(rep);
                i = gt;
              }
              handled=true; break;
            }
          }
          if (punct(stream,la,"(")) {
            int pd=0; size_t rp=la; for(;rp<stream.size();rp++){ if(punct(stream,rp,"(")) pd++; else if(punct(stream,rp,")")) { pd--; if(pd==0) break; } }
            if (rp>=stream.size()) continue;
            auto callArgs = splitCallArgs(stream, la, rp);
            if (callArgs.empty() && !ft.params.empty()) {
              diags.error("cannot deduce template parameter '" +
                              ft.params[0].name + "' of '" + ft.name +
                              "' with no arguments",
                          filename, stream[i].line, stream[i].column);
              return false;
            }
            // Parameter types, split on top-level commas only: a comma inside
            // `vector<T, data_stack>` belongs to the type, not to the list.
            std::vector<TypeNode> paramTypes;
            size_t fpp=0; for(;fpp<ft.tokens.size();fpp++) if(punct(ft.tokens,fpp,"(")) break;
            size_t fpr=fpp; int fpd2=0; for(;fpr<ft.tokens.size();fpr++){ if(punct(ft.tokens,fpr,"(")) fpd2++; else if(punct(ft.tokens,fpr,")")) { fpd2--; if(fpd2==0) break; } }
            {
              size_t start = next(ft.tokens, fpp+1);
              int pd3=0, bd3=0, brd3=0, ad3=0;
              for (size_t k=start; k<=fpr; k++) {
                bool split = (k == fpr);
                if (!split && !trivia(ft.tokens[k]) && ft.tokens[k].kind==TokKind::Punct) {
                  const std::string &t = ft.tokens[k].text;
                  if (t=="(") ++pd3;
                  else if (t==")") { if (pd3>0) --pd3; }
                  else if (t=="[") ++bd3;
                  else if (t=="]") { if (bd3>0) --bd3; }
                  else if (t=="{") ++brd3;
                  else if (t=="}") { if (brd3>0) --brd3; }
                  else if (t=="<") ++ad3;
                  else if (t==">" && ad3>0) --ad3;
                  else if (t=="," && pd3==0 && bd3==0 && brd3==0 && ad3==0) split = true;
                }
                if (!split) continue;
                size_t typeEnd = k;
                splitParamDecl(ft.tokens, start, k, typeEnd);
                TypeNode node;
                if (parseTypeText(canonicalTypeText(ft.tokens, start, typeEnd), node))
                  paramTypes.push_back(node);
                start = k + 1;
              }
            }
            std::vector<std::string> args; bool ok=true;
            std::string failedParam, failedType;
            size_t failedArg = 0;
            for (size_t pi=0; pi<ft.params.size(); pi++) {
              const auto &tp = ft.params[pi];
              if (!tp.isType) { ok=false; break; }
              std::string deduced;
              std::string conflictType;
              for (size_t ai=0; ai<paramTypes.size() && ai<callArgs.size(); ai++) {
                if (!typeMentionsParam(paramTypes[ai], tp.name)) continue;
                std::string at = deduceArgType(callArgs[ai], varTypes);
                if (at.empty()) {
                  if (failedParam.empty()) { failedParam = tp.name; failedArg = ai; }
                  continue;
                }
                TypeNode concrete;
                if (!parseTypeText(at, concrete)) {
                  if (failedParam.empty()) { failedParam = tp.name; failedType = at; failedArg = ai; }
                  continue;
                }
                std::string binding;
                if (matchTypeParam(paramTypes[ai], concrete, tp.name, binding)) {
                  if (deduced.empty()) deduced = binding;
                  else if (deduced != binding && conflictType.empty()) conflictType = binding;
                } else if (failedParam.empty()) {
                  failedParam = tp.name; failedType = at; failedArg = ai;
                }
              }
              if (!deduced.empty() && !conflictType.empty()) {
                diags.error("deduced conflicting types '" + deduced + "' and '" +
                                conflictType + "' for template parameter '" +
                                tp.name + "' of '" + ft.name + "'",
                            filename, stream[i].line, stream[i].column);
                return false;
              }
              if (deduced.empty()) { ok=false; break; }
              args.push_back(deduced);
            }
            if (!ok && !failedParam.empty()) {
              std::string message = "cannot deduce template parameter '" + failedParam +
                                    "' of '" + ft.name + "' from argument " +
                                    std::to_string(failedArg+1);
              if (!failedType.empty()) message += " of type '" + failedType + "'";
              diags.error(message, filename, stream[i].line, stream[i].column);
              return false;
            }
            if (!ok || args.size()!=ft.params.size()) continue;
            std::string mangled = ensureInstantiation(ft, args, stream[i].line, stream[i].column);
            if (mangled.empty()) return false;
            if (firstCall == std::string::npos) firstCall = result.size();
            size_t prev1 = previousSig(stream, i);
            bool memberCall = prev1 < stream.size() &&
                (punct(stream, prev1, ".") || punct(stream, prev1, "->"));
            if (memberCall && !ft.ownerClass.empty()) {
              bool hasArgs = !punct(stream, next(stream, la + 1), ")");
              if (!rewriteMemberCall(i, la, mangled, hasArgs)) return false;
              i = la;
            } else {
              Token rep = stream[i]; rep.text = mangled; result.push_back(rep);
            }
            handled=true; break;
          }
        }
      }
      if (!handled) result.push_back(stream[i]);
    }
    return true;
  };

  std::vector<Token> out2; out2.reserve(out.size());
  size_t firstCallOut2 = std::string::npos;
  if (!processStream(out, out2, vars, firstCallOut2)) return false;

  // An instantiated body may call another function template: rewrite those
  // calls the same way, repeating until no new instantiation appears.  Each
  // definition gets its own variable-type map so two instantiations that use
  // the same parameter name for different types do not collide.
  for (;;) {
    std::vector<Token> stream = instantiatedDefs;
    instantiatedDefs.clear();
    std::vector<Token> rewritten;
    size_t begin = 0;
    while (begin < stream.size()) {
      int depth = 0;
      size_t end = stream.size();
      bool started = false;
      for (size_t k = begin; k < stream.size(); ++k) {
        if (punct(stream, k, "{")) { ++depth; started = true; }
        else if (punct(stream, k, "}") && depth > 0) {
          if (--depth == 0) { end = k + 1; break; }
        }
      }
      if (!started) break;
      std::vector<Token> def(stream.begin() + static_cast<ptrdiff_t>(begin),
                             stream.begin() + static_cast<ptrdiff_t>(end));
      auto defVars = collectSimpleVarTypes(def);
      std::vector<Token> defOut;
      size_t ignoredCall = std::string::npos;
      if (!processStream(def, defOut, defVars, ignoredCall)) return false;
      rewritten.insert(rewritten.end(), defOut.begin(), defOut.end());
      begin = end;
    }
    if (begin < stream.size())
      rewritten.insert(rewritten.end(), stream.begin() + static_cast<ptrdiff_t>(begin),
                       stream.end());
    bool fresh = !instantiatedDefs.empty();
    // Callees must precede their callers: a definition emitted earlier cannot
    // call a function defined later in C without a forward declaration.
    std::vector<Token> next;
    next.reserve(instantiatedDefs.size() + rewritten.size());
    next.insert(next.end(), instantiatedDefs.begin(), instantiatedDefs.end());
    next.insert(next.end(), rewritten.begin(), rewritten.end());
    instantiatedDefs.swap(next);
    if (!fresh) break;
  }

  // An instantiated function body may itself name a class template, and an
  // instantiated class body is scanned for nested uses when it is built; run
  // the class pass over the gathered function definitions too.
  size_t ignoredUse = std::string::npos;
  if (!expandClassUses(instantiatedDefs, ignoredUse)) return false;

  std::vector<Token> finalOut;
  finalOut.reserve(out2.size()+instantiatedDefs.size()+classDefs.size());
  size_t ins = 0;
  while (ins < out2.size()) {
    if (out2[ins].kind == TokKind::Punct && out2[ins].text == "#") {
      size_t nl = ins;
      while (nl < out2.size() && !(out2[nl].kind==TokKind::Whitespace && out2[nl].text.find('\n')!=std::string::npos)) ++nl;
      if (nl < out2.size()) ++nl;
      finalOut.insert(finalOut.end(), out2.begin()+ins, out2.begin()+nl);
      ins = nl;
    } else if (trivia(out2[ins])) { finalOut.push_back(out2[ins++]); }
    else break;
  }
  // An instantiated definition names element types in its parameter types, so
  // it has to follow the declarations in the translation unit before the first
  // call that needs it: put it at the start of the top-level declaration that
  // contains that call instead of immediately after the includes.
  size_t defInsert = ins;
  size_t firstUse = firstCallOut2;
  if (classFirstUse != std::string::npos &&
      (firstUse == std::string::npos || classFirstUse < firstUse))
    firstUse = classFirstUse;
  if (firstUse < out2.size()) {
    declStartAtTopLevel(out2, ins, firstUse, defInsert);
  }
  finalOut.insert(finalOut.end(), out2.begin()+ins, out2.begin()+defInsert);
  finalOut.insert(finalOut.end(), classDefs.begin(), classDefs.end());
  finalOut.insert(finalOut.end(), instantiatedDefs.begin(), instantiatedDefs.end());
  finalOut.insert(finalOut.end(), out2.begin()+defInsert, out2.end());
  tokens.swap(finalOut);
  return true;
}

bool lowerStlTemplates(std::vector<Token> &tokens, DiagnosticEngine &diags,
                       const std::string &filename,
                       bool allowBareString) {
  if (!lowerFunctionTemplates(tokens, diags, filename))
    return false;
  splitNestedTemplateClosers(tokens);
  rewriteInsertBracedPairs(tokens);
  std::vector<Token> output;
  std::vector<std::string> generated;
  size_t insertAt = 0;
  while (insertAt < tokens.size()) {
    if (tokens[insertAt].kind == TokKind::Punct && tokens[insertAt].text == "#") {
      size_t newline = insertAt;
      while (newline < tokens.size() && !(tokens[newline].kind == TokKind::Whitespace &&
                                         tokens[newline].text.find('\n') != std::string::npos))
        ++newline;
      output.insert(output.end(), tokens.begin() + insertAt, tokens.begin() + newline);
      insertAt = newline;
    } else if (trivia(tokens[insertAt])) {
      output.push_back(tokens[insertAt++]);
    } else {
      break;
    }
  }
  bool hasLegacyStringClass = !allowBareString;
  for (size_t k = 0; k + 1 < tokens.size(); ++k) {
    if (tokens[k].kind == TokKind::Identifier && tokens[k].text == "class" &&
        tokens[next(tokens, k + 1)].kind == TokKind::Identifier &&
        tokens[next(tokens, k + 1)].text == "string") {
      hasLegacyStringClass = true;
      break;
    }
  }
  for (size_t i = insertAt; i < tokens.size();) {
    size_t name = i;
    if (tokens[name].kind == TokKind::Identifier && tokens[name].text == "std" &&
        punct(tokens, next(tokens, name + 1), "::"))
      name = next(tokens, name + 2);
    size_t open = next(tokens, name + 1);
    bool isBareString = false;
    if (!hasLegacyStringClass && name < tokens.size() &&
        tokens[name].kind == TokKind::Identifier &&
        tokens[name].text == "string" && !punct(tokens, open, "<")) {
      size_t prev = name;
      while (prev > 0 && trivia(tokens[prev - 1])) --prev;
      bool badPrev = prev > 0 &&
          (punct(tokens, prev - 1, ".") || punct(tokens, prev - 1, "->") ||
           punct(tokens, prev - 1, "::") ||
           (tokens[prev - 1].kind == TokKind::Identifier &&
            (tokens[prev - 1].text == "class" ||
             tokens[prev - 1].text == "struct" ||
             tokens[prev - 1].text == "enum" ||
             tokens[prev - 1].text == "typedef")));
      if (!badPrev && open < tokens.size() &&
          tokens[open].kind == TokKind::Identifier) {
        size_t afterVar = next(tokens, open + 1);
        if (punct(tokens, afterVar, "=") || punct(tokens, afterVar, ";") ||
            punct(tokens, afterVar, "("))
          isBareString = true;
      }
    }
    if (isBareString) {
      std::string type = renderString(tokens, name + 1, name + 1, generated,
                                      filename, diags, tokens[i]);
      if (type.empty()) return false;
      Token replacement = tokens[i];
      replacement.kind = TokKind::Identifier;
      replacement.text = type;
      output.push_back(replacement);
      size_t close = name;
      size_t after = open;
      size_t callOpen = next(tokens, after + 1);
      if (punct(tokens, callOpen, "(")) {
        int nesting = 0;
        size_t callClose = callOpen;
        for (; callClose < tokens.size(); ++callClose) {
          if (punct(tokens, callClose, "(")) ++nesting;
          else if (punct(tokens, callClose, ")") && --nesting == 0) break;
        }
        size_t semicolon = callClose < tokens.size() ? next(tokens, callClose + 1) : tokens.size();
        if (callClose < tokens.size() && semicolon < tokens.size() &&
            punct(tokens, semicolon, ";")) {
          output.insert(output.end(), tokens.begin() + close + 1,
                        tokens.begin() + callOpen);
          Token equals = tokens[after]; equals.kind = TokKind::Punct; equals.text = "=";
          Token ctor = tokens[after]; ctor.kind = TokKind::Punct;
          ctor.text = type + "_ctor(" + spelling(tokens, callOpen + 1, callClose) + ")";
          output.push_back(equals);
          output.push_back(ctor);
          output.insert(output.end(), tokens.begin() + callClose + 1,
                        tokens.begin() + semicolon + 1);
          i = semicolon + 1;
          continue;
        }
      } else if (punct(tokens, callOpen, "=")) {
        size_t equalsIndex = callOpen;
        size_t initial = next(tokens, equalsIndex + 1);
        size_t semicolon = initial;
        int nesting = 0;
        for (; semicolon < tokens.size(); ++semicolon) {
          if (punct(tokens, semicolon, "(") || punct(tokens, semicolon, "[") ||
              punct(tokens, semicolon, "{")) ++nesting;
          else if (punct(tokens, semicolon, ")") || punct(tokens, semicolon, "]") ||
                   punct(tokens, semicolon, "}")) --nesting;
          else if (punct(tokens, semicolon, ";") && nesting == 0) break;
        }
        if (semicolon < tokens.size()) {
          output.insert(output.end(), tokens.begin() + close + 1,
                        tokens.begin() + equalsIndex);
          Token equals = tokens[equalsIndex]; equals.kind = TokKind::Punct; equals.text = "=";
          Token ctor = tokens[after]; ctor.kind = TokKind::Punct;
          ctor.text = type + "_ctor(" + spelling(tokens, initial, semicolon) + ")";
          output.push_back(equals);
          output.push_back(ctor);
          i = semicolon;
          continue;
        }
      } else if (punct(tokens, callOpen, ";")) {
        size_t semicolon = callOpen;
        output.insert(output.end(), tokens.begin() + close + 1,
                      tokens.begin() + semicolon);
        Token equals = tokens[after]; equals.kind = TokKind::Punct; equals.text = "=";
        Token ctor = tokens[after]; ctor.kind = TokKind::Punct;
        ctor.text = type + "_ctor(\"\")";
        output.push_back(equals);
        output.push_back(ctor);
        i = semicolon;
        continue;
      }
    }
    if (name >= tokens.size() || tokens[name].kind != TokKind::Identifier ||
        !stlTemplateName(tokens[name].text) ||
        !punct(tokens, open, "<")) {
      output.push_back(tokens[i++]);
      continue;
    }
    int depth = 0;
    size_t close = open;
    for (; close < tokens.size(); ++close) {
      if (punct(tokens, close, "<")) ++depth;
      else if (punct(tokens, close, ">") && --depth == 0) break;
    }
    if (close == tokens.size()) {
      diags.error("unterminated STL template", filename, tokens[i].line,
                  tokens[i].column);
      return false;
    }
    std::string type = renderType(tokens, i, close + 1, generated, filename, diags,
                                  tokens[i]);
    if (type.empty()) return false;
    Token replacement = tokens[i];
    replacement.kind = TokKind::Identifier;
    replacement.text = type;
    output.push_back(replacement);
    size_t after = next(tokens, close + 1);
    size_t callOpen = after < tokens.size() ? next(tokens, after + 1) : tokens.size();
    if (after < tokens.size() && tokens[after].kind == TokKind::Identifier &&
        punct(tokens, callOpen, "(")) {
      int nesting = 0;
      size_t callClose = callOpen;
      for (; callClose < tokens.size(); ++callClose) {
        if (punct(tokens, callClose, "(")) ++nesting;
        else if (punct(tokens, callClose, ")") && --nesting == 0) break;
      }
      size_t semicolon = callClose < tokens.size() ? next(tokens, callClose + 1) : tokens.size();
      if (callClose == tokens.size() || semicolon == tokens.size() ||
          !punct(tokens, semicolon, ";")) {
        diags.error("unterminated STL declaration", filename, tokens[i].line,
                    tokens[i].column);
        return false;
      }
      output.insert(output.end(), tokens.begin() + close + 1,
                    tokens.begin() + callOpen);
      Token equals = tokens[after]; equals.kind = TokKind::Punct; equals.text = "=";
      Token ctor = tokens[after]; ctor.kind = TokKind::Punct;
      ctor.text = type + "_ctor(" + spelling(tokens, callOpen + 1, callClose) + ")";
      output.push_back(equals);
      output.push_back(ctor);
      output.insert(output.end(), tokens.begin() + callClose + 1,
                    tokens.begin() + semicolon + 1);
      i = semicolon + 1;
      continue;
    }
    if (after < tokens.size() && tokens[after].kind == TokKind::Identifier &&
        punct(tokens, next(tokens, after + 1), "=")) {
      size_t equalsIndex = next(tokens, after + 1);
      size_t initial = next(tokens, equalsIndex + 1);
      size_t semicolon = initial;
      int nesting = 0;
      for (; semicolon < tokens.size(); ++semicolon) {
        if (punct(tokens, semicolon, "(") || punct(tokens, semicolon, "[") ||
            punct(tokens, semicolon, "{")) ++nesting;
        else if (punct(tokens, semicolon, ")") || punct(tokens, semicolon, "]") ||
                 punct(tokens, semicolon, "}")) --nesting;
        else if (punct(tokens, semicolon, ";") && nesting == 0) break;
      }
      if (semicolon == tokens.size()) {
        diags.error("unterminated STL declaration", filename, tokens[i].line,
                    tokens[i].column);
        return false;
      }
      if (punct(tokens, initial, "{")) {
        size_t braceClose = initial;
        int bdepth = 0;
        for (; braceClose < semicolon; ++braceClose) {
          if (punct(tokens, braceClose, "{")) ++bdepth;
          else if (punct(tokens, braceClose, "}") && --bdepth == 0) break;
        }
        if (braceClose >= semicolon) {
          diags.error("unterminated STL initializer list", filename,
                      tokens[i].line, tokens[i].column);
          return false;
        }
        std::vector<std::string> items;
        size_t itemStart = initial + 1;
        int depth = 0;
        for (size_t k = initial + 1; k < braceClose; ++k) {
          if (punct(tokens, k, "(") || punct(tokens, k, "[") ||
              punct(tokens, k, "{")) {
            ++depth;
          } else if (punct(tokens, k, ")") || punct(tokens, k, "]") ||
                     punct(tokens, k, "}")) {
            --depth;
          } else if (punct(tokens, k, ",") && depth == 0) {
            std::string elem = spelling(tokens, itemStart, k);
            if (!elem.empty()) items.push_back(elem);
            itemStart = k + 1;
          }
        }
        std::string tail = spelling(tokens, itemStart, braceClose);
        if (!tail.empty()) items.push_back(tail);

        if (tokens[name].text == "array" || tokens[name].text == "inplace_vector") {
          std::vector<std::string> tplArgs;
          size_t tStart = open + 1;
          int tDepth = 0;
          for (size_t k = open + 1; k < close; ++k) {
            if (punct(tokens, k, "<") || punct(tokens, k, "(")) ++tDepth;
            else if (punct(tokens, k, ">") || punct(tokens, k, ")")) --tDepth;
            else if (punct(tokens, k, ",") && tDepth == 0) {
              tplArgs.push_back(spelling(tokens, tStart, k));
              tStart = k + 1;
            }
          }
          tplArgs.push_back(spelling(tokens, tStart, close));
          if (tplArgs.size() >= 2 && !tplArgs[1].empty()) {
            bool allDigits = true;
            for (unsigned char ch : tplArgs[1]) {
              if (!std::isdigit(ch)) { allDigits = false; break; }
            }
            if (allDigits) {
              size_t fixedCap = 0;
              bool capOverflow = false;
              for (unsigned char ch : tplArgs[1]) {
                unsigned digit = static_cast<unsigned>(ch - '0');
                if (fixedCap > (std::numeric_limits<size_t>::max() - digit) /
                                   10u) {
                  capOverflow = true;
                  break;
                }
                fixedCap = fixedCap * 10u + digit;
              }
              // A capacity that overflows size_t was already rejected when
              // the container type was lowered; there is nothing to compare.
              if (!capOverflow && items.size() > fixedCap) {
                diags.error("too many initializers for '" + tokens[name].text +
                            "<..., " + std::to_string(fixedCap) + ">': got " +
                            std::to_string(items.size()) + ", capacity is " +
                            std::to_string(fixedCap),
                            filename, tokens[initial].line,
                            tokens[initial].column);
                return false;
              }
            }
          }
        }

        std::string varName = tokens[after].text;
        output.insert(output.end(), tokens.begin() + close + 1,
                      tokens.begin() + equalsIndex);
        Token equals = tokens[equalsIndex]; equals.kind = TokKind::Punct; equals.text = "=";
        Token ctor = tokens[after]; ctor.kind = TokKind::Punct;
        ctor.text = type + (type.rfind("__cplus_stl_string_view_", 0) == 0 ? "_ctor((const char*)0)" :
                            type.rfind("__cplus_stl_span_", 0) == 0 ? "_ctor((void*)0, 0u)" :
                            type.rfind("__cplus_stl_string_", 0) == 0 ? "_ctor(\"\")" : "_ctor()");
        output.push_back(equals);
        output.push_back(ctor);
        output.push_back(tokens[semicolon]);

        std::string initStmt;
        bool isArr = type.rfind("__cplus_stl_array_", 0) == 0;
        bool isMap = (type.find("_map_") != std::string::npos ||
                      type.find("_multimap_") != std::string::npos);
        for (size_t idx = 0; idx < items.size(); ++idx) {
          if (isArr) {
            initStmt += " " + varName + ".set(" + std::to_string(idx) + "u, " + items[idx] + ");";
          } else if (isMap && items[idx].size() >= 2 && items[idx].front() == '{' &&
                     items[idx].back() == '}') {
            std::string inner = items[idx].substr(1, items[idx].size() - 2);
            initStmt += " " + varName + ".insert(" + inner + ");";
          } else {
            initStmt += " " + varName + ".push(" + items[idx] + ");";
          }
        }
        if (!initStmt.empty()) {
          std::vector<Token> initToks = lexCPlus(initStmt);
          if (!initToks.empty() && initToks.back().kind == TokKind::EndOfFile)
            initToks.pop_back();
          for (Token &itok : initToks) {
            itok.line = tokens[after].line;
            itok.column = tokens[after].column;
            itok.offset = tokens[after].offset;
          }
          output.insert(output.end(), initToks.begin(), initToks.end());
        }
        i = semicolon + 1;
        continue;
      }
      output.insert(output.end(), tokens.begin() + close + 1,
                    tokens.begin() + equalsIndex);
      Token equals = tokens[equalsIndex]; equals.kind = TokKind::Punct; equals.text = "=";
      std::string initSpelling = spelling(tokens, initial, semicolon);
      bool wrapInCtor =
          type.rfind("__cplus_stl_string_view_", 0) == 0 ||
          type.rfind("__cplus_stl_span_", 0) == 0 ||
          (type.rfind("__cplus_stl_string_", 0) == 0 &&
           (tokens[initial].kind == TokKind::StringLit ||
            initSpelling.find(".c_str") != std::string::npos));
      if (wrapInCtor) {
        Token ctor = tokens[after]; ctor.kind = TokKind::Punct;
        ctor.text = type + "_ctor(" + initSpelling + ")";
        output.push_back(equals);
        output.push_back(ctor);
      } else {
        output.push_back(equals);
        output.insert(output.end(), tokens.begin() + initial,
                      tokens.begin() + semicolon);
      }
      i = semicolon;
      continue;
    }
    if (after < tokens.size() && tokens[after].kind == TokKind::Identifier &&
        punct(tokens, next(tokens, after + 1), ";")) {
      size_t semicolon = next(tokens, after + 1);
      output.insert(output.end(), tokens.begin() + close + 1,
                    tokens.begin() + semicolon);
      Token equals = tokens[after]; equals.kind = TokKind::Punct; equals.text = "=";
      Token ctor = tokens[after]; ctor.kind = TokKind::Punct;
      ctor.text = type + (type.rfind("__cplus_stl_string_view_", 0) == 0 ? "_ctor((const char*)0)" :
                          type.rfind("__cplus_stl_span_", 0) == 0 ? "_ctor((void*)0, 0u)" :
                          type.rfind("__cplus_stl_string_", 0) == 0 ? "_ctor(\"\")" : "_ctor()");
      output.push_back(equals);
      output.push_back(ctor);
      i = semicolon;
      continue;
    }
    i = close + 1;
  }
  std::string prefix;
  for (const auto &code : generated) prefix += code + "\n";
  std::vector<Token> wrappers = lexCPlus(prefix);
  if (!wrappers.empty() && wrappers.back().kind == TokKind::EndOfFile)
    wrappers.pop_back();
  // A wrapper must follow the element types it names, and must precede the
  // first declaration that uses it -- a policy container used as a class field
  // is such a use, so the field type has to be complete at the field.
  std::set<std::string> wrapperNames;
  for (const auto &tok : wrappers)
    if (tok.kind == TokKind::Identifier)
      wrapperNames.insert(tok.text);
  size_t declaredEnd = insertAt;
  size_t firstUse = output.size();
  {
    int depth = 0;
    int parenDepth = 0;
    size_t declStart = insertAt;
    bool inDecl = false;
    bool declNamesWrapper = false;
    for (size_t i = insertAt; i < output.size(); ++i) {
      const Token &t = output[i];
      if (trivia(t)) continue;
      if (!inDecl) {
        declStart = i;
        inDecl = true;
        declNamesWrapper = false;
      }
      if (t.kind == TokKind::Identifier) {
        if (wrapperNames.count(t.text) != 0) declNamesWrapper = true;
        bool registeredWrapper =
            t.text.rfind("__cplus_stl_", 0) == 0 ||
            t.text.rfind("__cplus_datastack_", 0) == 0 ||
            t.text.rfind("__cplus_pool_", 0) == 0;
        if (registeredWrapper && wrapperNames.count(t.text) != 0 &&
            firstUse == output.size())
          firstUse = declStart;
      }
      bool ends = false;
      if (t.kind == TokKind::Punct) {
        if (t.text == "{") {
          ++depth;
        } else if (t.text == "}") {
          if (depth > 0) --depth;
          if (depth == 0) {
            size_t after = next(output, i + 1);
            ends = !(after < output.size() && punct(output, after, ";"));
          }
        } else if (t.text == "(") {
          ++parenDepth;
        } else if (t.text == ")") {
          if (parenDepth > 0) --parenDepth;
        } else if (t.text == ";" && depth == 0 && parenDepth == 0) {
          ends = true;
        }
      }
      if (ends) {
        if (declNamesWrapper) declaredEnd = i + 1;
        inDecl = false;
      }
    }
  }
  size_t defInsert = declaredEnd < firstUse ? declaredEnd : firstUse;
  if (defInsert < insertAt) defInsert = insertAt;
  if (defInsert > output.size()) defInsert = output.size();

  tokens.clear();
  tokens.insert(tokens.end(), output.begin(), output.begin() + defInsert);
  tokens.insert(tokens.end(), wrappers.begin(), wrappers.end());
  tokens.insert(tokens.end(), output.begin() + defInsert, output.end());
  return true;
}

std::vector<std::string> extractTemplateDeclarations(const std::string &source) {
  std::vector<Token> tokens = lexCPlus(source);
  std::vector<std::string> declarations;
  for (size_t i = 0; i < tokens.size(); ++i) {
    if (tokens[i].kind != TokKind::Identifier || tokens[i].text != "template")
      continue;
    size_t lt = next(tokens, i + 1);
    if (!punct(tokens, lt, "<"))
      continue;
    int depth = 0;
    size_t gt = lt;
    for (; gt < tokens.size(); ++gt) {
      if (punct(tokens, gt, "<")) ++depth;
      else if (punct(tokens, gt, ">")) {
        --depth;
        if (depth == 0) break;
      }
    }
    if (gt >= tokens.size())
      continue;
    size_t head = next(tokens, gt + 1);
    if (head >= tokens.size())
      continue;
    size_t last = head;
    if (tokens[head].kind == TokKind::Identifier &&
        (tokens[head].text == "class" || tokens[head].text == "struct")) {
      size_t open = head;
      while (open < tokens.size() && !punct(tokens, open, "{"))
        open = next(tokens, open + 1);
      if (open >= tokens.size())
        continue;
      int braces = 0;
      size_t close = open;
      for (; close < tokens.size(); ++close) {
        if (punct(tokens, close, "{")) ++braces;
        else if (punct(tokens, close, "}")) {
          if (--braces == 0) break;
        }
      }
      if (close >= tokens.size())
        continue;
      last = close;
    } else {
      size_t paren = head;
      while (paren < tokens.size() && !punct(tokens, paren, "(") &&
             !punct(tokens, paren, ";") && !punct(tokens, paren, "{"))
        paren = next(tokens, paren + 1);
      if (paren >= tokens.size() || !punct(tokens, paren, "("))
        continue;
      int parens = 0;
      size_t rp = paren;
      for (; rp < tokens.size(); ++rp) {
        if (punct(tokens, rp, "(")) ++parens;
        else if (punct(tokens, rp, ")")) {
          if (--parens == 0) break;
        }
      }
      if (rp >= tokens.size())
        continue;
      size_t stop = next(tokens, rp + 1);
      while (stop < tokens.size() && !punct(tokens, stop, "{") &&
             !punct(tokens, stop, ";"))
        stop = next(tokens, stop + 1);
      if (stop >= tokens.size())
        continue;
      last = stop;
      if (punct(tokens, stop, "{")) {
        int braces = 0;
        for (; last < tokens.size(); ++last) {
          if (punct(tokens, last, "{")) ++braces;
          else if (punct(tokens, last, "}")) {
            if (--braces == 0) break;
          }
        }
        if (last >= tokens.size())
          continue;
      }
    }
    size_t begin = tokens[i].offset;
    size_t end = tokens[last].offset + tokens[last].text.size();
    if (end > begin && end <= source.size())
      declarations.push_back(source.substr(begin, end - begin));
    i = last;
  }
  return declarations;
}

bool usesStlTemplates(const std::string &source) {
  if (source.find("stdlib/string.hp") != std::string::npos)
    return false;
  std::vector<Token> tokens = lexCPlus(source);
  for (size_t i = 0; i < tokens.size(); ++i) {
    if (tokens[i].kind != TokKind::Identifier)
      continue;
    if (stlTemplateName(tokens[i].text)) {
      size_t open = next(tokens, i + 1);
      if (punct(tokens, open, "<"))
        return true;
    }
    if (tokens[i].text == "string") {
      size_t var = next(tokens, i + 1);
      size_t after = var < tokens.size() ? next(tokens, var + 1) : tokens.size();
      if (var < tokens.size() && tokens[var].kind == TokKind::Identifier &&
          (punct(tokens, after, "=") || punct(tokens, after, ";")))
        return true;
    }
  }
  return false;
}

} // namespace cplus
