// SPDX-License-Identifier: GPL-3.0-or-later
// The GL layer (gl/gl_layer.cpp, all of it, included here) on a real GLES 3 driver: both eyes' pictures against the truth.
//
// A small fake game (gl_stereo_game.h) draws frames the way TASM2 does: a scene framebuffer, buildings from static
// buffers, batches from its own memory, a shadow map, a full-screen pass, the interface; one case for each thing that can
// go wrong. The same frames are drawn three times, each in a GL context of its own: through the layer's hooks (its left
// eye live, its right eye replayed), and for each eye with plain GL calls, the eye's matrix multiplied into the game's.
// The pictures must be the same dot by dot (a few dots at edges aside: the two ways round their floats differently).
// Each case is run with the eyes' matrices the same (the two eyes must then be exactly alike, and the game's own picture)
// and each its own. The game's memory is overwritten after every draw, as the real game reuses its own.
// Run by tools/test_gl_stereo.py.
#include "gl/gl_layer.cpp"
#include "vr/eye_frustum.h"  // (0.6.4: the eyes' matrices of the game's frustum, the port's own function)

#include <EGL/eglext.h>

#include <cstdarg>
#include <functional>

// ---------------------------------------------------------------------------------------------------------------------
// What the layer asks of the rest of the port

static bool g_say = false;
static std::string g_layer_warnings;
pid_t gettid() { return 1; }
namespace tvr {
void vlogf(int level, const char* fmt, va_list ap) {
    char line[2048];
    std::vsnprintf(line, sizeof line, fmt, ap);
    if (g_say) std::printf("      [%d] %s\n", level, line);
    if (level >= kWarn) g_layer_warnings += std::string("      ") + line + "\n";
}
void logf(int level, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vlogf(level, fmt, ap);
    va_end(ap);
}
double now_seconds() { return 0; }
int player_joint_matrices(const char* const*, int, float (*)[16], bool*, unsigned*) { return 0; }  // (gl/skin_ik.cpp asks for it)
int patch_import(const LoadedLib&, const char*, void*, void**) { return 1; }
namespace crash {
void set_phase(const char*) {}
const char* phase() { return ""; }
}  // namespace crash
}  // namespace tvr

namespace tvr::glx {
namespace {

#include "gl_stereo_game.h"

// ---------------------------------------------------------------------------------------------------------------------
// A case: what the game does. One object for each of the three runs (what it keeps is that run's).

struct Case {
    virtual ~Case() = default;
    int frames = 3;
    virtual void init(Game&) {}
    virtual void between(Game&) {}  // the game's work outside a frame (its init, its loads)
    virtual void frame(Game&) = 0;
};
struct Entry {
    const char* name;
    std::unique_ptr<Case> (*make)();
    bool reshaped;             // the eyes' pictures of another shape than the game's screen
    CorrSource source;         // the port's callback (two cameras)
    int allowed;               // dots that may differ (see kAllowed)
};
constexpr int kAllowed = 150;  // dots (of 57600) at edges, rounded the other way; the least a case draws is 1500
std::vector<Entry>& cases() {
    static std::vector<Entry> v;
    return v;
}
struct Add {
    Add(const char* name, std::unique_ptr<Case> (*make)(), bool reshaped = false, CorrSource source = nullptr,
        int allowed = kAllowed) {
        cases().push_back({name, make, reshaped, source, allowed});
    }
};
#define CASE_AT2(T, line, name, ...) const Add k_##T##line(name, []() -> std::unique_ptr<Case> { return std::make_unique<T>(); }, ##__VA_ARGS__);
#define CASE_AT(T, line, name, ...) CASE_AT2(T, line, name, ##__VA_ARGS__)
#define CASE(T, name, ...) CASE_AT(T, __LINE__, name, ##__VA_ARGS__)

// --- geometry

struct StaticBuffers : Case {  // buildings: their own buffers, a matrix each
    GLuint vb[4] = {}, ib = 0;
    void init(Game& g) override {
        for (int i = 0; i < 4; i++) vb[i] = g.vertices(cells(i * 6, 6, i));
        const auto idx = quad_indices(6);
        ib = g.buffer(GL_ELEMENT_ARRAY_BUFFER, idx.data(), idx.size() * 2);
    }
    void frame(Game& g) override {
        g.begin_scene();
        for (int i = 0; i < 4; i++) {
            g.gl.glBindBuffer(GL_ARRAY_BUFFER, vb[i]);
            g.gl.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ib);
            g.layout(nullptr);
            g.matrix(g.scene.world, move(0, 0.1f * static_cast<float>(i), -0.3f * static_cast<float>(i)));
            g.gl.glUniform4f(g.scene.tint, 1, i == 2 ? 0.5f : 1.0f, 1, 1);
            g.triangles(36);
        }
        g.matrix(g.scene.world, Mat4::identity());
        g.gl.glUniform4f(g.scene.tint, 1, 1, 1, 1);
        g.end_scene();
    }
};
CASE(StaticBuffers, "static_buffers")
CASE(StaticBuffers, "static_buffers_reshaped", true)

struct ClientBatches : Case {  // vertices and indices in the game's memory
    void frame(Game& g) override {
        g.begin_scene();
        for (int i = 0; i < 6; i++) g.draw_batch(cells(i * 4, 4, i + g.frame));
        g.fill(cells(2, 1, 7, -5));  // glDrawArrays
        g.gl.glBindBuffer(GL_ARRAY_BUFFER, 0);
        g.layout(g.batch.data());
        g.gl.glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
        g.reuse_memory();
        g.end_scene();
    }
};
CASE(ClientBatches, "client_vertices_client_indices")

struct ClientVertsBoundIndices : Case {  // findings B1: vertices in memory, the shared indices in a buffer
    void frame(Game& g) override {
        g.begin_scene();
        for (int i = 0; i < 6; i++) {
            g.fill(cells(i * 4, 4, i + g.frame));
            g.gl.glBindBuffer(GL_ARRAY_BUFFER, 0);
            g.gl.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g.quad_ib);
            g.layout(g.batch.data());
            g.triangles(24);
            g.reuse_memory();
        }
        g.end_scene();
    }
};
CASE(ClientVertsBoundIndices, "B1_client_vertices_bound_indices")

struct ClientVertsDynamicIndices : Case {  // the same, the indices' buffer written again before each draw, each way
    GLuint ib = 0;
    void init(Game& g) override {
        const auto idx = quad_indices(8);
        ib = g.buffer(GL_ELEMENT_ARRAY_BUFFER, idx.data(), idx.size() * 2, GL_DYNAMIC_DRAW);
    }
    void frame(Game& g) override {
        g.begin_scene();
        for (int i = 0; i < 8; i++) {
            g.fill(cells(i * 2 % 8, 16, i + g.frame, -6.0f + 0.1f * static_cast<float>(i)));
            g.gl.glBindBuffer(GL_ARRAY_BUFFER, 0);
            g.gl.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ib);
            const auto idx = quad_indices(2, i + (g.frame & 1));
            if (i % 3 == 0) g.rewrite(GL_ELEMENT_ARRAY_BUFFER, idx.data(), idx.size() * 2);
            else if (i % 3 == 1) g.gl.glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, 0, static_cast<GLsizeiptr>(idx.size() * 2), idx.data());
            else {
                void* p = g.gl.glMapBufferOES(GL_ELEMENT_ARRAY_BUFFER, kWriteOnly);
                if (p != nullptr) std::memcpy(p, idx.data(), idx.size() * 2);
                g.gl.glUnmapBufferOES(GL_ELEMENT_ARRAY_BUFFER);
            }
            g.layout(g.batch.data());
            g.triangles(12);
            g.reuse_memory();
        }
        g.end_scene();
    }
};
CASE(ClientVertsDynamicIndices, "client_vertices_rewritten_indices")

