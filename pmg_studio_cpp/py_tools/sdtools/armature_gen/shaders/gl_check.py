"""Offline shader check: compile + run the .frag files in a headless OpenGL ES 3.0 context (Mesa software renderer).

Developer tool only - needs libEGL + libGLESv2 (Linux desktop / CI).  It is how the shaders in this folder were tested.
    from armature_gen.shaders.gl_check import GLES
    g = GLES(64, 64)
    prog = g.program(open("sprite.vert").read(), open("palette_lookup.frag").read(), defines=["PALETTE_MIX"])
    tex = g.texture(np_array_hw_or_hwc, nearest=True)
    img = g.render(prog, {"uIndexTex": (tex, 0), "uMix": 0.5})      # -> (H, W, 4) uint8
"""
from __future__ import annotations

import ctypes as C
import os

import numpy as np

GL_VERTEX_SHADER, GL_FRAGMENT_SHADER = 0x8B31, 0x8B30
GL_COMPILE_STATUS, GL_LINK_STATUS, GL_INFO_LOG_LENGTH = 0x8B81, 0x8B82, 0x8B84
GL_TEXTURE_2D, GL_TEXTURE0 = 0x0DE1, 0x84C0
GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER, GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T = 0x2801, 0x2800, 0x2802, 0x2803
GL_NEAREST, GL_LINEAR, GL_CLAMP_TO_EDGE = 0x2600, 0x2601, 0x812F
GL_RGBA, GL_RED, GL_R8, GL_RGBA8, GL_UNSIGNED_BYTE = 0x1908, 0x1903, 0x8229, 0x8058, 0x1401
GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_COMPLETE = 0x8D40, 0x8CE0, 0x8CD5
GL_TRIANGLES, GL_UNPACK_ALIGNMENT, GL_BLEND = 0x0004, 0x0CF5, 0x0BE2


