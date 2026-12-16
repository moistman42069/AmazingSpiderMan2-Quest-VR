// SPDX-License-Identifier: GPL-3.0-or-later
// The fake game tests/gl_stereo_test.cpp draws with (that file says what it is for). Included after gl/gl_layer.cpp,
// inside its namespaces, so the layer's hooks are in reach.

// ---------------------------------------------------------------------------------------------------------------------
// The game's GL: every call goes through this table: the layer's hooks by name, as the port patches the game's imports
// (what it does not hook goes straight to the driver), or the driver alone.

#define GAME_GL(X)                                                                                                      \
    X(glActiveTexture) X(glAttachShader) X(glBindAttribLocation) X(glBindBuffer) X(glBindFramebuffer)                    \
    X(glBindRenderbuffer) X(glBindTexture) X(glBlendColor) X(glBlendEquationSeparate) X(glBlendFunc)                     \
    X(glBlendFuncSeparate) X(glBufferData) X(glBufferSubData) X(glClear) X(glClearColor) X(glClearDepthf)                \
    X(glClearStencil) X(glColorMask) X(glCompileShader) X(glCompressedTexImage2D) X(glCompressedTexSubImage2D)           \
    X(glCopyTexImage2D) X(glCopyTexSubImage2D) X(glCreateProgram) X(glCreateShader) X(glCullFace) X(glDeleteBuffers)     \
    X(glDeleteFramebuffers) X(glDeleteProgram) X(glDeleteRenderbuffers) X(glDeleteShader) X(glDeleteTextures)            \
    X(glDepthFunc) X(glDepthMask) X(glDepthRangef) X(glDisable) X(glDisableVertexAttribArray) X(glDrawArrays)            \
    X(glDrawElements) X(glEnable) X(glEnableVertexAttribArray) X(glFramebufferRenderbuffer) X(glFramebufferTexture2D)    \
    X(glFrontFace) X(glGenBuffers) X(glGenFramebuffers) X(glGenRenderbuffers) X(glGenTextures) X(glGenerateMipmap)       \
    X(glGetError) X(glGetIntegerv) X(glGetProgramiv) X(glGetUniformLocation) X(glLineWidth) X(glLinkProgram)             \
    X(glPixelStorei) X(glPolygonOffset) X(glReadPixels) X(glRenderbufferStorage) X(glScissor) X(glShaderSource)          \
    X(glStencilFunc) X(glStencilMask) X(glStencilOp) X(glTexImage2D) X(glTexParameterf) X(glTexParameteri)               \
    X(glTexSubImage2D) X(glUniform1f) X(glUniform1i) X(glUniform2f) X(glUniform4f) X(glUniform4fv)                       \
    X(glUniformMatrix4fv) X(glUseProgram) X(glVertexAttrib4f) X(glVertexAttribPointer) X(glViewport)

struct Api {
#define X(n) decltype(&::n) n = nullptr;
    GAME_GL(X)
#undef X
    // (by eglGetProcAddress, as the game asks for them)
    void* (*glMapBufferOES)(GLenum, GLenum) = nullptr;
    GLboolean (*glUnmapBufferOES)(GLenum) = nullptr;
    void (*glBlitFramebuffer)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum) = nullptr;
    void (*glRenderbufferStorageMultisampleEXT)(GLenum, GLsizei, GLenum, GLsizei, GLsizei) = nullptr;
};

struct Game;
Game* g_truth = nullptr;  // the plain game now drawing

template <typename F>
void take(F& slot, const char* name, F direct, bool layer) {
    slot = direct;
    if (!layer) return;
    for (const Hook& h : kHooks) {
        if (std::strcmp(h.name, name) == 0) slot = reinterpret_cast<F>(h.fn);
    }
}

void truth_bind_framebuffer(GLenum target, GLuint fb);
void truth_delete_framebuffers(GLsizei n, const GLuint* names);

