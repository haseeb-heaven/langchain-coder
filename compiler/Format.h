//===- Format.h - C+ source formatter ---------------------------*- C++ -*-===//
//
// `c+ fmt`: a token-preserving source formatter. It rewrites whitespace and
// indentation only; the sequence of tokens (identifiers, literals, comments
// and punctuators) is never changed, so formatting cannot change meaning.
//
//===----------------------------------------------------------------------===//

#ifndef CPLUS_FORMAT_H
#define CPLUS_FORMAT_H

#include <string>

namespace llvm { class raw_ostream; }

namespace cplus {

/// Format `source` and return the result. Token sequence is preserved:
/// re-lexing the output yields the same non-whitespace tokens in the same
/// order. Idempotent: formatting the output again returns it unchanged.
std::string formatCPlusSource(const std::string &source);

/// Entry point for the `c+ fmt [options] file...` subcommand.
///   default   write the formatted source to `out`
///   -i        rewrite each file in place
///   --check   exit 1 and report every file whose content is not formatted
int runFormatCommand(int argc, char **argv, llvm::raw_ostream &out,
                     llvm::raw_ostream &err);

} // namespace cplus

#endif // CPLUS_FORMAT_H
