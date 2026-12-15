#include "psprecomp/runtime.hpp"

namespace psprecomp {

// Linked only while profiles/p2is/generated is empty so the bootstrap builds
// cleanly before AOT code generation.
void register_generated_functions(Runtime &) {}

} // namespace psprecomp
