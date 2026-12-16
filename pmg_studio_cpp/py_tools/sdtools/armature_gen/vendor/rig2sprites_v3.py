"""rig2sprites_v3 -- an alias of rig2sprites (delta 180).

The two renderers were merged: everything v3 could do, plus the grading, quantising, LOD and light-vector work
that only v2 had. This module stays so that `--engine v3` and anything importing this name keep working; it is
the same module object, not a copy, so there is nothing to drift.
"""
from .rig2sprites import *            # noqa: F401,F403
from . import rig2sprites as _merged

# the star-import skips underscored names and anything not in __all__; the callers of this module reach for
# module-level tables and helpers by name, so bind whatever is not already here.
for _n in dir(_merged):
    if _n not in globals():
        globals()[_n] = getattr(_merged, _n)
del _n

main = _merged.main
