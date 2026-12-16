"""armature_gen: automatic Mixamo-compatible rigging, sprites, gear, atlases (your v2 + v3's renderer, delta 130).

`from sdtools.armature_gen import rig_character` is what the Forge pipeline and the skin tools use."""
from .rig import rig_character  # noqa: F401

__all__ = ["rig_character"]
