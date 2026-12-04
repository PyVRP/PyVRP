import sys

from pyvrp._pyvrp import MAX_VALUE as _MAX_VALUE
from pyvrp._pyvrp import TOL as _TOL

TOL = _TOL
"""
Absolute tolerance for floating-point cost comparisons.
"""

MAX_VALUE = _MAX_VALUE
"""
The largest value that can be passed for any element of the input distance or
duration matrices (including missing values). Passing larger values warns about
possible overflow due to scaling issues.
"""

MAX_SIZE = 2 * sys.maxsize + 1
"""
Maximum unsigned size (the maximum value of a ``size_t``) on this platform.
"""