class GLES:
    def __init__(self, width, height):
        os.environ.setdefault("EGL_PLATFORM", "surfaceless")
        self.egl, self.gl = C.CDLL("libEGL.so.1"), C.CDLL("libGLESv2.so.2")
        e = self.egl
        e.eglGetDisplay.restype = C.c_void_p
        e.eglGetDisplay.argtypes = [C.c_void_p]
        e.eglInitialize.argtypes = [C.c_void_p, C.c_void_p, C.c_void_p]
        e.eglChooseConfig.argtypes = [C.c_void_p, C.c_void_p, C.c_void_p, C.c_int, C.c_void_p]
        e.eglCreateContext.restype = C.c_void_p
        e.eglCreateContext.argtypes = [C.c_void_p, C.c_void_p, C.c_void_p, C.c_void_p]
        e.eglMakeCurrent.argtypes = [C.c_void_p] * 4
        self.dpy = e.eglGetDisplay(None)
        if not e.eglInitialize(C.c_void_p(self.dpy), None, None):
            raise RuntimeError("eglInitialize failed")
        e.eglBindAPI(0x30A0)                                              # EGL_OPENGL_ES_API
        cfg_attr = (C.c_int * 5)(0x3033, 0, 0x3040, 0x40, 0x3038)          # SURFACE_TYPE 0 (we render to an FBO), RENDERABLE_TYPE ES3, NONE
        cfg, n = C.c_void_p(), C.c_int()
        if not e.eglChooseConfig(C.c_void_p(self.dpy), cfg_attr, C.byref(cfg), 1, C.byref(n)) or n.value < 1:
            raise RuntimeError("no ES3 config")
        ctx_attr = (C.c_int * 3)(0x3098, 3, 0x3038)                        # CONTEXT_CLIENT_VERSION 3
        self.ctx = e.eglCreateContext(C.c_void_p(self.dpy), cfg, None, ctx_attr)
        if not e.eglMakeCurrent(C.c_void_p(self.dpy), None, None, C.c_void_p(self.ctx)):
            raise RuntimeError("eglMakeCurrent failed")
        g = self.gl
        for fn in ("glCreateShader", "glCreateProgram"):
            getattr(g, fn).restype = C.c_uint
        g.glGetUniformLocation.restype = C.c_int
        g.glUniform1f.argtypes = [C.c_int, C.c_float]
        g.glUniform2f.argtypes = [C.c_int, C.c_float, C.c_float]
        g.glUniform3f.argtypes = [C.c_int, C.c_float, C.c_float, C.c_float]
        g.glUniform4f.argtypes = [C.c_int, C.c_float, C.c_float, C.c_float, C.c_float]
        g.glUniform1i.argtypes = [C.c_int, C.c_int]
        g.glUniformMatrix4fv.argtypes = [C.c_int, C.c_int, C.c_ubyte, C.c_void_p]
        g.glClearColor.argtypes = [C.c_float] * 4
        g.glGetUniformLocation.argtypes = [C.c_uint, C.c_char_p]
        g.glShaderSource.argtypes = [C.c_uint, C.c_int, C.POINTER(C.c_char_p), C.c_void_p]
        g.glTexImage2D.argtypes = [C.c_uint, C.c_int, C.c_int, C.c_int, C.c_int, C.c_int, C.c_uint, C.c_uint, C.c_void_p]
        g.glReadPixels.argtypes = [C.c_int, C.c_int, C.c_int, C.c_int, C.c_uint, C.c_uint, C.c_void_p]
        self.W, self.H = width, height
        fbo, tex = C.c_uint(), C.c_uint()
        g.glGenFramebuffers(1, C.byref(fbo))
        g.glBindFramebuffer(GL_FRAMEBUFFER, fbo)
        g.glGenTextures(1, C.byref(tex))
        g.glBindTexture(GL_TEXTURE_2D, tex)
        g.glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, None)
        g.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0)
        if g.glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE:
            raise RuntimeError("framebuffer incomplete")
        vao = C.c_uint()
        g.glGenVertexArrays(1, C.byref(vao))
        g.glBindVertexArray(vao)
        # one oversized triangle as a real vertex buffer too (locations 0 aPos, 1 aUV, 2 aColor) so attribute-based shaders run
        g.glBufferData.argtypes = [C.c_uint, C.c_ssize_t, C.c_void_p, C.c_uint]
        g.glVertexAttribPointer.argtypes = [C.c_uint, C.c_int, C.c_uint, C.c_ubyte, C.c_int, C.c_void_p]
        g.glBindAttribLocation.argtypes = [C.c_uint, C.c_uint, C.c_char_p]
        tri = np.array([[-1, -1, 0, 0, 1, 1, 1, 1], [3, -1, 2, 0, 1, 1, 1, 1], [-1, 3, 0, 2, 1, 1, 1, 1]], np.float32)
        vbo = C.c_uint()
        g.glGenBuffers(1, C.byref(vbo))
        g.glBindBuffer(0x8892, vbo)
        g.glBufferData(0x8892, tri.nbytes, tri.ctypes.data, 0x88E4)
        self._tri = tri
        for loc, n, off in ((0, 2, 0), (1, 2, 8), (2, 4, 16)):
            g.glVertexAttribPointer(loc, n, 0x1406, 0, 32, C.c_void_p(off))
            g.glEnableVertexAttribArray(loc)
        g.glViewport(0, 0, width, height)
        self.version = C.cast(g.glGetString(0x1F02), C.c_char_p).value.decode()   # GL_VERSION - declared after ctx exists
        self.renderer = C.cast(g.glGetString(0x1F01), C.c_char_p).value.decode()

    # ------------------------------------------------------------------ shaders
    def _compile(self, kind, src):
        g = self.gl
        sh = g.glCreateShader(kind)
        b = C.c_char_p(src.encode())
        g.glShaderSource(sh, 1, C.byref(b), None)
        g.glCompileShader(sh)
        ok = C.c_int()
        g.glGetShaderiv(sh, GL_COMPILE_STATUS, C.byref(ok))
        if not ok.value:
            n = C.c_int()
            g.glGetShaderiv(sh, GL_INFO_LOG_LENGTH, C.byref(n))
            log = C.create_string_buffer(max(1, n.value))
            g.glGetShaderInfoLog(sh, n.value, None, log)
            raise RuntimeError(("vertex" if kind == GL_VERTEX_SHADER else "fragment") + " shader: " + log.value.decode())
        return sh

    @staticmethod
    def _with_defines(src, defines):
        """Insert `#define X` lines after the #version line."""
        if not defines:
            return src
        lines = src.split("\n")
        k = next((i for i, l in enumerate(lines) if l.strip().startswith("#version")), -1) + 1   # no #version (ES 1.00): top of file
        d = [f"#define {x.replace('=', ' ')}" for x in defines]
        return "\n".join(lines[:k] + d + lines[k:])

    def program(self, vs, fs, defines=()):
        g = self.gl
        p = g.glCreateProgram()
        g.glAttachShader(p, self._compile(GL_VERTEX_SHADER, self._with_defines(vs, defines)))
        g.glAttachShader(p, self._compile(GL_FRAGMENT_SHADER, self._with_defines(fs, defines)))
        for loc, nm in ((0, b"aPos"), (1, b"aUV"), (2, b"aColor")):
            g.glBindAttribLocation(p, loc, nm)
        g.glLinkProgram(p)
        ok = C.c_int()
        g.glGetProgramiv(p, GL_LINK_STATUS, C.byref(ok))
        if not ok.value:
            log = C.create_string_buffer(2048)
            g.glGetProgramInfoLog(p, 2048, None, log)
            raise RuntimeError("link: " + log.value.decode())
        return p

    # ------------------------------------------------------------------ textures
    def texture(self, arr, nearest=True):
        """arr: (H,W) uint8 -> R8 ; (H,W,4) uint8 -> RGBA8."""
        g = self.gl
        arr = np.ascontiguousarray(arr, np.uint8)
        t = C.c_uint()
        g.glGenTextures(1, C.byref(t))
        g.glBindTexture(GL_TEXTURE_2D, t)
        g.glPixelStorei(GL_UNPACK_ALIGNMENT, 1)
        fil = GL_NEAREST if nearest else GL_LINEAR
        for k, v in ((GL_TEXTURE_MIN_FILTER, fil), (GL_TEXTURE_MAG_FILTER, fil),
                     (GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE), (GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE)):
            g.glTexParameteri(GL_TEXTURE_2D, k, v)
        if arr.ndim == 2:
            g.glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, arr.shape[1], arr.shape[0], 0, GL_RED, GL_UNSIGNED_BYTE, arr.ctypes.data)
        else:
            g.glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, arr.shape[1], arr.shape[0], 0, GL_RGBA, GL_UNSIGNED_BYTE, arr.ctypes.data)
        return t.value

    # ------------------------------------------------------------------ draw
    def render(self, prog, uniforms=None, clear=(0, 0, 0, 0)):
        """Draw a full-screen triangle (gl_VertexID based, so the vertex shader needs no buffers); returns RGBA uint8 (H,W,4)."""
        g = self.gl
        g.glClearColor(*clear)
        g.glClear(0x4000)
        g.glUseProgram(prog)
        for name, val in (uniforms or {}).items():
            loc = g.glGetUniformLocation(prog, name.encode())
            if loc < 0:
                continue
            if isinstance(val, tuple) and len(val) == 2 and isinstance(val[1], int) and not isinstance(val[0], float):
                tex, unit = val
                g.glActiveTexture(GL_TEXTURE0 + unit)
                g.glBindTexture(GL_TEXTURE_2D, tex)
                g.glUniform1i(loc, unit)
            elif isinstance(val, (list, tuple, np.ndarray)):
                v = [float(x) for x in val]
                {2: g.glUniform2f, 3: g.glUniform3f, 4: g.glUniform4f}[len(v)](loc, *v)
            elif isinstance(val, int):
                g.glUniform1i(loc, val)
            else:
                g.glUniform1f(loc, float(val))
        g.glDrawArrays(GL_TRIANGLES, 0, 3)
        out = np.zeros((self.H, self.W, 4), np.uint8)
        g.glReadPixels(0, 0, self.W, self.H, GL_RGBA, GL_UNSIGNED_BYTE, out.ctypes.data)
        return out[::-1]                                                  # GL origin is bottom-left