struct RewrittenBuffer : Case {  // one vertex buffer written again between draws: 0 BufferData, 1 SubData, 2 mapped
    GLuint vb = 0;
    int how;
    explicit RewrittenBuffer(int h) : how(h) {}
    void init(Game& g) override { vb = g.vertices(cells(0, 6, 0)); }
    void frame(Game& g) override {
        g.begin_scene();
        g.draw_buffer(vb, 3);  // the last frame's content first
        for (int i = 0; i < 4; i++) {
            const auto v = cells(i * 6, 6, i + g.frame, -5.5f);
            g.gl.glBindBuffer(GL_ARRAY_BUFFER, vb);
            if (how == 0) g.rewrite(v);
            else if (how == 1) g.gl.glBufferSubData(GL_ARRAY_BUFFER, 2 * 4 * 24, 4 * 4 * 24, &v[8]);
            else {
                auto* p = static_cast<Vtx*>(g.gl.glMapBufferOES(GL_ARRAY_BUFFER, kWriteOnly));
                if (p != nullptr) std::copy(v.begin(), v.begin() + 16, p);
                g.gl.glUnmapBufferOES(GL_ARRAY_BUFFER);
            }
            g.draw_buffer(vb, 6);
        }
        g.end_scene();
    }
};
struct Rewritten0 : RewrittenBuffer { Rewritten0() : RewrittenBuffer(0) {} };
struct Rewritten1 : RewrittenBuffer { Rewritten1() : RewrittenBuffer(1) {} };
struct Rewritten2 : RewrittenBuffer { Rewritten2() : RewrittenBuffer(2) {} };
CASE(Rewritten0, "buffer_rewritten_data")
CASE(Rewritten1, "buffer_rewritten_subdata")
CASE(Rewritten2, "buffer_rewritten_mapped")

struct GrowingBuffer : Case {  // buffers that change size between draws: the layer's copies are made in many sizes
    GLuint vb[2] = {};
    GrowingBuffer() { frames = 6; }
    void init(Game& g) override {
        for (GLuint& b : vb) b = g.vertices(cells(0, 1, 0));
    }
    void frame(Game& g) override {
        g.begin_scene();
        for (int i = 0; i < 8; i++) {
            const GLuint b = vb[i & 1];
            const int quads = 1 + ((i * 5 + g.frame * 3) % 12);
            g.gl.glBindBuffer(GL_ARRAY_BUFFER, b);
            g.rewrite(cells(i * 3, quads, i, -6.0f + 0.1f * static_cast<float>(i)));
            g.draw_buffer(b, quads);
        }
        g.end_scene();
    }
};
CASE(GrowingBuffer, "buffer_changes_size")

struct RewrittenIndices : Case {  // an element buffer written again between draws of a static vertex buffer
    GLuint vb = 0, ib = 0;
    void init(Game& g) override {
        vb = g.vertices(cells(0, 24, 0));
        const auto idx = quad_indices(6);
        ib = g.buffer(GL_ELEMENT_ARRAY_BUFFER, idx.data(), idx.size() * 2, GL_DYNAMIC_DRAW);
    }
    void frame(Game& g) override {
        g.begin_scene();
        g.gl.glBindBuffer(GL_ARRAY_BUFFER, vb);
        g.gl.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ib);
        g.layout(nullptr);
        for (int i = 0; i < 4; i++) {
            const auto idx = quad_indices(3 + i, i * 6 - (i > 2 ? 1 : 0));
            g.rewrite(GL_ELEMENT_ARRAY_BUFFER, idx.data(), idx.size() * 2);
            g.triangles(static_cast<int>(idx.size()));
        }
        g.end_scene();
    }
};
CASE(RewrittenIndices, "indices_rewritten")

struct ConstantAttributes : Case {  // a colour given once for a whole draw (glVertexAttrib4f), kept from frame to frame
    GLuint vb = 0;
    void init(Game& g) override {
        vb = g.vertices(cells(0, 24, 8));
        g.gl.glVertexAttrib4f(2, 0.2f, 0.9f, 0.4f, 1);
    }
    void frame(Game& g) override {
        g.begin_scene();
        g.gl.glDisableVertexAttribArray(2);
        g.draw_buffer(vb, 6);  // the last frame's colour
        g.gl.glVertexAttrib4f(2, 1, 0.1f * static_cast<float>(g.frame), 0.2f, 1);
        g.draw_buffer(vb, 6, 6);
        g.gl.glVertexAttrib4f(2, 0.1f, 0.3f, 1, 1);
        g.draw_buffer(vb, 6, 12);
        g.gl.glEnableVertexAttribArray(2);
        g.draw_buffer(vb, 6, 18);
        g.end_scene();
    }
};
CASE(ConstantAttributes, "constant_attributes")

// --- deletes

struct DeleteBoundBuffer : Case {  // findings B2: the buffer bound is deleted, the next arrays come from memory
    bool outside;
    GLuint dead = 0;
    explicit DeleteBoundBuffer(bool o) : outside(o) {}
    void kill(Game& g) {
        g.arrays();
        dead = g.vertices(cells(0, 6, 3));
        const auto idx = quad_indices(6);
        const GLuint ib = g.buffer(GL_ELEMENT_ARRAY_BUFFER, idx.data(), idx.size() * 2);
        g.layout(nullptr);
        if (!outside) g.triangles(36);
        const GLuint names[2] = {dead, ib};
        g.gl.glDeleteBuffers(2, names);  // (both are bound: both are unbound by it)
    }
    void from_memory(Game& g) {  // (the game knows 0 is bound: it does not say so)
        g.fill(cells(6, 12, g.frame));
        g.batch_idx = quad_indices(12);
        g.layout(g.batch.data());
        g.gl.glDrawElements(GL_TRIANGLES, 72, GL_UNSIGNED_SHORT, g.batch_idx.data());
        g.reuse_memory();
    }
    void between(Game& g) override {
        if (outside) kill(g);
    }
    void frame(Game& g) override {
        g.begin_scene();
        if (!outside) kill(g);
        from_memory(g);
        const GLuint again = g.vertices(cells(18, 6, 5));  // a new buffer (the driver may give the name again)
        g.draw_buffer(again, 6);
        g.gl.glDeleteBuffers(1, &again);
        g.end_scene();
    }
};
struct DeleteInside : DeleteBoundBuffer { DeleteInside() : DeleteBoundBuffer(false) {} };
struct DeleteOutside : DeleteBoundBuffer { DeleteOutside() : DeleteBoundBuffer(true) {} };
CASE(DeleteInside, "B2_bound_buffer_deleted_in_frame")
CASE(DeleteOutside, "B2_bound_buffer_deleted_between")

struct DeletedTexture : Case {  // a texture deleted while bound, its name perhaps used again
    GLuint tex = 0;
    void init(Game& g) override { tex = g.texture(8, 8, color_of(1)); }
    void frame(Game& g) override {
        g.begin_scene();
        g.gl.glBindTexture(GL_TEXTURE_2D, tex);
        g.draw_batch(cells(0, 8, 8));
        g.gl.glDeleteTextures(1, &tex);
        g.draw_batch(cells(8, 2, 8));  // (nothing bound: black)
        tex = g.texture(8, 8, color_of(g.frame + 2));
        g.draw_batch(cells(12, 8, 8));
        g.end_scene();
    }
};
CASE(DeletedTexture, "bound_texture_deleted")