Api make_api(bool layer) {
    Api a;
#define X(n) take(a.n, #n, &::n, layer);
    GAME_GL(X)
#undef X
    const auto proc = [&](auto& slot, const char* name) {
        slot = reinterpret_cast<std::remove_reference_t<decltype(slot)>>(layer ? h_eglGetProcAddress(name)
                                                                              : eglGetProcAddress(name));
    };
    proc(a.glMapBufferOES, "glMapBufferOES");
    proc(a.glUnmapBufferOES, "glUnmapBufferOES");
    proc(a.glBlitFramebuffer, "glBlitFramebuffer");
    proc(a.glRenderbufferStorageMultisampleEXT, "glRenderbufferStorageMultisampleEXT");
    if (!layer) {
        a.glBindFramebuffer = &truth_bind_framebuffer;
        a.glDeleteFramebuffers = &truth_delete_framebuffers;
    }
    return a;
}

// ---------------------------------------------------------------------------------------------------------------------
// Numbers

struct Rng {
    std::uint32_t s;
    explicit Rng(std::uint32_t seed) : s(seed * 2654435761u + 12345u) {}
    std::uint32_t next() {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return s;
    }
    int below(int n) { return static_cast<int>((next() >> 4) % static_cast<std::uint32_t>(n)); }
    bool one_in(int n) { return below(n) == 0; }
    float unit() { return static_cast<float>(next() >> 8) / 16777216.0f; }
    float between(float a, float b) { return a + (b - a) * unit(); }
};

Mat4 perspective_matrix(float half_w, float half_h, float n, float f) {  // half sizes at distance 1
    Mat4 p{};
    p.at(0, 0) = 1 / half_w;
    p.at(1, 1) = 1 / half_h;
    p.at(2, 2) = (f + n) / (n - f);
    p.at(2, 3) = 2 * f * n / (n - f);
    p.at(3, 2) = -1;
    return p;
}
Mat4 turn_y(float a) {
    Mat4 r = Mat4::identity();
    r.at(0, 0) = r.at(2, 2) = std::cos(a);
    r.at(0, 2) = std::sin(a);
    r.at(2, 0) = -std::sin(a);
    return r;
}
Mat4 move(float x, float y, float z) {
    Mat4 r = Mat4::identity();
    r.at(0, 3) = x;
    r.at(1, 3) = y;
    r.at(2, 3) = z;
    return r;
}

const Mat4 kProj = perspective_matrix(1.6f, 0.9f, 0.5f, 200.0f);
// The game's camera: turned a little, off the origin.
Mat4 camera_view(int frame) { return turn_y(0.03f * static_cast<float>(frame)) * move(0.1f, -0.05f, 0.0f); }
// An eye's matrix: the view moved aside and turned, in the camera's clip space.
Mat4 eye_matrix(int eye) {
    Mat4 inv;
    invert(kProj, inv);
    return kProj * turn_y(eye == 0 ? 0.02f : -0.05f) * move(eye == 0 ? 0.35f : -0.45f, 0.06f, 0.0f) * inv;
}

struct Color {
    std::uint8_t r, g, b;
};
struct Vtx {
    float x, y, z, u, v;
    Color c;
    std::uint8_t a;
};
static_assert(sizeof(Vtx) == 24);

Color color_of(int i) {
    static const Color k[] = {{230, 40, 40}, {40, 200, 60}, {50, 90, 240}, {240, 220, 40}, {220, 60, 220}, {50, 220, 230},
                              {250, 140, 30}, {140, 90, 40}, {240, 240, 240}, {120, 130, 140}, {20, 90, 50}, {90, 20, 120}};
    return k[static_cast<unsigned>(i) % 12u];
}

// Cell i of a 6 x 4 wall in front of the camera, as 4 vertices (indices 0 1 2 0 2 3).
void cell_quad(Vtx* v, int i, Color c, float z = -6.0f) {
    const int cx = i % 6, cy = (i / 6) % 4;
    const float w = 2.6f, h = 2.2f;
    const float x0 = -3 * w + static_cast<float>(cx) * w + 0.15f, y0 = -2 * h + static_cast<float>(cy) * h + 0.15f;
    const float x1 = x0 + w - 0.3f, y1 = y0 + h - 0.3f;
    const float at[4][4] = {{x0, y0, 0, 0}, {x1, y0, 1, 0}, {x1, y1, 1, 1}, {x0, y1, 0, 1}};
    for (int k = 0; k < 4; k++) v[k] = {at[k][0], at[k][1], z, at[k][2], at[k][3], c, 255};
}
std::vector<Vtx> cells(int from, int count, int color, float z = -6.0f) {
    std::vector<Vtx> v(static_cast<size_t>(count) * 4);
    for (int i = 0; i < count; i++) cell_quad(&v[static_cast<size_t>(i) * 4], from + i, color_of(color + i), z);
    return v;
}

