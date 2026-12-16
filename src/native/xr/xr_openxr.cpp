// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the Ratchet & Clank Quest VR and Jak and Daxter Quest VR contributors
//
// OpenXR on the Quest, with the game's OpenGL ES context. The sequence is the one proven on the
// Quest 3 by the Halo CE Quest VR port's host_xr.c: the loader through the Java VM and activity,
// the session on the game's EGL context, sustained-high performance levels at session begin, an
// sRGB swapchain written without encoding (the game's picture is gamma-encoded already), and a
// refresh rate above 72 given up when it is not held (only with Keep the refresh rate off, from 0.1.14).
//
// And on a Windows PC (0.1.14, the PC release): the same, on the game's desktop OpenGL context through
// XR_KHR_opengl_enable, with the Khronos loader (openxr_loader.dll beside this library, as Rerac-vr's PC
// release has it inside its exe) opened at run time, so that a PC without one still runs the simulated
// headset's tests. Any runtime then: SteamVR (Index, Vive, Pico, PSVR2, DPVR, Steam Frame and every
// other headset it drives), Meta's for Quest Link, or another. Controllers: suggested bindings for every
// family OpenXR names (Rerac-vr's Touch, Index, Microsoft and simple, and more); SteamVR maps the rest
// onto them. A default runtime with no OpenGL (Windows Mixed Reality's) gives way to SteamVR's, for this
// game only.

#if defined(__ANDROID__) || defined(_WIN32)

#if defined(__ANDROID__)
#include <EGL/egl.h>
#include <GLES3/gl32.h>
#include <dirent.h>
#include <dlfcn.h>
#include <jni.h>
#include <sched.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <ctime>

#ifndef XR_USE_PLATFORM_ANDROID
#define XR_USE_PLATFORM_ANDROID
#endif
#ifndef XR_USE_GRAPHICS_API_OPENGL_ES
#define XR_USE_GRAPHICS_API_OPENGL_ES
#endif
#define XR_USE_TIMESPEC  // XR_KHR_convert_timespec_time: the runtime's clock against CLOCK_MONOTONIC
#else
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <unknwn.h>  // IUnknown, which openxr_platform.h names for Windows

#define XR_USE_PLATFORM_WIN32
#define XR_USE_GRAPHICS_API_OPENGL
#define XR_NO_PROTOTYPES  // every call is found at run time, in the loader opened then
#endif
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "crosshair.h"
#include "wrist.h"
#include "notice.h"
#include "xr.h"

#if !defined(_WIN32)
namespace quest {
namespace {
void* g_android_vm = nullptr;
void* g_android_activity = nullptr;
}  // namespace
void set_android_context(void* vm, void* activity) {
    g_android_vm = vm;
    g_android_activity = activity;
}
}  // namespace quest
#endif

#ifndef GL_FRAMEBUFFER_SRGB_EXT
#define GL_FRAMEBUFFER_SRGB_EXT 0x8DB9
#endif

namespace quest {

#if defined(_WIN32)
// Set by the mod before make_headset (xr_sim.cpp's): the port's GL, whose calls past 1.1 Windows
// does not export.
extern void* (*sim_gl_proc)(const char*);
#endif

namespace {

#if defined(_WIN32)
// The few GL calls made here, taken from the port's GL.
using GLint = int;
using GLuint = unsigned int;
using GLenum = unsigned int;
using GLsizei = int;
using GLubyte = unsigned char;
constexpr GLenum GL_TEXTURE_2D = 0x0DE1, GL_RGBA = 0x1908, GL_RGBA8 = 0x8058, GL_SRGB8_ALPHA8 = 0x8C43;
constexpr GLenum GL_UNSIGNED_BYTE = 0x1401, GL_NUM_EXTENSIONS = 0x821D, GL_EXTENSIONS = 0x1F03;
constexpr GLenum GL_TEXTURE_BINDING_2D = 0x8069, GL_PIXEL_UNPACK_BUFFER = 0x88EC;
constexpr GLenum GL_PIXEL_UNPACK_BUFFER_BINDING = 0x88EF, GL_UNPACK_ALIGNMENT = 0x0CF5;
constexpr GLenum GL_MAJOR_VERSION = 0x821B, GL_MINOR_VERSION = 0x821C;
constexpr GLenum GL_PIXEL_PACK_BUFFER = 0x88EB, GL_PIXEL_PACK_BUFFER_BINDING = 0x88ED, GL_PACK_ALIGNMENT = 0x0D05;

struct GlCalls {
    void(__stdcall* Flush)() = nullptr;
    void(__stdcall* GetIntegerv)(GLenum, GLint*) = nullptr;
    const GLubyte*(__stdcall* GetStringi)(GLenum, GLuint) = nullptr;
    void(__stdcall* Disable)(GLenum) = nullptr;
    void(__stdcall* PixelStorei)(GLenum, GLint) = nullptr;
    void(__stdcall* BindTexture)(GLenum, GLuint) = nullptr;
    void(__stdcall* BindBuffer)(GLenum, GLuint) = nullptr;
    void(__stdcall* TexSubImage2D)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void*) = nullptr;
};
GlCalls g_gl;

// Any function of this library: its address names the library to GetModuleHandleExW.
void module_marker() {}

bool load_gl(std::string& why) {
    if (sim_gl_proc == nullptr) {
        why = "the game gave no OpenGL";
        return false;
    }
    const auto take = [](auto& slot, const char* name) {
        slot = reinterpret_cast<std::remove_reference_t<decltype(slot)>>(sim_gl_proc(name));
        return slot != nullptr;
    };
    if (!take(g_gl.Flush, "glFlush") || !take(g_gl.GetIntegerv, "glGetIntegerv") || !take(g_gl.GetStringi, "glGetStringi")
        || !take(g_gl.Disable, "glDisable") || !take(g_gl.PixelStorei, "glPixelStorei")
        || !take(g_gl.BindTexture, "glBindTexture") || !take(g_gl.BindBuffer, "glBindBuffer")
        || !take(g_gl.TexSubImage2D, "glTexSubImage2D")) {
        why = "the game's OpenGL lacks a call the headset needs";
        return false;
    }
    return true;
}

void glFlush() { g_gl.Flush(); }
void glGetIntegerv(GLenum name, GLint* out) { g_gl.GetIntegerv(name, out); }
const GLubyte* glGetStringi(GLenum name, GLuint index) { return g_gl.GetStringi(name, index); }
void glDisable(GLenum cap) { g_gl.Disable(cap); }
void glPixelStorei(GLenum name, GLint value) { g_gl.PixelStorei(name, value); }
void glBindTexture(GLenum target, GLuint texture) { g_gl.BindTexture(target, texture); }
void glBindBuffer(GLenum target, GLuint buffer) { g_gl.BindBuffer(target, buffer); }
void glTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei width, GLsizei height, GLenum format,
                     GLenum type, const void* pixels) {
    g_gl.TexSubImage2D(target, level, x, y, width, height, format, type, pixels);
}

// The OpenXR calls, found through the loader's xrGetInstanceProcAddr: the first three before there
// is an instance, the rest once there is one.
PFN_xrGetInstanceProcAddr xrGetInstanceProcAddr = nullptr;
#define QUEST_XR_EARLY_CALLS(X) X(xrEnumerateInstanceExtensionProperties) X(xrCreateInstance)
#define QUEST_XR_CALLS(X)                                                                                              \
    X(xrDestroyInstance) X(xrResultToString) X(xrGetSystem) X(xrGetSystemProperties) X(xrCreateSession)                \
    X(xrDestroySession) X(xrCreateReferenceSpace) X(xrEnumerateSwapchainFormats) X(xrCreateSwapchain)                  \
    X(xrDestroySwapchain) X(xrEnumerateSwapchainImages) X(xrEnumerateViewConfigurationViews) X(xrStringToPath)         \
    X(xrPathToString) X(xrCreateActionSet) X(xrCreateAction) X(xrSuggestInteractionProfileBindings)                    \
    X(xrAttachSessionActionSets) X(xrCreateActionSpace) X(xrGetCurrentInteractionProfile) X(xrBeginSession)           \
    X(xrEndSession) X(xrPollEvent) X(xrLocateViews) X(xrLocateSpace) X(xrGetActionStateFloat)                         \
    X(xrGetActionStateVector2f) X(xrGetActionStateBoolean) X(xrSyncActions) X(xrAcquireSwapchainImage)                \
    X(xrWaitSwapchainImage) X(xrReleaseSwapchainImage) X(xrWaitFrame) X(xrBeginFrame) X(xrEndFrame)                   \
    X(xrApplyHapticFeedback) X(xrEnumerateBoundSourcesForAction)
#define QUEST_XR_DECLARE(name) PFN_##name name = nullptr;
QUEST_XR_EARLY_CALLS(QUEST_XR_DECLARE)
QUEST_XR_CALLS(QUEST_XR_DECLARE)
#undef QUEST_XR_DECLARE

using SwapchainImage = XrSwapchainImageOpenGLKHR;
constexpr XrStructureType kSwapchainImageType = XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_KHR;
#else
using SwapchainImage = XrSwapchainImageOpenGLESKHR;
constexpr XrStructureType kSwapchainImageType = XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR;
#endif

constexpr const char* kRefreshExtension = "XR_FB_display_refresh_rate";
// Smoother frames (Application SpaceWarp, XR_FB_space_warp, from 0.1.17): the motion and depth images' formats, as
// Meta's guide has them.
constexpr int64_t kMotionFormat = 0x881A;       // GL_RGBA16F
constexpr int64_t kMotionDepthFormat = 0x88F0;  // GL_DEPTH24_STENCIL8
constexpr int kInfo = 1;
constexpr int kWarn = 2;
constexpr int kError = 3;
constexpr int kPointerSize = 32;
// 0.1.5 (owner 99: "a subtle red line at the pointer circle. right side of the circle, very thin"): the dot's square
// and the beam's sit in one picture; the compositor's filtering at the dot's right edge read the beam's first
// column (its strongest, solid rust). Clear columns between them keep each square to itself.
constexpr int kPointerGap = 4;
constexpr float kBeamWidth = 0.006f, kDotSize = 0.05f;  // metres

double now_seconds() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

Pose pose_of(const XrPosef& p) {
    return {{p.position.x, p.position.y, p.position.z},
            {p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w}};
}

XrPosef xr_pose(const Pose& p) {
    XrPosef out{};
    out.orientation = {p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w};
    out.position = {p.position.x, p.position.y, p.position.z};
    return out;
}

struct Swapchain {
    XrSwapchain handle = XR_NULL_HANDLE;
    int width = 0;
    int height = 0;
    std::vector<SwapchainImage> images;
    bool acquired = false;
    uint32_t index = 0;
    bool seeded = false;  // 0.1.5: every image written once (fill_chain), before the headset has shown any of them
    long filled_frame = -1;  // session 22: the frame (m_frame_serial) it was last written in: once a frame at most
};

class OpenXr final : public Headset {
public:
    explicit OpenXr(void (*log)(int, const char*)) : m_log(log) {}

    bool start(const XrSettings& settings, std::string& why) override {
        m_settings = settings;
#if defined(_WIN32)
        if (!load_gl(why)) {
            return false;
        }
#endif
        if (!initialize_loader(why) || !create_instance(why) || !create_session(why)
            || !choose_format(why) || !create_targets(why) || !create_actions(why)) {
            return false;
        }
        srgb_write_control();
        return true;
    }

    bool begin_frame(FrameInfo& out) override {
        out = FrameInfo{};
        poll_events();

        if (!m_running) {
            watch_shown(nullptr);  // 0.1.8 (LIST-0.1.8 item 4)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            return false;
        }

        XrFrameState state{XR_TYPE_FRAME_STATE};
        XrFrameWaitInfo wait{XR_TYPE_FRAME_WAIT_INFO};
        const double before = now_seconds();
        // 0.1.5 (the owner's 0.1.4 logs: single frames of ~2 s, "freezing/cutting to black"): each frame's parts timed
        // for finish_frame's [vr-frame] line; the time since the last xrEndFrame returned is the game's own outside it.
        m_fb_start = before;
        m_fb_outside = m_fb_end_done > 0.0 ? before - m_fb_end_done : 0.0;
        m_fb_acquire = m_fb_acquire_most = 0.0;
        m_fb_acquire_w = m_fb_acquire_h = 0;
        if (!check(xrWaitFrame(m_session, &wait, &state), "xrWaitFrame")) {
            return false;
        }
        m_fb_wait = now_seconds() - before;
        XrFrameBeginInfo begin{XR_TYPE_FRAME_BEGIN_INFO};
        if (!check(xrBeginFrame(m_session, &begin), "xrBeginFrame")) {
            return false;
        }
        m_fb_begin = now_seconds() - before - m_fb_wait;
        m_frame_begun = true;
        ++m_frame_serial;  // session 22: fill_chain writes a chain once a frame at most
        m_frame_time = state.predictedDisplayTime;
        // Displays this frame came too late for: more than the last frame's step since its display time (one period, two
        // with smoother frames, finish_frame's m_frame_periods). SH3 0.1.4: the period is the display's own (its refresh
        // rate), as the Quest tells the app's halved period while smoother frames are on (Jak 0.1.6's Quest 3 logs);
        // that period times two counted no display missed below four periods, so dynamic resolution never stepped down.
        const XrDuration display_period = m_refresh_rate > 1.0f ? static_cast<XrDuration>(1e9 / m_refresh_rate + 0.5)
                                                                : state.predictedDisplayPeriod;
        m_display_period_seconds = static_cast<double>(display_period) * 1e-9;
        const XrDuration step = display_period * m_frame_periods;
        if (m_last_display != 0 && display_period > 0
            && state.predictedDisplayTime - m_last_display > step + display_period / 2) {
            const long missed = static_cast<long>(
                (state.predictedDisplayTime - m_last_display + display_period / 2) / display_period - m_frame_periods);
            m_displays_missed += missed;
            m_missed_total += missed;
        }
        note_display(state.predictedDisplayTime);
        const double after = now_seconds();
        m_wait_seconds += after - before;
        m_unshown_wait += after - before;  // 0.1.8: whether the runtime paces the frames while not shown
        ++m_unshown_frames;
        m_work_start = after;
        m_period_seconds = static_cast<double>(state.predictedDisplayPeriod) * 1e-9;
        ++m_frames;

        out.should_render = state.shouldRender == XR_TRUE;
        out.focused = m_focused;
        out.display_time = state.predictedDisplayTime;
        out.frame_seconds = static_cast<double>(state.predictedDisplayPeriod) * 1e-9;

        locate_views(out);
        sync_input(out);
        statistics(out);
        watch_shown(&out);  // 0.1.8 (LIST-0.1.8 item 4)
        return true;
    }

    const char* window_note() const override { return m_window_note.c_str(); }

    void target_size(Target target, int& width, int& height) const override {
        width = m_targets[target].width;
        height = m_targets[target].height;
    }

    unsigned acquire(Target target) override { return acquire_chain(m_targets[target]); }

    bool motion_target(int eye, MotionTarget& out) override {
        if (!m_space_warp_ready || eye < 0 || eye > 1) {
            return false;
        }
        const unsigned motion = acquire_chain(m_motion[eye]);
        const unsigned depth = acquire_chain(m_motion_depth[eye]);
        if (motion == 0 || depth == 0) {
            return false;
        }
        out = {motion, depth, m_motion[eye].width, m_motion[eye].height};
        return true;
    }

    void drawn_views(const Pose eye[2], const float fov[2][4]) override {
        for (int e = 0; e < 2; ++e) {
            m_custom_pose[e] = eye[e];
            m_custom_fov[e] = XrFovf{fov[e][0], fov[e][1], fov[e][2], fov[e][3]};
        }
        m_custom_views = true;
    }

    void space_warp(const SpaceWarpFrame& warp) override {
        m_warp = warp;
        m_warp_set = true;
    }

    bool makes_frames() const override { return m_space_warp_ready; }

    float display_refresh() const override { return m_refresh_rate; }
    long displays_missed() const override { return m_missed_total; }
    double last_work_seconds() const override { return m_last_work; }

