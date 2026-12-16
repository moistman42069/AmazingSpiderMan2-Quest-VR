// SPDX-License-Identifier: GPL-3.0-or-later
// TASM2 Quest VR: Spider-Man's whole body following the player's on the game's own skeleton (skin_ik.h says how).
// 0.6.0: the skeleton is a table (notes/swarm/session13/spiderman_skeleton.json); nothing is learned or guessed.
#include "gl/skin_ik.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "core/log.h"

namespace tvr {
// vr/player.h (not included here: it pulls in the runtime's headers). His skeleton's nodes, read-only.
int player_joint_matrices(const char* const* names, int n, float (*out)[16], bool* ok, unsigned* model);
}  // namespace tvr

namespace tvr::glx::skin {
namespace {

constexpr int kJoints_n = 84;
constexpr int kSlots_n = 54;
constexpr int kMaxPalette = 64;   // a palette's most (gl_layer passes at most 64)
constexpr float kPi = 3.14159265358979f;
constexpr float kDeg = kPi / 180.0f;
constexpr float kEase = 0.15f;    // seconds: every part eases in and out over this

// ---- his skeleton (generated from notes/swarm/session13/spiderman_skeleton.json; tools/test_ik.py checks it)

struct JointRow {
    const char* name;
    int parent;
    int slot;
    float pos[3];
    float quat[4];
};

// 84 joints: name, parent, skin slot, bind pose (absolute, model space: cm, Z up, he faces -Y): position, quaternion xyzw
const JointRow kJoints[kJoints_n] = {
    {"Bip001", -1, -1, {-0.01065f, 3.67868f, 94.3109f}, {0.0f, 0.0f, -0.7071064f, 0.7071072f}},
    {"Bip001_Footsteps", 0, -1, {-0.01065f, 3.67868f, 1.23487f}, {0.0f, 0.0f, 0.0f, 1.0f}},
    {"Bip001_Pelvis", 0, 26, {-0.01065f, 3.67868f, 94.3109f}, {-0.7071063f, -9e-07f, -0.7071073f, 1e-06f}},
    {"Bip001_Spine", 2, 51, {-0.01065f, 1.77464f, 103.626f}, {-0.7071067f, 0.0002821f, -0.7071068f, 0.000281f}},
    {"Bip001_L_Thigh", 3, 22, {9.40874f, 3.67869f, 94.3109f}, {-0.8194018f, -0.0101928f, 0.5729388f, 0.0147613f}},
    {"Bip001_L_Calf", 4, 1, {23.9294f, 5.10077f, 54.6063f}, {-0.8186654f, -0.0361972f, 0.5721815f, 0.0329402f}},
    {"Bip001_L_Foot", 5, 18, {39.3939f, 9.47756f, 12.4254f}, {0.7675404f, 0.0019664f, -0.6408664f, 0.0129694f}},
    {"Bip001_L_Toe0", 6, 23, {41.8133f, -4.3087f, 2.82737f}, {0.5401951f, -0.5375694f, -0.4485513f, 0.4669156f}},
    {"Bip001_L_Toe0Nub", 7, -1, {41.9683f, -12.1979f, 2.9646f}, {-0.5375694f, -0.5401951f, 0.4669156f, 0.4485513f}},
    {"dummy_l_foot", 6, -1, {41.0596f, -1e-05f, 3.88683f}, {0.7071069f, -1e-07f, 1e-07f, 0.7071067f}},
    {"Bip001_R_Thigh", 3, 48, {-9.43004f, 3.67866f, 94.3109f}, {-0.5729387f, -0.0147621f, 0.8194019f, 0.0101917f}},
    {"Bip001_R_Calf", 10, 27, {-23.9507f, 5.10071f, 54.6063f}, {-0.5721815f, -0.0329409f, 0.8186655f, 0.0361962f}},
    {"Bip001_R_Foot", 11, 44, {-39.4152f, 9.47746f, 12.4254f}, {-0.6408571f, 0.0105708f, 0.7675772f, 0.0039674f}},
    {"Bip001_R_Toe0", 12, 49, {-41.8537f, -4.24937f, 2.63588f}, {0.450229f, -0.4652252f, -0.5416504f, 0.5361662f}},
    {"Bip001_R_Toe0Nub", 13, -1, {-42.0087f, -12.1392f, 2.72381f}, {0.450229f, -0.4652252f, -0.5416504f, 0.5361662f}},
    {"dummy_r_foot", 12, -1, {-40.9742f, -0.0f, 3.93693f}, {0.7071068f, -0.0f, -1e-07f, 0.7071067f}},
    {"Bip001_Spine1", 3, 52, {-0.01065f, 1.77729f, 114.622f}, {-0.7071067f, 0.0002821f, -0.7071068f, 0.000281f}},
    {"Bip001_Spine2", 16, 53, {-0.01065f, 1.78125f, 128.938f}, {-0.7071067f, 0.0002821f, -0.7071068f, 0.000281f}},
    {"Bip001_Neck", 17, 25, {-0.01065f, 4.37536f, 152.761f}, {-0.702949f, 0.0765696f, -0.7029488f, 0.0765685f}},
    {"Bip001_Head", 18, 0, {-0.01065f, 2.91762f, 159.373f}, {0.7071061f, -9e-07f, 0.7071075f, 1e-06f}},
    {"Bip001_HeadNub", 19, -1, {-0.0107f, 2.91763f, 184.283f}, {0.7071061f, -9e-07f, 0.7071075f, 1e-06f}},
    {"spiderman_head", 19, -1, {1e-05f, -0.04886f, 188.107f}, {0.0070563f, -1e-06f, 2e-07f, 0.9999751f}},
    {"Bip001_L_Clavicle", 18, 2, {4.87379f, 8.3173f, 144.934f}, {0.0137735f, 0.1519016f, -0.089247f, 0.9842617f}},
    {"Bip001_L_UpperArm", 22, 24, {21.4431f, 5.28758f, 139.608f}, {0.0035247f, 0.3823782f, -0.0053186f, 0.9239839f}},
    {"Bip001_L_ForeTwist", 23, 19, {36.1561f, 5.13925f, 124.913f}, {-0.0681632f, 0.3841296f, -0.0834234f, 0.9169726f}},
    {"Bip001_L_ForeTwist1", 24, 20, {44.1974f, 2.7493f, 116.847f}, {-0.1016234f, 0.3869213f, -0.0693317f, 0.9138696f}},
    {"Bip001_L_Forearm", 23, -1, {36.1561f, 5.13925f, 124.913f}, {-0.0346119f, 0.3808248f, -0.0974036f, 0.9188509f}},
    {"Bip001_L_Hand", 26, 21, {52.2388f, 0.35935f, 108.781f}, {-0.7239241f, 0.3148883f, 0.2713012f, 0.5506133f}},
    {"Bip001_L_Finger0", 27, 3, {53.8916f, -4.10066f, 106.098f}, {-0.1793959f, 0.4975572f, -0.3073707f, 0.7910608f}},
    {"Bip001_L_Finger01", 28, 4, {55.109f, -6.66244f, 103.49f}, {-0.1543512f, 0.5058871f, -0.2675249f, 0.8054094f}},
    {"Bip001_L_Finger02", 29, 6, {56.1798f, -8.48458f, 101.217f}, {-0.1543512f, 0.5058871f, -0.2675249f, 0.8054094f}},
    {"Bip001_L_Finger0Nub", 30, -1, {56.9683f, -9.82639f, 99.5435f}, {-0.1543512f, 0.5058871f, -0.2675249f, 0.8054094f}},
    {"Bip001_L_Finger1", 27, 5, {59.9464f, -5.06225f, 101.346f}, {-0.6629702f, 0.4649557f, 0.2402692f, 0.5353107f}},
    {"Bip001_L_Finger11", 32, 10, {61.1352f, -6.00685f, 99.1996f}, {-0.600011f, 0.5437831f, 0.3049668f, 0.5012804f}},
    {"Bip001_L_Finger12", 33, 11, {61.7451f, -6.95707f, 96.7031f}, {-0.600011f, 0.5437831f, 0.3049668f, 0.5012804f}},
    {"Bip001_L_Finger1Nub", 34, -1, {62.3556f, -7.9082f, 94.2043f}, {-0.600011f, 0.5437831f, 0.3049668f, 0.5012804f}},
    {"Bip001_L_Finger2", 27, 7, {60.2173f, -2.43885f, 100.888f}, {-0.68682f, 0.4354583f, 0.3495545f, 0.4652592f}},
    {"Bip001_L_Finger21", 36, 12, {61.6412f, -3.47127f, 97.5388f}, {-0.664873f, 0.4682835f, 0.3717263f, 0.4477432f}},
    {"Bip001_L_Finger22", 37, 13, {62.4958f, -4.34008f, 94.8f}, {-0.6189245f, 0.5275206f, 0.4113786f, 0.4116091f}},
    {"Bip001_L_Finger2Nub", 38, -1, {62.7666f, -5.15115f, 92.3655f}, {-0.6189245f, 0.5275206f, 0.4113786f, 0.4116091f}},
    {"Bip001_L_Finger3", 27, 8, {59.5512f, -0.32774f, 99.6138f}, {-0.6876961f, 0.3844173f, 0.481719f, 0.3837241f}},
    {"Bip001_L_Finger31", 40, 14, {60.301f, -0.82392f, 96.6262f}, {-0.6348922f, 0.4664916f, 0.5254651f, 0.3212224f}},
    {"Bip001_L_Finger32", 41, 15, {60.3345f, -1.50436f, 94.0436f}, {-0.6348922f, 0.4664916f, 0.5254651f, 0.3212224f}},
    {"Bip001_L_Finger3Nub", 42, -1, {60.3649f, -2.12084f, 91.7038f}, {-0.6348922f, 0.4664916f, 0.5254651f, 0.3212224f}},
    {"Bip001_L_Finger4", 27, 9, {57.7939f, 1.81716f, 99.1795f}, {-0.6732714f, 0.335692f, 0.5934985f, 0.2859652f}},
    {"Bip001_L_Finger41", 44, 16, {57.9928f, 1.49784f, 96.3683f}, {-0.6379175f, 0.3988042f, 0.6182202f, 0.2276409f}},
    {"Bip001_L_Finger42", 45, 17, {57.8372f, 1.06887f, 94.5374f}, {-0.6379175f, 0.3988042f, 0.6182202f, 0.2276409f}},
    {"Bip001_L_Finger4Nub", 46, -1, {57.6487f, 0.54928f, 92.3198f}, {-0.6379175f, 0.3988042f, 0.6182202f, 0.2276409f}},
    {"dummy_l_hand", 27, -1, {54.6611f, -0.47472f, 102.307f}, {-0.7239241f, 0.3148883f, 0.2713012f, 0.5506133f}},
    {"MChurt_BOSS_leftarm", 22, -1, {20.2934f, -1.71567f, 147.464f}, {1e-07f, -0.0f, -1e-07f, 1.0f}},
    {"Bip001_R_Clavicle", 18, 28, {-4.89512f, 8.31729f, 144.934f}, {-0.0892482f, 0.9842616f, 0.0137738f, 0.1519016f}},
    {"Bip001_R_UpperArm", 50, 50, {-21.4644f, 5.28753f, 139.608f}, {-0.0053197f, 0.9239838f, 0.0035253f, 0.3823783f}},
    {"Bip001_R_ForeTwist", 51, 45, {-36.1774f, 5.13916f, 124.913f}, {-0.0834245f, 0.9169725f, -0.0681626f, 0.3841297f}},
    {"Bip001_R_ForeTwist1", 52, 46, {-44.2188f, 2.74919f, 116.847f}, {-0.0693328f, 0.9138695f, -0.1016229f, 0.3869215f}},
    {"Bip001_R_Forearm", 51, -1, {-36.1774f, 5.13916f, 124.913f}, {-0.0974047f, 0.9188508f, -0.0346114f, 0.3808249f}},
    {"Bip001_R_Hand", 54, 47, {-52.2601f, 0.35922f, 108.781f}, {0.2713006f, 0.5506136f, -0.7239236f, 0.3148892f}},
    {"Bip001_R_Finger0", 55, 29, {-53.9129f, -4.10079f, 106.098f}, {-0.3073715f, 0.7910604f, -0.1793954f, 0.4975575f}},
    {"Bip001_R_Finger01", 56, 30, {-55.1303f, -6.66257f, 103.49f}, {-0.2675257f, 0.8054091f, -0.1543507f, 0.5058874f}},
    {"Bip001_R_Finger02", 57, 32, {-56.2011f, -8.48472f, 101.217f}, {-0.2675257f, 0.8054091f, -0.1543507f, 0.5058874f}},
    {"Bip001_R_Finger0Nub", 58, -1, {-56.9896f, -9.82653f, 99.5435f}, {0.8054091f, 0.2675257f, 0.5058874f, 0.1543506f}},
    {"Bip001_R_Finger1", 55, 31, {-59.9677f, -5.0624f, 101.346f}, {0.2402687f, 0.535311f, -0.6629695f, 0.4649565f}},
    {"Bip001_R_Finger11", 60, 36, {-61.1565f, -6.007f, 99.1996f}, {0.3049663f, 0.5012808f, -0.6000102f, 0.5437838f}},
    {"Bip001_R_Finger12", 61, 37, {-61.7664f, -6.95722f, 96.7031f}, {0.3049663f, 0.5012808f, -0.6000102f, 0.5437838f}},
    {"Bip001_R_Finger1Nub", 62, -1, {-62.3769f, -7.90836f, 94.2042f}, {0.5012808f, -0.3049663f, 0.5437839f, 0.6000102f}},
    {"Bip001_R_Finger2", 55, 33, {-60.2386f, -2.439f, 100.888f}, {0.349554f, 0.4652596f, -0.6868194f, 0.4354591f}},
    {"Bip001_R_Finger21", 64, 38, {-61.6625f, -3.47142f, 97.5388f}, {0.3717259f, 0.4477437f, -0.6648724f, 0.4682843f}},
    {"Bip001_R_Finger22", 65, 39, {-62.517f, -4.34023f, 94.7999f}, {0.4113782f, 0.4116096f, -0.6189238f, 0.5275214f}},
    {"Bip001_R_Finger2Nub", 66, -1, {-62.7879f, -5.15129f, 92.3655f}, {0.4116096f, -0.4113783f, 0.5275214f, 0.6189238f}},
    {"Bip001_R_Finger3", 55, 34, {-59.5725f, -0.32788f, 99.6138f}, {0.4817186f, 0.3837248f, -0.6876956f, 0.3844181f}},
    {"Bip001_R_Finger31", 68, 40, {-60.3224f, -0.82405f, 96.6262f}, {0.5254648f, 0.3212231f, -0.6348916f, 0.4664924f}},
    {"Bip001_R_Finger32", 69, 41, {-60.3559f, -1.50449f, 94.0436f}, {0.5254648f, 0.3212231f, -0.6348916f, 0.4664924f}},
    {"Bip001_R_Finger3Nub", 70, -1, {-60.3862f, -2.12098f, 91.7038f}, {0.3212231f, -0.5254648f, 0.4664924f, 0.6348916f}},
    {"Bip001_R_Finger4", 55, 35, {-57.8152f, 1.81702f, 99.1795f}, {0.5934982f, 0.285966f, -0.6732709f, 0.3356927f}},
    {"Bip001_R_Finger41", 72, 42, {-58.0142f, 1.4977f, 96.3682f}, {0.61822f, 0.2276417f, -0.6379169f, 0.3988049f}},
    {"Bip001_R_Finger42", 73, 43, {-57.8585f, 1.06873f, 94.5374f}, {0.61822f, 0.2276417f, -0.6379169f, 0.3988049f}},
    {"Bip001_R_Finger4Nub", 74, -1, {-57.67f, 0.54914f, 92.3197f}, {0.2276416f, -0.61822f, 0.3988049f, 0.6379169f}},
    {"Point_GroundFight_f6", 55, -1, {-67.24f, -13.6645f, 40.2227f}, {0.3325919f, 0.5794841f, -0.6005615f, 0.4392113f}},
    {"dummy_r_hand", 55, -1, {-54.7958f, -2.15018f, 101.219f}, {0.2713006f, 0.5506136f, -0.7239236f, 0.3148892f}},
    {"MChurt_BOSS_rightarm", 50, -1, {-20.3653f, -0.07086f, 145.771f}, {1e-07f, -4e-07f, -1e-07f, 1.0f}},
    {"MChurt_BOSS_chest", 17, -1, {0.18473f, -12.1392f, 134.595f}, {-1e-07f, -0.0f, -1.5e-06f, 1.0f}},
    {"back", 17, -1, {-1e-05f, 19.6073f, 134.397f}, {-1e-07f, -0.0f, -1.5e-06f, 1.0f}},
    {"dummy_chest", 17, -1, {0.47885f, 2.86883f, 134.463f}, {0.7071068f, -1e-06f, -9e-07f, 0.7071068f}},
    {"dummy_rock", 17, -1, {-2.19225f, -17.2646f, 217.749f}, {0.1052891f, 0.3471173f, 0.1435299f, 0.920773f}},
    {"MChurt_BOSS_stomach", 3, -1, {0.18472f, -11.4009f, 112.711f}, {-1e-07f, -0.0f, -1.5e-06f, 1.0f}},
};
// the 54 skin slots' inverse binds (column-major, the last row 0 0 0 1 left out: m[0..2] column 0, .. m[9..11] the translation)
const float kInverseBind[kSlots_n][12] = {
    {-1.88000001e-06f, -2.58999989e-06f, 1.0f, 2.69999987e-07f, -1.0f, -2.58999989e-06f, 1.0f, 2.69999987e-07f, 1.88000001e-06f, -159.373367f, 2.9175806f, 0.0103532402f},  // 0 Bip001_Head
    {0.342596024f, 0.0215713698f, -0.939235091f, 0.0969623104f, -0.995209336f, 0.0125110997f, -0.934465647f, -0.095356673f, -0.343046397f, 42.3350372f, 9.76722336f, 41.1440201f},  // 1 Bip001_L_Calf
    {0.937921822f, 0.179869145f, 0.296563387f, -0.17150028f, 0.983690619f, -0.0542270206f, -0.301480323f, 0.0f, 0.953472376f, 40.5500107f, -9.0582962f, -139.185181f},  // 2 Bip001_L_Clavicle
    {0.315920293f, 0.307777852f, 0.897478282f, -0.664817154f, 0.746680796f, -0.0220424496f, -0.676913857f, -0.589695454f, 0.440507621f, 52.067791f, 49.0409355f, -95.1940765f},  // 3 Bip001_L_Finger0
    {0.345017493f, 0.274764985f, 0.897478342f, -0.587102652f, 0.809212446f, -0.0220424794f, -0.732307017f, -0.519306839f, 0.44050765f, 52.8613281f, 43.9923401f, -95.1940918f},  // 4 Bip001_L_Finger01
    {0.452173918f, -0.873741031f, 0.179208547f, -0.359265983f, 0.00548230018f, 0.933219194f, -0.816374242f, -0.486360967f, -0.311426371f, 53.8114166f, 101.696121f, 25.5431099f},  // 5 Bip001_L_Finger1
    {0.345017493f, 0.274764985f, 0.897478342f, -0.587102652f, 0.809212446f, -0.0220424794f, -0.732307017f, -0.519306839f, 0.44050765f, 49.7576904f, 43.9923325f, -95.1940918f},  // 6 Bip001_L_Finger02
    {0.376375616f, -0.923429906f, -0.074960418f, -0.272895962f, -0.1878203f, 0.943531394f, -0.885364056f, -0.334665805f, -0.322691143f, 65.9929962f, 88.9122772f, 39.3708038f},  // 7 Bip001_L_Finger2
    {0.240340263f, -0.898418963f, -0.367532551f, -0.15903005f, -0.409958571f, 0.898133397f, -0.957572997f, -0.157409027f, -0.241405144f, 81.0228271f, 69.0476761f, 46.2286263f},  // 8 Bip001_L_Finger3
    {0.0701408312f, -0.791463196f, -0.607178926f, -0.112583771f, -0.611069739f, 0.783529341f, -0.991163373f, 0.0134010101f, -0.131966829f, 94.4539719f, 45.5230637f, 46.7558441f},  // 9 Bip001_L_Finger4
    {0.222590402f, -0.958299637f, 0.179208547f, -0.346803844f, 0.0939639434f, 0.933219135f, -0.911142528f, -0.269875914f, -0.311426401f, 74.6936569f, 85.9218903f, 25.5431137f},  // 10 Bip001_L_Finger11
    {0.222590402f, -0.958299637f, 0.179208547f, -0.346803844f, 0.0939639434f, 0.933219135f, -0.911142528f, -0.269875914f, -0.311426401f, 71.9537201f, 85.9218979f, 25.5431137f},  // 11 Bip001_L_Finger12
    {0.285060197f, -0.955574095f, -0.0749604106f, -0.289822221f, -0.160473451f, 0.943531394f, -0.913643241f, -0.24723807f, -0.322691172f, 70.5381699f, 82.4610138f, 39.3708038f},  // 12 Bip001_L_Finger21
    {0.10497918f, -0.991645396f, -0.074960418f, -0.314336568f, -0.104600161f, 0.943531394f, -0.943489313f, -0.0754883513f, -0.322691143f, 81.5177612f, 68.6759415f, 39.3708038f},  // 13 Bip001_L_Finger22
    {0.01254394f, -0.929926217f, -0.367532551f, -0.254761487f, -0.358403653f, 0.898133397f, -0.966922641f, 0.0823668316f, -0.241405189f, 92.4637375f, 47.8214417f, 46.2286301f},  // 14 Bip001_L_Finger31
    {0.01254394f, -0.929926217f, -0.367532551f, -0.254761487f, -0.358403653f, 0.898133397f, -0.966922641f, 0.0823668316f, -0.241405189f, 89.7928391f, 47.8214417f, 46.2286301f},  // 15 Bip001_L_Finger32
    {-0.0824819282f, -0.790272415f, -0.607178986f, -0.227344006f, -0.578269899f, 0.783529341f, -0.970315039f, 0.202665433f, -0.131966829f, 98.6314545f, 27.1657944f, 46.7558441f},  // 16 Bip001_L_Finger41
    {-0.0824819282f, -0.790272415f, -0.607178986f, -0.227344006f, -0.578269899f, 0.783529341f, -0.970315039f, 0.202665433f, -0.131966829f, 96.7445908f, 27.1657963f, 46.7558479f},  // 17 Bip001_L_Finger42
    {0.178572714f, 0.0196419097f, -0.983730733f, -0.0136046996f, -0.999655843f, -0.0224294793f, -0.983832598f, 0.0173886605f, -0.17824401f, 5.31875658f, 8.48447132f, 41.1802902f},  // 18 Bip001_L_Foot
    {0.690970063f, 0.100626729f, 0.715845525f, -0.205360755f, 0.9767887f, 0.0609168485f, -0.693099916f, -0.189098284f, 0.695596397f, 62.6499214f, 14.9626293f, -113.084343f},  // 19 Bip001_L_ForeTwist
    {0.690970123f, 0.0480796397f, 0.72128284f, -0.205360785f, 0.969731688f, 0.132089347f, -0.693099976f, -0.239392936f, 0.679929197f, 51.0121269f, 23.1812553f, -111.689667f},  // 20 Bip001_L_ForeTwist1
    {0.654482186f, -0.754674613f, -0.0460398793f, -0.157146201f, -0.195341021f, 0.968063533f, -0.739566326f, -0.626345277f, -0.246441394f, 46.3177338f, 107.627853f, 28.865284f},  // 21 Bip001_L_Hand
    {0.343274444f, -0.000210579994f, -0.939235151f, 0.0336186588f, -0.999356389f, 0.0125111099f, -0.938633204f, -0.0358705707f, -0.343046367f, 85.1699142f, 7.06128788f, 41.1440125f},  // 22 Bip001_L_Thigh
    {0.0196419097f, -0.161913455f, -0.986609578f, -0.999655783f, 0.0139820101f, -0.0221962407f, 0.0173886605f, 0.98670578f, -0.161583066f, -5.17766809f, 4.04059029f, 41.6146088f},  // 23 Bip001_L_Toe0
    {0.707517266f, 0.0125240497f, 0.706585288f, -0.0071329698f, 0.99991858f, -0.0105809299f, -0.706660211f, 0.00244612992f, 0.707548916f, 83.5220032f, -5.89720964f, -113.875122f},  // 24 Bip001_L_UpperArm
    {2.90000003e-07f, -1.43e-06f, 1.0f, -0.215296432f, -0.976548791f, -1.33000003e-06f, 0.976548731f, -0.215296417f, -5.90000013e-07f, -148.236862f, 37.1617165f, 0.0107451901f},  // 25 Bip001_Neck
    {-1.37999996e-06f, 2.75000002e-06f, 1.0f, 0.0f, -1.0f, 2.75000002e-06f, 1.0f, 0.0f, 1.37999996e-06f, -94.3109283f, 3.67867875f, 0.0105106505f},  // 26 Bip001_Pelvis
    {-0.342596471f, -0.0215686597f, -0.939235032f, 0.0969613716f, -0.995209336f, -0.0125136804f, -0.934465587f, -0.0953566581f, 0.343046516f, 42.3277321f, 9.76676369f, -41.1640282f},  // 27 Bip001_R_Calf
    {-0.937921405f, -0.179871842f, 0.296563238f, -0.171502829f, 0.983690083f, 0.0542278215f, -0.301480353f, 0.0f, -0.953472376f, 40.5300369f, -9.06212521f, 139.191498f},  // 28 Bip001_R_Clavicle
    {-0.315918446f, -0.307779938f, 0.897478282f, -0.664817989f, 0.746679902f, 0.0220448598f, -0.676913917f, -0.589695394f, -0.440507621f, 52.0610695f, 49.0343704f, 95.2132034f},  // 29 Bip001_R_Finger0
    {-0.345015883f, -0.27476725f, 0.897478342f, -0.587103546f, 0.809211731f, 0.0220449008f, -0.732307017f, -0.519306958f, -0.44050765f, 52.8539734f, 43.986496f, 95.2132111f},  // 30 Bip001_R_Finger01
    {-0.452172935f, 0.87374109f, 0.17921111f, -0.359267235f, 0.0054847002f, -0.933218598f, -0.816374242f, -0.486360908f, 0.311426371f, 53.8017845f, 101.714737f, -25.5392914f},  // 31 Bip001_R_Finger1
    {-0.345015883f, -0.27476725f, 0.897478342f, -0.587103546f, 0.809211731f, 0.0220449008f, -0.732307017f, -0.519306958f, -0.44050765f, 49.7503395f, 43.9864922f, 95.2132111f},  // 32 Bip001_R_Finger02
    {-0.37637493f, 0.923430443f, -0.0749578401f, -0.272896945f, -0.187817797f, -0.943531513f, -0.885363996f, -0.334665865f, 0.322691143f, 65.9849625f, 88.9319611f, -39.3724022f},  // 33 Bip001_R_Finger2
    {-0.240339845f, 0.898420155f, -0.367530137f, -0.159030691f, -0.409956127f, -0.898134351f, -0.957573056f, -0.157408997f, 0.241405129f, 81.0177078f, 69.0668106f, -46.2364578f},  // 34 Bip001_R_Finger3
    {-0.0701405331f, 0.791465044f, -0.6071769f, -0.112583973f, -0.611067653f, -0.78353107f, -0.991163492f, 0.0134010697f, 0.131966785f, 94.4524841f, 45.5399284f, -46.7687836f},  // 35 Bip001_R_Finger4
    {-0.222589493f, 0.958299518f, 0.17921114f, -0.3468045f, 0.0939665809f, -0.933218658f, -0.911142647f, -0.269875914f, 0.311426401f, 74.6889267f, 85.9423218f, -25.5392952f},  // 36 Bip001_R_Finger11
    {-0.222589493f, 0.958299518f, 0.17921114f, -0.3468045f, 0.0939665809f, -0.933218658f, -0.911142647f, -0.269875914f, 0.311426401f, 71.9489899f, 85.9423218f, -25.5392952f},  // 37 Bip001_R_Finger12
    {-0.285059422f, 0.955574632f, -0.0749578327f, -0.289822966f, -0.160470858f, -0.943531513f, -0.913643181f, -0.2472381f, 0.322691113f, 70.5320892f, 82.4813843f, -39.3723984f},  // 38 Bip001_R_Finger21
    {-0.10497833f, 0.991645753f, -0.0749578401f, -0.314336836f, -0.104597479f, -0.943531573f, -0.943489373f, -0.0754884109f, 0.322691172f, 81.5155258f, 68.6970749f, -39.372406f},  // 39 Bip001_R_Finger22
    {-0.0125432499f, 0.92992723f, -0.367530137f, -0.254761487f, -0.35840115f, -0.898134351f, -0.966922641f, 0.0823668465f, 0.241405159f, 92.4634705f, 47.8412514f, -46.2364616f},  // 40 Bip001_R_Finger31
    {-0.0125432499f, 0.92992723f, -0.367530137f, -0.254761487f, -0.35840115f, -0.898134351f, -0.966922641f, 0.0823668465f, 0.241405159f, 89.792572f, 47.8412514f, -46.2364578f},  // 41 Bip001_R_Finger32
    {0.0824825913f, 0.790274143f, -0.60717684f, -0.227343783f, -0.578267753f, -0.78353107f, -0.970315099f, 0.202665538f, 0.131966785f, 98.6332245f, 27.1826286f, -46.7687759f},  // 42 Bip001_R_Finger41
    {0.0824825913f, 0.790274143f, -0.60717684f, -0.227343783f, -0.578267753f, -0.78353107f, -0.970315099f, 0.202665538f, 0.131966785f, 96.7463531f, 27.1826248f, -46.7687759f},  // 43 Bip001_R_Finger42
    {-0.178572863f, -0.0196391698f, -0.983730793f, -0.00745820021f, -0.999745131f, 0.0213127397f, -0.983898461f, 0.0111427698f, 0.178380832f, 5.25751019f, 8.56250477f, -41.1923981f},  // 44 Bip001_R_Foot
    {-0.690969527f, -0.100629397f, 0.715845704f, -0.205362648f, 0.976788402f, -0.0609149113f, -0.693099976f, -0.189098313f, -0.695596457f, 62.6352081f, 14.9604902f, 113.099602f},  // 45 Bip001_R_ForeTwist
    {-0.690969586f, -0.0480822809f, 0.721283257f, -0.205362678f, 0.969731569f, -0.132087395f, -0.693100095f, -0.239392966f, -0.679929137f, 50.9974213f, 23.1802349f, 111.705032f},  // 46 Bip001_R_ForeTwist1
    {-0.654481769f, 0.754675269f, -0.0460372195f, -0.157148004f, -0.195338979f, -0.968063772f, -0.739566445f, -0.626345336f, 0.246441424f, 46.3037987f, 107.643944f, -28.8662682f},  // 47 Bip001_R_Hand
    {-0.343274713f, 0.000213320003f, -0.939235032f, 0.03361772f, -0.999356389f, -0.0125136897f, -0.938633144f, -0.0358705707f, 0.343046576f, 85.1625977f, 7.06129265f, -41.164032f},  // 48 Bip001_R_Thigh
    {-0.0196391996f, 0.161913589f, -0.986609697f, -0.99974519f, 0.00781739037f, 0.0211835895f, 0.0111426497f, 0.986774027f, 0.161718786f, -5.0996356f, 4.20890045f, -41.62957f},  // 49 Bip001_R_Toe0
    {-0.707517266f, -0.0125267897f, 0.706585288f, -0.00713491021f, 0.99991858f, 0.0105828699f, -0.706660271f, 0.00244612992f, -0.707548976f, 83.5069504f, -5.8974762f, 113.890167f},  // 50 Bip001_R_UpperArm
    {0.0f, -1.39999997e-06f, 1.00000012f, -0.000796310022f, -0.999999762f, -1.39999997e-06f, 0.999999702f, -0.000796310022f, 0.0f, -103.624496f, 1.85716188f, 0.0106536997f},  // 51 Bip001_Spine
    {0.0f, -1.39999997e-06f, 1.00000012f, -0.000796310022f, -0.999999762f, -1.39999997e-06f, 0.999999702f, -0.000796310022f, 0.0f, -114.620644f, 1.86856151f, 0.0106537296f},  // 52 Bip001_Spine1
    {0.0f, -1.39999997e-06f, 1.00000012f, -0.000796310022f, -0.999999762f, -1.39999997e-06f, 0.999999702f, -0.000796310022f, 0.0f, -128.936768f, 1.88392985f, 0.0106537696f},  // 53 Bip001_Spine2
};

// ---- small math (column vectors; M3 m[row][col], its columns a frame's axes)

struct V {
    float x = 0, y = 0, z = 0;
};
inline V operator+(V a, V b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V operator-(V a, V b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V operator-(V a) { return {-a.x, -a.y, -a.z}; }
inline V operator*(V a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float dot(V a, V b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V cross(V a, V b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float len(V a) { return std::sqrt(dot(a, a)); }
inline V unit(V a) {
    const float l = len(a);
    return l > 1e-9f ? a * (1.0f / l) : V{0, 0, 0};
}
inline V vec(const float* p) { return {p[0], p[1], p[2]}; }
inline V perp(V a, V axis) { return a - axis * dot(a, axis); }  // axis unit
inline bool finite(V a) { return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z); }
inline void put(V a, float* o) { o[0] = a.x, o[1] = a.y, o[2] = a.z; }

struct M3 {
    float m[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
};
inline V mul(const M3& a, V v) {
    return {a.m[0][0] * v.x + a.m[0][1] * v.y + a.m[0][2] * v.z, a.m[1][0] * v.x + a.m[1][1] * v.y + a.m[1][2] * v.z,
            a.m[2][0] * v.x + a.m[2][1] * v.y + a.m[2][2] * v.z};
}
inline M3 mul(const M3& a, const M3& b) {
    M3 o;
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) o.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j];
    }
    return o;
}
inline M3 tr(const M3& a) {
    M3 o;
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) o.m[i][j] = a.m[j][i];
    }
    return o;
}
inline V col(const M3& a, int c) { return {a.m[0][c], a.m[1][c], a.m[2][c]}; }
inline M3 cols(V x, V y, V z) {
    M3 o;
    const V c[3] = {x, y, z};
    for (int j = 0; j < 3; j++) {
        o.m[0][j] = c[j].x;
        o.m[1][j] = c[j].y;
        o.m[2][j] = c[j].z;
    }
    return o;
}
// The right-handed frame with its X along `x` (unit) and its Z as near `z` as a right angle allows.
inline M3 basis(V x, V z) {
    V zz = unit(perp(z, x));
    if (len(zz) < 0.5f) zz = unit(perp(std::fabs(x.z) < 0.9f ? V{0, 0, 1} : V{1, 0, 0}, x));
    return cols(x, cross(zz, x), zz);
}
// A matrix's rotation (its columns made unit and at right angles), and its scale (the first column's length).
inline M3 orthonormal(const M3& a, float* scale = nullptr) {
    const V x0 = col(a, 0), y0 = col(a, 1);
    if (scale != nullptr) *scale = len(x0);
    const V x = unit(x0);
    const V y = unit(perp(y0, x));
    return cols(x, y, cross(x, y));
}
inline M3 axis_angle(V k, float a) {
    const float c = std::cos(a), s = std::sin(a), t = 1 - c;
    M3 r;
    r.m[0][0] = t * k.x * k.x + c, r.m[0][1] = t * k.x * k.y - s * k.z, r.m[0][2] = t * k.x * k.z + s * k.y;
    r.m[1][0] = t * k.x * k.y + s * k.z, r.m[1][1] = t * k.y * k.y + c, r.m[1][2] = t * k.y * k.z - s * k.x;
    r.m[2][0] = t * k.x * k.z - s * k.y, r.m[2][1] = t * k.y * k.z + s * k.x, r.m[2][2] = t * k.z * k.z + c;
    return r;
}

struct Q {
    float x = 0, y = 0, z = 0, w = 1;
};
inline M3 from_quat(Q q) {
    const float n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (n > 1e-12f) q = {q.x / n, q.y / n, q.z / n, q.w / n};
    M3 r;
    r.m[0][0] = 1 - 2 * (q.y * q.y + q.z * q.z), r.m[0][1] = 2 * (q.x * q.y - q.z * q.w),
    r.m[0][2] = 2 * (q.x * q.z + q.y * q.w);
    r.m[1][0] = 2 * (q.x * q.y + q.z * q.w), r.m[1][1] = 1 - 2 * (q.x * q.x + q.z * q.z),
    r.m[1][2] = 2 * (q.y * q.z - q.x * q.w);
    r.m[2][0] = 2 * (q.x * q.z - q.y * q.w), r.m[2][1] = 2 * (q.y * q.z + q.x * q.w),
    r.m[2][2] = 1 - 2 * (q.x * q.x + q.y * q.y);
    return r;
}
inline Q to_quat(const M3& r) {
    Q q;
    const float t = r.m[0][0] + r.m[1][1] + r.m[2][2];
    if (t > 0) {
        const float s = std::sqrt(t + 1) * 2;
        q = {(r.m[2][1] - r.m[1][2]) / s, (r.m[0][2] - r.m[2][0]) / s, (r.m[1][0] - r.m[0][1]) / s, 0.25f * s};
    } else if (r.m[0][0] > r.m[1][1] && r.m[0][0] > r.m[2][2]) {
        const float s = std::sqrt(1 + r.m[0][0] - r.m[1][1] - r.m[2][2]) * 2;
        q = {0.25f * s, (r.m[0][1] + r.m[1][0]) / s, (r.m[0][2] + r.m[2][0]) / s, (r.m[2][1] - r.m[1][2]) / s};
    } else if (r.m[1][1] > r.m[2][2]) {
        const float s = std::sqrt(1 + r.m[1][1] - r.m[0][0] - r.m[2][2]) * 2;
        q = {(r.m[0][1] + r.m[1][0]) / s, 0.25f * s, (r.m[1][2] + r.m[2][1]) / s, (r.m[0][2] - r.m[2][0]) / s};
    } else {
        const float s = std::sqrt(1 + r.m[2][2] - r.m[0][0] - r.m[1][1]) * 2;
        q = {(r.m[0][2] + r.m[2][0]) / s, (r.m[1][2] + r.m[2][1]) / s, 0.25f * s, (r.m[1][0] - r.m[0][1]) / s};
    }
    const float n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    return n > 1e-12f ? Q{q.x / n, q.y / n, q.z / n, q.w / n} : Q{};
}
inline Q slerp(Q a, Q b, float t) {
    float d = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (d < 0) {
        b = {-b.x, -b.y, -b.z, -b.w};
        d = -d;
    }
    float ka = 1 - t, kb = t;
    if (d < 0.9995f) {
        const float th = std::acos(std::min(1.0f, d)), s = std::sin(th);
        ka = std::sin((1 - t) * th) / s;
        kb = std::sin(t * th) / s;
    }
    Q q{ka * a.x + kb * b.x, ka * a.y + kb * b.y, ka * a.z + kb * b.z, ka * a.w + kb * b.w};
    const float n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    return n > 1e-12f ? Q{q.x / n, q.y / n, q.z / n, q.w / n} : a;
}
// The turn r taken a fraction t of the way.
inline M3 partial(const M3& r, float t) { return from_quat(slerp(Q{}, to_quat(r), t)); }
inline Q qmul(Q a, Q b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
inline Q qconj(Q a) { return {-a.x, -a.y, -a.z, a.w}; }
inline float qdot(Q a, Q b) { return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w; }
// r (unit) taken a fraction t of the way along its own path: the long way round when r.w < 0 (slerp would take the
// short one).
inline Q qpow(Q r, float t) {
    const float half = std::acos(std::clamp(r.w, -1.0f, 1.0f));  // 0 .. pi
    const float s = std::sin(half);
    if (s < 1e-6f) return Q{};  // no turn (or a whole one, its axis unknown: none)
    const float k = std::sin(t * half) / s;
    return {r.x * k, r.y * k, r.z * k, std::cos(t * half)};
}
// A joint's way from one pose's turn to another's, kept from frame to frame. A quaternion and its negative are the
// same turn; slerp takes the short way, and when the two poses come half a turn apart the short way flips to the
// other side in one frame, the joint (and all under it) with it: the 96-unit jump session 16's random test found.
// Here the turn between them keeps the sign nearest last frame's, so the way round only changes when the blend is
// all one pose (w 0 or 1), where the way does not matter.
struct Lift {
    bool on = false;
    Q rel;
};
inline M3 lifted(Lift& l, const M3& a, const M3& b, float w) {
    if (w <= 0 || w >= 1) {
        l.on = false;
        return w <= 0 ? a : b;
    }
    const Q qa = to_quat(a);
    Q rel = qmul(qconj(qa), to_quat(b));
    if ((l.on ? qdot(rel, l.rel) : rel.w) < 0) rel = {-rel.x, -rel.y, -rel.z, -rel.w};
    l.on = true;
    l.rel = rel;
    return from_quat(qmul(qa, qpow(rel, w)));
}
inline float angle_of(const M3& r) {
    const Q q = to_quat(r);
    return 2.0f * std::acos(std::min(1.0f, std::fabs(q.w)));
}
// The least turn taking the direction `a` to `b` (both unit).
inline M3 between(V a, V b) {
    const V k = cross(a, b);
    const float s = len(k), c = dot(a, b);
    if (s < 1e-6f) {
        if (c > 0) return M3{};
        V p = cross(a, V{1, 0, 0});
        if (len(p) < 0.1f) p = cross(a, V{0, 1, 0});
        return axis_angle(unit(p), kPi);
    }
    return axis_angle(k * (1.0f / s), std::atan2(s, c));
}
inline float wrap(float a) {
    while (a > kPi) a -= 2 * kPi;
    while (a < -kPi) a += 2 * kPi;
    return a;
}
// The signed angle from `a` to `b` about `up` (both at right angles to it).
inline float angle_about(V a, V b, V up) { return std::atan2(dot(up, cross(a, b)), dot(a, b)); }

// A rigid frame: world = r * local + p.
struct Fr {
    M3 r;
    V p;
};
inline Fr fmul(const Fr& a, const Fr& b) { return {mul(a.r, b.r), mul(a.r, b.p) + a.p}; }
inline Fr finv(const Fr& a) {
    const M3 t = tr(a.r);
    return {t, -mul(t, a.p)};
}
inline float smooth(float w) {
    w = std::clamp(w, 0.0f, 1.0f);
    return w * w * (3 - 2 * w);
}

// ---- the skeleton, ready to use (built once from the table)

struct Side {
    int clav = -1, upper = -1, fore = -1, ft = -1, ft1 = -1, hand = -1, thigh = -1, calf = -1, foot = -1, toe = -1;
    int finger[5][3] = {};
    M3 c_upper, c_fore, c_thigh, c_calf;  // the IK's frame (along the bone, Z the hinge's) to the joint's own
    M3 rel_ft, rel_ft1, rel_hand;         // ForeTwist, ForeTwist1 and Hand against Forearm (bind)
    V off_ft1;                            // ForeTwist1's place in Forearm's frame (bind, cm)
    float l_upper = 0, l_fore = 0, l_thigh = 0, l_calf = 0;
    V f_l, b_l;                           // the hand's own frame: the fingers' way and the back's (bind)
    float fsign[5] = {};                  // a finger curls toward the palm turning about its own Z this way
    float fbind[5][3] = {};               // each finger joint's curl in the bind past straight (radians)
    V thumb_axis{0, 0, 1};                // the thumb's root turns about this (its own frame) by thumb_flat
    float thumb_flat = 0;                 // at curl 0 to lie level with the palm; less as it curls, none in a fist
};

// Each finger joint's bend from straight to a fist (degrees; thumb, first, middle, ring, little; knuckle, middle, end),
// about the joint's own Z. His fingers are planar chains: Finger*1 and Finger*2 turn against the joint before about
// Z only in the bind (the skeleton report), so all three hinges of a finger are one axis. vr/overlay.cpp's kBend is
// this table (tools/test_ik.py checks the two agree).
constexpr float kCurlMax[5][3] = {{15, 25, 35}, {70, 95, 70}, {75, 95, 70}, {75, 95, 70}, {75, 90, 65}};

struct Rig {
    bool ready = false;
    bool ok = false;
    Fr bind[kJoints_n];   // absolute (model space, cm)
    Fr local[kJoints_n];  // against its parent
    int parent[kJoints_n] = {};
    int slot[kJoints_n] = {};
    int joint_of_slot[kSlots_n] = {};
    bool desc[kJoints_n][kJoints_n] = {};  // desc[a][b]: b is a or under it
    int root = -1, pelvis = -1, spine = -1, spine1 = -1, spine2 = -1, neck = -1, head = -1, head_nub = -1;
    Side side[2];  // 0 his left (L), 1 his right (R)
    V face_pelvis, face_spine2;  // the way he faces (model -Y) in those joints' own frames
    V up_pelvis;                 // and his own up (model +Z) in the pelvis's
};
Rig g_rig;

int joint(const char* name) {
    for (int j = 0; j < kJoints_n; j++) {
        if (std::strcmp(kJoints[j].name, name) == 0) return j;
    }
    return -1;
}

bool build_rig() {
    Rig& r = g_rig;
    r.ready = true;
    r.ok = false;
    for (int j = 0; j < kJoints_n; j++) {
        const JointRow& row = kJoints[j];
        if (row.parent >= j) return false;  // parents come first (relied on below)
        r.parent[j] = row.parent;
        r.slot[j] = row.slot;
        r.bind[j] = {from_quat(Q{row.quat[0], row.quat[1], row.quat[2], row.quat[3]}),
                     V{row.pos[0], row.pos[1], row.pos[2]}};
        r.local[j] = row.parent >= 0 ? fmul(finv(r.bind[row.parent]), r.bind[j]) : r.bind[j];
        if (row.slot >= 0 && row.slot < kSlots_n) r.joint_of_slot[row.slot] = j;
    }
    for (int a = 0; a < kJoints_n; a++) {
        for (int b = 0; b < kJoints_n; b++) {
            bool under = false;
            for (int t = b; t >= 0; t = r.parent[t]) {
                if (t == a) {
                    under = true;
                    break;
                }
            }
            r.desc[a][b] = under;
        }
    }
    r.root = joint("Bip001");
    r.pelvis = joint("Bip001_Pelvis");
    r.spine = joint("Bip001_Spine");
    r.spine1 = joint("Bip001_Spine1");
    r.spine2 = joint("Bip001_Spine2");
    r.neck = joint("Bip001_Neck");
    r.head = joint("Bip001_Head");
    r.head_nub = joint("Bip001_HeadNub");
    if (r.root < 0 || r.pelvis < 0 || r.spine < 0 || r.spine1 < 0 || r.spine2 < 0 || r.neck < 0 || r.head < 0 ||
        r.head_nub < 0) {
        return false;
    }
    const V model_face{0, -1, 0};
    r.face_pelvis = mul(tr(r.bind[r.pelvis].r), model_face);
    r.face_spine2 = mul(tr(r.bind[r.spine2].r), model_face);
    r.up_pelvis = mul(tr(r.bind[r.pelvis].r), V{0, 0, 1});
    for (int k = 0; k < 2; k++) {
        Side& s = r.side[k];
        const char c = k == 0 ? 'L' : 'R';
        char nm[40];
        const auto j = [&](const char* part) {
            std::snprintf(nm, sizeof nm, "Bip001_%c_%s", c, part);
            return joint(nm);
        };
        s.clav = j("Clavicle"), s.upper = j("UpperArm"), s.fore = j("Forearm"), s.ft = j("ForeTwist");
        s.ft1 = j("ForeTwist1"), s.hand = j("Hand"), s.thigh = j("Thigh"), s.calf = j("Calf"), s.foot = j("Foot");
        s.toe = j("Toe0");
        for (int f = 0; f < 5; f++) {
            char part[16];
            std::snprintf(part, sizeof part, "Finger%d", f);
            s.finger[f][0] = j(part);
            std::snprintf(part, sizeof part, "Finger%d1", f);
            s.finger[f][1] = j(part);
            std::snprintf(part, sizeof part, "Finger%d2", f);
            s.finger[f][2] = j(part);
            for (int i = 0; i < 3; i++) {
                if (s.finger[f][i] < 0) return false;
            }
        }
        if (s.clav < 0 || s.upper < 0 || s.fore < 0 || s.ft < 0 || s.ft1 < 0 || s.hand < 0 || s.thigh < 0 ||
            s.calf < 0 || s.foot < 0 || s.toe < 0) {
            return false;
        }
        const Fr* b = r.bind;
        const V S = b[s.upper].p, E = b[s.fore].p, W = b[s.hand].p;
        const V H = b[s.thigh].p, K = b[s.calf].p, F = b[s.foot].p;
        s.l_upper = len(E - S), s.l_fore = len(W - E), s.l_thigh = len(K - H), s.l_calf = len(F - K);
        const V ua = unit(E - S), ul = unit(K - H);
        const V na = unit(cross(ua, unit(W - E))), nl = unit(cross(ul, unit(F - K)));
        s.c_upper = mul(tr(basis(ua, -na)), b[s.upper].r);
        s.c_fore = mul(tr(basis(unit(W - E), -na)), b[s.fore].r);
        s.c_thigh = mul(tr(basis(ul, -nl)), b[s.thigh].r);
        s.c_calf = mul(tr(basis(unit(F - K), -nl)), b[s.calf].r);
        const M3 tf = tr(b[s.fore].r);
        s.rel_ft = mul(tf, b[s.ft].r);
        s.rel_ft1 = mul(tf, b[s.ft1].r);
        s.rel_hand = mul(tf, b[s.hand].r);
        s.off_ft1 = mul(tf, b[s.ft1].p - b[s.fore].p);
        // the hand: the fingers toward the middle finger's root; the back of the hand is the hand joint's -Y (the first
        // and middle fingers' hinges, their own Z, lie in the hand joint's XZ plane to 14 and 6 degrees: that plane is
        // the palm's, and the fingers curl toward +Y). (Session 16's first rewrite took the back as fingers x the
        // thumb's side: 24 degrees rolled from the palm, the thumb's root being below the palm.)
        const V fw = unit(b[s.finger[2][0]].p - W);
        const V back = unit(perp(-col(b[s.hand].r, 1), fw));
        const M3 th = tr(b[s.hand].r);
        s.f_l = mul(th, fw);
        s.b_l = unit(perp(mul(th, back), s.f_l));
        for (int f = 0; f < 5; f++) {
            const int j0 = s.finger[f][0];
            const V x0 = col(b[j0].r, 0), y0 = col(b[j0].r, 1), z0 = col(b[j0].r, 2);
            // the way a curl takes the finger: the fingers toward the palm (-back); the thumb across it, toward the
            // little finger's root. Turning about +Z takes X toward +Y.
            const V way = f == 0 ? unit(b[s.finger[4][0]].p - b[j0].p) : -back;
            s.fsign[f] = dot(y0, way) >= 0 ? 1.0f : -1.0f;
            // how far each joint is curled past straight in the bind: the first fingers' knuckle from the palm's plane
            // (the turn about Z that lays it there: X cos t + Y sin t square to the back), the thumb's knuckle none
            // (its bind is where it rests); the middle and end joints from the joint before
            if (f > 0) {
                const float yb = dot(y0, back);
                const float t = std::fabs(yb) > 1e-4f ? std::atan(-dot(x0, back) / yb) : 0.0f;
                s.fbind[f][0] = -s.fsign[f] * t;
            }
            for (int i = 1; i < 3; i++) {
                const V xp = col(b[s.finger[f][i - 1]].r, 0), xi = col(b[s.finger[f][i]].r, 0);
                s.fbind[f][i] = s.fsign[f] * std::atan2(dot(cross(xp, xi), z0), dot(xp, xi));
            }
        }
        // the thumb laid flat at curl 0: its bind hangs it below the palm (straightened, its tip 3.3 cm under the
        // palm's plane: a hand laid on a wall would stand off it on the thumb). The least turn of its root that lays the
        // straight thumb level with the palm, as the root's own axis; a curl takes it back to its bind's turn by a fist.
        {
            const int* t = s.finger[0];
            const int nub = t[2] + 1;
            const V z0 = col(b[t[0]].r, 2);
            V tip = b[t[0]].p;
            float cum = 0;
            for (int i = 0; i < 3; i++) {
                cum += -s.fsign[0] * s.fbind[0][i];
                const V next = i < 2 ? b[t[i + 1]].p
                                     : (nub < kJoints_n && r.parent[nub] == t[2] ? b[nub].p : b[t[2]].p * 2.0f - b[t[1]].p);
                tip = tip + mul(axis_angle(z0, cum), next - b[t[i]].p);
            }
            const V d = unit(tip - b[t[0]].p), level = unit(perp(d, back));
            const V axis = cross(d, level);
            if (len(axis) > 1e-5f && len(level) > 0.5f) {
                s.thumb_flat = std::atan2(len(axis), dot(d, level));
                s.thumb_axis = mul(tr(b[t[0]].r), unit(axis));
            }
        }
    }
    r.ok = true;
    return true;
}

// ---- the frame's state

Targets g_t;
Status g_status;
long g_frame = 0;
bool g_main = false;                    // his palette was posed this frame (g_src -> g_out)
float g_src[kMaxPalette * 16], g_out[kMaxPalette * 16];
// 0.6.2 the full-body shadow: the head slot as posed before it was collapsed for the eyes, and as collapsed
int g_head_slot = -1;
float g_head_posed[16], g_head_gone[16];
bool g_for_eyes = true;
// a draw the eyes do not see: the head slot collapsed for the eyes goes back to his posed head
void head_for_shadow(float* out, int count) {
    if (g_for_eyes || g_head_slot < 0 || g_head_slot >= count) return;
    float* b = out + g_head_slot * 16;
    if (std::memcmp(b, g_head_gone, 64) == 0) std::memcpy(b, g_head_posed, 64);
}
int g_src_count = 0;
struct Changed {
    float before[16], after[16];
};
Changed g_map[kMaxPalette];             // this frame's changed matrices, for his other draws
int g_map_n = 0;

// the eases (0..1 linear, used through smooth())
long g_last_frame = -100;
double g_last_time = 0;
float g_w_body = 0, g_w_leg = 0, g_w_arm[2] = {0, 0};
float g_w_air = 0, g_w_wall = 0;        // 0.6.1: in the air or a swing; on a wall
float g_yaw = 0, g_twist = 0;           // radians, eased
float g_yaw_v = 0, g_twist_v = 0;       // their speeds (radians a second)
float g_own = 0, g_own_v = 0;           // 0.6.1: on a wall, the spine's twist about his own long axis, and its speed
V g_heading;                            // 0.6.1: the way he faced last (level, unit), kept while he is upside down
V g_upright_about;                      // 0.6.2: the last axis his trunk was turned upright about (in the air)
V g_lean;                               // the player's lean as followed (game units): g_lean_t + g_lean_e
V g_lean_t, g_lean_e, g_lean_v;         // the lean asked last frame; what he is off it (a jump's rest) and its speed
int g_lean_src = -1;                    // where the lean came from last frame (-1 none yet; 0 none, 1 lean, 2 neck)
float g_tau[2] = {0, 0};                // his forearms' twist (radians, followed past a half turn; his left, right)
bool g_tau_on[2] = {false, false};      // (and g_elbow's: both kept while his arm follows a hand)
V g_elbow[2];                           // the way his elbows bent last frame (square to shoulder -> wrist)
constexpr float kSwivelSpeed = 9.5f;    // radians a second: the most an elbow swings round, or a forearm twists
V g_reach[2];                           // the way from shoulder to wrist last frame (kept with g_elbow)
constexpr float kReachTurn = 20.0f;     // radians a second: the most that way turns (a hand at 3 m/s 15 cm out)
constexpr float kFoldLeast = 0.24f;     // the wrist kept this share of the arm's reach from the shoulder at least
// 0.6.1: his arm made as long as the player's. His shoulder to wrist is 44 cm; a grown man's is a third of his height
// (0.332: 55 to 62 cm), so the wrist stopped 8 to 16 cm short of a hand held out (0.6.0's log). The upper arm and the
// forearm are stretched along their own bones (the suit's web pattern with them; their thickness, the hand and the
// shoulder stay his) by g_reach_k of the whole, the upper arm the larger part: his is the short one (20.8 against 23.3;
// a man's is the longer), and the forearm is the one in view. g_reach_k is the player's own reach as seen: each time a
// hand is further out than his arm goes, the arm is that long at once (so the wrist is on the controller) and the rest
// comes on over a third of a second, kept for the run but for a slow ebb back toward kStretchFirst while the hands
// stay within it (kReachEbb: a reach learned from a few wild readings is forgotten within minutes; a player who reaches
// out now and then keeps his). A hand past even kStretchMost (his shoulder not the player's: a wall, a leap) stops at
// kStraight of the reach, the elbow still bent: straightening it in the last 2% would swing the elbow 6 cm in a frame.
constexpr float kStretchFirst = 1.25f;  // 55 cm, before the player's reach is seen (and the least)
constexpr float kStretchMost = 1.45f;   // 64 cm: no one's arm is longer by much
constexpr float kStraight = 0.98f;      // a hand at the arm's full reach: the elbow still bent 23 degrees, never locked
constexpr float kReachEbb = 120.0f;     // seconds (each arm's frames; both arms ebbing: about a minute)
constexpr float kUpperShare = 1.25f;    // the upper arm's part of the stretch (the forearm the rest: 0.78)
// How much the elbow goes behind the hand, against the rule (down, out and back). Over 6000 natural arm poses of players
// 1.6 to 1.9 m tall this bends his wrist as theirs (9 of 10 under 37 degrees; 52 without it, the worst 78) and puts his
// elbow nearest theirs (7.5 cm off in the middle).
constexpr float kHandPull = 1.2f;
float g_reach_k = kStretchFirst;
bool g_reach_ok = false;                // his shoulders are where the player's are this frame: the reach may be learned
constexpr int kLayers = 4;              // the blends: the whole body, the legs, his left arm, his right arm
Lift g_lift[kLayers][kJoints_n];
double g_clock_override = -1;           // the PC tests: the time to use instead of the clock
struct Held {                           // a hand's last target, kept against the head while it eases out
    bool had = false;
    V wrist_rel, fingers, back;
    float curl[5] = {};
};
Held g_held[2];

// the limbs for SpaceWarp
constexpr int kLimbs = 12;
float g_limb_a[kLimbs][3], g_limb_b[kLimbs][3], g_limb_r[kLimbs];
int g_limb_n = 0;
long g_limb_frame = -1;

// the read-only check against his engine nodes, once a model
unsigned g_checked_model = 0;
long g_check_next = 0;
bool g_check_told_none = false;

// why no draw was his (for the log while he is not found)
long g_look_draws = 0, g_look_since = -1;
float g_look_best_head = 1e30f;
const char* g_look_why = "no skinned draw with 54 bones";

// Every ease back to the game's pose (a new context, or a frame with no body posed before this one).
void clear_eases() {
    g_w_body = g_w_leg = g_w_air = g_w_wall = 0;
    g_upright_about = V{};
    g_w_arm[0] = g_w_arm[1] = 0;
    g_yaw = g_twist = g_own = 0;
    g_yaw_v = g_twist_v = g_own_v = 0;
    g_heading = V{};
    g_lean = g_lean_t = g_lean_e = g_lean_v = V{};
    g_lean_src = -1;
    g_held[0] = g_held[1] = Held{};
    g_tau_on[0] = g_tau_on[1] = false;
    for (auto& layer : g_lift) {
        for (Lift& l : layer) l.on = false;
    }
}

double seconds() {
    if (g_clock_override >= 0) return g_clock_override;
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
float scale() { return std::max(1.0f, g_t.scale); }
V up_dir() {
    const V u = unit(vec(g_t.up));
    return len(u) > 0.5f ? u : V{0, 0, 1};
}

// Each joint's frame as the game's palette puts it (slotted joints: palette * bind; the others from their parent).
// `sc` the scale the game draws him at.
void game_frames(const float* bones, Fr* G, float& sc) {
    const Rig& r = g_rig;
    sc = 1;
    for (int j = 0; j < kJoints_n; j++) {
        const int s = r.slot[j];
        if (s < 0) continue;
        const float* P = bones + s * 16;
        M3 p3;
        for (int i = 0; i < 3; i++) {
            for (int c = 0; c < 3; c++) p3.m[i][c] = P[c * 4 + i];
        }
        const V pt{P[12], P[13], P[14]};
        float js = 1;
        G[j].r = orthonormal(mul(p3, r.bind[j].r), &js);
        G[j].p = mul(p3, r.bind[j].p) + pt;
        if (j == r.pelvis) sc = js;
    }
    // the joints with no slot: the root from the pelvis, Forearm from ForeTwist (its sibling at the elbow, along the
    // same bone: the forearm's frame bent with the elbow, the twist left out), the rest from their parents
    for (int j = 0; j < kJoints_n; j++) {
        if (r.slot[j] >= 0) continue;
        if (j == r.root) {
            Fr l = r.local[r.pelvis];
            l.p = l.p * sc;
            G[j] = fmul(G[r.pelvis], finv(l));
        } else if (j == r.side[0].fore || j == r.side[1].fore) {
            const Side& s = r.side[j == r.side[0].fore ? 0 : 1];
            const M3 r0 = mul(G[s.ft].r, tr(s.rel_ft));
            const V to = unit(G[s.hand].p - G[s.ft].p);
            G[j] = {len(to) > 0.5f ? mul(between(col(r0, 0), to), r0) : r0, G[s.ft].p};  // its X at the hand
        } else if (r.parent[j] >= 0) {
            Fr l = r.local[j];
            l.p = l.p * sc;
            G[j] = fmul(G[r.parent[j]], l);
        }
    }
}

// Two poses of the joints under `root` (B's turns and places against A's) blended `w` of the way into `out`: the
// root's place blended, every joint's turn (each the same way round as last frame: `layer`'s Lift), and the others
// placed from their parents (their offsets blended), so a bone keeps its length all the way.
void fk_blend(const Fr* A, const Fr* B, float w, int root, Fr* out, int layer) {
    const Rig& r = g_rig;
    Lift* lift = g_lift[layer];
    for (int j = 0; j < kJoints_n; j++) {
        if (!r.desc[root][j]) continue;
        if (w <= 0 || w >= 1) {
            lift[j].on = false;
            out[j] = w <= 0 ? A[j] : B[j];
            continue;
        }
        out[j].r = lifted(lift[j], A[j].r, B[j].r, w);
        if (j == root) {
            out[j].p = A[j].p + (B[j].p - A[j].p) * w;
            continue;
        }
        const int p = r.parent[j];
        const V oa = mul(tr(A[p].r), A[j].p - A[p].p), ob = mul(tr(B[p].r), B[j].p - B[p].p);
        out[j].p = out[p].p + mul(out[p].r, oa + (ob - oa) * w);
    }
}

// Is this palette his? His head slot at his head node, his bones as long as the table's.
bool his_palette(const Fr* G, float sc, float& head_off, const char*& why) {
    const Rig& r = g_rig;
    head_off = len(G[r.head].p - vec(g_t.head));
    if (!(sc > 0.3f && sc < 3.0f) || !std::isfinite(head_off)) return (why = "a palette not at his scale"), false;
    if (head_off > 0.4f * scale()) return (why = "the head slot is not at his head node"), false;
    for (const Side& s : r.side) {
        const int pair[4][2] = {{s.upper, s.ft}, {s.ft, s.hand}, {s.thigh, s.calf}, {s.calf, s.foot}};
        const float want[4] = {s.l_upper, s.l_fore, s.l_thigh, s.l_calf};
        for (int i = 0; i < 4; i++) {
            const float l = len(G[pair[i][1]].p - G[pair[i][0]].p), w = want[i] * sc;
            if (!(std::fabs(l - w) < 0.05f * w + 0.5f)) return (why = "its bones are not his lengths"), false;
        }
    }
    return true;
}

// Once a model: the palette against his engine nodes (node+0x10 * inverse bind), read-only, logged.
void check_palette(const float* bones) {
    if (g_frame < g_check_next) return;
    g_check_next = g_frame + 72;
    static const char* names[kSlots_n];
    for (int s = 0; s < kSlots_n; s++) names[s] = kJoints[g_rig.joint_of_slot[s]].name;
    static float m[kSlots_n][16];
    bool ok[kSlots_n];
    unsigned model = 0;
    const int n = tvr::player_joint_matrices(names, kSlots_n, m, ok, &model);
    if (n == 0) {
        if (!g_check_told_none) {
            g_check_told_none = true;
            LOGW("ik: his skeleton's nodes could not be read: the palette's check waits");
        }
        return;
    }
    if (model == g_checked_model) return;
    g_checked_model = model;
    int match = 0, worst = -1;
    float worst_r = 0, worst_t = 0;
    for (int s = 0; s < kSlots_n; s++) {
        if (!ok[s]) continue;
        const float* N = m[s];
        const float* IB = kInverseBind[s];
        const float* P = bones + s * 16;
        // (node * inverse_bind), column by column: node's 3x3 times IB's column, plus node's translation for the last
        float er = 0, et = 0;
        for (int c = 0; c < 4; c++) {
            for (int i = 0; i < 3; i++) {
                float v = 0;
                for (int k = 0; k < 3; k++) v += N[k * 4 + i] * IB[c * 3 + k];
                if (c == 3) v += N[12 + i];
                const float d = std::fabs(v - P[c * 4 + i]);
                if (c == 3) et = std::max(et, d);
                else er = std::max(er, d);
            }
        }
        if (er < 0.01f && et < 0.5f) match++;
        if (worst < 0 || er + et * 0.01f > worst_r + worst_t * 0.01f) {
            worst = s;
            worst_r = er;
            worst_t = et;
        }
    }
    LOGI("ik: his palette checked against his skeleton's nodes (node+0x10 * inverse bind, read-only): %d of %d slots "
         "match; %d nodes read; the worst slot %d (%s): %.4f in turn, %.2f units",
         match, kSlots_n, n, worst, worst >= 0 ? names[worst] : "-", worst_r, worst_t);
}

// Every joint under `root` (but not under `skip_a` or `skip_b`) turned by `R` about `c`.
void turn(Fr* N, int root, const M3& R, V c, int skip_a = -1, int skip_b = -1) {
    for (int k = 0; k < kJoints_n; k++) {
        if (!g_rig.desc[root][k]) continue;
        if ((skip_a >= 0 && g_rig.desc[skip_a][k]) || (skip_b >= 0 && g_rig.desc[skip_b][k])) continue;
        N[k].r = mul(R, N[k].r);
        N[k].p = c + mul(R, N[k].p - c);
    }
}
void shift(Fr* N, int root, V d) {
    for (int k = 0; k < kJoints_n; k++) {
        if (g_rig.desc[root][k]) N[k].p = N[k].p + d;
    }
}

// The way a joint faces, level (zero when he lies or hangs).
V facing(const Fr& f, V local, V up) {
    const V w = perp(mul(f.r, local), up);
    return len(w) > 0.4f ? unit(w) : V{};
}

// 0.6.1: the way he is headed (level, unit): the front of a joint with its own up taken back to the world's by the
// least turn, so a flip or a dive, which only pitch or roll him, leave it as it was (the front alone points backwards
// half way through a flip). False near upside down, where no turn back is the least one.
bool heading(const Fr& f, V face_local, V up_local, V up, V& out) {
    const V own = unit(mul(f.r, up_local)), front = mul(f.r, face_local);
    if (dot(own, up) < -0.85f) return false;
    const V w = perp(mul(between(own, up), front), up);
    if (len(w) < 0.4f) return false;
    out = unit(w);
    return true;
}

// The way from `a` toward `target` (unit), and the way square to it the middle joint bends toward from `pole`.
inline V reach_way(V a, V target) {
    const V d = target - a;
    return len(d) > 1e-4f ? unit(d) : V{0, 0, -1};
}
inline V bend_way(V pole, V u) {
    V pp = unit(perp(pole, u));
    if (len(pp) < 0.5f) pp = unit(perp(std::fabs(u.z) < 0.9f ? V{0, 0, 1} : V{1, 0, 0}, u));
    return pp;
}

// Two bones from `a` (lengths l1, l2) toward `target`, the middle joint toward `pp` (unit, square to the way to the
// target: bend_way's): the middle joint and the end. `soft` (a share of the reach): over that last part of the reach
// the end comes on toward full reach as 1 - e^-x (never quite straight), so the middle joint moves at most about 1.5
// times as fast as the target near full reach instead of without bound (the square root of the shortfall: an elbow
// dropping 9 units in a frame as a fast hand came back in reach). 0: exact (the legs, planted on the game's feet).
void two_bone(V a, float l1, float l2, V target, V pp, float soft, V& mid, V& end, V& hinge) {
    V d = target - a;
    float dist = len(d);
    const V u = dist > 1e-4f ? d * (1.0f / dist) : V{0, 0, -1};
    if (soft > 0) {
        const float s = soft * (l1 + l2), da = l1 + l2 - s;
        if (dist > da) dist = da + s * (1.0f - std::exp(-(dist - da) / s));
    }
    dist = std::clamp(dist, std::fabs(l1 - l2) + 0.01f * (l1 + l2), 0.9999f * (l1 + l2));
    pp = unit(perp(pp, u));
    if (len(pp) < 0.5f) pp = bend_way(V{0, 0, 1}, u);
    const float x = (l1 * l1 - l2 * l2 + dist * dist) / (2 * dist);
    const float h = std::sqrt(std::max(0.0f, l1 * l1 - x * x));
    mid = a + u * x + pp * h;
    end = a + u * dist;
    hinge = unit(cross(pp, u));  // the turn from the first bone to the second is about this
}

// A hand's target this frame (the player's, or the last one kept against his head while it eases out).
bool hand_target(int h, Hand& out) {
    Held& k = g_held[h];
    const V head = vec(g_t.head);
    if (g_t.hand[h].valid) {
        out = g_t.hand[h];
        k.had = true;
        k.wrist_rel = vec(out.wrist) - head;
        k.fingers = vec(out.fingers);
        k.back = vec(out.back);
        std::copy(out.curl, out.curl + 5, k.curl);
        return true;
    }
    if (!k.had) return false;
    out = Hand{};
    put(head + k.wrist_rel, out.wrist);
    put(k.fingers, out.fingers);
    put(k.back, out.back);
    std::copy(k.curl, k.curl + 5, out.curl);
    out.valid = true;
    return true;
}

// How his chest stands for his elbows' way: up, the way it faces, and those of his own body on a wall (`wall` 0..1 of
// the way there).
struct Chest {
    V up, face, own_up, own_face;
    float wall = 0;
};

// His arm `side` (0 his left) to the hand `hd`: clavicle, upper arm, Forearm, ForeTwist, ForeTwist1, hand, fingers.
void solve_arm(Fr* N, const Fr* G, float sc, float dt, int side, const Hand& hd, const Chest& ch) {
    const Side& s = g_rig.side[side];
    const V tw = vec(hd.wrist);
    if (!finite(tw)) return;
    const float g1 = len(G[s.ft].p - G[s.upper].p), g2 = len(G[s.hand].p - G[s.ft].p);
    const float game_reach = g1 + g2;
    if (!(g1 > 1e-3f && g2 > 1e-3f)) return;
    const float reach_seen = game_reach * g_reach_k;
    // the clavicle toward a far hand (up to 20 degrees). Faded out as the hand comes round behind it (from 100 to 145
    // degrees off the clavicle's way): the least turn's axis flips there, and with it the shoulder, in a frame.
    {
        const V c = N[s.clav].p, sh = N[s.upper].p;
        const float far = std::clamp((len(tw - sh) / reach_seen - 0.6f) / 0.4f, 0.0f, 1.0f);
        const V a = unit(sh - c), b = unit(tw - c);
        if (far > 0 && len(a) > 0.5f && len(b) > 0.5f) {
            const float round = smooth((dot(a, b) + 0.82f) / (0.82f - 0.17f));
            const M3 R = between(a, b);
            const float ang = angle_of(R);
            const float want = std::min(0.3f * ang, 20.0f * kDeg) * far * round;
            if (ang > 1e-4f && want > 1e-5f) turn(N, s.clav, partial(R, want / ang), c);
        }
    }
    const V sh = N[s.upper].p;
    // the arm as long as the player's: what this hand needs, if it is more than the reach seen so far
    const float need = len(tw - sh) / (kStraight * game_reach);
    if (g_reach_ok && hd.valid && std::isfinite(need)) {
        if (need > g_reach_k && need < kStretchMost + 0.15f) {
            g_reach_k += (std::min(need, kStretchMost) - g_reach_k) * (1.0f - std::exp(-3.0f * dt));
        } else if (need < g_reach_k) {
            g_reach_k += (kStretchFirst - g_reach_k) * (1.0f - std::exp(-dt / kReachEbb));
        }
        g_reach_k = std::clamp(g_reach_k, kStretchFirst, kStretchMost);
    }
    const float stretch = std::clamp(std::max(g_reach_k, need), 1.0f, kStretchMost);
    const float l1 = g1 * (1.0f + (stretch - 1.0f) * kUpperShare);
    const float l2 = game_reach * stretch - l1;
    const float reach = l1 + l2;
    // the elbow down, out and back. Any one rule for the elbow's way flips it round where the hand lies along the
    // rule's own way (here: a hand hanging down, out and back), so the way it bent last frame is carried on (square to
    // the new shoulder-wrist line) and swung toward the rule's at kSwivelSpeed at most: it never jumps.
    // On a wall down, out and back are his own body's: he lies along it.
    const auto hang = [&](V u, V f) {
        const V left = unit(cross(u, f));
        return -u + (side == 0 ? left : -left) * 0.6f - f * 0.3f;
    };
    V pole = hang(ch.up, ch.face);
    if (ch.wall > 0) pole = pole * (1.0f - ch.wall) + hang(ch.own_up, ch.own_face) * ch.wall;
    // 0.6.1: the player's own elbow is behind his hand: a straight wrist has the forearm on the fingers' line
    {
        const V f = unit(vec(hd.fingers));
        if (finite(f)) pole = pole - f * kHandPull;
    }
    // the way from the shoulder to the wrist: turned at most kReachTurn a second from last frame's (a hand passing
    // through his shoulder turns it half round in a frame, and the whole arm with it), the wrist kept kFoldLeast of
    // the reach out (no arm folds tighter)
    V u = reach_way(sh, tw);
    if (g_tau_on[side] && len(g_reach[side]) > 0.5f) {
        const V last = g_reach[side];
        const float most = kReachTurn * std::max(dt, 1e-3f);
        const float ang = std::acos(std::clamp(dot(last, u), -1.0f, 1.0f));
        if (ang > most) {
            V k = cross(last, u);
            if (len(k) < 1e-6f) k = cross(last, g_elbow[side]);  // straight back: about the elbow's hinge
            if (len(k) > 1e-6f) u = unit(mul(axis_angle(unit(k), most), last));
        }
    }
    g_reach[side] = u;
    const V tw_arm = sh + u * std::clamp(len(tw - sh), kFoldLeast * reach, kStraight * reach);
    const V rule = perp(unit(pole), u);
    V pp = bend_way(pole, u);
    if (g_tau_on[side]) {
        const V last = unit(perp(g_elbow[side], u));
        if (len(last) > 0.5f) {
            pp = last;
            if (len(rule) > 1e-3f) {
                const float most = kSwivelSpeed * std::max(dt, 1e-3f);
                pp = mul(axis_angle(u, std::clamp(angle_about(last, unit(rule), u), -most, most)), last);
            }
        }
    }
    g_elbow[side] = pp;
    V E, W, hinge;
    two_bone(sh, l1, l2, tw_arm, pp, 0.0f, E, W, hinge);  // (past the longest arm's reach: kept at kStraight, above)
    const M3 ru = mul(basis(unit(E - sh), -hinge), s.c_upper);
    const M3 rf = mul(basis(unit(W - E), -hinge), s.c_fore);
    // the hand turned as the controller (kept as his arm carried it when the directions say nothing)
    M3 rh = N[s.hand].r;
    {
        const V f = unit(vec(hd.fingers));
        const V b = unit(perp(vec(hd.back), f));
        if (len(f) > 0.5f && len(b) > 0.5f && finite(f) && finite(b)) {
            rh = mul(cols(f, b, cross(f, b)), tr(cols(s.f_l, s.b_l, cross(s.f_l, s.b_l))));
        }
    }
    // the forearm's twist: the hand's turn about the forearm against the bind's, a third on ForeTwist (at the elbow), two
    // thirds on ForeTwist1 (half way to the wrist), so the skin turns by equal steps from the upper arm to the hand
    // (0.6.1: it was a quarter and three quarters, half of it in one step mid forearm). Followed past half a turn (so it never jumps from
    // one side to the other) at kSwivelSpeed at most (the read-out jumps where the wrist is bent half a turn), drawn
    // up to 150 degrees either way.
    const Q q = to_quat(mul(mul(tr(rf), rh), tr(s.rel_hand)));
    const float raw = wrap(2.0f * std::atan2(q.x, q.w));
    if (g_tau_on[side]) {
        const float most = kSwivelSpeed * std::max(dt, 1e-3f);
        g_tau[side] += std::clamp(wrap(raw - g_tau[side]), -most, most);
    } else {
        g_tau[side] = raw;
    }
    if (!std::isfinite(g_tau[side])) g_tau[side] = 0;
    g_tau[side] = std::clamp(g_tau[side], -4 * kPi, 4 * kPi);
    g_tau_on[side] = true;
    const float tau = std::clamp(g_tau[side], -150.0f * kDeg, 150.0f * kDeg);
    const V xa{1, 0, 0};
    N[s.upper] = {ru, sh};
    N[s.fore] = {rf, E};
    N[s.ft] = {mul(mul(rf, axis_angle(xa, tau * (1.0f / 3.0f))), s.rel_ft), E};
    N[s.ft1] = {mul(mul(rf, axis_angle(xa, tau * (2.0f / 3.0f))), s.rel_ft1),
                E + mul(rf, s.off_ft1 * (s.l_fore > 0 ? l2 / s.l_fore : sc))};
    N[s.hand] = {rh, W};
    // the fingers: each joint turned about its own Z from the bind to straight (fbind), then curled as the player's
    // finger (0 straight .. 1 a fist; down to kCurlLeast bent back); the thumb's root first turned level with the palm
    // (all of thumb_flat open, none in a fist)
    for (int f = 0; f < 5; f++) {
        const float c = std::isfinite(hd.curl[f]) ? std::clamp(hd.curl[f], kCurlLeast, 1.0f) : 0.0f;
        int parent = s.hand;
        for (int i = 0; i < 3; i++) {
            const int j = s.finger[f][i];
            Fr l = g_rig.local[j];
            l.p = l.p * sc;
            N[j] = fmul(N[parent], l);
            if (f == 0 && i == 0) N[j].r = mul(N[j].r, axis_angle(s.thumb_axis, (1 - std::max(c, 0.0f)) * s.thumb_flat));
            N[j].r = mul(N[j].r, axis_angle(V{0, 0, 1}, s.fsign[f] * (c * kCurlMax[f][i] * kDeg - s.fbind[f][i])));
            parent = j;
        }
    }
}

// His leg `side` from where the hip is now to the game's own foot (Y: the game's frames as turned). The knee's hinge
// is the game's own thigh's (its frame's Z through the bind's correction), so a straight leg keeps its roll and the
// game's leg comes back exactly when the hip has not moved.
void solve_leg(Fr* N, const Fr* Y, int side) {
    const Side& s = g_rig.side[side];
    const V hip = N[s.thigh].p;
    const float l1 = len(Y[s.calf].p - Y[s.thigh].p), l2 = len(Y[s.foot].p - Y[s.calf].p);
    if (!(l1 > 1e-3f && l2 > 1e-3f)) return;
    const V hinge_game = -col(mul(Y[s.thigh].r, tr(s.c_thigh)), 2);
    const V u = unit(Y[s.foot].p - hip);
    V K, F, hinge;
    const V pole = cross(u, hinge_game);  // square to the hip-foot line: never along it
    two_bone(hip, l1, l2, Y[s.foot].p, bend_way(pole, u), 0.0f, K, F, hinge);
    N[s.thigh] = {mul(basis(unit(K - hip), -hinge), s.c_thigh), hip};
    N[s.calf] = {mul(basis(unit(F - K), -hinge), s.c_calf), K};
    const Fr toe_rel = fmul(finv(Y[s.foot]), Y[s.toe]);
    N[s.foot] = {Y[s.foot].r, F};
    N[s.toe] = fmul(N[s.foot], toe_rel);
}

// The pelvis's move `d` (world), taken back down as far as the legs need to reach the game's own feet (Y) from where
// the hips then are (the knees bend; the feet stay).
V pelvis_move(const Fr* N, const Fr* Y, V d, V up) {
    float drop = 0;
    for (const Side& s : g_rig.side) {
        const float reach = 0.9995f * (len(Y[s.calf].p - Y[s.thigh].p) + len(Y[s.foot].p - Y[s.calf].p));
        const V v = N[s.thigh].p + d - Y[s.foot].p;
        const float vv = dot(v, up), vh2 = dot(perp(v, up), perp(v, up));
        if (vh2 < reach * reach && vv > 0) drop = std::max(drop, vv - std::sqrt(reach * reach - vh2));
    }
    return d - up * drop;
}

// The spine bent (Spine, Spine1 and Spine2 a third each, about their own places; the thighs, which hang from Spine,
// kept) so that his head is toward `target` as seen from Spine: 35 degrees at most in all.
void bend_spine(Fr* N, V target) {
    const Rig& r = g_rig;
    const int thl = r.side[0].thigh, thr = r.side[1].thigh;
    float used = 0;
    const float most = 35.0f * kDeg;
    for (int it = 0; it < 3; it++) {
        const V a = N[r.head].p - N[r.spine].p, b = target - N[r.spine].p;
        if (len(a) < 1 || len(b) < 1) break;
        M3 R = between(unit(a), unit(b));
        float ang = angle_of(R);
        if (ang < 1e-4f) break;
        if (used + ang > most) {
            if (most - used < 1e-4f) break;
            R = partial(R, (most - used) / ang);
            ang = most - used;
        }
        used += ang;
        const M3 third = partial(R, 1.0f / 3.0f);
        const int sp[3] = {r.spine, r.spine1, r.spine2};
        for (int k : sp) turn(N, k, third, N[k].p, thl, thr);
    }
}

// The whole body for this frame (G the game's frames): the final frames in F.
void solve_body(const Fr* G, float sc, float dt, Fr* F) {
    const Rig& r = g_rig;
    const V up = up_dir();
    const V H = G[r.head].p;
    const bool follow = g_t.body_follow;
    // ---- the eases (with body_follow off everything eases back to the game's)
    const int state = g_t.body_state;
    const auto ramp = [&](float& w, bool on) { w = on ? std::min(1.0f, w + dt / kEase) : std::max(0.0f, w - dt / kEase); };
    ramp(g_w_body, follow);
    const bool air = state == 2 || state == 4, wall = state == 3;
    ramp(g_w_leg, follow && (state == 0 || state == 1));
    ramp(g_w_air, follow && air);
    ramp(g_w_wall, follow && wall);
    Hand hands[2];
    bool have[2];
    for (int h = 0; h < 2; h++) {
        const bool valid = follow && g_t.hand[h].valid;
        ramp(g_w_arm[h], valid);
        have[h] = hand_target(h, hands[h]);
        if (g_w_arm[h] <= 0 && !valid) g_held[h].had = false;
    }
    // the turn toward the player's chest: standing all of it; running the last 50 degrees as the spine's twist; in the
    // air or a swing part of it (0.6 of the way, 70 degrees at most) with the spine's twist for up to 40 more, so his
    // arms do not cross his chest while his legs still follow the game's flight; on a wall none of it (below)
    {
        V h;
        if (heading(G[r.pelvis], r.face_pelvis, r.up_pelvis, up, h)) g_heading = h;
    }
    const V face_game = unit(perp(g_heading, up));
    const V view = unit(perp(vec(g_t.forward), up));
    const bool known = follow && len(face_game) > 0.5f && len(view) > 0.5f;
    // a view nearly behind him: the turn stays on the side it is on (never swung across and back)
    const auto same_side = [](float d, float has) {
        if (std::fabs(d) > 150.0f * kDeg && std::fabs(has) > 1e-3f && d * has < 0) return std::copysign(kPi, has);
        return d;
    };
    float yaw_t = 0, twist_t = 0;
    if (known) {
        const float delta = angle_about(face_game, view, up);
        if (state == 0) {
            yaw_t = delta;
        } else if (state == 1) {
            twist_t = std::clamp(same_side(delta, g_twist), -50.0f * kDeg, 50.0f * kDeg);
        } else if (air) {
            const float d = same_side(delta, g_yaw + g_twist);
            yaw_t = std::clamp(0.6f * d, -70.0f * kDeg, 70.0f * kDeg);
            twist_t = std::clamp(d - yaw_t, -40.0f * kDeg, 40.0f * kDeg);
        }
    }
    // on a wall his own up is his body's (he lies along the wall, out of it or hangs): the whole of him stays as the
    // game has him, and his chest turns toward the player's about his own long axis, 50 degrees at most (less as the
    // view comes to lie along that axis, where there is no such turn)
    float own_t = 0;
    if (follow && wall && len(view) > 0.5f) {
        const V axis = unit(G[r.neck].p - G[r.pelvis].p);
        const V front = unit(perp(mul(G[r.spine2].r, r.face_spine2), axis)), v = perp(view, axis);
        if (len(axis) > 0.5f && len(front) > 0.5f && len(v) > 0.3f) {
            own_t = std::clamp(same_side(angle_about(front, unit(v), axis), g_own), -50.0f * kDeg, 50.0f * kDeg) *
                    smooth((len(v) - 0.3f) / 0.4f);
        }
    }
    // a critically damped spring (solved exactly: steady at any frame time), settled in about 0.15 s, its speed never
    // jumping; the yaw the short way round from where it is (so a view behind him never swings him back and forth)
    constexpr float kW = 25.0f;
    const float e = std::exp(-kW * dt);
    const auto follow_angle = [&](float& a, float& v, float target) {
        const float x0 = wrap(a - target);
        const float x = (x0 + (v + kW * x0) * dt) * e;
        v = (v - kW * (v + kW * x0) * dt) * e;
        a = wrap(target + x);
    };
    follow_angle(g_yaw, g_yaw_v, yaw_t);
    follow_angle(g_twist, g_twist_v, twist_t);
    follow_angle(g_own, g_own_v, own_t);
    // the player's lean: followed exactly while it moves as a neck does (his head stays under the view), its jumps
    // eased (a recentre that zeroes it, the lean coming or going, a move faster than 3 m/s): he stays where he was
    // and comes on to it on the same spring
    V lean_t;
    int src = 0;
    if (follow) {
        if (g_t.lean_valid) lean_t = vec(g_t.lean), src = 1;
        else if (g_t.neck_valid) lean_t = vec(g_t.neck) - vec(g_t.head) - view * (0.02f * scale()), src = 2;
    }
    if (!finite(lean_t)) lean_t = V{}, src = 0;
    {
        const float lv = std::clamp(dot(lean_t, up), -1.2f * scale(), 0.4f * scale());
        V lh = perp(lean_t, up);
        if (len(lh) > 0.45f * scale()) lh = unit(lh) * (0.45f * scale());
        lean_t = lh + up * lv;
    }
    if (!finite(g_lean_t) || !finite(g_lean_e) || !finite(g_lean_v)) g_lean_src = -1;
    if (g_lean_src < 0) {
        g_lean_e = g_lean_v = V{};  // the first frame: the whole body's own ease in brings it
    } else {
        const V jump = lean_t - g_lean_t;
        if (src != g_lean_src || len(jump) > 3.0f * scale() * std::max(dt, 1.0f / 120)) g_lean_e = g_lean_e - jump;
        const V x0 = g_lean_e;
        g_lean_e = (x0 + (g_lean_v + x0 * kW) * dt) * e;
        g_lean_v = (g_lean_v - (g_lean_v + x0 * kW) * (kW * dt)) * e;
    }
    g_lean_t = lean_t;
    g_lean_src = src;
    g_lean = lean_t + g_lean_e;
    // ---- 1. the whole body turned about the vertical through his head
    Fr N[kJoints_n];
    for (int j = 0; j < kJoints_n; j++) N[j] = G[j];
    if (std::fabs(g_yaw) > 1e-5f) turn(N, r.root, axis_angle(up, g_yaw), H);
    // ---- 1b. 0.6.2 (the owner's 0.6.1 video: in dives and flips his body tumbled under the eyes and was seen from
    // above, half of it in the fade): in the air his trunk is kept within 30 degrees of upright under his head, the
    // whole of him turned about his head the least way (where his trunk lies along the up, at a flip's top or bottom,
    // the last way is kept, so a flip never swaps sides); his limbs move on it as the game moves them
    if (g_w_air > 0) {
        const V axis = unit(N[r.neck].p - N[r.pelvis].p);
        if (len(axis) > 0.5f) {
            const float tilt = std::acos(std::clamp(dot(axis, up), -1.0f, 1.0f));
            const V about = cross(axis, up);
            if (len(about) > 0.2f) {
                g_upright_about = unit(about);
            } else if (len(g_upright_about) < 0.5f) {
                g_upright_about = unit(perp(vec(g_t.right), up));
            }
            constexpr float kUprightTilt = 30.0f * kDeg;
            const float over = (tilt - kUprightTilt) * g_w_air;
            if (over > 1e-4f && len(g_upright_about) > 0.5f) {
                turn(N, r.root, axis_angle(g_upright_about, over), H);
                g_status.upright_deg = std::max(g_status.upright_deg, over / kDeg);
                static int s_told = 0;
                if (s_told < 3 && over > 20.0f * kDeg) {
                    s_told++;
                    const float after = std::acos(std::clamp(dot(unit(N[r.neck].p - N[r.pelvis].p), up), -1.0f, 1.0f));
                    LOGI("ik: in the air his trunk lay %.0f deg off upright: turned back %.0f deg under his head (now "
                         "%.0f)", tilt / kDeg, over / kDeg, after / kDeg);
                }
            }
        }
    }
    Fr Y[kJoints_n];  // as turned: the legs' targets (the game's own feet)
    for (int j = 0; j < kJoints_n; j++) Y[j] = N[j];
    const int thl = r.side[0].thigh, thr = r.side[1].thigh;
    // ---- 2. the running twist on the spine (the thighs hang from Spine: kept)
    if (std::fabs(g_twist) > 1e-5f) {
        const int sp[3] = {r.spine, r.spine1, r.spine2};
        for (int k : sp) turn(N, k, axis_angle(up, g_twist / 3.0f), N[k].p, thl, thr);
    }
    if (std::fabs(g_own) > 1e-5f) {
        const V axis = unit(N[r.neck].p - N[r.pelvis].p);
        const int sp[3] = {r.spine, r.spine1, r.spine2};
        if (len(axis) > 0.5f) {
            for (int k : sp) turn(N, k, axis_angle(axis, g_own / 3.0f), N[k].p, thl, thr);
        }
    }
    // ---- 3. the player's lean and crouch: his head joint to H + lean. Standing, the pelvis moves too (with the
    // crouch, and a third of the lean level, 15 cm at most; the feet planted): its height is found (at full weight)
    // so that after the spine's bend, which lowers the head as it leans, his head is at the player's height, as far
    // as the legs reach (5 cm up at most). Then the spine is bent toward the head. (0.6.1: running too, the feet the
    // game's: his legs bend when the player crouches.) In the air nothing holds his feet: the whole of him moves with
    // the player. On a wall the spine bends across his own length only, and the part along it moves him, 25 cm at most.
    const V target = H + g_lean;
    const float wl = smooth(g_w_leg), wa_body = smooth(g_w_air), ww = smooth(g_w_wall);
    V moved;
    if (wa_body > 0 || ww > 0) {
        const V axis = unit(N[r.head].p - N[r.spine].p);
        const float along = std::clamp(dot(g_lean, axis), -0.25f * scale(), 0.25f * scale());
        moved = g_lean * wa_body + axis * (along * ww);
        if (finite(moved)) shift(N, r.root, moved), shift(Y, r.root, moved);
        else moved = V{};
    }
    if (wl > 0) {
        const float legs = (r.side[0].l_thigh + r.side[0].l_calf) * sc;
        const float lo = -0.5f * legs, hi = 0.05f * scale();
        const V left_over = g_lean - moved;  // all of it on the ground
        V hz = perp(left_over, up) * 0.35f;
        if (len(hz) > 0.15f * scale()) hz = unit(hz) * (0.15f * scale());
        float pv = dot(left_over, up);
        V d = pelvis_move(N, Y, up * std::clamp(pv, lo, hi) + hz, up);
        static Fr T[kJoints_n];
        for (int it = 0; it < 3; it++) {
            for (int j = 0; j < kJoints_n; j++) T[j] = N[j];
            shift(T, r.pelvis, d);
            bend_spine(T, target);
            const float ev = dot(target - T[r.head].p, up);
            if (!std::isfinite(ev) || std::fabs(ev) < 0.02f) break;
            pv += ev;
            d = pelvis_move(N, Y, up * std::clamp(pv, lo, hi) + hz, up);
        }
        if (finite(d) && len(d) > 1e-4f) shift(N, r.pelvis, d * wl);
    }
    {
        // off the ground the part of the lean along the spine cannot be bent to (it would fold him over): left out
        V rest = g_lean - moved;
        const V axis = unit(N[r.head].p - N[r.spine].p);
        rest = rest - axis * (dot(rest, axis) * (1.0f - wl));
        bend_spine(N, H + moved + rest);
    }
    // ---- 4. the legs: two bones to the game's own feet, planted when standing, the game's otherwise
    if (wl > 0) {
        Fr L[kJoints_n];
        for (int j = 0; j < kJoints_n; j++) L[j] = N[j];
        for (int k = 0; k < 2; k++) solve_leg(L, Y, k);
        Fr O[kJoints_n];
        for (int k = 0; k < 2; k++) {
            const int th = r.side[k].thigh;
            fk_blend(N, L, wl, th, O, 1);
            for (int j = 0; j < kJoints_n; j++) {
                if (g_rig.desc[th][j]) N[j] = O[j];
            }
        }
    } else {
        for (int k = 0; k < 2; k++) {
            for (int j = 0; j < kJoints_n; j++) {
                if (g_rig.desc[r.side[k].thigh][j]) g_lift[1][j].on = false;
            }
        }
    }
    // ---- 5. the arms to the player's hands (a mirrored world: the player's left hand is his right)
    V chest = facing(N[r.spine2], r.face_spine2, up);
    if (len(chest) < 0.5f) chest = len(view) > 0.5f ? view : V{0, -1, 0};
    Chest ch{up, chest, up, chest, ww};
    {
        const V axis = unit(N[r.neck].p - N[r.pelvis].p);
        const V front = unit(perp(mul(N[r.spine2].r, r.face_spine2), axis));
        if (len(axis) > 0.5f && len(front) > 0.5f) ch.own_up = axis, ch.own_face = front;
        else ch.wall = 0;
    }
    // the player's reach is learned only where his shoulders are the player's (his head on the player's, off a wall)
    g_reach_ok = !wall && g_w_body >= 1 && len(N[r.head].p - target) < 0.04f * scale();
    for (int h = 0; h < 2; h++) {
        const float wa = smooth(g_w_arm[h]);
        const int side = g_t.mirrored ? 1 - h : h;
        if (!have[h] || wa <= 0) {
            g_tau_on[side] = false;
            continue;
        }
        Fr A[kJoints_n];
        for (int j = 0; j < kJoints_n; j++) A[j] = N[j];
        solve_arm(A, G, sc, dt, side, hands[h], ch);
        const int clav = r.side[side].clav;
        Fr O[kJoints_n];
        fk_blend(N, A, wa, clav, O, 2 + side);
        for (int j = 0; j < kJoints_n; j++) {
            if (g_rig.desc[clav][j]) N[j] = O[j];
        }
        g_status.posed[h] = true;
    }
    // ---- 6. eased in and out as a whole
    const float wb = smooth(g_w_body);
    fk_blend(G, N, wb, r.root, F, 0);
    g_status.body = wb > 0;
    g_status.turned = wb > 0 ? (g_yaw + g_twist) * wb / kDeg : 0.0f;
    g_status.head_off = wb > 0 ? len(F[r.head].p - target) : 0.0f;
    g_status.reach = g_reach_k * (r.side[0].l_upper + r.side[0].l_fore) * sc;
    for (int h = 0; h < 2; h++) {
        const Side& s = r.side[g_t.mirrored ? 1 - h : h];
        g_status.settled[h] = g_status.posed[h] && g_t.hand[h].valid && g_w_arm[h] >= 1 && g_w_body >= 1;
        const V line = mul(F[s.hand].r, s.f_l), fore = unit(F[s.hand].p - F[s.ft].p);
        put(F[s.hand].p, g_status.wrist[h]);
        put(line, g_status.line[h]);
        g_status.wrist_bend[h] = std::acos(std::clamp(dot(line, fore), -1.0f, 1.0f)) / kDeg;
    }
}

void limbs_from(const Fr* F, float sc) {
    const Rig& r = g_rig;
    const Side& L = r.side[0];
    const Side& R = r.side[1];
    struct Part {
        V a, b;
        float radius;
    };
    Fr nub = r.local[r.head_nub];
    nub.p = nub.p * sc;
    const Part parts[kLimbs] = {
        {F[L.upper].p, F[L.ft].p, 5.5f}, {F[R.upper].p, F[R.ft].p, 5.5f},
        {F[L.ft].p, F[L.hand].p, 4.5f},  {F[R.ft].p, F[R.hand].p, 4.5f},
        {F[L.hand].p, F[L.finger[2][1]].p, 4.5f}, {F[R.hand].p, F[R.finger[2][1]].p, 4.5f},
        {F[L.thigh].p, F[L.calf].p, 8.0f}, {F[R.thigh].p, F[R.calf].p, 8.0f},
        {F[L.calf].p, F[L.foot].p, 6.0f},  {F[R.calf].p, F[R.foot].p, 6.0f},
        {F[r.pelvis].p, F[r.neck].p, 15.0f},
        {F[r.neck].p, fmul(F[r.head], nub).p, 11.0f},
    };
    g_limb_n = g_t.hide_head ? kLimbs - 1 : kLimbs;
    for (int i = 0; i < g_limb_n; i++) {
        put(parts[i].a, g_limb_a[i]);
        put(parts[i].b, g_limb_b[i]);
        g_limb_r[i] = parts[i].radius * sc;
    }
    g_limb_frame = g_frame;
}

// His palette this frame: posed into `out`.
void pose_main(const float* bones, int count, const Fr* G, float sc, float* out) {
    const Rig& r = g_rig;
    const double now = seconds();
    float dt = 0;
    if (g_last_frame >= 0 && g_frame - g_last_frame <= 3) {
        dt = static_cast<float>(std::clamp(now - g_last_time, 0.0, 0.1));
    } else {  // a frame with no body posed before this one: all from the game's again
        clear_eases();
    }
    g_last_frame = g_frame;
    g_last_time = now;
    Fr F[kJoints_n];
    solve_body(G, sc, dt, F);
    std::memcpy(out, bones, static_cast<size_t>(count) * 64);
    // 0.6.1: how long his upper arms and forearms are drawn against the game's (solve_arm's stretch, as it was eased)
    float longer[kJoints_n];
    std::fill(longer, longer + kJoints_n, 1.0f);
    for (const Side& s : r.side) {
        const float gu = len(G[s.ft].p - G[s.upper].p), gf = len(G[s.hand].p - G[s.ft].p);
        const float ku = gu > 1e-3f ? len(F[s.ft].p - F[s.upper].p) / gu : 1.0f;
        const float kf = gf > 1e-3f ? len(F[s.hand].p - F[s.ft].p) / gf : 1.0f;
        if (std::isfinite(ku)) longer[s.upper] = std::clamp(ku, 0.5f, 2.0f);
        if (std::isfinite(kf)) longer[s.ft] = longer[s.ft1] = std::clamp(kf, 0.5f, 2.0f);
    }
    for (int s = 0; s < kSlots_n && s < count; s++) {
        const int j = r.joint_of_slot[s];
        // out = D * palette, D = F * G^-1 (a rigid change in the world; a stretched bone's made longer along its own X,
        // which runs down the bone)
        M3 fr = F[j].r;
        for (auto& row : fr.m) row[0] *= longer[j];
        const M3 rd = mul(fr, tr(G[j].r));
        const V td = F[j].p - mul(rd, G[j].p);
        const float* P = bones + s * 16;
        float* o = out + s * 16;
        bool fine = finite(td);
        float tmp[16];
        for (int c = 0; c < 4; c++) {
            const V v{P[c * 4], P[c * 4 + 1], P[c * 4 + 2]};
            V w = mul(rd, v);
            if (c == 3) w = w + td;
            tmp[c * 4] = w.x, tmp[c * 4 + 1] = w.y, tmp[c * 4 + 2] = w.z;
            tmp[c * 4 + 3] = P[c * 4 + 3];
            fine = fine && finite(w);
        }
        if (fine) std::memcpy(o, tmp, 64);
    }
    // first person: his head not drawn (its slot pulls its vertices to the top of his neck)
    g_head_slot = -1;
    if (g_t.hide_head) {
        const int hs = r.slot[r.head];
        if (hs >= 0 && hs < count) {
            float* b = out + hs * 16;
            std::memcpy(g_head_posed, b, 64);
            g_head_slot = hs;
            for (int i = 0; i < 12; i++) b[i] = 0;
            put(F[r.head].p, b + 12);
            b[15] = 1;
            std::memcpy(g_head_gone, b, 64);
            g_status.head_hidden = true;
        }
    }
    limbs_from(F, sc);
}

}  // namespace

void set_targets(const Targets& t) { g_t = t; }

namespace {
bool on_his_head(const float* bones, int count) {
    const V at = vec(g_t.head);
    if (!finite(at) || len(at) < 1e-3f) return false;
    for (int s = 0; s < count; s++) {
        const float* P = bones + s * 16;
        M3 p3;
        for (int i = 0; i < 3; i++) {
            for (int c = 0; c < 3; c++) p3.m[i][c] = P[c * 4 + i];
        }
        const V head = mul(p3, g_rig.bind[g_rig.head].p) + V{P[12], P[13], P[14]};
        if (!finite(head) || len(head - at) > 0.012f * scale()) return false;
    }
    return true;
}
}  // namespace

void set_draw_for_eyes(bool eyes) { g_for_eyes = eyes; }

Status status() { return g_status; }

void begin_frame(long frame) {
    g_frame = frame;
    g_main = false;
    g_map_n = 0;
    g_status.posed[0] = g_status.posed[1] = false;
    g_status.settled[0] = g_status.settled[1] = false;
    g_status.head_hidden = false;
    g_status.body = false;
    g_status.turned = 0;
    g_status.head_off = 0;
    g_status.upright_deg = 0;
    // while he is looked for in first person, now and then: why not
    if (g_status.state == kLooking && g_t.on) {
        if (g_look_since < 0) g_look_since = frame;
        if (frame - g_look_since >= 720) {
            LOGI("ik: his palette not found yet (%ld skinned draws looked at; the nearest head slot %.0f units from his "
                 "head node; %s)",
                 g_look_draws, g_look_best_head < 1e29f ? g_look_best_head : -1.0f, g_look_why);
            g_look_since = frame;
            g_look_draws = 0;
            g_look_best_head = 1e30f;
        }
    }
}

void reset() {
    g_main = false;
    g_map_n = 0;
    g_last_frame = -100;
    clear_eases();
    g_limb_frame = -1;
    g_limb_n = 0;
}

void forget_buffer(unsigned) {}

bool pose(const MeshKey&, const float* bones, int count, const float*, Reader, void*, float* out) {
    if (!g_t.on || count <= 0 || bones == nullptr || out == nullptr) return false;
    if (!g_rig.ready && !build_rig()) {
        LOGW("ik: his skeleton's table does not hold together: his body stays the game's");
    }
    if (!g_rig.ok) {
        g_status.state = kOff;
        return false;
    }
    count = std::min(count, kMaxPalette);
    // ---- his body already posed this frame: the same palette again, or another draw with some of its matrices
    if (g_main) {
        if (count == g_src_count && std::memcmp(bones, g_src, static_cast<size_t>(count) * 64) == 0) {
            std::memcpy(out, g_out, static_cast<size_t>(count) * 64);
            head_for_shadow(out, count);
            return true;
        }
        bool any = false;
        std::memcpy(out, bones, static_cast<size_t>(count) * 64);
        for (int s = 0; s < count; s++) {
            const float* b = bones + s * 16;
            for (int k = 0; k < g_map_n; k++) {
                const Changed& c = g_map[k];
                if (c.before[12] == b[12] && c.before[13] == b[13] && std::memcmp(c.before, b, 64) == 0) {
                    std::memcpy(out + s * 16, c.after, 64);
                    any = true;
                    break;
                }
            }
        }
        if (any) head_for_shadow(out, count);
        return any;
    }
    // 0.6.3 the owner's white leaf floating before the eyes: his mask's lens, a small piece on his head joint alone
    // that some frames draw BEFORE his body (this frame's palette not known yet, so the collapse below missed it).
    // Every one of its matrices puts the head joint where his head is: it goes with the head.
    if (g_for_eyes && g_t.hide_head && count <= 8 && on_his_head(bones, count)) {
        for (int s = 0; s < count; s++) {
            float* b = out + s * 16;
            for (int i = 0; i < 12; i++) b[i] = 0;
            put(vec(g_t.head), b + 12);
            b[15] = 1;
        }
        g_status.pieces_hidden++;
        return true;
    }
    if (count < kSlots_n) return false;
    // ---- is it his?
    static Fr G[kJoints_n];
    float sc = 1, head_off = 1e30f;
    const char* why = "";
    game_frames(bones, G, sc);
    g_look_draws++;
    if (!his_palette(G, sc, head_off, why)) {
        if (std::isfinite(head_off) && head_off < g_look_best_head) {
            g_look_best_head = head_off;
            g_look_why = why;
        }
        return false;
    }
    if (g_status.state != kFollowing) {
        LOGI("ik: his palette found (%d bones, drawn at scale %.3f, its head slot %.1f units from his head node): his "
             "whole body follows from the skeleton's table",
             count, sc, head_off);
        g_status.state = kFollowing;
    }
    check_palette(bones);
    pose_main(bones, count, G, sc, out);
    g_main = true;
    g_src_count = count;
    std::memcpy(g_src, bones, static_cast<size_t>(count) * 64);
    std::memcpy(g_out, out, static_cast<size_t>(count) * 64);
    // (g_map below is built from the eyes' palette: the shadow's head is put back after, on this draw only)
    struct HeadBack {
        float* out;
        int count;
        ~HeadBack() { head_for_shadow(out, count); }
    } head_back{out, count};
    g_map_n = 0;
    for (int s = 0; s < count && g_map_n < kMaxPalette; s++) {
        if (std::memcmp(bones + s * 16, out + s * 16, 64) == 0) continue;
        bool dup = false;
        for (int k = 0; k < g_map_n && !dup; k++) dup = std::memcmp(g_map[k].before, bones + s * 16, 64) == 0;
        if (dup) continue;
        std::memcpy(g_map[g_map_n].before, bones + s * 16, 64);
        std::memcpy(g_map[g_map_n].after, out + s * 16, 64);
        g_map_n++;
    }
    return true;
}

int body_limbs(float a[][3], float b[][3], float radius[], int max) {
    if (g_limb_frame != g_frame || !g_main) return 0;
    const int n = std::min(g_limb_n, max);
    for (int i = 0; i < n; i++) {
        std::memcpy(a[i], g_limb_a[i], 12);
        std::memcpy(b[i], g_limb_b[i], 12);
        radius[i] = g_limb_r[i];
    }
    return n;
}

}  // namespace tvr::glx::skin
