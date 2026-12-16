"""armature_gen command line.

  python -m armature_gen rig     char.glb [-o char_rigged.glb] [--clips all|none|Walking,Attack] [--no-fingers]
                                 [--sigma 0.02] [--override LeftHand=x,y,z ...]
                                 [--library set/clip,"Full Name" --library-group dance --library-game fighter]
                                 (Shattered Dreams: clips of the animation library on the character too)
  python -m armature_gen sprites rigged.glb  <any rig2sprites option>   (render a rigged GLB;
                                 v3 = the style / shader renderer: --style realistic|pixel|comic|toon-pop, --shader matcap ...)
  python -m armature_gen make    char.glb    <rig options> -- <rig2sprites options>   (rig + render in one go)
  python -m armature_gen equip   hero_rigged.glb vest.glb helmet.glb -o hero_equipped.glb [--keep-body] [--scale S] [--offset x,y,z]
  python -m armature_gen pack    sprites/ -o atlas/ [--max-sheet 2048] [--pot] [--indexed 32 | --palette-colors pop] [--variants "red=0,blue=200"]
                                 [--format rgba4444] [--compress astc]   (trim + pack sheets into small runtime atlases)
  python -m armature_gen fx      burst --set text=POW! -o pow.svg [--png pow.png] [--anim] [--frames 12 --dir out/]   (comic SVG / PNG overlays)
  python -m armature_gen cartoon in.png -o out.png [--look comic|cel|noir|pop|ink]                      (toon pass on an image)
  python -m armature_gen shadertest atlas_folder/hero_atlas.json                                         (compile+run the GLSL in a headless GLES context)
  python -m armature_gen video   <sprite2video options>                      (sprite sheets -> MP4 shot with camera/shake/dialogue/audio)
  python -m armature_gen selftest reference_mixamo_character.glb
  python -m armature_gen geartest bare_mesh.glb                              (cut test gear from a mesh, equip, measure)
  python -m armature_gen library  mixamo_rigged_with_animations.glb            (add/replace the animation library)

Example - bare T/A-pose mesh straight to 8-direction isometric walk sprites with weapon sockets:
  python -m armature_gen make hero.glb -o out/hero_rigged.glb -- --clip Walking --view iso --size 128 --sockets --gif
"""
from __future__ import annotations

import argparse
import json
import os
import sys


def _rig_args(ap):
    ap.add_argument("glb")
    ap.add_argument("-o", "--out", help="output .glb (default <name>_rigged.glb next to the input)")
    ap.add_argument("--clips", default="all", help="animation clips to embed: all | none | comma list")
    ap.add_argument("--no-fingers", action="store_true", help="skip finger placement (hands skinned as one bone)")
    ap.add_argument("--sigma", type=float, default=0.020, help="skin blend softness, fraction of height (default 0.02)")
    ap.add_argument("--override", action="append", default=[], metavar="JOINT=x,y,z",
                    help="force a joint position (input coordinates), e.g. LeftHand=0.5,1.07,0.07; repeatable")
    ap.add_argument("--library", default="", metavar="IDS",
                    help="Shattered Dreams animation library clips to embed too: set/clip ids or full names, comma list")
    ap.add_argument("--library-group", default="", help="every library clip of this group (move, gun, melee, dance ...)")
    ap.add_argument("--library-game", default="", help="every library clip of this game type (fps, fighter, rpg ...)")
    ap.add_argument("-q", "--quiet", action="store_true")


def _do_rig(a):
    from .rig import rig_character
    out = a.out or os.path.splitext(a.glb)[0] + "_rigged.glb"
    ov = {}
    for item in a.override:
        k, v = item.split("=")
        ov[k] = [float(x) for x in v.split(",")]
    clips = a.clips if a.clips in ("all", "none") else a.clips.split(",")
    lib = [x.strip() for x in a.library.split(",") if x.strip()]
    rep = rig_character(a.glb, out, clips=clips, fingers=not a.no_fingers, overrides=ov, sigma=a.sigma,
                        verbose=not a.quiet, library=lib, library_group=a.library_group, library_game=a.library_game)
    for w in rep["warnings"]:
        print("warning:", w)
    return out


def renderer(args):
    """(delta 180) One renderer. There used to be two, and `--engine v2|v3` chose between them -- v2 had the
    grading stack, quantising, LOD bundles and the full light vector; v3 had the style presets, matcaps, light
    ramps, AO, shadows and the trimmed / indexed / compressed atlases. They are merged, so there is nothing left
    to choose: `--engine` is still accepted so old commands and scripts do not break, and both values give the
    same renderer with every flag from both."""
    eng = "v2"
    for i, x in enumerate(args):
        if x == "--engine" and i + 1 < len(args):
            eng = args[i + 1]
        elif x.startswith("--engine="):
            eng = x.split("=", 1)[1]
    if eng not in ("v2", "v3"):
        raise SystemExit(f"--engine {eng}: v2 or v3 (both now give the same merged renderer)")
    from .vendor import rig2sprites as r
    return r


def _no_engine(args):
    out, skip = [], False
    for i, x in enumerate(args):
        if skip:
            skip = False
            continue
        if x == "--engine":
            skip = True
            continue
        if x.startswith("--engine="):
            continue
        out.append(x)
    return out


