#ifndef CPLUS_STL_TEMPLATE_LOWERING_H
#define CPLUS_STL_TEMPLATE_LOWERING_H

#include <set>
#include <string>
#include <vector>

namespace cplus {

class DiagnosticEngine;
struct Token;

bool lowerStlTemplates(std::vector<Token> &tokens, DiagnosticEngine &diags,
                       const std::string &filename,
                       bool allowBareString = true);
bool usesStlTemplates(const std::string &source);

/// Names of class templates monomorphised in the current translation unit.
/// Their methods get internal linkage so two translation units that
/// instantiate the same specialisation do not define duplicate symbols.
bool isTemplateInstantiatedClass(const std::string &name);

/// Source text of each top-level `template <...>` declaration in `source`.
/// Used to carry templates defined in `.hp` headers into the including
/// translation unit, where lowerStlTemplates instantiates them per TU.
std::vector<std::string> extractTemplateDeclarations(const std::string &source);

} // namespace cplus

#endif