    unsigned acquire_chain(Swapchain& chain) {
        if (!m_frame_begun || chain.handle == XR_NULL_HANDLE) {
            return 0;
        }
        if (chain.acquired) {
            return chain.images[chain.index].image;
        }
        const double t0 = now_seconds();
        XrSwapchainImageAcquireInfo acquire{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
        if (!check(xrAcquireSwapchainImage(chain.handle, &acquire, &chain.index),
                   "xrAcquireSwapchainImage")) {
            return 0;
        }
        XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
        wait.timeout = XR_INFINITE_DURATION;
        if (!check(xrWaitSwapchainImage(chain.handle, &wait), "xrWaitSwapchainImage")) {
            return 0;
        }
        const double took = now_seconds() - t0;  // 0.1.5: the [vr-frame] line's image waits
        m_fb_acquire += took;
        if (took > m_fb_acquire_most) {
            m_fb_acquire_most = took;
            m_fb_acquire_w = chain.width;
            m_fb_acquire_h = chain.height;
        }
        chain.acquired = true;
        return chain.images[chain.index].image;
    }

    void finish_frame(bool eyes, bool eyes_kept, const PanelLayer& panel) override {
        if (!m_frame_begun) {
            return;
        }
        m_frame_begun = false;

        // The window is not swapped in VR, so nothing else sends the frame's drawing on its way.
        glFlush();

        XrCompositionLayerProjectionView views[2]{};
        XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
        XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
        XrCompositionLayerQuad notice{XR_TYPE_COMPOSITION_LAYER_QUAD};
        XrCompositionLayerQuad beam{XR_TYPE_COMPOSITION_LAYER_QUAD};
        XrCompositionLayerQuad dot{XR_TYPE_COMPOSITION_LAYER_QUAD};
        XrCompositionLayerQuad beam2{XR_TYPE_COMPOSITION_LAYER_QUAD};
        XrCompositionLayerQuad dot2{XR_TYPE_COMPOSITION_LAYER_QUAD};
        XrCompositionLayerQuad perf{XR_TYPE_COMPOSITION_LAYER_QUAD};  // 0.1.3 Show performance
        XrCompositionLayerQuad cross{XR_TYPE_COMPOSITION_LAYER_QUAD};  // 0.1.3 the gun's crosshair
        XrCompositionLayerQuad wrist{XR_TYPE_COMPOSITION_LAYER_QUAD};  // LIST 49 the health bar on her wrist
        XrCompositionLayerQuad minimap{XR_TYPE_COMPOSITION_LAYER_QUAD};  // TASM2 0.6.1 the minimap on his wrist
        XrCompositionLayerQuad hold{XR_TYPE_COMPOSITION_LAYER_QUAD};   // 0.1.7 the break-free bar (owner message 128)
        XrCompositionLayerQuad menu{XR_TYPE_COMPOSITION_LAYER_QUAD};   // TASM2 0.3.0 the port's options
        const XrCompositionLayerBaseHeader* layers[16];
        uint32_t count = 0;

        const bool have_eyes = eyes && m_views_valid && m_targets[kTargetLeftEye].acquired
                               && m_targets[kTargetRightEye].acquired;
        // Smoother frames: both eyes' motion and depth, drawn this frame from the last, beside their pictures. The app
        // space does not move under the motion (identity): the eyes' motion has the rig's movement in it already.
        // 0.1.1 (as the RDR1 Quest port does it): a cut or a frame with nothing drawn anew keeps the motion on the
        // layer with the frame-skip flag, so the headset stays at its half rate through it; without, it fell out of
        // the half rate and back in at every cut and every display the game sent no picture for (a flicker).
        XrCompositionLayerSpaceWarpInfoFB warp_info[2]{};
        XrCompositionLayerSettingsFB sharpen{XR_TYPE_COMPOSITION_LAYER_SETTINGS_FB};
        const bool motion_fresh = m_warp_set && m_warp.drawn[0] && m_warp.drawn[1] && m_motion[0].acquired
                                  && m_motion[1].acquired && m_motion_depth[0].acquired && m_motion_depth[1].acquired;
        const bool motion_kept = m_warp_set && m_warp.kept && !motion_fresh && m_motion_given;
        if (motion_fresh) {
            m_warp_far = m_warp.depth_zero;
            m_warp_near = m_warp.depth_one;
        }
        const bool warped = have_eyes && !eyes_kept && (motion_fresh || motion_kept) && m_warp_far > m_warp_near
                            && m_warp_near > 0.0f;
        const bool warp_skip = warped && (m_warp.skip || !motion_fresh);
        if (warped && motion_fresh) {
            m_motion_given = true;
        }
        m_warp_set = false;
        if (have_eyes) {
            for (int eye = 0; eye < 2; ++eye) {
                const Swapchain& chain = m_targets[kTargetLeftEye + eye];
                if (!eyes_kept && m_custom_views) {
                    m_drawn_pose[eye] = xr_pose(m_custom_pose[eye]);
                    m_drawn_fov[eye] = m_custom_fov[eye];
                } else if (!eyes_kept) {
                    m_drawn_pose[eye] = m_views[eye].pose;
                    m_drawn_fov[eye] = m_views[eye].fov;
                }
                views[eye].type = XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW;
                views[eye].pose = m_drawn_pose[eye];
                views[eye].fov = m_drawn_fov[eye];
                views[eye].subImage.swapchain = chain.handle;
                views[eye].subImage.imageRect.extent = {chain.width, chain.height};
                if (warped) {
                    XrCompositionLayerSpaceWarpInfoFB& w = warp_info[eye];
                    w.type = XR_TYPE_COMPOSITION_LAYER_SPACE_WARP_INFO_FB;
                    w.layerFlags = warp_skip ? XR_COMPOSITION_LAYER_SPACE_WARP_INFO_FRAME_SKIP_BIT_FB : 0;
                    w.motionVectorSubImage.swapchain = m_motion[eye].handle;
                    w.motionVectorSubImage.imageRect.extent = {m_motion[eye].width, m_motion[eye].height};
                    w.appSpaceDeltaPose.orientation.w = 1.0f;
                    if (motion_fresh && m_warp.delta_valid) w.appSpaceDeltaPose = xr_pose(m_warp.delta);
                    w.depthSubImage.swapchain = m_motion_depth[eye].handle;
                    w.depthSubImage.imageRect.extent = {m_motion_depth[eye].width, m_motion_depth[eye].height};
                    w.minDepth = 0.0f;
                    w.maxDepth = 1.0f;
                    // Reversed depth (the port's): depth 0 is the far plane, so nearZ, the distance at minDepth, is the
                    // larger, which says so.
                    w.nearZ = m_warp_far;
                    w.farZ = m_warp_near;
                    views[eye].next = &w;
                }
            }
            if (warped) {
                ++m_warp_frames;
            }
            if (m_sharpen_extension) {
                // the headset sharpens the eyes' picture as it shows it (never its super-sampling: that costs)
                sharpen.layerFlags = m_settings.sharpen >= 2 ? XR_COMPOSITION_LAYER_SETTINGS_QUALITY_SHARPENING_BIT_FB
                                                             : XR_COMPOSITION_LAYER_SETTINGS_NORMAL_SHARPENING_BIT_FB;
                projection.next = &sharpen;
            }
            projection.space = m_local;
            projection.viewCount = 2;
            projection.views = views;
            layers[count++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection);
        }

        // 0.1.3 the gun's crosshair (crosshair.h): where the shot would hit, over the world's picture, under the HUD
        if (m_cross.shown && have_eyes && !m_cross_failed && draw_crosshair()) {
            cross.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            cross.space = m_local;
            cross.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
            cross.subImage.swapchain = m_cross_chain.handle;
            cross.subImage.imageRect.extent = {m_cross_chain.width, m_cross_chain.height};
            cross.pose = xr_pose(m_cross.pose);
            cross.size = {m_cross.size, m_cross.size};
            layers[count++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&cross);
        }

        // LIST 49 the health bar on her wrist (wrist.h): in the room at the back of her left wrist, over the world
        if (m_wrist.shown && have_eyes && !m_wrist_failed && draw_wrist()) {
            wrist.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            wrist.space = m_local;
            wrist.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
            wrist.subImage.swapchain = m_wrist_chain.handle;
            wrist.subImage.imageRect.extent = {m_wrist_chain.width, m_wrist_chain.height};
            wrist.pose = xr_pose(m_wrist.pose);
            wrist.size = {m_wrist.width, m_wrist.height};
            layers[count++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&wrist);
        }

        // TASM2 0.6.1 the minimap on the underside of his forearm (its picture drawn by the port this frame into the
        // kTargetMinimap image, its fade in it): in the room, over the world, under the HUD
        if (m_minimap.shown && have_eyes && m_targets[kTargetMinimap].acquired && count < 15) {
            const Swapchain& chain = m_targets[kTargetMinimap];
            minimap.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            minimap.space = m_local;
            minimap.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
            minimap.subImage.swapchain = chain.handle;
            minimap.subImage.imageRect.extent = {chain.width, chain.height};
            minimap.pose = xr_pose(m_minimap.pose);
            minimap.size = {m_minimap.size, m_minimap.size};
            layers[count++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&minimap);
        }

        // 0.1.7 (owner message 128) the break-free bar while she is held or down (wrist.h render_hold): in the room
        // under the gaze, over the world
        if (m_hold.shown && have_eyes && !m_hold_failed && draw_hold()) {
            hold.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            hold.space = m_local;
            hold.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
            hold.subImage.swapchain = m_hold_chain.handle;
            hold.subImage.imageRect.extent = {m_hold_chain.width, m_hold_chain.height};
            hold.pose = xr_pose(m_hold.pose);
            hold.size = {m_hold.width, m_hold.height};
            layers[count++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&hold);
        }

        // 0.1.6 (LIST-0.1.6 item 9; a tester on SteamVR, from 0.1.4 to 0.1.5: "pause menu behind me", "jak2 pause still
        // behind me"): the games' pause menus are on the HUD, a layer that follows the head (the head's own space,
        // XR_REFERENCE_SPACE_TYPE_VIEW), and a menu brings the menu pointer's beam and dot, layers in the room's space
        // (LOCAL). In play the HUD is the frame's only such layer, and no one saw it wrong there; with the pointer beside
        // it, the menu was seen behind. On a PC a frame's quads are now all in one space: a head-following layer is put
        // in the room where the head is at this frame's display time (begin_frame's m_head_local, the pose the eyes are
        // drawn for), which the runtime holds to the head as it does the eyes. The Quest's own runtime: as before.
        bool room_quads = (m_cross.shown && have_eyes) || (m_wrist.shown && have_eyes) || (m_hold.shown && have_eyes) ||
                          (m_minimap.shown && have_eyes) || m_options.shown || m_pointer.beam ||
                          m_pointer.dot || m_pointer.beam2 || m_pointer.dot2;
#if defined(__ANDROID__)
        room_quads = false;
#endif
        room_quads = room_quads || m_head_from_eyes;  // 0.1.7: a head space that turns away from the eyes (begin_frame)
        const auto head_locked = [&](XrCompositionLayerQuad& layer, const Pose& in_head) {
            if (room_quads) {
                const Pose& h = m_head_local;
                layer.space = m_local;
                layer.pose = xr_pose(Pose{h.position + rotate(h.orientation, in_head.position),
                                          h.orientation * in_head.orientation});
            } else {
                layer.space = m_view;
                layer.pose = xr_pose(in_head);
            }
        };
        if (room_quads && !m_head_layers_told) {
            m_head_layers_told = true;
            info("[openxr] the HUD and notices placed in the room at the head while the menu pointer or crosshair shows "
                 "(one space for the frame's layers)");
        }

        if (panel.visible && m_targets[kTargetPanel].acquired) {
            const Swapchain& chain = m_targets[kTargetPanel];
            quad.layerFlags = panel.blend ? XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT : 0;
            if (panel.follows_head) {
                head_locked(quad, panel.pose);
            } else {
                quad.space = m_local;
                quad.pose = xr_pose(panel.pose);
            }
            quad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
            quad.subImage.swapchain = chain.handle;
            quad.subImage.imageRect.extent = {chain.width, chain.height};
            quad.size = {panel.width, panel.height};
            layers[count++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quad);
            // 0.1.9 (LIST-0.1.9 item 25; a player on a Pimax Dream Air saw none of Jak 1's title menu or the VR menu,
            // which are on the HUD, and their log had no error from the runtime): where the HUD's layer is put, once a
            // session, so that a log tells whether it was sent and where
            if (!m_panel_told) {
                m_panel_told = true;
                char line[300];
                std::snprintf(line, sizeof line,
                              "[openxr] the HUD's layer first sent: %.2f x %.2f m, at %.2f %.2f %.2f m in %s, its "
                              "picture %u x %u%s (layer %u of the frame's)",
                              quad.size.width, quad.size.height, quad.pose.position.x, quad.pose.position.y,
                              quad.pose.position.z,
                              quad.space == m_view ? "the head's space (x right, y up, z behind)" : "the room's space",
                              static_cast<unsigned>(chain.width), static_cast<unsigned>(chain.height),
                              panel.blend ? ", see-through where nothing is drawn" : ", opaque", static_cast<unsigned>(count));
                info(line);
            }
        }

        // TASM2 0.3.0 the port's options: in the room where they were opened, over the game's pictures, under the
        // notices and the pointer
        if (m_options.shown && !m_menu_failed && draw_menu()) {
            menu.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            menu.space = m_local;
            menu.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
            menu.subImage.swapchain = m_menu_chain.handle;
            menu.subImage.imageRect.extent = {m_menu_chain.width, m_menu_chain.height};
            menu.pose = xr_pose(m_options.pose);
            menu.size = {m_options.width, m_options.height};
            layers[count++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&menu);
        }

        if (!m_notice.empty() && m_card_on && !m_card_failed && draw_card()) {
            // 0.5.0: a hint card in the room, low in the view and lazily following it (as the HUD), 0.8 m wide at
            // 1.45 m (about 30 degrees; 0.4.0's was 1.3 m locked to the head above the middle of the view: half of it)
            notice.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            notice.space = m_local;
            notice.pose = xr_pose(card_pose());
            notice.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
            notice.subImage.swapchain = m_card_chain.handle;
            notice.subImage.imageRect.extent = {m_card_chain.width, m_card_chain.height};
            notice.size = {0.8f, 0.8f * static_cast<float>(kCardHeight) / static_cast<float>(kCardWidth)};
            layers[count++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&notice);
        } else if (!m_notice.empty() && draw_notice()) {
            notice.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            head_locked(notice, Pose{{0, -0.26f, -1.5f}, {}});  // 0.5.0: low in the view, as the card
            notice.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
            notice.subImage.swapchain = m_notice_chain.handle;
            notice.subImage.imageRect.extent = {m_notice_chain.width, m_notice_chain.height};
            notice.size = {0.9f, 0.9f * static_cast<float>(kNoticeHeight) / static_cast<float>(kNoticeWidth)};
            layers[count++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&notice);
        }

        // 0.1.3 Show performance: its line low in the view, small, both eyes.
        if (!m_perf_text.empty() && draw_perf()) {
            perf.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            head_locked(perf, Pose{{0, -0.36f, -1.5f}, {}});
            perf.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
            perf.subImage.swapchain = m_perf_chain.handle;
            perf.subImage.imageRect.extent = {m_perf_chain.width, m_perf_chain.height};
            perf.size = {0.62f, 0.62f * static_cast<float>(kNoticeHeight) / static_cast<float>(kNoticeWidth)};
            layers[count++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&perf);
        }

        if ((m_pointer.beam || m_pointer.dot || m_pointer.beam2 || m_pointer.dot2) && draw_pointer()) {
            const auto fill = [&](XrCompositionLayerQuad& layer, const Pose& pose, float width, float height,
                                  bool is_beam) {
                layer.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
                layer.space = m_local;
                layer.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
                layer.subImage.swapchain = m_pointer_chain.handle;
                // SH3 Quest VR: the picture's left square is the dot, its right square the beam (draw_pointer).
                // (is_beam: the dot's size changes with dot_scale, session 12)
                layer.subImage.imageRect.offset = {is_beam ? kPointerSize + kPointerGap : 0, 0};
                layer.subImage.imageRect.extent = {kPointerSize, kPointerSize};
                layer.pose = xr_pose(pose);
                layer.size = {width, height};
                layers[count++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&layer);
            };
            if (m_pointer.beam) {
                fill(beam, m_pointer.beam_pose, m_pointer.beam_length, kBeamWidth, true);
            }
            if (m_pointer.dot) {
                const float s = kDotSize * std::clamp(m_pointer.dot_scale, 0.5f, 2.0f);
                fill(dot, m_pointer.dot_pose, s, s, false);
            }
            if (m_pointer.beam2) {
                fill(beam2, m_pointer.beam2_pose, m_pointer.beam2_length, kBeamWidth, true);
            }
            if (m_pointer.dot2) {
                fill(dot2, m_pointer.dot2_pose, kDotSize, kDotSize, false);
            }
        }

#if defined(_WIN32)
        test_shots();
#endif
        release_targets();

        // With smoother frames the headset paces the game at half its rate: each picture has two periods, and the next
        // display is two periods on (begin_frame's count of missed displays).
        m_frame_periods = warped ? 2 : 1;
        if (m_work_start > 0.0) {
            const double work = now_seconds() - m_work_start;
            m_work_seconds += work;
            m_work_most = std::max(m_work_most, work);
            const double budget = m_display_period_seconds > 0 ? m_display_period_seconds : m_period_seconds;
            m_work_over += work > budget * m_frame_periods ? 1 : 0;
            m_last_work = work;  // 0.1.3: dynamic resolution's "did a smaller picture help"
            m_work_start = 0.0;
        }

        XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};
        end.displayTime = m_frame_time;
        end.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
        end.layerCount = count;
        end.layers = count > 0 ? layers : nullptr;
        const double end_from = now_seconds();
        check(xrEndFrame(m_session, &end), "xrEndFrame");
        frame_breakdown(end_from);
        sample_metrics();
    }

    // 0.1.5 (the owner's 0.1.4 logs: "most 2021.47" ms, one frame each in successive 10 s spells, and the headset's
    // black): a frame that took over 250 ms, or a part of it over 150 ms, is told with its parts, so a player's log
    // says where the time went: the game's own time before the frame (its update since the last frame ended),
    // xrWaitFrame (the headset's pacing), xrBeginFrame, the frame's work (the game's drawing and VR's), of which the
    // waits for swapchain images (the slowest one's size), and xrEndFrame. At most 40 a run.
    void frame_breakdown(double end_from) {
        const double now = now_seconds();
        const double ended = now - end_from, total = m_fb_start > 0.0 ? now - m_fb_start + m_fb_outside : 0.0;
        const double work = end_from - m_fb_start - m_fb_wait - m_fb_begin;
        m_fb_end_done = now;
        ++m_fb_frames;
        const double longest = std::max({m_fb_outside, m_fb_wait, m_fb_begin, work, ended});
        if ((total < 0.25 && longest < 0.15) || m_fb_told >= 40) {
            return;
        }
        ++m_fb_told;
        char line[400];
        std::snprintf(line, sizeof line,
                      "[vr-frame] frame %ld took %.0f ms: the game before it %.0f, xrWaitFrame %.0f, xrBeginFrame %.0f, "
                      "the frame's work %.0f (waiting for images %.0f, the slowest %dx%d %.0f), xrEndFrame %.0f%s",
                      m_fb_frames, total * 1000.0, m_fb_outside * 1000.0, m_fb_wait * 1000.0, m_fb_begin * 1000.0,
                      work * 1000.0, m_fb_acquire * 1000.0, m_fb_acquire_w, m_fb_acquire_h,
                      m_fb_acquire_most * 1000.0, ended * 1000.0, m_fb_told == 40 ? " (the last such line)" : "");
        warn(line);
    }

    void haptic(Hand hand, float strength, float seconds, float hertz) override {
        if (!m_running || !m_focused) {
            return;
        }
        XrHapticActionInfo info{XR_TYPE_HAPTIC_ACTION_INFO};
        info.action = m_haptic;
        info.subactionPath = m_hand_path[hand];
        XrHapticVibration vibration{XR_TYPE_HAPTIC_VIBRATION};
        vibration.amplitude = std::clamp(strength, 0.0f, 1.0f);
        vibration.duration = static_cast<XrDuration>(seconds * 1e9f);
        vibration.frequency = hertz > 0.0f ? hertz : XR_FREQUENCY_UNSPECIFIED;
        xrApplyHapticFeedback(m_session, &info,
                              reinterpret_cast<const XrHapticBaseHeader*>(&vibration));
    }

    void show_pointer(const PointerLayers& pointer) override { m_pointer = pointer; }

    void show_notice(const char* text) override {
        m_notice = text != nullptr ? text : "";
        m_notice_pixels.clear();
        m_card_on = false;
    }

    void show_notice_picture(const std::uint8_t* rgba) override {
        if (rgba == nullptr) {
            m_card_on = false;
            return;
        }
        m_card_pixels.assign(rgba, rgba + static_cast<std::size_t>(kCardWidth) * kCardHeight * 4);
        m_card_on = true;
        m_card_fresh = true;
        m_card_placed = false;  // a new card: where the eyes look now
    }

    // 0.5.0: the hint card's place in LOCAL: 1.45 m out, 0.30 m under the eyes, turned up to face them; it stays put
    // for small looks and follows a turn of the head past 0.35 rad (yaw) at up to 2.5 rad/s, as the HUD does.
    Pose card_pose() {
        const Pose& head = m_head_local;
        const float yaw = quest::tracking_yaw(head.orientation);
        const double now = now_seconds();
        const float dt = m_card_last > 0 ? static_cast<float>(std::clamp(now - m_card_last, 0.0, 0.1)) : 0.0f;
        m_card_last = now;
        if (!m_card_placed) {
            m_card_placed = true;
            m_card_yaw = yaw;
            m_card_pos = head.position;
        }
        const float off = quest::wrap_angle(yaw - m_card_yaw);
        const float dead = 0.35f;
        if (std::fabs(off) > dead) {
            const float want = off - std::copysign(dead, off);
            const float step = std::clamp(want, -2.5f * dt, 2.5f * dt);
            m_card_yaw = quest::wrap_angle(m_card_yaw + step);
        }
        const float k = std::min(1.0f, 6.0f * dt);
        m_card_pos = m_card_pos + (head.position - m_card_pos) * k;
        const Quat q = quest::yaw_quat(m_card_yaw);
        const float tilt = std::atan2(0.30f, 1.45f);  // faces the eyes from below them
        const Quat up = {std::sin(tilt / 2), 0.0f, 0.0f, std::cos(tilt / 2)};
        return Pose{m_card_pos + quest::rotate(q, Vec3{0.0f, -0.30f, -1.45f}), q * up};
    }

    void show_performance(const char* text) override {
        const std::string next = text != nullptr ? text : "";
        if (next != m_perf_text) {
            m_perf_text = next;
            m_perf_pixels.clear();
        }
    }

    void show_crosshair(const CrosshairLayer& crosshair) override { m_cross = crosshair; }
    void show_wrist(const WristLayer& wrist) override { m_wrist = wrist; }
    void show_minimap(const MinimapLayer& minimap) override { m_minimap = minimap; }
    void show_hold(const HoldLayer& hold) override { m_hold = hold; }
    void show_menu(const MenuLayer& menu) override {
        if (menu.shown && menu.pixels != nullptr && menu.serial != m_menu_serial) {
            m_menu_pixels.assign(menu.pixels, menu.pixels + static_cast<std::size_t>(kMenuWidth) * kMenuHeight * 4);
            m_menu_serial = menu.serial;
            m_menu_fresh = true;
        }
        m_options = menu;
        m_options.pixels = nullptr;  // (the copy above is the one drawn)
        m_options.shown = menu.shown && !m_menu_pixels.empty();
    }

    bool wants_exit() const override { return m_exiting; }

