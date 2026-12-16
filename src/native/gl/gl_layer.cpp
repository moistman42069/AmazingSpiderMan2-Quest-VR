// SPDX-License-Identifier: GPL-3.0-or-later
// TASM2 Quest VR: the GL layer (gl_layer.h says what it does).
//
// The right eye is drawn by replaying the left eye's commands. For the replay to draw what the live run drew, it starts
// from the GL state the frame started from, which the layer keeps itself (a shadow of every setting the game makes):
//  - context state (enables, blending, depth, stencil, bindings, vertex attributes): put back before the replay;
//  - uniform values: a program's values at the frame's start are kept the first time the frame sets one, put back;
//  - framebuffer attachments the frame changes: put back;
//  - buffers written after a draw of the frame used them: their content first copied to a buffer of the layer's, which
//    the replay's draws before the write use instead (copy-on-write);
//  - textures written after a draw of the frame used them: the same; their parameters at the frame's start: put back;
//  - vertex arrays and indices in the game's memory (client arrays): copied at each draw;
//  - objects the frame deletes: deleted after the replay.
// Texture uploads and buffer writes are not replayed: their objects already hold what the frame put in them.
// tests/gl_stereo_test.cpp checks all of it on a real GL driver: both eyes' pictures against plain GL's.

#include "gl/gl_layer.h"

#include <EGL/egl.h>
#include <GLES3/gl32.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "core/crash.h"
#include "core/log.h"
#include "gl/scene_size.h"
#include "gl/skin_ik.h"

namespace tvr::glx {
namespace {

// ---------------------------------------------------------------------------------------------------------------
// Constants of extensions (gl2ext.h's values, written out so that header is not needed beside gl32.h)
constexpr GLenum kTexture3D = 0x806F;
constexpr GLenum kTextureBinding3D = 0x806A;
constexpr GLenum kNumProgramBinaryFormats = 0x87FE;
constexpr GLenum kProgramBinaryFormats = 0x87FF;
constexpr GLenum kProgramBinaryLength = 0x8741;
constexpr GLenum kWriteOnly = 0x88B9;

// ---------------------------------------------------------------------------------------------------------------
// Shadow state

struct AttribState {
    bool enabled = false;
    GLint size = 4;
    GLenum type = GL_FLOAT;
    GLboolean normalized = GL_FALSE;
    GLsizei stride = 0;
    const void* pointer = nullptr;
    GLuint buffer = 0;
    float generic[4] = {0, 0, 0, 1};
};

struct StencilFace {
    GLenum func = GL_ALWAYS;
    GLint ref = 0;
    GLuint mask = 0xFFFFFFFFu;
    GLuint writemask = 0xFFFFFFFFu;
    GLenum sfail = GL_KEEP, dpfail = GL_KEEP, dppass = GL_KEEP;
};

constexpr int kUnits = 16;
constexpr int kAttribs = 16;

struct State {
    bool blend = false, cull = false, depth_test = false, dither = true, polygon_offset = false;
    bool alpha_coverage = false, sample_coverage = false, scissor_test = false, stencil_test = false;
    float blend_color[4] = {0, 0, 0, 0};
    GLenum eq_rgb = GL_FUNC_ADD, eq_alpha = GL_FUNC_ADD;
    GLenum src_rgb = GL_ONE, dst_rgb = GL_ZERO, src_alpha = GL_ONE, dst_alpha = GL_ZERO;
    float clear_color[4] = {0, 0, 0, 0};
    float clear_depth = 1;
    GLint clear_stencil = 0;
    GLboolean color_mask[4] = {GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};
    GLenum cull_face = GL_BACK, front_face = GL_CCW, depth_func = GL_LESS;
    GLboolean depth_mask = GL_TRUE;
    float depth_range[2] = {0, 1};
    float line_width = 1, po_factor = 0, po_units = 0, coverage_value = 1;
    GLboolean coverage_invert = GL_FALSE;
    GLint scissor[4] = {0, 0, 0, 0};
    GLint viewport[4] = {0, 0, 0, 0};
    StencilFace front, back;
    GLenum active_unit = GL_TEXTURE0;
    GLuint tex2d[kUnits] = {}, cube[kUnits] = {}, tex3d[kUnits] = {};
    GLuint array_buffer = 0, element_buffer = 0, program = 0, renderbuffer = 0;
    GLuint draw_fb = 0, read_fb = 0;  // the game's names (0: its screen)
    AttribState attrib[kAttribs];
    GLint pack_alignment = 4, unpack_alignment = 4;
};

State g_state;   // as the game has set it
State g_start;   // at the frame's start (stereo)
int g_units_used = 1;
int g_attribs_used = 0;

// ---------------------------------------------------------------------------------------------------------------
// Programs

struct UniformRec {
    std::uint8_t fn = 0;  // kU1f..kM4
    GLboolean transpose = GL_FALSE;
    GLsizei count = 0;
    std::vector<std::uint32_t> data;
};

enum UniformFn : std::uint8_t { kU1f, kU2f, kU3f, kU4f, kU1i, kU2i, kU3i, kU4i, kM2, kM3, kM4, kUniformFnCount };
constexpr int kComps[kUniformFnCount] = {1, 2, 3, 4, 1, 2, 3, 4, 4, 9, 16};

// The scene's depth wanted (set_want_depth): 0 none, 1 the left eye's (the hands' touch), 2 both eyes' (the motion the
// headset makes its frames between from). Each eye's is a copy at half the game's size (copy_scene_depth), in the
// scene's own format (a blit of depth needs the same format on both sides). 0.6.0: until 0.5.3 only a blit of colour
// alone was looked for, while RedMemories' anti-aliasing resolves colour and depth in one: no depth was ever copied
// and the hands touched nothing.
int g_want_depth = 0;
struct DepthCopy {
    GLuint tex = 0, fbo = 0;
    GLenum format = 0;
    int w = 0, h = 0;
    long frame = -1;
};
DepthCopy g_depth_of[2];
int g_depth_copies = 0, g_depth_fails = 0;
bool g_depth_off = false, g_depth_told = false;
GLuint g_depth_from_fb = 0, g_depth_from_att = 0;  // what the format was read from last
GLenum g_depth_from_format = 0;
std::unordered_map<GLuint, int> g_depth_seen;      // this frame: camera draws in a framebuffer when it was last copied

// The fade of what is right at the eyes (set_fade): window depths where it is whole and where it starts.
bool g_fade_on = false;
float g_fade[4] = {0, 0, 0, 0};

struct Program {
    GLuint name = 0;
    bool linked = false;
    bool ui = false;
    GLint corr_loc = -1;
    GLint fade_loc = -1;   // vr_fade (its fragment shader's): the dithered fade of what is right at the eyes
    long fade_state = -2;
    std::vector<GLint> proj_locs;  // mat4 uniforms that may place the vertex (a perspective one: the camera's draw)
    GLint vp_loc = -1;             // the camera's view-projection, for the capture
    std::vector<UniformRec> uniforms;          // by location
    std::vector<long> saved_frame;             // by location: the frame its start value was kept in
    // by location: the array it is an element of (its first element's location, its size); size 0: not an array. The
    // game sets an array whole, in part or an element alone: all of it is kept in the first element's record.
    std::vector<std::pair<GLint, GLsizei>> array_of;
    std::vector<std::pair<GLint, UniformRec>> start_values;
    std::vector<GLint> unset_locs;             // set this frame with no value before: back to zeros
    long touched_frame = -1;
    long corr_state = -1;  // -1 identity, else frame * 2 + eye
    // a skinned program (character_vp: GPU skinning): its palette and the attributes that say a vertex's bones
    GLint bones_loc = -1;
    GLint bones_size = 0;
    GLint mask_loc = -1;
    GLint pos_attr = -1, slot_attr = -1, weight_attr = -1;
    // 0.6.2: one of the game's screen-space post effects (quiet_post_effect): its kind and the uniform that sets how much
    GLint ui_pos = -1, ui_mvp = -1;  // an interface program's position attribute and its matrix (hud_sheet)
    int post_kind = 0;  // PostKind
    GLint post_loc = -1;
};

// 0.6.2, the owner's 0.6.1 "the blur when I let go and dive ruins the screen": the game's compositor (gamedata.pak
// Compositor*.xml + CompositorMaterialParams.xml) ends its swing / dive / launch sequence (Compose_MotionBlur, pushed by
// Visual::SetMotionBlur 0x1b42f0) with a full-screen motion blur pass, and has a radial blur pass and screen distortions
// (Compose_RadialBlur, Compose_Twisted*). Each is a picture-space effect: in a headset it is drawn on the eye's view
// whatever the eye does, and the motion blur blurs every head turn. In 3D (both views) each is set to its no-effect value
// as it is drawn, so the pass is an exact copy of the picture it reads (the pass itself must still draw: it is what writes
// the eye's picture). RedMemories' "Motion blur" option cannot do it: the game writes the strength again unscaled right
// after its SetMotionBlur (0x2e0244: str r1, [r0, #0x68] with the same value) - notes in the session 20 render report.
enum PostKind {
    kPostNone = 0,
    kPostMotionBlur,    // pfx_motionblur (CurViewProjInv, PrevViewProj, Strength): Strength 0 = five taps of one texel
    kPostRadialBlur,    // chd_radialblur (center, strength): strength 0 = eight taps of one texel; on the picture only
                        // (its god-ray passes draw 512x512 targets and are left as they are)
    kPostTwist,         // pfx_twisted (TwistIntensity): 0 = mix(scene, twisted, 0) = the scene
    kPostTwistTranslate,  // pfx_twisted, Translation (PreviousSceneSampler): mask = 1 - TwistIntensity: 1 = the scene
    kPostKinds
};
const char* const kPostName[kPostKinds] = {"", "motion blur", "radial blur", "screen distortion",
                                           "screen distortion (a transition)"};
long g_post_quieted[kPostKinds] = {};

std::mutex g_programs_mutex;
std::vector<std::unique_ptr<Program>> g_programs;
Program* g_cur_prog = nullptr;
Program* g_replay_prog = nullptr;
std::vector<Program*> g_touched_programs;

Program* program_for(GLuint name, bool create) {
    std::lock_guard<std::mutex> lock(g_programs_mutex);
    if (name == 0) {
        return nullptr;
    }
    if (name >= g_programs.size()) {
        if (!create) {
            return nullptr;
        }
        g_programs.resize(static_cast<size_t>(name) + 64);
    }
    if (!g_programs[name] && create) {
        g_programs[name] = std::make_unique<Program>();
        g_programs[name]->name = name;
    }
    return g_programs[name].get();
}

// ---------------------------------------------------------------------------------------------------------------
// Buffers, framebuffers, sizes

struct Buffer {
    GLsizeiptr size = 0;
    GLenum usage = GL_STATIC_DRAW;
    long used_frame = -1;   // a replayed draw used its content since its last copy
    long frame = -1;        // the frame `version` and `copies` belong to
    int version = 0;
    std::vector<GLuint> copies;  // copies[v]: its content while it was version v
    // An element buffer that a draw with vertices in the game's memory read (index_range): its content, kept as it is
    // written from then on, and the vertices each draw of it reaches, until it is written again.
    bool cpu_wanted = false, cpu_valid = false;
    std::vector<std::uint8_t> cpu;
    std::unordered_map<std::uint64_t, std::pair<GLuint, GLuint>> ranges;
    void* mapped = nullptr;
    // hud_sheet's: the interface's positions read from it, until it is written again, and how often they were read
    std::unordered_map<std::uint64_t, std::vector<float>> places;
    int place_reads = 0;
};
std::unordered_map<GLuint, Buffer> g_buffers;

struct Attach {
    GLenum kind = 0;  // 0 none, GL_TEXTURE, GL_RENDERBUFFER
    GLuint name = 0;
    GLenum textarget = 0;
    GLint level = 0;
    GLsizei samples = 0;
    GLint zoffset = 0;
    bool is3d = false;
};
enum { kAttColor = 0, kAttDepth = 1, kAttStencil = 2, kAttCount = 3 };
struct Fbo {
    Attach att[kAttCount];
    long saved_frame = -1;
    Attach saved[kAttCount];
};
std::unordered_map<GLuint, Fbo> g_fbos;
std::vector<GLuint> g_saved_fbos;
std::unordered_map<GLuint, std::pair<int, int>> g_tex_size;
std::unordered_map<GLuint, std::pair<int, int>> g_rb_size;

// ---------------------------------------------------------------------------------------------------------------
// Frame

std::atomic<pid_t> g_gl_tid{0};
EGLContext g_context = EGL_NO_CONTEXT;
bool g_context_changed = false;
bool g_synced = false;
int g_game_w = 1920, g_game_h = 1080;
// The scene's real size (set_scene_size, gl/scene_size.h): what the eyes' pictures and the game's own screen-sized
// surfaces are made at; 0: the game's size. g_state and everything told to the game stay in the game's own dots.
int g_scene_w = 0, g_scene_h = 0;
struct Blank {
    GLint internal = 0;
    GLenum format = 0, type = 0;
};
std::unordered_map<GLuint, Blank> g_blank_tex;       // textures made empty at the game's size: drawn into or filled?
std::unordered_set<GLuint> g_scaled_tex, g_scaled_rb;  // the surfaces made at the scene's size instead
struct RbMade {
    int ms = -1;  // -1: glRenderbufferStorage; else r_rbms's index
    GLsizei samples = 0;
    GLenum format = 0;
};
std::unordered_map<GLuint, RbMade> g_rb_made;        // renderbuffers of the game's screen size, how each was made
bool g_screen_scaled = false;                        // framebuffer 0 is an eye's picture (not the flat one) now
bool g_draw_scaled = false;                          // the framebuffer drawn into is at the scene's size

// (the last: the flat picture, the game's own size, when the eyes' are of another)
constexpr int kFlatTarget = kTargetCount;
GLuint g_tex[kTargetCount + 1] = {}, g_depth[kTargetCount + 1] = {}, g_fbo[kTargetCount + 1] = {};
int g_target_w = 0, g_target_h = 0, g_target_scene_w = 0, g_target_scene_h = 0;

bool reshaped() { return g_scene_w > 0 && g_scene_h > 0 && (g_scene_w != g_game_w || g_scene_h != g_game_h); }
int scene_w() { return reshaped() ? g_scene_w : g_game_w; }
int scene_h() { return reshaped() ? g_scene_h : g_game_h; }
Rect to_scene(bool scaled, const Rect& r) {
    return scaled ? scale_rect(r, g_game_w, g_game_h, scene_w(), scene_h()) : r;
}

Mode g_mode = Mode::kFlat;
bool g_in_frame = false;
bool g_recording = false;
bool g_replaying = false;
long g_frame = 0;
Mat4 g_corr[2];
GLuint g_virtual0 = 0;  // the real framebuffer the game's 0 is now
bool g_target_screen_like = true;
bool g_stereo_off = false;
FrameResult g_result;

Camera g_camera;
Camera g_cam_candidate;
// The VR side's matrices from the frame's own camera, as soon as it is seen (set_corr_source).
CorrSource g_corr_source = nullptr;
// The eyes' matrices and the fade as a draw had them. They can change in mid frame (a second camera's draws, g_corr_source):
// each change is a version of its own, kept for the frame, and a recorded draw says which it had, so the right eye's
// replay gives each draw the matrix made with the left one's, not the frame's last for all.
struct CorrVersion {
    Mat4 m[2];
    bool fade_on = false;
    float fade[4] = {0, 0, 0, 0};
    long serial = 0;  // never the same twice: a program's matrix is set again when it changes
};
std::vector<CorrVersion> g_corr_versions;  // this frame's
bool g_corr_dirty = true;                  // g_corr or the fade changed since the last one
long g_corr_serial = 0;
int g_corr_versions_most = 0;              // in a frame, since the last line of counts
Camera g_corr_cam;           // the camera the matrices were last made from, this frame
bool g_corr_cam_valid = false;
long g_cam_area = -1;

int g_programs_logged = 0;

// The deferred deletions.
std::vector<GLuint> g_del_buffers, g_del_textures, g_del_fbos, g_del_rbs, g_del_programs;

// Copies of buffers, for reuse.
std::vector<std::pair<GLsizeiptr, GLuint>> g_copy_pool;
std::vector<std::pair<GLsizeiptr, GLuint>> g_copies_in_use;  // this frame's, each with the size it was made with
long g_copy_count = 0, g_client_copies = 0, g_unknown_ranges = 0;
long g_hud_sheets = 0, g_index_reads = 0, g_bound_deletes = 0, g_tex_copy_count = 0, g_tex_copy_fails = 0, g_replay_error_count = 0;

// ES 3.1 by name (some drivers' libGLESv3 lack the symbols).
PFNGLPROGRAMUNIFORMMATRIX4FVPROC p_program_uniform_m4 = nullptr;

// Extension functions the runtime asks eglGetProcAddress for.
using PFN_FbTex2DMS = void (*)(GLenum, GLenum, GLenum, GLuint, GLint, GLsizei);
using PFN_RbStorageMS = void (*)(GLenum, GLsizei, GLenum, GLsizei, GLsizei);
using PFN_MapBuffer = void* (*)(GLenum, GLenum);
using PFN_UnmapBuffer = GLboolean (*)(GLenum);
using PFN_FbTex3D = void (*)(GLenum, GLenum, GLenum, GLuint, GLint, GLint);
PFN_FbTex2DMS r_fbtex2dms[2] = {};  // EXT, IMG
PFN_RbStorageMS r_rbms[2] = {};
PFN_MapBuffer r_map = nullptr;
PFN_UnmapBuffer r_unmap = nullptr;
PFN_FbTex3D r_fbtex3d = nullptr;

// bionic's gettid() returns the thread's cached id (no system call; 0.5.1 made ~6000 a frame here)
inline bool on_gl() { return gettid() == g_gl_tid.load(std::memory_order_relaxed); }

// ---------------------------------------------------------------------------------------------------------------
// Recording

std::unordered_set<GLuint> g_frame_targets;      // textures drawn or copied into this frame

enum Op : std::uint16_t {
    kActiveTexture, kBindTexture, kBindBuffer, kBindFramebuffer, kBindRenderbuffer, kBlendColor, kBlendEquationSep,
    kBlendFuncSep, kClearColor, kClearDepth, kClearStencil, kColorMask, kCullFace, kDepthFunc, kDepthMask,
    kDepthRange, kEnable, kDisable, kFrontFace, kLineWidth, kPolygonOffset, kSampleCoverage, kScissor, kViewport,
    kStencilFuncSep, kStencilMaskSep, kStencilOpSep, kPixelStore, kUseProgram, kUniform, kVertexAttrib4,
    kAttribPointer, kEnableAttrib, kDisableAttrib, kTexParami, kTexParamf, kTexParamiv, kTexParamfv, kClear,
    kDrawArrays, kDrawElements, kCopyTexImage, kCopyTexSubImage, kGenerateMipmap, kBlit, kFbTexture2D,
    kFbRenderbuffer, kFbTexture2DMS, kFbTexture3D, kInvalidate, kSceneDepth,
};

struct Cmd {
    std::uint16_t op;
    std::uint16_t flags;
    std::uint32_t n;
    std::uint64_t a[6];
    const void* p;
};
constexpr std::uint16_t kFlagCorr = 1;
constexpr std::uint16_t kFlagSkip = 2;

std::vector<Cmd> g_cmds;

class Arena {
public:
    void* alloc(size_t n) {
        n = (n + 15) & ~static_cast<size_t>(15);
        if (m_cur < 0 || m_used + n > m_sizes[static_cast<size_t>(m_cur)]) {
            m_cur++;
            m_used = 0;
            while (static_cast<size_t>(m_cur) < m_blocks.size() && m_sizes[static_cast<size_t>(m_cur)] < n) {
                m_cur++;
            }
            if (static_cast<size_t>(m_cur) >= m_blocks.size()) {
                const size_t size = std::max<size_t>(4u << 20, n);
                m_blocks.emplace_back(new std::uint8_t[size]);
                m_sizes.push_back(size);
                m_cur = static_cast<int>(m_blocks.size()) - 1;
            }
        }
        void* p = m_blocks[static_cast<size_t>(m_cur)].get() + m_used;
        m_used += n;
        return p;
    }
    void reset() {
        m_cur = -1;
        m_used = 0;
    }

private:
    std::vector<std::unique_ptr<std::uint8_t[]>> m_blocks;
    std::vector<size_t> m_sizes;
    int m_cur = -1;
    size_t m_used = 0;
};
Arena g_arena;

inline std::uint64_t fbits(float f) {
    std::uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
}
inline float bitsf(std::uint64_t v) {
    const auto u = static_cast<std::uint32_t>(v);
    float f;
    std::memcpy(&f, &u, 4);
    return f;
}

inline Cmd& rec(Op op) {
    g_cmds.push_back(Cmd{op, 0, 0, {0, 0, 0, 0, 0, 0}, nullptr});
    return g_cmds.back();
}
inline void rec2(Op op, std::uint64_t a0, std::uint64_t a1 = 0, std::uint64_t a2 = 0, std::uint64_t a3 = 0) {
    Cmd& c = rec(op);
    c.a[0] = a0;
    c.a[1] = a1;
    c.a[2] = a2;
    c.a[3] = a3;
}
inline const void* copy_blob(const void* data, size_t n) {
    if (data == nullptr || n == 0) {
        return nullptr;
    }
    void* p = g_arena.alloc(n);
    std::memcpy(p, data, n);
    return p;
}

// The buffer's entry, its versions those of this frame.
Buffer& buf_frame(GLuint name) {
    Buffer& b = g_buffers[name];
    if (b.frame != g_frame) {
        b.frame = g_frame;
        b.version = 0;
        b.copies.clear();
        b.used_frame = -1;
    }
    return b;
}

GLuint resolve_buffer(GLuint name, int version) {
    if (name == 0) {
        return 0;
    }
    auto it = g_buffers.find(name);
    if (it == g_buffers.end() || it->second.frame != g_frame) {
        return name;
    }
    const Buffer& b = it->second;
    return version < static_cast<int>(b.copies.size()) ? b.copies[static_cast<size_t>(version)] : name;
}

void rec_bind_buffer(GLenum target, GLuint name) {
    const int version = name != 0 ? buf_frame(name).version : 0;
    rec2(kBindBuffer, target, name, static_cast<std::uint64_t>(version));
}

GLuint copy_from_pool(GLsizeiptr need, GLsizeiptr& size) {
    size = 256;
    while (size < need) size <<= 1;
    for (size_t i = 0; i < g_copy_pool.size(); i++) {
        if (g_copy_pool[i].first == size) {
            const GLuint b = g_copy_pool[i].second;
            g_copy_pool.erase(g_copy_pool.begin() + static_cast<long>(i));
            return b;
        }
    }
    GLuint b = 0;
    glGenBuffers(1, &b);
    glBindBuffer(GL_COPY_WRITE_BUFFER, b);
    glBufferData(GL_COPY_WRITE_BUFFER, size, nullptr, GL_STREAM_DRAW);
    glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
    return b;
}

// ---------------------------------------------------------------------------------------------------------------
// Textures written in mid frame, as the buffers: one that a recorded draw of this frame used is copied (on the GPU) before
// it is written, and the replay's draws from before the write use the copy. A texture new or not used yet this frame (a
// load: nearly all of them) costs nothing. What the GPU draws into is not copied: the replay draws it again.

struct TexLevel {
    GLsizei w = 0, h = 0;
    GLenum internal = 0, format = 0, type = 0;  // (type 0: a compressed one, `bytes` long)
    GLsizei bytes = 0;
};
constexpr int kTexParams = 4;
constexpr GLenum kTexParamName[kTexParams] = {GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER, GL_TEXTURE_WRAP_S,
                                              GL_TEXTURE_WRAP_T};
struct Tex {
    GLenum target = GL_TEXTURE_2D;
    std::vector<TexLevel> levels[6];             // (a 2D texture's in the first)
    GLint param[kTexParams] = {-1, -1, -1, -1};  // as the game set them; -1: not known
    long used_frame = -1;                        // a recorded draw of this frame had it bound, since its last copy
    long frame = -1;                             // the frame `copies` belong to
    std::vector<GLuint> copies;                  // copies[v]: its content while it was version v
    long param_frame = -1;                       // the frame param_saved belongs to
    unsigned param_saved = 0;                    // parameters whose value at the frame's start is kept
};
std::unordered_map<GLuint, Tex> g_tex_of;
struct TexParamStart {
    GLuint tex = 0;
    GLenum target = 0, pname = 0;
    GLint value = 0;
};
std::vector<TexParamStart> g_tex_param_starts;  // this frame's
int g_tex_copies_now = 0;                       // this frame's
unsigned g_units_dirty = ~0u;                   // units bound since the last recorded draw

GLuint bound_texture(GLenum target) {
    const int u = static_cast<int>(g_state.active_unit - GL_TEXTURE0);
    if (u < 0 || u >= kUnits) return 0;
    if (target == GL_TEXTURE_2D) return g_state.tex2d[u];
    if (target == GL_TEXTURE_CUBE_MAP || (target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z)) {
        return g_state.cube[u];
    }
    return 0;
}

// The texture's version now (0 until it is copied in this frame).
int texture_version(GLuint name) {
    if (g_tex_copies_now == 0 || name == 0) return 0;
    const auto it = g_tex_of.find(name);
    return it != g_tex_of.end() && it->second.frame == g_frame ? static_cast<int>(it->second.copies.size()) : 0;
}
GLuint resolve_texture(GLuint name, int version) {
    if (g_tex_copies_now == 0 || name == 0) return name;
    const auto it = g_tex_of.find(name);
    if (it == g_tex_of.end() || it->second.frame != g_frame) return name;
    const std::vector<GLuint>& c = it->second.copies;
    return version >= 0 && version < static_cast<int>(c.size()) ? c[static_cast<size_t>(version)] : name;
}

// A recorded draw: the textures bound are used by it.
void mark_textures_used() {
    if (g_units_dirty == 0) return;
    for (int u = 0; u < g_units_used && u < kUnits; u++) {
        if ((g_units_dirty & (1u << u)) == 0) continue;
        for (const GLuint t : {g_state.tex2d[u], g_state.cube[u]}) {
            if (t != 0) g_tex_of[t].used_frame = g_frame;
        }
    }
    g_units_dirty = 0;
}

using PFN_CopyImage = void (*)(GLuint, GLenum, GLint, GLint, GLint, GLint, GLuint, GLenum, GLint, GLint, GLint, GLint,
                               GLsizei, GLsizei, GLsizei);

// The texture's copy, made as the game made it; 0: it could not be. It is left bound in the unit in use.
GLuint copy_texture(GLuint name, const Tex& t) {
    static PFN_CopyImage copy_image = nullptr;
    static bool looked = false;
    if (!looked) {
        looked = true;
        for (const char* n : {"glCopyImageSubData", "glCopyImageSubDataEXT", "glCopyImageSubDataOES"}) {
            if (copy_image == nullptr) copy_image = reinterpret_cast<PFN_CopyImage>(eglGetProcAddress(n));
        }
    }
    if (copy_image == nullptr || t.levels[0].empty()) return 0;
    const bool cube = t.target == GL_TEXTURE_CUBE_MAP;
    GLuint copy = 0;
    glGenTextures(1, &copy);
    glBindTexture(t.target, copy);
    static std::vector<std::uint8_t> nothing;
    // (all of it made before any of it is copied, with its parameters: only complete textures can be copied)
    for (const bool fill : {false, true}) {
        for (int face = 0; face < (cube ? 6 : 1); face++) {
            const GLenum at = cube ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + static_cast<GLenum>(face) : GL_TEXTURE_2D;
            for (size_t l = 0; l < t.levels[face].size(); l++) {
                const TexLevel& v = t.levels[face][l];
                if (v.w <= 0 || v.h <= 0) continue;
                const auto level = static_cast<GLint>(l);
                if (fill) {
                    copy_image(name, t.target, level, 0, 0, face, copy, t.target, level, 0, 0, face, v.w, v.h, 1);
                } else if (v.type == 0) {
                    if (nothing.size() < static_cast<size_t>(v.bytes)) nothing.resize(static_cast<size_t>(v.bytes));
                    glCompressedTexImage2D(at, level, v.internal, v.w, v.h, 0, v.bytes, nothing.data());
                } else {
                    glTexImage2D(at, level, static_cast<GLint>(v.internal), v.w, v.h, 0, v.format, v.type, nullptr);
                }
            }
        }
        if (!fill) {
            for (int k = 0; k < kTexParams; k++) glTexParameteri(t.target, kTexParamName[k], t.param[k]);
        }
    }
    return copy;
}

// The texture bound to `target` is about to be written: if the frame drew with it, it is copied for the replay.
void before_texture_write(GLenum target) {
    if (!g_recording) return;
    const GLuint name = bound_texture(target);
    if (name == 0) return;
    const auto it = g_tex_of.find(name);
    if (it == g_tex_of.end() || it->second.used_frame != g_frame || g_frame_targets.count(name) != 0) return;
    Tex& t = it->second;
    const GLenum kind = target == GL_TEXTURE_2D ? GL_TEXTURE_2D : GL_TEXTURE_CUBE_MAP;
    t.target = kind;
    // what the copy filters and wraps as: the texture now (what is not known asked for)
    for (int k = 0; k < kTexParams; k++) {
        if (t.param[k] < 0) glGetTexParameteriv(kind, kTexParamName[k], &t.param[k]);
    }
    const GLuint copy = copy_texture(name, t);
    if (copy == 0) {
        if (g_tex_copy_fails++ == 0) LOGW("gl: texture %u is written in mid frame and cannot be copied for the right eye", name);
        glBindTexture(kind, name);
        return;
    }
    glBindTexture(kind, name);
    if (t.frame != g_frame) {
        t.frame = g_frame;
        t.copies.clear();
    }
    t.copies.push_back(copy);
    t.used_frame = -1;
    g_tex_copies_now++;
    g_tex_copy_count++;
    g_del_textures.push_back(copy);  // (after the replay)
    // From here the replay uses the texture itself: in every unit it is bound to, with its parameters as they are now.
    const GLenum unit = g_state.active_unit;
    bool first = true;
    for (int u = 0; u < g_units_used && u < kUnits; u++) {
        if ((kind == GL_TEXTURE_2D ? g_state.tex2d[u] : g_state.cube[u]) != name) continue;
        rec2(kActiveTexture, GL_TEXTURE0 + static_cast<GLenum>(u));
        rec2(kBindTexture, kind, name, static_cast<std::uint64_t>(t.copies.size()));
        for (int k = 0; first && k < kTexParams; k++) {
            rec2(kTexParami, kind, kTexParamName[k], static_cast<std::uint64_t>(t.param[k]));
        }
        first = false;
    }
    rec2(kActiveTexture, unit);
    g_units_dirty = ~0u;
}

// What the game has just made of a level of the texture bound (a copy is made the same).
void note_texture_level(GLenum target, GLint level, const TexLevel& v) {
    const GLuint name = bound_texture(target);
    if (name == 0 || level < 0 || level > 15) return;
    Tex& t = g_tex_of[name];
    const bool flat = target == GL_TEXTURE_2D;
    t.target = flat ? GL_TEXTURE_2D : GL_TEXTURE_CUBE_MAP;
    auto& levels = t.levels[flat ? 0 : target - GL_TEXTURE_CUBE_MAP_POSITIVE_X];
    if (static_cast<size_t>(level) >= levels.size()) levels.resize(static_cast<size_t>(level) + 1);
    levels[static_cast<size_t>(level)] = v;
}

// A parameter of the texture bound is about to be `value`: what it was at the frame's start is kept for the replay. False:
// it is that already (nothing to record).
bool before_texture_parameter(GLenum target, GLenum pname, GLint value) {
    int k = 0;
    while (k < kTexParams && kTexParamName[k] != pname) k++;
    const GLuint name = bound_texture(target);
    if (k == kTexParams || name == 0) return true;
    Tex& t = g_tex_of[name];
    if (t.param[k] == value) return false;
    if (g_recording && t.used_frame == g_frame) {
        if (t.param_frame != g_frame) {
            t.param_frame = g_frame;
            t.param_saved = 0;
        }
        if ((t.param_saved & (1u << k)) == 0) {
            t.param_saved |= 1u << k;
            if (t.param[k] < 0) glGetTexParameteriv(target, pname, &t.param[k]);
            g_tex_param_starts.push_back({name, target, pname, t.param[k]});
        }
    }
    t.param[k] = value;
    return true;
}

// Before the replay (the unit in use and its bindings are left changed: the frame's start state is put back after).
void restore_texture_parameters() {
    for (const TexParamStart& p : g_tex_param_starts) {
        glBindTexture(p.target, resolve_texture(p.tex, 0));
        glTexParameteri(p.target, p.pname, p.value);
    }
}

// The buffer bound to `target` is about to be written: if the frame drew from it, its content is copied for the replay.
void before_buffer_write(GLenum target) {
    if (target == GL_ARRAY_BUFFER && g_state.array_buffer != 0) {
        const auto it = g_buffers.find(g_state.array_buffer);
        if (it != g_buffers.end() && !it->second.places.empty()) it->second.places.clear();
    }
    if (!g_recording) {
        return;
    }
    const GLuint name = target == GL_ARRAY_BUFFER ? g_state.array_buffer
                        : target == GL_ELEMENT_ARRAY_BUFFER ? g_state.element_buffer
                                                              : 0;
    if (name == 0) {
        return;
    }
    Buffer& b = buf_frame(name);
    if (b.used_frame != g_frame) {
        return;
    }
    if (b.size <= 0) {
        GLint size = 0;
        glGetBufferParameteriv(target, GL_BUFFER_SIZE, &size);
        b.size = size;
        if (b.size <= 0) {
            return;
        }
    }
    GLsizeiptr copy_size = 0;
    const GLuint copy = copy_from_pool(b.size, copy_size);
    glBindBuffer(GL_COPY_READ_BUFFER, name);
    glBindBuffer(GL_COPY_WRITE_BUFFER, copy);
    glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0, 0, b.size);
    glBindBuffer(GL_COPY_READ_BUFFER, 0);
    glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
    g_copies_in_use.emplace_back(copy_size, copy);
    b.copies.push_back(copy);
    b.version = static_cast<int>(b.copies.size());
    b.used_frame = -1;
    g_copy_count++;
    // From here the replay uses the buffer itself again: where it is bound now, and the attributes reading it.
    if (g_state.element_buffer == name) {
        rec_bind_buffer(GL_ELEMENT_ARRAY_BUFFER, name);
    }
    bool rebound = false;
    for (int i = 0; i < g_attribs_used; i++) {
        const AttribState& a = g_state.attrib[i];
        if (a.buffer == name) {
            rec_bind_buffer(GL_ARRAY_BUFFER, name);
            Cmd& c = rec(kAttribPointer);
            c.a[0] = static_cast<std::uint64_t>(i);
            c.a[1] = static_cast<std::uint64_t>(a.size);
            c.a[2] = a.type;
            c.a[3] = a.normalized;
            c.a[4] = static_cast<std::uint64_t>(a.stride);
            c.a[5] = reinterpret_cast<std::uintptr_t>(a.pointer);
            rebound = true;
        }
    }
    if (rebound || g_state.array_buffer == name) {
        rec_bind_buffer(GL_ARRAY_BUFFER, g_state.array_buffer);
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Targets

void make_targets() {
    for (int t = 0; t <= kFlatTarget; t++) {
        if (g_fbo[t] != 0) {
            glDeleteFramebuffers(1, &g_fbo[t]);
            glDeleteTextures(1, &g_tex[t]);
            glDeleteTextures(1, &g_depth[t]);
            g_fbo[t] = g_tex[t] = g_depth[t] = 0;
        }
        if (t == kFlatTarget && !reshaped()) continue;  // the left eye's serves
        const bool eye = t == kLeft || t == kRight;
        const int w = eye ? scene_w() : g_game_w, h = eye ? scene_h() : g_game_h;
        glGenTextures(1, &g_tex[t]);
        glBindTexture(GL_TEXTURE_2D, g_tex[t]);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glGenTextures(1, &g_depth[t]);
        glBindTexture(GL_TEXTURE_2D, g_depth[t]);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_DEPTH24_STENCIL8, w, h);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glGenFramebuffers(1, &g_fbo[t]);
        glBindFramebuffer(GL_FRAMEBUFFER, g_fbo[t]);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_tex[t], 0);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, g_depth[t], 0);
        const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        if (status != GL_FRAMEBUFFER_COMPLETE) {
            LOGE("gl: target %d is incomplete (0x%x)", t, status);
        }
        glDisable(GL_SCISSOR_TEST);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDepthMask(GL_TRUE);
        glStencilMask(0xFF);
        glClearColor(0, 0, 0, t == kHud ? 0.0f : 1.0f);
        glClearDepthf(1);
        glClearStencil(0);
        glViewport(0, 0, w, h);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    }
    g_target_w = g_game_w;
    g_target_h = g_game_h;
    g_target_scene_w = g_scene_w;
    g_target_scene_h = g_scene_h;
    for (DepthCopy& d : g_depth_of) {  // new targets: the depth copies made again
        if (d.fbo != 0) glDeleteFramebuffers(1, &d.fbo);
        if (d.tex != 0) glDeleteTextures(1, &d.tex);
        d = DepthCopy{};
    }
    g_depth_off = false;
    g_depth_fails = 0;
    g_depth_from_fb = g_depth_from_att = 0;
    LOGI("gl: targets made: the eyes' %dx%d, the game's own screen %dx%d", scene_w(), scene_h(), g_game_w, g_game_h);
}