struct DeletedFramebuffer : Case {  // a framebuffer whose attachment changed, deleted in the same frame; a new one
    GLuint fb = 0, a = 0, b = 0;
    void init(Game& g) override {
        a = g.empty_texture(64, 64);
        b = g.empty_texture(64, 64);
        fb = g.framebuffer(a, 0);
    }
    void paint(Game& g, float r, float gr, float bl) {
        g.gl.glViewport(0, 0, 64, 64);
        g.gl.glClearColor(r, gr, bl, 1);
        g.gl.glClear(GL_COLOR_BUFFER_BIT);
    }
    void frame(Game& g) override {
        g.gl.glBindFramebuffer(GL_FRAMEBUFFER, fb);
        g.gl.glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        g.gl.glDisable(GL_SCISSOR_TEST);
        paint(g, 1, 0, 0.3f * static_cast<float>(g.frame));  // a red
        g.gl.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, b, 0);
        paint(g, 0, 1, 0);  // b green
        g.gl.glDeleteFramebuffers(1, &fb);
        g.begin_scene();
        g.gl.glBindTexture(GL_TEXTURE_2D, a);
        g.draw_batch(cells(0, 12, 8));
        g.gl.glBindTexture(GL_TEXTURE_2D, b);
        g.draw_batch(cells(12, 12, 8));
        g.end_scene();
        fb = g.framebuffer(a, 0);
    }
};
CASE(DeletedFramebuffer, "framebuffer_deleted_in_frame")

// --- textures

struct RewrittenTexture : Case {  // findings B3: a texture written again after it was drawn with
    enum { kImage, kSub, kCompressed, kCompressedSub, kCube, kMipmaps, kWays };
    int how;
    GLuint tex = 0;
    explicit RewrittenTexture(int h) : how(h) {}
    void write(Game& g, int n) {
        const Color c = color_of(n);
        if (how == kImage) g.image(GL_TEXTURE_2D, 0, 8, 8, c);
        else if (how == kSub) {
            g.gl.glTexSubImage2D(GL_TEXTURE_2D, 0, 4, 2, 8, 12, GL_RGBA, GL_UNSIGNED_BYTE, Game::texels(8, 12, c).data());
        } else if (how == kCompressed) {
            const auto d = Game::blocks(16, 16, c);
            g.gl.glCompressedTexImage2D(GL_TEXTURE_2D, 0, GL_COMPRESSED_RGB8_ETC2, 16, 16, 0, static_cast<GLsizei>(d.size()), d.data());
        } else if (how == kCompressedSub) {
            const auto d = Game::blocks(8, 12, c);
            g.gl.glCompressedTexSubImage2D(GL_TEXTURE_2D, 0, 4, 4, 8, 12, GL_COMPRESSED_RGB8_ETC2, static_cast<GLsizei>(d.size()), d.data());
        } else if (how == kCube) {
            g.image(GL_TEXTURE_CUBE_MAP_POSITIVE_X, 0, 8, 8, c);
        } else {
            g.image(GL_TEXTURE_2D, 0, 64, 64, c);
            g.gl.glGenerateMipmap(GL_TEXTURE_2D);
        }
    }
    GLenum target() const { return how == kCube ? GL_TEXTURE_CUBE_MAP : GL_TEXTURE_2D; }
    void init(Game& g) override {
        g.gl.glGenTextures(1, &tex);
        g.gl.glBindTexture(target(), tex);
        if (how == kCube) {
            for (GLenum f = 0; f < 6; f++) g.image(GL_TEXTURE_CUBE_MAP_POSITIVE_X + f, 0, 8, 8, color_of(static_cast<int>(f)));
        } else if (how == kSub) {
            g.image(GL_TEXTURE_2D, 0, 16, 16, {255, 255, 255});
        } else if (how == kCompressedSub) {
            const auto d = Game::blocks(16, 16, {255, 255, 255});
            g.gl.glCompressedTexImage2D(GL_TEXTURE_2D, 0, GL_COMPRESSED_RGB8_ETC2, 16, 16, 0, static_cast<GLsizei>(d.size()), d.data());
        } else {
            write(g, 5);
        }
        g.params(target(), how == kMipmaps ? GL_NEAREST_MIPMAP_NEAREST : GL_NEAREST);
        g.check("the texture made");
    }
    void frame(Game& g) override {
        g.begin_scene();
        const Prog& p = how == kCube ? g.cube : g.scene;
        g.use(p);
        g.camera_matrix(p);
        g.gl.glBindTexture(target(), tex);
        g.draw_batch(cells(0, 8, 8));  // the last frame's
        write(g, g.frame);
        g.draw_batch(cells(8, 8, 8));
        write(g, g.frame + 1);
        write(g, g.frame + 6);
        g.draw_batch(cells(16, 8, 8));
        g.end_scene();
    }
};
template <int K>
struct RewrittenTex : RewrittenTexture { RewrittenTex() : RewrittenTexture(K) {} };
using TexImage = RewrittenTex<RewrittenTexture::kImage>;
using TexSub = RewrittenTex<RewrittenTexture::kSub>;
using TexCompressed = RewrittenTex<RewrittenTexture::kCompressed>;
using TexCompressedSub = RewrittenTex<RewrittenTexture::kCompressedSub>;
using TexCube = RewrittenTex<RewrittenTexture::kCube>;
using TexMipmaps = RewrittenTex<RewrittenTexture::kMipmaps>;
CASE(TexImage, "B3_texture_teximage")
CASE(TexSub, "B3_texture_texsubimage")
CASE(TexCompressed, "B3_texture_compressed")
CASE(TexCompressedSub, "B3_texture_compressed_sub")
CASE(TexCube, "B3_texture_cube_face")
CASE(TexMipmaps, "B3_texture_mipmaps")

struct TextureParameters : Case {  // a texture's filter and wrap changed between draws
    GLuint tex = 0;
    void init(Game& g) override { tex = g.texture(2, 2, color_of(3)); }
    void wrapped(Game& g, int from) {
        auto v = cells(from, 8, 8);
        for (Vtx& p : v) p.u = p.u * 3 - 1;
        g.draw_batch(v);
    }
    void frame(Game& g) override {
        g.begin_scene();
        g.gl.glBindTexture(GL_TEXTURE_2D, tex);
        wrapped(g, 0);
        g.gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        g.gl.glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        wrapped(g, 8);
        g.image(GL_TEXTURE_2D, 0, 2, 2, color_of(g.frame + 4));
        wrapped(g, 16);
        g.gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        g.gl.glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        g.end_scene();
    }
};
CASE(TextureParameters, "texture_parameters")

// --- uniforms

struct KeptUniforms : Case {  // set once, kept; an array set whole, then one element, then fewer
    GLuint vb = 0;
    void extra(Game& g, int at, int n, float v) {
        std::vector<float> d(static_cast<size_t>(n) * 4);
        for (size_t i = 0; i < d.size(); i++) d[i] = v * static_cast<float>((i + static_cast<size_t>(at)) % 4) / 4;
        char name[32];
        std::snprintf(name, sizeof name, "Extra[%d]", at);
        g.gl.glUniform4fv(at == 0 ? g.scene.extra : g.gl.glGetUniformLocation(g.scene.name, name), n, d.data());
    }
    void init(Game& g) override {
        vb = g.vertices(cells(0, 24, 10));
        g.use(g.scene);
        g.gl.glUniform4f(g.scene.tint, 1, 0.8f, 0.6f, 1);
        extra(g, 0, 4, 0.2f);
    }
    void frame(Game& g) override {
        g.begin_scene();
        g.draw_buffer(vb, 6);
        extra(g, 2, 1, 0.5f);  // one element
        g.draw_buffer(vb, 6, 6);
        extra(g, 0, 2, 0.6f);  // fewer than before
        g.gl.glUniform4f(g.scene.tint, 0.5f, 1, 1, 1);
        g.draw_buffer(vb, 6, 12);
        extra(g, 0, 4, 0.1f * static_cast<float>(g.frame + 1));
        g.draw_buffer(vb, 6, 18);
        g.end_scene();
    }
};
CASE(KeptUniforms, "uniforms_kept_and_array_elements")

