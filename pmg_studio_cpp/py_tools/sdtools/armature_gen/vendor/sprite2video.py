#!/usr/bin/env python3
"""sprite2video - offline 2.5D movie studio for rig2sprites sprite sheets.

Multi-character Y-sorted scenes, movement paths, camera zoom/pan keyframes, screen shake, RPG/cinema
dialogue overlays, offline TTS voices (piper / espeak-ng), SFX and background music with auto-ducking.

Examples:
  # a full scene from JSON
  python sprite2video.py --scene scene01.json --out shot01.mp4

  # quick CLI shot with camera, shake, subtitle and music
  python sprite2video.py --bg sd_tavern.png --duration 4.5 --shadow --bgm music.mp3 \\
      --actor sprites/hero/Idle.json:SE:2.0:0.32,0.74 \\
      --actor sprites/ogre/Attack.json:NW:2.0:0.68,0.74:1.5 \\
      --cam 0:1.0:0.5,0.55 --cam 1.0:1.4:0.32,0.6:smooth \\
      --shake 2.2:0.35:14 \\
      --sub "0.2-2.0|Hero|Watch where you swing that thing!" \\
      --out shot01.mp4

Actor spec:   clip.json:DIR:SCALE:X,Y[->X2,Y2][:DELAY]   (X,Y = where the feet are, as a fraction of the frame)
              clip.json may also be  hero_atlas.json#Walking  (a packed atlas from `armature_gen pack`)
Camera spec:  TIME:ZOOM:FX,FY[:EASE]    EASE = linear (default) | smooth | in | out | cut
              (the ease belongs to the move that ARRIVES at this keyframe)
Shake spec:   TIME:DURATION[:INTENSITY_PX]
SFX spec:     TIME:file.wav[:VOLUME]
Sub spec:     START-END|Speaker|Text      or      START-END|Text
Cartoon:      --cartoon [comic|cel|noir|pop|ink]      (scene JSON: "cartoon": "comic" or {"preset":"pop","levels":5,...})
Comic fx:     --fx 'burst:4.2:0.6:text=POW!;pos=0.5,0.45;size=0.4'   (scene JSON: "fx":[{"type":"burst","start":4.2,"duration":0.6,...}])
"""
import argparse
import json
import math
import os
import random
import shutil
import subprocess
import sys
import tempfile
import wave

from PIL import Image, ImageDraw, ImageFilter, ImageFont

doc = __doc__


def _load_fx():
    """cartoon_post / comicfx live next to this file (imported only when --cartoon / --fx is used)."""
    try:
        from . import cartoon_post, comicfx
    except ImportError:
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        import cartoon_post
        import comicfx
    return cartoon_post, comicfx

FONT_CANDIDATES = [
    "/data/data/com.termux/files/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
    "/data/data/com.termux/files/usr/share/fonts/TTF/DejaVuSans.ttf",
    "/system/fonts/Roboto-Bold.ttf",
    "/system/fonts/Roboto-Regular.ttf",
    "/system/fonts/DroidSans.ttf",
    "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
    "/usr/share/fonts/dejavu/DejaVuSans-Bold.ttf",
]


# --------------------------------------------------------------------------- small helpers
def get_font(size, custom_path=None):
    for p in ([custom_path] if custom_path else []) + FONT_CANDIDATES:
        if p and os.path.exists(p):
            try:
                return ImageFont.truetype(p, size)
            except Exception:
                pass
    try:
        return ImageFont.load_default(size=size)
    except TypeError:
        return ImageFont.load_default()


def parse_color(c, default=(255, 220, 110)):
    if not c:
        return default
    if isinstance(c, (list, tuple)):
        return tuple(int(v) for v in c[:3])
    c = c.lstrip("#")
    if len(c) == 6:
        return tuple(int(c[i:i + 2], 16) for i in (0, 2, 4))
    return default


def text_w(font, s):
    b = font.getbbox(s)
    return b[2] - b[0]


def text_h(font, s="Ag"):
    b = font.getbbox(s)
    return b[3] - b[1]


def wrap_pixels(text, font, max_w):
    """Greedy word wrap by measured pixel width ('\\n' forces a break)."""
    lines = []
    for para in text.split("\n"):
        cur = ""
        for word in para.split():
            trial = word if not cur else cur + " " + word
            if text_w(font, trial) <= max_w or not cur:
                cur = trial
            else:
                lines.append(cur)
                cur = word
        lines.append(cur)
    return lines


# --------------------------------------------------------------------------- sprites & background
def _pick_dirs(dirs, target_dir, clip_name):
    t = str(target_dir).lower()
    if t == "first":
        return [dirs[0]]
    if t == "all":
        return dirs
    chosen = [d for d in dirs if d["name"].lower() == t]
    if not chosen and len(dirs) == 1:              # side/front sheets have one direction only
        chosen = dirs
    if not chosen:
        avail = ", ".join(d["name"] for d in dirs)
        sys.exit(f"Direction '{target_dir}' not found in {clip_name}. Available: {avail}, first, all")
    return chosen