// The real framebuffer for a game's name.
inline GLuint real_fb(GLuint game) { return game == 0 ? g_virtual0 : game; }

bool size_of(const Attach& a, int& w, int& h) {
    if (a.kind == GL_TEXTURE) {
        auto it = g_tex_size.find(a.name);
        if (it == g_tex_size.end()) {
            return false;
        }
        w = it->second.first >> a.level;
        h = it->second.second >> a.level;
        return true;
    }
    if (a.kind == GL_RENDERBUFFER) {
        auto it = g_rb_size.find(a.name);
        if (it == g_rb_size.end()) {
            return false;
        }
        w = it->second.first;
        h = it->second.second;
        return true;
    }
    return false;
}

// The draw framebuffer's size; false: unknown.
bool target_size(GLuint game_fb, int& w, int& h) {
    if (game_fb == 0) {
        w = g_game_w;
        h = g_game_h;
        return true;
    }
    auto it = g_fbos.find(game_fb);
    if (it == g_fbos.end()) {
        return false;
    }
    const Fbo& f = it->second;
    return size_of(f.att[kAttColor], w, h) || size_of(f.att[kAttDepth], w, h);
}

// Is a framebuffer of the game's at the scene's size?
bool fb_scaled(GLuint game_fb) {
    if (!reshaped()) return false;
    if (game_fb == 0) return g_screen_scaled;
    auto it = g_fbos.find(game_fb);
    if (it == g_fbos.end()) return false;
    for (const int k : {kAttColor, kAttDepth}) {
        const Attach& a = it->second.att[k];
        if (a.name == 0) continue;
        if (a.kind == GL_TEXTURE) return a.level == 0 && g_scaled_tex.count(a.name) != 0;
        if (a.kind == GL_RENDERBUFFER) return g_scaled_rb.count(a.name) != 0;
    }
    return false;
}

// The game's viewport and scissor on the framebuffer drawn into, in its real dots.
Rect real_viewport() {
    return to_scene(g_draw_scaled, {g_state.viewport[0], g_state.viewport[1], g_state.viewport[2], g_state.viewport[3]});
}
Rect real_scissor() {
    return to_scene(g_draw_scaled, {g_state.scissor[0], g_state.scissor[1], g_state.scissor[2], g_state.scissor[3]});
}
void set_real_view() {
    const Rect v = real_viewport(), c = real_scissor();
    glViewport(v.x, v.y, v.w, v.h);
    glScissor(c.x, c.y, c.w, c.h);
}
void record_view();

// The framebuffer drawn into, or what it holds, changed: the same viewport and scissor are other dots there.
void update_scale() {
    const bool now = fb_scaled(g_state.draw_fb);
    if (now == g_draw_scaled) return;
    g_draw_scaled = now;
    set_real_view();
    if (g_recording) record_view();
}

// A texture made empty at the game's screen size and now drawn into: one of the scene's surfaces, made again at the
// scene's size (it holds nothing yet).
void scale_drawn_texture(GLuint tex, GLenum textarget, GLint level) {
    if (!reshaped() || tex == 0 || textarget != GL_TEXTURE_2D || level != 0) return;
    const auto it = g_blank_tex.find(tex);
    if (it == g_blank_tex.end()) return;
    const Blank b = it->second;
    g_blank_tex.erase(it);
    GLint bound = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, b.internal, scene_w(), scene_h(), 0, b.format, b.type, nullptr);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(bound));
    g_scaled_tex.insert(tex);
    if (const auto of = g_tex_of.find(tex); of != g_tex_of.end() && !of->second.levels[0].empty()) {
        of->second.levels[0][0].w = scene_w();
        of->second.levels[0][0].h = scene_h();
    }
    TVR_LOG_LIMITED(12, kInfo, "gl: texture %u (format 0x%x), drawn into at the game's screen size: made %dx%d", tex,
                    b.internal, scene_w(), scene_h());
}

void update_target_kind() {
    update_scale();
    int w = 0, h = 0;
    if (!target_size(g_state.draw_fb, w, h) || h <= 0) {
        g_target_screen_like = false;
        return;
    }
    const float game = static_cast<float>(g_game_w) / static_cast<float>(g_game_h);
    const float aspect = static_cast<float>(w) / static_cast<float>(h);
    g_target_screen_like = std::fabs(aspect - game) < 0.03f * game && w * 4 >= g_game_w;
}

// ---------------------------------------------------------------------------------------------------------------
// Passes the same for both eyes (0.4.0, set_share_passes): a shadow map is drawn from the light, not the eyes, so the
// right eye's replay need not draw it again; its texture still holds the left pass's picture when the right eye's
// scene samples it. A span is the commands from one bind of the draw framebuffer to the next. One is drawn once when
// all of these hold (else it is replayed as before):
//  - its framebuffer is not the screen's shape (a shadow map is square; every pass of the eyes' pictures, the scene,
//    its post-processing and RedMemories' anti-aliasing, is the screen's shape) and has a depth attachment;
//  - it is bound once in the frame (nothing draws there again later, after its picture was used);
//  - 4 draws or more, none of the game's camera, at least half with depth test and depth write on (geometry seen from
//    somewhere else, not a full-screen pass);
//  - none of its draws has a texture bound that was drawn or copied into earlier this frame (a picture each eye has its
//    own), its own attachments aside.
// Its draws and clears are skipped in the replay; everything else of it (state, binds) is replayed as it was.
struct Span {
    GLuint fb = 0;
    size_t first = 0, end = 0;
    bool open = false;
    bool screen_like = true;
    int draws = 0, cam_draws = 0, depth_draws = 0;
    bool reads_frame_target = false;
};
std::vector<Span> g_spans;
std::unordered_map<GLuint, int> g_fb_draw_binds;
std::unordered_map<GLuint, int> g_fb_cam_draws;  // the frame's camera draws by framebuffer (the scene's: foveation)
bool g_share_passes = false;
bool g_share_told = false;

void add_fb_targets(GLuint fb) {
    if (fb == 0) return;
    auto it = g_fbos.find(fb);
    if (it == g_fbos.end()) return;
    for (const Attach& a : it->second.att) {
        if (a.kind == GL_TEXTURE && a.name != 0) g_frame_targets.insert(a.name);
    }
}

bool fb_has_attachment(GLuint fb, GLuint tex) {
    auto it = g_fbos.find(fb);
    if (it == g_fbos.end()) return false;
    for (const Attach& a : it->second.att) {
        if (a.kind == GL_TEXTURE && a.name == tex) return true;
    }
    return false;
}

void close_span() {
    if (!g_spans.empty() && g_spans.back().open) {
        g_spans.back().end = g_cmds.size();
        g_spans.back().open = false;
    }
}

// The draw framebuffer is now g_state.draw_fb (recording).
void open_span() {
    close_span();
    if (g_state.draw_fb == 0) return;
    Span s;
    s.fb = g_state.draw_fb;
    s.first = g_cmds.size();
    s.open = true;
    s.screen_like = g_target_screen_like;
    g_spans.push_back(s);
    g_fb_draw_binds[s.fb]++;
    add_fb_targets(s.fb);
}

// A recorded draw (its replay flags).
void note_span_draw(std::uint16_t flags) {
    if (g_spans.empty() || !g_spans.back().open) return;
    Span& s = g_spans.back();
    s.draws++;
    if ((flags & 1) != 0) s.cam_draws++;  // kFlagCorr
    if (g_state.depth_test && g_state.depth_mask) s.depth_draws++;
    if (!s.reads_frame_target && !g_frame_targets.empty()) {
        for (int u = 0; u < g_units_used && u < kUnits; u++) {
            for (GLuint t : {g_state.tex2d[u], g_state.cube[u]}) {
                if (t != 0 && g_frame_targets.count(t) != 0 && !fb_has_attachment(s.fb, t)) {
                    s.reads_frame_target = true;
                }
            }
        }
    }
}

// Before the replay: the spans drawn once, their draws and clears flagged. Returns the draws skipped.
int mark_shared_passes() {
    close_span();
    if (!g_share_passes) return 0;
    int skipped = 0;
    for (const Span& s : g_spans) {
        if (s.fb == 0 || s.screen_like || s.draws < 4 || s.cam_draws != 0 || s.depth_draws * 2 < s.draws ||
            s.reads_frame_target) {
            continue;
        }
        auto binds = g_fb_draw_binds.find(s.fb);
        auto fbo = g_fbos.find(s.fb);
        if (binds == g_fb_draw_binds.end() || binds->second != 1 || fbo == g_fbos.end() ||
            fbo->second.att[kAttDepth].kind == 0) {
            continue;
        }
        // nothing in it that writes elsewhere or changes what it draws into: a blit, a copy, an invalidate, an
        // attachment changed while it is bound
        bool plain = true;
        for (size_t i = s.first; i < s.end && i < g_cmds.size() && plain; i++) {
            switch (g_cmds[i].op) {
                case kBlit: case kCopyTexImage: case kCopyTexSubImage: case kInvalidate: case kFbTexture2D:
                case kFbRenderbuffer: case kFbTexture2DMS: case kFbTexture3D:
                    plain = false;
                    break;
                default:
                    break;
            }
        }
        // and its pictures drawn into by no other framebuffer this frame (one texture attached to two would be
        // drawn again later, after the eye's scene read it)
        for (const Span& o : g_spans) {
            if (!plain) break;
            if (o.fb == s.fb || o.fb == 0) continue;
            auto other = g_fbos.find(o.fb);
            if (other == g_fbos.end()) continue;
            for (const Attach& a : fbo->second.att) {
                if (a.name == 0) continue;
                for (const Attach& b : other->second.att) {
                    if (b.kind == a.kind && b.name == a.name) plain = false;
                }
            }
        }
        if (!plain) continue;
        for (size_t i = s.first; i < s.end && i < g_cmds.size(); i++) {
            Cmd& c = g_cmds[i];
            if (c.op == kDrawArrays || c.op == kDrawElements) {
                if ((c.flags & kFlagSkip) == 0) skipped++;
                c.flags |= kFlagSkip;
            } else if (c.op == kClear) {
                c.flags |= kFlagSkip;
            }
        }
        if (!g_share_told) {
            g_share_told = true;
            int w = 0, h = 0;
            target_size(s.fb, w, h);
            LOGI("gl: a pass drawn once for both eyes: framebuffer %u (%dx%d, %d draws, from a light or such, not the "
                 "eyes): the right eye's replay skips it", s.fb, w, h, s.draws);
        }
    }
    return skipped;
}

// ---------------------------------------------------------------------------------------------------------------
// Foveated rendering (0.4.0, set_foveation): the game's scene drawn at a lower resolution towards the eyes' edges,
// where the lenses blur it anyway. It goes on the framebuffer the frame's camera draws go to (RedMemories' 4x MSAA
// renderbuffers, or the game's own scene texture with anti-aliasing off, or the eye's target itself), found from the
// frame's draws (the most camera draws, the same three frames running): GL_QCOM_framebuffer_foveated on that
// framebuffer (renderbuffers too), else GL_QCOM_texture_foveated on its colour texture. Each eye's pass is told its own
// straight-ahead point before it draws (the left's live, the right's replay). Until 0.4.0 the port's foveation option
// was passed to the headset code but never applied to anything the game draws.
using FbFovConfigFn = void (*)(GLuint, GLuint, GLuint, GLuint, GLuint*);
using FovParamsFn = void (*)(GLuint, GLuint, GLuint, GLfloat, GLfloat, GLfloat, GLfloat, GLfloat);
struct Fov {
    int level = 0;
    float focal[2][2] = {};
    bool checked = false;
    FbFovConfigFn fb_config = nullptr;
    FovParamsFn fb_params = nullptr;
    FovParamsFn tex_params = nullptr;
    bool fb_failed = false;
    GLuint candidate = 0;
    bool candidate_valid = false;
    int stable = 0;
    GLuint scene = 0;          // the game's name (0: its screen, the eye's target)
    bool scene_valid = false;
    std::unordered_set<GLuint> fb_done, tex_done, tex_refused;
    bool told = false;
    bool told_renderbuffer = false;
};
Fov g_fov;

// gain and fovea area by level (as the headset code's texture levels), the gain held so the density at the picture's
// side edges stays at the level's least (framebuffer foveation has no least of its own)
void fov_level(int level, float& gain, float& area) {
    static constexpr float kGain[] = {0, 1.25f, 1.75f, 2.5f, 3.25f};
    static constexpr float kArea[] = {0, 1.0f, 0.5f, 0.25f, 0.1f};
    static constexpr float kLeast[] = {1, 0.5f, 0.4f, 0.25f, 0.2f};
    const int l = std::clamp(level, 0, 4);
    area = kArea[l];
    gain = l == 0 ? 0.0f : std::min(kGain[l], std::sqrt(1.0f / kLeast[l] + kArea[l]));
}

bool gl_has_extension(const char* name) {
    const auto* s = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
    if (s == nullptr) return false;
    const size_t n = std::strlen(name);
    for (const char* p = std::strstr(s, name); p != nullptr; p = std::strstr(p + 1, name)) {
        if ((p == s || p[-1] == ' ') && (p[n] == ' ' || p[n] == 0)) return true;
    }
    return false;
}