struct NeverSetUniform : Case {  // a uniform no one set before, set after a draw
    void frame(Game& g) override {
        if (g.frame == 0) g.scene = g.program(Game::scene_vs(), Game::scene_fs()), g.start_values(g.scene);
        g.begin_scene();
        g.draw_batch(cells(0, 12, 10));
        const float v[16] = {0.3f, 0, 0, 0, 0, 0.2f, 0, 0, 0, 0, 0.4f, 0, 0.1f, 0.1f, 0, 0};
        g.gl.glUniform4fv(g.scene.extra, 4, v);
        g.draw_batch(cells(12, 12, 10));
        g.end_scene();
    }
};
CASE(NeverSetUniform, "uniform_first_set_after_a_draw")

struct ProgramsReplaced : Case {  // a program made, drawn with and deleted in a frame; another after it
    void frame(Game& g) override {
        g.begin_scene();
        for (int i = 0; i < 2; i++) {
            Prog p = g.program(Game::scene_vs(), Game::scene_fs());
            g.start_values(p);
            g.camera_matrix(p);
            g.gl.glUniform4f(p.tint, i == 0 ? 1.0f : 0.3f, 1, 0.5f, 1);
            g.draw_batch(cells(i * 12, 12, 8));
            g.gl.glUseProgram(0);
            g.gl.glDeleteProgram(p.name);
        }
        g.end_scene();
    }
};
CASE(ProgramsReplaced, "programs_made_and_deleted")

// --- passes and state

struct TwoCameras : Case {  // the port's callback gives each camera its matrices, the second one's last
    static Mat4 second() { return camera_view(0) * turn_y(0.5f); }
    static bool is_second(const Mat4& view) { return view.at(0, 2) > 0.3f; }
    static bool source(const Camera& cam, Mat4 corr[2]);
    static Mat4 pair(bool second_one, int eye) { return second_one ? move(eye == 0 ? 0.1f : -0.2f, 0, 0) : eye_matrix(eye); }
    static bool s_same;
    void frame(Game& g) override {
        g.begin_scene();
        g.draw_batch(cells(0, 12, 0));
        for (int part = 0; part < 2; part++) {
            Mat4 vp = kProj * second();
            if (!g.layer) vp = (s_same ? Mat4::identity() : pair(true, g_truth_eye)) * vp;
            g.matrix(g.scene.vp, vp);
            g.draw_batch(cells(part == 0 ? 12 : 6, 6, 4, -8));
            if (part == 1) break;
            g.camera_matrix(g.scene);
            g.draw_batch(cells(18, 3, 9));
        }
        g.end_scene();
    }
    static int g_truth_eye;
};
bool TwoCameras::s_same = false;
int TwoCameras::g_truth_eye = 0;
bool TwoCameras::source(const Camera& cam, Mat4 corr[2]) {
    for (int e = 0; e < 2; e++) corr[e] = s_same ? Mat4::identity() : pair(is_second(cam.view), e);
    return true;
}
CASE(TwoCameras, "two_cameras", false, &TwoCameras::source)

// 0.6.4 (vr/eye_frustum.h): each eye the game's own frustum from the eye's place. The layer gets the port's matrices from
// the port's own function, made from the camera it split off the frame's view-projection (as on the headset: the
// callback, the projection's y sign found from the split view's up); the truth draws each eye with that eye's own camera,
// made directly (P T(-t) V: no matrix of the layer's in it). Walls at 1.5, 4 and 12 units; the sky drawn as the game's
// skybox is (its turn alone, xyww at the far plane): it must stay put between the eyes. A GL-like camera and one like
// TASM2's (looking along +Z, its projection turning y over). The eyes 50 units apart: up to 16 dots of parallax.
template <bool kTasm>
struct GameFrustum : Case {
    static constexpr float kHalf = 0.25f;  // an eye's offset from the camera (the game's units, along its x)
    Prog sky;
    std::vector<Vtx> walls[3], sky_cells;
    static Mat4 proj() {
        if (!kTasm) return kProj;
        const float n = 0.5f, f = 200.0f;
        Mat4 p{};
        p.at(0, 0) = 1 / 1.6f;
        p.at(1, 1) = -1 / 0.9f;
        p.at(2, 2) = (f + n) / (f - n);
        p.at(2, 3) = -2 * f * n / (f - n);
        p.at(3, 2) = 1;
        return p;
    }
    static Mat4 view(int frame, int eye) {  // eye -1: the camera itself
        Mat4 v = camera_view(frame);
        if (kTasm) {  // its view looks along +Z
            for (int c = 0; c < 4; c++) v.at(2, c) = -v.at(2, c);
        }
        return eye < 0 ? v : move(eye == 0 ? kHalf : -kHalf, 0, 0) * v;
    }
    static Mat4 turn_only(Mat4 v) {
        v.at(0, 3) = v.at(1, 3) = v.at(2, 3) = 0;
        return v;
    }
    static bool source(const Camera& cam, Mat4 corr[2]) {
        // the projection's y sign as learn_projection_y finds it: the split view's up against the camera's (the world's y:
        // the camera turns about y alone)
        const float proj_y = cam.view.at(1, 1) > 0 ? 1.0f : -1.0f;
        for (int e = 0; e < 2; e++) {
            const float off[3] = {e == 0 ? -kHalf : kHalf, 0, 0};  // (metres in the port; here 1 unit a metre)
            corr[e] = Mat4::identity();
            if (!TwoCameras::s_same && !game_frustum_correction(cam.projection, cam.forward, proj_y, off, 1.0f, corr[e])) {
                return false;
            }
        }
        return true;
    }
    void init(Game& g) override {
        sky = g.program(Game::head() + "attribute vec3 position; attribute vec2 texcoord; attribute vec4 color;\n"
                                       "uniform mat4 WorldViewProjectionMatrix;\n"
                                       "void main() { vec4 p = WorldViewProjectionMatrix * vec4(position, 1.0);\n"
                                       "  gl_Position = p.xyww; gl_Position.z *= 0.99999; v_uv = texcoord; v_col = color; }\n",
                        Game::scene_fs());
        g.start_values(sky);
        walls[0] = cells(0, 24, 0, -12.0f);
        walls[1] = cells(3, 14, 4, -4.0f);
        walls[2] = cells(8, 6, 9, -1.5f);
        sky_cells = cells(0, 24, 2, -1.0f);
    }
    void frame(Game& g) override {
        const int eye = g.layer || TwoCameras::s_same ? -1 : TwoCameras::g_truth_eye;
        g.begin_scene();
        g.matrix(g.scene.vp, proj() * view(g.frame, eye));
        for (const auto& w : walls) g.draw_batch(w);
        g.use(sky);
        g.matrix(sky.vp, proj() * turn_only(view(g.frame, -1)));  // (the eye's turn is the camera's: the same sky)
        g.draw_batch(sky_cells);
        g.use(g.scene);
        g.end_scene();
    }
};
struct GameFrustumGl : GameFrustum<false> {};
struct GameFrustumTasm : GameFrustum<true> {};
CASE(GameFrustumGl, "game_frustum_eyes_gl", false, &GameFrustumGl::source)
CASE(GameFrustumTasm, "game_frustum_eyes_tasm2", false, &GameFrustumTasm::source)
CASE(GameFrustumTasm, "game_frustum_eyes_tasm2_reshaped", true, &GameFrustumTasm::source)

