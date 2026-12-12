"""A stock PyPI moderngl (5.13.0) program: headless EGL context, a lit field of instanced tori with
depth test and 4x MSAA, rendered off-screen and written to a PNG. Nothing QNX-specific in here; it
runs the same on a Linux host.

    python3 moderngl_scene.py OUT.png [frames]     (frames > 0: also time a render loop)
"""
import math
import struct
import sys
import time
import zlib

import moderngl

W, H = 1280, 720
out = sys.argv[1] if len(sys.argv) > 1 else "moderngl_scene.png"
frames = int(sys.argv[2]) if len(sys.argv) > 2 else 0

def open_context():
    """First EGL device that is not Mesa's software rasterizer (GLCONTEXT_DEVICE_INDEX pins one)."""
    import os
    want = os.environ.get("GLCONTEXT_DEVICE_INDEX")
    for i in ([int(want)] if want else range(8)):
        try:
            c = moderngl.create_standalone_context(backend="egl", libgl="libGL.so.1", libegl="libEGL.so.1", device_index=i)
        except Exception as e:
            print(f"EGL device {i}: {e}")
            if "found" in str(e):
                break
            continue
        print(f"EGL device {i}: {c.info['GL_RENDERER']}")
        if want or "llvmpipe" not in c.info["GL_RENDERER"]:
            return c
        c.release()
    sys.exit("no hardware EGL device")


ctx = open_context()
for k in ("GL_VENDOR", "GL_RENDERER", "GL_VERSION"):
    print(f"{k:12s} {ctx.info[k]}")
print(f"{'moderngl':12s} {moderngl.__version__}   python {sys.version.split()[0]}   platform {sys.platform}")


def torus(R=1.0, r=0.36, nu=64, nv=32):
    """Interleaved position + normal, triangle list."""
    def vert(i, j):
        u, v = 2 * math.pi * i / nu, 2 * math.pi * j / nv
        cu, su, cv, sv = math.cos(u), math.sin(u), math.cos(v), math.sin(v)
        return ((R + r * cv) * cu, r * sv, (R + r * cv) * su, cv * cu, sv, cv * su)
    data = []
    for i in range(nu):
        for j in range(nv):
            a, b, c, d = vert(i, j), vert(i + 1, j), vert(i + 1, j + 1), vert(i, j + 1)
            data += [*a, *b, *c, *a, *c, *d]
    return struct.pack(f"{len(data)}f", *data), len(data) // 6


prog = ctx.program(
    vertex_shader="""
        #version 330
        uniform mat4 proj; uniform mat4 view; uniform float t;
        in vec3 in_pos; in vec3 in_nrm; in vec4 inst;          // inst: x, z, phase, hue
        out vec3 v_nrm; out vec3 v_world; out float v_hue;
        mat3 rot(float a, float b) {
            float ca = cos(a), sa = sin(a), cb = cos(b), sb = sin(b);
            return mat3(cb, 0.0, -sb, 0.0, 1.0, 0.0, sb, 0.0, cb) * mat3(1.0, 0.0, 0.0, 0.0, ca, sa, 0.0, -sa, ca);
        }
        void main() {
            mat3 m = rot(inst.z + t * 0.7, inst.z * 1.7 + t * 0.4);
            vec3 p = m * (in_pos * 0.42) + vec3(inst.x, 0.55 + 0.12 * sin(t + inst.z), inst.y);
            v_nrm = m * in_nrm; v_world = p; v_hue = inst.w;
            gl_Position = proj * view * vec4(p, 1.0);
        }""",
    fragment_shader="""
        #version 330
        uniform vec3 eye;
        in vec3 v_nrm; in vec3 v_world; in float v_hue;
        out vec4 f_color;
        vec3 hue(float h) { return clamp(abs(mod(h * 6.0 + vec3(0.0, 4.0, 2.0), 6.0) - 3.0) - 1.0, 0.0, 1.0); }
        void main() {
            vec3 n = normalize(v_nrm), L = normalize(vec3(-0.5, 1.0, -0.3)), V = normalize(eye - v_world);
            vec3 base = mix(vec3(0.9), hue(v_hue), 0.75);
            float dif = max(dot(n, L), 0.0), spe = pow(max(dot(reflect(-L, n), V), 0.0), 48.0);
            float rim = pow(1.0 - max(dot(n, V), 0.0), 3.0);
            vec3 c = base * (0.16 + 0.84 * dif) + vec3(0.55 * spe) + vec3(0.25, 0.35, 0.5) * rim;
            float fog = 1.0 - exp(-0.0025 * dot(v_world - eye, v_world - eye));
            f_color = vec4(pow(mix(c, vec3(0.06, 0.07, 0.10), fog), vec3(0.4545)), 1.0);
        }""",
)
floor = ctx.program(
    vertex_shader="""
        #version 330
        uniform mat4 proj; uniform mat4 view; in vec2 in_xz; out vec2 xz;
        void main() { xz = in_xz; gl_Position = proj * view * vec4(in_xz.x, 0.0, in_xz.y, 1.0); }""",
    fragment_shader="""
        #version 330
        uniform vec3 eye; in vec2 xz; out vec4 f_color;
        void main() {
            vec2 g = abs(fract(xz) - 0.5); float line = smoothstep(0.47, 0.5, max(g.x, g.y));
            vec3 c = mix(vec3(0.10, 0.11, 0.14), vec3(0.32, 0.36, 0.44), line);
            float d = length(vec3(xz.x, 0.0, xz.y) - eye);
            f_color = vec4(pow(mix(c, vec3(0.06, 0.07, 0.10), 1.0 - exp(-0.0025 * d * d)), vec3(0.4545)), 1.0);
        }""",
)