// Before an eye's pass draws (0 the left's live run, 1 the right's replay).
void apply_foveation(int eye) {
    if (g_mode != Mode::kStereo || !g_fov.scene_valid) return;
    if (!g_fov.checked) {
        g_fov.checked = true;
        if (gl_has_extension("GL_QCOM_framebuffer_foveated")) {
            g_fov.fb_config = reinterpret_cast<FbFovConfigFn>(eglGetProcAddress("glFramebufferFoveationConfigQCOM"));
            g_fov.fb_params = reinterpret_cast<FovParamsFn>(eglGetProcAddress("glFramebufferFoveationParametersQCOM"));
        }
        if (gl_has_extension("GL_QCOM_texture_foveated")) {
            g_fov.tex_params = reinterpret_cast<FovParamsFn>(eglGetProcAddress("glTextureFoveationParametersQCOM"));
        }
        LOGI("gl: foveated rendering offered: framebuffers %s, textures %s",
             g_fov.fb_config != nullptr && g_fov.fb_params != nullptr ? "yes" : "no",
             g_fov.tex_params != nullptr ? "yes" : "no");
    }
    if (g_fov.level <= 0 && g_fov.fb_done.empty() && g_fov.tex_done.empty()) return;  // never turned on: nothing to do
    float gain = 0, area = 0;
    fov_level(g_fov.level, gain, area);
    const float fx = g_fov.focal[eye][0], fy = g_fov.focal[eye][1];
    const GLuint real = g_fov.scene == 0 ? g_fbo[eye] : g_fov.scene;
    if (real == 0) return;
    // the framebuffer itself
    if (!g_fov.fb_failed && g_fov.fb_config != nullptr && g_fov.fb_params != nullptr) {
        if (g_fov.fb_done.count(real) == 0) {
            if (g_fov.level <= 0) return;
            while (glGetError() != GL_NO_ERROR) {
            }
            GLuint provided = 0;
            g_fov.fb_config(real, 1, 1, 0x1u | 0x2u, &provided);  // FOVEATION_ENABLE_BIT, _SCALED_BIN_METHOD_BIT
            const GLenum err = glGetError();
            if (err != GL_NO_ERROR || (provided & 0x1u) == 0) {
                g_fov.fb_failed = true;
                LOGW("gl: the scene's framebuffer %u cannot be foveated (0x%x, offered %u): trying its texture", real, err,
                     provided);
            } else {
                g_fov.fb_done.insert(real);
                LOGI("gl: foveated rendering on the scene's framebuffer %u (%s)", real,
                     g_fov.scene == 0 ? "the eye's own target" : "the game's scene");
            }
        }
        if (!g_fov.fb_failed) {
            g_fov.fb_params(real, 0, 0, fx, fy, gain, gain, area);
            return;
        }
    }
    // its colour texture
    if (g_fov.tex_params == nullptr) return;
    GLuint tex = 0;
    if (g_fov.scene == 0) {
        tex = g_tex[eye];
    } else {
        auto it = g_fbos.find(g_fov.scene);
        if (it != g_fbos.end() && it->second.att[kAttColor].kind == GL_TEXTURE) {
            tex = it->second.att[kAttColor].name;
        } else if (it != g_fbos.end() && it->second.att[kAttColor].kind == GL_RENDERBUFFER) {
            // RedMemories' anti-aliased scene is in multisampled renderbuffers, which cannot be foveated (0.5.1 said
            // "foveation 3" and foveated nothing): the eye's own target is, where the game's last full-screen passes
            // draw (anti-aliasing off puts the whole scene in a texture, foveated as it is drawn)
            if (!g_fov.told_renderbuffer) {
                g_fov.told_renderbuffer = true;
                LOGW("gl: the scene is in renderbuffers (its anti-aliasing): they cannot be foveated; the eye's own "
                     "target is (the last passes). Anti-aliasing off foveates the whole scene.");
            }
            tex = g_tex[eye];
        }
    }
    if (tex == 0 || g_fov.tex_refused.count(tex) != 0) return;
    if (g_fov.tex_done.count(tex) == 0) {
        if (g_fov.level <= 0) return;
        constexpr GLenum kFeatureBits = 0x8BFB, kMinDensity = 0x8BFC, kFeatureQuery = 0x8BFD;
        const int unit = static_cast<int>(g_state.active_unit - GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, tex);
        GLint bits = 0, offered = 0;
        glGetTexParameteriv(GL_TEXTURE_2D, kFeatureBits, &bits);
        glGetTexParameteriv(GL_TEXTURE_2D, kFeatureQuery, &offered);
        bool ok = (bits & 0x1) != 0;
        if (!ok && (offered & 0x3) == 0x3) {
            glTexParameteri(GL_TEXTURE_2D, kFeatureBits, 0x3);
            glTexParameterf(GL_TEXTURE_2D, kMinDensity, 0.2f);
            ok = true;
        }
        glBindTexture(GL_TEXTURE_2D, unit >= 0 && unit < kUnits ? g_state.tex2d[unit] : 0);
        if (!ok) {
            g_fov.tex_refused.insert(tex);
            LOGW("gl: the scene's texture %u cannot be foveated (offered %d)", tex, offered);
            return;
        }
        g_fov.tex_done.insert(tex);
        LOGI("gl: foveated rendering on the scene's texture %u", tex);
    }
    g_fov.tex_params(tex, 0, 0, fx, fy, gain, gain, area);
}

// After a frame: which framebuffer the scene is drawn in (the most camera draws, 20 or more, three frames running).
void find_scene_framebuffer() {
    GLuint best = 0;
    int most = 0;
    for (const auto& [fb, n] : g_fb_cam_draws) {
        if (n > most) {
            most = n;
            best = fb;
        }
    }
    if (most < 20) return;
    if (g_fov.candidate_valid && best == g_fov.candidate) {
        g_fov.stable++;
    } else {
        g_fov.candidate = best;
        g_fov.candidate_valid = true;
        g_fov.stable = 1;
    }
    if (g_fov.stable >= 3 && (!g_fov.scene_valid || g_fov.scene != best)) {
        g_fov.scene = best;
        g_fov.scene_valid = true;
        LOGI("gl: the scene is drawn in framebuffer %u (%d camera draws): foveation goes there", best, most);
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Applying a state (before the replay, and after the port's own GL work)

void apply_state(const State& s, bool frame_start_buffers) {
    const auto buf = [&](GLuint name) { return frame_start_buffers ? resolve_buffer(name, 0) : name; };
    const auto cap = [](GLenum c, bool on) { on ? glEnable(c) : glDisable(c); };
    cap(GL_BLEND, s.blend);
    cap(GL_CULL_FACE, s.cull);
    cap(GL_DEPTH_TEST, s.depth_test);
    cap(GL_DITHER, s.dither);
    cap(GL_POLYGON_OFFSET_FILL, s.polygon_offset);
    cap(GL_SAMPLE_ALPHA_TO_COVERAGE, s.alpha_coverage);
    cap(GL_SAMPLE_COVERAGE, s.sample_coverage);
    cap(GL_SCISSOR_TEST, s.scissor_test);
    cap(GL_STENCIL_TEST, s.stencil_test);
    glBlendColor(s.blend_color[0], s.blend_color[1], s.blend_color[2], s.blend_color[3]);
    glBlendEquationSeparate(s.eq_rgb, s.eq_alpha);
    glBlendFuncSeparate(s.src_rgb, s.dst_rgb, s.src_alpha, s.dst_alpha);
    glClearColor(s.clear_color[0], s.clear_color[1], s.clear_color[2], s.clear_color[3]);
    glClearDepthf(s.clear_depth);
    glClearStencil(s.clear_stencil);
    glColorMask(s.color_mask[0], s.color_mask[1], s.color_mask[2], s.color_mask[3]);
    glCullFace(s.cull_face);
    glFrontFace(s.front_face);
    glDepthFunc(s.depth_func);
    glDepthMask(s.depth_mask);
    glDepthRangef(s.depth_range[0], s.depth_range[1]);
    glLineWidth(s.line_width);
    glPolygonOffset(s.po_factor, s.po_units);
    glSampleCoverage(s.coverage_value, s.coverage_invert);
    const bool scaled = fb_scaled(s.draw_fb);
    const Rect sc = to_scene(scaled, {s.scissor[0], s.scissor[1], s.scissor[2], s.scissor[3]});
    const Rect vp = to_scene(scaled, {s.viewport[0], s.viewport[1], s.viewport[2], s.viewport[3]});
    glScissor(sc.x, sc.y, sc.w, sc.h);
    glViewport(vp.x, vp.y, vp.w, vp.h);
    glStencilFuncSeparate(GL_FRONT, s.front.func, s.front.ref, s.front.mask);
    glStencilFuncSeparate(GL_BACK, s.back.func, s.back.ref, s.back.mask);
    glStencilMaskSeparate(GL_FRONT, s.front.writemask);
    glStencilMaskSeparate(GL_BACK, s.back.writemask);
    glStencilOpSeparate(GL_FRONT, s.front.sfail, s.front.dpfail, s.front.dppass);
    glStencilOpSeparate(GL_BACK, s.back.sfail, s.back.dpfail, s.back.dppass);
    glPixelStorei(GL_PACK_ALIGNMENT, s.pack_alignment);
    glPixelStorei(GL_UNPACK_ALIGNMENT, s.unpack_alignment);
    for (int u = 0; u < g_units_used; u++) {
        glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(u));
        glBindTexture(GL_TEXTURE_2D, frame_start_buffers ? resolve_texture(s.tex2d[u], 0) : s.tex2d[u]);
        glBindTexture(GL_TEXTURE_CUBE_MAP, frame_start_buffers ? resolve_texture(s.cube[u], 0) : s.cube[u]);
        glBindTexture(kTexture3D, s.tex3d[u]);
    }
    glActiveTexture(s.active_unit);
    for (int i = 0; i < g_attribs_used; i++) {
        const AttribState& a = s.attrib[i];
        glBindBuffer(GL_ARRAY_BUFFER, buf(a.buffer));
        glVertexAttribPointer(static_cast<GLuint>(i), a.size, a.type, a.normalized, a.stride, a.pointer);
        a.enabled ? glEnableVertexAttribArray(static_cast<GLuint>(i)) : glDisableVertexAttribArray(static_cast<GLuint>(i));
        glVertexAttrib4fv(static_cast<GLuint>(i), a.generic);
    }
    glBindBuffer(GL_ARRAY_BUFFER, buf(s.array_buffer));
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buf(s.element_buffer));
    glUseProgram(s.program);
    glBindRenderbuffer(GL_RENDERBUFFER, s.renderbuffer);
    if (s.draw_fb == s.read_fb) {
        glBindFramebuffer(GL_FRAMEBUFFER, real_fb(s.draw_fb));
    } else {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, real_fb(s.draw_fb));
        glBindFramebuffer(GL_READ_FRAMEBUFFER, real_fb(s.read_fb));
    }
}

// The context's state read back (the first frame, and a new context).
void sync_from_gl() {
    State s;
    s.blend = glIsEnabled(GL_BLEND);
    s.cull = glIsEnabled(GL_CULL_FACE);
    s.depth_test = glIsEnabled(GL_DEPTH_TEST);
    s.dither = glIsEnabled(GL_DITHER);
    s.polygon_offset = glIsEnabled(GL_POLYGON_OFFSET_FILL);
    s.alpha_coverage = glIsEnabled(GL_SAMPLE_ALPHA_TO_COVERAGE);
    s.sample_coverage = glIsEnabled(GL_SAMPLE_COVERAGE);
    s.scissor_test = glIsEnabled(GL_SCISSOR_TEST);
    s.stencil_test = glIsEnabled(GL_STENCIL_TEST);
    glGetFloatv(GL_BLEND_COLOR, s.blend_color);
    GLint v[4] = {};
    glGetIntegerv(GL_BLEND_EQUATION_RGB, v);
    s.eq_rgb = static_cast<GLenum>(v[0]);
    glGetIntegerv(GL_BLEND_EQUATION_ALPHA, v);
    s.eq_alpha = static_cast<GLenum>(v[0]);
    glGetIntegerv(GL_BLEND_SRC_RGB, v);
    s.src_rgb = static_cast<GLenum>(v[0]);
    glGetIntegerv(GL_BLEND_DST_RGB, v);
    s.dst_rgb = static_cast<GLenum>(v[0]);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, v);
    s.src_alpha = static_cast<GLenum>(v[0]);
    glGetIntegerv(GL_BLEND_DST_ALPHA, v);
    s.dst_alpha = static_cast<GLenum>(v[0]);
    glGetFloatv(GL_COLOR_CLEAR_VALUE, s.clear_color);
    glGetFloatv(GL_DEPTH_CLEAR_VALUE, &s.clear_depth);
    glGetIntegerv(GL_STENCIL_CLEAR_VALUE, &s.clear_stencil);
    glGetBooleanv(GL_COLOR_WRITEMASK, s.color_mask);
    glGetIntegerv(GL_CULL_FACE_MODE, v);
    s.cull_face = static_cast<GLenum>(v[0]);
    glGetIntegerv(GL_FRONT_FACE, v);
    s.front_face = static_cast<GLenum>(v[0]);
    glGetIntegerv(GL_DEPTH_FUNC, v);
    s.depth_func = static_cast<GLenum>(v[0]);
    glGetBooleanv(GL_DEPTH_WRITEMASK, &s.depth_mask);
    glGetFloatv(GL_DEPTH_RANGE, s.depth_range);
    glGetFloatv(GL_LINE_WIDTH, &s.line_width);
    glGetFloatv(GL_POLYGON_OFFSET_FACTOR, &s.po_factor);
    glGetFloatv(GL_POLYGON_OFFSET_UNITS, &s.po_units);
    glGetFloatv(GL_SAMPLE_COVERAGE_VALUE, &s.coverage_value);
    glGetBooleanv(GL_SAMPLE_COVERAGE_INVERT, &s.coverage_invert);
    glGetIntegerv(GL_SCISSOR_BOX, s.scissor);
    glGetIntegerv(GL_VIEWPORT, s.viewport);
    const auto face = [&](StencilFace& f, GLenum func, GLenum ref, GLenum mask, GLenum wmask, GLenum sf, GLenum df,
                          GLenum dp) {
        GLint x = 0;
        glGetIntegerv(func, &x);
        f.func = static_cast<GLenum>(x);
        glGetIntegerv(ref, &f.ref);
        glGetIntegerv(mask, &x);
        f.mask = static_cast<GLuint>(x);
        glGetIntegerv(wmask, &x);
        f.writemask = static_cast<GLuint>(x);
        glGetIntegerv(sf, &x);
        f.sfail = static_cast<GLenum>(x);
        glGetIntegerv(df, &x);
        f.dpfail = static_cast<GLenum>(x);
        glGetIntegerv(dp, &x);
        f.dppass = static_cast<GLenum>(x);
    };
    face(s.front, GL_STENCIL_FUNC, GL_STENCIL_REF, GL_STENCIL_VALUE_MASK, GL_STENCIL_WRITEMASK, GL_STENCIL_FAIL,
         GL_STENCIL_PASS_DEPTH_FAIL, GL_STENCIL_PASS_DEPTH_PASS);
    face(s.back, GL_STENCIL_BACK_FUNC, GL_STENCIL_BACK_REF, GL_STENCIL_BACK_VALUE_MASK, GL_STENCIL_BACK_WRITEMASK,
         GL_STENCIL_BACK_FAIL, GL_STENCIL_BACK_PASS_DEPTH_FAIL, GL_STENCIL_BACK_PASS_DEPTH_PASS);
    glGetIntegerv(GL_ACTIVE_TEXTURE, v);
    s.active_unit = static_cast<GLenum>(v[0]);
    for (int u = 0; u < kUnits; u++) {
        glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(u));
        glGetIntegerv(GL_TEXTURE_BINDING_2D, v);
        s.tex2d[u] = static_cast<GLuint>(v[0]);
        glGetIntegerv(GL_TEXTURE_BINDING_CUBE_MAP, v);
        s.cube[u] = static_cast<GLuint>(v[0]);
        glGetIntegerv(kTextureBinding3D, v);
        s.tex3d[u] = static_cast<GLuint>(v[0]);
        if (s.tex2d[u] != 0 || s.cube[u] != 0 || s.tex3d[u] != 0) {
            g_units_used = std::max(g_units_used, u + 1);
        }
    }
    glActiveTexture(s.active_unit);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, v);
    s.array_buffer = static_cast<GLuint>(v[0]);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, v);
    s.element_buffer = static_cast<GLuint>(v[0]);
    glGetIntegerv(GL_CURRENT_PROGRAM, v);
    s.program = static_cast<GLuint>(v[0]);
    glGetIntegerv(GL_RENDERBUFFER_BINDING, v);
    s.renderbuffer = static_cast<GLuint>(v[0]);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, v);
    s.draw_fb = static_cast<GLuint>(v[0]);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, v);
    s.read_fb = static_cast<GLuint>(v[0]);
    for (int i = 0; i < kAttribs; i++) {
        AttribState& a = s.attrib[i];
        GLint x = 0;
        glGetVertexAttribiv(static_cast<GLuint>(i), GL_VERTEX_ATTRIB_ARRAY_ENABLED, &x);
        a.enabled = x != 0;
        glGetVertexAttribiv(static_cast<GLuint>(i), GL_VERTEX_ATTRIB_ARRAY_SIZE, &a.size);
        glGetVertexAttribiv(static_cast<GLuint>(i), GL_VERTEX_ATTRIB_ARRAY_TYPE, &x);
        a.type = static_cast<GLenum>(x);
        glGetVertexAttribiv(static_cast<GLuint>(i), GL_VERTEX_ATTRIB_ARRAY_NORMALIZED, &x);
        a.normalized = x != 0 ? GL_TRUE : GL_FALSE;
        glGetVertexAttribiv(static_cast<GLuint>(i), GL_VERTEX_ATTRIB_ARRAY_STRIDE, &a.stride);
        glGetVertexAttribiv(static_cast<GLuint>(i), GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &x);
        a.buffer = static_cast<GLuint>(x);
        void* p = nullptr;
        glGetVertexAttribPointerv(static_cast<GLuint>(i), GL_VERTEX_ATTRIB_ARRAY_POINTER, &p);
        a.pointer = p;
        glGetVertexAttribfv(static_cast<GLuint>(i), GL_CURRENT_VERTEX_ATTRIB, a.generic);
        if (a.enabled || a.buffer != 0) {
            g_attribs_used = std::max(g_attribs_used, i + 1);
        }
    }
    glGetIntegerv(GL_PACK_ALIGNMENT, &s.pack_alignment);
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &s.unpack_alignment);
    g_state = s;
    while (glGetError() != GL_NO_ERROR) {
    }
    LOGI("gl: state read from the context (framebuffer %u, program %u)", s.draw_fb, s.program);
}

// ---------------------------------------------------------------------------------------------------------------
// Uniforms

void call_uniform(GLuint program, int fn, GLint loc, GLsizei count, GLboolean transpose, const void* data) {
    const auto* f = static_cast<const GLfloat*>(data);
    const auto* i = static_cast<const GLint*>(data);
    if (program == 0) {
        switch (fn) {
            case kU1f: glUniform1fv(loc, count, f); break;
            case kU2f: glUniform2fv(loc, count, f); break;
            case kU3f: glUniform3fv(loc, count, f); break;
            case kU4f: glUniform4fv(loc, count, f); break;
            case kU1i: glUniform1iv(loc, count, i); break;
            case kU2i: glUniform2iv(loc, count, i); break;
            case kU3i: glUniform3iv(loc, count, i); break;
            case kU4i: glUniform4iv(loc, count, i); break;
            case kM2: glUniformMatrix2fv(loc, count, transpose, f); break;
            case kM3: glUniformMatrix3fv(loc, count, transpose, f); break;
            case kM4: glUniformMatrix4fv(loc, count, transpose, f); break;
            default: break;
        }
        return;
    }
    switch (fn) {
        case kU1f: glProgramUniform1fv(program, loc, count, f); break;
        case kU2f: glProgramUniform2fv(program, loc, count, f); break;
        case kU3f: glProgramUniform3fv(program, loc, count, f); break;
        case kU4f: glProgramUniform4fv(program, loc, count, f); break;
        case kU1i: glProgramUniform1iv(program, loc, count, i); break;
        case kU2i: glProgramUniform2iv(program, loc, count, i); break;
        case kU3i: glProgramUniform3iv(program, loc, count, i); break;
        case kU4i: glProgramUniform4iv(program, loc, count, i); break;
        case kM2: glProgramUniformMatrix2fv(program, loc, count, transpose, f); break;
        case kM3: glProgramUniformMatrix3fv(program, loc, count, transpose, f); break;
        case kM4: glProgramUniformMatrix4fv(program, loc, count, transpose, f); break;
        default: break;
    }
}

// A value for an array of the program, from the element at `loc` on.
void on_array_uniform(Program& p, int fn, GLint loc, GLsizei count, GLboolean transpose, const void* data) {
    const auto [base, size] = p.array_of[static_cast<size_t>(loc)];
    const auto b = static_cast<size_t>(base);
    if (b >= p.uniforms.size()) {
        p.uniforms.resize(b + 1);
        p.saved_frame.resize(b + 1, -1);
    }
    const auto comps = static_cast<size_t>(kComps[fn]);
    UniformRec& r = p.uniforms[b];
    r.fn = static_cast<std::uint8_t>(fn);
    if (r.data.size() != static_cast<size_t>(size) * comps) r.data.assign(static_cast<size_t>(size) * comps, 0u);  // (GL's start)
    if (g_recording) {
        if (p.touched_frame != g_frame) {
            p.touched_frame = g_frame;
            p.start_values.clear();
            p.unset_locs.clear();
            g_touched_programs.push_back(&p);
        }
        if (p.saved_frame[b] != g_frame) {
            p.saved_frame[b] = g_frame;
            p.start_values.emplace_back(base, r);
            p.start_values.back().second.count = size;
        }
    }
    const GLsizei first = loc - base, n = std::min(count, size - first);
    r.transpose = transpose;
    r.count = first == 0 ? n : std::max(r.count, first + n);
    if (n > 0) std::memcpy(r.data.data() + static_cast<size_t>(first) * comps, data, static_cast<size_t>(n) * comps * 4u);
}

void on_uniform(int fn, GLint loc, GLsizei count, GLboolean transpose, const void* data) {
    if (loc < 0 || count <= 0 || data == nullptr) {
        return;
    }
    Program* p = g_cur_prog;
    const size_t bytes = static_cast<size_t>(count) * static_cast<size_t>(kComps[fn]) * 4u;
    if (p != nullptr && static_cast<size_t>(loc) < p->array_of.size() && p->array_of[static_cast<size_t>(loc)].second > 0) {
        on_array_uniform(*p, fn, loc, count, transpose, data);
    } else if (p != nullptr) {
        const auto l = static_cast<size_t>(loc);
        if (l >= p->uniforms.size()) {
            p->uniforms.resize(l + 1);
            p->saved_frame.resize(l + 1, -1);
        }
        if (g_recording) {
            if (p->touched_frame != g_frame) {
                p->touched_frame = g_frame;
                p->start_values.clear();
                p->unset_locs.clear();
                g_touched_programs.push_back(p);
            }
            if (p->saved_frame[l] != g_frame) {
                p->saved_frame[l] = g_frame;
                if (p->uniforms[l].count > 0) {
                    p->start_values.emplace_back(loc, p->uniforms[l]);
                } else {
                    p->unset_locs.push_back(loc);
                }
            }
        }
        UniformRec& r = p->uniforms[l];
        r.fn = static_cast<std::uint8_t>(fn);
        r.transpose = transpose;
        r.count = count;
        r.data.resize(bytes / 4);
        std::memcpy(r.data.data(), data, bytes);
    }
    if (g_recording) {
        Cmd& c = rec(kUniform);
        c.a[0] = static_cast<std::uint64_t>(fn);
        c.a[1] = static_cast<std::uint64_t>(static_cast<std::int64_t>(loc));
        c.a[2] = static_cast<std::uint64_t>(count);
        c.a[3] = transpose;
        c.p = copy_blob(data, bytes);
    }
}

// A matrix as the game's camera would make one (a perspective): its w row is not (0, 0, 0, 1).
bool perspective(const float* m) {
    const auto zero = [](float v) { return std::fabs(v) < 1e-6f; };
    const bool column_affine = zero(m[3]) && zero(m[7]) && zero(m[11]);
    const bool row_affine = zero(m[12]) && zero(m[13]) && zero(m[14]);
    return !column_affine && !row_affine;
}

// The program's draw goes through the game's camera: one of its placing matrices is a perspective.
bool camera_draw(const Program& p) {
    for (GLint loc : p.proj_locs) {
        const auto l = static_cast<size_t>(loc);
        if (l < p.uniforms.size() && p.uniforms[l].fn == kM4 && p.uniforms[l].data.size() >= 16 &&
            perspective(reinterpret_cast<const float*>(p.uniforms[l].data.data()))) {
            return true;
        }
    }
    return false;
}

// A mat4 uniform of a program, whichever program is in use (glProgramUniform where the driver has it).
void set_matrix(GLuint program, GLint loc, const float* m) {
    if (p_program_uniform_m4 != nullptr) {
        p_program_uniform_m4(program, loc, 1, GL_FALSE, m);
        return;
    }
    GLint cur = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &cur);
    glUseProgram(program);
    glUniformMatrix4fv(loc, 1, GL_FALSE, m);
    glUseProgram(static_cast<GLuint>(cur));
}

void set_vec4(GLuint program, GLint loc, const float* v) {
    GLint cur = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &cur);
    if (static_cast<GLuint>(cur) != program) glUseProgram(program);
    glUniform4fv(loc, 1, v);
    if (static_cast<GLuint>(cur) != program) glUseProgram(static_cast<GLuint>(cur));
}

// The matrices' version now (the last of the frame's).
std::uint32_t corr_version() {
    if (g_corr_dirty || g_corr_versions.empty()) {
        g_corr_dirty = false;
        CorrVersion v;
        v.m[0] = g_corr[0];
        v.m[1] = g_corr[1];
        v.fade_on = g_fade_on;
        std::copy(std::begin(g_fade), std::end(g_fade), std::begin(v.fade));
        v.serial = ++g_corr_serial;
        g_corr_versions.push_back(v);
    }
    return static_cast<std::uint32_t>(g_corr_versions.size() - 1);
}

