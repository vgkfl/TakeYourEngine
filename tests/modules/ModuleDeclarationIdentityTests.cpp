// Run the same C contract vectors with the C++ compiler as well.
#include <ModuleManager/include/Support/tye/module/HostRequestAuthor.h>
// This translation unit knows the author feature matrix; the C unit does not.
// Identical explicit input must keep the same canonical golden in both.
#include "ModuleDeclarationIdentityTests.c"
