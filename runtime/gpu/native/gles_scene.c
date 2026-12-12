/* gles_scene: a native QNX 8.0 OpenGL ES 2 program. Prints the EGL/GL strings of the GPU it got,
 * ray-marches a small scene in a fragment shader into an off-screen pbuffer, reads it back with
 * glReadPixels and writes a PNG. With -b N it renders N frames (glFinish each) and prints the
 * time per frame, to load the GPU for a utilisation measurement.
 *
 *   gles_scene [-w W] [-h H] [-o out.png] [-b frames] [-s steps]
 */
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

static void die(const char *what) { fprintf(stderr, "gles_scene: %s (egl 0x%x, gl 0x%x)\n", what, eglGetError(), glGetError()); exit(1); }

static const char *vs_src =
    "attribute vec2 p; varying vec2 uv;\n"
    "void main(){ uv = p * 0.5 + 0.5; gl_Position = vec4(p, 0.0, 1.0); }\n";

/* Three spheres over a checkered floor, one light, soft shadows, a sky gradient. */
static const char *fs_src =
    "precision highp float; varying vec2 uv; uniform vec2 res; uniform float t; uniform int steps;\n"
    "float sph(vec3 p, vec3 c, float r){ return length(p - c) - r; }\n"
    "vec2 map(vec3 p){\n"
    "  vec2 d = vec2(p.y + 1.0, 0.0);\n"
    "  float a = sph(p, vec3(-1.3, -0.2 + 0.15*sin(t), 4.5), 0.8); if (a < d.x) d = vec2(a, 1.0);\n"
    "  float b = sph(p, vec3( 0.4, -0.35, 3.6), 0.65); if (b < d.x) d = vec2(b, 2.0);\n"
    "  float c = sph(p, vec3( 1.7, 0.1, 5.4), 1.1); if (c < d.x) d = vec2(c, 3.0);\n"
    "  return d; }\n"
    "vec3 nrm(vec3 p){ vec2 e = vec2(0.001, 0.0); return normalize(vec3(map(p+e.xyy).x-map(p-e.xyy).x, map(p+e.yxy).x-map(p-e.yxy).x, map(p+e.yyx).x-map(p-e.yyx).x)); }\n"
    "float shadow(vec3 ro, vec3 rd){ float k = 1.0, s = 0.02; for (int i = 0; i < 256; i++){ if (i >= steps) break; float h = map(ro + rd*s).x; if (h < 0.0005) return 0.0; k = min(k, 10.0*h/s); s += clamp(h, 0.01, 0.3); if (s > 20.0) break; } return clamp(k, 0.0, 1.0); }\n"
    "void main(){\n"
    "  vec2 q = (uv*res*2.0 - res) / res.y;\n"
    "  vec3 ro = vec3(0.0, 0.4, -0.5), rd = normalize(vec3(q, 1.6));\n"
    "  vec3 sky = mix(vec3(0.85, 0.9, 1.0), vec3(0.25, 0.45, 0.8), clamp(rd.y*2.0 + 0.3, 0.0, 1.0));\n"
    "  float s = 0.0; vec2 h = vec2(-1.0);\n"
    "  for (int i = 0; i < 256; i++){ if (i >= steps) break; h = map(ro + rd*s); if (h.x < 0.0005 || s > 30.0) break; s += h.x; }\n"
    "  vec3 col = sky;\n"
    "  if (s < 30.0){\n"
    "    vec3 p = ro + rd*s, n = nrm(p), L = normalize(vec3(-0.6, 0.9, -0.4));\n"
    "    vec3 alb = h.y < 0.5 ? (mod(floor(p.x*1.5) + floor(p.z*1.5), 2.0) < 1.0 ? vec3(0.9) : vec3(0.18, 0.2, 0.24))\n"
    "             : h.y < 1.5 ? vec3(0.9, 0.3, 0.2) : h.y < 2.5 ? vec3(0.95, 0.75, 0.2) : vec3(0.2, 0.55, 0.9);\n"
    "    float dif = max(dot(n, L), 0.0) * shadow(p + n*0.002, L);\n"
    "    float spe = pow(max(dot(reflect(-L, n), -rd), 0.0), 40.0) * dif;\n"
    "    col = alb * (0.18 + 0.85*dif) + vec3(spe*0.6);\n"
    "    col = mix(col, sky, 1.0 - exp(-0.004*s*s));\n"
    "  }\n"
    "  gl_FragColor = vec4(pow(col, vec3(0.4545)), 1.0); }\n";

static GLuint shader(GLenum type, const char *src)
{
    GLuint s = glCreateShader(type); GLint ok = 0; char log[2048];
    glShaderSource(s, 1, &src, NULL); glCompileShader(s); glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { glGetShaderInfoLog(s, sizeof log, NULL, log); fprintf(stderr, "%s\n", log); die("shader compile"); }
    return s;
}