// `version`: of the frame's matrices (an eye's only).
void set_corr(Program& p, int eye, std::uint32_t version = 0) {
    if (p.corr_loc < 0) {
        return;
    }
    const CorrVersion* v = eye < 0 || version >= g_corr_versions.size() ? nullptr : &g_corr_versions[version];
    const long key = v == nullptr ? -1 : v->serial * 2 + eye;
    if (p.corr_state == key) {
        return;
    }
    static const Mat4 identity = Mat4::identity();
    const float* m = v == nullptr ? identity.m : v->m[eye].m;
    set_matrix(p.name, p.corr_loc, m);
    p.corr_state = key;
    // the fade goes with the camera's draws alone (never the interface or a full-screen pass)
    if (p.fade_loc >= 0) {
        const long fkey = (v == nullptr || !v->fade_on) ? -1 : v->serial;
        if (p.fade_state != fkey) {
            const float off[4] = {0, 0, 0, 0};
            set_vec4(p.name, p.fade_loc, fkey < 0 ? off : v->fade);
            p.fade_state = fkey;
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------
// The camera, from a view-projection matrix: VP = P * V, V rigid, P a perspective.

struct V4 {
    float x, y, z, w;
};
inline float dot3(const V4& a, const V4& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V4 sub(const V4& a, const V4& b, float k) { return {a.x - b.x * k, a.y - b.y * k, a.z - b.z * k, a.w - b.w * k}; }
inline V4 scale(const V4& a, float k) { return {a.x * k, a.y * k, a.z * k, a.w * k}; }

bool decompose(const float* raw, Camera& out) {
    for (int tr = 0; tr < 2; tr++) {
        Mat4 vp = Mat4::from(raw);
        if (tr == 1) {
            Mat4 t;
            for (int r = 0; r < 4; r++) {
                for (int c = 0; c < 4; c++) {
                    t.at(r, c) = vp.at(c, r);
                }
            }
            vp = t;
        }
        const auto row = [&](int r) { return V4{vp.at(r, 0), vp.at(r, 1), vp.at(r, 2), vp.at(r, 3)}; };
        const V4 w = row(3);
        const float n = std::sqrt(dot3(w, w));
        if (n < 1e-6f) {
            continue;
        }
        for (int sign = 1; sign >= -1; sign -= 2) {
            const float sw = static_cast<float>(sign) * n;
            const V4 r2 = scale(w, 1.0f / sw);
            const V4 row0 = row(0), row1 = row(1), row2 = row(2);
            const float cx = dot3(row0, r2);
            const V4 u0 = sub(row0, r2, cx);
            const float sx = std::sqrt(dot3(u0, u0));
            const float cy = dot3(row1, r2);
            const V4 u1 = sub(row1, r2, cy);
            const float sy = std::sqrt(dot3(u1, u1));
            if (sx < 1e-6f || sy < 1e-6f) {
                continue;
            }
            const V4 r0 = scale(u0, 1.0f / sx);
            const V4 r1 = scale(u1, 1.0f / sy);
            if (std::fabs(dot3(r0, r1)) > 0.02f) {
                continue;
            }
            const float det = r0.x * (r1.y * r2.z - r1.z * r2.y) - r0.y * (r1.x * r2.z - r1.z * r2.x) +
                              r0.z * (r1.x * r2.y - r1.y * r2.x);
            if (det < 0.9f) {
                continue;
            }
            const float a = dot3(row2, r2);
            const V4 resid = sub(row2, r2, a);
            if (dot3(resid, resid) > 1e-4f * (a * a + 1e-6f)) {
                continue;
            }
            const float b = row2.w - a * r2.w;
            Camera c;
            c.valid = true;
            c.transposed = tr == 1;
            c.forward = sign > 0 ? 1.0f : -1.0f;
            Mat4 v = Mat4::identity();
            const V4 rows[3] = {r0, r1, r2};
            for (int r = 0; r < 3; r++) {
                v.at(r, 0) = rows[r].x;
                v.at(r, 1) = rows[r].y;
                v.at(r, 2) = rows[r].z;
                v.at(r, 3) = rows[r].w;
            }
            Mat4 p{};
            p.at(0, 0) = sx;
            p.at(0, 2) = cx;
            p.at(1, 1) = sy;
            p.at(1, 2) = cy;
            p.at(2, 2) = a;
            p.at(2, 3) = b;
            p.at(3, 2) = sw;
            c.projection = p;
            c.view = v;
            out = c;
            return true;
        }
    }
    return false;
}

void maybe_capture(const Program& p) {
    if (p.vp_loc < 0 || !g_target_screen_like) {
        return;
    }
    const auto l = static_cast<size_t>(p.vp_loc);
    if (l >= p.uniforms.size() || p.uniforms[l].fn != kM4 || p.uniforms[l].data.size() < 16) {
        return;
    }
    int w = 0, h = 0;
    target_size(g_state.draw_fb, w, h);
    const long area = static_cast<long>(w) * h;
    if (area < g_cam_area) {
        return;
    }
    // the frame's scene draws share one view-projection: split each distinct one once (0.5.1 split it for every draw)
    static float s_raw[16] = {};
    static bool s_have = false, s_ok = false;
    static Camera s_cam;
    const auto* raw = reinterpret_cast<const float*>(p.uniforms[l].data.data());
    if (!s_have || std::memcmp(raw, s_raw, sizeof s_raw) != 0) {
        std::memcpy(s_raw, raw, sizeof s_raw);
        s_have = true;
        s_ok = decompose(raw, s_cam);
    }
    Camera c = s_cam;
    if (s_ok) {
        c.frame = g_frame;
        g_cam_candidate = c;
        g_cam_area = area;
        if (g_corr_source != nullptr && g_mode == Mode::kStereo &&
            (!g_corr_cam_valid || std::memcmp(g_corr_cam.view.m, c.view.m, sizeof c.view.m) != 0 ||
             std::memcmp(g_corr_cam.projection.m, c.projection.m, sizeof c.projection.m) != 0)) {
            Mat4 corr[2] = {g_corr[0], g_corr[1]};
            if (g_corr_source(c, corr)) {
                g_corr[0] = corr[0];
                g_corr[1] = corr[1];
                g_corr_dirty = true;
            }
            g_corr_cam = c;
            g_corr_cam_valid = true;
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Draws

size_t type_size(GLenum type) {
    switch (type) {
        case GL_BYTE:
        case GL_UNSIGNED_BYTE: return 1;
        case GL_SHORT:
        case GL_UNSIGNED_SHORT:
        case GL_HALF_FLOAT:
        case 0x8D61: return 2;  // GL_HALF_FLOAT_OES
        default: return 4;
    }
}

// Copies the client arrays a recorded draw reads (vertices first..last), emitting their pointers for the replay.
void copy_client_arrays(GLint first, GLint last) {
    bool any = false;
    for (int i = 0; i < g_attribs_used; i++) {
        const AttribState& a = g_state.attrib[i];
        if (!a.enabled || a.buffer != 0 || a.pointer == nullptr) {
            continue;
        }
        const size_t elem = static_cast<size_t>(a.size) * type_size(a.type);
        const size_t stride = a.stride != 0 ? static_cast<size_t>(a.stride) : elem;
        const size_t bytes = static_cast<size_t>(last - first) * stride + elem;
        const auto* src = static_cast<const std::uint8_t*>(a.pointer) + static_cast<size_t>(first) * stride;
        auto* dst = static_cast<std::uint8_t*>(g_arena.alloc(bytes));
        std::memcpy(dst, src, bytes);
        if (!any) {
            rec2(kBindBuffer, GL_ARRAY_BUFFER, 0, 0);
            any = true;
        }
        Cmd& c = rec(kAttribPointer);
        c.a[0] = static_cast<std::uint64_t>(i);
        c.a[1] = static_cast<std::uint64_t>(a.size);
        c.a[2] = a.type;
        c.a[3] = a.normalized;
        c.a[4] = static_cast<std::uint64_t>(a.stride);
        c.a[5] = reinterpret_cast<std::uintptr_t>(dst) - static_cast<std::uintptr_t>(first) * stride;
        g_client_copies++;
    }
    if (any) {
        rec_bind_buffer(GL_ARRAY_BUFFER, g_state.array_buffer);
    }
}

bool has_client_arrays() {
    for (int i = 0; i < g_attribs_used; i++) {
        const AttribState& a = g_state.attrib[i];
        if (a.enabled && a.buffer == 0 && a.pointer != nullptr) {
            return true;
        }
    }
    return false;
}

// The vertices an element buffer's indices reach, for a draw whose vertices are in the game's memory (they are copied for
// the replay, so how many must be known). The buffer is read back once, the first time; from then on its content is kept
// as the game writes it, and each draw's range until it does. False: not known.
bool index_range(GLuint name, GLenum type, GLsizei count, std::uintptr_t offset, GLuint& lo, GLuint& hi) {
    Buffer& b = g_buffers[name];
    const size_t el = type_size(type);
    const std::uint64_t key = (static_cast<std::uint64_t>(offset) << 34) ^ (static_cast<std::uint64_t>(el) << 31) ^
                              static_cast<std::uint64_t>(count);
    const auto known = b.ranges.find(key);
    if (known != b.ranges.end()) {
        lo = known->second.first;
        hi = known->second.second;
        return true;
    }
    if (!b.cpu_valid) {
        b.cpu_wanted = true;
        if (b.size <= 0) {
            GLint size = 0;
            glGetBufferParameteriv(GL_ELEMENT_ARRAY_BUFFER, GL_BUFFER_SIZE, &size);
            b.size = size;
        }
        if (b.size <= 0 || b.mapped != nullptr) return false;
        const void* p = glMapBufferRange(GL_ELEMENT_ARRAY_BUFFER, 0, b.size, GL_MAP_READ_BIT);
        if (p == nullptr) return false;
        const auto* from = static_cast<const std::uint8_t*>(p);
        b.cpu.assign(from, from + b.size);
        glUnmapBuffer(GL_ELEMENT_ARRAY_BUFFER);
        b.cpu_valid = true;
        g_index_reads++;
    }
    if (offset + static_cast<size_t>(count) * el > b.cpu.size()) return false;
    const std::uint8_t* at = b.cpu.data() + offset;
    lo = 0xFFFFFFFFu;
    hi = 0;
    for (GLsizei k = 0; k < count; k++) {
        GLuint v = 0;
        std::memcpy(&v, at + static_cast<size_t>(k) * el, el);  // (little-endian, as Android and the PC are)
        lo = std::min(lo, v);
        hi = std::max(hi, v);
    }
    if (b.ranges.size() > 4096) b.ranges.clear();
    b.ranges[key] = {lo, hi};
    return true;
}

void mark_used() {
    mark_textures_used();
    if (g_state.element_buffer != 0) {
        buf_frame(g_state.element_buffer).used_frame = g_frame;
    }
    for (int i = 0; i < g_attribs_used; i++) {
        const AttribState& a = g_state.attrib[i];
        if (a.enabled && a.buffer != 0) {
            buf_frame(a.buffer).used_frame = g_frame;
        }
    }
}

// The interface's draws in 3D play go to the HUD's picture: alpha summed as coverage, colour premultiplied.
template <typename F>
void draw_to_hud(F draw) {
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_fbo[kHud]);
    if (g_draw_scaled) {  // (the HUD's picture is the game's own size)
        glViewport(g_state.viewport[0], g_state.viewport[1], g_state.viewport[2], g_state.viewport[3]);
        glScissor(g_state.scissor[0], g_state.scissor[1], g_state.scissor[2], g_state.scissor[3]);
    }
    if (g_state.blend) {
        glBlendFuncSeparate(g_state.src_rgb, g_state.dst_rgb, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    }
    draw();
    g_result.drew = true;
    if (g_state.blend) {
        glBlendFuncSeparate(g_state.src_rgb, g_state.dst_rgb, g_state.src_alpha, g_state.dst_alpha);
    }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, real_fb(g_state.draw_fb));
    if (g_draw_scaled) set_real_view();
    g_result.ui_draws++;
}

// 0.6.2: before a live draw of one of the game's screen-space post effects in 3D (PostKind): its amount set to its
// no-effect value (through on_uniform, so the program's record, the frame's start values and the right eye's replay
// all have it), when it is not that already. The game sets its own value again whenever it uploads it.
void quiet_post_effect(Program& p) {
    if (p.post_kind == kPostNone || p.post_loc < 0 || g_mode != Mode::kStereo) return;
    if (p.post_kind == kPostRadialBlur) {
        // the radial blur pass writes the picture; the same program's god-ray passes draw 512x512 targets
        int w = 0, h = 0;
        if (!g_target_screen_like || !target_size(g_state.draw_fb, w, h) || w * 2 < g_game_w) return;
    }
    const auto l = static_cast<size_t>(p.post_loc);
    if (l >= p.uniforms.size()) return;
    const UniformRec& r = p.uniforms[l];
    if ((r.fn != kU1f && r.fn != kU2f) || r.count <= 0 || r.data.empty()) return;  // never set: the shader's 0
    const float want = p.post_kind == kPostTwistTranslate ? 1.0f : 0.0f;
    std::uint32_t want_bits = 0;
    std::memcpy(&want_bits, &want, 4);
    bool already = true;
    for (std::uint32_t v : r.data) {
        if (v != want_bits) already = false;
    }
    if (already) return;
    float was = 0;
    std::memcpy(&was, r.data.data(), 4);
    const int fn = r.fn;
    const GLsizei count = r.count;
    const std::vector<std::uint32_t> quiet(r.data.size(), want_bits);
    call_uniform(0, fn, p.post_loc, count, GL_FALSE, quiet.data());  // the program in use is p
    on_uniform(fn, p.post_loc, count, GL_FALSE, quiet.data());
    const long n = ++g_post_quieted[p.post_kind];
    if (n == 1 || n == 10 || n == 100 || n == 1000 || n == 10000 || n == 100000) {
        LOGI("gl: the game's %s was on in 3D (%ld times so far; program %u, its amount %.3f): drawn as a copy instead",
             kPostName[p.post_kind], n, p.name, static_cast<double>(was));
    }
}

// Before a live draw: the eye's matrix set, the camera looked for. Returns the replay's flags.
std::uint16_t before_draw() {
    Program* p = g_cur_prog;
    if (p == nullptr) {
        return 0;
    }
    if (g_state.draw_fb == 0) {
        g_result.drew = true;
    }
    quiet_post_effect(*p);
    maybe_capture(*p);
    if (g_mode == Mode::kStereo && !p->ui && g_target_screen_like && camera_draw(*p)) {
        set_corr(*p, 0, corr_version());
        g_result.corrected_draws++;
        g_fb_cam_draws[g_state.draw_fb]++;
        return kFlagCorr;
    }
    if (g_mode == Mode::kStereo && !p->ui && g_target_screen_like) {  // (0.6.4: counted for the eyes' 10 s line)
        g_result.plain_draws++;
        if (g_state.depth_test) g_result.plain_depth_draws++;
    }
    set_corr(*p, -1);
    return 0;
}

// ---------------------------------------------------------------------------------------------------------------
// Replay

void copy_scene_depth(int eye, GLuint fb);

void replay_one(const Cmd& c) {
    const auto u = [&](int i) { return static_cast<GLuint>(c.a[i]); };
    const auto e = [&](int i) { return static_cast<GLenum>(c.a[i]); };
    const auto s = [&](int i) { return static_cast<GLint>(static_cast<std::int64_t>(c.a[i])); };
    const auto f = [&](int i) { return bitsf(c.a[i]); };
    switch (c.op) {
        case kActiveTexture: glActiveTexture(e(0)); break;
        case kBindTexture: glBindTexture(e(0), resolve_texture(u(1), s(2))); break;
        case kBindBuffer: glBindBuffer(e(0), resolve_buffer(u(1), s(2))); break;
        case kBindFramebuffer: glBindFramebuffer(e(0), real_fb(u(1))); break;
        case kBindRenderbuffer: glBindRenderbuffer(e(0), u(1)); break;
        case kBlendColor: glBlendColor(f(0), f(1), f(2), f(3)); break;
        case kBlendEquationSep: glBlendEquationSeparate(e(0), e(1)); break;
        case kBlendFuncSep: glBlendFuncSeparate(e(0), e(1), e(2), e(3)); break;
        case kClearColor: glClearColor(f(0), f(1), f(2), f(3)); break;
        case kClearDepth: glClearDepthf(f(0)); break;
        case kClearStencil: glClearStencil(s(0)); break;
        case kColorMask: glColorMask(c.a[0] != 0, c.a[1] != 0, c.a[2] != 0, c.a[3] != 0); break;
        case kCullFace: glCullFace(e(0)); break;
        case kDepthFunc: glDepthFunc(e(0)); break;
        case kDepthMask: glDepthMask(c.a[0] != 0); break;
        case kDepthRange: glDepthRangef(f(0), f(1)); break;
        case kEnable: glEnable(e(0)); break;
        case kDisable: glDisable(e(0)); break;
        case kFrontFace: glFrontFace(e(0)); break;
        case kLineWidth: glLineWidth(f(0)); break;
        case kPolygonOffset: glPolygonOffset(f(0), f(1)); break;
        case kSampleCoverage: glSampleCoverage(f(0), c.a[1] != 0); break;
        case kScissor: glScissor(s(0), s(1), s(2), s(3)); break;
        case kViewport: glViewport(s(0), s(1), s(2), s(3)); break;
        case kStencilFuncSep: glStencilFuncSeparate(e(0), e(1), s(2), u(3)); break;
        case kStencilMaskSep: glStencilMaskSeparate(e(0), u(1)); break;
        case kStencilOpSep: glStencilOpSeparate(e(0), e(1), e(2), e(3)); break;
        case kPixelStore: glPixelStorei(e(0), s(1)); break;
        case kUseProgram:
            glUseProgram(u(0));
            g_replay_prog = program_for(u(0), false);
            break;
        case kUniform: call_uniform(0, static_cast<int>(c.a[0]), s(1), static_cast<GLsizei>(c.a[2]), c.a[3] != 0, c.p); break;
        case kVertexAttrib4: glVertexAttrib4f(u(0), f(1), f(2), f(3), f(4)); break;
        case kAttribPointer:
            glVertexAttribPointer(u(0), s(1), e(2), c.a[3] != 0, static_cast<GLsizei>(c.a[4]),
                                  reinterpret_cast<const void*>(static_cast<std::uintptr_t>(c.a[5])));
            break;
        case kEnableAttrib: glEnableVertexAttribArray(u(0)); break;
        case kDisableAttrib: glDisableVertexAttribArray(u(0)); break;
        case kTexParami: glTexParameteri(e(0), e(1), s(2)); break;
        case kTexParamf: glTexParameterf(e(0), e(1), f(2)); break;
        case kTexParamiv: glTexParameteriv(e(0), e(1), static_cast<const GLint*>(c.p)); break;
        case kTexParamfv: glTexParameterfv(e(0), e(1), static_cast<const GLfloat*>(c.p)); break;
        case kClear:
            if ((c.flags & kFlagSkip) == 0) glClear(static_cast<GLbitfield>(c.a[0]));
            break;
        case kDrawArrays:
        case kDrawElements: {
            if ((c.flags & kFlagSkip) != 0) {
                break;
            }
            if (g_replay_prog != nullptr) {
                set_corr(*g_replay_prog, (c.flags & kFlagCorr) != 0 ? 1 : -1, c.n);
            }
            if (c.op == kDrawArrays) {
                glDrawArrays(e(0), s(1), static_cast<GLsizei>(c.a[2]));
            } else {
                glDrawElements(e(0), static_cast<GLsizei>(c.a[1]), e(2),
                               reinterpret_cast<const void*>(static_cast<std::uintptr_t>(c.a[3])));
            }
            break;
        }
        case kCopyTexImage: {
            const auto* g = static_cast<const GLint*>(c.p);
            glCopyTexImage2D(static_cast<GLenum>(g[0]), g[1], static_cast<GLenum>(g[2]), g[3], g[4], g[5], g[6], g[7]);
            break;
        }
        case kCopyTexSubImage: {
            const auto* g = static_cast<const GLint*>(c.p);
            glCopyTexSubImage2D(static_cast<GLenum>(g[0]), g[1], g[2], g[3], g[4], g[5], g[6], g[7]);
            break;
        }
        case kGenerateMipmap: glGenerateMipmap(e(0)); break;
        case kBlit: {
            const auto* g = static_cast<const GLint*>(c.p);
            glBlitFramebuffer(g[0], g[1], g[2], g[3], g[4], g[5], g[6], g[7], static_cast<GLbitfield>(g[8]),
                              static_cast<GLenum>(g[9]));
            break;
        }
        case kSceneDepth: copy_scene_depth(1, u(0)); break;
        case kFbTexture2D: glFramebufferTexture2D(e(0), e(1), e(2), u(3), s(4)); break;
        case kFbRenderbuffer: glFramebufferRenderbuffer(e(0), e(1), e(2), u(3)); break;
        case kFbTexture2DMS:
            if (r_fbtex2dms[c.n] != nullptr) {
                r_fbtex2dms[c.n](e(0), e(1), e(2), u(3), s(4), static_cast<GLsizei>(c.a[5]));
            }
            break;
        case kFbTexture3D:
            if (r_fbtex3d != nullptr) {
                r_fbtex3d(e(0), e(1), e(2), u(3), s(4), s(5));
            }
            break;
        case kInvalidate:
            glInvalidateFramebuffer(e(0), static_cast<GLsizei>(c.a[1]), static_cast<const GLenum*>(c.p));
            break;
        default: break;
    }
}

void restore_attachments() {
    for (GLuint name : g_saved_fbos) {
        auto it = g_fbos.find(name);
        if (it == g_fbos.end()) {
            continue;
        }
        glBindFramebuffer(GL_FRAMEBUFFER, name);
        static const GLenum points[kAttCount] = {GL_COLOR_ATTACHMENT0, GL_DEPTH_ATTACHMENT, GL_STENCIL_ATTACHMENT};
        for (int k = 0; k < kAttCount; k++) {
            const Attach& a = it->second.saved[k];
            if (a.kind == GL_RENDERBUFFER) {
                glFramebufferRenderbuffer(GL_FRAMEBUFFER, points[k], GL_RENDERBUFFER, a.name);
            } else if (a.kind == GL_TEXTURE && a.is3d && r_fbtex3d != nullptr) {
                r_fbtex3d(GL_FRAMEBUFFER, points[k], a.textarget, a.name, a.level, a.zoffset);
            } else if (a.kind == GL_TEXTURE && a.samples > 0 && r_fbtex2dms[0] != nullptr) {
                r_fbtex2dms[0](GL_FRAMEBUFFER, points[k], a.textarget, a.name, a.level, a.samples);
            } else if (a.kind == GL_TEXTURE) {
                glFramebufferTexture2D(GL_FRAMEBUFFER, points[k], a.textarget, a.name, a.level);
            } else {
                glFramebufferRenderbuffer(GL_FRAMEBUFFER, points[k], GL_RENDERBUFFER, 0);
            }
        }
    }
}

void restore_uniforms() {
    static const std::uint32_t zeros[16 * 64] = {};
    for (Program* p : g_touched_programs) {
        for (const auto& [loc, r] : p->start_values) {
            call_uniform(p->name, r.fn, loc, r.count, r.transpose, r.data.data());
        }
        for (GLint loc : p->unset_locs) {
            const auto l = static_cast<size_t>(loc);
            if (l < p->uniforms.size()) {
                const UniformRec& r = p->uniforms[l];
                const GLsizei n = std::min<GLsizei>(r.count, 64);
                call_uniform(p->name, r.fn, loc, n, GL_FALSE, zeros);
            }
        }
    }
}

void delete_deferred() {
    if (!g_del_buffers.empty()) {
        glDeleteBuffers(static_cast<GLsizei>(g_del_buffers.size()), g_del_buffers.data());
        g_del_buffers.clear();
    }
    if (!g_del_textures.empty()) {
        glDeleteTextures(static_cast<GLsizei>(g_del_textures.size()), g_del_textures.data());
        g_del_textures.clear();
    }
    if (!g_del_fbos.empty()) {
        glDeleteFramebuffers(static_cast<GLsizei>(g_del_fbos.size()), g_del_fbos.data());
        g_del_fbos.clear();
    }
    if (!g_del_rbs.empty()) {
        glDeleteRenderbuffers(static_cast<GLsizei>(g_del_rbs.size()), g_del_rbs.data());
        g_del_rbs.clear();
    }
    for (GLuint p : g_del_programs) {
        glDeleteProgram(p);
    }
    g_del_programs.clear();
}

// ---------------------------------------------------------------------------------------------------------------
// Shaders

// The position of `main` in "void main(" outside comments; npos: none.
size_t find_main(const std::string& s, size_t from = 0) {
    size_t i = from;
    const size_t n = s.size();
    std::string prev;  // the last word
    while (i < n) {
        const char ch = s[i];
        if (ch == '/' && i + 1 < n && s[i + 1] == '/') {
            while (i < n && s[i] != '\n') i++;
            continue;
        }
        if (ch == '/' && i + 1 < n && s[i + 1] == '*') {
            const size_t end = s.find("*/", i + 2);
            i = end == std::string::npos ? n : end + 2;
            continue;
        }
        if (std::isalpha(static_cast<unsigned char>(ch)) || ch == '_') {
            size_t j = i;
            while (j < n && (std::isalnum(static_cast<unsigned char>(s[j])) || s[j] == '_')) j++;
            const std::string word = s.substr(i, j - i);
            if (word == "main" && prev == "void") {
                size_t k = j;
                while (k < n && std::isspace(static_cast<unsigned char>(s[k]))) k++;
                if (k < n && s[k] == '(') {
                    return i;
                }
            }
            prev = word;
            i = j;
            continue;
        }
        if (!std::isspace(static_cast<unsigned char>(ch))) {
            prev.clear();
        }
        i++;
    }
    return std::string::npos;
}

// Every `void main(` renamed vr_main_: some of the game's shaders define one in each branch of an #if (colored_vp,
// GL_GenericLighting_VS/FS), and the branch that is compiled must lose its main too. False when there is none.
bool rename_mains(std::string& s) {
    bool any = false;
    size_t from = 0;
    for (;;) {
        const size_t at = find_main(s, from);
        if (at == std::string::npos) break;
        s.replace(at, 4, "vr_main_");
        from = at + 8;
        any = true;
    }
    return any;
}

std::string inject(const std::string& src) {
    if (src.find("gl_Position") == std::string::npos || src.find("vr_eye_corr") != std::string::npos) {
        return src;
    }
    std::string out = src;
    if (!rename_mains(out)) {
        return src;
    }
    out +=
        "\n"
        "uniform highp mat4 vr_eye_corr;\n"
        "void main()\n"
        "{\n"
        "    vr_main_();\n"
        "    highp vec4 vr_p = gl_Position;\n"
        "    highp vec4 vr_q = vr_eye_corr * vr_p;\n"
        "    if (vr_p.w > 0.0 && vr_p.z >= vr_p.w * 0.9999) vr_q.z = vr_q.w * (vr_p.z / vr_p.w);\n"
        "    gl_Position = vr_q;\n"
        "}\n";
    return out;
}

// A fragment shader: what is nearer the eye than the fade's start is thinned out with an ordered dither, gone at its
// end (vr_fade: x the window depth where it is gone, y where it starts, z on). The game's own work runs after.
std::string inject_fragment(const std::string& src) {
    if (src.find("vr_fade") != std::string::npos || src.find("gl_FragDepth") != std::string::npos) {
        return src;
    }
    // Only the characters' shaders get it: character_fp (every suit's effect, effects.pak character*.bdae, whose
    // uniforms alone are named Char*) and their outline pass silhouette_pass_fp (SilhouetteColor). A discard in a
    // shader costs the GPU its early depth test, so the city's and the interface's shaders are left as they are.
    if (src.find("CharDiffuseColor") == std::string::npos && src.find("SilhouetteColor") == std::string::npos) {
        return src;
    }
    std::string out = src;
    if (!rename_mains(out)) {
        return src;
    }
    // Every declaration carries its precision: the game's fragment shaders qualify each of theirs (LOWP/MEDIUMP/HIGHP
    // macros) and set no default float precision, without which an unqualified float does not compile in GLSL ES 1.00.
    out +=
        "\n"
        "#ifdef GL_FRAGMENT_PRECISION_HIGH\n"
        "#define VR_P highp\n"
        "#else\n"
        "#define VR_P mediump\n"
        "#endif\n"
        "uniform VR_P vec4 vr_fade;\n"
        "void main()\n"
        "{\n"
        "    if (vr_fade.z > 0.5 && gl_FragCoord.z < vr_fade.y) {\n"
        "        VR_P float vr_t = clamp((vr_fade.y - gl_FragCoord.z) / max(vr_fade.y - vr_fade.x, 0.0001), 0.0, 1.0);\n"
        "        VR_P vec2 vr_a = floor(mod(gl_FragCoord.xy, 4.0));\n"
        "        VR_P vec2 vr_h = floor(vr_a * 0.5);\n"
        "        VR_P vec2 vr_l = vr_a - vr_h * 2.0;\n"
        "        VR_P float vr_b = (mod(2.0 * vr_l.x + 3.0 * vr_l.y, 4.0) * 4.0 + mod(2.0 * vr_h.x + 3.0 * vr_h.y, 4.0)"
        " + 0.5) / 16.0;\n"
        "        if (vr_t >= vr_b) discard;\n"
        "    }\n"
        "    vr_main_();\n"
        "}\n";
    return out;
}

void classify(GLuint name) {
    Program* p = program_for(name, true);
    GLint linked = 0;
    glGetProgramiv(name, GL_LINK_STATUS, &linked);
    std::lock_guard<std::mutex> lock(g_programs_mutex);
    p->linked = linked != 0;
    p->ui = false;
    p->corr_loc = -1;
    p->fade_loc = -1;
    p->fade_state = -2;
    p->vp_loc = -1;
    p->bones_loc = -1;
    p->bones_size = 0;
    p->mask_loc = -1;
    p->pos_attr = p->slot_attr = p->weight_attr = -1;
    p->ui_pos = p->ui_mvp = -1;
    p->post_kind = kPostNone;
    p->post_loc = -1;
    p->proj_locs.clear();
    p->uniforms.clear();
    p->saved_frame.clear();
    p->array_of.clear();
    p->corr_state = -2;
    if (!p->linked) {
        return;
    }
    GLint count = 0;
    glGetProgramiv(name, GL_ACTIVE_UNIFORMS, &count);
    bool wvp_matrix = false, world = false, additive = false;
    std::string names;
    // the post effects' marks (PostKind)
    bool prev_vp = false, cur_vp_inv = false, previous_scene = false;
    GLint strength_loc = -1, radial_center = -1, radial_strength = -1, twist_loc = -1;
    for (GLint i = 0; i < count; i++) {
        char buf[128];
        GLsizei len = 0;
        GLint size = 0;
        GLenum type = 0;
        glGetActiveUniform(name, static_cast<GLuint>(i), sizeof buf, &len, &size, &type, buf);
        std::string n(buf, static_cast<size_t>(std::max(len, 0)));
        const size_t br = n.find('[');
        if (br != std::string::npos) {
            n.resize(br);
        }
        const GLint loc = glGetUniformLocation(name, n.c_str());
        if (n == "vr_eye_corr") {
            p->corr_loc = loc;
            continue;
        }
        if (n == "vr_fade") {
            p->fade_loc = loc;
            continue;
        }
        if (size > 1 && loc >= 0) {
            // (an array's elements are numbered on from its first: so they are on every driver seen; checked)
            const std::string last = n + "[" + std::to_string(size - 1) + "]";
            if (glGetUniformLocation(name, last.c_str()) == loc + size - 1) {
                if (p->array_of.size() < static_cast<size_t>(loc + size)) p->array_of.resize(static_cast<size_t>(loc + size), {0, 0});
                for (GLint k = 0; k < size; k++) p->array_of[static_cast<size_t>(loc + k)] = {loc, size};
            }
        }
        if (n == "BoneMatrices" && type == GL_FLOAT_MAT4) {
            p->bones_loc = loc;
            p->bones_size = size;
        }
        if (n == "WeightMask") {
            p->mask_loc = loc;
        }
        if (g_programs_logged < 400) {
            names += n;
            names += ' ';
        }
        if (n == "AdditiveColor" || n == "global_UIColorCorrectMat") {
            additive = true;
        }
        if (n == "WorldViewProjectionMatrix") {
            wvp_matrix = true;
            if (type == GL_FLOAT_MAT4 && size == 1) p->ui_mvp = loc;
        }
        if (n == "World" || n == "world" || n == "WorldMatrix") {
            world = true;
        }
        if (n == "PrevViewProj") prev_vp = true;
        if (n == "CurViewProjInv") cur_vp_inv = true;
        if (n == "PreviousSceneSampler") previous_scene = true;
        if (n == "Strength" && type == GL_FLOAT && size == 1) strength_loc = loc;
        if (n == "center" && type == GL_FLOAT_VEC2) radial_center = loc;
        if (n == "strength" && type == GL_FLOAT_VEC2 && size == 1) radial_strength = loc;
        if (n == "TwistIntensity" && type == GL_FLOAT && size == 1) twist_loc = loc;
        if (type == GL_FLOAT_MAT4 && loc >= 0) {
            std::string lower = n;
            for (char& ch : lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            const bool inverse = lower.back() == 'i' || lower.find("inv") != std::string::npos ||
                                 (lower.size() > 2 && lower.compare(lower.size() - 2, 2, "it") == 0);
            // 0.6.2: "prev" too: a past frame's matrix never places this draw's vertices. The motion blur pass's
            // PrevViewProj (a perspective) made its full-screen quad a camera draw: in 3D the eye correction moved and
            // scaled the whole picture, each eye its own way, for as long as the blur was on.
            const bool other = lower.find("light") != std::string::npos || lower.find("shadow") != std::string::npos ||
                               lower.find("bone") != std::string::npos || lower.find("prev") != std::string::npos;
            if (!inverse && !other &&
                (lower.find("proj") != std::string::npos || lower == "wvp" || lower == "mvp")) {
                p->proj_locs.push_back(loc);
            }
            if (lower == "viewprojection" || lower == "viewprojectionmatrix") {
                p->vp_loc = loc;
            }
        }
    }
    GLint attribs = 0;
    glGetProgramiv(name, GL_ACTIVE_ATTRIBUTES, &attribs);
    int ui_attribs = 0;
    GLint place_attr = -1;  // where its vertices are (Position, position, Vertex, ...)
    for (GLint i = 0; i < attribs; i++) {
        char buf[64];
        GLsizei len = 0;
        GLint size = 0;
        GLenum type = 0;
        glGetActiveAttrib(name, static_cast<GLuint>(i), sizeof buf, &len, &size, &type, buf);
        const std::string n(buf, static_cast<size_t>(std::max(len, 0)));
        if (n == "Position" || n == "Color0" || n == "TexCoord0") {
            ui_attribs++;
        }
        std::string lower = n;
        for (char& ch : lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (lower.find("pos") != std::string::npos || lower.find("vert") != std::string::npos) {
            place_attr = glGetAttribLocation(name, n.c_str());
        }
    }
    p->ui = additive || (ui_attribs == 3 && wvp_matrix && !world);
    if (p->ui) {
        p->ui_pos = place_attr;
        if (p->ui_pos < 0 || p->ui_mvp < 0) {
            TVR_LOG_LIMITED(3, kWarn, "gl: interface program %u: its sheets over the whole screen cannot be told (position %d, "
                            "matrix %d)", name, p->ui_pos, p->ui_mvp);
        }
    }
    if (prev_vp && cur_vp_inv && strength_loc >= 0) {
        p->post_kind = kPostMotionBlur;
        p->post_loc = strength_loc;
    } else if (radial_center >= 0 && radial_strength >= 0) {
        p->post_kind = kPostRadialBlur;
        p->post_loc = radial_strength;
    } else if (twist_loc >= 0) {
        p->post_kind = previous_scene ? kPostTwistTranslate : kPostTwist;
        p->post_loc = twist_loc;
    }
    if (p->post_kind != kPostNone) {
        LOGI("gl: program %u is the game's %s pass (uniform %d): in 3D it draws as an exact copy", name,
             kPostName[p->post_kind], p->post_loc);
    }
    if (p->bones_loc >= 0) {
        p->pos_attr = glGetAttribLocation(name, "position");
        p->slot_attr = glGetAttribLocation(name, "SkinIndices");
        p->weight_attr = glGetAttribLocation(name, "SkinWeights");
        if (p->pos_attr < 0 || p->slot_attr < 0 || p->weight_attr < 0 || p->pos_attr >= kAttribs ||
            p->slot_attr >= kAttribs || p->weight_attr >= kAttribs) {
            p->bones_loc = -1;  // its vertices could not be read: no arms on it
        }
    }
    if (p->corr_loc >= 0) {
        const Mat4 id = Mat4::identity();
        set_matrix(name, p->corr_loc, id.m);
        p->corr_state = -1;
    }
    if (g_programs_logged < 400) {
        g_programs_logged++;
        LOGI("gl: program %u%s%s, corr %d, %zu placing, vp %d: %s", name, p->ui ? " (interface)" : "",
             p->corr_loc < 0 ? " (no vertex matrix)" : "", p->corr_loc, p->proj_locs.size(), p->vp_loc, names.c_str());
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Spider-Man's arms (skin_ik.h): a skinned draw's vertices read back once, its palette changed for the draw

struct SkinDraw {
    const Program* p = nullptr;
    GLsizei count = 0;
    GLenum type = GL_UNSIGNED_SHORT;
    const void* indices = nullptr;
};

float half_to_float(std::uint16_t h) {
    const std::uint32_t sign = (h & 0x8000u) << 16, exp = (h >> 10) & 0x1Fu, man = h & 0x3FFu;
    std::uint32_t bits;
    if (exp == 0) {
        if (man == 0) {
            bits = sign;
        } else {
            int e = -1;
            std::uint32_t m = man;
            do {
                e++;
                m <<= 1;
            } while ((m & 0x400u) == 0);
            bits = sign | ((127 - 15 - e) << 23) | ((m & 0x3FFu) << 13);
        }
    } else if (exp == 31) {
        bits = sign | 0x7F800000u | (man << 13);
    } else {
        bits = sign | ((exp + 127 - 15) << 23) | (man << 13);
    }
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
}

// One attribute of the listed vertices, `want` components each (missing ones 0, 0, 0, 1).
bool read_attrib(int loc, const std::vector<GLuint>& verts, GLuint lo, GLuint hi, int want, std::vector<float>& out) {
    const AttribState& a = g_state.attrib[loc];
    out.assign(verts.size() * static_cast<size_t>(want), 0.0f);
    if (!a.enabled) {
        for (size_t v = 0; v < verts.size(); v++) {
            for (int c = 0; c < want; c++) out[v * want + c] = a.generic[c];
        }
        return true;
    }
    size_t el = 4;
    switch (a.type) {
        case GL_BYTE:
        case GL_UNSIGNED_BYTE: el = 1; break;
        case GL_SHORT:
        case GL_UNSIGNED_SHORT:
        case GL_HALF_FLOAT:
        case 0x8D61: el = 2; break;  // GL_HALF_FLOAT_OES
        case GL_FLOAT:
        case GL_FIXED:
        case GL_INT:
        case GL_UNSIGNED_INT: el = 4; break;
        default: return false;
    }
    const size_t stride = a.stride != 0 ? static_cast<size_t>(a.stride) : el * static_cast<size_t>(a.size);
    const auto base = reinterpret_cast<std::uintptr_t>(a.pointer);
    const std::uintptr_t first = base + static_cast<std::uintptr_t>(lo) * stride;
    const std::uintptr_t last = base + static_cast<std::uintptr_t>(hi) * stride + el * static_cast<size_t>(a.size);
    const unsigned char* window = nullptr;  // the mapped range, from `first`
    bool mapped = false;
    if (a.buffer != 0) {
        auto it = g_buffers.find(a.buffer);
        if (it != g_buffers.end() && it->second.size > 0 && last > static_cast<std::uintptr_t>(it->second.size)) {
            return false;
        }
        glBindBuffer(GL_COPY_READ_BUFFER, a.buffer);
        window = static_cast<const unsigned char*>(glMapBufferRange(GL_COPY_READ_BUFFER, static_cast<GLintptr>(first),
                                                                    static_cast<GLsizeiptr>(last - first), GL_MAP_READ_BIT));
        if (window == nullptr) {
            glBindBuffer(GL_COPY_READ_BUFFER, 0);
            return false;
        }
        mapped = true;
    } else if (a.pointer == nullptr) {
        return false;
    }
    const auto at = [&](GLuint v) -> const unsigned char* {
        const std::uintptr_t addr = base + static_cast<std::uintptr_t>(v) * stride;
        return mapped ? window + (addr - first) : reinterpret_cast<const unsigned char*>(addr);
    };
    const int comps = std::min<int>(a.size, want);
    for (size_t i = 0; i < verts.size(); i++) {
        const unsigned char* src = at(verts[i]);
        for (int c = 0; c < want; c++) {
            float v = c == 3 ? 1.0f : 0.0f;
            if (c < comps) {
                const unsigned char* q = src + c * el;
                switch (a.type) {
                    case GL_FLOAT: std::memcpy(&v, q, 4); break;
                    case GL_HALF_FLOAT:
                    case 0x8D61: {
                        std::uint16_t h;
                        std::memcpy(&h, q, 2);
                        v = half_to_float(h);
                        break;
                    }
                    case GL_UNSIGNED_BYTE: v = a.normalized ? *q / 255.0f : *q; break;
                    case GL_BYTE: {
                        const auto b = static_cast<std::int8_t>(*q);
                        v = a.normalized ? std::max(-1.0f, b / 127.0f) : b;
                        break;
                    }
                    case GL_UNSIGNED_SHORT: {
                        std::uint16_t u;
                        std::memcpy(&u, q, 2);
                        v = a.normalized ? u / 65535.0f : u;
                        break;
                    }
                    case GL_SHORT: {
                        std::int16_t u;
                        std::memcpy(&u, q, 2);
                        v = a.normalized ? std::max(-1.0f, u / 32767.0f) : u;
                        break;
                    }
                    case GL_FIXED: {
                        std::int32_t u;
                        std::memcpy(&u, q, 4);
                        v = u / 65536.0f;
                        break;
                    }
                    case GL_UNSIGNED_INT: {
                        std::uint32_t u;
                        std::memcpy(&u, q, 4);
                        v = static_cast<float>(u);
                        break;
                    }
                    case GL_INT: {
                        std::int32_t u;
                        std::memcpy(&u, q, 4);
                        v = static_cast<float>(u);
                        break;
                    }
                    default: break;
                }
            }
            out[i * want + c] = v;
        }
    }
    if (mapped) {
        glUnmapBuffer(GL_COPY_READ_BUFFER);
        glBindBuffer(GL_COPY_READ_BUFFER, 0);
    }
    return true;
}

bool read_skin(void* ctx, skin::MeshRead& out) {
    const SkinDraw& d = *static_cast<const SkinDraw*>(ctx);
    if (d.count <= 0 || d.count > 600000) return false;
    const size_t tsize = type_size(d.type);
    std::vector<GLuint> idx(static_cast<size_t>(d.count));
    const unsigned char* src = nullptr;
    bool mapped = false;
    if (g_state.element_buffer != 0) {
        src = static_cast<const unsigned char*>(glMapBufferRange(
            GL_ELEMENT_ARRAY_BUFFER, static_cast<GLintptr>(reinterpret_cast<std::uintptr_t>(d.indices)),
            static_cast<GLsizeiptr>(tsize * idx.size()), GL_MAP_READ_BIT));
        mapped = src != nullptr;
    } else {
        src = static_cast<const unsigned char*>(d.indices);
    }
    if (src == nullptr) {
        while (glGetError() != GL_NO_ERROR) {
        }
        return false;
    }
    for (size_t k = 0; k < idx.size(); k++) {
        if (tsize == 1) idx[k] = src[k];
        else if (tsize == 2) {
            std::uint16_t v;
            std::memcpy(&v, src + k * 2, 2);
            idx[k] = v;
        } else {
            std::uint32_t v;
            std::memcpy(&v, src + k * 4, 4);
            idx[k] = v;
        }
    }
    if (mapped) glUnmapBuffer(GL_ELEMENT_ARRAY_BUFFER);
    std::sort(idx.begin(), idx.end());
    idx.erase(std::unique(idx.begin(), idx.end()), idx.end());
    if (idx.empty()) return false;
    const GLuint lo = idx.front(), hi = idx.back();
    std::vector<float> pos, slot, weight;
    const bool ok = read_attrib(d.p->pos_attr, idx, lo, hi, 3, pos) && read_attrib(d.p->slot_attr, idx, lo, hi, 4, slot) &&
                    read_attrib(d.p->weight_attr, idx, lo, hi, 4, weight);
    while (glGetError() != GL_NO_ERROR) {
    }
    if (!ok) return false;
    out.pos = std::move(pos);
    out.weight = std::move(weight);
    out.slot.resize(slot.size());
    for (size_t k = 0; k < slot.size(); k++) {
        out.slot[k] = static_cast<std::uint8_t>(std::clamp(std::lround(slot[k]), 0L, 255L));
    }
    return true;
}

void rec_bones(GLint loc, GLsizei n, const float* data) {
    Cmd& c = rec(kUniform);
    c.a[0] = kM4;
    c.a[1] = static_cast<std::uint64_t>(static_cast<std::int64_t>(loc));
    c.a[2] = static_cast<std::uint64_t>(n);
    c.a[3] = GL_FALSE;
    c.p = copy_blob(data, static_cast<size_t>(n) * 64u);
}

// Before a live skinned draw in 3D: Spider-Man's arms as the player's, if this draw has his bones. Returns the
// palette's count to put back after the draw (0: nothing changed).
GLsizei pose_skin(const Program& p, GLsizei count, GLenum type, const void* indices, bool for_eyes) {
    if (p.bones_loc < 0 || static_cast<size_t>(p.bones_loc) >= p.uniforms.size()) return 0;
    skin::set_draw_for_eyes(for_eyes);  // 0.6.2: a draw the eyes do not see (the shadow map) keeps his head
    crash::Phase phase("gl: Spider-Man's arms (skin_ik: his mesh read, his palette posed)");
    const UniformRec& r = p.uniforms[static_cast<size_t>(p.bones_loc)];
    if (r.fn != kM4 || r.count < 2 || r.transpose != GL_FALSE) return 0;
    const GLsizei n = std::min<GLsizei>(r.count, 64);
    float mask[4] = {1, 1, 1, 1};
    if (p.mask_loc >= 0 && static_cast<size_t>(p.mask_loc) < p.uniforms.size()) {
        const UniformRec& m = p.uniforms[static_cast<size_t>(p.mask_loc)];
        if (m.fn == kU4f && m.data.size() >= 4) std::memcpy(mask, m.data.data(), 16);
    }
    skin::MeshKey key;
    const AttribState& pa = g_state.attrib[p.pos_attr];
    key.pos_buffer = pa.buffer;
    key.pos_offset = reinterpret_cast<std::uintptr_t>(pa.pointer);
    key.elem_buffer = g_state.element_buffer;
    key.elem_offset = reinterpret_cast<std::uintptr_t>(indices);
    key.count = count;
    SkinDraw d;
    d.p = &p;
    d.count = count;
    d.type = type;
    d.indices = indices;
    static float posed[64 * 16];
    const auto* bones = reinterpret_cast<const float*>(r.data.data());
    if (!skin::pose(key, bones, n, mask, &read_skin, &d, posed)) return 0;
    glUniformMatrix4fv(p.bones_loc, n, GL_FALSE, posed);
    rec_bones(p.bones_loc, n, posed);
    return n;
}

// After it: the game's own palette back (what the game believes is set).
void unpose_skin(const Program& p, GLsizei n) {
    const auto* bones = reinterpret_cast<const float*>(p.uniforms[static_cast<size_t>(p.bones_loc)].data.data());
    glUniformMatrix4fv(p.bones_loc, n, GL_FALSE, bones);
    rec_bones(p.bones_loc, n, bones);
}

// ---------------------------------------------------------------------------------------------------------------
// The interface's sheets over the whole screen (the red of a hit, a dimming): on the HUD's floating panel each is a
// see-through card. In 3D such a draw is left out: blended, at most 64 vertices, its shapes over 92% of the screen's
// width and height and at least half its area (so a batch of icons in the corners is none). What cannot be read cheaply
// is drawn as it is.
bool hud_sheet(const Program& p, GLenum mode, GLint first, GLsizei count, GLenum type, const void* indices, bool indexed) {
    constexpr int kMostIndices = 192, kMostVerts = 64;
    constexpr float kWhole = 0.92f * 2;
    if (!g_state.blend || count < 3 || count > kMostIndices || p.ui_pos < 0 || p.ui_pos >= kAttribs || p.ui_mvp < 0 ||
        static_cast<size_t>(p.ui_mvp) >= p.uniforms.size() ||
        (mode != GL_TRIANGLES && mode != GL_TRIANGLE_STRIP && mode != GL_TRIANGLE_FAN)) {
        return false;
    }
    const auto whole = [](const GLint* r) { return r[2] * 100 >= g_game_w * 92 && r[3] * 100 >= g_game_h * 92; };
    if (!whole(g_state.viewport) || (g_state.scissor_test && !whole(g_state.scissor))) return false;
    // its matrix: one that moves and scales, whichever way round it is given
    const UniformRec& r = p.uniforms[static_cast<size_t>(p.ui_mvp)];
    if (r.fn != kM4 || r.data.size() < 16) return false;
    Mat4 m = Mat4::from(reinterpret_cast<const float*>(r.data.data()));
    const auto zero = [&](int a, int b, int c) {
        return std::fabs(m.m[a]) < 1e-6f && std::fabs(m.m[b]) < 1e-6f && std::fabs(m.m[c]) < 1e-6f;
    };
    if (std::fabs(m.m[15] - 1) > 1e-4f) return false;
    if (!zero(3, 7, 11)) {
        if (!zero(12, 13, 14)) return false;
        for (int a = 0; a < 4; a++) {
            for (int b = a + 1; b < 4; b++) std::swap(m.at(a, b), m.at(b, a));
        }
    }
    // its vertices
    GLuint idx[kMostIndices];
    if (!indexed) {
        for (GLsizei k = 0; k < count; k++) idx[k] = static_cast<GLuint>(first + k);
    } else {
        const size_t el = type_size(type);
        const std::uint8_t* from = static_cast<const std::uint8_t*>(indices);
        if (g_state.element_buffer != 0) {
            GLuint lo = 0, hi = 0;
            const auto offset = reinterpret_cast<std::uintptr_t>(indices);
            if (!index_range(g_state.element_buffer, type, count, offset, lo, hi) || hi - lo >= kMostVerts) return false;
            const Buffer& b = g_buffers[g_state.element_buffer];
            if (!b.cpu_valid || offset + static_cast<size_t>(count) * el > b.cpu.size()) return false;
            from = b.cpu.data() + offset;
        }
        if (from == nullptr) return false;
        for (GLsizei k = 0; k < count; k++) {
            idx[k] = 0;
            std::memcpy(&idx[k], from + static_cast<size_t>(k) * el, el);
        }
    }
    const GLuint lo = *std::min_element(idx, idx + count), hi = *std::max_element(idx, idx + count);
    if (hi - lo >= kMostVerts) return false;
    const AttribState& a = g_state.attrib[p.ui_pos];
    if (!a.enabled) return false;
    static std::vector<float> read;
    const std::vector<float>* at = &read;
    Buffer* b = a.buffer != 0 ? &g_buffers[a.buffer] : nullptr;
    const std::uint64_t key = (static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(a.pointer)) << 32) ^
                              (static_cast<std::uint64_t>(lo) << 8) ^ (hi - lo) ^ (static_cast<std::uint64_t>(a.stride) << 24);
    const auto known = b != nullptr ? b->places.find(key) : decltype(b->places.find(key)){};
    if (b != nullptr && known != b->places.end()) {
        at = &known->second;
    } else {
        // (a buffer written every frame is not read back every frame: that could make the GPU wait)
        if (b != nullptr && (b->mapped != nullptr || ++b->place_reads > 16)) return false;
        std::vector<GLuint> verts;
        for (GLuint v = lo; v <= hi; v++) verts.push_back(v);
        if (!read_attrib(p.ui_pos, verts, lo, hi, 4, read)) {
            while (glGetError() != GL_NO_ERROR) {
            }
            return false;
        }
        if (b != nullptr) b->places[key] = read;
    }
    float x[kMostVerts], y[kMostVerts], x0 = 1, x1 = -1, y0 = 1, y1 = -1;
    for (GLuint v = 0; v <= hi - lo; v++) {
        const float* q = at->data() + static_cast<size_t>(v) * 4;
        x[v] = std::clamp(m.at(0, 0) * q[0] + m.at(0, 1) * q[1] + m.at(0, 2) * q[2] + m.at(0, 3) * q[3], -1.0f, 1.0f);
        y[v] = std::clamp(m.at(1, 0) * q[0] + m.at(1, 1) * q[1] + m.at(1, 2) * q[2] + m.at(1, 3) * q[3], -1.0f, 1.0f);
    }
    float area = 0;
    const GLsizei step = mode == GL_TRIANGLES ? 3 : 1;
    for (GLsizei k = 0; k + 2 < count; k += step) {
        const GLuint i0 = idx[mode == GL_TRIANGLE_FAN ? 0 : k] - lo, i1 = idx[k + 1] - lo, i2 = idx[k + 2] - lo;
        area += 0.5f * std::fabs((x[i1] - x[i0]) * (y[i2] - y[i0]) - (x[i2] - x[i0]) * (y[i1] - y[i0]));
        for (const GLuint i : {i0, i1, i2}) {
            x0 = std::min(x0, x[i]);
            x1 = std::max(x1, x[i]);
            y0 = std::min(y0, y[i]);
            y1 = std::max(y1, y[i]);
        }
    }
    if (x1 - x0 < kWhole || y1 - y0 < kWhole || area < 2.0f) return false;
    g_result.hud_sheets++;
    g_result.drew = true;
    if (g_hud_sheets++ == 0) {
        TVR_LOG_LIMITED(3, kInfo, "gl: an interface sheet over the whole screen (program %u, %d indices) left out of the HUD",
                        p.name, static_cast<int>(count));
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// The hooks

#define GL_THREAD_ONLY(...)          \
    if (!on_gl() || g_replaying) {   \
        return __VA_ARGS__;          \
    }

void h_glActiveTexture(GLenum unit) {
    glActiveTexture(unit);
    GL_THREAD_ONLY();
    g_state.active_unit = unit;
    g_units_used = std::max(g_units_used, std::min(kUnits, static_cast<int>(unit - GL_TEXTURE0) + 1));
    if (g_recording) rec2(kActiveTexture, unit);
}

void h_glBindTexture(GLenum target, GLuint tex) {
    glBindTexture(target, tex);
    GL_THREAD_ONLY();
    const int u = static_cast<int>(g_state.active_unit - GL_TEXTURE0);
    if (u >= 0 && u < kUnits) {
        if (target == GL_TEXTURE_2D) g_state.tex2d[u] = tex;
        else if (target == GL_TEXTURE_CUBE_MAP) g_state.cube[u] = tex;
        else if (target == kTexture3D) g_state.tex3d[u] = tex;
        g_units_dirty |= 1u << u;
    }
    if (g_recording) rec2(kBindTexture, target, tex, static_cast<std::uint64_t>(texture_version(tex)));
}

void h_glBindBuffer(GLenum target, GLuint buffer) {
    glBindBuffer(target, buffer);
    GL_THREAD_ONLY();
    if (target == GL_ARRAY_BUFFER) g_state.array_buffer = buffer;
    else if (target == GL_ELEMENT_ARRAY_BUFFER) g_state.element_buffer = buffer;
    if (g_recording) rec_bind_buffer(target, buffer);
}

void leaving_framebuffer(GLuint fb);

void h_glBindFramebuffer(GLenum target, GLuint fb) {
    if (!on_gl() || g_replaying) {
        glBindFramebuffer(target, fb);
        return;
    }
    if (g_recording && target != GL_READ_FRAMEBUFFER && fb != g_state.draw_fb) leaving_framebuffer(g_state.draw_fb);
    glBindFramebuffer(target, real_fb(fb));
    if (target == GL_FRAMEBUFFER || target == GL_DRAW_FRAMEBUFFER) {
        g_state.draw_fb = fb;
        update_target_kind();
        if (g_recording) open_span();
    }
    if (target == GL_FRAMEBUFFER || target == GL_READ_FRAMEBUFFER) g_state.read_fb = fb;
    if (g_recording) rec2(kBindFramebuffer, target, fb);
}

void h_glBindRenderbuffer(GLenum target, GLuint rb) {
    glBindRenderbuffer(target, rb);
    GL_THREAD_ONLY();
    g_state.renderbuffer = rb;
    if (g_recording) rec2(kBindRenderbuffer, target, rb);
}

void h_glBlendColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a) {
    glBlendColor(r, g, b, a);
    GL_THREAD_ONLY();
    g_state.blend_color[0] = r;
    g_state.blend_color[1] = g;
    g_state.blend_color[2] = b;
    g_state.blend_color[3] = a;
    if (g_recording) rec2(kBlendColor, fbits(r), fbits(g), fbits(b), fbits(a));
}

void h_glBlendEquationSeparate(GLenum rgb, GLenum alpha) {
    glBlendEquationSeparate(rgb, alpha);
    GL_THREAD_ONLY();
    g_state.eq_rgb = rgb;
    g_state.eq_alpha = alpha;
    if (g_recording) rec2(kBlendEquationSep, rgb, alpha);
}
void h_glBlendEquation(GLenum mode) { h_glBlendEquationSeparate(mode, mode); }

void h_glBlendFuncSeparate(GLenum sr, GLenum dr, GLenum sa, GLenum da) {
    glBlendFuncSeparate(sr, dr, sa, da);
    GL_THREAD_ONLY();
    g_state.src_rgb = sr;
    g_state.dst_rgb = dr;
    g_state.src_alpha = sa;
    g_state.dst_alpha = da;
    if (g_recording) rec2(kBlendFuncSep, sr, dr, sa, da);
}
void h_glBlendFunc(GLenum s, GLenum d) { h_glBlendFuncSeparate(s, d, s, d); }

void h_glClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a) {
    glClearColor(r, g, b, a);
    GL_THREAD_ONLY();
    g_state.clear_color[0] = r;
    g_state.clear_color[1] = g;
    g_state.clear_color[2] = b;
    g_state.clear_color[3] = a;
    if (g_recording) rec2(kClearColor, fbits(r), fbits(g), fbits(b), fbits(a));
}

void h_glClearDepthf(GLfloat d) {
    glClearDepthf(d);
    GL_THREAD_ONLY();
    g_state.clear_depth = d;
    if (g_recording) rec2(kClearDepth, fbits(d));
}

void h_glClearStencil(GLint s) {
    glClearStencil(s);
    GL_THREAD_ONLY();
    g_state.clear_stencil = s;
    if (g_recording) rec2(kClearStencil, static_cast<std::uint64_t>(s));
}

void h_glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a) {
    glColorMask(r, g, b, a);
    GL_THREAD_ONLY();
    g_state.color_mask[0] = r;
    g_state.color_mask[1] = g;
    g_state.color_mask[2] = b;
    g_state.color_mask[3] = a;
    if (g_recording) rec2(kColorMask, r, g, b, a);
}

void h_glCullFace(GLenum m) {
    glCullFace(m);
    GL_THREAD_ONLY();
    g_state.cull_face = m;
    if (g_recording) rec2(kCullFace, m);
}

void h_glDepthFunc(GLenum f) {
    glDepthFunc(f);
    GL_THREAD_ONLY();
    g_state.depth_func = f;
    if (g_recording) rec2(kDepthFunc, f);
}

void h_glDepthMask(GLboolean m) {
    glDepthMask(m);
    GL_THREAD_ONLY();
    g_state.depth_mask = m;
    if (g_recording) rec2(kDepthMask, m);
}

void h_glDepthRangef(GLfloat n, GLfloat f) {
    glDepthRangef(n, f);
    GL_THREAD_ONLY();
    g_state.depth_range[0] = n;
    g_state.depth_range[1] = f;
    if (g_recording) rec2(kDepthRange, fbits(n), fbits(f));
}

bool* cap_flag(GLenum cap) {
    switch (cap) {
        case GL_BLEND: return &g_state.blend;
        case GL_CULL_FACE: return &g_state.cull;
        case GL_DEPTH_TEST: return &g_state.depth_test;
        case GL_DITHER: return &g_state.dither;
        case GL_POLYGON_OFFSET_FILL: return &g_state.polygon_offset;
        case GL_SAMPLE_ALPHA_TO_COVERAGE: return &g_state.alpha_coverage;
        case GL_SAMPLE_COVERAGE: return &g_state.sample_coverage;
        case GL_SCISSOR_TEST: return &g_state.scissor_test;
        case GL_STENCIL_TEST: return &g_state.stencil_test;
        default: return nullptr;
    }
}

void h_glEnable(GLenum cap) {
    glEnable(cap);
    GL_THREAD_ONLY();
    if (bool* f = cap_flag(cap)) *f = true;
    if (g_recording) rec2(kEnable, cap);
}

void h_glDisable(GLenum cap) {
    glDisable(cap);
    GL_THREAD_ONLY();
    if (bool* f = cap_flag(cap)) *f = false;
    if (g_recording) rec2(kDisable, cap);
}

void h_glFrontFace(GLenum m) {
    glFrontFace(m);
    GL_THREAD_ONLY();
    g_state.front_face = m;
    if (g_recording) rec2(kFrontFace, m);
}

void h_glLineWidth(GLfloat w) {
    glLineWidth(w);
    GL_THREAD_ONLY();
    g_state.line_width = w;
    if (g_recording) rec2(kLineWidth, fbits(w));
}

void h_glPolygonOffset(GLfloat f, GLfloat u) {
    glPolygonOffset(f, u);
    GL_THREAD_ONLY();
    g_state.po_factor = f;
    g_state.po_units = u;
    if (g_recording) rec2(kPolygonOffset, fbits(f), fbits(u));
}

void h_glSampleCoverage(GLfloat v, GLboolean inv) {
    glSampleCoverage(v, inv);
    GL_THREAD_ONLY();
    g_state.coverage_value = v;
    g_state.coverage_invert = inv;
    if (g_recording) rec2(kSampleCoverage, fbits(v), inv);
}

void record_view() {
    const Rect v = real_viewport(), c = real_scissor();
    const auto u = [](int i) { return static_cast<std::uint64_t>(static_cast<std::int64_t>(i)); };
    rec2(kViewport, u(v.x), u(v.y), u(v.w), u(v.h));
    rec2(kScissor, u(c.x), u(c.y), u(c.w), u(c.h));
}

void h_glScissor(GLint x, GLint y, GLsizei w, GLsizei h) {
    if (!g_draw_scaled || !on_gl() || g_replaying) glScissor(x, y, w, h);
    GL_THREAD_ONLY();
    g_state.scissor[0] = x;
    g_state.scissor[1] = y;
    g_state.scissor[2] = w;
    g_state.scissor[3] = h;
    const Rect r = real_scissor();  // (the replay gets the real dots as well)
    if (g_draw_scaled) glScissor(r.x, r.y, r.w, r.h);
    if (g_recording) rec2(kScissor, static_cast<std::uint64_t>(r.x), static_cast<std::uint64_t>(r.y), static_cast<std::uint64_t>(r.w), static_cast<std::uint64_t>(r.h));
}

void h_glViewport(GLint x, GLint y, GLsizei w, GLsizei h) {
    if (!g_draw_scaled || !on_gl() || g_replaying) glViewport(x, y, w, h);
    GL_THREAD_ONLY();
    g_state.viewport[0] = x;
    g_state.viewport[1] = y;
    g_state.viewport[2] = w;
    g_state.viewport[3] = h;
    const Rect r = real_viewport();
    if (g_draw_scaled) glViewport(r.x, r.y, r.w, r.h);
    if (g_recording) rec2(kViewport, static_cast<std::uint64_t>(r.x), static_cast<std::uint64_t>(r.y), static_cast<std::uint64_t>(r.w), static_cast<std::uint64_t>(r.h));
}

template <typename F>
void stencil_faces(GLenum face, F f) {
    if (face == GL_FRONT || face == GL_FRONT_AND_BACK) f(g_state.front);
    if (face == GL_BACK || face == GL_FRONT_AND_BACK) f(g_state.back);
}

void h_glStencilFuncSeparate(GLenum face, GLenum func, GLint ref, GLuint mask) {
    glStencilFuncSeparate(face, func, ref, mask);
    GL_THREAD_ONLY();
    stencil_faces(face, [&](StencilFace& s) {
        s.func = func;
        s.ref = ref;
        s.mask = mask;
    });
    if (g_recording) rec2(kStencilFuncSep, face, func, static_cast<std::uint64_t>(ref), mask);
}
void h_glStencilFunc(GLenum func, GLint ref, GLuint mask) { h_glStencilFuncSeparate(GL_FRONT_AND_BACK, func, ref, mask); }

void h_glStencilMaskSeparate(GLenum face, GLuint mask) {
    glStencilMaskSeparate(face, mask);
    GL_THREAD_ONLY();
    stencil_faces(face, [&](StencilFace& s) { s.writemask = mask; });
    if (g_recording) rec2(kStencilMaskSep, face, mask);
}
void h_glStencilMask(GLuint mask) { h_glStencilMaskSeparate(GL_FRONT_AND_BACK, mask); }

void h_glStencilOpSeparate(GLenum face, GLenum sf, GLenum df, GLenum dp) {
    glStencilOpSeparate(face, sf, df, dp);
    GL_THREAD_ONLY();
    stencil_faces(face, [&](StencilFace& s) {
        s.sfail = sf;
        s.dpfail = df;
        s.dppass = dp;
    });
    if (g_recording) rec2(kStencilOpSep, face, sf, df, dp);
}
void h_glStencilOp(GLenum sf, GLenum df, GLenum dp) { h_glStencilOpSeparate(GL_FRONT_AND_BACK, sf, df, dp); }

void h_glPixelStorei(GLenum pname, GLint v) {
    glPixelStorei(pname, v);
    GL_THREAD_ONLY();
    if (pname == GL_PACK_ALIGNMENT) g_state.pack_alignment = v;
    if (pname == GL_UNPACK_ALIGNMENT) g_state.unpack_alignment = v;
    if (g_recording) rec2(kPixelStore, pname, static_cast<std::uint64_t>(v));
}

void h_glUseProgram(GLuint program) {
    glUseProgram(program);
    GL_THREAD_ONLY();
    g_state.program = program;
    g_cur_prog = program_for(program, false);
    if (g_recording) rec2(kUseProgram, program);
}

// Uniforms: every form becomes its vector form.
void h_glUniform1f(GLint l, GLfloat x) { glUniform1f(l, x); GL_THREAD_ONLY(); const GLfloat v[1] = {x}; on_uniform(kU1f, l, 1, GL_FALSE, v); }
void h_glUniform2f(GLint l, GLfloat x, GLfloat y) { glUniform2f(l, x, y); GL_THREAD_ONLY(); const GLfloat v[2] = {x, y}; on_uniform(kU2f, l, 1, GL_FALSE, v); }
void h_glUniform3f(GLint l, GLfloat x, GLfloat y, GLfloat z) { glUniform3f(l, x, y, z); GL_THREAD_ONLY(); const GLfloat v[3] = {x, y, z}; on_uniform(kU3f, l, 1, GL_FALSE, v); }
void h_glUniform4f(GLint l, GLfloat x, GLfloat y, GLfloat z, GLfloat w) { glUniform4f(l, x, y, z, w); GL_THREAD_ONLY(); const GLfloat v[4] = {x, y, z, w}; on_uniform(kU4f, l, 1, GL_FALSE, v); }
void h_glUniform1i(GLint l, GLint x) { glUniform1i(l, x); GL_THREAD_ONLY(); const GLint v[1] = {x}; on_uniform(kU1i, l, 1, GL_FALSE, v); }
void h_glUniform2i(GLint l, GLint x, GLint y) { glUniform2i(l, x, y); GL_THREAD_ONLY(); const GLint v[2] = {x, y}; on_uniform(kU2i, l, 1, GL_FALSE, v); }
void h_glUniform3i(GLint l, GLint x, GLint y, GLint z) { glUniform3i(l, x, y, z); GL_THREAD_ONLY(); const GLint v[3] = {x, y, z}; on_uniform(kU3i, l, 1, GL_FALSE, v); }
void h_glUniform4i(GLint l, GLint x, GLint y, GLint z, GLint w) { glUniform4i(l, x, y, z, w); GL_THREAD_ONLY(); const GLint v[4] = {x, y, z, w}; on_uniform(kU4i, l, 1, GL_FALSE, v); }
void h_glUniform1fv(GLint l, GLsizei n, const GLfloat* v) { glUniform1fv(l, n, v); GL_THREAD_ONLY(); on_uniform(kU1f, l, n, GL_FALSE, v); }
void h_glUniform2fv(GLint l, GLsizei n, const GLfloat* v) { glUniform2fv(l, n, v); GL_THREAD_ONLY(); on_uniform(kU2f, l, n, GL_FALSE, v); }
void h_glUniform3fv(GLint l, GLsizei n, const GLfloat* v) { glUniform3fv(l, n, v); GL_THREAD_ONLY(); on_uniform(kU3f, l, n, GL_FALSE, v); }
void h_glUniform4fv(GLint l, GLsizei n, const GLfloat* v) { glUniform4fv(l, n, v); GL_THREAD_ONLY(); on_uniform(kU4f, l, n, GL_FALSE, v); }
void h_glUniform1iv(GLint l, GLsizei n, const GLint* v) { glUniform1iv(l, n, v); GL_THREAD_ONLY(); on_uniform(kU1i, l, n, GL_FALSE, v); }
void h_glUniform2iv(GLint l, GLsizei n, const GLint* v) { glUniform2iv(l, n, v); GL_THREAD_ONLY(); on_uniform(kU2i, l, n, GL_FALSE, v); }
void h_glUniform3iv(GLint l, GLsizei n, const GLint* v) { glUniform3iv(l, n, v); GL_THREAD_ONLY(); on_uniform(kU3i, l, n, GL_FALSE, v); }
void h_glUniform4iv(GLint l, GLsizei n, const GLint* v) { glUniform4iv(l, n, v); GL_THREAD_ONLY(); on_uniform(kU4i, l, n, GL_FALSE, v); }
void h_glUniformMatrix2fv(GLint l, GLsizei n, GLboolean t, const GLfloat* v) { glUniformMatrix2fv(l, n, t, v); GL_THREAD_ONLY(); on_uniform(kM2, l, n, t, v); }
void h_glUniformMatrix3fv(GLint l, GLsizei n, GLboolean t, const GLfloat* v) { glUniformMatrix3fv(l, n, t, v); GL_THREAD_ONLY(); on_uniform(kM3, l, n, t, v); }
void h_glUniformMatrix4fv(GLint l, GLsizei n, GLboolean t, const GLfloat* v) { glUniformMatrix4fv(l, n, t, v); GL_THREAD_ONLY(); on_uniform(kM4, l, n, t, v); }

void on_generic(GLuint i, float x, float y, float z, float w) {
    if (i < kAttribs) {
        float* g = g_state.attrib[i].generic;
        g[0] = x;
        g[1] = y;
        g[2] = z;
        g[3] = w;
        g_attribs_used = std::max(g_attribs_used, static_cast<int>(i) + 1);
    }
    if (g_recording) {
        Cmd& c = rec(kVertexAttrib4);
        c.a[0] = i;
        c.a[1] = fbits(x);
        c.a[2] = fbits(y);
        c.a[3] = fbits(z);
        c.a[4] = fbits(w);
    }
}
void h_glVertexAttrib1f(GLuint i, GLfloat x) { glVertexAttrib1f(i, x); GL_THREAD_ONLY(); on_generic(i, x, 0, 0, 1); }
void h_glVertexAttrib2f(GLuint i, GLfloat x, GLfloat y) { glVertexAttrib2f(i, x, y); GL_THREAD_ONLY(); on_generic(i, x, y, 0, 1); }
void h_glVertexAttrib3f(GLuint i, GLfloat x, GLfloat y, GLfloat z) { glVertexAttrib3f(i, x, y, z); GL_THREAD_ONLY(); on_generic(i, x, y, z, 1); }
void h_glVertexAttrib4f(GLuint i, GLfloat x, GLfloat y, GLfloat z, GLfloat w) { glVertexAttrib4f(i, x, y, z, w); GL_THREAD_ONLY(); on_generic(i, x, y, z, w); }
void h_glVertexAttrib1fv(GLuint i, const GLfloat* v) { glVertexAttrib1fv(i, v); GL_THREAD_ONLY(); on_generic(i, v[0], 0, 0, 1); }
void h_glVertexAttrib2fv(GLuint i, const GLfloat* v) { glVertexAttrib2fv(i, v); GL_THREAD_ONLY(); on_generic(i, v[0], v[1], 0, 1); }
void h_glVertexAttrib3fv(GLuint i, const GLfloat* v) { glVertexAttrib3fv(i, v); GL_THREAD_ONLY(); on_generic(i, v[0], v[1], v[2], 1); }
void h_glVertexAttrib4fv(GLuint i, const GLfloat* v) { glVertexAttrib4fv(i, v); GL_THREAD_ONLY(); on_generic(i, v[0], v[1], v[2], v[3]); }

void h_glVertexAttribPointer(GLuint i, GLint size, GLenum type, GLboolean norm, GLsizei stride, const void* ptr) {
    glVertexAttribPointer(i, size, type, norm, stride, ptr);
    GL_THREAD_ONLY();
    if (i < kAttribs) {
        AttribState& a = g_state.attrib[i];
        a.size = size;
        a.type = type;
        a.normalized = norm;
        a.stride = stride;
        a.pointer = ptr;
        a.buffer = g_state.array_buffer;
        g_attribs_used = std::max(g_attribs_used, static_cast<int>(i) + 1);
    }
    if (g_recording) {
        Cmd& c = rec(kAttribPointer);
        c.a[0] = i;
        c.a[1] = static_cast<std::uint64_t>(size);
        c.a[2] = type;
        c.a[3] = norm;
        c.a[4] = static_cast<std::uint64_t>(stride);
        c.a[5] = reinterpret_cast<std::uintptr_t>(ptr);
    }
}

void h_glEnableVertexAttribArray(GLuint i) {
    glEnableVertexAttribArray(i);
    GL_THREAD_ONLY();
    if (i < kAttribs) {
        g_state.attrib[i].enabled = true;
        g_attribs_used = std::max(g_attribs_used, static_cast<int>(i) + 1);
    }
    if (g_recording) rec2(kEnableAttrib, i);
}

void h_glDisableVertexAttribArray(GLuint i) {
    glDisableVertexAttribArray(i);
    GL_THREAD_ONLY();
    if (i < kAttribs) g_state.attrib[i].enabled = false;
    if (g_recording) rec2(kDisableAttrib, i);
}

void h_glTexParameteri(GLenum t, GLenum p, GLint v) {
    const bool changes = !on_gl() || g_replaying || before_texture_parameter(t, p, v);
    glTexParameteri(t, p, v);
    GL_THREAD_ONLY();
    if (g_recording && changes) rec2(kTexParami, t, p, static_cast<std::uint64_t>(v));
}
void h_glTexParameterf(GLenum t, GLenum p, GLfloat v) {
    const bool changes = !on_gl() || g_replaying || before_texture_parameter(t, p, static_cast<GLint>(v));
    glTexParameterf(t, p, v);
    GL_THREAD_ONLY();
    if (g_recording && changes) rec2(kTexParamf, t, p, fbits(v));
}
void h_glTexParameteriv(GLenum t, GLenum p, const GLint* v) {
    const bool changes = !on_gl() || g_replaying || before_texture_parameter(t, p, v[0]);
    glTexParameteriv(t, p, v);
    GL_THREAD_ONLY();
    if (g_recording && changes) {
        Cmd& c = rec(kTexParamiv);
        c.a[0] = t;
        c.a[1] = p;
        c.p = copy_blob(v, p == 0x1004 ? 16 : 4);
    }
}
void h_glTexParameterfv(GLenum t, GLenum p, const GLfloat* v) {
    const bool changes = !on_gl() || g_replaying || before_texture_parameter(t, p, static_cast<GLint>(v[0]));
    glTexParameterfv(t, p, v);
    GL_THREAD_ONLY();
    if (g_recording && changes) {
        Cmd& c = rec(kTexParamfv);
        c.a[0] = t;
        c.a[1] = p;
        c.p = copy_blob(v, p == 0x1004 ? 16 : 4);
    }
}

void h_glClear(GLbitfield mask) {
    glClear(mask);
    GL_THREAD_ONLY();
    if (g_state.draw_fb == 0) {
        g_result.drew = true;
        if (g_mode == Mode::kStereo && (mask & GL_STENCIL_BUFFER_BIT) != 0 && g_fbo[kHud] != 0) {
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_fbo[kHud]);
            if (g_draw_scaled) glScissor(g_state.scissor[0], g_state.scissor[1], g_state.scissor[2], g_state.scissor[3]);
            glClear(GL_STENCIL_BUFFER_BIT);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, real_fb(0));
            if (g_draw_scaled) set_real_view();
        }
    }
    if (g_recording) rec2(kClear, mask);
}

void h_glDrawArrays(GLenum mode, GLint first, GLsizei count) {
    if (!on_gl() || g_replaying) {
        glDrawArrays(mode, first, count);
        return;
    }
    if (!g_in_frame) {
        if (g_cur_prog != nullptr) set_corr(*g_cur_prog, -1);
        glDrawArrays(mode, first, count);
        return;
    }
    Program* p = g_cur_prog;
    if (g_mode == Mode::kStereo && g_state.draw_fb == 0 && p != nullptr && p->ui) {
        if (hud_sheet(*p, mode, first, count, 0, nullptr, false)) return;
        set_corr(*p, -1);
        draw_to_hud([&] { glDrawArrays(mode, first, count); });
        return;
    }
    const std::uint16_t flags = before_draw();
    glDrawArrays(mode, first, count);
    if (g_recording && count > 0) {
        mark_used();
        if (has_client_arrays()) {
            copy_client_arrays(first, first + count - 1);
        }
        Cmd& c = rec(kDrawArrays);
        c.flags = flags;
        c.n = (flags & kFlagCorr) != 0 ? corr_version() : 0;
        c.a[0] = mode;
        c.a[1] = static_cast<std::uint64_t>(first);
        c.a[2] = static_cast<std::uint64_t>(count);
        note_span_draw(flags);
    }
}

void h_glDrawElements(GLenum mode, GLsizei count, GLenum type, const void* indices) {
    if (!on_gl() || g_replaying) {
        glDrawElements(mode, count, type, indices);
        return;
    }
    if (!g_in_frame) {
        if (g_cur_prog != nullptr) set_corr(*g_cur_prog, -1);
        glDrawElements(mode, count, type, indices);
        return;
    }
    Program* p = g_cur_prog;
    if (g_mode == Mode::kStereo && g_state.draw_fb == 0 && p != nullptr && p->ui) {
        if (hud_sheet(*p, mode, 0, count, type, indices, true)) return;
        set_corr(*p, -1);
        draw_to_hud([&] { glDrawElements(mode, count, type, indices); });
        return;
    }
    const std::uint16_t flags = before_draw();
    const GLsizei posed = g_recording && g_mode == Mode::kStereo && p != nullptr && count > 0
                              ? pose_skin(*p, count, type, indices, (flags & kFlagCorr) != 0)
                              : 0;
    glDrawElements(mode, count, type, indices);
    if (!g_recording || count <= 0) {
        return;
    }
    struct Unpose {
        const Program* p;
        GLsizei n;
        ~Unpose() {
            if (n > 0) unpose_skin(*p, n);
        }
    } unpose{p, posed};
    mark_used();
    const void* replay_indices = indices;
    const bool client_indices = g_state.element_buffer == 0 && indices != nullptr;
    if (client_indices) {
        const size_t bytes = static_cast<size_t>(count) * type_size(type);
        replay_indices = copy_blob(indices, bytes);
        if (has_client_arrays()) {
            GLuint lo = 0xFFFFFFFFu, hi = 0;
            for (GLsizei k = 0; k < count; k++) {
                GLuint v = 0;
                if (type == GL_UNSIGNED_BYTE) v = static_cast<const GLubyte*>(indices)[k];
                else if (type == GL_UNSIGNED_SHORT) v = static_cast<const GLushort*>(indices)[k];
                else v = static_cast<const GLuint*>(indices)[k];
                lo = std::min(lo, v);
                hi = std::max(hi, v);
            }
            copy_client_arrays(static_cast<GLint>(lo), static_cast<GLint>(hi));
        }
    } else if (g_state.element_buffer != 0 && has_client_arrays()) {
        GLuint lo = 0, hi = 0;
        if (index_range(g_state.element_buffer, type, count, reinterpret_cast<std::uintptr_t>(indices), lo, hi)) {
            copy_client_arrays(static_cast<GLint>(lo), static_cast<GLint>(hi));
        } else {
            g_unknown_ranges++;
        }
    }
    Cmd& c = rec(kDrawElements);
    c.flags = flags;
    c.n = (flags & kFlagCorr) != 0 ? corr_version() : 0;
    c.a[0] = mode;
    c.a[1] = static_cast<std::uint64_t>(count);
    c.a[2] = type;
    c.a[3] = reinterpret_cast<std::uintptr_t>(replay_indices);
    note_span_draw(flags);
}

void h_glCopyTexImage2D(GLenum t, GLint level, GLenum fmt, GLint x, GLint y, GLsizei w, GLsizei h, GLint border) {
    if (!on_gl() || g_replaying) {
        glCopyTexImage2D(t, level, fmt, x, y, w, h, border);
        return;
    }
    before_texture_write(t);
    if (g_recording) g_frame_targets.insert(bound_texture(t));
    const int u = static_cast<int>(g_state.active_unit - GL_TEXTURE0);
    if (t == GL_TEXTURE_2D && level == 0 && u >= 0 && u < kUnits) {
        const GLuint tex = g_state.tex2d[u];
        g_tex_size[tex] = {w, h};
        g_blank_tex.erase(tex);
        g_scaled_tex.erase(tex);
        if (fb_scaled(g_state.read_fb)) {  // the same part of the picture, in its real dots
            if (w == g_game_w && h == g_game_h) g_scaled_tex.insert(tex);
            const Rect r = to_scene(true, {x, y, w, h});
            x = r.x;
            y = r.y;
            w = r.w;
            h = r.h;
        }
    }
    glCopyTexImage2D(t, level, fmt, x, y, w, h, border);
    note_texture_level(t, level, {w, h, fmt, fmt, GL_UNSIGNED_BYTE, 0});
    if (g_recording) {
        const GLint g[8] = {static_cast<GLint>(t), level, static_cast<GLint>(fmt), x, y, w, h, border};
        Cmd& c = rec(kCopyTexImage);
        c.p = copy_blob(g, sizeof g);
    }
}

void h_glCopyTexSubImage2D(GLenum t, GLint level, GLint xo, GLint yo, GLint x, GLint y, GLsizei w, GLsizei h) {
    if (!on_gl() || g_replaying) {
        glCopyTexSubImage2D(t, level, xo, yo, x, y, w, h);
        return;
    }
    before_texture_write(t);
    if (g_recording) g_frame_targets.insert(bound_texture(t));
    const int u = static_cast<int>(g_state.active_unit - GL_TEXTURE0);
    if (reshaped() && t == GL_TEXTURE_2D && u >= 0 && u < kUnits) {
        const GLuint tex = g_state.tex2d[u];
        const bool from = fb_scaled(g_state.read_fb);
        if (from) scale_drawn_texture(tex, t, level);
        const bool to = g_scaled_tex.count(tex) != 0;
        if (from && to) {
            const Rect a = to_scene(true, {x, y, w, h}), b = to_scene(true, {xo, yo, w, h});
            x = a.x;
            y = a.y;
            xo = b.x;
            yo = b.y;
            w = std::min(a.w, b.w);
            h = std::min(a.h, b.h);
        } else if (from != to) {
            TVR_LOG_LIMITED(3, kWarn, "gl: a copy between a surface at the scene's size and one that is not (%dx%d into "
                            "texture %u): a part of it is off", w, h, tex);
        }
    }
    glCopyTexSubImage2D(t, level, xo, yo, x, y, w, h);
    if (g_recording) {
        const GLint g[8] = {static_cast<GLint>(t), level, xo, yo, x, y, w, h};
        Cmd& c = rec(kCopyTexSubImage);
        c.p = copy_blob(g, sizeof g);
    }
}

void h_glGenerateMipmap(GLenum t) {
    if (on_gl() && !g_replaying) before_texture_write(t);
    glGenerateMipmap(t);
    GL_THREAD_ONLY();
    if (const auto it = g_tex_of.find(bound_texture(t)); it != g_tex_of.end()) {
        for (auto& levels : it->second.levels) {  // every level down to a dot
            if (levels.empty()) continue;
            TexLevel v = levels[0];
            levels.resize(1);
            while (v.w > 1 || v.h > 1) {
                v.w = std::max(1, v.w / 2);
                v.h = std::max(1, v.h / 2);
                levels.push_back(v);
            }
        }
    }
    if (g_recording) rec2(kGenerateMipmap, t);
}

// The read framebuffer's depth: its format as a sized internal format (0: none, or none GLES can hold), and a line for
// the log.
GLenum read_depth_format(char* why, size_t why_size) {
    GLint type = GL_NONE;
    glGetFramebufferAttachmentParameteriv(GL_READ_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE,
                                          &type);
    if (type == GL_NONE) {
        std::snprintf(why, why_size, "the scene's framebuffer has no depth attachment");
        return 0;
    }
    GLint depth = 0, stencil = 0, comp = 0, name = 0;
    glGetFramebufferAttachmentParameteriv(GL_READ_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_FRAMEBUFFER_ATTACHMENT_DEPTH_SIZE,
                                          &depth);
    glGetFramebufferAttachmentParameteriv(GL_READ_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
                                          GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE, &comp);
    glGetFramebufferAttachmentParameteriv(GL_READ_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME,
                                          &name);
    GLint stype = GL_NONE;
    glGetFramebufferAttachmentParameteriv(GL_READ_FRAMEBUFFER, GL_STENCIL_ATTACHMENT,
                                          GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &stype);
    if (stype != GL_NONE) {
        glGetFramebufferAttachmentParameteriv(GL_READ_FRAMEBUFFER, GL_STENCIL_ATTACHMENT,
                                              GL_FRAMEBUFFER_ATTACHMENT_STENCIL_SIZE, &stencil);
    }
    GLenum format = 0;
    if (type == GL_RENDERBUFFER) {
        // a renderbuffer says its own format
        GLint bound = 0, fmt = 0;
        glGetIntegerv(GL_RENDERBUFFER_BINDING, &bound);
        glBindRenderbuffer(GL_RENDERBUFFER, static_cast<GLuint>(name));
        glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_INTERNAL_FORMAT, &fmt);
        glBindRenderbuffer(GL_RENDERBUFFER, static_cast<GLuint>(bound));
        format = static_cast<GLenum>(fmt);
    }
    if (format != GL_DEPTH_COMPONENT16 && format != GL_DEPTH_COMPONENT24 && format != GL_DEPTH_COMPONENT32F &&
        format != GL_DEPTH24_STENCIL8 && format != GL_DEPTH32F_STENCIL8) {
        // a texture (or a renderbuffer of an unsized format): from its sizes
        if (comp == GL_FLOAT) format = stencil > 0 ? GL_DEPTH32F_STENCIL8 : GL_DEPTH_COMPONENT32F;
        else if (depth <= 16) format = GL_DEPTH_COMPONENT16;
        else if (depth <= 24) format = stencil > 0 ? GL_DEPTH24_STENCIL8 : GL_DEPTH_COMPONENT24;
        else format = 0;
    }
    std::snprintf(why, why_size, "the scene's depth: a %s, %d bits%s%s, stencil %d (format 0x%x)",
                  type == GL_RENDERBUFFER ? "renderbuffer" : "texture", depth, comp == GL_FLOAT ? " float" : "",
                  "", stencil, format);
    return format;
}

// The depth of the framebuffer bound for drawing (single-sampled: a resolved scene, or one drawn without anti-aliasing)
// copied for eye `eye` at half its size. The game's bindings are as they were after. `fb`: the game's name for it.
void copy_scene_depth(int eye, GLuint fb) {
    if (g_depth_off || eye < 0 || eye > 1) return;
    GLint read_bound = 0, draw_bound = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_bound);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw_bound);
    if (draw_bound == 0) return;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(draw_bound));
    GLuint att = 0;
    if (auto it = g_fbos.find(fb); it != g_fbos.end()) att = it->second.att[kAttDepth].name;
    char why[200] = "as before";
    if (g_depth_from_format == 0 || g_depth_from_fb != fb || g_depth_from_att != att) {
        g_depth_from_format = read_depth_format(why, sizeof why);
        g_depth_from_fb = fb;
        g_depth_from_att = att;
        if (g_depth_from_format != 0 && !g_depth_told) {
            g_depth_told = true;
            LOGI("gl: the scene's depth is copied from framebuffer %u for the hands' touch and the motion (%s)", fb, why);
        }
    }
    const GLenum format = g_depth_from_format;
    if (format == 0) {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(read_bound));
        if (++g_depth_fails == 3) {
            g_depth_off = true;
            LOGW("gl: the scene has no depth to copy (%s): the hands touch nothing and the headset makes no frames "
                 "between", why);
        }
        return;
    }
    DepthCopy& d = g_depth_of[eye];
    const bool scaled = fb_scaled(fb);
    const int full_w = scaled ? scene_w() : g_game_w, full_h = scaled ? scene_h() : g_game_h;
    const int w = std::max(2, full_w / 2), h = std::max(2, full_h / 2);
    if (d.tex == 0 || d.format != format || d.w != w || d.h != h) {
        GLint tex_bound = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex_bound);
        if (d.fbo != 0) glDeleteFramebuffers(1, &d.fbo);
        if (d.tex != 0) glDeleteTextures(1, &d.tex);
        d = DepthCopy{};
        glGenTextures(1, &d.tex);
        glBindTexture(GL_TEXTURE_2D, d.tex);
        glTexStorage2D(GL_TEXTURE_2D, 1, format, w, h);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_NONE);
        glGenFramebuffers(1, &d.fbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, d.fbo);
        const bool has_stencil = format == GL_DEPTH24_STENCIL8 || format == GL_DEPTH32F_STENCIL8;
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, has_stencil ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT,
                               GL_TEXTURE_2D, d.tex, 0);
        const GLenum none = GL_NONE;
        glDrawBuffers(1, &none);
        const GLenum status = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(tex_bound));
        d.format = format;
        d.w = w;
        d.h = h;
        if (status != GL_FRAMEBUFFER_COMPLETE) {
            g_depth_off = true;
            LOGW("gl: the depth's copy is an incomplete framebuffer (0x%x, format 0x%x): off", status, format);
        }
    }
    const bool check = g_depth_copies < 16;
    if (check) {
        while (glGetError() != GL_NO_ERROR) {
        }
    }
    if (!g_depth_off) {
        const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
        if (scissor) glDisable(GL_SCISSOR_TEST);  // (it would clip the copy)
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, d.fbo);
        glBlitFramebuffer(0, 0, full_w, full_h, 0, 0, w, h, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
        if (scissor) glEnable(GL_SCISSOR_TEST);
        const GLenum err = check ? glGetError() : GL_NO_ERROR;
        g_depth_copies++;
        if (err == GL_NO_ERROR) {
            d.frame = g_frame;
        } else if (++g_depth_fails == 3) {
            g_depth_off = true;
            LOGW("gl: the scene's depth cannot be copied (0x%x, format 0x%x, framebuffer %u): the hands touch nothing "
                 "and the headset makes no frames between", err, format, fb);
        }
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(read_bound));
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(draw_bound));
}