    void stop() override {
        if (m_session != XR_NULL_HANDLE) {
            release_targets();
            if (m_running) {
                xrEndSession(m_session);
                m_running = false;
            }
            for (Swapchain& chain : m_targets) {
                if (chain.handle != XR_NULL_HANDLE) {
                    xrDestroySwapchain(chain.handle);
                    chain.handle = XR_NULL_HANDLE;
                }
            }
            for (int eye = 0; eye < 2; ++eye) {
                for (Swapchain* chain : {&m_motion[eye], &m_motion_depth[eye]}) {
                    if (chain->handle != XR_NULL_HANDLE) {
                        xrDestroySwapchain(chain->handle);
                        chain->handle = XR_NULL_HANDLE;
                    }
                }
            }
            m_space_warp_ready = false;
            if (m_notice_chain.handle != XR_NULL_HANDLE) {
                xrDestroySwapchain(m_notice_chain.handle);
                m_notice_chain.handle = XR_NULL_HANDLE;
            }
            if (m_perf_chain.handle != XR_NULL_HANDLE) {
                xrDestroySwapchain(m_perf_chain.handle);
                m_perf_chain.handle = XR_NULL_HANDLE;
            }
            m_perf_ready = false;
            if (m_cross_chain.handle != XR_NULL_HANDLE) {
                xrDestroySwapchain(m_cross_chain.handle);
                m_cross_chain.handle = XR_NULL_HANDLE;
            }
            m_cross_key = -1;
            if (m_wrist_chain.handle != XR_NULL_HANDLE) {
                xrDestroySwapchain(m_wrist_chain.handle);
                m_wrist_chain.handle = XR_NULL_HANDLE;
            }
            m_wrist_key = -1;
            if (m_hold_chain.handle != XR_NULL_HANDLE) {
                xrDestroySwapchain(m_hold_chain.handle);
                m_hold_chain.handle = XR_NULL_HANDLE;
            }
            m_hold_key = -1;
            if (m_menu_chain.handle != XR_NULL_HANDLE) {
                xrDestroySwapchain(m_menu_chain.handle);
                m_menu_chain.handle = XR_NULL_HANDLE;
            }
            if (m_card_chain.handle != XR_NULL_HANDLE) {
                xrDestroySwapchain(m_card_chain.handle);
                m_card_chain.handle = XR_NULL_HANDLE;
            }
            m_card_fresh = true;
            m_menu_fresh = true;
            if (m_pointer_chain.handle != XR_NULL_HANDLE) {
                xrDestroySwapchain(m_pointer_chain.handle);
                m_pointer_chain.handle = XR_NULL_HANDLE;
            }
            xrDestroySession(m_session);
            m_session = XR_NULL_HANDLE;
        }
#if defined(_WIN32)
        if (m_instance != XR_NULL_HANDLE && xrDestroyInstance != nullptr) {
#else
        if (m_instance != XR_NULL_HANDLE) {
#endif
            xrDestroyInstance(m_instance);
            m_instance = XR_NULL_HANDLE;
        }
    }

private:
    void info(const std::string& text) const { m_log(kInfo, text.c_str()); }
    void warn(const std::string& text) const { m_log(kWarn, text.c_str()); }

    bool check(XrResult result, const char* what) {
        if (XR_SUCCEEDED(result)) {
            return true;
        }
        char name[XR_MAX_RESULT_STRING_SIZE] = "unknown";
#if defined(_WIN32)
        if (m_instance != XR_NULL_HANDLE && xrResultToString != nullptr) {
#else
        if (m_instance != XR_NULL_HANDLE) {
#endif
            xrResultToString(m_instance, result, name);
        }
        m_log(kError, (std::string("[openxr] ") + what + ": " + name + " ("
                       + std::to_string(static_cast<int>(result)) + ")").c_str());
        m_last_error = std::string(what) + ": " + name;
        return false;
    }

    template <class Fn>
    Fn proc(const char* name) {
        PFN_xrVoidFunction fn = nullptr;
        xrGetInstanceProcAddr(m_instance, name, &fn);
        return reinterpret_cast<Fn>(fn);
    }

#if defined(_WIN32)
    // The Khronos loader: beside this library first (the release puts it there), then where Windows looks.
    bool open_loader(std::string& why) {
        HMODULE self = nullptr;
        wchar_t path[MAX_PATH] = L"";
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&module_marker), &self);
        const DWORD length = self != nullptr ? GetModuleFileNameW(self, path, MAX_PATH) : 0;
        std::wstring beside(path, length);
        beside = beside.substr(0, beside.find_last_of(L"\\/") + 1) + L"openxr_loader.dll";
        m_loader = length > 0 ? LoadLibraryW(beside.c_str()) : nullptr;
        if (m_loader == nullptr) {
            m_loader = LoadLibraryW(L"openxr_loader.dll");
        }
        if (m_loader == nullptr) {
            why = "openxr_loader.dll was not found beside SH3QuestVR.exe";
            return false;
        }
        xrGetInstanceProcAddr =
            reinterpret_cast<PFN_xrGetInstanceProcAddr>(GetProcAddress(m_loader, "xrGetInstanceProcAddr"));
        bool found = xrGetInstanceProcAddr != nullptr;
#define QUEST_XR_FIND(name)                                                                                            \
    found = found && XR_SUCCEEDED(xrGetInstanceProcAddr(XR_NULL_HANDLE, #name,                                        \
                                                        reinterpret_cast<PFN_xrVoidFunction*>(&name)));
        QUEST_XR_EARLY_CALLS(QUEST_XR_FIND)
#undef QUEST_XR_FIND
        if (!found) {
            why = "openxr_loader.dll is not the OpenXR loader";
            return false;
        }
        return true;
    }

    // Once there is an instance: the rest of the calls.
    bool find_calls(std::string& why) {
        bool found = true;
#define QUEST_XR_FIND(name)                                                                                            \
    found = found && XR_SUCCEEDED(xrGetInstanceProcAddr(m_instance, #name, reinterpret_cast<PFN_xrVoidFunction*>(&name)));
        QUEST_XR_CALLS(QUEST_XR_FIND)
#undef QUEST_XR_FIND
        if (!found) {
            why = "the OpenXR runtime lacks a core call";
        }
        return found;
    }

    static std::string registry_text(const char* value) {
        char text[1024] = "";
        DWORD size = sizeof text;
        if (RegGetValueA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Khronos\\OpenXR\\1", value, RRF_RT_REG_SZ, nullptr, text, &size)
            != ERROR_SUCCESS) {
            return {};
        }
        return text;
    }

    // SteamVR's runtime manifest, from the runtimes Windows lists, or where Steam puts it.
    static std::string steamvr_runtime() {
        HKEY key = nullptr;
        std::string found;
        if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Khronos\\OpenXR\\1\\AvailableRuntimes", 0, KEY_READ, &key)
            == ERROR_SUCCESS) {
            char name[1024];
            for (DWORD i = 0;; ++i) {
                DWORD size = sizeof name;
                if (RegEnumValueA(key, i, name, &size, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) {
                    break;
                }
                std::string path(name, size);
                std::string lower = path;
                std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return std::tolower(c); });
                if (lower.find("steamxr") != std::string::npos && GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
                    found = path;
                    break;
                }
            }
            RegCloseKey(key);
        }
        const char* fallback = "C:\\Program Files (x86)\\Steam\\steamapps\\common\\SteamVR\\steamxr_win64.json";
        if (found.empty() && GetFileAttributesA(fallback) != INVALID_FILE_ATTRIBUTES) {
            found = fallback;
        }
        return found;
    }

    std::vector<XrExtensionProperties> runtime_extensions() {
        uint32_t count = 0;
        std::vector<XrExtensionProperties> available;
        if (XR_SUCCEEDED(xrEnumerateInstanceExtensionProperties(nullptr, 0, &count, nullptr))) {
            available.resize(count, XrExtensionProperties{XR_TYPE_EXTENSION_PROPERTIES});
            xrEnumerateInstanceExtensionProperties(nullptr, count, &count, available.data());
            available.resize(count);
        }
        return available;
    }

    static bool listed(const std::vector<XrExtensionProperties>& available, const char* name) {
        return std::any_of(available.begin(), available.end(),
                           [&](const auto& e) { return std::strcmp(e.extensionName, name) == 0; });
    }

    // The player's own runtime when it has OpenGL; when it has none (Windows Mixed Reality's) or none is set,
    // SteamVR's, for this game only (XR_RUNTIME_JSON in this process): Windows' setting is not touched. A
    // runtime the player set in XR_RUNTIME_JSON themselves is theirs.
    bool initialize_loader(std::string& why) {
        if (!open_loader(why)) {
            return false;
        }
        const std::string active = registry_text("ActiveRuntime");
        const bool chosen = std::getenv("XR_RUNTIME_JSON") != nullptr;
        info("[openxr] the PC's OpenXR runtime: " + (chosen ? std::string(std::getenv("XR_RUNTIME_JSON")) + " (XR_RUNTIME_JSON)"
                                                            : active.empty() ? std::string("none set") : active));
        if (listed(runtime_extensions(), XR_KHR_OPENGL_ENABLE_EXTENSION_NAME) || chosen) {
            return true;
        }
        const std::string steamvr = steamvr_runtime();
        if (steamvr.empty() || steamvr == active) {
            why = active.empty() ? "no OpenXR runtime is set on this PC: start SteamVR (or your headset's PC app) once"
                                 : "the PC's OpenXR runtime has no OpenGL, and SteamVR is not installed";
            return false;
        }
        warn("[openxr] that runtime has no OpenGL: SteamVR's is used for this game (" + steamvr + ")");
        FreeLibrary(m_loader);
        m_loader = nullptr;
        _putenv_s("XR_RUNTIME_JSON", steamvr.c_str());
        SetEnvironmentVariableA("XR_RUNTIME_JSON", steamvr.c_str());
        return open_loader(why);
    }
#else
    // TASM2 Quest VR: the Java VM and the game's activity, as the port gave them (set_android_context).
    bool initialize_loader(std::string& why) {
        if (g_android_vm == nullptr || g_android_activity == nullptr) {
            why = "no Java VM or activity";
            return false;
        }
        m_vm = static_cast<JavaVM*>(g_android_vm);
        m_activity = static_cast<jobject>(g_android_activity);  // a global reference the port keeps

        PFN_xrInitializeLoaderKHR initialize = nullptr;
        if (!check(xrGetInstanceProcAddr(XR_NULL_HANDLE, "xrInitializeLoaderKHR",
                                         reinterpret_cast<PFN_xrVoidFunction*>(&initialize)),
                   "xrGetInstanceProcAddr(xrInitializeLoaderKHR)")) {
            why = m_last_error;
            return false;
        }
        XrLoaderInitInfoAndroidKHR init{XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR};
        init.applicationVM = m_vm;
        init.applicationContext = m_activity;
        if (!check(initialize(reinterpret_cast<const XrLoaderInitInfoBaseHeaderKHR*>(&init)),
                   "xrInitializeLoaderKHR")) {
            why = m_last_error;
            return false;
        }
        return true;
    }
#endif

#if defined(_WIN32)
    // The controller families named by extensions, each enabled where the runtime has it, for its bindings.
    static constexpr const char* kControllerExtensions[] = {
        "XR_META_touch_controller_plus", "XR_FB_touch_controller_pro", "XR_BD_controller_interaction",
        "XR_HTC_vive_cosmos_controller_interaction", "XR_HTC_vive_focus3_controller_interaction",
        "XR_EXT_hp_mixed_reality_controller", "XR_EXT_samsung_odyssey_controller",
    };

    bool create_instance(std::string& why) {
        const std::vector<XrExtensionProperties> available = runtime_extensions();
        if (!listed(available, XR_KHR_OPENGL_ENABLE_EXTENSION_NAME)) {
            why = "the OpenXR runtime has no OpenGL support: make SteamVR the OpenXR runtime";
            return false;
        }
        std::vector<const char*> extensions = {XR_KHR_OPENGL_ENABLE_EXTENSION_NAME};
        m_refresh_extension = listed(available, kRefreshExtension);
        m_performance_extension = listed(available, XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME);
        if (m_refresh_extension) {
            extensions.push_back(kRefreshExtension);
        }
        if (m_performance_extension) {
            extensions.push_back(XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME);
        }
        m_time_extension = listed(available, XR_KHR_WIN32_CONVERT_PERFORMANCE_COUNTER_TIME_EXTENSION_NAME);
        if (m_time_extension) {
            extensions.push_back(XR_KHR_WIN32_CONVERT_PERFORMANCE_COUNTER_TIME_EXTENSION_NAME);
        }
        for (const char* name : kControllerExtensions) {
            if (listed(available, name)) {
                extensions.push_back(name);
                m_enabled.push_back(name);
            }
        }
        XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
        std::strncpy(create.applicationInfo.applicationName, "Jak and Daxter VR", XR_MAX_APPLICATION_NAME_SIZE - 1);
        create.applicationInfo.applicationVersion = 1;
        std::strncpy(create.applicationInfo.engineName, "OpenRAC", XR_MAX_ENGINE_NAME_SIZE - 1);
        create.applicationInfo.apiVersion = XR_API_VERSION_1_0;
        create.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
        create.enabledExtensionNames = extensions.data();
        if (!check(xrCreateInstance(&create, &m_instance), "xrCreateInstance")) {
            // (0.1.18, the PC VR release: said plainly in the box)
            why = m_last_error + " (the runtime is not running or did not answer: start SteamVR, Virtual Desktop's "
                                 "Streamer or Quest Link first)";
            return false;
        }
        if (!find_calls(why)) {
            return false;
        }
        find_clock();
        auto properties_fn = proc<PFN_xrGetInstanceProperties>("xrGetInstanceProperties");
        XrInstanceProperties runtime{XR_TYPE_INSTANCE_PROPERTIES};
        if (properties_fn != nullptr && XR_SUCCEEDED(properties_fn(m_instance, &runtime))) {
            m_runtime_name = runtime.runtimeName;  // (0.1.18: named when no headset comes, find_system)
            info(std::string("[openxr] runtime: ") + runtime.runtimeName + " "
                 + std::to_string(XR_VERSION_MAJOR(runtime.runtimeVersion)) + "."
                 + std::to_string(XR_VERSION_MINOR(runtime.runtimeVersion)) + "."
                 + std::to_string(XR_VERSION_PATCH(runtime.runtimeVersion)));
        }
        return find_system(why);
    }
#else
    bool create_instance(std::string& why) {
        uint32_t count = 0;
        std::vector<XrExtensionProperties> available;
        if (check(xrEnumerateInstanceExtensionProperties(nullptr, 0, &count, nullptr),
                  "xrEnumerateInstanceExtensionProperties")) {
            available.resize(count, XrExtensionProperties{XR_TYPE_EXTENSION_PROPERTIES});
            xrEnumerateInstanceExtensionProperties(nullptr, count, &count, available.data());
        }
        const auto has = [&](const char* name) {
            return std::any_of(available.begin(), available.end(), [&](const auto& e) {
                return std::strcmp(e.extensionName, name) == 0;
            });
        };
        if (!has(XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME)) {
            why = "the OpenXR runtime has no OpenGL ES support, or no runtime is installed";
            return false;
        }
        std::vector<const char*> extensions = {XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME,
                                               XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME};
        m_refresh_extension = has(kRefreshExtension);
        m_performance_extension = has(XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME);
        m_thread_extension = has(XR_KHR_ANDROID_THREAD_SETTINGS_EXTENSION_NAME);
        if (m_refresh_extension) {
            extensions.push_back(kRefreshExtension);
        }
        if (m_performance_extension) {
            extensions.push_back(XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME);
        }
        if (m_thread_extension) {
            extensions.push_back(XR_KHR_ANDROID_THREAD_SETTINGS_EXTENSION_NAME);
        }
        m_time_extension = has(XR_KHR_CONVERT_TIMESPEC_TIME_EXTENSION_NAME);
        if (m_time_extension) {
            extensions.push_back(XR_KHR_CONVERT_TIMESPEC_TIME_EXTENSION_NAME);
        }
        // 0.6.1: the headset's performance counters (the GPU's time a frame), for the log
        m_metrics_extension = has(XR_META_PERFORMANCE_METRICS_EXTENSION_NAME);
        if (m_metrics_extension) {
            extensions.push_back(XR_META_PERFORMANCE_METRICS_EXTENSION_NAME);
        }
        // Smoother frames, where the runtime has it and the launcher's option is on.
        m_space_warp_extension = m_settings.space_warp && has(XR_FB_SPACE_WARP_EXTENSION_NAME);
        if (m_space_warp_extension) {
            extensions.push_back(XR_FB_SPACE_WARP_EXTENSION_NAME);
        } else if (m_settings.space_warp) {
            info("[openxr] smoother frames: the runtime has no XR_FB_space_warp");
        }
        // Sharpening (0.1.1), where the runtime has it and the VR menu's option is on.
        m_sharpen_extension = m_settings.sharpen > 0 && has(XR_FB_COMPOSITION_LAYER_SETTINGS_EXTENSION_NAME);
        if (m_sharpen_extension) {
            extensions.push_back(XR_FB_COMPOSITION_LAYER_SETTINGS_EXTENSION_NAME);
            info(m_settings.sharpen >= 2 ? "[openxr] sharpening: strong" : "[openxr] sharpening: normal");
        } else if (m_settings.sharpen > 0) {
            info("[openxr] sharpening: the runtime has no XR_FB_composition_layer_settings");
        }

        XrInstanceCreateInfoAndroidKHR android{XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR};
        android.applicationVM = m_vm;
        android.applicationActivity = m_activity;
        XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
        create.next = &android;
        std::strncpy(create.applicationInfo.applicationName, "Jak and Daxter Quest VR",
                     XR_MAX_APPLICATION_NAME_SIZE - 1);
        create.applicationInfo.applicationVersion = 1;
        std::strncpy(create.applicationInfo.engineName, "OpenRAC", XR_MAX_ENGINE_NAME_SIZE - 1);
        create.applicationInfo.apiVersion = XR_API_VERSION_1_0;
        create.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
        create.enabledExtensionNames = extensions.data();
        if (!check(xrCreateInstance(&create, &m_instance), "xrCreateInstance")) {
            why = m_last_error;
            return false;
        }
        find_clock();
        return find_system(why);
    }
#endif

    // The runtime's clock against this system's (XR_KHR_win32_convert_performance_counter_time on Windows,
    // XR_KHR_convert_timespec_time on Android), for when the next frame is shown (next_display_in).
    void find_clock() {
        if (m_time_extension) {
#if defined(_WIN32)
            m_clock = proc<PFN_xrConvertWin32PerformanceCounterToTimeKHR>("xrConvertWin32PerformanceCounterToTimeKHR");
#else
            m_clock = proc<PFN_xrConvertTimespecTimeToTimeKHR>("xrConvertTimespecTimeToTimeKHR");
#endif
        }
        info(m_clock != nullptr ? "[openxr] frame timing: the scene blended for the headset's display times"
                                : "[openxr] frame timing: the runtime does not convert its clock; the scene blended "
                                  "for the port's own guess");
    }

    // The runtime's clock now; 0 where it cannot say.
    XrTime xr_now() const {
        if (m_clock == nullptr) {
            return 0;
        }
        XrTime time = 0;
#if defined(_WIN32)
        LARGE_INTEGER counter;
        QueryPerformanceCounter(&counter);
        return XR_SUCCEEDED(m_clock(m_instance, &counter, &time)) ? time : 0;
#else
        timespec now{};
        clock_gettime(CLOCK_MONOTONIC, &now);
        return XR_SUCCEEDED(m_clock(m_instance, &now, &time)) ? time : 0;
#endif
    }

    // A frame's display time from xrWaitFrame: the steps between them lately, and how far ahead of the wait's return
    // it was (a frame begun late is shown no sooner than that from its start).
    void note_display(XrTime display) {
        if (m_last_display != 0 && display > m_last_display) {
            m_display_steps[m_display_step_at] = display - m_last_display;
            m_display_step_at = (m_display_step_at + 1) % kDisplaySteps;
        }
        m_last_display = display;
        const XrTime now = xr_now();
        if (now != 0 && display > now) {
            m_display_ahead[m_display_ahead_at] = display - now;
            m_display_ahead_at = (m_display_ahead_at + 1) % kDisplaySteps;
        }
    }

    // The next frame's display time: the last one and the steps' median (one refresh, or two while the headset paces
    // the game at half its rate), later by steps where the frame begins too late for it.
    std::int64_t next_display_in() override {
        if (!m_running || m_last_display == 0) {
            return 0;
        }
        const XrTime now = xr_now();
        XrDuration steps[kDisplaySteps];
        XrDuration aheads[kDisplaySteps];
        std::copy(std::begin(m_display_steps), std::end(m_display_steps), steps);
        std::copy(std::begin(m_display_ahead), std::end(m_display_ahead), aheads);
        std::sort(std::begin(steps), std::end(steps));
        std::sort(std::begin(aheads), std::end(aheads));
        const XrDuration step = steps[kDisplaySteps / 2];
        const XrDuration ahead = aheads[0];  // the least: 0 until the runs fill (then no later steps are added)
        if (now == 0 || step <= 0) {
            return 0;
        }
        XrTime next = m_last_display + step;
        for (int i = 0; i < 8 && next < now + ahead; ++i) {
            next += step;
        }
        const XrDuration in = next - now;
        return in > 0 && in < 500000000 ? in : 0;
    }

    // The grips at a later display time (xrLocateSpace takes any time and needs no outside lock; the spaces are made
    // once at the start).
    bool locate_grips(std::int64_t at, Pose grip[2], bool valid[2]) override {
        if (!m_running || !m_focused || at <= 0 || m_local == XR_NULL_HANDLE) {
            return false;
        }
        const XrSpaceLocationFlags want = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
        for (int hand = 0; hand < 2; ++hand) {
            XrSpaceLocation where{XR_TYPE_SPACE_LOCATION};
            valid[hand] = m_grip_space[hand] != XR_NULL_HANDLE
                          && XR_SUCCEEDED(xrLocateSpace(m_grip_space[hand], m_local, static_cast<XrTime>(at), &where))
                          && (where.locationFlags & want) == want;
            if (valid[hand]) {
                grip[hand] = pose_of(where.pose);
            }
        }
        return true;
    }