def _is_v3_clip(meta):
    """(Shattered Dreams) a rig2sprites v3 clip sheet (format 2: trimmed / mirrored / palette-indexed atlases)."""
    return isinstance(meta.get("format"), int) or bool(meta.get("atlas"))


def load_frames_v3(json_path, target_dir, variant=None):
    """(Shattered Dreams, from v3) frames of one direction of a v3 sheet, through vendor/sprite_atlas.py's ClipAtlas."""
    try:
        from .sprite_atlas import ClipAtlas
    except ImportError:
        from sprite_atlas import ClipAtlas
    atlas = ClipAtlas(json_path, variant=variant)
    dirs = atlas.dirs
    if str(target_dir).lower() == "first":
        chosen = [0]
    elif str(target_dir).lower() == "all":
        chosen = list(range(len(dirs)))
    else:
        chosen = [i for i, d in enumerate(dirs) if d["name"].lower() == str(target_dir).lower()]
        if not chosen and len(dirs) == 1:
            chosen = [0]
        if not chosen:
            avail = ", ".join(d["name"] for d in dirs)
            sys.exit(f"Direction '{target_dir}' not found in {atlas.meta.get('clip')}. Available: {avail}, first, all")
    frames = []
    for di in chosen:
        frames.extend(atlas.frames(di))
    return frames


def load_frames(meta, base_dir, target_dir):
    """Frames of one direction (a list of full-cell RGBA images). Understands rig2sprites sheets (cells; directions
    marked flip:true are drawn mirrored) and `armature_gen pack` atlases (meta already narrowed to one clip)."""
    W, H = meta["frame_size"]
    frames = []
    if str(meta.get("format", "")).startswith("armature_gen_atlas"):
        pages = [Image.open(os.path.join(base_dir, p["file"])).convert("RGBA") for p in meta["pages"]]
        for d in _pick_dirs(meta["clip"]["dirs"], target_dir, meta.get("name")):
            for fr in d["frames"]:
                cell = Image.new("RGBA", (W, H), (0, 0, 0, 0))
                if not fr.get("empty"):
                    t = meta["tiles"][fr["tile"]]
                    cell.paste(pages[t["page"]].crop((t["x"], t["y"], t["x"] + t["w"], t["y"] + t["h"])), (fr["ox"], fr["oy"]))
                frames.append(cell.transpose(Image.Transpose.FLIP_LEFT_RIGHT) if d.get("flip") else cell)
        return frames
    pages = [Image.open(os.path.join(base_dir, fn)).convert("RGBA") for fn in meta["files"]["all"]]
    for d in _pick_dirs(meta["dirs"], target_dir, meta.get("clip")):
        for p, x, y in d["cells"]:
            cell = pages[p].crop((x, y, x + W, y + H))
            frames.append(cell.transpose(Image.Transpose.FLIP_LEFT_RIGHT) if d.get("flip") else cell)
    return frames