std::vector<std::uint16_t> quad_indices(int quads, int from = 0) {
    std::vector<std::uint16_t> out;
    for (int q = 0; q < quads; q++) {
        for (int k : {0, 1, 2, 0, 2, 3}) out.push_back(static_cast<std::uint16_t>((q + from) * 4 + k));
    }
    return out;
}

const void* at_byte(size_t n) { return reinterpret_cast<const void*>(n); }

// ---------------------------------------------------------------------------------------------------------------------
// The fake game

constexpr int kW = 320, kH = 180;    // the game's screen
constexpr int kSW = 224, kSH = 240;  // the eyes' own shape (the cases with `reshaped`)

struct Prog {
    GLuint name = 0;
    GLint vp = -1, world = -1, tint = -1, tex = -1, extra = -1;
};

struct Game {
    Api gl;
    bool layer = false;
    int w = kW, h = kH;
    Mat4 corr = Mat4::identity();  // the truth: multiplied into the camera's matrices
    GLuint screen = 0, screen_tex = 0, screen_ds = 0, hud = 0, hud_tex = 0, hud_ds = 0;  // the truth's framebuffer 0, HUD
    int frame = 0;
    std::string error;

    Prog scene, cube, post, ui, light, shade;
    GLuint scene_fb = 0, scene_tex = 0, scene_depth = 0;
    GLuint white = 0;
    GLuint quad_ib = 0;  // 0 1 2 0 2 3, 4 5 6 ...: the batches' shared indices
    GLuint post_vb = 0;

    void check(const char* where) {
        const GLenum e = gl.glGetError();
        if (e != 0 && error.empty()) {
            char t[200];
            std::snprintf(t, sizeof t, "GL error 0x%x: %s (frame %d)", e, where, frame);
            error = t;
        }
    }