    bool find_system(std::string& why) {
        XrSystemGetInfo system{XR_TYPE_SYSTEM_GET_INFO};
        system.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
#if defined(_WIN32)
        // SH3 Quest VR 0.1.18 (the PC VR release): a PC runtime answers XR_ERROR_FORM_FACTOR_UNAVAILABLE while its
        // headset is not there yet (Virtual Desktop's before the headset connects, SteamVR's while it starts it);
        // OpenXR asks an app to try again, so it is asked every half second for 15 s, and if none comes the reason is
        // said plainly.
        XrResult got = xrGetSystem(m_instance, &system, &m_system);
        if (got == XR_ERROR_FORM_FACTOR_UNAVAILABLE) {
            info("[openxr] the runtime has no headset yet (XR_ERROR_FORM_FACTOR_UNAVAILABLE): asked again for 15 s");
            for (int i = 0; i < 30 && got == XR_ERROR_FORM_FACTOR_UNAVAILABLE; i++) {
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                got = xrGetSystem(m_instance, &system, &m_system);
            }
            if (got == XR_ERROR_FORM_FACTOR_UNAVAILABLE) {
                check(got, "xrGetSystem");
                why = "the OpenXR runtime found no headset in 15 s (" + m_runtime_name
                      + "): connect the headset (Virtual Desktop: connect it to the Streamer; Quest Link: start Link; "
                        "SteamVR: the headset shown in SteamVR's window)";
                return false;
            }
            if (XR_SUCCEEDED(got)) info("[openxr] the headset came");
        }
        if (!check(got, "xrGetSystem")) {
            why = m_last_error;
            return false;
        }
#else
        if (!check(xrGetSystem(m_instance, &system, &m_system), "xrGetSystem")) {
            why = m_last_error;
            return false;
        }
#endif
        XrSystemProperties properties{XR_TYPE_SYSTEM_PROPERTIES};
        XrSystemSpaceWarpPropertiesFB warp{XR_TYPE_SYSTEM_SPACE_WARP_PROPERTIES_FB};
        if (m_space_warp_extension) {
            properties.next = &warp;
        }
        if (XR_SUCCEEDED(xrGetSystemProperties(m_instance, m_system, &properties))) {
            info(std::string("[openxr] system: ") + properties.systemName);
            if (m_space_warp_extension) {
                m_motion_width = static_cast<int>(warp.recommendedMotionVectorImageRectWidth);
                m_motion_height = static_cast<int>(warp.recommendedMotionVectorImageRectHeight);
            }
        }
        return true;
    }

    bool create_session(std::string& why) {
#if defined(_WIN32)
        auto requirements_fn = proc<PFN_xrGetOpenGLGraphicsRequirementsKHR>("xrGetOpenGLGraphicsRequirementsKHR");
        XrGraphicsRequirementsOpenGLKHR requirements{XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_KHR};
        if (requirements_fn == nullptr
            || !check(requirements_fn(m_instance, m_system, &requirements), "xrGetOpenGLGraphicsRequirementsKHR")) {
            why = "the runtime gave no OpenGL requirements";
            return false;
        }
        GLint major = 0, minor = 0;
        glGetIntegerv(GL_MAJOR_VERSION, &major);
        glGetIntegerv(GL_MINOR_VERSION, &minor);
        info("[openxr] the game's OpenGL " + std::to_string(major) + "." + std::to_string(minor) + "; the runtime asks "
             + std::to_string(XR_VERSION_MAJOR(requirements.minApiVersionSupported)) + "."
             + std::to_string(XR_VERSION_MINOR(requirements.minApiVersionSupported)) + " or later");
        XrGraphicsBindingOpenGLWin32KHR binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_WIN32_KHR};
        binding.hDC = wglGetCurrentDC();
        binding.hGLRC = wglGetCurrentContext();
        if (binding.hDC == nullptr || binding.hGLRC == nullptr) {
            why = "no OpenGL context is current";
            return false;
        }
#else
        auto requirements_fn =
            proc<PFN_xrGetOpenGLESGraphicsRequirementsKHR>("xrGetOpenGLESGraphicsRequirementsKHR");
        XrGraphicsRequirementsOpenGLESKHR requirements{XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR};
        if (requirements_fn == nullptr
            || !check(requirements_fn(m_instance, m_system, &requirements),
                      "xrGetOpenGLESGraphicsRequirementsKHR")) {
            why = "the runtime gave no OpenGL ES requirements";
            return false;
        }

        EGLDisplay display = eglGetCurrentDisplay();
        EGLContext context = eglGetCurrentContext();
        if (display == EGL_NO_DISPLAY || context == EGL_NO_CONTEXT) {
            why = "no OpenGL ES context is current";
            return false;
        }
        EGLint config_id = 0;
        EGLint configs = 0;
        EGLConfig config = nullptr;
        eglQueryContext(display, context, EGL_CONFIG_ID, &config_id);
        const EGLint attributes[] = {EGL_CONFIG_ID, config_id, EGL_NONE};
        eglChooseConfig(display, attributes, &config, 1, &configs);

        XrGraphicsBindingOpenGLESAndroidKHR binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR};
        binding.display = display;
        binding.config = configs > 0 ? config : nullptr;
        binding.context = context;
