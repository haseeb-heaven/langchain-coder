//===- OwnershipSummary.cpp - cross-TU ownership summary sidecar -*- C++ -*-===//
//
// Serializes the ownership effects of externally visible functions beside the
// object file produced by `c+ build -c`. A dependent translation unit reads
// the sidecar so cross-file use-after-free, double-free, ownership leak and
// invalid-transfer checks see the callee's real effects without re-analysing
// its source.
//
// The format is deliberately line-oriented and versioned: it has no parser
// dependencies and an unrecognised version fails closed instead of silently
// dropping every effect.
//
//===----------------------------------------------------------------------===//

#include "Analysis/OwnershipAnalysis.h"

#include <fstream>
#include <sstream>

namespace cplus {
namespace {

const char *kHeader = "cplus-ownership-summary 1";

std::string joinSlots(const std::set<int> &slots,
                      const std::map<int, std::set<std::string>> &fields) {
  std::string out;
  auto append = [&](const std::string &item) {
    if (!out.empty())
      out += ",";
    out += item;
  };
  for (int slot : slots)
    append(std::to_string(slot));
  for (const auto &kv : fields)
    for (const std::string &path : kv.second)
      if (!path.empty())
        append(std::to_string(kv.first) + "." + path);
  return out.empty() ? "-" : out;
}

bool isIdentifierSegment(const std::string &seg) {
  if (seg.empty())
    return false;
  for (char c : seg) {
    const bool alpha = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    const bool digit = c >= '0' && c <= '9';
    if (!alpha && !digit && c != '_')
      return false;
  }
  return true;
}

bool parseFreeSlots(const std::string &text, std::set<int> &slots,
                    std::map<int, std::set<std::string>> *fields) {
  if (text == "-")
    return true;
  std::stringstream ss(text);
  std::string item;
  while (std::getline(ss, item, ',')) {
    if (item.empty())
      return false;
    const size_t dot = item.find('.');
    const std::string head =
        dot == std::string::npos ? item : item.substr(0, dot);
    std::stringstream is(head);
    int slot = 0;
    char extra = 0;
    if (!(is >> slot) || slot < 0 || (is >> extra))
      return false;
    if (dot == std::string::npos) {
      slots.insert(slot);
      continue;
    }
    if (!fields)
      return false;
    const std::string path = item.substr(dot + 1);
    if (path.empty() || path.front() == '.' || path.back() == '.')
      return false;
    std::stringstream ps(path);
    std::string seg;
    while (std::getline(ps, seg, '.'))
      if (!isIdentifierSegment(seg))
        return false;
    (*fields)[slot].insert(path);
  }
  return true;
}

bool parseSlots(const std::string &text, std::set<int> &out) {
  return parseFreeSlots(text, out, nullptr);
}

} // namespace

std::string ownershipSummarySidecarPath(const std::string &objectPath) {
  return objectPath + ".cplus-summary";
}

bool writeOwnershipSummarySidecar(
    const std::string &path, const std::string &sourceName,
    const std::map<std::string, OwnershipSummary> &summaries,
    std::string *err) {
  std::ofstream os(path, std::ios::binary | std::ios::trunc);
  if (!os) {
    if (err)
      *err = "cannot open '" + path + "' for writing";
    return false;
  }
  os << kHeader << "\n";
  os << "source " << sourceName << "\n";
  for (const auto &kv : summaries) {
    const OwnershipSummary &s = kv.second;
    os << "fn " << kv.first << " frees="
       << joinSlots(s.freesArgs, s.freesFields)
       << " borrows=" << joinSlots(s.borrowsArgs, {})
       << " takes=" << joinSlots(s.takesOwnershipArgs, {})
       << " returns=" << (s.returnsOwned ? 1 : 0) << "\n";
  }
  if (!os.good()) {
    if (err)
      *err = "write failed for '" + path + "'";
    return false;
  }
  return true;
}

bool readOwnershipSummarySidecar(
    const std::string &path,
    std::map<std::string, OwnershipSummary> &out, std::string *err) {
  std::ifstream is(path);
  if (!is) {
    if (err)
      *err = "cannot open summary file '" + path + "'";
    return false;
  }
  std::string line;
  if (!std::getline(is, line) || line != kHeader) {
    if (err)
      *err = "unsupported or malformed ownership summary header in '" + path +
             "'";
    return false;
  }
  while (std::getline(is, line)) {
    if (line.empty())
      continue;
    if (line.rfind("source ", 0) == 0)
      continue;
    if (line.rfind("fn ", 0) != 0) {
      if (err)
        *err = "malformed ownership summary line in '" + path + "': " + line;
      return false;
    }
    std::istringstream ls(line.substr(3));
    std::string name, freesTok, borrowsTok, takesTok, returnsTok;
    if (!(ls >> name >> freesTok >> borrowsTok >> takesTok >> returnsTok) ||
        name.empty() || freesTok.rfind("frees=", 0) != 0 ||
        borrowsTok.rfind("borrows=", 0) != 0 ||
        takesTok.rfind("takes=", 0) != 0 ||
        returnsTok.rfind("returns=", 0) != 0) {
      if (err)
        *err = "malformed ownership summary record in '" + path + "': " + line;
      return false;
    }
    OwnershipSummary summary;
    if (!parseFreeSlots(freesTok.substr(6), summary.freesArgs,
                        &summary.freesFields) ||
        !parseSlots(borrowsTok.substr(8), summary.borrowsArgs) ||
        !parseSlots(takesTok.substr(6), summary.takesOwnershipArgs) ||
        (returnsTok.substr(8) != "0" && returnsTok.substr(8) != "1")) {
      if (err)
        *err = "invalid ownership summary value in '" + path + "': " + line;
      return false;
    }
    summary.returnsOwned = returnsTok.substr(8) == "1";
    out[name] = summary;
  }
  return true;
}

} // namespace cplus
