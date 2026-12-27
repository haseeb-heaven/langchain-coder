//===- SourceBorrowCheck.h - C+ token-level borrow/thread checks --*- C++ -*-===//
//
// Dependency-free checks that run in the LLVM-free frontend used by the browser
// and WASM build, where Clang libtooling (AstSafetyCheck) cannot link.
//
// Currently detects:
//   * same-call write/write aliasing of one object against a same-TU callee
//     whose two or more pointer parameters are written through
//     (`both(&x, &x)`);
//   * thread creation in the single-threaded WASI target, which fails closed
//     with a CPLUS-WASM diagnostic because data-race analysis is native-only.
//
//===----------------------------------------------------------------------===//

#ifndef CPLUS_SOURCEBORROWCHECK_H
#define CPLUS_SOURCEBORROWCHECK_H

#include "Diagnostics.h"

#include <string>

namespace cplus {

/// Report same-call write/write aliasing against same-TU callees.
void checkSameCallAliasing(const std::string &source, DiagnosticEngine &diags,
                           const std::string &filename);

/// Fail closed with a clear diagnostic when the source creates threads.
void checkUnsupportedThreads(const std::string &source, DiagnosticEngine &diags,
                             const std::string &filename);

} // namespace cplus

#endif // CPLUS_SOURCEBORROWCHECK_H