// The scene is whole in the framebuffer now bound for drawing (`fb`, `draws` camera draws in it so far): its depth kept
// for the left eye, and for the right one in the replay. Not twice for the same draws.
void scene_depth_here(GLuint fb, GLuint drawn_in) {
    if (g_want_depth == 0 || g_depth_off || !g_recording) return;
    const auto n = g_fb_cam_draws.find(drawn_in);
    if (n == g_fb_cam_draws.end() || n->second < 8) return;  // not the scene
    int& seen = g_depth_seen[drawn_in];
    if (seen == n->second) return;
    seen = n->second;
    copy_scene_depth(0, fb);
    if (g_want_depth > 1) rec2(kSceneDepth, fb);
}

// A framebuffer left for another: the scene drawn without anti-aliasing (in a texture of the game's, no resolve) has
// its depth kept here.
void leaving_framebuffer(GLuint fb) {
    if (g_want_depth == 0 || g_depth_off || fb == 0) return;
    const auto n = g_fb_cam_draws.find(fb);
    if (n == g_fb_cam_draws.end() || n->second < 8) return;
    const auto it = g_fbos.find(fb);
    if (it == g_fbos.end()) return;
    const Attach& c = it->second.att[kAttColor];
    if (c.kind != GL_TEXTURE || c.samples > 1 || it->second.att[kAttDepth].kind == 0) return;
    int w = 0, h = 0;
    if (!size_of(c, w, h) || w != g_game_w || h != g_game_h) return;
    scene_depth_here(fb, fb);
}