def main(argv=None):
    argv = list(sys.argv[1:] if argv is None else argv)
    if not argv or argv[0] in ("-h", "--help"):
        print(__doc__)
        return 0
    cmd, rest = argv[0], argv[1:]
    if cmd == "rig":
        ap = argparse.ArgumentParser(prog="armature_gen rig")
        _rig_args(ap)
        out = _do_rig(ap.parse_args(rest))
        print(out)
    elif cmd == "sprites":
        renderer(rest).main(_no_engine(rest))
    elif cmd == "make":
        if "--" in rest:
            i = rest.index("--")
            rig_part, spr_part = rest[:i], rest[i + 1:]
        else:
            rig_part, spr_part = rest, []
        ap = argparse.ArgumentParser(prog="armature_gen make")
        _rig_args(ap)
        a = ap.parse_args(rig_part)
        out = _do_rig(a)
        r = renderer(spr_part)
        spr_part = _no_engine(spr_part)
        if not any(x.startswith("--out") for x in spr_part):
            spr_part += ["--out", os.path.join(os.path.dirname(os.path.abspath(out)), "sprites")]
        r.main([out] + spr_part)
    elif cmd == "equip":
        ap = argparse.ArgumentParser(prog="armature_gen equip")
        ap.add_argument("body")
        ap.add_argument("gear", nargs="+")
        ap.add_argument("-o", "--out", required=True)
        ap.add_argument("--keep-body", action="store_true", help="do not hide body triangles under the gear")
        ap.add_argument("--hide-margin", type=float, default=0.02, help="fraction of body height (default 0.02)")
        ap.add_argument("--scale", type=float, default=1.0)
        ap.add_argument("--offset", default="0,0,0")
        a = ap.parse_args(rest)
        from .gear import equip
        rep = equip(a.body, a.gear, a.out, hide_body=not a.keep_body, hide_margin=a.hide_margin, scale=a.scale,
                    offset=[float(x) for x in a.offset.split(",")])
        print(a.out)
    elif cmd == "pack":
        ap = argparse.ArgumentParser(prog="armature_gen pack")
        ap.add_argument("inputs", nargs="+", help="clip .json files and/or a sprites folder")
        ap.add_argument("-o", "--out", required=True)
        ap.add_argument("--name")
        ap.add_argument("--max-sheet", type=int, default=2048)
        ap.add_argument("--pot", action="store_true", help="power-of-two page sizes")
        ap.add_argument("--spacing", type=int, default=2, help="gap between tiles (default 2)")
        ap.add_argument("--margin", type=int, default=2, help="transparent margin kept around each trimmed frame (keeps edge bleed; default 2)")
        ap.add_argument("--indexed", type=int, default=0, metavar="N", help="indexed atlas with an N-colour palette (k-means); hard alpha edges")
        ap.add_argument("--palette-colors", help="indexed atlas snapped to a fixed palette: pop | candy | '#hex #hex ...' (same palette for every character)")
        ap.add_argument("--variants", help="recolour palettes for an indexed atlas: name=hue[:sat[:val]],...  e.g. red=0,blue=200,gold=40:1.2")
        ap.add_argument("--format", default="png", choices=["png", "rgba4444"], help="rgba4444 also writes raw 16-bit pages")
        ap.add_argument("--dither", action="store_true", help="ordered dither for rgba4444")
        ap.add_argument("--compress", choices=["astc"], help="also run astcenc (must be installed) on each page")
        a = ap.parse_args(rest)
        from .atlas import pack
        pack(a.inputs, a.out, name=a.name, max_sheet=a.max_sheet, pot=a.pot, spacing=a.spacing, margin=a.margin, indexed=a.indexed,
             palette=a.palette_colors, variants=a.variants, fmt=a.format, dither=a.dither, compress=a.compress)
    elif cmd == "fx":
        from .vendor import comicfx
        comicfx._cli(rest)
    elif cmd == "cartoon":
        ap = argparse.ArgumentParser(prog="armature_gen cartoon")
        ap.add_argument("image")
        ap.add_argument("-o", "--out", required=True)
        ap.add_argument("--look", default="comic")
        a = ap.parse_args(rest)
        import numpy as np
        from PIL import Image
        from .vendor.cartoon_post import cartoon
        im = Image.open(a.image).convert("RGBA")
        out = cartoon(np.asarray(im), a.look)                       # alpha is kept
        Image.fromarray(out, "RGBA").save(a.out)
        print(a.out)
    elif cmd == "shadertest":
        from .shaders import selftest_palette
        r = selftest_palette.run(rest[0])
        return 0 if r["all_ok"] else 1
    elif cmd == "video":
        from .vendor import sprite2video
        sprite2video.main(rest)
    elif cmd == "geartest":
        from . import gear_selftest
        gear_selftest.run(rest[0])
    elif cmd == "selftest":
        from . import selftest
        res = selftest.run(rest[0])
        print(json.dumps({k: {m: round(v, 2) for m, v in r.items() if isinstance(v, float)} for k, r in res.items()}, indent=1))
    elif cmd == "library":
        import numpy as np
        from .template import TEMPLATE_PATH, Template, build_template
        lay = np.array([Template().finger_layout[f] for f in ("Thumb", "Index", "Middle", "Ring", "Pinky")])
        print(build_template(rest[0], finger_layout=lay))
    else:
        print(f"unknown command {cmd!r}\n{__doc__}")
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