struct ShadowMap : Case {  // a light's pass (drawn once for both eyes), read by the scene
    GLuint tex = 0, depth = 0, fb = 0, vb = 0;
    void init(Game& g) override {
        tex = g.empty_texture(128, 128);
        depth = g.empty_texture(128, 128, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT);
        fb = g.framebuffer(tex, depth);
        vb = g.vertices(cells(0, 24, 8));
    }
    void frame(Game& g) override {
        g.gl.glBindFramebuffer(GL_FRAMEBUFFER, fb);
        g.gl.glViewport(0, 0, 128, 128);
        g.gl.glEnable(GL_DEPTH_TEST);
        g.gl.glDepthMask(GL_TRUE);
        g.gl.glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        g.gl.glClearColor(1, 1, 1, 1);
        g.gl.glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        g.use(g.light);
        g.arrays();
        for (int i = 0; i < 6; i++) {
            Mat4 m = Mat4::identity();
            m.at(0, 0) = 0.12f;
            m.at(1, 1) = 0.2f;
            m.at(2, 2) = 0.1f;
            m.at(0, 3) = 0.1f * static_cast<float>(g.frame);
            g.matrix(g.light.vp, m);
            g.draw_buffer(vb, 1, i * 4 + 1);
        }
        g.begin_scene();
        g.use(g.shade);
        g.camera_matrix(g.shade);
        g.gl.glBindTexture(GL_TEXTURE_2D, tex);
        g.draw_buffer(vb, 24);
        g.end_scene();
    }
};
CASE(ShadowMap, "shadow_map")
CASE(ShadowMap, "shadow_map_reshaped", true)

struct States : Case {  // blending, depth, stencil, culling, masks, scissor, viewport: changed in the frame, some left so
    GLuint vb = 0;
    void init(Game& g) override { vb = g.vertices(cells(0, 24, 0)); }
    void frame(Game& g) override {
        g.gl.glEnable(GL_CULL_FACE);  // (the last frame left GL_FRONT)
        g.gl.glBindFramebuffer(GL_FRAMEBUFFER, g.scene_fb);
        g.gl.glEnable(GL_SCISSOR_TEST);
        g.gl.glScissor(g.w / 4, g.h / 4, g.w / 2, g.h / 2);
        g.gl.glClearColor(0.9f, 0.2f, 0.2f, 1);
        g.gl.glClear(GL_COLOR_BUFFER_BIT);
        g.begin_scene();
        g.gl.glCullFace(GL_BACK);
        g.draw_buffer(vb, 3);
        g.gl.glCullFace(GL_FRONT);
        g.draw_buffer(vb, 3, 3);
        g.gl.glFrontFace(GL_CW);
        g.draw_buffer(vb, 3, 6);
        g.gl.glFrontFace(GL_CCW);
        g.gl.glDisable(GL_CULL_FACE);
        g.gl.glEnable(GL_BLEND);
        g.gl.glBlendFunc(GL_ONE, GL_ONE);
        g.draw_buffer(vb, 3, 9);
        g.gl.glBlendColor(0.3f, 0.3f, 0.3f, 0.3f);
        g.gl.glBlendFuncSeparate(GL_CONSTANT_COLOR, GL_ONE, GL_ONE, GL_ZERO);
        g.gl.glDepthFunc(GL_LEQUAL);
        g.draw_buffer(vb, 3, 9);
        g.gl.glDisable(GL_BLEND);
        g.gl.glColorMask(GL_TRUE, GL_FALSE, GL_TRUE, GL_FALSE);
        g.draw_buffer(vb, 3, 12);
        g.gl.glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        g.gl.glDepthMask(GL_FALSE);
        g.draw_buffer(vb, 3, 15);
        g.gl.glEnable(GL_SCISSOR_TEST);
        g.gl.glScissor(g.w / 2, g.h * 3 / 4, g.w / 4, g.h / 4);
        g.draw_quad(22, color_of(8), -5);
        g.gl.glViewport(0, g.h / 2, g.w / 2, g.h / 2);
        g.gl.glScissor(0, g.h / 2, g.w / 2, g.h / 2);
        g.draw_buffer(vb, 3, 18);
        g.end_scene();
        g.gl.glEnable(GL_BLEND);  // left for the next frame, as the rest
        g.gl.glCullFace(GL_FRONT);
        g.gl.glDepthFunc(GL_GREATER);
    }
};
CASE(States, "states")
CASE(States, "states_reshaped", true)

struct Interface : Case {  // the interface between and after the scene's draws on the screen itself
    void frame(Game& g) override {
        g.begin_scene();
        g.draw_batch(cells(0, 24, g.frame));
        g.end_scene();
        g.draw_ui(10, 10, 60, color_of(3), 255);
        g.draw_ui(50, 40, 60, color_of(5), 120);
        g.use(g.scene);  // a 3D thing over it, with the interface's blending left on
        g.camera_matrix(g.scene);
        auto v = cells(8, 2, 1, -5);
        for (Vtx& p : v) p.a = 128;
        g.draw_batch(v);
        g.draw_ui(200, 100, 50, color_of(6), 200, false);
    }
};
CASE(Interface, "interface")

struct InterfaceSheets : Case {  // the red of a hit over the whole screen: not on the HUD; icons in its corners: yes
    GLuint vb = 0;
    static std::vector<Vtx> box(float x, float y, float w, float h, Color c, std::uint8_t a) {
        return {{x, y, 0, 0, 0, c, a}, {x + w, y, 0, 1, 0, c, a}, {x + w, y + h, 0, 1, 1, c, a}, {x, y + h, 0, 0, 1, c, a}};
    }
    void init(Game& g) override { vb = g.vertices(box(-4, -4, kW + 8, kH + 8, {0, 0, 0}, 90)); }
    void frame(Game& g) override {
        g.begin_scene();
        g.draw_batch(cells(0, 24, g.frame));
        g.end_scene();
        g.draw_ui(box(0, 0, kW, kH, {255, 0, 0}, 100), true, 0, false);
        auto corners = box(0, 0, 30, 30, color_of(1), 200);
        const auto more = box(kW - 30, kH - 30, 30, 30, color_of(2), 200);
        corners.insert(corners.end(), more.begin(), more.end());
        g.draw_ui(corners, true);
        g.draw_ui(box(0, 0, kW, 40, color_of(4), 80), true);  // a bar
        g.draw_ui(box(-4, -4, kW + 8, kH + 8, {0, 0, 0}, 90), true, vb, false);  // a dimming, from a buffer
    }
};
CASE(InterfaceSheets, "interface_sheets")

struct Passes : Case {  // the scene to a texture, taken as a picture, anti-aliased, its attachments swapped
    GLuint grab = 0, half = 0, half_fb = 0, ms_fb = 0, ms_color = 0, ms_depth = 0, other = 0;
    void init(Game& g) override {
        grab = g.empty_texture(g.w, g.h);
        half = g.empty_texture(g.w / 2, g.h / 2);
        half_fb = g.framebuffer(half, 0);
        other = g.empty_texture(g.w, g.h);
        g.gl.glGenFramebuffers(1, &ms_fb);
        g.gl.glBindFramebuffer(GL_FRAMEBUFFER, ms_fb);
        g.gl.glGenRenderbuffers(1, &ms_color);
        g.gl.glBindRenderbuffer(GL_RENDERBUFFER, ms_color);
        g.gl.glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, g.w, g.h);
        g.gl.glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, ms_color);
        g.gl.glGenRenderbuffers(1, &ms_depth);
        g.gl.glBindRenderbuffer(GL_RENDERBUFFER, ms_depth);
        g.gl.glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, g.w, g.h);
        g.gl.glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, ms_depth);
    }
    void frame(Game& g) override {
        g.begin_scene();
        g.draw_batch(cells(0, 18, g.frame));
        g.gl.glBindTexture(GL_TEXTURE_2D, grab);  // the picture so far
        g.gl.glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, g.w, g.h);
        g.draw_batch(cells(18, 2, 8, -5));
        g.gl.glBindFramebuffer(GL_FRAMEBUFFER, half_fb);
        g.gl.glViewport(0, 0, g.w / 2, g.h / 2);
        g.full_screen(g.scene_tex, 1, 0.7f, 0.7f);
        g.gl.glBindFramebuffer(GL_FRAMEBUFFER, g.scene_fb);  // the same framebuffer, another picture
        g.gl.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, other, 0);
        g.gl.glViewport(0, 0, g.w, g.h);
        g.full_screen(grab, 0.5f, 0.5f, 1);
        g.gl.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g.scene_tex, 0);
        // RedMemories' way: the scene in renderbuffers, resolved into the game's framebuffer
        g.gl.glBindFramebuffer(GL_FRAMEBUFFER, ms_fb);
        g.gl.glViewport(0, 0, g.w, g.h);
        g.full_screen(other);
        g.use(g.scene);
        g.gl.glEnable(GL_DEPTH_TEST);
        g.gl.glClear(GL_DEPTH_BUFFER_BIT);
        g.gl.glBindTexture(GL_TEXTURE_2D, half);
        g.draw_batch(cells(20, 4, 8, -4));
        g.gl.glBindFramebuffer(GL_READ_FRAMEBUFFER, ms_fb);
        g.gl.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g.scene_fb);
        g.gl.glBlitFramebuffer(0, 0, g.w, g.h, 0, 0, g.w, g.h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        g.end_scene();
    }
};
CASE(Passes, "passes")
// (its half-size texture keeps the game's shape in the layer, has the eye's in the truth: more dots at its edges)
CASE(Passes, "passes_reshaped", true, nullptr, 800)