void h_glBlitFramebuffer(GLint a, GLint b, GLint c0, GLint d, GLint e, GLint f, GLint g, GLint h, GLbitfield mask, GLenum filter) {
    if (!on_gl() || g_replaying) {
        glBlitFramebuffer(a, b, c0, d, e, f, g, h, mask, filter);
        return;
    }
    const bool from = fb_scaled(g_state.read_fb), to = fb_scaled(g_state.draw_fb);
    GLint v[10] = {a, b, c0, d, e, f, g, h, static_cast<GLint>(mask), static_cast<GLint>(filter)};
    const auto corners = [&](GLint* p) {  // (two corners, either way round)
        const Rect r0 = to_scene(true, {p[0], p[1], 0, 0}), r1 = to_scene(true, {p[2], p[3], 0, 0});
        p[0] = r0.x;
        p[1] = r0.y;
        p[2] = r1.x;
        p[3] = r1.y;
    };
    if (from) corners(v);
    if (to) corners(v + 4);
    if (from != to && mask == GL_COLOR_BUFFER_BIT) v[9] = GL_LINEAR;
    glBlitFramebuffer(v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], mask, static_cast<GLenum>(v[9]));
    if (g_state.draw_fb == 0) g_result.drew = true;
    if (g_recording) {
        Cmd& c = rec(kBlit);
        c.p = copy_blob(v, sizeof v);
        add_fb_targets(g_state.draw_fb);
    }
    // RedMemories' anti-aliased scene resolved into the game's own framebuffer (their ms_resolve: colour and depth, the
    // whole of it): its depth is single-sampled there now
    constexpr GLbitfield both = GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT;
    if ((mask & both) == both && g_state.read_fb != 0 && g_state.draw_fb != 0 && e == 0 && f == 0 && g == g_game_w &&
        h == g_game_h) {
        scene_depth_here(g_state.draw_fb, g_state.read_fb);
    }
}