static void be32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static void chunk(FILE *f, const char *type, const uint8_t *data, uint32_t len)
{
    uint8_t h[8]; be32(h, len); memcpy(h + 4, type, 4); fwrite(h, 1, 8, f);
    if (len) fwrite(data, 1, len, f);
    uLong crc = crc32(crc32(0, (const Bytef *)type, 4), data, len); be32(h, (uint32_t)crc); fwrite(h, 1, 4, f);
}
static int write_png(const char *path, const uint8_t *rgba, int w, int h)
{
    /* GL rows are bottom-up; PNG rows are top-down with a filter byte each. */
    size_t raw_len = (size_t)h * (1 + (size_t)w * 3); uint8_t *raw = malloc(raw_len);
    for (int y = 0; y < h; y++) {
        uint8_t *dst = raw + (size_t)y * (1 + w * 3); const uint8_t *src = rgba + (size_t)(h - 1 - y) * w * 4;
        *dst++ = 0;
        for (int x = 0; x < w; x++) { *dst++ = src[4*x]; *dst++ = src[4*x+1]; *dst++ = src[4*x+2]; }
    }
    uLongf zlen = compressBound(raw_len); uint8_t *z = malloc(zlen);
    if (compress2(z, &zlen, raw, raw_len, 6) != Z_OK) return -1;
    FILE *f = fopen(path, "wb"); if (!f) return -1;
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    uint8_t ihdr[13]; be32(ihdr, w); be32(ihdr + 4, h); ihdr[8] = 8; ihdr[9] = 2; ihdr[10] = ihdr[11] = ihdr[12] = 0;
    chunk(f, "IHDR", ihdr, 13); chunk(f, "IDAT", z, zlen); chunk(f, "IEND", NULL, 0);
    fclose(f); free(raw); free(z); return 0;
}

static double now(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec + ts.tv_nsec * 1e-9; }

int main(int argc, char **argv)
{
    int w = 960, h = 540, frames = 0, steps = 128, c; const char *out = "scene.png";
    while ((c = getopt(argc, argv, "w:h:o:b:s:")) != -1) switch (c) {
        case 'w': w = atoi(optarg); break; case 'h': h = atoi(optarg); break; case 'o': out = optarg; break;
        case 'b': frames = atoi(optarg); break; case 's': steps = atoi(optarg); break; default: return 2; }

    EGLDisplay dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY); EGLint maj, min;
    if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, &maj, &min)) die("eglInitialize");
    printf("EGL_VENDOR      %s\nEGL_VERSION     %s\nEGL_CLIENT_APIS %s\n", eglQueryString(dpy, EGL_VENDOR),
           eglQueryString(dpy, EGL_VERSION), eglQueryString(dpy, EGL_CLIENT_APIS));
    const EGLint ca[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                          EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE };
    EGLConfig cfg; EGLint n = 0;
    if (!eglChooseConfig(dpy, ca, &cfg, 1, &n) || n < 1) die("eglChooseConfig");
    const EGLint sa[] = { EGL_WIDTH, w, EGL_HEIGHT, h, EGL_NONE };
    EGLSurface surf = eglCreatePbufferSurface(dpy, cfg, sa); if (surf == EGL_NO_SURFACE) die("eglCreatePbufferSurface");
    eglBindAPI(EGL_OPENGL_ES_API);
    const EGLint xa[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, xa); if (ctx == EGL_NO_CONTEXT) die("eglCreateContext");
    if (!eglMakeCurrent(dpy, surf, surf, ctx)) die("eglMakeCurrent");
    printf("GL_VENDOR       %s\nGL_RENDERER     %s\nGL_VERSION      %s\nGLSL            %s\n", glGetString(GL_VENDOR),
           glGetString(GL_RENDERER), glGetString(GL_VERSION), glGetString(GL_SHADING_LANGUAGE_VERSION));

    GLuint prog = glCreateProgram(); GLint ok = 0;
    glAttachShader(prog, shader(GL_VERTEX_SHADER, vs_src)); glAttachShader(prog, shader(GL_FRAGMENT_SHADER, fs_src));
    glBindAttribLocation(prog, 0, "p"); glLinkProgram(prog); glGetProgramiv(prog, GL_LINK_STATUS, &ok); if (!ok) die("link");
    glUseProgram(prog);
    static const GLfloat quad[] = { -1, -1, 1, -1, -1, 1, 1, 1 };
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad); glEnableVertexAttribArray(0);
    glUniform2f(glGetUniformLocation(prog, "res"), (GLfloat)w, (GLfloat)h);
    glUniform1i(glGetUniformLocation(prog, "steps"), steps);
    GLint ut = glGetUniformLocation(prog, "t");
    glViewport(0, 0, w, h);

    double t0 = now();
    glUniform1f(ut, 0.0f); glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); glFinish();
    printf("first frame     %.1f ms (%dx%d, %d march steps)\n", (now() - t0) * 1e3, w, h, steps);
    if (frames > 0) {
        t0 = now();
        for (int i = 0; i < frames; i++) { glUniform1f(ut, i * 0.05f); glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); glFinish(); }
        double dt = now() - t0;
        printf("bench           %d frames in %.2f s: %.2f ms/frame, %.1f fps, %.1f Mpix/s\n", frames, dt,
               dt * 1e3 / frames, frames / dt, (double)w * h * frames / dt / 1e6);
        glUniform1f(ut, 0.0f); glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); glFinish();
    }
    uint8_t *px = malloc((size_t)w * h * 4);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    if (glGetError() != GL_NO_ERROR) die("glReadPixels");
    const uint8_t *m = px + ((size_t)(h / 2) * w + w / 2) * 4;
    printf("centre pixel    %u %u %u\n", m[0], m[1], m[2]);
    if (write_png(out, px, w, h)) die("write png");
    printf("wrote           %s\n", out);
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT); eglTerminate(dpy);
    return 0;
}