// --- everything at once, at random: the same numbers in all three runs

struct Random : Case {
    struct Vb { GLuint name; int quads; };
    Rng r{1};
    std::vector<Vb> vb;
    std::vector<GLuint> ib, tex;
    std::vector<int> tex_w;
    int unit0 = 0;
    explicit Random(std::uint32_t seed) : r(seed) { frames = 5; }
    std::vector<Vtx> geometry(int quads) {
        std::vector<Vtx> v(static_cast<size_t>(quads) * 4);
        for (int i = 0; i < quads; i++) cell_quad(&v[static_cast<size_t>(i) * 4], r.below(24), color_of(r.below(12)), r.between(-7, -5));
        return v;
    }
    std::vector<std::uint16_t> indices() {
        std::vector<std::uint16_t> d;
        for (int i = 0; i < 6; i++) {
            const auto q = quad_indices(1, r.below(8));
            d.insert(d.end(), q.begin(), q.end());
        }
        return d;
    }
    void init(Game& g) override {
        for (int i = 0; i < 4; i++) vb.push_back({g.vertices(geometry(8)), 8});
        for (int i = 0; i < 3; i++) {
            const auto d = indices();
            ib.push_back(g.buffer(GL_ELEMENT_ARRAY_BUFFER, d.data(), d.size() * 2));
        }
        for (int i = 0; i < 5; i++) {
            tex.push_back(g.texture(8, 8, color_of(i)));
            tex_w.push_back(8);
        }
    }
    void draw(Game& g) {
        const int way = r.below(5);
        const auto b = static_cast<size_t>(r.below(4));
        const auto e = static_cast<size_t>(r.below(3));
        const int first = r.below(4), count = 1 + r.below(2);
        g.gl.glBindTexture(GL_TEXTURE_2D, tex[static_cast<size_t>(r.below(5))]);
        if (way == 0) return g.draw_batch(geometry(1 + r.below(3)));
        if (way == 1) g.fill(geometry(8));
        g.gl.glBindBuffer(GL_ARRAY_BUFFER, way == 1 ? 0 : vb[b].name);
        g.layout(way == 1 ? g.batch.data() : nullptr);
        if (way == 2) {
            g.batch_idx = quad_indices(count, first);
            g.gl.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
            g.gl.glDrawElements(GL_TRIANGLES, count * 6, GL_UNSIGNED_SHORT, g.batch_idx.data());
        } else if (way == 3) {
            g.gl.glDrawArrays(GL_TRIANGLE_FAN, first * 4, 4);
        } else {
            g.gl.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ib[e]);
            g.triangles(count * 6, static_cast<size_t>(first) * 12);
        }
        if (way != 3) g.reuse_memory();
    }
    void write_buffer(Game& g) {
        Vb& b = vb[static_cast<size_t>(r.below(4))];
        const int way = r.below(5);
        g.gl.glBindBuffer(GL_ARRAY_BUFFER, b.name);
        if (way == 0) {
            b.quads = 8 + r.below(20);
            g.rewrite(geometry(b.quads));
        } else if (way == 1) {
            const auto v = geometry(2);
            g.gl.glBufferSubData(GL_ARRAY_BUFFER, r.below(6) * 96, 192, v.data());
        } else if (way == 2) {
            const auto v = geometry(4);
            if (void* p = g.gl.glMapBufferOES(GL_ARRAY_BUFFER, kWriteOnly)) std::memcpy(p, v.data(), v.size() * sizeof(Vtx));
            g.gl.glUnmapBufferOES(GL_ARRAY_BUFFER);
        } else if (way == 3) {
            const auto d = indices();
            g.gl.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ib[static_cast<size_t>(r.below(3))]);
            if (r.one_in(2)) g.rewrite(GL_ELEMENT_ARRAY_BUFFER, d.data(), d.size() * 2);
            else g.gl.glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, 12, 24, d.data());
        } else {
            const bool still_bound = r.one_in(2);
            if (!still_bound) g.gl.glBindBuffer(GL_ARRAY_BUFFER, vb[0].name == b.name ? vb[1].name : vb[0].name);
            g.gl.glDeleteBuffers(1, &b.name);
            if (still_bound) {  // (0 is bound now, the game knows)
                g.fill(geometry(2));
                g.batch_idx = quad_indices(2);
                g.layout(g.batch.data());
                g.gl.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
                g.gl.glDrawElements(GL_TRIANGLES, 12, GL_UNSIGNED_SHORT, g.batch_idx.data());
                g.reuse_memory();
            }
            b = {g.vertices(geometry(8)), 8};
        }
    }
    void write_texture(Game& g) {
        const auto t = static_cast<size_t>(r.below(5));
        const Color c = color_of(r.below(12));
        g.gl.glBindTexture(GL_TEXTURE_2D, tex[t]);
        const int way = r.below(5);
        if (way == 0) {
            tex_w[t] = 4 << r.below(3);
            g.image(GL_TEXTURE_2D, 0, tex_w[t], tex_w[t], c);
        } else if (way == 1 && tex_w[t] > 0) {
            g.gl.glTexSubImage2D(GL_TEXTURE_2D, 0, 1, 0, 3, 4, GL_RGBA, GL_UNSIGNED_BYTE, Game::texels(3, 4, c).data());
        } else if (way == 2) {
            tex_w[t] = 0;  // (a compressed one)
            const auto d = Game::blocks(16, 16, c);
            g.gl.glCompressedTexImage2D(GL_TEXTURE_2D, 0, GL_COMPRESSED_RGB8_ETC2, 16, 16, 0, static_cast<GLsizei>(d.size()), d.data());
        } else if (way == 3) {
            g.gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, r.one_in(2) ? GL_LINEAR : GL_NEAREST);
        } else {
            g.gl.glDeleteTextures(1, &tex[t]);
            tex[t] = g.texture(8, 8, c);
            tex_w[t] = 8;
        }
    }
    void state(Game& g) {
        switch (r.below(9)) {
            case 0: r.one_in(2) ? g.gl.glEnable(GL_BLEND) : g.gl.glDisable(GL_BLEND); break;
            case 1: g.gl.glBlendFunc(GL_ONE, r.one_in(2) ? GL_ONE : GL_ZERO); break;
            case 2: g.gl.glDepthFunc(r.one_in(2) ? GL_LESS : GL_ALWAYS); break;
            case 3: g.gl.glDepthMask(r.one_in(3) ? GL_FALSE : GL_TRUE); break;
            case 4: g.gl.glColorMask(GL_TRUE, r.one_in(3) ? GL_FALSE : GL_TRUE, GL_TRUE, GL_TRUE); break;
            case 5: g.gl.glUniform4f(g.scene.tint, r.unit(), r.unit(), r.unit(), 1); break;
            case 6: {
                const float v[8] = {r.unit() * 0.3f, 0, 0, 0, 0, r.unit() * 0.3f, 0, 0};
                g.gl.glUniform4fv(g.scene.extra, 1 + r.below(2), v);
                break;
            }
            case 7: g.matrix(g.scene.world, move(r.between(-1, 1), r.between(-1, 1), r.between(-0.3f, 0.3f))); break;
            default:
                r.one_in(2) ? g.gl.glDisableVertexAttribArray(2) : g.gl.glEnableVertexAttribArray(2);
                g.gl.glVertexAttrib4f(2, r.unit(), r.unit(), r.unit(), 1);
                break;
        }
    }
    void frame(Game& g) override {
        g.begin_scene();
        for (int i = 0; i < 60; i++) {
            const int what = r.below(10);
            if (what < 5) draw(g);
            else if (what < 7) write_buffer(g);
            else if (what < 8) write_texture(g);
            else state(g);
        }
        g.gl.glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        g.end_scene();
    }
};