#endif
        XrSessionCreateInfo create{XR_TYPE_SESSION_CREATE_INFO};
        create.next = &binding;
        create.systemId = m_system;
        if (!check(xrCreateSession(m_instance, &create, &m_session), "xrCreateSession")) {
            why = m_last_error;
            return false;
        }

        XrReferenceSpaceCreateInfo space{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
        space.poseInReferenceSpace.orientation.w = 1.0f;
        space.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
        if (!check(xrCreateReferenceSpace(m_session, &space, &m_local), "LOCAL space")) {
            why = m_last_error;
            return false;
        }
        space.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
        if (!check(xrCreateReferenceSpace(m_session, &space, &m_view), "VIEW space")) {
            why = m_last_error;
            return false;
        }
        // The floor, for Feet on the floor. A runtime may know none: then that option does nothing.
        space.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
        if (XR_FAILED(xrCreateReferenceSpace(m_session, &space, &m_stage))) {
            m_stage = XR_NULL_HANDLE;
        }
        return true;
    }

    // SRGB8_ALPHA8 first: the game's picture is gamma-encoded, and with encoding off it reaches
    // the compositor as the sRGB image it is. Without the switch to turn encoding off it would be
    // encoded twice, so RGBA8 is then the nearer of the two.
    bool choose_format(std::string& why) {
        uint32_t count = 0;
        if (!check(xrEnumerateSwapchainFormats(m_session, 0, &count, nullptr),
                   "xrEnumerateSwapchainFormats") || count == 0) {
            why = "the runtime offers no swapchain formats";
            return false;
        }
        std::vector<int64_t> formats(count);
        xrEnumerateSwapchainFormats(m_session, count, &count, formats.data());
        m_formats = formats;
#if defined(_WIN32)
        // Desktop OpenGL from 3.0 has the switch (GL_FRAMEBUFFER_SRGB, off unless turned on).
        GLint major = 0;
        glGetIntegerv(GL_MAJOR_VERSION, &major);
        m_srgb_control = major >= 3 || has_gl_extension("GL_ARB_framebuffer_sRGB");
#else
        m_srgb_control = has_gl_extension("GL_EXT_sRGB_write_control");
#endif
        const auto offered = [&](int64_t format) {
            return std::find(formats.begin(), formats.end(), format) != formats.end();
        };
        if (m_srgb_control && offered(GL_SRGB8_ALPHA8)) {
            m_format = GL_SRGB8_ALPHA8;
        } else if (offered(GL_RGBA8)) {
            m_format = GL_RGBA8;
        } else if (offered(GL_SRGB8_ALPHA8)) {
            m_format = GL_SRGB8_ALPHA8;
        } else {
            why = "the runtime offers neither SRGB8_ALPHA8 nor RGBA8";
            return false;
        }
        info("[openxr] swapchain format " + std::to_string(m_format) + ", sRGB write control "
             + (m_srgb_control ? "yes" : "no"));
        return true;
    }

    static bool has_gl_extension(const char* name) {
        GLint count = 0;
        glGetIntegerv(GL_NUM_EXTENSIONS, &count);
        for (GLint i = 0; i < count; ++i) {
            const auto* extension = reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, i));
            if (extension != nullptr && std::strcmp(extension, name) == 0) {
                return true;
            }
        }
        return false;
    }

    void srgb_write_control() const {
        if (m_srgb_control) {
            glDisable(GL_FRAMEBUFFER_SRGB_EXT);
        }
    }

    // A swapchain of the eyes' format, or of `format` with `usage` (the motion images').
    bool create_target(Swapchain& chain, int width, int height, std::string& why, int64_t format = 0,
                       XrSwapchainUsageFlags usage = 0) {
        XrSwapchainCreateInfo create{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        create.usageFlags = usage != 0 ? usage : XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
        create.format = format != 0 ? format : m_format;
        create.sampleCount = 1;
        create.width = static_cast<uint32_t>(width);
        create.height = static_cast<uint32_t>(height);
        create.faceCount = 1;
        create.arraySize = 1;
        create.mipCount = 1;
        if (!check(xrCreateSwapchain(m_session, &create, &chain.handle), "xrCreateSwapchain")) {
            why = m_last_error;
            return false;
        }
        chain.width = width;
        chain.height = height;
        uint32_t count = 0;
        xrEnumerateSwapchainImages(chain.handle, 0, &count, nullptr);
        chain.images.assign(count, SwapchainImage{kSwapchainImageType});
        if (!check(xrEnumerateSwapchainImages(
                       chain.handle, count, &count,
                       reinterpret_cast<XrSwapchainImageBaseHeader*>(chain.images.data())),
                   "xrEnumerateSwapchainImages") || count == 0) {
            why = m_last_error;
            return false;
        }
        return true;
    }

    bool create_targets(std::string& why) {
        XrViewConfigurationView views[2] = {{XR_TYPE_VIEW_CONFIGURATION_VIEW},
                                            {XR_TYPE_VIEW_CONFIGURATION_VIEW}};
        uint32_t count = 0;
        if (!check(xrEnumerateViewConfigurationViews(m_instance, m_system,
                                                     XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2,
                                                     &count, views),
                   "xrEnumerateViewConfigurationViews") || count != 2) {
            why = "the headset does not offer a stereo view";
            return false;
        }
        for (int eye = 0; eye < 2; ++eye) {
            const auto size = [&](uint32_t recommended, uint32_t largest) {
                const int scaled = static_cast<int>(static_cast<float>(recommended) * m_settings.resolution);
                return std::clamp(scaled & ~1, 64, static_cast<int>(largest));
            };
            const int width = size(views[eye].recommendedImageRectWidth, views[eye].maxImageRectWidth);
            const int height = size(views[eye].recommendedImageRectHeight, views[eye].maxImageRectHeight);
            if (!create_target(m_targets[kTargetLeftEye + eye], width, height, why)) {
                return false;
            }
            info("[openxr] eye " + std::to_string(eye) + ": " + std::to_string(width) + " x "
                 + std::to_string(height) + " (recommended "
                 + std::to_string(views[eye].recommendedImageRectWidth) + " x "
                 + std::to_string(views[eye].recommendedImageRectHeight) + ")");
        }
        if (!create_target(m_targets[kTargetPanel], m_settings.panel_width, m_settings.panel_height, why)) {
            return false;
        }
        // TASM2 0.6.1 the minimap on the wrist: without it the wrist shows none (acquire gives 0), nothing else changes
        std::string minimap_why;
        if (!create_target(m_targets[kTargetMinimap], kMinimapPixels, kMinimapPixels, minimap_why)) {
            if (m_targets[kTargetMinimap].handle != XR_NULL_HANDLE) xrDestroySwapchain(m_targets[kTargetMinimap].handle);
            m_targets[kTargetMinimap] = Swapchain{};
            warn("[openxr] the wrist's minimap could not be made: " + minimap_why);
        }
        create_space_warp_targets();
        return true;
    }

    // Smoother frames: a motion and a depth swapchain an eye, at the size the runtime recommends. Without them the game
    // draws every frame, as before.
    void create_space_warp_targets() {
        if (!m_space_warp_extension) {
            return;
        }
        const auto offered = [&](int64_t format) {
            return std::find(m_formats.begin(), m_formats.end(), format) != m_formats.end();
        };
        if (m_motion_width < 16 || m_motion_height < 16 || !offered(kMotionFormat) || !offered(kMotionDepthFormat)) {
            warn("[openxr] smoother frames: off, the runtime gives a motion size of " + std::to_string(m_motion_width) + " x "
                 + std::to_string(m_motion_height) + (offered(kMotionFormat) ? "" : ", no RGBA16F")
                 + (offered(kMotionDepthFormat) ? "" : ", no DEPTH24_STENCIL8"));
            return;
        }
        std::string why;
        bool made = true;
        for (int eye = 0; eye < 2 && made; ++eye) {
            made = create_target(m_motion[eye], m_motion_width, m_motion_height, why, kMotionFormat,
                                 XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT)
                   && create_target(m_motion_depth[eye], m_motion_width, m_motion_height, why, kMotionDepthFormat,
                                    XR_SWAPCHAIN_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT);
        }
        if (!made) {
            warn("[openxr] smoother frames: off, " + why);
            return;
        }
        m_space_warp_ready = true;
        m_motion_given = false;
        info("[openxr] smoother frames (Application SpaceWarp): on, motion " + std::to_string(m_motion_width) + " x "
             + std::to_string(m_motion_height) + " an eye");
    }

    XrPath path(const char* name) const {
        XrPath out = XR_NULL_PATH;
        xrStringToPath(m_instance, name, &out);
        return out;
    }

    XrAction make_action(XrActionType type, const char* name, const char* label, bool both_hands) {
        XrActionCreateInfo create{XR_TYPE_ACTION_CREATE_INFO};
        create.actionType = type;
        std::strncpy(create.actionName, name, XR_MAX_ACTION_NAME_SIZE - 1);
        std::strncpy(create.localizedActionName, label, XR_MAX_LOCALIZED_ACTION_NAME_SIZE - 1);
        if (both_hands) {
            create.countSubactionPaths = 2;
            create.subactionPaths = m_hand_path;
        }
        XrAction action = XR_NULL_HANDLE;
        check(xrCreateAction(m_set, &create, &action), name);
        return action;
    }

    bool create_actions(std::string& why) {
        m_hand_path[kLeft] = path("/user/hand/left");
        m_hand_path[kRight] = path("/user/hand/right");

        XrActionSetCreateInfo set{XR_TYPE_ACTION_SET_CREATE_INFO};
        std::strcpy(set.actionSetName, "gameplay");
        std::strcpy(set.localizedActionSetName, "Gameplay");
        if (!check(xrCreateActionSet(m_instance, &set, &m_set), "xrCreateActionSet")) {
            why = m_last_error;
            return false;
        }
        m_grip = make_action(XR_ACTION_TYPE_POSE_INPUT, "grip", "Hand", true);
        m_aim = make_action(XR_ACTION_TYPE_POSE_INPUT, "aim", "Aim", true);
        m_move = make_action(XR_ACTION_TYPE_VECTOR2F_INPUT, "move", "Walk", false);
        m_look = make_action(XR_ACTION_TYPE_VECTOR2F_INPUT, "look", "Turn", false);
        m_trigger_left = make_action(XR_ACTION_TYPE_FLOAT_INPUT, "trigger_left", "Left trigger", false);
        m_trigger_right = make_action(XR_ACTION_TYPE_FLOAT_INPUT, "trigger_right", "Right trigger", false);
        m_squeeze_left = make_action(XR_ACTION_TYPE_FLOAT_INPUT, "squeeze_left", "Left grip", false);
        m_squeeze_right = make_action(XR_ACTION_TYPE_FLOAT_INPUT, "squeeze_right", "Right grip", false);
        m_click_left = make_action(XR_ACTION_TYPE_BOOLEAN_INPUT, "click_left", "Left stick click", false);
        m_click_right = make_action(XR_ACTION_TYPE_BOOLEAN_INPUT, "click_right", "Right stick click", false);
        m_menu = make_action(XR_ACTION_TYPE_BOOLEAN_INPUT, "button_menu", "Menu", false);
        m_a = make_action(XR_ACTION_TYPE_BOOLEAN_INPUT, "button_a", "A", false);
        m_b = make_action(XR_ACTION_TYPE_BOOLEAN_INPUT, "button_b", "B", false);
        m_x = make_action(XR_ACTION_TYPE_BOOLEAN_INPUT, "button_x", "X", false);
        m_y = make_action(XR_ACTION_TYPE_BOOLEAN_INPUT, "button_y", "Y", false);
        m_first_left = make_action(XR_ACTION_TYPE_BOOLEAN_INPUT, "first_left", "Left first finger", false);
        m_first_right = make_action(XR_ACTION_TYPE_BOOLEAN_INPUT, "first_right", "Right first finger", false);
        m_thumb_left = make_action(XR_ACTION_TYPE_BOOLEAN_INPUT, "thumb_left", "Left thumb", false);
        m_thumb_right = make_action(XR_ACTION_TYPE_BOOLEAN_INPUT, "thumb_right", "Right thumb", false);
        m_rest_left = make_action(XR_ACTION_TYPE_BOOLEAN_INPUT, "rest_left", "Left thumb rest", false);
        m_pad[kLeft] = make_action(XR_ACTION_TYPE_VECTOR2F_INPUT, "left_pad", "Left touchpad", false);
        m_pad[kRight] = make_action(XR_ACTION_TYPE_VECTOR2F_INPUT, "right_pad", "Right touchpad", false);
        m_haptic = make_action(XR_ACTION_TYPE_VIBRATION_OUTPUT, "haptic", "Vibration", true);

#if defined(_WIN32)
        if (!suggest_every_controller()) {
            why = "the runtime took no controller's bindings";
            return false;
        }
#else
        const std::vector<XrActionSuggestedBinding> touch = {
            {m_grip, path("/user/hand/left/input/grip/pose")},
            {m_grip, path("/user/hand/right/input/grip/pose")},
            {m_aim, path("/user/hand/left/input/aim/pose")},
            {m_aim, path("/user/hand/right/input/aim/pose")},
            {m_move, path("/user/hand/left/input/thumbstick")},
            {m_look, path("/user/hand/right/input/thumbstick")},
            {m_click_left, path("/user/hand/left/input/thumbstick/click")},
            {m_click_right, path("/user/hand/right/input/thumbstick/click")},
            {m_trigger_left, path("/user/hand/left/input/trigger/value")},
            {m_trigger_right, path("/user/hand/right/input/trigger/value")},
            {m_squeeze_left, path("/user/hand/left/input/squeeze/value")},
            {m_squeeze_right, path("/user/hand/right/input/squeeze/value")},
            {m_menu, path("/user/hand/left/input/menu/click")},
            {m_a, path("/user/hand/right/input/a/click")},
            {m_b, path("/user/hand/right/input/b/click")},
            {m_x, path("/user/hand/left/input/x/click")},
            {m_y, path("/user/hand/left/input/y/click")},
            {m_first_left, path("/user/hand/left/input/trigger/touch")},
            {m_first_right, path("/user/hand/right/input/trigger/touch")},
            {m_thumb_left, path("/user/hand/left/input/x/touch")},
            {m_thumb_left, path("/user/hand/left/input/y/touch")},
            {m_thumb_left, path("/user/hand/left/input/thumbstick/touch")},
            {m_thumb_left, path("/user/hand/left/input/thumbrest/touch")},
            {m_thumb_right, path("/user/hand/right/input/a/touch")},
            {m_thumb_right, path("/user/hand/right/input/b/touch")},
            {m_thumb_right, path("/user/hand/right/input/thumbstick/touch")},
            {m_thumb_right, path("/user/hand/right/input/thumbrest/touch")},
            {m_rest_left, path("/user/hand/left/input/thumbrest/touch")},
            {m_haptic, path("/user/hand/left/output/haptic")},
            {m_haptic, path("/user/hand/right/output/haptic")},
        };
        XrInteractionProfileSuggestedBinding suggested{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
        suggested.interactionProfile = path("/interaction_profiles/oculus/touch_controller");
        suggested.suggestedBindings = touch.data();
        suggested.countSuggestedBindings = static_cast<uint32_t>(touch.size());
        if (!check(xrSuggestInteractionProfileBindings(m_instance, &suggested),
                   "xrSuggestInteractionProfileBindings")) {
            why = m_last_error;
            return false;
        }
#endif

        XrSessionActionSetsAttachInfo attach{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
        attach.countActionSets = 1;
        attach.actionSets = &m_set;
        if (!check(xrAttachSessionActionSets(m_session, &attach), "xrAttachSessionActionSets")) {
            why = m_last_error;
            return false;
        }

        // After the attach, as Halo's host does it on the Quest.
        for (int hand = 0; hand < 2; ++hand) {
            XrActionSpaceCreateInfo space{XR_TYPE_ACTION_SPACE_CREATE_INFO};
            space.poseInActionSpace.orientation.w = 1.0f;
            space.subactionPath = m_hand_path[hand];
            space.action = m_grip;
            if (!check(xrCreateActionSpace(m_session, &space, &m_grip_space[hand]), "xrCreateActionSpace(grip)")) {
                why = m_last_error;
                return false;
            }
            space.action = m_aim;
            if (!check(xrCreateActionSpace(m_session, &space, &m_aim_space[hand]), "xrCreateActionSpace(aim)")) {
                why = m_last_error;
                return false;
            }
        }
        return true;
    }

#if defined(_WIN32)
    using Binding = std::pair<XrAction, const char*>;

    // One controller family's bindings; when the runtime will not take its touch sensors' paths, again
    // without them. Not every runtime knows every family: those it refuses are only noted.
    bool suggest(const char* profile, const char* extension, const std::vector<Binding>& bindings,
                 const std::vector<Binding>& touches) {
        if (extension != nullptr
            && std::find_if(m_enabled.begin(), m_enabled.end(), [&](const std::string& e) { return e == extension; })
                   == m_enabled.end()) {
            return false;
        }
        const auto send = [&](bool with_touches) {
            std::vector<XrActionSuggestedBinding> list;
            for (const Binding& b : bindings) {
                list.push_back({b.first, path(b.second)});
            }
            if (with_touches) {
                for (const Binding& b : touches) {
                    list.push_back({b.first, path(b.second)});
                }
            }
            XrInteractionProfileSuggestedBinding suggested{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
            suggested.interactionProfile = path(profile);
            suggested.suggestedBindings = list.data();
            suggested.countSuggestedBindings = static_cast<uint32_t>(list.size());
            return xrSuggestInteractionProfileBindings(m_instance, &suggested);
        };
        XrResult result = send(true);
        if (XR_FAILED(result) && !touches.empty()) {
            result = send(false);
        }
        if (XR_FAILED(result)) {
            warn(std::string("[openxr] bindings not taken for ") + profile + " (" + std::to_string(static_cast<int>(result))
                 + ")");
            return false;
        }
        return true;
    }

    // Every controller family OpenXR names (Rerac-vr suggests Touch, Index, Microsoft's and the simple one).
    // Where one lacks a button the game wants, the nearest it has: a Vive wand's or Windows Mixed Reality
    // controller's touchpad press is A and X, its menu button B and Y. SteamVR maps controllers it knows
    // otherwise (PSVR2 Sense, Steam Frame, DPVR, Pico over streaming) onto these, and its own binding page
    // can change any of it.
    bool suggest_every_controller() {
        const std::vector<Binding> poses = {
            {m_grip, "/user/hand/left/input/grip/pose"},   {m_grip, "/user/hand/right/input/grip/pose"},
            {m_aim, "/user/hand/left/input/aim/pose"},     {m_aim, "/user/hand/right/input/aim/pose"},
            {m_haptic, "/user/hand/left/output/haptic"},   {m_haptic, "/user/hand/right/output/haptic"},
        };
        const auto join = [](std::vector<Binding> a, const std::vector<Binding>& b) {
            a.insert(a.end(), b.begin(), b.end());
            return a;
        };
        const std::vector<Binding> sticks = join(poses, {
            {m_move, "/user/hand/left/input/thumbstick"},
            {m_look, "/user/hand/right/input/thumbstick"},
            {m_click_left, "/user/hand/left/input/thumbstick/click"},
            {m_click_right, "/user/hand/right/input/thumbstick/click"},
            {m_trigger_left, "/user/hand/left/input/trigger/value"},
            {m_trigger_right, "/user/hand/right/input/trigger/value"},
        });
        const std::vector<Binding> abxy = {
            {m_a, "/user/hand/right/input/a/click"}, {m_b, "/user/hand/right/input/b/click"},
            {m_x, "/user/hand/left/input/x/click"},  {m_y, "/user/hand/left/input/y/click"},
        };
        const std::vector<Binding> squeeze_value = {
            {m_squeeze_left, "/user/hand/left/input/squeeze/value"},
            {m_squeeze_right, "/user/hand/right/input/squeeze/value"},
        };
        const std::vector<Binding> squeeze_click = {
            {m_squeeze_left, "/user/hand/left/input/squeeze/click"},
            {m_squeeze_right, "/user/hand/right/input/squeeze/click"},
        };
        const std::vector<Binding> menu = {{m_menu, "/user/hand/left/input/menu/click"}};
        const std::vector<Binding> touch_like = join(join(join(sticks, abxy), squeeze_value), menu);
        const std::vector<Binding> touch_sensors = {
            {m_first_left, "/user/hand/left/input/trigger/touch"},
            {m_first_right, "/user/hand/right/input/trigger/touch"},
            {m_thumb_left, "/user/hand/left/input/x/touch"},
            {m_thumb_left, "/user/hand/left/input/y/touch"},
            {m_thumb_left, "/user/hand/left/input/thumbstick/touch"},
            {m_thumb_left, "/user/hand/left/input/thumbrest/touch"},
            {m_thumb_right, "/user/hand/right/input/a/touch"},
            {m_thumb_right, "/user/hand/right/input/b/touch"},
            {m_thumb_right, "/user/hand/right/input/thumbstick/touch"},
            {m_thumb_right, "/user/hand/right/input/thumbrest/touch"},
            {m_rest_left, "/user/hand/left/input/thumbrest/touch"},
        };
        // The Index: its a and b are A and B on the right, X and Y on the left; a firm squeeze of the left
        // touchpad is the menu button (recentre).
        const std::vector<Binding> index = join(join(sticks, squeeze_value), {
            {m_a, "/user/hand/right/input/a/click"},
            {m_b, "/user/hand/right/input/b/click"},
            {m_x, "/user/hand/left/input/a/click"},
            {m_y, "/user/hand/left/input/b/click"},
            {m_menu, "/user/hand/left/input/trackpad/force"},
        });
        const std::vector<Binding> index_sensors = {
            {m_first_left, "/user/hand/left/input/trigger/touch"},
            {m_first_right, "/user/hand/right/input/trigger/touch"},
            {m_thumb_left, "/user/hand/left/input/a/touch"},
            {m_thumb_left, "/user/hand/left/input/b/touch"},
            {m_thumb_left, "/user/hand/left/input/thumbstick/touch"},
            {m_thumb_left, "/user/hand/left/input/trackpad/touch"},
            {m_thumb_right, "/user/hand/right/input/a/touch"},
            {m_thumb_right, "/user/hand/right/input/b/touch"},
            {m_thumb_right, "/user/hand/right/input/thumbstick/touch"},
            {m_thumb_right, "/user/hand/right/input/trackpad/touch"},
        };
        const std::vector<Binding> pico_sensors = {
            {m_first_left, "/user/hand/left/input/trigger/touch"},
            {m_first_right, "/user/hand/right/input/trigger/touch"},
            {m_thumb_left, "/user/hand/left/input/x/touch"},
            {m_thumb_left, "/user/hand/left/input/y/touch"},
            {m_thumb_left, "/user/hand/left/input/thumbstick/touch"},
            {m_thumb_right, "/user/hand/right/input/a/touch"},
            {m_thumb_right, "/user/hand/right/input/b/touch"},
            {m_thumb_right, "/user/hand/right/input/thumbstick/touch"},
        };
        const std::vector<Binding> stick_sensors = {
            {m_thumb_left, "/user/hand/left/input/thumbstick/touch"},
            {m_thumb_right, "/user/hand/right/input/thumbstick/touch"},
        };
        const std::vector<Binding> focus3_sensors = join(stick_sensors, {
            {m_first_left, "/user/hand/left/input/trigger/touch"},
            {m_first_right, "/user/hand/right/input/trigger/touch"},
            {m_thumb_left, "/user/hand/left/input/thumbrest/touch"},
            {m_thumb_right, "/user/hand/right/input/thumbrest/touch"},
            {m_rest_left, "/user/hand/left/input/thumbrest/touch"},
        });
        // Windows Mixed Reality and the Odyssey: sticks, and a touchpad for the buttons they lack. The left menu button
        // is Start (the pause, and held the view switch); the left touchpad's click is X, or Y on its upper half
        // (sync_input).
        const std::vector<Binding> mixed = join(join(sticks, squeeze_click), {
            {m_a, "/user/hand/right/input/trackpad/click"},
            {m_b, "/user/hand/right/input/menu/click"},
            {m_x, "/user/hand/left/input/trackpad/click"},
            {m_pad[kLeft], "/user/hand/left/input/trackpad"},
            {m_menu, "/user/hand/left/input/menu/click"},
        });
        const std::vector<Binding> pad_sensors = {
            {m_thumb_left, "/user/hand/left/input/trackpad/touch"},
            {m_thumb_right, "/user/hand/right/input/trackpad/touch"},
        };
        // The Vive wand: its touchpads are the sticks, pressed for A and X, or B and Y on their upper halves; the left
        // menu button is Start, as above, and the right one the right stick's click (the JET-Board with fists on the
        // grip). It has no left stick click (L3, which none of the games needs).
        const std::vector<Binding> wand = join(join(poses, squeeze_click), {
            {m_move, "/user/hand/left/input/trackpad"},
            {m_look, "/user/hand/right/input/trackpad"},
            {m_trigger_left, "/user/hand/left/input/trigger/value"},
            {m_trigger_right, "/user/hand/right/input/trigger/value"},
            {m_a, "/user/hand/right/input/trackpad/click"},
            {m_pad[kRight], "/user/hand/right/input/trackpad"},
            {m_click_right, "/user/hand/right/input/menu/click"},
            {m_x, "/user/hand/left/input/trackpad/click"},
            {m_pad[kLeft], "/user/hand/left/input/trackpad"},
            {m_menu, "/user/hand/left/input/menu/click"},
        });
        const std::vector<Binding> simple = join(poses, {
            {m_trigger_left, "/user/hand/left/input/select/click"},
            {m_trigger_right, "/user/hand/right/input/select/click"},
            {m_y, "/user/hand/left/input/menu/click"},
            {m_a, "/user/hand/right/input/menu/click"},
        });
        int taken = 0;
        taken += suggest("/interaction_profiles/oculus/touch_controller", nullptr, touch_like, touch_sensors);
        taken += suggest("/interaction_profiles/meta/touch_controller_plus", "XR_META_touch_controller_plus", touch_like,
                         touch_sensors);
        taken += suggest("/interaction_profiles/facebook/touch_controller_pro", "XR_FB_touch_controller_pro", touch_like,
                         touch_sensors);
        taken += suggest("/interaction_profiles/valve/index_controller", nullptr, index, index_sensors);
        taken += suggest("/interaction_profiles/bytedance/pico4_controller", "XR_BD_controller_interaction", touch_like,
                         pico_sensors);
        taken += suggest("/interaction_profiles/bytedance/pico_neo3_controller", "XR_BD_controller_interaction",
                         touch_like, pico_sensors);
        taken += suggest("/interaction_profiles/htc/vive_cosmos_controller", "XR_HTC_vive_cosmos_controller_interaction",
                         join(join(join(sticks, abxy), squeeze_click), menu), stick_sensors);
        taken += suggest("/interaction_profiles/htc/vive_focus3_controller", "XR_HTC_vive_focus3_controller_interaction",
                         join(join(join(sticks, abxy), squeeze_click), menu), focus3_sensors);
        taken += suggest("/interaction_profiles/hp/mixed_reality_controller", "XR_EXT_hp_mixed_reality_controller",
                         touch_like, {});
        taken += suggest("/interaction_profiles/microsoft/motion_controller", nullptr, mixed, pad_sensors);
        taken += suggest("/interaction_profiles/samsung/odyssey_controller", "XR_EXT_samsung_odyssey_controller", mixed,
                         pad_sensors);
        taken += suggest("/interaction_profiles/htc/vive_controller", nullptr, wand, pad_sensors);
        taken += suggest("/interaction_profiles/khr/simple_controller", nullptr, simple, {});
        // Which of the controller families that need an extension this runtime offered: the others' bindings
        // were not suggested.
        std::string families;
        for (const std::string& name : m_enabled) {
            for (const char* controller : kControllerExtensions) {
                if (name == controller) {
                    families += " " + name;
                }
            }
        }
        info("[openxr] controller bindings suggested for " + std::to_string(taken)
             + " families (controller extensions the runtime has:" + (families.empty() ? std::string(" none") : families)
             + ")");
        return taken > 0;
    }

    // Whether the bound controller senses a finger on its trigger and a thumb on it, per hand: a controller
    // without (a Vive wand, Windows Mixed Reality's) has the finger on the trigger when it is pressed and the
    // thumb resting on the controller.
    bool bound(XrAction action) {
        XrBoundSourcesForActionEnumerateInfo get{XR_TYPE_BOUND_SOURCES_FOR_ACTION_ENUMERATE_INFO};
        get.action = action;
        uint32_t count = 0;
        return XR_SUCCEEDED(xrEnumerateBoundSourcesForAction(m_session, &get, 0, &count, nullptr)) && count > 0;
    }
#endif

    // Which controller each hand is bound as, when that changes: the log's first word on input.
    void log_profiles() {
        for (int hand = 0; hand < 2; ++hand) {
            XrInteractionProfileState state{XR_TYPE_INTERACTION_PROFILE_STATE};
            std::string name = "(none)";
            m_bound[hand] = false;
            if (XR_SUCCEEDED(xrGetCurrentInteractionProfile(m_session, m_hand_path[hand], &state))
                && state.interactionProfile != XR_NULL_PATH) {
                char text[XR_MAX_PATH_LENGTH] = "";
                uint32_t length = 0;
                if (XR_SUCCEEDED(xrPathToString(m_instance, state.interactionProfile, sizeof text, &length, text))) {
                    name = text;
                }
                m_bound[hand] = true;
            }
#if defined(_WIN32)
            m_first_sensed[hand] = m_bound[hand] && bound(hand == kLeft ? m_first_left : m_first_right);
            m_thumb_sensed[hand] = m_bound[hand] && bound(hand == kLeft ? m_thumb_left : m_thumb_right);
            name += std::string(", touch sensors: finger ") + (m_first_sensed[hand] ? "yes" : "no") + ", thumb "
                    + (m_thumb_sensed[hand] ? "yes" : "no");
            if (hand == kLeft) {
                // No thumb rest (Index, wand, Windows Mixed Reality): the d-pad's "Left thumb rest" is then the left
                // hand at the head (jak_vr.cpp fill_pad).
                m_rest_sensed = m_bound[hand] && bound(m_rest_left);
                name += std::string(", thumb rest ") + (m_rest_sensed ? "yes" : "no (the d-pad is the left hand at the head)");
                // SteamVR keeps a Touch controller's left menu button for its dashboard: the left stick's click is then
                // the menu button (jak_vr.cpp fill_pad).
                m_menu_sensed = m_bound[hand] && bound(m_menu);
                name += ", menu button " + std::string(m_menu_sensed ? "yes" : "no (the left stick's click is the menu button)");
                // A Vive wand has no left stick click (its touchpad click is X and Y): L2 stays on its left grip.
                m_click_sensed = m_bound[hand] && bound(m_click_left);
                name += ", stick click " + std::string(m_click_sensed ? "yes" : "no (L2 stays on the left grip)");
            }
            if (hand == kRight) {
                // 0.1.3 (a player on a DPVR E4 through SteamVR: "cant use the hoverboard in jak 2"): a right controller
                // whose binding has no stick click had no way to the JET-Board on foot, its R2 being that click with
                // the fists on the right grip. Then R2 stays on the right grip, with the fist (jak_vr.cpp fill_pad).
                m_right_click_sensed = m_bound[hand] && bound(m_click_right);
                name += ", stick click " + std::string(m_right_click_sensed ? "yes" : "no (R2, the JET-Board, stays on the right grip)");
            }
            // A wand's or Windows Mixed Reality controller's touchpad: its click is X (A), or Y (B) on the upper half.
            m_pad_split[hand] = m_bound[hand] && bound(m_pad[hand]);
            if (m_pad_split[hand]) {
                name += hand == kLeft ? ", touchpad click: X, Y on its upper half" : ", touchpad click: A, B on its upper half";
            }
#endif
            info(std::string("[openxr] ") + (hand == kLeft ? "left" : "right") + " hand: " + name);
        }
    }

    // 0.6.1: XR_META_performance_metrics. Each counter sampled every 4th frame, its mean and most kept for the log.
    static constexpr int kMetrics = 8;
    void metrics_began() {
        if (!m_metrics_extension) return;
        auto set_state = proc<PFN_xrSetPerformanceMetricsStateMETA>("xrSetPerformanceMetricsStateMETA");
        m_query_metric = proc<PFN_xrQueryPerformanceMetricsCounterMETA>("xrQueryPerformanceMetricsCounterMETA");
        if (set_state == nullptr || m_query_metric == nullptr) {
            m_query_metric = nullptr;
            info("[openxr] performance counters: the runtime gave no functions");
            return;
        }
        XrPerformanceMetricsStateMETA state{XR_TYPE_PERFORMANCE_METRICS_STATE_META};
        state.enabled = XR_TRUE;
        const XrResult r = set_state(m_session, &state);
        static constexpr const char* kPaths[kMetrics] = {
            "/perfmetrics_meta/app/gpu_frametime", "/perfmetrics_meta/app/cpu_frametime",
            "/perfmetrics_meta/compositor/gpu_frametime", "/perfmetrics_meta/device/gpu_utilization",
            "/perfmetrics_meta/device/cpu_utilization_average", "/perfmetrics_meta/compositor/dropped_frame_count",
            "/perfmetrics_meta/app/motion_to_photon_latency", "/perfmetrics_meta/compositor/spacewarp_mode"};
        int paths = 0;
        for (int i = 0; i < kMetrics; i++) {
            m_metric_path[i] = XR_NULL_PATH;
            if (XR_SUCCEEDED(xrStringToPath(m_instance, kPaths[i], &m_metric_path[i]))) paths++;
        }
        if (XR_FAILED(r)) m_query_metric = nullptr;
        info("[openxr] performance counters: " + std::string(XR_SUCCEEDED(r) ? "on" : "refused " + std::to_string(r)) +
             " (" + std::to_string(paths) + " of " + std::to_string(kMetrics) + " counters)");
    }

    double m_dropped_prev = -1;  // the dropped-frame count at the last report

    void sample_metrics() {
        if (m_query_metric == nullptr || (++m_metric_tick & 3) != 0) return;
        for (int i = 0; i < kMetrics; i++) {
            if (m_metric_path[i] == XR_NULL_PATH) continue;
            XrPerformanceMetricsCounterMETA c{XR_TYPE_PERFORMANCE_METRICS_COUNTER_META};
            if (XR_FAILED(m_query_metric(m_session, m_metric_path[i], &c))) continue;
            double v;
            if (c.counterFlags & XR_PERFORMANCE_METRICS_COUNTER_FLOAT_VALUE_VALID_BIT_META) {
                v = c.floatValue;
            } else if (c.counterFlags & XR_PERFORMANCE_METRICS_COUNTER_UINT_VALUE_VALID_BIT_META) {
                v = static_cast<double>(c.uintValue);
            } else {
                continue;
            }
            if (!std::isfinite(v)) continue;
            m_metric_sum[i] += v;
            m_metric_most[i] = m_metric_n[i] ? std::max(m_metric_most[i], v) : v;
            m_metric_last[i] = v;
            m_metric_n[i]++;
        }
    }

    std::string performance_report() override {
        if (m_query_metric == nullptr) return {};
        char b[512];
        const auto mean = [&](int i) { return m_metric_n[i] ? m_metric_sum[i] / m_metric_n[i] : -1.0; };
        // 0.6.2: the compositor's dropped frames are the runtime's count since the session began (0.6.1's log read it
        // as one for the 10 s): the change since the last report
        const double dropped_total = m_metric_last[5];
        const double dropped = m_dropped_prev >= 0 && dropped_total >= m_dropped_prev ? dropped_total - m_dropped_prev
                                                                                     : dropped_total;
        if (m_metric_n[5] > 0) m_dropped_prev = dropped_total;
        std::snprintf(b, sizeof b,
                      "the GPU on the game's frames %.1f ms on average (%.1f at most), the CPU's frame %.1f ms (%.1f), "
                      "the compositor's GPU %.1f ms; GPU busy %.0f%% (%.0f%% at most), CPU %.0f%%; frames the compositor "
                      "dropped %.0f over these 10 s (%.0f since the start); motion to photon %.1f ms; SpaceWarp mode %.0f (%ld samples)",
                      mean(0), m_metric_most[0], mean(1), m_metric_most[1], mean(2), mean(3), m_metric_most[3], mean(4),
                      dropped, dropped_total, mean(6), m_metric_last[7], m_metric_n[0]);
        for (int i = 0; i < kMetrics; i++) {
            m_metric_sum[i] = 0;
            m_metric_most[i] = 0;
            m_metric_n[i] = 0;
        }
        return b;
    }

    void session_began() {
        metrics_began();
        // Sustained high: the game thread does the world, the renderer's calls and the sound's
        // feeding, and at a lower level the sound starves first (Halo's Quest finding).
        if (m_performance_extension) {
            auto set_level =
                proc<PFN_xrPerfSettingsSetPerformanceLevelEXT>("xrPerfSettingsSetPerformanceLevelEXT");
            if (set_level != nullptr) {
                // CPU and GPU levels (launcher): boost is the highest level an app may ask for. The runtime may lower
                // it when the headset grows warm, and says so (the performance notices below).
                static constexpr XrPerfSettingsLevelEXT kLevels[] = {
                    XR_PERF_SETTINGS_LEVEL_POWER_SAVINGS_EXT, XR_PERF_SETTINGS_LEVEL_SUSTAINED_LOW_EXT,
                    XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT, XR_PERF_SETTINGS_LEVEL_BOOST_EXT};
                static constexpr const char* kNames[] = {"power saving", "sustained low", "sustained high", "boost"};
                const int cl = std::clamp(m_settings.cpu_level, 0, 3), gl = std::clamp(m_settings.gpu_level, 0, 3);
                const XrResult cpu = set_level(m_session, XR_PERF_SETTINGS_DOMAIN_CPU_EXT, kLevels[cl]);
                const XrResult gpu = set_level(m_session, XR_PERF_SETTINGS_DOMAIN_GPU_EXT, kLevels[gl]);
                info(std::string("[openxr] performance levels: CPU ") + kNames[cl] + " ("
                     + (XR_SUCCEEDED(cpu) ? "taken" : "refused " + std::to_string(cpu)) + "), GPU " + kNames[gl] + " ("
                     + (XR_SUCCEEDED(gpu) ? "taken" : "refused " + std::to_string(gpu)) + ")");
            }
        }
#if defined(__ANDROID__)
        if (m_thread_extension) {
            auto set_thread = proc<PFN_xrSetAndroidApplicationThreadKHR>("xrSetAndroidApplicationThreadKHR");
            if (set_thread != nullptr) {
                const XrResult result = set_thread(m_session, XR_ANDROID_THREAD_TYPE_RENDERER_MAIN_KHR,
                                                   static_cast<uint32_t>(syscall(SYS_gettid)));
                info(std::string("[openxr] the display's thread given to the headset as the renderer")
                     + (XR_SUCCEEDED(result) ? "" : ": refused " + std::to_string(result)));
            }
        }
#endif
        m_threads_given.clear();
        register_threads();
        set_refresh(m_settings.refresh_hz);
    }

    // The port's threads by name (port/common/parallel.cpp's workers, "openrac-pool"; the sound engine's, "openrac-sound"),
    // given to the runtime as the app's workers (XR_KHR_android_thread_settings), as the thread that draws is given as
    // the renderer when the session begins. The Quest then runs them on its fast cores, not wherever the scheduler puts
    // them: the frame's posing waits for the pool, and a pool on a slow core made some frames late (0.1.19, a tester's
    // "microstutters"). Looked for again with each [vr-perf] line, as the pool starts with the first frame that poses.
    void register_threads() {
#if defined(__ANDROID__)
        if (!m_thread_extension || !m_running) {
            return;
        }
        auto set_thread = proc<PFN_xrSetAndroidApplicationThreadKHR>("xrSetAndroidApplicationThreadKHR");
        DIR* tasks = set_thread != nullptr ? opendir("/proc/self/task") : nullptr;
        if (tasks == nullptr) {
            return;
        }
        while (const dirent* entry = readdir(tasks)) {
            const int tid = std::atoi(entry->d_name);
            if (tid <= 0 || std::find(m_threads_given.begin(), m_threads_given.end(), tid) != m_threads_given.end()) {
                continue;
            }
            char path[64];
            std::snprintf(path, sizeof path, "/proc/self/task/%d/comm", tid);
            FILE* file = std::fopen(path, "r");
            if (file == nullptr) {
                continue;
            }
            char name[32] = {};
            const bool read = std::fgets(name, sizeof name, file) != nullptr;
            std::fclose(file);
            name[std::strcspn(name, "\n")] = '\0';
            // Jak and Daxter Quest VR: OpenGOAL's own threads (game/runtime.cpp): the game ("EE"), its worker
            // ("EE-Worker") and the sound ("IOP"), the frame waiting on the first two.
            const bool wanted = std::strcmp(name, "EE") == 0 || std::strcmp(name, "EE-Worker") == 0 ||
                                std::strcmp(name, "IOP") == 0 || std::strncmp(name, "openrac-pool", 12) == 0 ||
                                std::strncmp(name, "openrac-sound", 13) == 0;
            if (!read || !wanted) {
                continue;
            }
            m_threads_given.push_back(tid);
            name[std::strcspn(name, "\n")] = '\0';
            // 0.1.6 (LIST-0.1.6 item 4; every Quest log: each thread `given to the headset as a worker: refused
            // -1000003001`): Meta's runtime takes the app's main thread and its renderer's (its own samples give just
            // those two), not workers. The game's thread ("EE", whose frame the display waits on) goes as the app's
            // main thread; the others are still offered as workers, which another runtime may take.
            const bool main = std::strcmp(name, "EE") == 0;
            const XrResult result = set_thread(
                m_session, main ? XR_ANDROID_THREAD_TYPE_APPLICATION_MAIN_KHR : XR_ANDROID_THREAD_TYPE_APPLICATION_WORKER_KHR,
                static_cast<uint32_t>(tid));
            info("[openxr] thread " + std::to_string(tid) + " (" + name + ") given to the headset as "
                 + (main ? "the app's main thread" : "a worker")
                 + (XR_SUCCEEDED(result) ? "" : ": refused " + std::to_string(result)));
        }
        closedir(tasks);
#endif
    }

#if defined(__ANDROID__)
    // Foveated rendering (XrSettings::foveation), on the texture the port draws the eye into (GL_QCOM_texture_foveated,
    // Qualcomm's: the tiles towards the picture's edges drawn at a lower resolution and scaled up as they are written
    // out). The Quest's own foveation (XR_FB_foveation) is set on a swapchain's images, which the port does not draw
    // into; this is the same thing on its own texture. Pixel density at a point d from the focal point (NDC) is
    // 1 / max(gain^2 |d|^2 - area, 1), no less than the level's least.
    void foveate(int eye, unsigned texture) override {
        constexpr unsigned kFeatureBits = 0x8BFB, kMinDensity = 0x8BFC, kFeatureQuery = 0x8BFD;
        constexpr int kEnable = 0x1, kScaledBins = 0x2;
        struct Level {
            float gain, area, least;
            const char* name;
        };
        static constexpr Level kLevels[] = {{0, 0, 1, "off"},
                                            {1.25f, 1.0f, 0.5f, "low"},
                                            {1.75f, 0.5f, 0.4f, "medium"},
                                            {2.5f, 0.25f, 0.25f, "high"},
                                            {3.25f, 0.1f, 0.2f, "highest"}};  // 0.1.1: full detail a third of the way out
        const int level = std::clamp(m_settings.foveation, 0, 4);
        if (level == 0 || texture == 0 || eye < 0 || eye > 1) {
            return;
        }
        if (!m_foveation_checked) {
            m_foveation_checked = true;
            if (has_gl_extension("GL_QCOM_texture_foveated")) {
                m_foveate = reinterpret_cast<FoveateCall>(eglGetProcAddress("glTextureFoveationParametersQCOM"));
            }
            info(m_foveate != nullptr ? std::string("[openxr] foveated rendering: ") + kLevels[level].name
                                      : "[openxr] foveated rendering: the graphics chip does not offer it (GL_QCOM_texture_foveated)");
        }
        if (m_foveate == nullptr) {
            return;
        }
        // Straight ahead in the eye's picture: its fields of view are not even about it.
        const XrFovf& fov = m_views[eye].fov;
        const float left = std::tan(fov.angleLeft), right = std::tan(fov.angleRight);
        const float up = std::tan(fov.angleUp), down = std::tan(fov.angleDown);
        const float focal_x = right - left > 0.0f ? -(right + left) / (right - left) : 0.0f;
        const float focal_y = up - down > 0.0f ? -(up + down) / (up - down) : 0.0f;
        // The texture's own bits, each frame: the port makes its target anew at another size, and GL may give the new
        // texture the old one's number.
        GLint bound = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
        glBindTexture(GL_TEXTURE_2D, texture);
        GLint bits = 0;
        glGetTexParameteriv(GL_TEXTURE_2D, kFeatureBits, &bits);
        const bool fresh = (bits & kEnable) == 0 || m_foveated[eye] != texture;
        if (!fresh && std::abs(focal_x - m_focal[eye][0]) < 0.01f && std::abs(focal_y - m_focal[eye][1]) < 0.01f) {
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(bound));
            return;
        }
        if ((bits & kEnable) == 0) {
            GLint offered = 0;
            glGetTexParameteriv(GL_TEXTURE_2D, kFeatureQuery, &offered);
            if ((offered & (kEnable | kScaledBins)) != (kEnable | kScaledBins)) {
                glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(bound));
                warn("[openxr] foveated rendering: the eye's texture cannot be foveated (offered " + std::to_string(offered) + ")");
                m_foveate = nullptr;
                return;
            }
            glTexParameteri(GL_TEXTURE_2D, kFeatureBits, kEnable | kScaledBins);
            glTexParameterf(GL_TEXTURE_2D, kMinDensity, kLevels[level].least);
        }
        m_foveate(texture, 0, 0, focal_x, focal_y, kLevels[level].gain, kLevels[level].gain, kLevels[level].area);
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(bound));
        if (fresh) {
            char line[160];
            std::snprintf(line, sizeof line, "[openxr] foveated rendering: eye %d's picture (texture %u), straight ahead at (%.2f %.2f)",
                          eye, texture, focal_x, focal_y);
            info(line);
        }
        m_foveated[eye] = texture;
        m_focal[eye][0] = focal_x;
        m_focal[eye][1] = focal_y;
    }
#endif

    void set_refresh(float hertz) {
        if (!m_refresh_extension) {
            return;
        }
        auto enumerate =
            proc<PFN_xrEnumerateDisplayRefreshRatesFB>("xrEnumerateDisplayRefreshRatesFB");
        auto request = proc<PFN_xrRequestDisplayRefreshRateFB>("xrRequestDisplayRefreshRateFB");
        if (enumerate == nullptr || request == nullptr) {
            return;
        }
        uint32_t count = 0;
        enumerate(m_session, 0, &count, nullptr);
        std::vector<float> rates(count);
        enumerate(m_session, count, &count, rates.data());
        std::string listed;
        for (float rate : rates) {
            listed += std::to_string(static_cast<int>(rate)) + " ";
        }
        info("[openxr] refresh rates offered: " + listed);

        float chosen = 0;
        float lowest = 0;
        for (float rate : rates) {
            if (rate <= hertz + 0.5f && rate > chosen) {
                chosen = rate;
            }
            if (lowest <= 0.0f || rate < lowest) {
                lowest = rate;
            }
        }
        if (hertz <= 0.0f || lowest <= 0.0f) {
            return;
        }
        if (chosen <= 0.0f) {
            // Below all the headset has (a PC headset without 72 Hz, say): the nearest it has.
            chosen = lowest;
            info("[openxr] " + std::to_string(static_cast<int>(hertz)) + " Hz is not offered: the nearest it has");
        }
        if (check(request(m_session, chosen), "xrRequestDisplayRefreshRateFB")) {
            m_refresh_rate = chosen;
            info("[openxr] refresh rate " + std::to_string(static_cast<int>(chosen)) + " Hz");
        }
    }

    // 0.1.8 (LIST-0.1.8 item 4, a tester's black headset with no controls while the PC's window still showed the game,
    // in every game until the PC was restarted): each session state named in the log as it comes.
    static const char* state_name(XrSessionState state) {
        switch (state) {
            case XR_SESSION_STATE_IDLE: return "idle (the runtime has not let the game begin)";
            case XR_SESSION_STATE_READY: return "ready (the game may begin)";
            case XR_SESSION_STATE_SYNCHRONIZED: return "synchronized (frames paced, not shown in the headset)";
            case XR_SESSION_STATE_VISIBLE:
                return "visible (shown, the controllers not given: a system menu or another app in front)";
            case XR_SESSION_STATE_FOCUSED: return "focused (shown, the controllers given)";
            case XR_SESSION_STATE_STOPPING: return "stopping (the runtime stopped showing the game)";
            case XR_SESSION_STATE_LOSS_PENDING: return "loss pending (the runtime is going away)";
            case XR_SESSION_STATE_EXITING: return "exiting (the runtime closes the game)";
            default: return "unknown";
        }
    }

    // 0.1.8 (LIST-0.1.8 item 4): while the headset is not showing the game or not giving it the controllers, every
    // 10 s for a minute, then every minute, a line saying how (the state, whether the runtime paces the frames, the
    // head tracked or not, the controllers), and the PC's window title says it too; one line when it is over. The logs
    // we had showed SteamVR giving the game nothing for 24 s and 36 s after the session began with nothing said.
    // Test aid (0.1.8, LIST-0.1.8 item 4; nothing unless set): JAKVR_TEST_UNSHOWN="<from>,<for>" in seconds from the
    // first frame the headset shows counts it as not showing the game for that while, so watch_shown's lines and the
    // window's title can be seen with a headset (or SteamVR's null driver) that shows it.
    bool test_unshown(double now) {
        if (m_test_unshown_from < 0.0) {
            m_test_unshown_from = 0.0;
            const char* v = std::getenv("JAKVR_TEST_UNSHOWN");
            double from = 0.0, len = 0.0;
            if (v != nullptr && std::sscanf(v, "%lf,%lf", &from, &len) == 2 && from >= 0.0 && len > 0.0) {
                m_test_unshown_from = now + from;
                m_test_unshown_until = now + from + len;
                char line[160];
                std::snprintf(line, sizeof line,
                              "[openxr] test: the headset counted as not showing the game %.0f s from now for %.0f s",
                              from, len);
                info(line);
            }
        }
        return now >= m_test_unshown_from && now < m_test_unshown_until;
    }

    void watch_shown(const FrameInfo* out) {
        const double now = now_seconds();
        const bool shown = m_running && m_focused && out != nullptr && out->should_render && out->views_valid
                           && !test_unshown(now);
        if (shown) {
            if (m_unshown_since > 0.0 && m_unshown_told) {
                char line[160];
                std::snprintf(line, sizeof line,
                              "[openxr] the headset shows the game and gives it the controllers again, after %.0f s",
                              now - m_unshown_since);
                info(line);
            }
            m_unshown_since = 0.0;
            m_unshown_told = false;
            m_window_note.clear();
            return;
        }
        if (m_unshown_since == 0.0) {
            m_unshown_since = now;
            m_unshown_next = now + 10.0;
            m_unshown_frames = 0;
            m_unshown_wait = 0.0;
            return;
        }
        if (now < m_unshown_next) {
            return;
        }
        const double gone = now - m_unshown_since;
        m_unshown_next = now + (gone < 60.0 ? 10.0 : 60.0);
        std::string pacing;
        if (!m_running) {
            pacing = "no frames (the session is not running)";
        } else if (m_unshown_frames == 0) {
            pacing = "no frames";
        } else {
            const double wait_ms = m_unshown_wait / static_cast<double>(m_unshown_frames) * 1000.0;
            char text[120];
            std::snprintf(text, sizeof text, "%s (waited %.2f ms a frame over %ld frames)",
                          wait_ms > 1.0 ? "yes" : "no", wait_ms, m_unshown_frames);
            pacing = text;
        }
        std::string hands = "none";
        if (out != nullptr) {
            hands.clear();
            for (int hand = 0; hand < 2; ++hand) {
                hands += hand == 0 ? "left " : ", right ";
                hands += !out->hand_bound[hand] ? "not bound"
                         : out->hand_valid[hand] ? (out->stick_active[hand] ? "tracked and given" : "tracked, not given")
                                                 : (out->stick_active[hand] ? "given, not tracked" : "not given");
            }
        }
        const std::string line =
            "[openxr] the headset has not shown the game, or not given it the controllers, for "
            + std::to_string(static_cast<int>(gone)) + " s: session state " + state_name(m_state)
            + "; frames paced by the runtime: " + pacing
            + "; the runtime says to draw: " + (out != nullptr && out->should_render ? "yes" : "no")
            + "; the head tracked: " + (out != nullptr && out->views_valid ? "yes" : "no") + "; the controllers: "
            + hands
            + ". This is the runtime's (SteamVR's, or the headset's) state, not the game's: if it stays so, restart "
              "SteamVR (or the PC)";
        warn(line);
        m_unshown_told = true;
        m_unshown_frames = 0;
        m_unshown_wait = 0.0;
        // The title says it on the PC's screen (jakvr::window_note); short.
        m_window_note = std::string("the headset is not showing the game (") + (m_running ? "" : "not running, ")
                        + (m_state == XR_SESSION_STATE_VISIBLE        ? "no controllers"
                           : m_state == XR_SESSION_STATE_SYNCHRONIZED ? "not shown"
                           : m_state == XR_SESSION_STATE_FOCUSED      ? (out != nullptr && !out->views_valid
                                                                             ? "head not tracked"
                                                                             : "not drawn")
                                                                       : "waiting on the runtime")
                        + " for " + std::to_string(static_cast<int>(gone))
                        + " s): restart SteamVR if it stays so";
    }

    void state_changed(XrSessionState state) {
        info(std::string("[openxr] session state: ") + state_name(state));
        m_state = state;
        const bool was_focused = m_focused;
        m_focused = state == XR_SESSION_STATE_FOCUSED;
        // 0.1.6 (LIST-0.1.6 item 24): focus going and coming back, in the log (the dashboard, the headset taken off),
        // and the buttons held as it comes back kept from the game until they are let go (sync_input)
        if (was_focused && !m_focused) {
            m_focus_lost = true;
            info("[openxr] focus lost (session state " + std::to_string(static_cast<int>(state)) + ")");
        } else if (!was_focused && m_focused) {
            m_focus_fresh = true;
            if (m_focus_lost) {
                info("[openxr] focus back");
            }
        }
        // The runtime need not send a profile event for controllers already bound: asked here too.
        if (m_focused) {
            log_profiles();
        }
        switch (state) {
            case XR_SESSION_STATE_READY: {
                XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO};
                begin.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                if (check(xrBeginSession(m_session, &begin), "xrBeginSession")) {
                    m_running = true;
                    info("[openxr] session begun");
                    session_began();
                }
                break;
            }
            case XR_SESSION_STATE_STOPPING:
                check(xrEndSession(m_session), "xrEndSession");
                m_running = false;
                info("[openxr] session stopped");
                break;
            case XR_SESSION_STATE_EXITING:
            case XR_SESSION_STATE_LOSS_PENDING:
                m_running = false;
                m_exiting = true;
                info("[openxr] the session ends: the game leaves");
                break;
            default:
                break;
        }
    }

    void poll_events() {
        XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
        while (xrPollEvent(m_instance, &event) == XR_SUCCESS) {
            switch (event.type) {
                case XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED:
                    state_changed(reinterpret_cast<const XrEventDataSessionStateChanged*>(&event)->state);
                    break;
                case XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING:
                    warn("[openxr] the instance is to be lost");
                    m_exiting = true;
                    break;
                case XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED:
                    log_profiles();
                    break;
                case XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING:
                    m_recentred = true;
                    break;
                case XR_TYPE_EVENT_DATA_PERF_SETTINGS_EXT: {
                    const auto* perf = reinterpret_cast<const XrEventDataPerfSettingsEXT*>(&event);
                    warn("[openxr] performance notice: domain " + std::to_string(perf->domain)
                         + " level " + std::to_string(perf->fromLevel) + " to "
                         + std::to_string(perf->toLevel));
                    break;
                }
                default:
                    break;
            }
            event = XrEventDataBuffer{XR_TYPE_EVENT_DATA_BUFFER};
        }
    }

    void locate_views(FrameInfo& out) {
        out.recentred = m_recentred;
        m_recentred = false;
        XrViewLocateInfo locate{XR_TYPE_VIEW_LOCATE_INFO};
        locate.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        locate.displayTime = m_frame_time;
        locate.space = m_local;
        XrViewState state{XR_TYPE_VIEW_STATE};
        m_views[0] = XrView{XR_TYPE_VIEW};
        m_views[1] = XrView{XR_TYPE_VIEW};
        uint32_t count = 0;
        m_views_valid = XR_SUCCEEDED(xrLocateViews(m_session, &locate, &state, 2, &count, m_views))
                        && count == 2
                        && (state.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT) != 0
                        && (state.viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT) != 0;
        out.views_valid = m_views_valid;
        if (!m_views_valid) {
            return;
        }
        for (int eye = 0; eye < 2; ++eye) {
            out.eye[eye] = pose_of(m_views[eye].pose);
            out.fov[eye][0] = m_views[eye].fov.angleLeft;
            out.fov[eye][1] = m_views[eye].fov.angleRight;
            out.fov[eye][2] = m_views[eye].fov.angleUp;
            out.fov[eye][3] = m_views[eye].fov.angleDown;
        }
        XrSpaceLocation head{XR_TYPE_SPACE_LOCATION};
        const bool head_located = XR_SUCCEEDED(xrLocateSpace(m_view, m_local, m_frame_time, &head))
                                  && (head.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) != 0;
        if (head_located) {
            out.head = pose_of(head.pose);
        } else {
            out.head = out.eye[0];
        }
        // 0.1.7 (LIST-0.1.7 item 10, a third "pause still behind me" in Jak II), a safeguard: the eyes are what the
        // player sees right, so the head is checked against them. A runtime whose head space turned away from its eyes
        // would put the head-following layers, the HUD and the menus, where that space said. Past 30 degrees apart (more
        // than any headset's canted displays), the head is the eyes' (between them, turned as the left), every
        // head-following layer is put in the room from it (m_head_from_eyes), and the log says so once. (The tester's
        // pause behind was Jak II's own: its menu's ring in front of the game's camera, progress.gc set-ring-position.
        // SteamVR's null driver keeps its head and eyes together, upside down: run null17, no such line.)
        if (head_located) {
            const auto& q0 = m_views[0].pose.orientation;
            const auto& qh = head.pose.orientation;
            const float d = std::fabs(q0.x * qh.x + q0.y * qh.y + q0.z * qh.z + q0.w * qh.w);
            const float apart = 2.0f * std::acos(std::min(1.0f, d)) * 180.0f / 3.14159265f;
            if (apart > 30.0f) {
                out.head.position.x = (out.eye[0].position.x + out.eye[1].position.x) * 0.5f;
                out.head.position.y = (out.eye[0].position.y + out.eye[1].position.y) * 0.5f;
                out.head.position.z = (out.eye[0].position.z + out.eye[1].position.z) * 0.5f;
                out.head.orientation = out.eye[0].orientation;
                if (!m_head_from_eyes) {
                    m_head_from_eyes = true;
                    warn("[openxr] the runtime's head space is " + std::to_string(static_cast<int>(apart + 0.5f))
                         + " degrees from its eyes: the head is taken from the eyes, and the HUD and menus are put in "
                           "the room from it");
                }
            }
        }
        m_head_local = out.head;  // 0.1.6: the head-following layers' place in the room when they must be there
        XrSpaceLocation above{XR_TYPE_SPACE_LOCATION};
        if (m_stage != XR_NULL_HANDLE && XR_SUCCEEDED(xrLocateSpace(m_view, m_stage, m_frame_time, &above))
            && (above.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0) {
            out.head_above_floor = above.pose.position.y;
        }
    }

    float read_float(XrAction action) {
        XrActionStateGetInfo get{XR_TYPE_ACTION_STATE_GET_INFO};
        get.action = action;
        XrActionStateFloat state{XR_TYPE_ACTION_STATE_FLOAT};
        return XR_SUCCEEDED(xrGetActionStateFloat(m_session, &get, &state)) && state.isActive
                   ? state.currentState
                   : 0.0f;
    }

    bool read_stick(XrAction action, float& x, float& y) {
        XrActionStateGetInfo get{XR_TYPE_ACTION_STATE_GET_INFO};
        get.action = action;
        XrActionStateVector2f state{XR_TYPE_ACTION_STATE_VECTOR2F};
        if (!XR_SUCCEEDED(xrGetActionStateVector2f(m_session, &get, &state)) || !state.isActive) {
            return false;
        }
        x = state.currentState.x;
        y = state.currentState.y;
        return true;
    }

    bool read_bool(XrAction action) {
        XrActionStateGetInfo get{XR_TYPE_ACTION_STATE_GET_INFO};
        get.action = action;
        XrActionStateBoolean state{XR_TYPE_ACTION_STATE_BOOLEAN};
        return XR_SUCCEEDED(xrGetActionStateBoolean(m_session, &get, &state)) && state.isActive
               && state.currentState == XR_TRUE;
    }

    void sync_input(FrameInfo& out) {
        for (int hand = 0; hand < 2; ++hand) {
            XrSpaceLocation grip{XR_TYPE_SPACE_LOCATION};
            XrSpaceLocation aim{XR_TYPE_SPACE_LOCATION};
            const XrSpaceLocationFlags valid =
                XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
            out.hand_bound[hand] = m_bound[hand];
            if (XR_SUCCEEDED(xrLocateSpace(m_grip_space[hand], m_local, m_frame_time, &grip))
                && (grip.locationFlags & valid) == valid) {
                out.hand_valid[hand] = true;
                out.hand_grip[hand] = pose_of(grip.pose);
                out.hand_aim[hand] = out.hand_grip[hand];
                if (XR_SUCCEEDED(xrLocateSpace(m_aim_space[hand], m_local, m_frame_time, &aim))
                    && (aim.locationFlags & valid) == valid) {
                    out.hand_aim[hand] = pose_of(aim.pose);
                }
            }
        }

        // Without focus the system has the controllers.
        if (!m_focused) {
            return;
        }
        XrActiveActionSet active{m_set, XR_NULL_PATH};
        XrActionsSyncInfo sync{XR_TYPE_ACTIONS_SYNC_INFO};
        sync.countActiveActionSets = 1;
        sync.activeActionSets = &active;
        if (!XR_SUCCEEDED(xrSyncActions(m_session, &sync))) {
            return;
        }
        Controls& c = out.controls;
        out.stick_active[kLeft] = read_stick(m_move, c.left_x, c.left_y);
        out.stick_active[kRight] = read_stick(m_look, c.right_x, c.right_y);
        c.left_trigger = read_float(m_trigger_left);
        c.right_trigger = read_float(m_trigger_right);
        c.left_grip = read_float(m_squeeze_left);
        c.right_grip = read_float(m_squeeze_right);
        c.left_click = read_bool(m_click_left);
        c.right_click = read_bool(m_click_right);
        c.a = read_bool(m_a);
        c.b = read_bool(m_b);
        c.x = read_bool(m_x);
        c.y = read_bool(m_y);
        c.menu = read_bool(m_menu);
        c.left_first_touch = read_bool(m_first_left);
        c.right_first_touch = read_bool(m_first_right);
        c.left_thumb_touch = read_bool(m_thumb_left);
        c.right_thumb_touch = read_bool(m_thumb_right);
        c.left_rest_touch = read_bool(m_rest_left);
#if defined(_WIN32)
        if (!m_first_sensed[kLeft]) {
            c.left_first_touch = c.left_trigger > 0.05f;
        }
        if (!m_first_sensed[kRight]) {
            c.right_first_touch = c.right_trigger > 0.05f;
        }
        c.left_thumb_touch = c.left_thumb_touch || !m_thumb_sensed[kLeft];
        c.right_thumb_touch = c.right_thumb_touch || !m_thumb_sensed[kRight];
        c.left_rest_sensed = m_rest_sensed;
        c.menu_sensed = m_menu_sensed;
        c.left_click_sensed = m_click_sensed;
        c.right_click_sensed = m_right_click_sensed;
        // A touchpad's click, split by which half the thumb pressed (kept until the click lets go, so a thumb sliding
        // mid-press does not change the button).
        const auto split = [&](int hand, bool& lower, bool& upper) {
            if (!m_pad_split[hand]) {
                return;
            }
            if (lower && !m_pad_click_was[hand]) {
                float px = 0, py = 0;
                read_stick(m_pad[hand], px, py);
                m_pad_upper[hand] = py > 0.25f;
            }
            m_pad_click_was[hand] = lower;
            if (lower && m_pad_upper[hand]) {
                lower = false;
                upper = true;
            }
        };
        split(kLeft, c.x, c.y);
        split(kRight, c.a, c.b);
#endif
        // 0.1.6 (LIST-0.1.6 item 24; a tester's Jak 3 log: Torn's briefing in the Hip Hog ended in its first frames, the
        // frame the runtime gave the controllers back): a button already held as focus comes back (the dashboard
        // closed, the headset put on again) is not a press then: it counts once it has been let go. Y is Triangle, the
        // games' scene skip, and A, B and X the others' buttons.
        bool* const held[] = {&c.a, &c.b, &c.x, &c.y, &c.menu, &c.left_click, &c.right_click};
        constexpr int kHeldCount = static_cast<int>(sizeof(held) / sizeof(held[0]));
        if (m_focus_fresh) {
            m_focus_fresh = false;
            m_held_at_focus = 0;
            for (int i = 0; i < kHeldCount; ++i) {
                if (*held[i]) {
                    m_held_at_focus |= 1u << i;
                }
            }
            if (m_held_at_focus != 0) {
                info("[openxr] focus back with buttons held: each counts once it is let go");
            }
        }
        for (int i = 0; i < kHeldCount && m_held_at_focus != 0; ++i) {
            if ((m_held_at_focus & (1u << i)) == 0) {
                continue;
            }
            if (*held[i]) {
                *held[i] = false;
            } else {
                m_held_at_focus &= ~(1u << i);
            }
        }
    }

    // The pointer's picture, a soft white spot both quads use: made once, the first time a menu has it. 0.1.7
    // (LIST-0.1.7 item 5, as the crosshair's): written into the next image of its chain each frame it shows.
    // SH3 Quest VR (LIST 12): two squares side by side, the dot (left) and the beam (right, x along the beam from the
    // hand), in the look asked for; the Silent Hill look's dot carries a faint static that changes every frame.
    bool draw_pointer() {
        const int w = kPointerSize * 2 + kPointerGap, h = kPointerSize;
        std::string why;
        if (m_pointer_chain.handle == XR_NULL_HANDLE && !create_target(m_pointer_chain, w, h, why)) {
            m_pointer = {};
            return false;
        }
        const int look = m_pointer.look;
        if (m_pointer_ready && look != 0 && m_pointer_look == look) {
            return fill_chain(m_pointer_chain, w, h, m_pointer_pixels.data(), "pointer", true);
        }
        // Rust red (the game's own menu red, darkened), or white.
        const float rgb[3] = {look == 0 ? 0.66f : 1.0f, look == 0 ? 0.16f : 1.0f, look == 0 ? 0.11f : 1.0f};
        std::vector<std::uint8_t>& pixels = m_pointer_pixels;
        pixels.assign(static_cast<std::size_t>(w) * h * 4, 0);
        m_pointer_noise = m_pointer_noise * 1664525u + 1013904223u;
        std::uint32_t noise = m_pointer_noise;
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                if (x >= kPointerSize && x < kPointerSize + kPointerGap) {
                    continue;  // the clear columns between the dot and the beam (left at zero: no colour, no alpha)
                }
                const bool beam = x >= kPointerSize;
                const int sx = beam ? x - kPointerSize - kPointerGap : x;  // the column within its own square
                const float u = (static_cast<float>(sx) + 0.5f) / kPointerSize;  // 0..1
                const float dx = u * 2.0f - 1.0f;
                const float dy = (static_cast<float>(y) + 0.5f) / kPointerSize * 2.0f - 1.0f;
                float a;
                float bright = 1.0f;
                if (beam) {
                    // Thin across, strongest at the hand (u = 0), fading to nothing at the far end.
                    const float across = std::clamp((1.0f - std::fabs(dy)) * 3.0f, 0.0f, 1.0f);
                    a = across * std::pow(1.0f - u, 1.6f) * (look == 0 ? 0.85f : 1.0f);
                } else {
                    a = std::clamp((1.0f - std::sqrt(dx * dx + dy * dy)) * 4.0f, 0.0f, 1.0f);
                    if (look == 0) {
                        noise = noise * 1103515245u + 12345u;
                        bright = 0.78f + 0.22f * static_cast<float>((noise >> 16) & 0xFF) / 255.0f;
                        // a pale centre, the rust towards the rim
                        const float r = std::sqrt(dx * dx + dy * dy);
                        const float c = std::clamp(1.0f - r * 1.6f, 0.0f, 1.0f);
                        std::uint8_t* p = pixels.data() + (static_cast<std::size_t>(y) * w + x) * 4;
                        for (int i = 0; i < 3; ++i) {
                            const float v = (rgb[i] + (0.92f - rgb[i]) * c) * bright * a;
                            p[i] = static_cast<std::uint8_t>(255.0f * std::clamp(v, 0.0f, 1.0f));
                        }
                        p[3] = static_cast<std::uint8_t>(255.0f * a);
                        continue;
                    }
                }
                std::uint8_t* p = pixels.data() + (static_cast<std::size_t>(y) * w + x) * 4;
                for (int i = 0; i < 3; ++i) {
                    p[i] = static_cast<std::uint8_t>(255.0f * std::clamp(rgb[i] * bright * a, 0.0f, 1.0f));  // premultiplied
                }
                p[3] = static_cast<std::uint8_t>(255.0f * a);
            }
        }
        if (!fill_chain(m_pointer_chain, w, h, pixels.data(), "pointer", m_pointer_ready)) {
            return false;
        }
        m_pointer_ready = true;
        m_pointer_look = look;
        return true;
    }

    // 0.1.5 (LIST-0.1.5 item 1): a still picture into every image of a quad's chain. A runtime may show a quad from
    // whichever image of its chain comes next (SteamVR does), so an image left unwritten shows whatever its memory
    // held: 0.1.3's and 0.1.4's crosshair, written into one image only, showed pieces of the game's own pictures and its
    // HUD at the end of the gun's laser. The GL state it touches is put back.
    // 0.1.7 (LIST-0.1.7 item 5): one_image writes only the image the runtime hands out next (a picture kept fresh each
    // frame).
    // 0.1.5 (a player's 0.1.4 report and video: "black screen after approx. 5 seconds", the owner's "stuttering/freezing/
    // cutting to black"): every image only the first time, while the headset shows none of them. After that one image a
    // call, whatever one_image says: the image the headset shows (the last one released) is only given back when the
    // next frame comes, so waiting for it inside the frame (xrWaitSwapchainImage, no time limit) stopped the game until
    // the headset let go some other way (the player's log: the wrist's bar first shown at frame 3915, its fade changing
    // the picture each frame, then 7 frames in 3.5 s of black until the Meta button). Each frame's picture is in the
    // image it releases, which is the one shown (OpenXR: the last released), and the images it comes round to next are
    // written in their turn by the pictures kept fresh each frame.
    bool fill_chain(Swapchain& chain, int width, int height, const std::uint8_t* pixels, const char* what,
                    bool one_image = false) {
        one_image = one_image || chain.seeded;
        // Session 22 (owner 106: "no crash/black screen risks"): once its images are seeded, a chain is written once a
        // frame at most. A second write in the same frame would come round to the image the headset shows, which it
        // gives back only at the next frame: the wait below (no time limit) would stop the game, the 0.1.4 black screen.
        // The picture of a second call that frame goes in at the next frame's write.
        if (chain.seeded && chain.filled_frame == m_frame_serial) return true;
        chain.filled_frame = m_frame_serial;
        const std::string acquire_name = std::string("xrAcquireSwapchainImage(") + what + ")";
        const std::string wait_name = std::string("xrWaitSwapchainImage(") + what + ")";
        const std::string release_name = std::string("xrReleaseSwapchainImage(") + what + ")";
        GLint texture = 0, unpack_buffer = 0, alignment = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
        glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &unpack_buffer);
        glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        bool ok = !chain.images.empty();
        // Runtimes hand the images out in turn; the spec does not say so, so it goes on (twice the chain's length at
        // most) until each has been written.
        std::vector<bool> written(chain.images.size(), false);
        std::size_t left = one_image ? 1 : chain.images.size();
        for (std::size_t tries = 0; ok && left > 0 && tries < 2 * chain.images.size(); ++tries) {
            XrSwapchainImageAcquireInfo acquire{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
            if (!check(xrAcquireSwapchainImage(chain.handle, &acquire, &chain.index), acquire_name.c_str())) {
                ok = false;
                break;
            }
            XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
            wait.timeout = XR_INFINITE_DURATION;
            check(xrWaitSwapchainImage(chain.handle, &wait), wait_name.c_str());
            if (chain.index < chain.images.size()) {
                glBindTexture(GL_TEXTURE_2D, chain.images[chain.index].image);
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
                if (!written[chain.index]) {
                    written[chain.index] = true;
                    --left;
                }
            }
            XrSwapchainImageReleaseInfo release{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
            check(xrReleaseSwapchainImage(chain.handle, &release), release_name.c_str());
        }
        if (ok && left > 0 && !one_image) {
            warn(std::string("the ") + what + "'s picture is in " + std::to_string(chain.images.size() - left) + " of its "
                 + std::to_string(chain.images.size()) + " images");
        }
        if (ok) chain.seeded = true;
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(texture));
        glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, static_cast<GLuint>(unpack_buffer));
        return ok;
    }

    // 0.1.3 the gun's crosshair's picture (crosshair.h), made again only when its kind, color, opacity or the enemy
    // under it change, into every image of its chain (0.1.5: fill_chain).
    bool draw_crosshair() {
        if (m_cross_chain.handle == XR_NULL_HANDLE) {
            std::string why;
            if (!create_target(m_cross_chain, kCrosshairPixels, kCrosshairPixels, why)) {
                m_cross_failed = true;
                lg_crosshair_failed(why);
                return false;
            }
        }
        const int key = ((m_cross.kind * kCrosshairColors + m_cross.color) * 2 + (m_cross.enemy ? 1 : 0)) * 1000
                        + m_cross.opacity;
        // 0.1.7 (LIST-0.1.7 item 5, a tester on SteamVR with a Quest: "jak 3 issue hud at end of gun's aiming point
        // again"): 0.1.5 wrote every image of the chain once, at each change, and the runtime still showed pieces of
        // the HUD on the crosshair's quad. A runtime with copies of its own behind a GL chain (SteamVR's) may keep
        // more than the images it lists, so the picture now goes into the next image every frame the crosshair
        // shows, as an app that draws each frame does: whatever image the runtime shows was written this frame.
        if (key == m_cross_key) {
            return fill_chain(m_cross_chain, kCrosshairPixels, kCrosshairPixels, m_cross_pixels.data(), "crosshair",
                              true);
        }
        m_cross_pixels =
            render_crosshair(m_cross.kind, m_cross.color, m_cross.enemy, static_cast<float>(m_cross.opacity) / 100.0f);
        if (!fill_chain(m_cross_chain, kCrosshairPixels, kCrosshairPixels, m_cross_pixels.data(), "crosshair")) {
            return false;
        }
        m_cross_key = key;
        return true;
    }

    void lg_crosshair_failed(const std::string& why) { warn("the crosshair's picture could not be made: " + why); }

    // LIST 49 the wrist's health bar's picture (wrist.h), made again only when its fill, fade or pulse changes (each in
    // steps too small to see), written into the next image every frame it shows as the crosshair's is (0.1.7).
    bool draw_wrist() {
        if (m_wrist_chain.handle == XR_NULL_HANDLE) {
            std::string why;
            if (!create_target(m_wrist_chain, kWristWidth, kWristHeight, why)) {
                m_wrist_failed = true;
                warn("the wrist's health bar could not be made: " + why);
                return false;
            }
        }
        // (the stamina at 64 steps: the picture made again only when a step changes)
        const long long key =
            static_cast<long long>(std::lround(std::clamp(m_wrist.stamina, 0.0f, 1.0f) * 63.0f)) * 1048576 +
            static_cast<long long>(std::lround(std::clamp(m_wrist.health, 0.0f, 1.0f) * 255.0f)) * 4096 +
            static_cast<long long>(std::lround(std::clamp(m_wrist.alpha, 0.0f, 1.0f) * 63.0f)) * 64 +
            static_cast<long long>(std::lround(std::clamp(m_wrist.pulse, 0.0f, 1.0f) * 63.0f));
        if (key == m_wrist_key) {
            return fill_chain(m_wrist_chain, kWristWidth, kWristHeight, m_wrist_pixels.data(), "wrist", true);
        }
        m_wrist_pixels = render_wrist(m_wrist.health, m_wrist.alpha, m_wrist.pulse, m_wrist.stamina);
        if (!fill_chain(m_wrist_chain, kWristWidth, kWristHeight, m_wrist_pixels.data(), "wrist")) return false;
        m_wrist_key = key;
        return true;
    }

    // 0.1.7 the break-free bar's picture (wrist.h render_hold), made again only when its fill, fade or light changes (each
    // in steps too small to see), written into the next image every frame it shows as the wrist's is.
    bool draw_hold() {
        if (m_hold_chain.handle == XR_NULL_HANDLE) {
            std::string why;
            if (!create_target(m_hold_chain, kHoldWidth, kHoldHeight, why)) {
                m_hold_failed = true;
                warn("the break-free bar could not be made: " + why);
                return false;
            }
        }
        const long long key =
            static_cast<long long>(std::lround(std::clamp(m_hold.fill, 0.0f, 1.0f) * 255.0f)) * 4096 +
            static_cast<long long>(std::lround(std::clamp(m_hold.alpha, 0.0f, 1.0f) * 63.0f)) * 64 +
            static_cast<long long>(std::lround(std::clamp(m_hold.glow, 0.0f, 1.0f) * 63.0f));
        if (key == m_hold_key) {
            return fill_chain(m_hold_chain, kHoldWidth, kHoldHeight, m_hold_pixels.data(), "hold", true);
        }
        m_hold_pixels = render_hold(m_hold.fill, m_hold.alpha, m_hold.glow);
        if (!fill_chain(m_hold_chain, kHoldWidth, kHoldHeight, m_hold_pixels.data(), "hold")) return false;
        m_hold_key = key;
        return true;
    }

    // TASM2 0.3.0 the note as a picture (show_notice_picture): as the options' layer.
    bool draw_card() {
        if (m_card_chain.handle == XR_NULL_HANDLE) {
            std::string why;
            if (!create_target(m_card_chain, kCardWidth, kCardHeight, why)) {
                m_card_failed = true;
                warn("the notes' picture layer could not be made (the plain letters instead): " + why);
                return false;
            }
            m_card_fresh = true;
        }
        if (m_card_pixels.empty()) return false;
        if (!fill_chain(m_card_chain, kCardWidth, kCardHeight, m_card_pixels.data(), "note", !m_card_fresh)) return false;
        m_card_fresh = false;
        return true;
    }

    // TASM2 0.3.0 the port's options: its picture written into every image when it changes, then one image a frame as
    // the break-free bar's.
    bool draw_menu() {
        if (m_menu_chain.handle == XR_NULL_HANDLE) {
            std::string why;
            if (!create_target(m_menu_chain, kMenuWidth, kMenuHeight, why)) {
                m_menu_failed = true;
                warn("the VR options' layer could not be made: " + why);
                return false;
            }
            m_menu_fresh = true;
        }
        if (m_menu_pixels.empty()) return false;
        const bool one = !m_menu_fresh;
        if (!fill_chain(m_menu_chain, kMenuWidth, kMenuHeight, m_menu_pixels.data(), "menu", one)) return false;
        m_menu_fresh = false;
        return true;
    }

    // 0.1.3: the performance line's picture, as the warning's (made again when its words change, twice a second),
    // into every image of its chain (0.1.5: fill_chain).
    bool draw_perf() {
        if (m_perf_chain.handle == XR_NULL_HANDLE) {
            std::string why;
            if (!create_target(m_perf_chain, kNoticeWidth, kNoticeHeight, why)) {
                m_perf_text.clear();
                return false;
            }
        }
        if (!m_perf_pixels.empty() && m_perf_ready) {
            return true;  // the chain keeps its last picture
        }
        m_perf_pixels = render_notice(m_perf_text.c_str(), true);
        if (!fill_chain(m_perf_chain, kNoticeWidth, kNoticeHeight, m_perf_pixels.data(), "perf")) {
            return false;
        }
        m_perf_ready = true;
        return true;
    }

    // The warning's own small picture, made the first time one is shown: nothing of this runs in a
    // session with both controllers in hand. The GL state it touches is put back.
    bool draw_notice() {
        if (m_notice_chain.handle == XR_NULL_HANDLE) {
            std::string why;
            if (!create_target(m_notice_chain, kNoticeWidth, kNoticeHeight, why)) {
                m_notice.clear();
                return false;
            }
        }
        if (m_notice_pixels.empty()) {
            m_notice_pixels = render_notice(m_notice.c_str());
        }
        XrSwapchainImageAcquireInfo acquire{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
        if (!check(xrAcquireSwapchainImage(m_notice_chain.handle, &acquire, &m_notice_chain.index),
                   "xrAcquireSwapchainImage(notice)")) {
            return false;
        }
        XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
        wait.timeout = XR_INFINITE_DURATION;
        check(xrWaitSwapchainImage(m_notice_chain.handle, &wait), "xrWaitSwapchainImage(notice)");

        GLint texture = 0, unpack_buffer = 0, alignment = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
        glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &unpack_buffer);
        glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glBindTexture(GL_TEXTURE_2D, m_notice_chain.images[m_notice_chain.index].image);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, kNoticeWidth, kNoticeHeight, GL_RGBA, GL_UNSIGNED_BYTE,
                        m_notice_pixels.data());
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(texture));
        glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, static_cast<GLuint>(unpack_buffer));

        XrSwapchainImageReleaseInfo release{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        check(xrReleaseSwapchainImage(m_notice_chain.handle, &release), "xrReleaseSwapchainImage(notice)");
        return true;
    }