int attach_index(GLenum point) {
    switch (point) {
        case GL_COLOR_ATTACHMENT0: return kAttColor;
        case GL_DEPTH_ATTACHMENT: return kAttDepth;
        case GL_STENCIL_ATTACHMENT: return kAttStencil;
        default: return -1;
    }
}

// The bound framebuffer's attachment changes: kept for the replay first.
void on_attach(GLenum target, GLenum point, const Attach& a) {
    const GLuint game = target == GL_READ_FRAMEBUFFER ? g_state.read_fb : g_state.draw_fb;
    if (game == 0) {
        return;
    }
    Fbo& f = g_fbos[game];
    if (g_recording && f.saved_frame != g_frame) {
        f.saved_frame = g_frame;
        std::copy(std::begin(f.att), std::end(f.att), std::begin(f.saved));
        g_saved_fbos.push_back(game);
    }
    if (point == GL_DEPTH_STENCIL_ATTACHMENT) {
        f.att[kAttDepth] = a;
        f.att[kAttStencil] = a;
    } else {
        const int k = attach_index(point);
        if (k >= 0) f.att[k] = a;
    }
    if (game == g_state.draw_fb) update_target_kind();
    if (g_recording && a.kind == GL_TEXTURE && a.name != 0) g_frame_targets.insert(a.name);
}

void h_glFramebufferTexture2D(GLenum target, GLenum point, GLenum textarget, GLuint tex, GLint level) {
    if (on_gl() && !g_replaying) scale_drawn_texture(tex, textarget, level);
    glFramebufferTexture2D(target, point, textarget, tex, level);
    GL_THREAD_ONLY();
    Attach a;
    a.kind = tex != 0 ? GL_TEXTURE : 0;
    a.name = tex;
    a.textarget = textarget;
    a.level = level;
    on_attach(target, point, a);
    if (g_recording) {
        Cmd& c = rec(kFbTexture2D);
        c.a[0] = target;
        c.a[1] = point;
        c.a[2] = textarget;
        c.a[3] = tex;
        c.a[4] = static_cast<std::uint64_t>(level);
    }
}

void h_glFramebufferRenderbuffer(GLenum target, GLenum point, GLenum rbtarget, GLuint rb) {
    glFramebufferRenderbuffer(target, point, rbtarget, rb);
    GL_THREAD_ONLY();
    Attach a;
    a.kind = rb != 0 ? GL_RENDERBUFFER : 0;
    a.name = rb;
    on_attach(target, point, a);
    if (g_recording) rec2(kFbRenderbuffer, target, point, rbtarget, rb);
}

template <int K>
void h_fbtex2dms(GLenum target, GLenum point, GLenum textarget, GLuint tex, GLint level, GLsizei samples) {
    if (on_gl() && !g_replaying) scale_drawn_texture(tex, textarget, level);
    r_fbtex2dms[K](target, point, textarget, tex, level, samples);
    GL_THREAD_ONLY();
    Attach a;
    a.kind = tex != 0 ? GL_TEXTURE : 0;
    a.name = tex;
    a.textarget = textarget;
    a.level = level;
    a.samples = samples;
    on_attach(target, point, a);
    if (g_recording) {
        Cmd& c = rec(kFbTexture2DMS);
        c.n = K;
        c.a[0] = target;
        c.a[1] = point;
        c.a[2] = textarget;
        c.a[3] = tex;
        c.a[4] = static_cast<std::uint64_t>(level);
        c.a[5] = static_cast<std::uint64_t>(samples);
    }
}

void h_fbtex3d(GLenum target, GLenum point, GLenum textarget, GLuint tex, GLint level, GLint z) {
    r_fbtex3d(target, point, textarget, tex, level, z);
    GL_THREAD_ONLY();
    Attach a;
    a.kind = tex != 0 ? GL_TEXTURE : 0;
    a.name = tex;
    a.textarget = textarget;
    a.level = level;
    a.zoffset = z;
    a.is3d = true;
    on_attach(target, point, a);
    if (g_recording) {
        Cmd& c = rec(kFbTexture3D);
        c.a[0] = target;
        c.a[1] = point;
        c.a[2] = textarget;
        c.a[3] = tex;
        c.a[4] = static_cast<std::uint64_t>(level);
        c.a[5] = static_cast<std::uint64_t>(z);
    }
}

// Read back at the game's own size: from a picture at the scene's, through the flat one.
void h_glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum fmt, GLenum type, void* to) {
    if (!on_gl() || g_replaying || !fb_scaled(g_state.read_fb) || g_fbo[kFlatTarget] == 0) {
        glReadPixels(x, y, w, h, fmt, type, to);
        return;
    }
    const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
    if (scissor) glDisable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_fbo[kFlatTarget]);
    glBlitFramebuffer(0, 0, scene_w(), scene_h(), 0, 0, g_game_w, g_game_h, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, g_fbo[kFlatTarget]);
    glReadPixels(x, y, w, h, fmt, type, to);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, real_fb(g_state.read_fb));
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, real_fb(g_state.draw_fb));
    if (scissor) glEnable(GL_SCISSOR_TEST);
}

void h_glTexImage2D(GLenum t, GLint level, GLint ifmt, GLsizei w, GLsizei h, GLint border, GLenum fmt, GLenum type, const void* data) {
    if (on_gl() && !g_replaying) before_texture_write(t);
    glTexImage2D(t, level, ifmt, w, h, border, fmt, type, data);
    GL_THREAD_ONLY();
    note_texture_level(t, level, {w, h, static_cast<GLenum>(ifmt), fmt, type, 0});
    const int u = static_cast<int>(g_state.active_unit - GL_TEXTURE0);
    if (t == GL_TEXTURE_2D && level == 0 && u >= 0 && u < kUnits) {
        const GLuint tex = g_state.tex2d[u];
        g_tex_size[tex] = {w, h};
        const bool was = g_scaled_tex.erase(tex) != 0;
        g_blank_tex.erase(tex);
        if (tex != 0 && data == nullptr && border == 0 && w == g_game_w && h == g_game_h) {
            g_blank_tex[tex] = {ifmt, fmt, type};
            if (was) scale_drawn_texture(tex, GL_TEXTURE_2D, 0);  // (it is drawn into already)
        }
        update_target_kind();
    }
}

void h_glTexSubImage2D(GLenum t, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum fmt, GLenum type, const void* data) {
    if (on_gl() && !g_replaying) {
        before_texture_write(t);
        if (t == GL_TEXTURE_2D) g_blank_tex.erase(bound_texture(t));  // (filled by the game, not drawn into)
    }
    glTexSubImage2D(t, level, x, y, w, h, fmt, type, data);
}

void h_glCompressedTexImage2D(GLenum t, GLint level, GLenum ifmt, GLsizei w, GLsizei h, GLint border, GLsizei bytes, const void* data) {
    if (on_gl() && !g_replaying) before_texture_write(t);
    glCompressedTexImage2D(t, level, ifmt, w, h, border, bytes, data);
    GL_THREAD_ONLY();
    note_texture_level(t, level, {w, h, ifmt, 0, 0, bytes});
    if (t == GL_TEXTURE_2D && level == 0) {
        const GLuint tex = bound_texture(t);
        g_tex_size[tex] = {w, h};
        g_blank_tex.erase(tex);
        g_scaled_tex.erase(tex);
    }
}

void h_glCompressedTexSubImage2D(GLenum t, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum fmt, GLsizei bytes, const void* data) {
    if (on_gl() && !g_replaying) before_texture_write(t);
    glCompressedTexSubImage2D(t, level, x, y, w, h, fmt, bytes, data);
}

// A renderbuffer is only ever drawn into: one of the game's screen size is made at the scene's.
bool scale_renderbuffer(const RbMade& how, GLsizei w, GLsizei h) {
    if (!on_gl() || g_replaying || g_state.renderbuffer == 0) return false;
    const bool screen = w == g_game_w && h == g_game_h;
    if (screen) g_rb_made[g_state.renderbuffer] = how;
    else g_rb_made.erase(g_state.renderbuffer);
    if (screen && reshaped()) {
        g_scaled_rb.insert(g_state.renderbuffer);
        return true;
    }
    g_scaled_rb.erase(g_state.renderbuffer);
    return false;
}

// The surfaces the game made at its screen's size before the scene's was known (its resize() comes before the headset
// starts): made again at it. Between frames, and they hold nothing yet that a frame does not draw again.
void scale_made_surfaces() {
    std::vector<std::pair<GLuint, Attach>> drawn;
    for (const auto& [fb, f] : g_fbos) {
        for (const Attach& a : f.att) {
            if (a.kind == GL_TEXTURE && a.name != 0 && !a.is3d) drawn.emplace_back(fb, a);
        }
    }
    for (const auto& [fb, a] : drawn) scale_drawn_texture(a.name, a.textarget, a.level);
    GLint bound = 0;
    glGetIntegerv(GL_RENDERBUFFER_BINDING, &bound);
    int made = 0;
    for (const auto& [rb, how] : g_rb_made) {
        if (g_scaled_rb.count(rb) != 0) continue;
        glBindRenderbuffer(GL_RENDERBUFFER, rb);
        if (how.ms < 0) glRenderbufferStorage(GL_RENDERBUFFER, how.format, scene_w(), scene_h());
        else r_rbms[how.ms](GL_RENDERBUFFER, how.samples, how.format, scene_w(), scene_h());
        g_scaled_rb.insert(rb);
        made++;
    }
    glBindRenderbuffer(GL_RENDERBUFFER, static_cast<GLuint>(bound));
    if (made > 0) LOGI("gl: %d screen-sized renderbuffers made again at %dx%d", made, scene_w(), scene_h());
    update_scale();
}

void h_glRenderbufferStorage(GLenum t, GLenum fmt, GLsizei w, GLsizei h) {
    const bool scaled = scale_renderbuffer({-1, 0, fmt}, w, h);
    glRenderbufferStorage(t, fmt, scaled ? scene_w() : w, scaled ? scene_h() : h);
    GL_THREAD_ONLY();
    g_rb_size[g_state.renderbuffer] = {w, h};
    update_target_kind();
}

template <int K>
void h_rbms(GLenum t, GLsizei samples, GLenum fmt, GLsizei w, GLsizei h) {
    const bool scaled = scale_renderbuffer({K, samples, fmt}, w, h);
    r_rbms[K](t, samples, fmt, scaled ? scene_w() : w, scaled ? scene_h() : h);
    GL_THREAD_ONLY();
    g_rb_size[g_state.renderbuffer] = {w, h};
    update_target_kind();
}

void h_glBufferData(GLenum target, GLsizeiptr size, const void* data, GLenum usage) {
    if (!on_gl() || g_replaying) {
        glBufferData(target, size, data, usage);
        return;
    }
    before_buffer_write(target);
    glBufferData(target, size, data, usage);
    const GLuint name = target == GL_ARRAY_BUFFER ? g_state.array_buffer
                        : target == GL_ELEMENT_ARRAY_BUFFER ? g_state.element_buffer
                                                              : 0;
    if (name != 0) {
        Buffer& b = g_buffers[name];
        b.size = size;
        b.usage = usage;
        b.mapped = nullptr;
        b.ranges.clear();
        b.cpu_valid = b.cpu_wanted && size > 0;
        if (b.cpu_valid) {
            const auto* from = static_cast<const std::uint8_t*>(data);
            if (from != nullptr) b.cpu.assign(from, from + size);
            else b.cpu.assign(static_cast<size_t>(size), 0);
        }
        skin::forget_buffer(name);
    }
}

// The buffer bound for indices, about to be written, if index_range keeps anything of it.
Buffer* written_indices(GLenum target) {
    if (target != GL_ELEMENT_ARRAY_BUFFER || g_state.element_buffer == 0) return nullptr;
    const auto it = g_buffers.find(g_state.element_buffer);
    if (it == g_buffers.end() || !it->second.cpu_wanted) return nullptr;
    it->second.ranges.clear();
    return &it->second;
}

void h_glBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const void* data) {
    if (on_gl() && !g_replaying) {
        before_buffer_write(target);
        if (Buffer* b = written_indices(target)) {
            if (b->cpu_valid && offset >= 0 && size >= 0 && static_cast<size_t>(offset + size) <= b->cpu.size()) {
                std::memcpy(b->cpu.data() + offset, data, static_cast<size_t>(size));
            }
        }
    }
    glBufferSubData(target, offset, size, data);
}