// ---------------------------------------------------------------------------------------------------------------------
// Running

EGLDisplay g_dpy = EGL_NO_DISPLAY;
EGLConfig g_cfg = nullptr;

struct Picture {
    int w = 0, h = 0;
    std::vector<std::uint8_t> rgba;
};
struct Shots {
    std::vector<Picture> eye[2], hud;
};

Picture read(GLuint fb, int w, int h) {
    Picture p;
    p.w = w;
    p.h = h;
    p.rgba.resize(static_cast<size_t>(w * h) * 4);
    ::glBindFramebuffer(GL_FRAMEBUFFER, fb);
    ::glPixelStorei(GL_PACK_ALIGNMENT, 1);
    ::glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, p.rgba.data());
    return p;
}

void GL_APIENTRY driver_says(GLenum, GLenum type, GLuint, GLenum, GLsizei, const GLchar* text, const void*) {
    if (type == GL_DEBUG_TYPE_ERROR) std::printf("      driver: %s\n", text);
}

struct Run {
    EGLSurface surface = EGL_NO_SURFACE;
    EGLContext ctx = EGL_NO_CONTEXT;
    bool open() {
        const EGLint pb[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
        surface = eglCreatePbufferSurface(g_dpy, g_cfg, pb);
        for (const int minor : {2, 1}) {
            const EGLint attr[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, minor, EGL_NONE};
            ctx = eglCreateContext(g_dpy, g_cfg, EGL_NO_CONTEXT, attr);
            if (ctx != EGL_NO_CONTEXT) break;
        }
        if (ctx == EGL_NO_CONTEXT || eglMakeCurrent(g_dpy, surface, surface, ctx) != EGL_TRUE) return false;
        const auto say = reinterpret_cast<PFNGLDEBUGMESSAGECALLBACKPROC>(eglGetProcAddress("glDebugMessageCallbackKHR"));
        if (g_say && say != nullptr) {
            say(&driver_says, nullptr);
            ::glEnable(GL_DEBUG_OUTPUT);
            ::glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
        }
        return true;
    }
    ~Run() {
        eglMakeCurrent(g_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (ctx != EGL_NO_CONTEXT) eglDestroyContext(g_dpy, ctx);
        if (surface != EGL_NO_SURFACE) eglDestroySurface(g_dpy, surface);
    }
};

// The port's own GL work between frames (swapchain copies, the headset's layers): it leaves the context in any state.
void port_work() {
    ::glBindFramebuffer(GL_FRAMEBUFFER, 0);
    ::glViewport(0, 0, 3, 3);
    ::glEnable(GL_SCISSOR_TEST);
    ::glScissor(1, 1, 1, 1);
    ::glDisable(GL_DEPTH_TEST);
    ::glDepthMask(GL_FALSE);
    ::glColorMask(GL_FALSE, GL_TRUE, GL_FALSE, GL_TRUE);
    ::glEnable(GL_CULL_FACE);
    ::glCullFace(GL_FRONT_AND_BACK);
    ::glUseProgram(0);
    for (GLenum u = 0; u < 2; u++) {
        ::glActiveTexture(GL_TEXTURE0 + u);
        ::glBindTexture(GL_TEXTURE_2D, 0);
    }
    ::glBindBuffer(GL_ARRAY_BUFFER, 0);
    ::glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    for (GLuint i = 0; i < 3; i++) {
        ::glDisableVertexAttribArray(i);
        ::glVertexAttrib4f(i, 9, 9, 9, 9);
    }
}

bool run_layer(const Entry& e, std::unique_ptr<Case> c, const Mat4 corr[2], Shots& out, std::string& error) {
    Run run;
    if (!run.open()) {
        error = "no GL context";
        return false;
    }
    set_game_size(kW, kH);
    g_scaled_tex.clear();  // (a new context's: the size may be another)
    set_scene_size(e.reshaped ? kSW : 0, e.reshaped ? kSH : 0);
    set_share_passes(true);
    set_corr_source(e.source);
    Game g;
    g.layer = true;
    enter_gl_thread();
    g.init();
    c->init(g);
    for (g.frame = 0; g.frame < c->frames; g.frame++) {
        enter_gl_thread();
        c->between(g);
        begin_frame(Mode::kStereo, corr[0], corr[1]);
        c->frame(g);
        g.check("the layer's frame");
        const FrameResult r = end_frame();
        if (!r.replayed && error.empty()) error = "the right eye was not drawn";
        if (r.replay_errors != 0 && error.empty()) error = "GL errors in the replay";
        for (int k = 0; k < 2; k++) {
            const Target t = static_cast<Target>(k);
            out.eye[k].push_back(read(target_framebuffer(t), target_width(t), target_height(t)));
        }
        out.hud.push_back(read(target_framebuffer(kHud), kW, kH));
        port_work();
        restore_game_state();
        g.check("after the frame");
    }
    if (error.empty()) error = g.error;
    return error.empty();
}

bool run_truth(const Entry& e, std::unique_ptr<Case> c, int eye, const Mat4& corr, Shots& out, std::string& error) {
    Run run;
    if (!run.open()) {
        error = "no GL context";
        return false;
    }
    Game g;
    g_truth = &g;
    TwoCameras::g_truth_eye = eye;
    g.w = e.reshaped ? kSW : kW;  // (the eye's own shape: this game is told of it, the real one is not)
    g.h = e.reshaped ? kSH : kH;
    g.corr = corr;
    g.init();
    c->init(g);
    for (g.frame = 0; g.frame < c->frames; g.frame++) {
        c->between(g);
        // the HUD's picture starts each frame empty (its colour alone: the state the game left stays)
        GLint fb = 0;
        ::glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fb);
        ::glBindFramebuffer(GL_FRAMEBUFFER, g.hud);
        const GLboolean scissor = ::glIsEnabled(GL_SCISSOR_TEST);
        GLboolean mask[4];
        ::glGetBooleanv(GL_COLOR_WRITEMASK, mask);
        ::glDisable(GL_SCISSOR_TEST);
        ::glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        const float none[4] = {0, 0, 0, 0};
        ::glClearBufferfv(GL_COLOR, 0, none);
        ::glColorMask(mask[0], mask[1], mask[2], mask[3]);
        if (scissor) ::glEnable(GL_SCISSOR_TEST);
        ::glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(fb));
        c->frame(g);
        g.check("the plain frame");
        ::glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fb);
        out.eye[eye].push_back(read(g.screen, g.w, g.h));
        if (eye == 0) out.hud.push_back(read(g.hud, g.w, g.h));
        ::glPixelStorei(GL_PACK_ALIGNMENT, 4);
        ::glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(fb));
    }
    if (!g.error.empty()) error = "the fake game itself is wrong: " + g.error;
    return g.error.empty();
}

