"""Pluggable image/video generation backends.

gamekit never talks to a generation service itself. You give it an object with some of these
methods (or adapt plain functions with `CallableBackend`) and the `generate_image` /
`generate_video` tools route through it. Set GAMEKIT_BACKEND="package.module:factory" to have the
CLI / `Toolbox.from_env()` load yours.

Capability -> tool: text_to_image, image_to_image (1 source), reference_to_image (2+ sources),
image_to_video (1 still). Missing capabilities raise `NotSupported` with an actionable message.
"""
from __future__ import annotations

import importlib
import os
import shutil
from pathlib import Path
from typing import Any, Callable

from PIL import Image

CAPABILITIES = ("text_to_image", "image_to_image", "reference_to_image", "image_to_video")


class BackendError(RuntimeError):
    """The generation service failed or returned unusable output."""


class NotSupported(BackendError):
    """This backend lacks the requested capability."""


class ImageBackend:
    """Base class. Subclass and implement what your service supports; each returns a Path of the
    written file (or raw bytes - the caller will write them)."""

    name = "base"

    @property
    def capabilities(self) -> frozenset[str]:
        # a capability is supported when the subclass overrides the base method
        return frozenset(c for c in CAPABILITIES if getattr(type(self), c) is not getattr(ImageBackend, c))

    def _no(self, cap: str):
        raise NotSupported(f"Backend '{self.name}' does not support {cap}. Supported: {sorted(self.capabilities) or 'none'}.")

    def text_to_image(self, prompt: str, *, aspect_ratio: str | None = None):  # noqa: D401
        self._no("text_to_image")

    def image_to_image(self, prompt: str, image: Path, *, aspect_ratio: str | None = None):
        self._no("image_to_image")

    def reference_to_image(self, prompt: str, images: list[Path], *, aspect_ratio: str | None = None):
        self._no("reference_to_image")

    def image_to_video(self, prompt: str, image: Path, *, duration: int = 6, resolution: str = "480p"):
        self._no("image_to_video")


class CallableBackend(ImageBackend):
    """Adapt plain functions. Each returns bytes or a file path; signatures:

        text_to_image(prompt, *, aspect_ratio=None)
        image_to_image(prompt, image, *, aspect_ratio=None)            # image: Path
        reference_to_image(prompt, images, *, aspect_ratio=None)       # images: list[Path]
        image_to_video(prompt, image, *, duration=6, resolution="480p")
    """

    def __init__(self, name: str = "callable", **fns: Callable[..., Any]):
        bad = set(fns) - set(CAPABILITIES)
        if bad:
            raise ValueError(f"unknown capabilities {sorted(bad)}; use {CAPABILITIES}")
        self.name = name
        self._fns = fns

    @property
    def capabilities(self) -> frozenset[str]:
        return frozenset(self._fns)

    def _call(self, cap: str, *a, **kw):
        fn = self._fns.get(cap)
        if fn is None:
            self._no(cap)
        return fn(*a, **kw)

    def text_to_image(self, prompt, *, aspect_ratio=None):
        return self._call("text_to_image", prompt, aspect_ratio=aspect_ratio)

    def image_to_image(self, prompt, image, *, aspect_ratio=None):
        return self._call("image_to_image", prompt, image, aspect_ratio=aspect_ratio)

    def reference_to_image(self, prompt, images, *, aspect_ratio=None):
        return self._call("reference_to_image", prompt, images, aspect_ratio=aspect_ratio)

    def image_to_video(self, prompt, image, *, duration=6, resolution="480p"):
        return self._call("image_to_video", prompt, image, duration=duration, resolution=resolution)


def load_backend(spec: str | None = None) -> ImageBackend | None:
    """Load 'package.module:attr' (spec or $GAMEKIT_BACKEND). attr may be a backend or a zero-arg factory."""
    # (Shattered Dreams) only an explicit spec from the caller's own code: no module is imported because of an environment
    # variable, so a generation backend is never code picked up from outside the studio
    if not spec:
        return None
    mod, _, attr = spec.partition(":")
    if not attr:
        raise ValueError("backend spec must look like 'package.module:factory_or_instance'")
    obj = getattr(importlib.import_module(mod), attr)
    return obj() if callable(obj) and not isinstance(obj, ImageBackend) else obj


def _materialize(result: Any, out_path: Path, *, kind: str) -> Path:
    out_path.parent.mkdir(parents=True, exist_ok=True)
    if isinstance(result, (bytes, bytearray)):
        out_path.write_bytes(bytes(result))
    elif isinstance(result, (str, Path)):
        src = Path(result)
        if not src.is_file():
            raise BackendError(f"backend returned a path that does not exist: {src}")
        if src.resolve() != out_path.resolve():
            shutil.copyfile(src, out_path)
    else:
        raise BackendError(f"backend returned {type(result).__name__}; expected bytes or a file path")
    if kind == "image":
        try:
            with Image.open(out_path) as im:
                im.verify()
        except Exception as e:  # noqa: BLE001
            raise BackendError(f"backend output is not a valid image: {e}") from e
    elif out_path.stat().st_size == 0:
        raise BackendError("backend returned an empty video file")
    return out_path


def generate_image(backend: ImageBackend | None, prompt: str, out_path: Path, *, image: Path | None = None,
                   images: list[Path] | None = None, aspect_ratio: str | None = None, save_prompt: bool = True) -> dict:
    """Route to text/image/reference generation: no refs -> text_to_image; one -> image_to_image; 2+ -> reference_to_image."""
    if backend is None:
        raise NotSupported("No generation backend configured: the deterministic tools (planning, sprite processing, QC, atlases, maps, tiles, the rig route) work without one.")
    if image is not None and images:
        raise ValueError("pass either `image` (one source) or `images` (2+ sources), not both")
    if images is not None and len(images) < 2:
        raise ValueError("`images` needs 2+ paths; for one source use `image`")
    if not prompt.strip():
        raise ValueError("prompt is empty")
    if images:
        route, res = "reference_to_image", backend.reference_to_image(prompt, images, aspect_ratio=aspect_ratio)
    elif image is not None:
        route, res = "image_to_image", backend.image_to_image(prompt, image, aspect_ratio=aspect_ratio)
    else:
        route, res = "text_to_image", backend.text_to_image(prompt, aspect_ratio=aspect_ratio)
    _materialize(res, out_path, kind="image")
    if save_prompt:
        out_path.with_name(out_path.stem + ".prompt.txt").write_text(prompt, encoding="utf-8")
    with Image.open(out_path) as im:
        size = list(im.size)
    return {"output": str(out_path), "route": route, "size": size, "backend": getattr(backend, "name", "?")}


def generate_video(backend: ImageBackend | None, prompt: str, image: Path, out_path: Path, *, duration: int = 6,
                   resolution: str = "480p") -> dict:
    if backend is None:
        raise NotSupported("No generation backend configured.")
    res = backend.image_to_video(prompt, image, duration=duration, resolution=resolution)
    _materialize(res, out_path, kind="video")
    out_path.with_name(out_path.stem + ".prompt.txt").write_text(prompt, encoding="utf-8")
    return {"output": str(out_path), "duration": duration, "resolution": resolution}