#if defined(_WIN32)
    // A test's proof of what goes to the runtime (QUEST_PC_SHOTS=<folder>, vr/tests/pcvr_null.ps1 -Play, where the
    // headset is not there to look through): the left eye and the panel as they are in the swapchain, every 15
    // seconds or so, as .ppm files. Only with that set.
    void test_shots() {
        static const char* const folder = std::getenv("QUEST_PC_SHOTS");
        static int frames = 0;
        if (folder == nullptr || ++frames % 900 != 0 || sim_gl_proc == nullptr) {
            return;
        }
        const auto get_image = reinterpret_cast<void(__stdcall*)(GLenum, GLint, GLenum, GLenum, void*)>(
            sim_gl_proc("glGetTexImage"));
        if (get_image == nullptr) {
            return;
        }
        GLint texture = 0, pack_buffer = 0, alignment = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
        glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack_buffer);
        glGetIntegerv(GL_PACK_ALIGNMENT, &alignment);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        for (const auto& [target, name] : {std::pair{kTargetLeftEye, "eye"}, std::pair{kTargetPanel, "panel"}}) {
            const Swapchain& chain = m_targets[target];
            if (!chain.acquired) {
                continue;
            }
            std::vector<unsigned char> rgba(static_cast<size_t>(chain.width) * chain.height * 4);
            glBindTexture(GL_TEXTURE_2D, chain.images[chain.index].image);
            get_image(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
            const std::string path = std::string(folder) + "\\" + name + "-" + std::to_string(frames) + ".ppm";
            if (std::FILE* file = std::fopen(path.c_str(), "wb")) {
                std::fprintf(file, "P6\n%d %d\n255\n", chain.width, chain.height);
                std::vector<unsigned char> row(static_cast<size_t>(chain.width) * 3);
                for (int y = chain.height - 1; y >= 0; --y) {
                    const unsigned char* from = &rgba[static_cast<size_t>(y) * chain.width * 4];
                    for (int x = 0; x < chain.width; ++x) {
                        std::memcpy(&row[static_cast<size_t>(x) * 3], from + static_cast<size_t>(x) * 4, 3);
                    }
                    std::fwrite(row.data(), 1, row.size(), file);
                }
                std::fclose(file);
            }
        }
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(texture));
        glPixelStorei(GL_PACK_ALIGNMENT, alignment);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, static_cast<GLuint>(pack_buffer));
    }