// Dots that differ by more than `least`.
int differ(const Picture& a, const Picture& b, int least) {
    if (a.w != b.w || a.h != b.h) return a.w * a.h;
    int n = 0;
    for (size_t i = 0; i < a.rgba.size(); i += 4) {
        int most = 0;
        for (size_t k = 0; k < 3; k++) most = std::max(most, std::abs(a.rgba[i + k] - b.rgba[i + k]));
        if (most > least) n++;
    }
    return n;
}

std::string g_out;
void save(const std::string& name, const Picture& a, const Picture& b) {  // the layer's, the truth's, side by side
    if (g_out.empty() || a.h != b.h) return;
    FILE* f = std::fopen((g_out + "/" + name + ".ppm").c_str(), "wb");
    if (f == nullptr) return;
    std::fprintf(f, "P6\n%d %d\n255\n", a.w + b.w, a.h);
    for (int y = a.h - 1; y >= 0; y--) {
        for (const Picture* p : {&a, &b}) {
            for (int x = 0; x < p->w; x++) std::fwrite(&p->rgba[static_cast<size_t>(y * p->w + x) * 4], 1, 3, f);
        }
    }
    std::fclose(f);
}

int g_most_allowed = 0;       // seen in a case that held

bool run_case(const Entry& e, const std::string& name, const std::function<std::unique_ptr<Case>()>& make) {
    bool good = true;
    for (const bool same : {true, false}) {
        const Mat4 corr[2] = {same ? Mat4::identity() : eye_matrix(0), same ? Mat4::identity() : eye_matrix(1)};
        TwoCameras::s_same = same;
        Shots mine, truth;
        std::string text;
        g_layer_warnings.clear();
        bool ok = run_layer(e, make(), corr, mine, text);
        std::string error;
        if (!run_truth(e, make(), 0, corr[0], truth, error) || !run_truth(e, make(), 1, corr[1], truth, error)) {
            text = error;
            ok = false;
        }
        const auto compare = [&](const char* what, const std::vector<Picture>& a, const std::vector<Picture>& b, int least, int allowed) {
            for (size_t f = 0; f < a.size() && f < b.size(); f++) {
                const int n = differ(a[f], b[f], least);
                if (n <= allowed) {
                    if (allowed == kAllowed) g_most_allowed = std::max(g_most_allowed, n);
                    continue;
                }
                char t[200];
                std::snprintf(t, sizeof t, "%s%s, frame %d: %.1f%% of the picture differs", text.empty() ? "" : "; ", what,
                              static_cast<int>(f), 100.0 * n / (a[f].w * a[f].h));
                text += t;
                ok = false;
                save(name + (same ? "_same_" : "_eyes_") + (what[0] == 't' ? "twins" : what) + std::to_string(f), a[f], b[f]);
                break;
            }
        };
        compare("LEFT", mine.eye[0], truth.eye[0], 10, e.allowed);
        compare("RIGHT", mine.eye[1], truth.eye[1], 10, e.allowed);
        if (same) compare("the two eyes", mine.eye[1], mine.eye[0], 0, 0);
        if (!e.reshaped) compare("HUD", mine.hud, truth.hud, 10, kAllowed);
        if (!ok) {
            good = false;
            std::printf("FAIL  %-36s %s: %s\n", name.c_str(), same ? "(one view) " : "(two views)", text.c_str());
            if (!g_layer_warnings.empty()) std::printf("%.400s", g_layer_warnings.c_str());
        }
    }
    if (good) std::printf("ok    %s\n", name.c_str());
    std::fflush(stdout);
    return good;
}

bool open_display(bool d3d11) {
    // (EGL_ANGLE_platform_angle's values)
    constexpr EGLint kPlatform = 0x3202, kType = 0x3203, kVulkan = 0x3450, kD3D11 = 0x3208, kDevice = 0x3209, kSwift = 0x3487;
    // (with every extension it has: the headset's driver is ES 3.2)
    const auto get_more = reinterpret_cast<PFNEGLGETPLATFORMDISPLAYPROC>(eglGetProcAddress("eglGetPlatformDisplay"));
    static const char* const more[] = {"exposeNonConformantExtensionsAndVersions", "exposeES32ForTesting", nullptr};
    constexpr EGLAttrib kFeatures = 0x3466;  // EGL_FEATURE_OVERRIDES_ENABLED_ANGLE
    const EGLAttrib swift[] = {kType, kVulkan, kDevice, kSwift, kFeatures, reinterpret_cast<EGLAttrib>(more), EGL_NONE};
    const EGLAttrib direct[] = {kType, kD3D11, kFeatures, reinterpret_cast<EGLAttrib>(more), EGL_NONE};
    if (get_more == nullptr) return false;
    g_dpy = get_more(static_cast<EGLenum>(kPlatform), nullptr, d3d11 ? direct : swift);
    EGLint major = 0, minor = 0;
    if (g_dpy == EGL_NO_DISPLAY || !eglInitialize(g_dpy, &major, &minor)) return false;
    eglBindAPI(EGL_OPENGL_ES_API);
    const EGLint want[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RED_SIZE, 8, EGL_NONE};
    EGLint n = 0;
    return eglChooseConfig(g_dpy, want, &g_cfg, 1, &n) == EGL_TRUE && n > 0;
}

int test_main(int argc, char** argv) {
    bool d3d11 = false, list = false;
    int seeds = 12;
    std::vector<std::string> only;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "--list") list = true;
        else if (a == "--say") g_say = true;
        else if (a == "--gl" && i + 1 < argc) d3d11 = std::string(argv[++i]) == "d3d11";
        else if (a == "--out" && i + 1 < argc) g_out = argv[++i];
        else if (a == "--seeds" && i + 1 < argc) seeds = std::atoi(argv[++i]);
        else only.push_back(a);
    }
    if (!open_display(d3d11)) {
        std::printf("gl_stereo_test: ANGLE gives no display (EGL 0x%x)\n", eglGetError());
        return 2;
    }
    {
        Run run;
        if (!run.open()) {
            std::printf("gl_stereo_test: ANGLE gives no GLES 3.1 context (EGL 0x%x)\n", eglGetError());
            return 2;
        }
        std::printf("on %s, %s\n", reinterpret_cast<const char*>(glGetString(GL_VERSION)),
                    reinterpret_cast<const char*>(glGetString(GL_RENDERER)));
        install(LoadedLib{});
    }
    int run = 0, bad = 0;
    const auto one = [&](const Entry& e, const std::string& name, const std::function<std::unique_ptr<Case>()>& make) {
        bool wanted = only.empty();
        for (const std::string& o : only) wanted = wanted || name.find(o) != std::string::npos;
        if (!wanted) return;
        if (list) {
            std::printf("%s\n", name.c_str());
            return;
        }
        run++;
        if (!run_case(e, name, make)) bad++;
    };
    for (const Entry& e : cases()) one(e, e.name, e.make);
    for (int s = 1; s <= seeds; s++) {
        const Entry e{"random", nullptr, s % 4 == 0, nullptr, kAllowed};
        one(e, "random_" + std::to_string(s), [s] { return std::make_unique<Random>(static_cast<std::uint32_t>(s)); });
    }
    if (list) return 0;
    std::printf("gl_stereo_test: %d cases, %d FAILED (dots at edges that differ where all is well: at most %d)\n", run, bad,
                g_most_allowed);
    return bad == 0 && run > 0 ? 0 : 1;
}

}  // namespace
}  // namespace tvr::glx

int main(int argc, char** argv) { return tvr::glx::test_main(argc, argv); }
