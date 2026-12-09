// The second translated set (arm64_recomp.py --extra-table) is not used by
// UnityRecomp: every function is in the main table.
#include "recomp_ctx.h"

namespace recomp
{
    extern const FunctionEntry kExtraFunctionTable[] = { { 0, nullptr } };
    extern const size_t kExtraFunctionCount = 0;
}