mesh, nverts = torus()
inst = []
for gx in range(-6, 7):
    for gz in range(0, 14):
        inst += [gx * 1.25, gz * 1.25 + 2.0, (gx * 7 + gz * 13) % 17 * 0.37, ((gx + 6) / 12.0 + gz * 0.05) % 1.0]
ninst = len(inst) // 4
vbo = ctx.buffer(mesh)
ibo = ctx.buffer(struct.pack(f"{len(inst)}f", *inst))
vao = ctx.vertex_array(prog, [(vbo, "3f 3f", "in_pos", "in_nrm"), (ibo, "4f/i", "inst")])
fl = ctx.buffer(struct.pack("8f", -60, -10, 60, -10, -60, 80, 60, 80))
fvao = ctx.vertex_array(floor, [(fl, "2f", "in_xz")])


def perspective(fovy, aspect, n, f):
    t = 1.0 / math.tan(math.radians(fovy) / 2)
    return (t / aspect, 0, 0, 0, 0, t, 0, 0, 0, 0, (f + n) / (n - f), -1, 0, 0, 2 * f * n / (n - f), 0)


def look_at(eye, at, up):
    def sub(a, b): return [a[i] - b[i] for i in range(3)]
    def norm(a): l = math.sqrt(sum(x * x for x in a)); return [x / l for x in a]
    def cross(a, b): return [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]
    def dot(a, b): return sum(a[i] * b[i] for i in range(3))
    f = norm(sub(at, eye)); s = norm(cross(f, up)); u = cross(s, f)
    return (s[0], u[0], -f[0], 0, s[1], u[1], -f[1], 0, s[2], u[2], -f[2], 0, -dot(s, eye), -dot(u, eye), dot(f, eye), 1)


eye = (0.0, 3.2, -4.5)
for p in (prog, floor):
    p["proj"].value = perspective(50.0, W / H, 0.1, 200.0)
    p["view"].value = look_at(eye, (0.0, 0.4, 6.0), (0.0, 1.0, 0.0))
    p["eye"].value = eye

msaa = ctx.framebuffer(ctx.renderbuffer((W, H), samples=4), ctx.depth_renderbuffer((W, H), samples=4))
resolved = ctx.simple_framebuffer((W, H))


def draw(t):
    msaa.use()
    ctx.clear(0.06, 0.07, 0.10, 1.0)
    ctx.enable(moderngl.DEPTH_TEST)
    prog["t"].value = t
    fvao.render(moderngl.TRIANGLE_STRIP)
    vao.render(moderngl.TRIANGLES, instances=ninst)
    ctx.copy_framebuffer(resolved, msaa)


t0 = time.perf_counter(); draw(0.8); ctx.finish()
print(f"first frame  {(time.perf_counter() - t0) * 1e3:.1f} ms  ({W}x{H}, {ninst} tori x {nverts // 3} triangles = {ninst * nverts // 3} triangles, 4x MSAA)")
if frames:
    t0 = time.perf_counter()
    for i in range(frames):
        draw(0.8 + i * 0.02)
        ctx.finish()
    resolved.read(viewport=(W // 2, H // 2, 1, 1))   # a readback cannot complete before the GPU has
    dt = time.perf_counter() - t0                     # finished every frame queued before it
    print(f"bench        {frames} frames in {dt:.2f} s: {dt * 1e3 / frames:.2f} ms/frame, {frames / dt:.1f} fps")
    draw(0.8); ctx.finish()

raw = resolved.read(components=3)            # bottom-up RGB rows
rows = b"".join(b"\x00" + raw[(H - 1 - y) * W * 3:(H - y) * W * 3] for y in range(H))
def chunk(tag, data): return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))
png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(rows, 6)) + chunk(b"IEND", b"")
with open(out, "wb") as f:
    f.write(png)
mid = (H // 2 * W + W // 2) * 3
print(f"centre pixel {raw[mid]} {raw[mid + 1]} {raw[mid + 2]}")
print(f"wrote        {out} ({len(png)} bytes)")
