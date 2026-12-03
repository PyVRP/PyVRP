#ifndef PYVRP_CONSTANTS_H
#define PYVRP_CONSTANTS_H

#include <cstdint>

namespace pyvrp
{
// Default value for missing distance and duration matrix entries.
inline constexpr int64_t MAX_VALUE = 1'000'000'000;

// Absolute tolerance for cost comparisons.
inline constexpr double TOL = 1e-5;
}  // namespace pyvrp

#endif  // PYVRP_CONSTANTS_H