    GLuint shader(GLenum type, const std::string& text) {
        const GLuint s = gl.glCreateShader(type);
        const char* src = text.c_str();
        gl.glShaderSource(s, 1, &src, nullptr);
        gl.glCompileShader(s);
        GLint ok = 0;
        glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char t[2000] = {};
            glGetShaderInfoLog(s, sizeof t, nullptr, t);
            error = std::string("a shader does not compile: ") + t;
        }
        return s;
    }
    void link(Prog& p, const std::string& vs, const std::string& fs) {
        const GLuint a = shader(GL_VERTEX_SHADER, vs), b = shader(GL_FRAGMENT_SHADER, fs);
        gl.glAttachShader(p.name, a);
        gl.glAttachShader(p.name, b);
        const char* const at[] = {"position", "texcoord", "color", "Position", "TexCoord0", "Color0"};
        for (int i = 0; i < 6; i++) gl.glBindAttribLocation(p.name, static_cast<GLuint>(i % 3), at[i]);
        gl.glLinkProgram(p.name);
        GLint ok = 0;
        gl.glGetProgramiv(p.name, GL_LINK_STATUS, &ok);
        if (!ok) error = "a program does not link";
        gl.glDeleteShader(a);
        gl.glDeleteShader(b);
        for (const char* n : {"ViewProjection", "WorldViewProjectionMatrix", "LightViewProj"}) {
            if (p.vp < 0) p.vp = gl.glGetUniformLocation(p.name, n);
        }
        p.world = gl.glGetUniformLocation(p.name, "World");
        p.tint = gl.glGetUniformLocation(p.name, "Tint");
        p.tex = gl.glGetUniformLocation(p.name, "Tex");
        p.extra = gl.glGetUniformLocation(p.name, "Extra");
    }
    Prog program(const std::string& vs, const std::string& fs) {
        Prog p;
        p.name = gl.glCreateProgram();
        link(p, vs, fs);
        return p;
    }

    // --- the calls the cases share
    void use(const Prog& p) { gl.glUseProgram(p.name); }
    void matrix(GLint loc, const Mat4& m) { gl.glUniformMatrix4fv(loc, 1, GL_FALSE, m.m); }
    Mat4 view_projection() const { return kProj * camera_view(frame); }
    // The camera's matrix into a program in use (the truth's has the eye's in it).
    void camera_matrix(const Prog& p) { matrix(p.vp, layer ? view_projection() : corr * view_projection()); }

    void layout(const void* base) {  // Vtx at `base` (memory, or an offset into the buffer bound)
        const auto b = reinterpret_cast<std::uintptr_t>(base);
        gl.glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Vtx), at_byte(b));
        gl.glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(Vtx), at_byte(b + 12));
        gl.glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Vtx), at_byte(b + 20));
    }
    void arrays(bool on = true) {
        for (GLuint i = 0; i < 3; i++) on ? gl.glEnableVertexAttribArray(i) : gl.glDisableVertexAttribArray(i);
    }

    GLuint buffer(GLenum target, const void* data, size_t bytes, GLenum usage = GL_STATIC_DRAW) {
        GLuint b = 0;
        gl.glGenBuffers(1, &b);
        gl.glBindBuffer(target, b);
        gl.glBufferData(target, static_cast<GLsizeiptr>(bytes), data, usage);
        return b;
    }
    GLuint vertices(const std::vector<Vtx>& v) { return buffer(GL_ARRAY_BUFFER, v.data(), v.size() * sizeof(Vtx)); }
    void rewrite(GLenum target, const void* data, size_t bytes) {
        gl.glBufferData(target, static_cast<GLsizeiptr>(bytes), data, GL_DYNAMIC_DRAW);
    }
    void rewrite(const std::vector<Vtx>& v) { rewrite(GL_ARRAY_BUFFER, v.data(), v.size() * sizeof(Vtx)); }
    void triangles(int count, size_t first_byte = 0) {
        gl.glDrawElements(GL_TRIANGLES, count, GL_UNSIGNED_SHORT, at_byte(first_byte));
    }
    // Quads from a buffer, by the shared indices.
    void draw_buffer(GLuint vb, int quads, int from = 0) {
        gl.glBindBuffer(GL_ARRAY_BUFFER, vb);
        gl.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, quad_ib);
        layout(nullptr);
        triangles(quads * 6, static_cast<size_t>(from) * 12);
    }

    // A picture of one colour, darker in one corner (so its way round shows too).
    static std::vector<std::uint8_t> texels(int tw, int th, Color c) {
        std::vector<std::uint8_t> d(static_cast<size_t>(tw * th) * 4);
        for (int y = 0; y < th; y++) {
            for (int x = 0; x < tw; x++) {
                auto* p = &d[static_cast<size_t>(y * tw + x) * 4];
                const int k = (x * 2 < tw && y * 2 < th) ? 2 : 1;
                p[0] = static_cast<std::uint8_t>(c.r / k);
                p[1] = static_cast<std::uint8_t>(c.g / k);
                p[2] = static_cast<std::uint8_t>(c.b / k);
                p[3] = 255;
            }
        }
        return d;
    }
    void image(GLenum face, int level, int tw, int th, Color c) {
        gl.glTexImage2D(face, level, GL_RGBA, tw, th, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels(tw, th, c).data());
    }
    GLuint texture(int tw, int th, Color c) {  // bound to the unit in use after
        GLuint t = 0;
        gl.glGenTextures(1, &t);
        gl.glBindTexture(GL_TEXTURE_2D, t);
        image(GL_TEXTURE_2D, 0, tw, th, c);
        params(GL_TEXTURE_2D, GL_NEAREST);
        return t;
    }
    GLuint empty_texture(int tw, int th, GLenum format = GL_RGBA, GLenum type = GL_UNSIGNED_BYTE) {
        GLuint t = 0;
        gl.glGenTextures(1, &t);
        gl.glBindTexture(GL_TEXTURE_2D, t);
        gl.glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(format), tw, th, 0, format, type, nullptr);
        params(GL_TEXTURE_2D, GL_NEAREST);
        return t;
    }
    GLuint framebuffer(GLuint color, GLuint depth) {  // bound after
        GLuint f = 0;
        gl.glGenFramebuffers(1, &f);
        gl.glBindFramebuffer(GL_FRAMEBUFFER, f);
        gl.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
        if (depth != 0) gl.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depth, 0);
        return f;
    }
    void params(GLenum target, GLint filter) {
        gl.glTexParameteri(target, GL_TEXTURE_MIN_FILTER, filter);
        gl.glTexParameteri(target, GL_TEXTURE_MAG_FILTER, filter == GL_NEAREST ? GL_NEAREST : GL_LINEAR);
        gl.glTexParameteri(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        gl.glTexParameteri(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    // ETC2 blocks, each of one colour (RGB565-like base, no gradient): the compressed calls' data.
    static std::vector<std::uint8_t> blocks(int tw, int th, Color c) {
        std::vector<std::uint8_t> d;
        for (int i = 0; i < ((tw + 3) / 4) * ((th + 3) / 4); i++) {
            const auto five = [](int v) { return static_cast<std::uint8_t>((v >> 3) << 3); };  // differential mode, no difference
            const std::uint8_t b[8] = {five(c.r), five(c.g), five(c.b), 0x02, 0, 0, 0, 0};
            d.insert(d.end(), b, b + 8);
        }
        return d;
    }

    static std::string head() { return "precision highp float;\nvarying highp vec2 v_uv; varying highp vec4 v_col;\n"; }
    static std::string scene_vs() {
        return head() + "attribute vec3 position; attribute vec2 texcoord; attribute vec4 color;\n"
                        "uniform mat4 ViewProjection; uniform mat4 World;\n"
                        "void main() { gl_Position = ViewProjection * (World * vec4(position, 1.0));\n"
                        "  v_uv = texcoord; v_col = color; }\n";
    }
    static std::string scene_fs() {
        return head() + "uniform sampler2D Tex; uniform vec4 Tint; uniform vec4 Extra[4];\n"
                        "void main() { gl_FragColor = texture2D(Tex, v_uv) * v_col * Tint\n"
                        "  + Extra[0] + Extra[1] + Extra[2] + Extra[3]; }\n";
    }
    void start_values(const Prog& p) {
        use(p);
        if (p.tex >= 0) gl.glUniform1i(p.tex, 0);
        if (p.tint >= 0) gl.glUniform4f(p.tint, 1, 1, 1, 1);
        if (p.world >= 0) matrix(p.world, Mat4::identity());
    }

    void init() {
        gl = make_api(layer);
        if (!layer) {
            const auto target = [&](GLuint& fb, GLuint& tex, GLuint& ds) {
                glGenTextures(1, &tex);
                glBindTexture(GL_TEXTURE_2D, tex);
                glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
                glGenRenderbuffers(1, &ds);
                glBindRenderbuffer(GL_RENDERBUFFER, ds);
                glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, w, h);
                glGenFramebuffers(1, &fb);
                ::glBindFramebuffer(GL_FRAMEBUFFER, fb);
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
                glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, ds);
                glClearColor(0, 0, 0, 0);
                glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
            };
            target(hud, hud_tex, hud_ds);
            target(screen, screen_tex, screen_ds);
            glBindTexture(GL_TEXTURE_2D, 0);
            glBindRenderbuffer(GL_RENDERBUFFER, 0);
        }
        scene = program(scene_vs(), scene_fs());
        cube = program(scene_vs(),
                       head() + "uniform samplerCube Tex; uniform vec4 Tint;\n"
                                "void main() { gl_FragColor = textureCube(Tex, vec3(1.0, v_uv * 2.0 - 1.0)) * v_col * Tint; }\n");
        post = program(head() + "attribute vec3 position; attribute vec2 texcoord;\n"
                                "void main() { gl_Position = vec4(position, 1.0); v_uv = texcoord; v_col = vec4(1.0); }\n",
                       head() + "uniform sampler2D Tex; uniform vec4 Tint;\n"
                                "void main() { gl_FragColor = texture2D(Tex, v_uv) * Tint; }\n");
        // the interface as the layer knows it: these three attributes and this matrix, no World
        ui = program(head() + "attribute vec4 Position; attribute vec2 TexCoord0; attribute vec4 Color0;\n"
                              "uniform mat4 WorldViewProjectionMatrix;\n"
                              "void main() { gl_Position = WorldViewProjectionMatrix * Position; v_uv = TexCoord0; v_col = Color0; }\n",
                     head() + "uniform sampler2D Tex;\n"
                              "void main() { gl_FragColor = texture2D(Tex, v_uv) * v_col; }\n");
        light = program(head() + "attribute vec3 position; uniform mat4 LightViewProj;\n"
                                 "void main() { gl_Position = LightViewProj * vec4(position, 1.0); v_uv = vec2(0.0); v_col = vec4(1.0); }\n",
                        head() + "void main() { gl_FragColor = vec4(gl_FragCoord.z, 0.0, 0.0, 1.0); }\n");
        // the scene's surfaces that the shadow map darkens
        shade = program(head() + "attribute vec3 position; attribute vec2 texcoord; attribute vec4 color;\n"
                                 "uniform mat4 ViewProjection; uniform mat4 World;\n"
                                 "void main() { gl_Position = ViewProjection * (World * vec4(position, 1.0));\n"
                                 "  v_uv = position.xy * vec2(0.06, 0.1) + 0.5; v_col = color; }\n",
                        head() + "uniform sampler2D Tex; uniform vec4 Tint;\n"
                                 "void main() { gl_FragColor = v_col * Tint * (texture2D(Tex, v_uv).r < 0.6 ? 0.4 : 1.0); }\n");
        white = texture(4, 4, {255, 255, 255});
        const auto idx = quad_indices(256);
        quad_ib = buffer(GL_ELEMENT_ARRAY_BUFFER, idx.data(), idx.size() * 2);
        const Vtx full[4] = {{-1, -1, 0, 0, 0, {}, 0}, {1, -1, 0, 1, 0, {}, 0}, {1, 1, 0, 1, 1, {}, 0}, {-1, 1, 0, 0, 1, {}, 0}};
        post_vb = buffer(GL_ARRAY_BUFFER, full, sizeof full);
        scene_tex = empty_texture(w, h);
        scene_depth = empty_texture(w, h, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT);
        scene_fb = framebuffer(scene_tex, scene_depth);
        gl.glBindTexture(GL_TEXTURE_2D, white);
        for (const Prog* p : {&scene, &cube, &post, &ui, &shade}) start_values(*p);
        check("the game's start");
    }

    // --- a frame's parts
    void begin_scene(Color sky = {30, 40, 60}) {
        gl.glBindFramebuffer(GL_FRAMEBUFFER, scene_fb);
        gl.glViewport(0, 0, w, h);
        gl.glDisable(GL_SCISSOR_TEST);
        gl.glDisable(GL_BLEND);
        gl.glEnable(GL_DEPTH_TEST);
        gl.glDepthFunc(GL_LESS);
        gl.glDepthMask(GL_TRUE);
        gl.glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        gl.glClearColor(static_cast<float>(sky.r) / 255, static_cast<float>(sky.g) / 255, static_cast<float>(sky.b) / 255, 1);
        gl.glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        use(scene);
        camera_matrix(scene);
        gl.glActiveTexture(GL_TEXTURE0);
        gl.glBindTexture(GL_TEXTURE_2D, white);
        arrays();
    }
    // A full-screen pass of a texture into the framebuffer bound.
    void full_screen(GLuint tex, float r = 1, float g = 1, float b = 1) {
        gl.glDisable(GL_DEPTH_TEST);
        gl.glDisable(GL_BLEND);
        gl.glDisable(GL_SCISSOR_TEST);
        use(post);
        gl.glUniform4f(post.tint, r, g, b, 1);
        gl.glActiveTexture(GL_TEXTURE0);
        gl.glBindTexture(GL_TEXTURE_2D, tex);
        gl.glBindBuffer(GL_ARRAY_BUFFER, post_vb);
        gl.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, quad_ib);
        arrays();
        layout(nullptr);
        triangles(6);
        gl.glBindTexture(GL_TEXTURE_2D, white);
    }
    void end_scene(GLuint from = 0) {  // the scene to the screen, a little tinted
        gl.glBindFramebuffer(GL_FRAMEBUFFER, 0);
        gl.glViewport(0, 0, w, h);
        full_screen(from != 0 ? from : scene_tex, 1.0f, 0.95f, 0.9f);
        check("the end of the scene");
    }

    // A batch from the game's own memory, which holds something else the moment it is drawn.
    std::vector<Vtx> batch;
    std::vector<std::uint16_t> batch_idx;
    void fill(const std::vector<Vtx>& v) {
        batch.resize(std::max(batch.size(), v.size()));
        std::copy(v.begin(), v.end(), batch.begin());
    }
    void reuse_memory() {
        for (size_t i = 0; i < batch.size(); i++) {
            batch[i] = {static_cast<float>(i % 7) - 3, static_cast<float>(i % 5) - 2, -2, 0, 0, {255, 0, 255}, 255};
        }
        for (auto& i : batch_idx) i = 0;
    }
    void draw_batch(const std::vector<Vtx>& quads) {  // client arrays, client indices
        fill(quads);
        batch_idx = quad_indices(static_cast<int>(quads.size() / 4));
        gl.glBindBuffer(GL_ARRAY_BUFFER, 0);
        gl.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
        layout(batch.data());
        gl.glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(batch_idx.size()), GL_UNSIGNED_SHORT, batch_idx.data());
        reuse_memory();
    }
    void draw_quad(int cell, Color c, float z = -6.0f) {
        std::vector<Vtx> q(4);
        cell_quad(q.data(), cell, c, z);
        draw_batch(q);
    }
    // An interface draw: into the HUD's picture in the truth, as the layer is to make it (its alpha summed as coverage).
    void draw_ui(float x, float y, float s, Color c, int alpha, bool blend = true) {
        const auto a = static_cast<std::uint8_t>(alpha);
        draw_ui({{x, y, 0, 0, 0, c, a}, {x + s, y, 0, 1, 0, c, a}, {x + s, y + s, 0, 1, 1, c, a}, {x, y + s, 0, 0, 1, c, a}}, blend);
    }
    void draw_ui(const std::vector<Vtx>& quads, bool blend, GLuint vb = 0, bool seen = true) {
        Mat4 m = Mat4::identity();
        m.at(0, 0) = 2.0f / static_cast<float>(w);
        m.at(1, 1) = -2.0f / static_cast<float>(h);
        m.at(0, 3) = -1;
        m.at(1, 3) = 1;
        use(ui);
        matrix(ui.vp, m);
        blend ? gl.glEnable(GL_BLEND) : gl.glDisable(GL_BLEND);
        gl.glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        fill(quads);
        gl.glBindBuffer(GL_ARRAY_BUFFER, vb);
        gl.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, quad_ib);
        layout(vb != 0 ? nullptr : batch.data());
        arrays();
        if (!layer) {
            ::glBindFramebuffer(GL_FRAMEBUFFER, hud);
            if (blend) ::glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        }
        if (!seen && !layer) {
            // (the layer is to leave it out)
        } else if (quads.size() == 4 && vb == 0) {
            gl.glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
        } else {
            triangles(static_cast<int>(quads.size() / 4) * 6);
        }
        if (!layer) {
            ::glBindFramebuffer(GL_FRAMEBUFFER, screen);
            ::glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        }
        reuse_memory();
    }
};

void truth_bind_framebuffer(GLenum target, GLuint fb) { ::glBindFramebuffer(target, fb != 0 ? fb : g_truth->screen); }
void truth_delete_framebuffers(GLsizei n, const GLuint* names) {
    ::glDeleteFramebuffers(n, names);
    for (const bool draw : {true, false}) {
        GLint now = 0;
        ::glGetIntegerv(draw ? GL_DRAW_FRAMEBUFFER_BINDING : GL_READ_FRAMEBUFFER_BINDING, &now);
        if (now == 0) ::glBindFramebuffer(draw ? GL_DRAW_FRAMEBUFFER : GL_READ_FRAMEBUFFER, g_truth->screen);
    }
}