void* h_map(GLenum target, GLenum access) {
    if (on_gl() && !g_replaying && access == kWriteOnly) {
        before_buffer_write(target);
    }
    void* p = r_map(target, access);
    if (on_gl() && !g_replaying) {
        if (Buffer* b = written_indices(target)) b->mapped = p;
    }
    return p;
}

GLboolean h_unmap(GLenum target) {
    if (on_gl() && !g_replaying) {
        Buffer* b = written_indices(target);
        if (b != nullptr && b->mapped != nullptr) {  // what the game wrote, taken from where it wrote it: no wait for the GPU
            if (b->cpu_valid) std::memcpy(b->cpu.data(), b->mapped, b->cpu.size());
            b->mapped = nullptr;
        }
    }
    return r_unmap(target);
}

// A buffer the game deletes while it is bound is unbound at once (GL's rule), also from the attributes reading it: the
// game counts on it and gives its next arrays from its own memory without binding 0 first. Keeping the dead name bound
// made those pointers offsets into it, and apply_state's bind of it a new, empty buffer of that name.
void unbind_deleted_buffer(GLuint name) {
    if (name == 0) return;
    bool bound = false;
    if (g_state.array_buffer == name) {
        bound = true;
        g_state.array_buffer = 0;
        if (g_recording) {  // (the real delete waits for the replay)
            glBindBuffer(GL_ARRAY_BUFFER, 0);
            rec_bind_buffer(GL_ARRAY_BUFFER, 0);
        }
    }
    if (g_state.element_buffer == name) {
        bound = true;
        g_state.element_buffer = 0;
        if (g_recording) {
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
            rec_bind_buffer(GL_ELEMENT_ARRAY_BUFFER, 0);
        }
    }
    for (AttribState& a : g_state.attrib) {
        if (a.buffer != name) continue;
        bound = true;
        a.buffer = 0;
        a.pointer = nullptr;  // (an offset into nothing: no memory of the game's to copy)
    }
    if (bound) g_bound_deletes++;
}

void h_glDeleteBuffers(GLsizei n, const GLuint* names) {
    if (!on_gl() || !g_recording) {
        glDeleteBuffers(n, names);
        if (on_gl()) {
            for (GLsizei i = 0; i < n; i++) {
                unbind_deleted_buffer(names[i]);
                g_buffers.erase(names[i]);
                skin::forget_buffer(names[i]);
            }
        }
        return;
    }
    for (GLsizei i = 0; i < n; i++) {
        unbind_deleted_buffer(names[i]);
        g_del_buffers.push_back(names[i]);
    }
}

void forget_texture(GLuint t) {
    g_tex_size.erase(t);
    g_blank_tex.erase(t);
    g_scaled_tex.erase(t);
    if (!g_recording) g_tex_of.erase(t);  // (else after the replay, which may need its copies)
    bool bound = false;
    for (int u = 0; u < kUnits; u++) {
        const auto unbind = [&](GLuint& now, GLenum target) {
            if (now != t || t == 0) return;
            now = 0;
            bound = true;
            if (!g_recording) return;
            // (the real delete waits for the replay: what it would unbind is unbound here)
            glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(u));
            glBindTexture(target, 0);
            rec2(kActiveTexture, GL_TEXTURE0 + static_cast<GLenum>(u));
            rec2(kBindTexture, target, 0);
        };
        unbind(g_state.tex2d[u], GL_TEXTURE_2D);
        unbind(g_state.cube[u], GL_TEXTURE_CUBE_MAP);
        unbind(g_state.tex3d[u], kTexture3D);
    }
    if (!bound) return;
    g_bound_deletes++;
    if (g_recording) {
        glActiveTexture(g_state.active_unit);
        rec2(kActiveTexture, g_state.active_unit);
    }
}

void h_glDeleteTextures(GLsizei n, const GLuint* names) {
    if (!on_gl()) {
        glDeleteTextures(n, names);
        return;
    }
    for (GLsizei i = 0; i < n; i++) {
        forget_texture(names[i]);
        if (g_recording) g_del_textures.push_back(names[i]);
    }
    if (!g_recording) glDeleteTextures(n, names);
}

void h_glDeleteFramebuffers(GLsizei n, const GLuint* names) {
    if (!on_gl()) {
        glDeleteFramebuffers(n, names);
        return;
    }
    for (GLsizei i = 0; i < n; i++) {
        const GLuint f = names[i];
        if (f == 0) continue;
        if (!g_recording) g_fbos.erase(f);  // (else after the replay: its attachments at the frame's start are put back)
        if (g_state.draw_fb == f || g_state.read_fb == f) {
            if (g_state.draw_fb == f) g_state.draw_fb = 0;
            if (g_state.read_fb == f) g_state.read_fb = 0;
            glBindFramebuffer(GL_FRAMEBUFFER, real_fb(0));
            update_target_kind();
            if (g_recording) rec2(kBindFramebuffer, GL_FRAMEBUFFER, 0);
        }
        if (g_recording) g_del_fbos.push_back(f);
    }
    if (!g_recording) glDeleteFramebuffers(n, names);
}

void h_glDeleteRenderbuffers(GLsizei n, const GLuint* names) {
    if (!on_gl()) {
        glDeleteRenderbuffers(n, names);
        return;
    }
    for (GLsizei i = 0; i < n; i++) {
        g_rb_size.erase(names[i]);
        g_scaled_rb.erase(names[i]);
        g_rb_made.erase(names[i]);
        if (g_state.renderbuffer == names[i]) g_state.renderbuffer = 0;
        if (g_recording) g_del_rbs.push_back(names[i]);
    }
    if (!g_recording) glDeleteRenderbuffers(n, names);
}

void h_glDeleteProgram(GLuint name) {
    if (on_gl() && g_recording) {
        g_del_programs.push_back(name);
        return;
    }
    glDeleteProgram(name);
}

void h_glShaderSource(GLuint shader, GLsizei count, const GLchar* const* strings, const GLint* lengths) {
    GLint type = 0;
    glGetShaderiv(shader, GL_SHADER_TYPE, &type);
    if ((type != GL_VERTEX_SHADER && type != GL_FRAGMENT_SHADER) || count <= 0 || strings == nullptr) {
        glShaderSource(shader, count, strings, lengths);
        return;
    }
    std::string src;
    for (GLsizei i = 0; i < count; i++) {
        if (strings[i] == nullptr) continue;
        if (lengths != nullptr && lengths[i] >= 0) src.append(strings[i], static_cast<size_t>(lengths[i]));
        else src.append(strings[i]);
    }
    if (type == GL_FRAGMENT_SHADER) {
        const std::string fout = inject_fragment(src);
        const GLchar* fp = fout.c_str();
        glShaderSource(shader, 1, &fp, nullptr);
        return;
    }
    const std::string out = inject(src);
    const GLchar* p = out.c_str();
    glShaderSource(shader, 1, &p, nullptr);
    if (out.size() == src.size()) {
        TVR_LOG_LIMITED(20, kWarn, "gl: a vertex shader without a main to wrap (%zu bytes)", src.size());
    }
}

void h_glLinkProgram(GLuint program) {
    glLinkProgram(program);
    classify(program);
}

void h_glGetIntegerv(GLenum pname, GLint* data) {
    if (pname == kNumProgramBinaryFormats) {
        if (data) *data = 0;
        return;
    }
    if (pname == kProgramBinaryFormats) {
        return;
    }
    glGetIntegerv(pname, data);
    if (!on_gl() || data == nullptr || g_virtual0 == 0) return;
    if (pname == GL_FRAMEBUFFER_BINDING) *data = static_cast<GLint>(g_state.draw_fb);
    else if (pname == GL_READ_FRAMEBUFFER_BINDING) *data = static_cast<GLint>(g_state.read_fb);
    else if (pname == GL_VIEWPORT) std::copy(std::begin(g_state.viewport), std::end(g_state.viewport), data);
    else if (pname == GL_SCISSOR_BOX) std::copy(std::begin(g_state.scissor), std::end(g_state.scissor), data);
}

void h_glGetProgramiv(GLuint program, GLenum pname, GLint* params) {
    if (pname == kProgramBinaryLength) {
        if (params) *params = 0;
        return;
    }
    glGetProgramiv(program, pname, params);
}

const GLubyte* h_glGetString(GLenum name) {
    const GLubyte* s = glGetString(name);
    if (name != GL_EXTENSIONS || s == nullptr) return s;
    static std::mutex m;
    static std::string stripped;
    std::lock_guard<std::mutex> lock(m);
    if (stripped.empty()) {
        std::string all(reinterpret_cast<const char*>(s));
        const std::string drop = "GL_OES_get_program_binary";
        size_t at;
        while ((at = all.find(drop)) != std::string::npos) all.erase(at, drop.size());
        stripped = all;
    }
    return reinterpret_cast<const GLubyte*>(stripped.c_str());
}

void h_programbinary(GLuint, GLenum, const void*, GLint) {}  // no cached programs: each is made from its source
void h_getprogrambinary(GLuint, GLsizei, GLsizei* length, GLenum*, void*) {
    if (length) *length = 0;
}

EGLBoolean h_eglQuerySurface(EGLDisplay dpy, EGLSurface surface, EGLint attribute, EGLint* value) {
    const EGLBoolean ok = eglQuerySurface(dpy, surface, attribute, value);
    if (ok && value != nullptr && on_gl() && g_virtual0 != 0 && surface == eglGetCurrentSurface(EGL_DRAW)) {
        if (attribute == EGL_WIDTH) *value = g_game_w;
        if (attribute == EGL_HEIGHT) *value = g_game_h;
    }
    return ok;
}

__eglMustCastToProperFunctionPointerType h_eglGetProcAddress(const char* name);

struct Hook {
    const char* name;
    void* fn;
};

#define H(n) {#n, reinterpret_cast<void*>(&h_##n)}
const Hook kHooks[] = {
    H(glActiveTexture), H(glBindTexture), H(glBindBuffer), H(glBindFramebuffer), H(glBindRenderbuffer),
    H(glBlendColor), H(glBlendEquation), H(glBlendEquationSeparate), H(glBlendFunc), H(glBlendFuncSeparate),
    H(glClearColor), H(glClearDepthf), H(glClearStencil), H(glColorMask), H(glCullFace), H(glDepthFunc),
    H(glDepthMask), H(glDepthRangef), H(glEnable), H(glDisable), H(glFrontFace), H(glLineWidth),
    H(glPolygonOffset), H(glSampleCoverage), H(glScissor), H(glViewport), H(glStencilFunc),
    H(glStencilFuncSeparate), H(glStencilMask), H(glStencilMaskSeparate), H(glStencilOp), H(glStencilOpSeparate),
    H(glPixelStorei), H(glUseProgram), H(glUniform1f), H(glUniform2f), H(glUniform3f), H(glUniform4f),
    H(glUniform1i), H(glUniform2i), H(glUniform3i), H(glUniform4i), H(glUniform1fv), H(glUniform2fv),
    H(glUniform3fv), H(glUniform4fv), H(glUniform1iv), H(glUniform2iv), H(glUniform3iv), H(glUniform4iv),
    H(glUniformMatrix2fv), H(glUniformMatrix3fv), H(glUniformMatrix4fv), H(glVertexAttrib1f),
    H(glVertexAttrib2f), H(glVertexAttrib3f), H(glVertexAttrib4f), H(glVertexAttrib1fv), H(glVertexAttrib2fv),
    H(glVertexAttrib3fv), H(glVertexAttrib4fv), H(glVertexAttribPointer), H(glEnableVertexAttribArray),
    H(glDisableVertexAttribArray), H(glTexParameteri), H(glTexParameterf), H(glTexParameteriv),
    H(glTexParameterfv), H(glClear), H(glDrawArrays), H(glDrawElements), H(glCopyTexImage2D),
    H(glCopyTexSubImage2D), H(glGenerateMipmap), H(glFramebufferTexture2D), H(glFramebufferRenderbuffer),
    H(glTexImage2D), H(glTexSubImage2D), H(glCompressedTexImage2D), H(glCompressedTexSubImage2D), H(glReadPixels), H(glRenderbufferStorage), H(glBufferData), H(glBufferSubData), H(glDeleteBuffers),
    H(glDeleteTextures), H(glDeleteFramebuffers), H(glDeleteRenderbuffers), H(glDeleteProgram),
    H(glShaderSource), H(glLinkProgram), H(glGetIntegerv), H(glGetProgramiv), H(glGetString),
    H(eglQuerySurface), H(eglGetProcAddress),
};
#undef H

__eglMustCastToProperFunctionPointerType h_eglGetProcAddress(const char* name) {
    auto real = eglGetProcAddress(name);
    if (name == nullptr || real == nullptr) {
        return real;
    }
    using P = __eglMustCastToProperFunctionPointerType;
    const std::string n(name);
    if (n == "glBlitFramebuffer" || n == "glBlitFramebufferNV" || n == "glBlitFramebufferANGLE") {
        return reinterpret_cast<P>(&h_glBlitFramebuffer);
    }
    if (n == "glFramebufferTexture2DMultisampleEXT") {
        r_fbtex2dms[0] = reinterpret_cast<PFN_FbTex2DMS>(real);
        return reinterpret_cast<P>(&h_fbtex2dms<0>);
    }
    if (n == "glFramebufferTexture2DMultisampleIMG") {
        r_fbtex2dms[1] = reinterpret_cast<PFN_FbTex2DMS>(real);
        return reinterpret_cast<P>(&h_fbtex2dms<1>);
    }
    if (n == "glRenderbufferStorageMultisampleEXT" || n == "glRenderbufferStorageMultisample") {
        r_rbms[0] = reinterpret_cast<PFN_RbStorageMS>(real);
        return reinterpret_cast<P>(&h_rbms<0>);
    }
    if (n == "glRenderbufferStorageMultisampleIMG") {
        r_rbms[1] = reinterpret_cast<PFN_RbStorageMS>(real);
        return reinterpret_cast<P>(&h_rbms<1>);
    }
    if (n == "glMapBufferOES") {
        r_map = reinterpret_cast<PFN_MapBuffer>(real);
        return reinterpret_cast<P>(&h_map);
    }
    if (n == "glUnmapBufferOES") {
        r_unmap = reinterpret_cast<PFN_UnmapBuffer>(real);
        return reinterpret_cast<P>(&h_unmap);
    }
    if (n == "glFramebufferTexture3DOES") {
        r_fbtex3d = reinterpret_cast<PFN_FbTex3D>(real);
        return reinterpret_cast<P>(&h_fbtex3d);
    }
    if (n == "glProgramBinaryOES" || n == "glProgramBinary") {
        return reinterpret_cast<P>(&h_programbinary);
    }
    if (n == "glGetProgramBinaryOES" || n == "glGetProgramBinary") {
        return reinterpret_cast<P>(&h_getprogrambinary);
    }
    // the rest goes to the driver unseen: a name that draws or changes what the replay stands on is said, once
    static std::mutex m;
    static std::unordered_set<std::string> told;
    for (const char* part : {"Draw", "Buffer", "Tex", "VertexA", "Discard", "Invalidate", "Image", "Uniform"}) {
        if (n.compare(0, 2, "gl") != 0 || n.find(part) == std::string::npos) continue;
        std::lock_guard<std::mutex> lock(m);
        if (told.insert(n).second) LOGW("gl: the game was given %s, which the layer does not see", name);
        break;
    }
    return real;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------
// The API

bool install(const LoadedLib& runtime) {
    p_program_uniform_m4 = reinterpret_cast<PFNGLPROGRAMUNIFORMMATRIX4FVPROC>(eglGetProcAddress("glProgramUniformMatrix4fv"));
    r_fbtex3d = reinterpret_cast<PFN_FbTex3D>(eglGetProcAddress("glFramebufferTexture3DOES"));
    int patched = 0, missing = 0;
    for (const Hook& h : kHooks) {
        void* original = nullptr;
        const int n = patch_import(runtime, h.name, h.fn, &original);
        if (n > 0) {
            patched++;
        } else {
            missing++;
            LOGW("gl: the runtime does not import %s", h.name);
        }
    }
    g_cmds.reserve(1 << 15);
    LOGI("gl: %d imports taken (%d not imported)", patched, missing);
    return patched > 40;
}

void set_game_size(int width, int height) {
    g_game_w = std::max(64, width);
    g_game_h = std::max(64, height);
}
int game_width() { return g_game_w; }
int game_height() { return g_game_h; }
void set_scene_size(int width, int height) {
    if (width < 64 || height < 64) width = height = 0;
    if (g_scene_w != 0 && (g_scene_w != width || g_scene_h != height) && !g_scaled_tex.empty()) return;  // (once a run)
    g_scene_w = width;
    g_scene_h = height;
    if (on_gl() && g_synced && reshaped()) scale_made_surfaces();
}
int target_width(Target t) { return t != kHud && g_mode == Mode::kStereo ? scene_w() : g_game_w; }
int target_height(Target t) { return t != kHud && g_mode == Mode::kStereo ? scene_h() : g_game_h; }

void enter_gl_thread() {
    const EGLContext ctx = eglGetCurrentContext();
    if (ctx == EGL_NO_CONTEXT) {
        return;
    }
    const pid_t tid = gettid();
    if (g_gl_tid.load() != tid) {
        g_gl_tid.store(tid);
        LOGI("gl: the game draws on thread %d", static_cast<int>(tid));
    }
    if (ctx != g_context) {
        if (g_context != EGL_NO_CONTEXT) {
            LOGW("gl: a new GL context: the targets are made again");
            g_fbos.clear();
            g_buffers.clear();
            g_tex_size.clear();
            g_tex_of.clear();
            g_rb_size.clear();
            g_blank_tex.clear();
            g_scaled_tex.clear();
            g_scaled_rb.clear();
            g_rb_made.clear();
            std::fill(std::begin(g_fbo), std::end(g_fbo), 0u);
            for (DepthCopy& d : g_depth_of) d = DepthCopy{};
            g_copy_pool.clear();
            skin::reset();
            g_context_changed = true;
        }
        g_context = ctx;
        g_virtual0 = 0;
        g_screen_scaled = g_draw_scaled = false;
        g_synced = false;
    }
    if (!g_synced) {
        g_synced = true;
        sync_from_gl();
        g_cur_prog = program_for(g_state.program, false);
        update_target_kind();
    }
}

bool context_changed() {
    const bool c = g_context_changed;
    g_context_changed = false;
    return c;
}

void begin_frame(Mode mode, const Mat4& corr_left, const Mat4& corr_right) {
    if (!on_gl() || !g_synced) {
        return;
    }
    g_frame++;
    skin::begin_frame(g_frame);
    if (g_fbo[0] == 0 || g_target_w != g_game_w || g_target_h != g_game_h || g_target_scene_w != g_scene_w ||
        g_target_scene_h != g_scene_h) {
        make_targets();
    }
    g_mode = g_stereo_off ? Mode::kFlat : mode;
    g_corr[0] = corr_left;
    g_corr[1] = corr_right;
    g_corr_versions.clear();
    g_corr_dirty = true;
    g_corr_cam_valid = false;
    g_result = FrameResult{};
    g_cmds.clear();
    g_arena.reset();
    g_saved_fbos.clear();
    g_touched_programs.clear();
    g_copies_in_use.clear();
    g_cam_area = -1;
    g_cam_candidate.valid = false;
    g_screen_scaled = g_mode == Mode::kStereo && reshaped();
    g_virtual0 = g_fbo[g_mode == Mode::kStereo || !reshaped() ? static_cast<int>(kLeft) : kFlatTarget];
    g_draw_scaled = fb_scaled(g_state.draw_fb);  // (apply_state below sets the dots)
    g_spans.clear();
    g_fb_draw_binds.clear();
    g_frame_targets.clear();
    g_fb_cam_draws.clear();
    g_depth_seen.clear();
    g_tex_param_starts.clear();
    g_tex_copies_now = 0;
    g_units_dirty = ~0u;
    if (g_mode == Mode::kStereo) {
        glBindFramebuffer(GL_FRAMEBUFFER, g_fbo[kHud]);
        glDisable(GL_SCISSOR_TEST);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glStencilMask(0xFF);
        glClearColor(0, 0, 0, 0);
        glClearStencil(0);
        glViewport(0, 0, g_game_w, g_game_h);
        glClear(GL_COLOR_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
        g_start = g_state;
        g_recording = true;
        open_span();  // the framebuffer the frame starts in
        apply_foveation(0);
    }
    apply_state(g_state, false);
    g_in_frame = true;
}

FrameResult end_frame() {
    if (!g_in_frame) {
        return FrameResult{};
    }
    g_in_frame = false;
    const bool stereo = g_recording;
    g_recording = false;
    if (g_cam_candidate.valid) {
        g_camera = g_cam_candidate;
    }
    if (stereo && g_result.drew) {
        while (glGetError() != GL_NO_ERROR) {
        }
        g_result.shared_draws = mark_shared_passes();
        restore_attachments();
        restore_uniforms();
        restore_texture_parameters();
        g_virtual0 = g_fbo[kRight];
        apply_foveation(1);
        apply_state(g_start, true);
        g_replaying = true;
        g_replay_prog = program_for(g_start.program, false);
        for (const Cmd& c : g_cmds) {
            replay_one(c);
        }
        g_replaying = false;
        int errors = 0;
        GLenum err;
        while ((err = glGetError()) != GL_NO_ERROR && errors < 16) {
            errors++;
            TVR_LOG_LIMITED(30, kWarn, "gl: the replay made GL error 0x%x", err);
        }
        g_result.replay_errors = errors;
        g_replay_error_count += errors;
        g_result.replayed = true;
        g_virtual0 = g_fbo[kLeft];
        for (Program* p : g_touched_programs) {
            p->start_values.clear();
            p->unset_locs.clear();
        }
    }
    g_result.commands = static_cast<int>(g_cmds.size());
    if (stereo) find_scene_framebuffer();
    // the copies of buffers back to the pool, the frame's deletions made
    // (each under the size it was made with: the buffer it was of may have another by now)
    if (!g_copies_in_use.empty()) {
        for (auto& [name, b] : g_buffers) {
            if (b.frame == g_frame) {
                b.copies.clear();
                b.version = 0;
            }
        }
        g_copy_pool.insert(g_copy_pool.end(), g_copies_in_use.begin(), g_copies_in_use.end());
        g_copies_in_use.clear();
    }
    if (g_copy_pool.size() > 256) {
        for (size_t i = 256; i < g_copy_pool.size(); i++) glDeleteBuffers(1, &g_copy_pool[i].second);
        g_copy_pool.resize(256);
    }
    for (GLuint b : g_del_buffers) {
        g_buffers.erase(b);
        skin::forget_buffer(b);
    }
    for (GLuint f : g_del_fbos) g_fbos.erase(f);
    for (GLuint t : g_del_textures) g_tex_of.erase(t);
    g_tex_copies_now = 0;
    g_corr_versions_most = std::max(g_corr_versions_most, static_cast<int>(g_corr_versions.size()));
    g_result.corr_versions = static_cast<int>(g_corr_versions.size());
    for (GLuint p : g_del_programs) {
        std::lock_guard<std::mutex> lock(g_programs_mutex);
        if (p < g_programs.size()) g_programs[p].reset();
        if (g_state.program == p) g_cur_prog = nullptr;
    }
    delete_deferred();
    if (g_frame % 900 == 1) {
        LOGI("gl: frame %ld: %d commands, %d camera draws, %d interface draws; in the last 900 frames: buffer copies "
             "%ld, client copies %ld, unknown ranges %ld (index buffers read back %ld), deletes while bound %ld, texture "
             "copies %ld (not made %ld), matrix versions in a frame at most %d, replay GL errors %ld, HUD sheets left out %ld; camera "
             "%s", g_frame,
             g_result.commands, g_result.corrected_draws, g_result.ui_draws, g_copy_count, g_client_copies,
             g_unknown_ranges, g_index_reads, g_bound_deletes, g_tex_copy_count, g_tex_copy_fails, g_corr_versions_most,
             g_replay_error_count, g_hud_sheets, g_camera.valid ? "seen" : "not seen");
        g_copy_count = g_client_copies = g_unknown_ranges = g_index_reads = g_bound_deletes = 0;
        g_tex_copy_count = g_tex_copy_fails = g_replay_error_count = g_hud_sheets = 0;
        g_corr_versions_most = 0;
    }
    return g_result;
}

void restore_game_state() {
    if (!on_gl() || !g_synced) {
        return;
    }
    glBindVertexArray(0);
    for (int u = 0; u < g_units_used; u++) {
        glBindSampler(static_cast<GLuint>(u), 0);
    }
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    glDisable(GL_RASTERIZER_DISCARD);
    glDisable(GL_PRIMITIVE_RESTART_FIXED_INDEX);
    glDisable(0x8DB9);  // GL_FRAMEBUFFER_SRGB_EXT
    while (glGetError() != GL_NO_ERROR) {
    }
    apply_state(g_state, false);
}

// (a flat frame's picture is asked for as the left eye's)
int made_in(Target t) { return t == kLeft && g_mode != Mode::kStereo && reshaped() ? kFlatTarget : static_cast<int>(t); }
unsigned target_texture(Target t) { return g_tex[made_in(t)]; }
unsigned target_depth(Target t) {
    if (t > kRight) return 0;
    const DepthCopy& d = g_depth_of[t];
    return !g_depth_off && d.tex != 0 && d.frame == g_frame ? d.tex : 0;
}

void set_want_depth(int eyes) { g_want_depth = eyes; }
void set_corr_source(CorrSource fn) { g_corr_source = fn; }
void set_fade(bool on, float depth_gone, float depth_start) {
    g_corr_dirty = true;
    g_fade_on = on && depth_start > depth_gone;
    g_fade[0] = depth_gone;
    g_fade[1] = depth_start;
    g_fade[2] = g_fade_on ? 1.0f : 0.0f;
    g_fade[3] = 0;
}
unsigned target_framebuffer(Target t) { return g_fbo[made_in(t)]; }
Camera camera() { return g_camera; }

void disable_stereo(const char* why) {
    if (!g_stereo_off) {
        LOGE("gl: 3D is off from here (%s): the game shows on the big screen", why);
    }
    g_stereo_off = true;
}
bool stereo_disabled() { return g_stereo_off; }

void set_foveation(int level, const float focal[2][2]) {
    g_fov.level = std::clamp(level, 0, 4);
    for (int e = 0; e < 2; e++) {
        g_fov.focal[e][0] = std::clamp(focal[e][0], -1.0f, 1.0f);
        g_fov.focal[e][1] = std::clamp(focal[e][1], -1.0f, 1.0f);
    }
}

void set_share_passes(bool on) { g_share_passes = on; }

}  // namespace tvr::glx
