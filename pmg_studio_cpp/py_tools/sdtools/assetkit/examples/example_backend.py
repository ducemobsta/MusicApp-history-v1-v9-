"""Example: wiring YOUR generation service into gamekit.

Copy this file, replace the three stub functions with calls to whatever you use (a hosted model API,
a local Stable Diffusion server, your own gateway). Each must return image bytes (PNG/JPEG) or a path to
a file it wrote. Then either

    export GAMEKIT_BACKEND="example_backend:make_backend"          # CLI / Toolbox.from_env()
or
    from example_backend import make_backend; Toolbox("project", backend=make_backend())

Only implement what your service supports - missing capabilities are reported to the model as
`unsupported_capability` and `capabilities` lists what is available.
"""
from pathlib import Path

from sdtools.assetkit import CallableBackend


def text_to_image(prompt: str, *, aspect_ratio: str | None = None) -> bytes:
    raise NotImplementedError("call your text-to-image API here and return the image bytes")


def image_to_image(prompt: str, image: Path, *, aspect_ratio: str | None = None) -> bytes:
    raise NotImplementedError("send `image` (a Path) + prompt to your edit endpoint")


def image_to_video(prompt: str, image: Path, *, duration: int = 6, resolution: str = "480p") -> Path:
    raise NotImplementedError("optional: only needed for video2dsprite")


def make_backend() -> CallableBackend:
    return CallableBackend(
        "my-service",
        text_to_image=text_to_image,
        image_to_image=image_to_image,
        # reference_to_image=...,   # 2+ reference images, if supported
        # image_to_video=image_to_video,
    )