def prepare_bg(bg_path, out_w, out_h, scroll_px):
    if not bg_path:
        # vertical gradient so a missing background still looks like a stage
        top, bot = (46, 52, 70), (22, 24, 32)
        col = Image.new("RGB", (1, out_h))
        col.putdata([tuple(int(top[c] + (bot[c] - top[c]) * y / max(1, out_h - 1)) for c in range(3)) for y in range(out_h)])
        return col.resize((out_w + abs(scroll_px), out_h))
    bg = Image.open(bg_path).convert("RGB")
    req_w = out_w + abs(scroll_px)
    scale = max(req_w / bg.width, out_h / bg.height)
    new_w, new_h = math.ceil(bg.width * scale), math.ceil(bg.height * scale)
    bg = bg.resize((new_w, new_h), Image.Resampling.LANCZOS)
    top = max(0, (new_h - out_h) // 2)
    return bg.crop((0, top, new_w, top + out_h))


def make_shadow(sprite_w, scale):
    sh_w = max(8, int(sprite_w * 0.45))
    sh_h = max(4, int(sh_w * 0.25))
    pad = max(2, int(3 * scale))
    sh = Image.new("RGBA", (sh_w + 2 * pad, sh_h + 2 * pad), (0, 0, 0, 0))
    ImageDraw.Draw(sh).ellipse((pad, pad, pad + sh_w - 1, pad + sh_h - 1), fill=(10, 10, 15, 115))
    return sh.filter(ImageFilter.GaussianBlur(radius=max(1, int(2 * scale))))


def build_actor(cfg, resample, use_shadow):
    """Load + pre-scale one actor. Everything that can be done once, is done once."""
    json_path, _, clip_name = cfg["json"].partition("#")        # 'hero_atlas.json#Walking' picks a clip of a packed atlas
    with open(json_path, "r") as f:
        meta = json.load(f)
    if str(meta.get("format", "")).startswith("armature_gen_atlas"):
        if clip_name not in meta["clips"]:
            sys.exit(f"{json_path}: clip '{clip_name}' not in atlas. Use atlas.json#CLIP, one of: {', '.join(meta['clips'])}")
        c = meta["clips"][clip_name]
        meta = dict(meta, clip=c, fps=c.get("fps", 12), floor_pivot=c.get("floor_pivot"), ground_pivot=c.get("ground_pivot"))
    base_dir = os.path.dirname(os.path.abspath(json_path))
    if _is_v3_clip(meta):                                       # (Shattered Dreams) v3 renderer sheets
        frames = load_frames_v3(json_path, cfg.get("dir", "first"), cfg.get("palette"))
    else:
        frames = load_frames(meta, base_dir, cfg.get("dir", "first"))
    scale = float(cfg.get("scale", 2.0))
    ow, oh = meta["frame_size"]
    sw, sh = max(1, round(ow * scale)), max(1, round(oh * scale))
    # floor_pivot (written by the armature_gen build of rig2sprites) is the true ground contact; older sheets only
    # have ground_pivot (the bottom of the cell), which sits too low in tilted/iso views
    piv_x, piv_y = meta.get("floor_pivot") or meta.get("ground_pivot", [ow / 2, oh - 5])
    frames = [fr.resize((sw, sh), resample) for fr in frames]
    if cfg.get("flip"):
        frames = [fr.transpose(Image.Transpose.FLIP_LEFT_RIGHT) for fr in frames]
        piv_x = ow - piv_x
    start = list(cfg.get("start", [0.5, 0.75]))
    return {
        "frames": frames,
        "fps": float(cfg.get("fps") or meta.get("fps", 12)),
        "piv": (piv_x * scale, piv_y * scale),
        "shadow": make_shadow(sw, scale) if cfg.get("shadow", use_shadow) else None,
        "start": start,
        "end": list(cfg.get("end", start)),
        "delay": float(cfg.get("delay", 0.0)),
        "end_time": cfg.get("end_time"),
        "loop": bool(cfg.get("loop", True)),
    }


def paste_rgba(stage, im, x, y):
    """alpha_composite that tolerates sprites partly (or fully) outside the stage - Pillow raises on negative offsets."""
    x0, y0 = max(0, x), max(0, y)
    x1, y1 = min(stage.width, x + im.width), min(stage.height, y + im.height)
    if x1 <= x0 or y1 <= y0:
        return
    stage.alpha_composite(im, (x0, y0), (x0 - x, y0 - y, x1 - x, y1 - y))


# --------------------------------------------------------------------------- CLI spec parsing
def parse_actor_spec(spec):
    parts = spec.split(":")
    if len(parts) < 4:
        sys.exit(f"Invalid --actor '{spec}'. Expected: clip.json:DIR:SCALE:X,Y[->X2,Y2][:DELAY]")
    json_path, direction, scale_s, pos_s = parts[:4]
    delay = float(parts[4]) if len(parts) > 4 else 0.0
    if "->" in pos_s:
        p0, p1 = pos_s.split("->", 1)
        x0, y0 = (float(v) for v in p0.split(","))
        x1, y1 = (float(v) for v in p1.split(","))
    else:
        x0, y0 = (float(v) for v in pos_s.split(","))
        x1, y1 = x0, y0
    return {"json": json_path, "dir": direction, "scale": float(scale_s), "start": [x0, y0], "end": [x1, y1],
            "delay": delay, "loop": True, "flip": False}


def parse_sub_spec(spec):
    parts = spec.split("|")
    if len(parts) < 2:
        sys.exit(f"Invalid --sub '{spec}'. Expected: 'START-END|Speaker|Line' or 'START-END|Line'")
    a, b = parts[0].split("-")
    start_t, end_t = float(a), float(b)
    if len(parts) == 2:
        return {"start": start_t, "end": end_t, "speaker": "", "text": parts[1].strip()}
    return {"start": start_t, "end": end_t, "speaker": parts[1].strip(), "text": "|".join(parts[2:]).strip()}


def parse_shake_spec(spec):
    parts = spec.split(":")
    if len(parts) < 2:
        sys.exit(f"Invalid --shake '{spec}'. Expected: TIME:DURATION[:INTENSITY_PX]")
    return {"start": float(parts[0]), "duration": float(parts[1]),
            "intensity": float(parts[2]) if len(parts) > 2 else 12.0}


def parse_cam_spec(spec):
    parts = spec.split(":")
    if len(parts) < 3:
        sys.exit(f"Invalid --cam '{spec}'. Expected: TIME:ZOOM:FX,FY[:EASE]")
    fx, fy = (float(v) for v in parts[2].split(","))
    kf = {"time": float(parts[0]), "zoom": float(parts[1]), "focus": [fx, fy]}
    if len(parts) > 3:
        kf["ease"] = parts[3]
    return kf


def parse_fx_spec(spec):
    parts = spec.split(":", 3)
    if len(parts) < 3:
        sys.exit(f"Invalid --fx '{spec}'. Expected: TYPE:START:DURATION[:key=value;key=value]")
    out = {"type": parts[0], "start": float(parts[1]), "duration": float(parts[2])}
    for kv in (parts[3].split(";") if len(parts) > 3 and parts[3] else []):
        k, v = kv.split("=", 1)
        if "," in v:
            v = [float(x) for x in v.split(",")] if all(x.replace(".", "", 1).replace("-", "", 1).isdigit() for x in v.split(",")) else v
        else:
            v = float(v) if v.replace(".", "", 1).replace("-", "", 1).isdigit() else v
        out[k] = v
    return out


def parse_sfx_spec(spec):
    parts = spec.split(":", 2)
    if len(parts) < 2:
        sys.exit(f"Invalid --sfx '{spec}'. Expected: TIME:file[:VOLUME]")
    out = {"start": float(parts[0])}
    rest = parts[1] if len(parts) == 2 else parts[1] + ":" + parts[2]
    if len(parts) == 3:
        try:
            out["volume"] = float(parts[2])
            rest = parts[1]
        except ValueError:
            pass
    out["file"] = rest
    return out


# --------------------------------------------------------------------------- camera & shake
def _ease(u, kind):
    u = min(1.0, max(0.0, u))
    if kind == "smooth":
        return u * u * (3 - 2 * u)
    if kind == "in":
        return u * u
    if kind == "out":
        return 1 - (1 - u) * (1 - u)
    if kind == "cut":
        return 0.0
    return u


def eval_camera(kfs, t):
    """Camera state (zoom, focus_x, focus_y) at time t. Focus is a fraction of the frame; zoom >= 1."""
    if not kfs:
        return 1.0, 0.5, 0.5
    ks = sorted(kfs, key=lambda k: float(k.get("time", 0.0)))

    def st(k):
        f = k.get("focus", [0.5, 0.5])
        return max(1.0, float(k.get("zoom", 1.0))), float(f[0]), float(f[1])

    if t <= float(ks[0].get("time", 0.0)):
        return st(ks[0])
    for a, b in zip(ks, ks[1:]):
        ta, tb = float(a.get("time", 0.0)), float(b.get("time", 0.0))
        if t < tb:
            kind = b.get("ease", "linear")
            if kind == "cut":
                return st(a)
            u = _ease((t - ta) / max(1e-6, tb - ta), kind)
            za, xa, ya = st(a)
            zb, xb, yb = st(b)
            # zoom interpolates geometrically so a push-in feels even
            return za * (zb / za) ** u, xa + (xb - xa) * u, ya + (yb - ya) * u
    return st(ks[-1])


def eval_shake(shakes, t, frame_idx):
    """Pixel offset (sx, sy) of all active shakes at time t: random per frame, amplitude decays quadratically."""
    sx = sy = 0.0
    for k, s in enumerate(shakes):
        t0, dur = float(s["start"]), max(1e-3, float(s.get("duration", 0.3)))
        if t0 <= t <= t0 + dur:
            amp = float(s.get("intensity", 12.0)) * (1.0 - (t - t0) / dur) ** 2
            rnd = random.Random(frame_idx * 7919 + k * 104729 + 13)
            sx += rnd.uniform(-1, 1) * amp
            sy += rnd.uniform(-1, 1) * amp
    return sx, sy


def apply_camera_and_shake(img, out_w, out_h, zoom, fx, fy, sx, sy, resample):
    """Crop the stage to the camera window and scale back to output size.
    While shaking, the camera punches in just enough that the shaken window never leaves the picture."""
    mag = max(abs(sx), abs(sy))
    zoom = max(zoom, 1.0 + 2.0 * mag / min(out_w, out_h)) if mag > 0 else zoom
    if zoom <= 1.0001 and mag == 0:
        return img
    cw, ch = out_w / zoom, out_h / zoom
    x0 = min(max(fx * out_w - cw / 2 + sx, 0.0), out_w - cw)
    y0 = min(max(fy * out_h - ch / 2 + sy, 0.0), out_h - ch)
    return img.resize((out_w, out_h), resample, box=(x0, y0, x0 + cw, y0 + ch))


# --------------------------------------------------------------------------- dialogue overlay
def render_dialogue_overlay(out_w, out_h, line, font_body, font_speaker, default_style="box"):
    """Transparent full-frame RGBA image holding one dialogue line (drawn after the camera, so it stays crisp)."""
    overlay = Image.new("RGBA", (out_w, out_h), (0, 0, 0, 0))
    draw = ImageDraw.Draw(overlay)
    style = line.get("style", default_style)
    pos = line.get("pos", "bottom")
    speaker = line.get("speaker", "")
    text = line.get("text", "")
    accent = parse_color(line.get("color"), (255, 215, 100))

    margin_x = max(16, int(out_w * 0.05))
    pad_x = max(14, int(out_w * 0.035))
    pad_y = max(12, int(out_h * 0.016))
    box_w = out_w - 2 * margin_x
    wrapped = wrap_pixels(text, font_body, box_w - 2 * pad_x)
    line_h = text_h(font_body) + 8
    speaker_h = (text_h(font_speaker) + 10) if speaker else 0
    box_h = speaker_h + len(wrapped) * line_h + 2 * pad_y
    margin_y = max(20, int(out_h * 0.04))
    box_y0 = margin_y if pos == "top" else out_h - margin_y - box_h
    box_y1 = box_y0 + box_h

    if style == "box":
        draw.rounded_rectangle([margin_x, box_y0, margin_x + box_w, box_y1], radius=max(8, int(out_w * 0.02)),
                               fill=(14, 16, 24, 215), outline=accent + (220,), width=max(2, int(out_w * 0.004)))
        cur_y = box_y0 + pad_y
        if speaker:
            draw.text((margin_x + pad_x, cur_y), speaker.upper(), font=font_speaker, fill=accent + (255,))
            cur_y += speaker_h
        for wl in wrapped:
            draw.text((margin_x + pad_x, cur_y), wl, font=font_body, fill=(245, 245, 250, 255))
            cur_y += line_h
    else:                                            # "cinema": centred text with an outline, no box
        cur_y = box_y0 + pad_y
        stroke = max(2, int(out_w * 0.004))
        if speaker:
            draw.text(((out_w - text_w(font_speaker, speaker)) // 2, cur_y), speaker, font=font_speaker,
                      fill=accent + (255,), stroke_width=stroke, stroke_fill=(0, 0, 0, 240))
            cur_y += speaker_h
        for wl in wrapped:
            draw.text(((out_w - text_w(font_body, wl)) // 2, cur_y), wl, font=font_body, fill=(255, 255, 255, 255),
                      stroke_width=stroke, stroke_fill=(0, 0, 0, 240))
            cur_y += line_h
    return overlay


# --------------------------------------------------------------------------- offline audio & TTS
_warned_tts = False


def generate_tts_wav(text, out_wav, voice_cfg=None):
    """Offline speech to a WAV with piper (if a model is given) or espeak-ng / espeak. False if neither exists."""
    global _warned_tts
    voice_cfg = voice_cfg or {}
    model = voice_cfg.get("model")
    if model and shutil.which("piper") and os.path.exists(model):
        cmd = ["piper", "--model", model, "--output_file", out_wav]
        if "speaker_id" in voice_cfg:
            cmd += ["--speaker", str(voice_cfg["speaker_id"])]
        subprocess.run(cmd, input=text.encode("utf-8"), check=True)
        return True
    espeak = shutil.which("espeak-ng") or shutil.which("espeak")
    if espeak:
        # (Shattered Dreams) the line goes in on stdin: a line starting with "-" is never read as an option
        cmd = [espeak, "-v", str(voice_cfg.get("voice", "en+m3")), "-p", str(voice_cfg.get("pitch", 50)),
               "-s", str(voice_cfg.get("speed", 155)), "-w", out_wav, "--stdin"]
        subprocess.run(cmd, input=text.encode("utf-8"), check=True)
        return True
    if not _warned_tts:
        print("warning: tts requested but neither piper nor espeak-ng is installed (Termux: pkg install espeak-ng)")
        _warned_tts = True
    return False


def wav_seconds(path):
    try:
        with wave.open(path) as w:
            return w.getnframes() / float(w.getframerate())
    except Exception:
        return None


def _mix(labels, out, duration=None):
    if len(labels) == 1:
        return f"{labels[0]}anull[{out}]"
    return f"{''.join(labels)}amix=inputs={len(labels)}:duration=first:dropout_transition=0:normalize=0[{out}]"


def mix_audio(video_only_path, final_out_path, cfg, duration, tmp_dir):
    """Mux BGM + SFX + dialogue (recorded wav or auto-TTS) onto the video with ffmpeg.
    BGM loops to the shot length, fades out over the last 0.8 s and is ducked while someone talks."""
    bgm = None
    bgm_cfg = cfg.get("bgm")
    if bgm_cfg:
        path, vol = (bgm_cfg, 0.25) if isinstance(bgm_cfg, str) else (bgm_cfg.get("file"), float(bgm_cfg.get("volume", 0.25)))
        if path and os.path.exists(path):
            bgm = (path, vol)
        else:
            print(f"warning: bgm file not found: {path}")
    voices, sfx = [], []
    for s in cfg.get("sfx", []):
        p = s.get("file")
        if p and os.path.exists(p):
            sfx.append((p, float(s.get("start", 0.0)), float(s.get("volume", 1.0))))
        else:
            print(f"warning: sfx file not found: {p}")
    tts_on = cfg.get("tts", False)
    voices_map = cfg.get("voices", {})
    for idx, line in enumerate(cfg.get("dialogue", [])):
        start_t, vol = float(line.get("start", 0.0)), float(line.get("volume", 1.0))
        wav = line.get("audio")
        if wav and os.path.exists(wav):
            voices.append((wav, start_t, vol))
        elif line.get("tts", tts_on) and line.get("text"):
            v_cfg = line.get("voice_cfg") or voices_map.get(line.get("speaker", ""), {})
            gen = os.path.join(tmp_dir, f"tts_{idx}.wav")
            if generate_tts_wav(line["text"], gen, v_cfg):
                voices.append((gen, start_t, vol))
                sec = wav_seconds(gen)
                if sec and start_t + sec > float(line.get("end", start_t + sec)) + 0.05:
                    print(f"warning: line {idx} ({line.get('speaker', '')}) speaks for {sec:.1f}s but is on screen "
                          f"until {line['end']}s - lengthen it or lower the voice 'speed'")
    if not (bgm or voices or sfx):
        shutil.move(video_only_path, final_out_path)
        return

    # (Shattered Dreams) local files only: no network / concat / data protocols from a scene's paths; no stdin
    cmd = ["ffmpeg", "-nostdin", "-y", "-loglevel", "error", "-protocol_whitelist", "file", "-i", video_only_path,
           "-f", "lavfi", "-t", f"{duration:.3f}", "-i", "anullsrc=r=44100:cl=stereo"]
    fl, base = [], "aresample=44100,aformat=channel_layouts=stereo"
    n_in = 2

    def add_input(path, loop=False):
        nonlocal n_in
        cmd.extend((["-stream_loop", "-1"] if loop else []) + ["-protocol_whitelist", "file", "-i", path])
        n_in += 1
        return n_in - 1

    def delayed(i, path, start, vol):
        k = add_input(path)
        ms = max(0, int(round(start * 1000)))
        fl.append(f"[{k}:a]{base},adelay={ms}|{ms},volume={vol:.3f}[{i}]")
        return f"[{i}]"

    vo = [delayed(f"v{i}", *v) for i, v in enumerate(voices)]
    fx = [delayed(f"s{i}", *s) for i, s in enumerate(sfx)]
    final = ["[0a]"]
    # amix(duration=first) and sidechaincompress both stop when their first / sidechain input ends, so every
    # mix starts from a silent full-length base track
    fl.append("[1:a]asplit=2[0a][0b]")
    if vo:
        fl.append(_mix(["[0b]"] + vo, "vo"))
    if bgm:
        k = add_input(bgm[0], loop=True)
        fade_st = max(0.0, duration - 0.8)
        fl.append(f"[{k}:a]{base},atrim=0:{duration:.3f},asetpts=PTS-STARTPTS,volume={bgm[1]:.3f},"
                  f"afade=t=out:st={fade_st:.3f}:d=0.8[bg]")
        if vo and cfg.get("duck", True):
            fl.append("[vo]asplit=2[voa][vob]")
            fl.append("[bg][vob]sidechaincompress=threshold=0.02:ratio=6:attack=30:release=350[bgd]")
            final += ["[bgd]", "[voa]"]
        else:
            final.append("[bg]")
            if vo:
                final.append("[vo]")
    elif vo:
        final.append("[vo]")
    final += fx
    fl.append(_mix(final, "mix") if len(final) > 1 else "[0a]anull[mix]")
    fl.append("[mix]alimiter=limit=0.95[aout]")
    cmd += ["-filter_complex", ";".join(fl), "-map", "0:v", "-map", "[aout]", "-c:v", "copy", "-c:a", "aac",
            "-b:a", "160k", "-t", f"{duration:.3f}", "-movflags", "+faststart", final_out_path]
    try:
        subprocess.run(cmd, check=True)
    except subprocess.CalledProcessError:
        # very old ffmpeg builds do not know amix's 'normalize' option
        legacy = [c.replace(":normalize=0", "") for c in cmd]
        subprocess.run(legacy, check=True)


# --------------------------------------------------------------------------- main renderer
def render_shot(cfg, out_path):
    if not shutil.which("ffmpeg"):
        sys.exit("ffmpeg not found. In Termux, run: pkg install ffmpeg")
    out_w, out_h = (int(v) for v in str(cfg.get("size", "540x960")).lower().split("x"))
    out_w += out_w % 2
    out_h += out_h % 2
    fps = float(cfg.get("fps", 24))
    resample = Image.Resampling.NEAREST if cfg.get("crisp", False) else Image.Resampling.BILINEAR
    use_shadow = cfg.get("shadow", False)
    actors = [build_actor(a, resample, use_shadow) for a in cfg.get("actors", [])]
    dialogue = cfg.get("dialogue", [])
    camera_kfs = cfg.get("camera", [])
    shakes = cfg.get("shake", [])
    if not actors and not dialogue:
        sys.exit("No actors or dialogue specified. Use --actor, --sub, or --scene.")

    if cfg.get("duration"):
        duration = float(cfg["duration"])
    else:
        loops = int(cfg.get("loops", 3))
        actor_dur = max((a["delay"] + (len(a["frames"]) / a["fps"]) * loops for a in actors), default=0.0)
        dial_dur = max((float(d["end"]) for d in dialogue), default=0.0)
        duration = max(1.0, actor_dur, dial_dur)
    total_frames = max(1, round(duration * fps))

    scroll_px = int(cfg.get("scroll", 0))
    bg = prepare_bg(cfg.get("bg"), out_w, out_h, scroll_px)
    font_scale = float(cfg.get("font_scale", 1.0))
    font_body = get_font(max(14, round(out_w * 0.038 * font_scale)), cfg.get("font"))
    font_speaker = get_font(max(12, round(out_w * 0.031 * font_scale)), cfg.get("font"))
    sub_style = cfg.get("sub_style", "box")
    cartoon_cfg = cfg.get("cartoon")                    # "comic" | "cel" | "noir" | "pop" | "ink" | {preset/params} | true
    fx_specs = cfg.get("fx", [])
    fx_cache = {}
    if cartoon_cfg or fx_specs:
        cartoon_post, comicfx = _load_fx()
        import numpy as np
    if cartoon_cfg is True:
        cartoon_cfg = "comic"
    subs = [(float(d["start"]), float(d["end"]), render_dialogue_overlay(out_w, out_h, d, font_body, font_speaker, sub_style))
            for d in dialogue]

    max_shift = bg.width - out_w
    start_x = max_shift if scroll_px > 0 else 0
    end_x = 0 if scroll_px > 0 else max_shift

    with tempfile.TemporaryDirectory() as tmp_dir:
        raw_mp4 = os.path.join(tmp_dir, "video_only.mp4")
        cmd = ["ffmpeg", "-y", "-loglevel", "error", "-f", "rawvideo", "-vcodec", "rawvideo", "-s", f"{out_w}x{out_h}",
               "-pix_fmt", "rgb24", "-r", str(fps), "-i", "-", "-an", "-c:v", "libx264", "-preset", "fast", "-crf", "20",
               "-pix_fmt", "yuv420p", "-movflags", "+faststart", raw_mp4]
        print(f"Rendering shot: {total_frames} frames ({duration:.2f}s @ {fps:g}fps) -> {out_path}")
        proc = subprocess.Popen(cmd, stdin=subprocess.PIPE)
        try:
            for i in range(total_frames):
                t_sec = i / fps
                t_norm = i / (total_frames - 1) if total_frames > 1 else 0.0
                bg_x = round(start_x + (end_x - start_x) * t_norm)
                stage = bg.crop((bg_x, 0, bg_x + out_w, out_h)).convert("RGBA")

                queue = []
                for act in actors:
                    local_t = t_sec - act["delay"]
                    if local_t < 0:
                        continue
                    if act["end_time"] is not None and t_sec > float(act["end_time"]):
                        continue
                    last = float(act["end_time"]) if act["end_time"] is not None else duration
                    u = min(1.0, max(0.0, local_t / max(1e-3, last - act["delay"])))
                    ax = act["start"][0] + (act["end"][0] - act["start"][0]) * u
                    ay = act["start"][1] + (act["end"][1] - act["start"][1]) * u
                    raw = int(local_t * act["fps"])
                    fi = raw % len(act["frames"]) if act["loop"] else min(raw, len(act["frames"]) - 1)
                    queue.append((ay, ax, act, act["frames"][fi]))
                queue.sort(key=lambda it: it[0])               # lower on screen = closer = drawn later
                for ay, ax, act, sprite in queue:
                    foot_x, foot_y = out_w * ax, out_h * ay
                    if act["shadow"]:
                        sh = act["shadow"]
                        paste_rgba(stage, sh, round(foot_x - sh.width / 2), round(foot_y - sh.height / 2))
                    paste_rgba(stage, sprite, round(foot_x - act["piv"][0]), round(foot_y - act["piv"][1]))

                zoom, fx, fy = eval_camera(camera_kfs, t_sec)
                sx, sy = eval_shake(shakes, t_sec, i)
                frame = apply_camera_and_shake(stage.convert("RGB"), out_w, out_h, zoom, fx, fy, sx, sy, resample)
                if cartoon_cfg:                                  # whole-picture toon pass; overlays below stay clean
                    frame = Image.fromarray(cartoon_post.cartoon(np.asarray(frame), cartoon_cfg))
                live = [im for s0, s1, im in subs if s0 <= t_sec <= s1]
                for sp in fx_specs:                              # comic overlays (burst, speedlines, panel ...)
                    s0, dur = float(sp.get("start", 0.0)), max(1e-3, float(sp.get("duration", 0.6)))
                    if s0 <= t_sec <= s0 + dur:
                        tt = (t_sec - s0) / dur
                        if sp["type"] in comicfx.STATIC:         # same picture every frame, only the opacity changes
                            key = id(sp)
                            if key not in fx_cache:
                                fx_cache[key] = comicfx.to_pil(comicfx.build(sp, out_w, out_h, 0.5), out_w, out_h, ss=2)
                            im = fx_cache[key].copy()
                            im.putalpha(im.getchannel("A").point(lambda v, a=comicfx.static_alpha(sp, tt): int(v * a)))
                        else:
                            im = comicfx.to_pil(comicfx.build(sp, out_w, out_h, tt), out_w, out_h, ss=2)
                        live.insert(0, im)
                if live:
                    hud = frame.convert("RGBA")
                    for im in live:
                        hud.alpha_composite(im)
                    frame = hud.convert("RGB")
                proc.stdin.write(frame.tobytes())
        finally:
            proc.stdin.close()
            proc.wait()
        if proc.returncode != 0:
            sys.exit(f"FFmpeg video encode failed with code {proc.returncode}")
        mix_audio(raw_mp4, out_path, cfg, duration, tmp_dir)
    print(f"Saved: {out_path}")
    return out_path


def main(argv=None):
    ap = argparse.ArgumentParser(description=doc, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--scene", help="path to a scene JSON file")
    ap.add_argument("--actor", action="append", default=[], help="repeatable: clip.json:DIR:SCALE:X,Y[->X2,Y2][:DELAY]")
    ap.add_argument("--sub", action="append", default=[], help="repeatable: 'START-END|Speaker|Dialogue text'")
    ap.add_argument("--sub-style", default="box", choices=["box", "cinema"], help="dialogue box or clean cinema subtitles")
    ap.add_argument("--cam", action="append", default=[], help="repeatable camera keyframe: TIME:ZOOM:FX,FY[:EASE]")
    ap.add_argument("--shake", action="append", default=[], help="repeatable: TIME:DURATION[:INTENSITY_PX]")
    ap.add_argument("--sfx", action="append", default=[], help="repeatable: TIME:file[:VOLUME]")
    ap.add_argument("--cartoon", nargs="?", const="comic", metavar="LOOK",
                    help="toon pass over the whole picture (cel bands + ink lines + halftone shadows + pop colour): comic (default) | cel | noir | pop | ink")
    ap.add_argument("--fx", action="append", default=[], metavar="TYPE:START:DURATION[:k=v;k=v]",
                    help="repeatable comic overlay, e.g. 'burst:4.2:0.6:text=POW!;pos=0.5,0.45;size=0.4'. Types: burst speedlines halftone panel bubble flash")
    ap.add_argument("--bgm", help="background music audio file (.mp3/.wav/.ogg)")
    ap.add_argument("--no-duck", action="store_true", help="do not lower the music while dialogue plays")
    ap.add_argument("--tts", action="store_true", help="auto-voice dialogue lines offline using piper or espeak-ng")
    ap.add_argument("--font", help="optional path to a custom .ttf font file")
    ap.add_argument("--font-scale", type=float, default=1.0, help="scale dialogue font size (default: 1.0)")
    ap.add_argument("--bg", help="background image path")
    ap.add_argument("--size", default="540x960", help="output WxH (default: 540x960)")
    ap.add_argument("--fps", type=float, default=24, help="output video FPS (default: 24)")
    ap.add_argument("--duration", type=float, help="shot length in seconds")
    ap.add_argument("--loops", type=int, default=3, help="clip loops if --duration is omitted (default: 3)")
    ap.add_argument("--scroll", type=int, default=0, help="background horizontal pan in px")
    ap.add_argument("--shadow", action="store_true", help="add soft ground shadows under all actors")
    ap.add_argument("--crisp", action="store_true", help="use nearest-neighbor scaling")
    ap.add_argument("--out", default="shot.mp4", help="output MP4 path (default: shot.mp4)")
    a = ap.parse_args(argv)

    if a.scene:
        with open(a.scene, "r") as f:
            cfg = json.load(f)
        base = os.path.dirname(os.path.abspath(a.scene))
        # paths inside a scene file are relative to the scene file
        def fix(p):
            return p if (not p or os.path.isabs(p) or os.path.exists(p)) else os.path.join(base, p)
        cfg["bg"] = fix(cfg.get("bg"))
        for act in cfg.get("actors", []):
            act["json"] = fix(act["json"])
        for s in cfg.get("sfx", []):
            s["file"] = fix(s.get("file"))
        for d in cfg.get("dialogue", []):
            if d.get("audio"):
                d["audio"] = fix(d["audio"])
        if isinstance(cfg.get("bgm"), dict):
            cfg["bgm"]["file"] = fix(cfg["bgm"].get("file"))
        elif cfg.get("bgm"):
            cfg["bgm"] = fix(cfg["bgm"])
    else:
        cfg = {"bg": a.bg, "size": a.size, "fps": a.fps, "duration": a.duration, "loops": a.loops, "scroll": a.scroll,
               "shadow": a.shadow, "crisp": a.crisp, "sub_style": a.sub_style, "font": a.font, "font_scale": a.font_scale,
               "bgm": a.bgm, "tts": a.tts, "duck": not a.no_duck,
               "camera": [parse_cam_spec(s) for s in a.cam], "shake": [parse_shake_spec(s) for s in a.shake],
               "sfx": [parse_sfx_spec(s) for s in a.sfx], "cartoon": a.cartoon, "fx": [parse_fx_spec(s) for s in a.fx],
               "actors": [parse_actor_spec(s) for s in a.actor], "dialogue": [parse_sub_spec(s) for s in a.sub]}
    return render_shot(cfg, a.out)


if __name__ == "__main__":
    main()