#endif

    void release_targets() {
        const auto release_chain = [&](Swapchain& chain) {
            if (chain.acquired) {
                XrSwapchainImageReleaseInfo release{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
                check(xrReleaseSwapchainImage(chain.handle, &release), "xrReleaseSwapchainImage");
                chain.acquired = false;
            }
        };
        for (Swapchain& chain : m_targets) {
            release_chain(chain);
        }
        for (int eye = 0; eye < 2; ++eye) {
            release_chain(m_motion[eye]);
            release_chain(m_motion_depth[eye]);
        }
    }

    // Each ten seconds a line for the log, and a rate above 72 that is not held given up: after
    // two windows short of 90% of it, back to 72 (Halo's rule).
    void statistics(const FrameInfo& out) {
        const double now = now_seconds();
        if (m_stats_start == 0.0) {
            m_stats_start = now;
            return;
        }
        const double seconds = now - m_stats_start;
        if (seconds < 10.0) {
            return;
        }
        const double rate = m_frames / seconds;
        // Smoother frames: the share of frames given with motion, over which the headset paces the game at half its rate.
        const double warped = m_frames > 0 ? static_cast<double>(m_warp_frames) / static_cast<double>(m_frames) : 0.0;
        // The frame's own work, and the displays missed: a frame longer than the period is shown a display late, which
        // the headset's own counter (OVR Metrics) shows as a dip, the "small wobbles" a tester saw.
        char line[320];
        std::snprintf(line, sizeof line,
                      "[vr-perf] %.1f frames/s over %.0f s, period %.2f ms, waited %.2f ms a frame, worked %.2f ms (most "
                      "%.2f, %ld over the period), %ld displays missed%s",
                      rate, seconds, out.frame_seconds * 1000.0,
                      m_frames > 0 ? m_wait_seconds / m_frames * 1000.0 : 0.0,
                      m_frames > 0 ? m_work_seconds / m_frames * 1000.0 : 0.0, m_work_most * 1000.0, m_work_over,
                      m_displays_missed,
                      m_space_warp_ready ? (", smoother frames on " + std::to_string(static_cast<int>(warped * 100.0 + 0.5))
                                            + "% of them").c_str()
                                         : "");
        info(line);
        const std::string measured = performance_report();
        if (!measured.empty()) info("[vr-perf] the headset's own counters: " + measured);
        m_work_seconds = 0;
        m_work_most = 0;
        m_work_over = 0;
        m_displays_missed = 0;
        register_threads();
        // Keep the refresh rate (on by default from 0.1.14, the owner's wish: smooth wherever the game keeps up) leaves
        // the chosen rate alone; off, a rate above 72 not held for two spells in a row goes back to 72. With smoother
        // frames the game is meant to draw half the rate.
        if (m_refresh_rate > 72.5f && m_focused) {
            const double wanted = m_refresh_rate * (warped > 0.5 ? 0.5 : 1.0);
            m_refresh_misses = rate < wanted * 0.9 ? m_refresh_misses + 1 : 0;
            if (m_refresh_misses >= 2 && m_settings.keep_refresh) {
                if (!m_refresh_kept_told) {
                    m_refresh_kept_told = true;
                    info("[openxr] " + std::to_string(static_cast<int>(m_refresh_rate))
                         + " Hz not held here: kept, as Keep the refresh rate asks");
                }
                m_refresh_misses = 0;
            } else if (m_refresh_misses >= 2) {
                const float held_not = m_refresh_rate;
                m_refresh_misses = 0;
                set_refresh(72.0f);
                if (m_refresh_rate < held_not) {
                    warn("[openxr] " + std::to_string(static_cast<int>(held_not)) + " Hz not held: back to "
                         + std::to_string(static_cast<int>(m_refresh_rate)) + " Hz");
                } else {
                    // A headset with nothing lower: asked once, and left at it.
                    warn("[openxr] " + std::to_string(static_cast<int>(held_not))
                         + " Hz not held, and the headset has nothing lower");
                    m_refresh_rate = 0;
                }
            }
        }
        m_frames = 0;
        m_warp_frames = 0;
        m_wait_seconds = 0;
        m_stats_start = now;
    }

    void (*m_log)(int, const char*);
    XrSettings m_settings;
    std::string m_last_error;
    std::string m_runtime_name = "the PC's runtime";  // (0.1.18) xrGetInstanceProperties' name, said when no headset comes
#if defined(__ANDROID__)
    JavaVM* m_vm = nullptr;
    jobject m_activity = nullptr;
#endif

    XrInstance m_instance = XR_NULL_HANDLE;
    XrSystemId m_system = XR_NULL_SYSTEM_ID;
    XrSession m_session = XR_NULL_HANDLE;
    XrSpace m_local = XR_NULL_HANDLE;
    XrSpace m_view = XR_NULL_HANDLE;
    XrSpace m_stage = XR_NULL_HANDLE;  // the floor, where the runtime knows one
    XrSessionState m_state = XR_SESSION_STATE_UNKNOWN;
    bool m_running = false;
    bool m_focused = false;
    bool m_focus_fresh = false;      // focus has just come back: the buttons held then wait to be let go (item 24)
    // 0.1.8 (LIST-0.1.8 item 4, watch_shown): since when the headset has not shown the game (0: it shows it), the next
    // line's time, whether a line was written, and the frames and xrWaitFrame time since the last line.
    double m_unshown_since = 0.0;
    double m_unshown_next = 0.0;
    bool m_unshown_told = false;
    long m_unshown_frames = 0;
    double m_unshown_wait = 0.0;
    std::string m_window_note;  // for the PC's window title; empty while the headset shows the game
    double m_test_unshown_from = -1.0;  // JAKVR_TEST_UNSHOWN's while (test_unshown; below 0: not read yet)
    double m_test_unshown_until = 0.0;
    bool m_focus_lost = false;      // focus has gone once (the log says "focus back" after that only)
    unsigned m_held_at_focus = 0;    // those buttons, as bits (sync_input's list)
    bool m_exiting = false;
    bool m_frame_begun = false;
    Pose m_head_local;              // 0.1.6: the head in LOCAL at this frame's display time (begin_frame)
    bool m_card_placed = false;     // 0.5.0: the hint card's lazy place (card_pose)
    float m_card_yaw = 0;
    Vec3 m_card_pos{};
    double m_card_last = 0;
    bool m_panel_told = false;  // 0.1.9: the HUD's layer's first send logged (end_frame)
    bool m_head_from_eyes = false;  // 0.1.7: the runtime's head space turned away from its eyes: the head is theirs
    bool m_head_layers_told = false;
    bool m_views_valid = false;
    XrTime m_frame_time = 0;
    XrView m_views[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
    bool m_recentred = false;
    XrPosef m_drawn_pose[2]{};  // where the eyes' pictures were taken, kept with them when they are shown again
    XrFovf m_drawn_fov[2]{};
    bool m_custom_views = false;  // drawn_views told the eyes' poses and fields (Jak's)
    Pose m_custom_pose[2];
    XrFovf m_custom_fov[2]{};

    int64_t m_format = 0;
    bool m_srgb_control = false;
    Swapchain m_targets[kTargetCount];
    Swapchain m_notice_chain;
    Swapchain m_pointer_chain;
    PointerLayers m_pointer;
    bool m_pointer_ready = false;
    int m_pointer_look = -1;
    std::uint32_t m_pointer_noise = 0x5133u;
    std::vector<std::uint8_t> m_pointer_pixels;  // 0.1.7: its picture, written each frame it shows
    std::string m_notice;
    std::vector<std::uint8_t> m_notice_pixels;
    // 0.1.3 Show performance: its line, picture and swapchain (draw_perf)
    Swapchain m_perf_chain;
    std::string m_perf_text;
    std::vector<std::uint8_t> m_perf_pixels;
    bool m_perf_ready = false;
    // 0.1.3 the gun's crosshair: where and how (show_crosshair), its swapchain and the look its picture has (-1: none)
    CrosshairLayer m_cross;
    Swapchain m_cross_chain;
    int m_cross_key = -1;
    std::vector<std::uint8_t> m_cross_pixels;  // 0.1.7: its picture, written into the chain each frame it shows
    bool m_cross_failed = false;
    // TASM2 0.6.1 the minimap on his wrist (show_minimap; its image is m_targets[kTargetMinimap])
    MinimapLayer m_minimap;
    // LIST 49 the health bar on her wrist (show_wrist), its swapchain and the picture last made (-1: none)
    WristLayer m_wrist;
    Swapchain m_wrist_chain;
    long long m_wrist_key = -1;
    std::vector<std::uint8_t> m_wrist_pixels;
    bool m_wrist_failed = false;
    // 0.1.7 the break-free bar (show_hold), its swapchain and the picture last made (-1: none)
    // TASM2 0.3.0 the port's options (show_menu): the picture as last sent, and whether every image still needs it
    Swapchain m_card_chain;
    std::vector<std::uint8_t> m_card_pixels;
    bool m_card_on = false;
    bool m_card_fresh = true;
    bool m_card_failed = false;
    MenuLayer m_options;
    Swapchain m_menu_chain;
    std::vector<std::uint8_t> m_menu_pixels;
    long long m_menu_serial = -1;
    bool m_menu_fresh = true;
    bool m_menu_failed = false;
    HoldLayer m_hold;
    Swapchain m_hold_chain;
    long long m_hold_key = -1;
    std::vector<std::uint8_t> m_hold_pixels;
    bool m_hold_failed = false;

    bool m_refresh_extension = false;
    bool m_performance_extension = false;
    bool m_metrics_extension = false;
    PFN_xrQueryPerformanceMetricsCounterMETA m_query_metric = nullptr;
    XrPath m_metric_path[kMetrics]{};
    double m_metric_sum[kMetrics]{}, m_metric_most[kMetrics]{}, m_metric_last[kMetrics]{};
    long m_metric_n[kMetrics]{};
    long m_metric_tick = 0;
    bool m_thread_extension = false;
    // When frames are shown (next_display_in): the runtime's clock, and the last display times' steps.
    bool m_time_extension = false;
#if defined(_WIN32)
    PFN_xrConvertWin32PerformanceCounterToTimeKHR m_clock = nullptr;
#else
    PFN_xrConvertTimespecTimeToTimeKHR m_clock = nullptr;
#endif
    static constexpr int kDisplaySteps = 8;
    XrTime m_last_display = 0;
    XrDuration m_display_steps[kDisplaySteps]{};
    int m_display_step_at = 0;
    XrDuration m_display_ahead[kDisplaySteps]{};
    int m_display_ahead_at = 0;
#if defined(_WIN32)
    HMODULE m_loader = nullptr;
    std::vector<std::string> m_enabled;  // the controller families' extensions the runtime has
    bool m_first_sensed[2]{}, m_thumb_sensed[2]{};
    bool m_rest_sensed = true;  // the left controller's thumb rest is bound (log_profiles)
    bool m_menu_sensed = true;  // the left controller's menu button is bound (log_profiles)
    bool m_click_sensed = true;  // the left controller's stick click is bound (log_profiles)
    bool m_right_click_sensed = true;  // the right controller's stick click is bound (log_profiles)
    // A touchpad's click is X (A) below, Y (B) above: a wand's two, Windows Mixed Reality's left one.
    bool m_pad_split[2]{}, m_pad_click_was[2]{}, m_pad_upper[2]{};
#endif
    float m_refresh_rate = 0;
    int m_refresh_misses = 0;
    bool m_refresh_kept_told = false;

    // Smoother frames (create_space_warp_targets).
    std::vector<int64_t> m_formats;  // the swapchain formats the runtime offers
    bool m_space_warp_extension = false;
    bool m_space_warp_ready = false;
    int m_motion_width = 0, m_motion_height = 0;
    Swapchain m_motion[2];
    Swapchain m_motion_depth[2];
    SpaceWarpFrame m_warp;
    bool m_warp_set = false;
    bool m_motion_given = false;           // motion images were on a layer before: they can be shown again (kept)
    float m_warp_far = 0, m_warp_near = 0;  // the last drawn motion's depths, metres
    bool m_sharpen_extension = false;      // Sharpening (XR_FB_composition_layer_settings)
    long m_warp_frames = 0;  // frames given with motion since the last [vr-perf] line

    XrActionSet m_set = XR_NULL_HANDLE;
    XrPath m_hand_path[2] = {XR_NULL_PATH, XR_NULL_PATH};
    XrAction m_grip = XR_NULL_HANDLE, m_aim = XR_NULL_HANDLE;
    XrAction m_move = XR_NULL_HANDLE, m_look = XR_NULL_HANDLE;
    XrAction m_trigger_left = XR_NULL_HANDLE, m_trigger_right = XR_NULL_HANDLE;
    XrAction m_squeeze_left = XR_NULL_HANDLE, m_squeeze_right = XR_NULL_HANDLE;
    XrAction m_first_left = XR_NULL_HANDLE, m_first_right = XR_NULL_HANDLE;
    XrAction m_thumb_left = XR_NULL_HANDLE, m_thumb_right = XR_NULL_HANDLE;
    XrAction m_rest_left = XR_NULL_HANDLE;  // the left thumb rest's touch alone (the D-pad's "Left thumb rest")
    XrAction m_pad[2] = {XR_NULL_HANDLE, XR_NULL_HANDLE};  // a wand's or Windows Mixed Reality's touchpads (their split clicks)
    XrAction m_click_left = XR_NULL_HANDLE, m_click_right = XR_NULL_HANDLE;
    XrAction m_a = XR_NULL_HANDLE, m_b = XR_NULL_HANDLE, m_x = XR_NULL_HANDLE, m_y = XR_NULL_HANDLE;
    XrAction m_menu = XR_NULL_HANDLE;
    bool m_bound[2] = {false, false};
    XrAction m_haptic = XR_NULL_HANDLE;
    XrSpace m_grip_space[2] = {XR_NULL_HANDLE, XR_NULL_HANDLE};
    XrSpace m_aim_space[2] = {XR_NULL_HANDLE, XR_NULL_HANDLE};

    double m_stats_start = 0;
    double m_wait_seconds = 0;
    long m_frames = 0;
    long m_frame_serial = 0;  // session 22: every frame begun (never reset; fill_chain)
    // The frame's own work (from xrBeginFrame's return to xrEndFrame) since the last [vr-perf] line: in all, the most,
    // the frames longer than the display's period, and the displays the frames came too late for (display times
    // skipped between one frame and the next).
    double m_work_start = 0;
    // 0.1.5: one frame's parts for frame_breakdown (begin_frame, acquire_chain, finish_frame)
    double m_fb_start = 0, m_fb_outside = 0, m_fb_wait = 0, m_fb_begin = 0, m_fb_acquire = 0, m_fb_acquire_most = 0;
    double m_fb_end_done = 0;
    int m_fb_acquire_w = 0, m_fb_acquire_h = 0, m_fb_told = 0;
    long m_fb_frames = 0;
    double m_last_work = 0;  // 0.1.3: the last frame's work (last_work_seconds)
    double m_period_seconds = 1.0 / 72.0;
    double m_work_seconds = 0;
    double m_work_most = 0;
    long m_work_over = 0;
    long m_displays_missed = 0;
    long m_missed_total = 0;  // SH3 LIST 51: the same count, never reset (dynamic resolution)
    int m_frame_periods = 1;  // the last frame's display periods: 2 with smoother frames (the headset's half rate)
    double m_display_period_seconds = 0;  // SH3 0.1.4: the display's own period (begin_frame)

    // Foveated rendering (foveate): GL_QCOM_texture_foveated's call, once looked for; each eye's texture set up last
    // and the focal point it was given.
    using FoveateCall = void (*)(unsigned, unsigned, unsigned, float, float, float, float, float);
    bool m_foveation_checked = false;
    FoveateCall m_foveate = nullptr;
    unsigned m_foveated[2]{};
    float m_focal[2][2]{};

    // The port's threads named for the runtime (register_threads): the thread ids already given to it.
    std::vector<int> m_threads_given;
};

}  // namespace

#if defined(__ANDROID__)
Headset* make_headset(void (*log)(int, const char*)) { return new OpenXr(log); }
#else
// The PC: xr_sim.cpp's make_headset gives this when no test script is set.
Headset* make_openxr_headset(void (*log)(int, const char*)) { return new OpenXr(log); }
#endif

}  // namespace quest

#endif  // __ANDROID__ || _WIN32
