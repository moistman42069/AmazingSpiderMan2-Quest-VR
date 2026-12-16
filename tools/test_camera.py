# Checks the camera and eye math of src/native/vr/tasm2vr.cpp against a model of the game's engine as reversed from
# libtasm2arm32.so (0x7b7ae8: z = normalize(pos - target), x = normalize(up x z), y = z x x; a perspective whose x and
# y may be flipped, clip w = -z_view) AND of what the port really sees: the view-projection the shaders get, split by
# gl_layer.cpp decompose() line for line (it takes P(0,0) and P(1,1) positive, so with a projection that flips y it
# hands back the view's row 1 negated and forward = +1). 0.5.1's test used the engine's true view instead, so it never
# saw what drew 0.5.1's first person upside down.
#
# For worlds with each up axis and sign, projections that keep or flip y (and x), own yaws and head poses it checks:
#  - the world's up learned from the game camera's own up input (learn_world_up), the projection's y sign from the
#    split view against the hook's camera (learn_projection_y), the turn's sign (camera_yaw);
#  - first person: the engine's view (built from the hook's target and up) is the head's mapped into the world, turns
#    as the head does, and is never mirrored or upside down;
#  - each eye's correction C = P_eye * H^-1 * P'^-1 (first person) and C = P_eye * H^-1 * L * P'^-1 (third person,
#    the horizon levelled) takes a world point's clip position to where that eye's own view and frustum put it, in
#    the game's own clip convention (its flips kept: the game's later passes turn its pictures back);
#  - the IK's mapping of a room point lands where that eye sees it (the hands are where the player's are);
#  - and that 0.5.1's way (the up's sign from the split view's row 1) is wrong exactly when the projection flips y.
# Run: python -I tools/test_camera.py
import math
import random
import sys


def mat(rows):
    return [list(r) for r in rows]


def mul(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(4)) for j in range(4)] for i in range(4)]


def mulv(a, v):
    return [sum(a[i][k] * v[k] for k in range(4)) for i in range(4)]


def ident():
    return [[1.0 if i == j else 0.0 for j in range(4)] for i in range(4)]


def inv(m):
    n = 4
    a = [row[:] + [1.0 if i == j else 0.0 for j in range(n)] for i, row in enumerate(m)]
    for c in range(n):
        p = max(range(c, n), key=lambda r: abs(a[r][c]))
        a[c], a[p] = a[p], a[c]
        d = a[c][c]
        a[c] = [x / d for x in a[c]]
        for r in range(n):
            if r != c:
                f = a[r][c]
                a[r] = [x - f * y for x, y in zip(a[r], a[c])]
    return [row[n:] for row in a]


def sub(a, b):
    return [x - y for x, y in zip(a, b)]


def add(a, b):
    return [x + y for x, y in zip(a, b)]


def scl(a, s):
    return [x * s for x in a]


def dot(a, b):
    return sum(x * y for x, y in zip(a, b))


def cross(a, b):
    return [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]


def norm(a):
    l = math.sqrt(dot(a, a))
    return [x / l for x in a]


# quaternions (w, x, y, z), as quest:: has them
def qmul(a, b):
    w1, x1, y1, z1 = a
    w2, x2, y2, z2 = b
    return (w1 * w2 - x1 * x2 - y1 * y2 - z1 * z2, w1 * x2 + x1 * w2 + y1 * z2 - z1 * y2,
            w1 * y2 - x1 * z2 + y1 * w2 + z1 * x2, w1 * z2 + x1 * y2 - y1 * x2 + z1 * w2)


def qconj(q):
    return (q[0], -q[1], -q[2], -q[3])


def qrot(q, v):
    p = qmul(qmul(q, (0.0, v[0], v[1], v[2])), qconj(q))
    return [p[1], p[2], p[3]]


def qaxis(axis, ang):
    s = math.sin(ang / 2)
    a = norm(axis)
    return (math.cos(ang / 2), a[0] * s, a[1] * s, a[2] * s)


def qmat(q):
    cols = [qrot(q, e) for e in ([1, 0, 0], [0, 1, 0], [0, 0, 1])]
    return [[cols[j][i] for j in range(3)] for i in range(3)]


# ---------------------------------------------------------------------------------------------------------------
# the engine (0x7b7ae8) and its projection, with the flips a render-to-texture convention may have

def engine_view(pos, target, up):
    z = norm(sub(pos, target))
    x = norm(cross(up, z))
    y = cross(z, x)
    v = ident()
    for i, ax in enumerate((x, y, z)):
        v[i][0:3] = ax
        v[i][3] = -dot(ax, pos)
    return v


def perspective(fovy, aspect, sx=1.0, sy=1.0, near=10.0, far=50000.0):
    h = 1.0 / math.tan(fovy / 2)
    w = h / aspect
    return mat([[sx * w, 0, 0, 0], [0, sy * h, 0, 0],
                [0, 0, (far + near) / (near - far), 2 * far * near / (near - far)], [0, 0, -1, 0]])


def eye_truth_projection(p_game, fov, sx, sy):
    """The eye's own frustum (GL, looking down -z) with the game's clip flips: what the eye must get."""
    tl, tr, tu, td = (math.tan(a) for a in fov)
    sw = abs(p_game[3][2])
    pe = [row[:] for row in p_game]
    pe[0] = [sx * sw * 2 / (tr - tl), 0, sx * sw * (tr + tl) / (tr - tl), 0]
    pe[1] = [0, sy * sw * 2 / (tu - td), sy * sw * (tu + td) / (tu - td), 0]
    return pe


# ---------------------------------------------------------------------------------------------------------------
# gl_layer.cpp decompose(), line for line (the matrix as math rows; the transposed try is not needed here)

def decompose(vp):
    w = vp[3]
    n = math.sqrt(dot(w[:3], w[:3]))
    if n < 1e-6:
        return None
    for sign in (1, -1):
        sw = sign * n
        r2 = [x / sw for x in w]
        row0, row1, row2 = vp[0], vp[1], vp[2]
        cx = dot(row0[:3], r2[:3])
        u0 = [a - b * cx for a, b in zip(row0, r2)]
        sx = math.sqrt(dot(u0[:3], u0[:3]))
        cy = dot(row1[:3], r2[:3])
        u1 = [a - b * cy for a, b in zip(row1, r2)]
        sy = math.sqrt(dot(u1[:3], u1[:3]))
        if sx < 1e-6 or sy < 1e-6:
            continue
        r0 = [x / sx for x in u0]
        r1 = [x / sy for x in u1]
        if abs(dot(r0[:3], r1[:3])) > 0.02:
            continue
        det = dot(r0[:3], cross(r1[:3], r2[:3]))
        if det < 0.9:
            continue
        a = dot(row2[:3], r2[:3])
        resid = [p - q * a for p, q in zip(row2, r2)]
        if dot(resid[:3], resid[:3]) > 1e-4 * (a * a + 1e-6):
            continue
        b = row2[3] - a * r2[3]
        v = ident()
        for i, r in enumerate((r0, r1, r2)):
            v[i] = list(r)
        p = mat([[sx, 0, cx, 0], [0, sy, cy, 0], [0, 0, a, b], [0, 0, sw, 0]])
        return p, v, (1.0 if sign > 0 else -1.0)
    return None


def camera_position(view):
    return [-(view[0][i] * view[0][3] + view[1][i] * view[1][3] + view[2][i] * view[2][3]) for i in range(3)]


# ---------------------------------------------------------------------------------------------------------------
# the port (tasm2vr.cpp), line for line

class Port:
    def __init__(self):
        self.up_axis = None
        self.up_sign = None
        self.proj_y = None
        self.yaw_sign = None

    def learn_world_up(self, game_up):  # learn_world_up: the dominant axis of the game camera's own up input
        a = max(range(3), key=lambda i: abs(game_up[i]))
        self.up_axis = a
        self.up_sign = 1.0 if game_up[a] > 0 else -1.0

    def learn_projection_y(self, view_s, f, true_fwd, true_up):  # learn_projection_y
        fwd = norm(true_fwd)
        up = norm(sub(true_up, scl(fwd, dot(true_up, fwd))))
        seen_f = sum(f * view_s[2][i] * fwd[i] for i in range(3))
        seen_u = sum(view_s[1][i] * up[i] for i in range(3))
        assert seen_f > 0.99 and abs(seen_u) > 0.95
        self.proj_y = 1.0 if seen_u > 0 else -1.0

    def learn_yaw_sign(self, view_s, f):  # camera_yaw's sign: the up's (the engine's lookAt), checked by the view
        self.yaw_sign = self.up_sign
        e1, e2 = (self.up_axis + 1) % 3, (self.up_axis + 2) % 3
        fx, fy = f * view_s[2][e1], f * view_s[2][e2]
        sx = -f * self.proj_y
        rx, ry = sx * view_s[0][e1], sx * view_s[0][e2]
        return (1.0 if (rx * fy - ry * fx) > 0 else -1.0) == self.yaw_sign

    def camera_yaw(self, view_s, f):
        e1, e2 = (self.up_axis + 1) % 3, (self.up_axis + 2) % 3
        fx, fy = f * view_s[2][e1], f * view_s[2][e2]
        return self.yaw_sign * math.atan2(fy, fx)

    def world_map(self, yaw):
        e1, e2 = (self.up_axis + 1) % 3, (self.up_axis + 2) % 3
        f, r, u = [0.0] * 3, [0.0] * 3, [0.0] * 3
        c, s = math.cos(yaw), math.sin(yaw)
        f[e1], f[e2] = c, self.yaw_sign * s
        r[e1], r[e2] = s, -self.yaw_sign * c
        u[self.up_axis] = self.up_sign
        return f, r, u, self.up_sign * self.yaw_sign < 0

    @staticmethod
    def map_dir(m, v):
        f, r, u, _ = m
        return [v[0] * r[i] + v[1] * u[i] - v[2] * f[i] for i in range(3)]

    def leveling(self, view_s):  # leveling()
        l = ident()
        axes = [view_s[i][0:3] for i in range(3)]
        up = [0.0] * 3
        up[self.up_axis] = self.up_sign
        rx = sub(axes[0], scl(up, dot(axes[0], up)))
        if math.sqrt(dot(rx, rx)) < 0.5:
            return l
        rx = norm(rx)
        ry = up if dot(axes[1], up) >= 0 else scl(up, -1.0)
        hand = 1.0 if dot(cross(axes[0], axes[1]), axes[2]) >= 0 else -1.0
        rz = scl(cross(rx, ry), hand)
        ref = (rx, ry, rz)
        for i in range(3):
            for j in range(3):
                l[i][j] = dot(ref[i], axes[j])
        return l

    def eye_correction(self, p_s, f, rel_pos, rel_q, fov, scale, level=None):
        sy = self.proj_y
        sx = -f * self.proj_y
        r = qmat(rel_q)
        d = [sx, sy, -f]
        t = [d[0] * rel_pos[0] * scale, d[1] * rel_pos[1] * scale, d[2] * rel_pos[2] * scale]
        rv = [[d[i] * r[i][j] * d[j] for j in range(3)] for i in range(3)]
        h_inv = ident()
        for i in range(3):
            for j in range(3):
                h_inv[i][j] = rv[j][i]
            h_inv[i][3] = -(rv[0][i] * t[0] + rv[1][i] * t[1] + rv[2][i] * t[2])
        pe = [row[:] for row in p_s]
        sw = abs(p_s[3][2])
        tl, tr, tu, td = (math.tan(a) for a in fov)
        pe[0] = [sw * 2 / (tr - tl), 0, sy * sw * (tr + tl) / (tr - tl), 0]
        pe[1] = [0, sw * 2 / (tu - td), sx * sw * (tu + td) / (tu - td), 0]
        m = mul(pe, h_inv)
        if level is not None:
            m = mul(m, level)
        return mul(m, inv(p_s))


def ndc(c):
    return [c[0] / c[3], c[1] / c[3]]


def eye_view(eye_w, ax):
    v = ident()
    for i in range(3):
        v[i][0:3] = ax[i]
        v[i][3] = -dot(ax[i], eye_w)
    return v


def worst_error(rng, corr, vp_game, p_truth, v_truth, eye_w, ax, scale):
    worst = 0.0
    for _ in range(40):
        dist = rng.uniform(0.3, 300.0) * scale
        dirv = norm([rng.uniform(-0.6, 0.6), rng.uniform(-0.6, 0.6), -1.0])
        pw = add(eye_w, [sum(ax[k][i] * dirv[k] for k in range(3)) * dist for i in range(3)])
        hv = pw + [1.0]
        want = ndc(mulv(mul(p_truth, v_truth), hv))
        got = ndc(mulv(corr, mulv(vp_game, hv)))
        worst = max(worst, abs(want[0] - got[0]), abs(want[1] - got[1]))
    return worst


FOVS = [[math.radians(-49), math.radians(41), math.radians(45), math.radians(-52)],
        [math.radians(-41), math.radians(49), math.radians(45), math.radians(-52)]]


def head_pose(rng):
    q = qmul(qaxis([0, 1, 0], rng.uniform(-1.4, 1.4)), qmul(qaxis([1, 0, 0], rng.uniform(-1.0, 1.0)),
                                                            qaxis([0, 0, 1], rng.uniform(-0.4, 0.4))))
    c = [rng.uniform(-0.2, 0.2), rng.uniform(-0.2, 0.2), rng.uniform(-0.2, 0.2)]
    return q, c, [(add(c, qrot(q, [-0.032, 0, 0])), q), (add(c, qrot(q, [0.032, 0, 0])), q)]


def run_case(rng, up_axis, up_sign, psx, psy, label, old_wrong):
    scale = 100.0
    fails = []
    up = [0.0] * 3
    up[up_axis] = up_sign
    e1, e2 = (up_axis + 1) % 3, (up_axis + 2) % 3
    # the game's own camera: somewhere, looking somewhere a little down, the world's up its up input
    gpos = [rng.uniform(-5000, 5000) for _ in range(3)]
    a = rng.uniform(-math.pi, math.pi)
    gfwd = [0.0] * 3
    gfwd[e1], gfwd[e2], gfwd[up_axis] = math.cos(a), math.sin(a), -0.2 * up_sign
    gtarget = add(gpos, scl(gfwd, 300.0))
    gview = engine_view(gpos, gtarget, up)
    gproj = perspective(math.radians(50), 16 / 9, psx, psy)
    split = decompose(mul(gproj, gview))
    if split is None:
        return [f"{label}: decompose found no camera"]
    p_s, v_s, f = split
    if max(abs(x - y) for x, y in zip(camera_position(v_s), gpos)) > 1e-2:
        fails.append(f"{label}: the split camera is not at the game camera")
    # 0.5.1: the up's sign from the split view's row 1
    old_sign = 1.0 if v_s[1][up_axis] >= 0 else -1.0
    if old_sign != up_sign:
        old_wrong[0] += 1
    port = Port()
    port.learn_world_up(up)
    port.learn_projection_y(v_s, f, sub(gtarget, gpos), up)
    if not port.learn_yaw_sign(v_s, f):
        fails.append(f"{label}: the shaders' view disagrees with the engine's turn")
    if port.up_axis != up_axis or port.up_sign != up_sign:
        fails.append(f"{label}: learned the up as {port.up_sign:+.0f}{'XYZ'[port.up_axis]}")
    if port.proj_y != psy:
        fails.append(f"{label}: learned the projection's y as {port.proj_y:+.0f}")

    # ---- third person: the eyes about the game camera, its horizon levelled
    q, c, eyes = head_pose(rng)
    level = port.leveling(v_s)
    r_eng = gview[0][0:3]  # the engine's right (x axis)
    r_flat = norm(sub(r_eng, scl(up, dot(r_eng, up))))
    b_flat = cross(r_flat, up)
    frame = (r_flat, up, b_flat)  # tracking x, y, z in the world (the levelled camera)

    def to_world(v):
        return [v[0] * frame[0][i] + v[1] * frame[1][i] + v[2] * frame[2][i] for i in range(3)]
    vp_game = mul(gproj, gview)
    for e, (p_e, q_e) in enumerate(eyes):
        corr = port.eye_correction(p_s, f, p_e, q_e, FOVS[e], scale, level)
        eye_w = add(gpos, scl(to_world(p_e), scale))
        ax = [to_world(qrot(q_e, b)) for b in ([1, 0, 0], [0, 1, 0], [0, 0, 1])]
        w = worst_error(rng, corr, vp_game, eye_truth_projection(gproj, FOVS[e], psx, psy), eye_view(eye_w, ax),
                        eye_w, ax, scale)
        if w > 1e-4:
            fails.append(f"{label}: third person, eye {e} off by {w:.2e} (NDC)")

    # ---- first person: the hook gives the engine the eyes' centre
    own_yaw = rng.uniform(-math.pi, math.pi)
    m = port.world_map(own_yaw)
    if m[3]:
        fails.append(f"{label}: the room's map is mirrored")
    q, c, eyes = head_pose(rng)
    centre_p = scl(add(eyes[0][0], eyes[1][0]), 0.5)
    centre_q = eyes[0][1]
    fwd = Port.map_dir(m, qrot(centre_q, [0, 0, -1]))
    upv = Port.map_dir(m, qrot(centre_q, [0, 1, 0]))
    head = [rng.uniform(-5000, 5000) for _ in range(3)]
    offset = [m[2][i] * 0.07 * scale + m[0][i] * 0.10 * scale + Port.map_dir(m, centre_p)[i] * scale for i in range(3)]
    eye_c = add(head, offset)
    h = max(max(abs(x[0]), abs(x[1])) for x in FOVS) + math.radians(5)
    v = max(max(abs(x[2]), abs(x[3])) for x in FOVS) + math.radians(5)
    fovy, aspect = 2 * v, math.tan(h) / math.tan(v)
    view = engine_view(eye_c, add(eye_c, scl(fwd, scale)), upv)
    proj = perspective(fovy, aspect, psx, psy)
    # the engine's view axes are the head's, mapped into the world: never mirrored, never upside down
    for i, want in enumerate((Port.map_dir(m, qrot(centre_q, [1, 0, 0])), upv, scl(fwd, -1))):
        if max(abs(x - y) for x, y in zip(view[i][0:3], want)) > 1e-6:
            fails.append(f"{label}: the engine's view axis {i} is not the head's")
    if dot(view[1][0:3], up) * dot(qrot(centre_q, [0, 1, 0]), [0, 1, 0]) < -1e-6:
        fails.append(f"{label}: first person upside down")
    split = decompose(mul(proj, view))
    p_s, v_s, f = split
    # the yaw the port reads off the split view: the own yaw plus the head's turn, a turn left raising it
    flat_view = decompose(mul(proj, engine_view(eye_c, add(eye_c, Port.map_dir(m, [0, 0, -1])), m[2])))
    yaw0 = port.camera_yaw(flat_view[1], flat_view[2])
    if abs(math.remainder(yaw0 - own_yaw, 2 * math.pi)) > 1e-6:
        fails.append(f"{label}: the view's yaw {yaw0:.3f} is not the own yaw {own_yaw:.3f}")
    left = Port.map_dir(m, qrot(qaxis([0, 1, 0], 0.3), [0, 0, -1]))
    left_view = decompose(mul(proj, engine_view(eye_c, add(eye_c, left), m[2])))
    yaw_l = port.camera_yaw(left_view[1], left_view[2])
    if abs(math.remainder(yaw_l - own_yaw - 0.3, 2 * math.pi)) > 1e-6:
        fails.append(f"{label}: a head turned 0.3 left gives the yaw {yaw_l - own_yaw:+.3f} from the own yaw")
    # learn_projection_y on the owned camera too
    p2 = Port()
    p2.learn_world_up(up)
    p2.learn_projection_y(v_s, f, fwd, upv)
    if p2.proj_y != psy:
        fails.append(f"{label}: first person, the projection's y learned as {p2.proj_y:+.0f}")
    inv_q = qconj(centre_q)
    vp_fp = mul(proj, view)
    for e, (p_e, q_e) in enumerate(eyes):
        rel_pos = qrot(inv_q, sub(p_e, centre_p))
        rel_q = qmul(inv_q, q_e)
        corr = port.eye_correction(p_s, f, rel_pos, rel_q, FOVS[e], scale)
        eye_w = add(eye_c, scl(Port.map_dir(m, sub(p_e, centre_p)), scale))
        ax = [Port.map_dir(m, qrot(q_e, b)) for b in ([1, 0, 0], [0, 1, 0], [0, 0, 1])]
        p_truth = eye_truth_projection(proj, FOVS[e], psx, psy)
        v_truth = eye_view(eye_w, ax)
        w = worst_error(rng, corr, vp_fp, p_truth, v_truth, eye_w, ax, scale)
        if w > 1e-4:
            fails.append(f"{label}: first person, eye {e} off by {w:.2e} (NDC)")
        # the IK's room point: a point 40 cm ahead of this eye (room) lands on its view's axis
        room = add(p_e, qrot(q_e, [0, 0, -0.4]))
        world = add(eye_c, scl(Port.map_dir(m, sub(room, centre_p)), scale))
        seen = ndc(mulv(mul(p_truth, v_truth), world + [1.0]))
        centre_ndc = ndc(mulv(p_truth, [0, 0, -1, 1]))
        if abs(seen[0] - centre_ndc[0]) > 1e-4 or abs(seen[1] - centre_ndc[1]) > 1e-4:
            fails.append(f"{label}: a hand 40 cm ahead of eye {e} is not seen there")
    fails += a4_case(rng, port, m, up, psx, psy, label)
    fails += cine_case(CINE_RNG, port, up, up_axis, psx, psy, label)  # (its own random numbers: the others unchanged)
    return fails


# ---------------------------------------------------------------------------------------------------------------
# 0.6.0 plan_camera (A4 + B; the patch in notes/swarm/session16/report_cull.md), line for line:
#  - A4: the engine's camera pitched to the middle of the eyes' vertical field ((top + bottom) / 2, as elevation angles
#    of the eyes' frustum corners in the head's frame), its half-angles the eyes' with MARGIN_V up and down and
#    MARGIN_H across (the across-angle taken from the corners as the pitched camera sees them);
#  - B: the eyes' centre at his head joint + the view's rotation times (0.07 up, 0.10 forward) m + the player's neck
#    movement from the anchor (its neck at the recentre: (0, -0.07, +0.10) from the head), horizontal at most 0.4 m,
#    vertical -1.2..+0.4 m (the crouch); the neck camera (fp_body 0): (0.07 up, 0.10 forward) in the body's yaw.

NEAR_OK = 0.6  # metres along an eye's ray (the eyes are 3.2 cm off the camera's place: at the very corners of the view
# the culling frustum, its apex between the eyes, takes in what the eye sees from this far on)
MARGIN_H = math.radians(3.0)
MARGIN_V = math.radians(3.0)
CAP = math.radians(80.0)
EYE_FROM_JOINT = [0.0, 0.07, -0.10]


# ---------------------------------------------------------------------------------------------------------------
# 0.6.4 vr/eye_frustum.h, line for line: each eye the GAME's own frustum from the eye's place, the picture given to the
# headset with the camera's turn and the camera's own field of view (tasm2vr.cpp eyes_drawn_views).

def game_frustum_correction(p_s, f, proj_y, off, scale):
    sx, sy = -f * proj_y, proj_y
    d = [sx, sy, -f]
    t = [0.0 if abs(off[i]) < 1e-6 else d[i] * off[i] * scale for i in range(3)]
    pinv = inv(p_s)
    u = [-(p_s[i][0] * t[0] + p_s[i][1] * t[1] + p_s[i][2] * t[2]) for i in range(4)]
    out = ident()
    for i in range(4):
        if u[i] == 0.0:
            continue
        for j in range(4):
            out[i][j] += u[i] * pinv[3][j]
    return out


def game_frustum_fov(p_s, f, proj_y):
    sx, sy = -f * proj_y, proj_y
    sw = p_s[3][2] * f
    ax, ay = p_s[0][0] * sx, p_s[1][1] * sy
    if not (sw > 1e-6 and abs(ax) > 1e-6 and abs(ay) > 1e-6):
        return None
    cx, cy = p_s[0][2] * f, p_s[1][2] * f
    x0, x1 = (-sw - cx) / ax, (sw - cx) / ax
    y0, y1 = (-sw - cy) / ay, (sw - cy) / ay
    return [math.atan(min(x0, x1)), math.atan(max(x0, x1)), math.atan(max(y0, y1)), math.atan(min(y0, y1))]


B_STATS = {"n": 0, "worst": 0.0, "worst_edge": 0.0, "margin": 99.0}


def b_check(rng, fails, label, port, p_s, f, vp, rel_pos, rel_q, q_e, eye_w, to_world, fov_e, scale):
    """The eye's picture (corr * the game's clip) against the truth: the world seen from the eye's place through the view
    the headset is given (the camera's turn: the eye's less rel_q; the camera's own frustum), the game's picture shown
    upright as the game shows it. Depth: the game's own, exactly. The eye's own frustum inside the picture."""
    corr = game_frustum_correction(p_s, f, port.proj_y, rel_pos, scale)
    fov = game_frustum_fov(p_s, f, port.proj_y)
    if fov is None:
        fails.append(f"{label}: 0.6.4 the game's frustum not found")
        return
    q_draw = qmul(q_e, qconj(rel_q))
    axd = [to_world(qrot(q_draw, b)) for b in ([1, 0, 0], [0, 1, 0], [0, 0, 1])]
    # how the game's picture lies: its NDC x and y signs of the camera's own right and up (seen from the camera itself)
    cam_w = camera_position_from(vp)
    sg = []
    for k in (0, 1):
        pt = add(cam_w, scl(add(scl(axd[2], -1.0), scl(axd[k], 0.2)), scale))
        c = mulv(vp, pt + [1.0])
        sg.append(1.0 if c[k] / c[3] > 0 else -1.0)
    tl, tr, tu, td = (math.tan(a) for a in fov)
    # what the eye itself sees (its own frustum in the picture), and the picture's margin beyond it
    el, er, eu, ed = (math.tan(a) for a in fov_e)
    inner = [qrot(rel_q, [cx, cy, -1.0]) for cx, cy in ((el, eu), (er, eu), (el, ed), (er, ed))]
    ix = [c[0] / -c[2] for c in inner if c[2] < 0]
    iy = [c[1] / -c[2] for c in inner if c[2] < 0]
    worst = worst_edge = 0.0
    for k in range(60):
        if k < 40 and ix and iy:
            tx, ty = rng.uniform(min(ix), max(ix)), rng.uniform(min(iy), max(iy))
        else:
            tx, ty = rng.uniform(tl, tr), rng.uniform(td, tu)
        dl = norm([tx, ty, -1.0])
        dist = rng.uniform(0.3, 300.0) * scale
        pw = add(eye_w, scl([sum(axd[k][i] * dl[k] for k in range(3)) for i in range(3)], dist))
        game = mulv(vp, pw + [1.0])
        got = mulv(corr, game)
        want = [2 * (tx - tl) / (tr - tl) - 1, 2 * (ty - td) / (tu - td) - 1]
        err = max(abs(sg[0] * got[0] / got[3] - want[0]), abs(sg[1] * got[1] / got[3] - want[1]))
        if k < 40:
            worst = max(worst, err)
        else:
            worst_edge = max(worst_edge, err)
        if abs(rel_pos[1]) < 1e-6 and abs(rel_pos[2]) < 1e-6:  # level eyes: the game's depth, bit for bit
            if got[2] != game[2] or got[3] != game[3]:
                fails.append(f"{label}: 0.6.4 the depth changed ({got[2]} {got[3]} against {game[2]} {game[3]})")
                break
    B_STATS["n"] += 1
    B_STATS["worst"] = max(B_STATS["worst"], worst)
    B_STATS["worst_edge"] = max(B_STATS["worst_edge"], worst_edge)
    if worst > 1e-4 or worst_edge > 1e-3:
        fails.append(f"{label}: 0.6.4 the game's frustum from the eye off by {worst:.2e} (NDC; {worst_edge:.2e} in "
                     f"its margin)")
    # the eye's own frustum inside the picture the headset is given (its margin, degrees)
    for cx, cy in ((el, eu), (er, eu), (el, ed), (er, ed)):
        c = qrot(rel_q, [cx, cy, -1.0])
        if c[2] >= 0:
            fails.append(f"{label}: 0.6.4 an eye's corner behind the camera")
            continue
        x, y = c[0] / -c[2], c[1] / -c[2]
        m = min(math.atan(x) - fov[0], fov[1] - math.atan(x), fov[2] - math.atan(y), math.atan(y) - fov[3])
        B_STATS["margin"] = min(B_STATS["margin"], math.degrees(m))
        if m < 0:
            fails.append(f"{label}: 0.6.4 the eye sees past the game's frustum ({math.degrees(m):.1f} deg)")


def camera_position_from(vp):
    """The camera's place: where every ray of the view-projection meets (its w row and x, y rows vanish there)."""
    a = [vp[0][:3], vp[1][:3], vp[3][:3]]
    b = [-vp[0][3], -vp[1][3], -vp[3][3]]
    m = [r[:] + [0.0] for r in a] + [[0.0, 0.0, 0.0, 1.0]]
    mi = inv(m)
    return [sum(mi[i][k] * b[k] for k in range(3)) for i in range(3)]


def qpitch(a):
    return (math.cos(a / 2), math.sin(a / 2), 0.0, 0.0)


def plan_a4(fovs, eye_qs, head_q, centre, fp_body):
    head_inv = qconj(head_q)
    top, bottom = -10.0, 10.0
    corners = []
    for e in range(2):
        q = qmul(head_inv, eye_qs[e])
        for k in range(4):
            c = qrot(q, [math.tan(fovs[e][k & 1]), math.tan(fovs[e][2 + (k >> 1)]), -1.0])
            corners.append(c)
            el = math.atan2(c[1], -c[2])
            top, bottom = max(top, el), min(bottom, el)
    pitch = 0.5 * (top + bottom)
    cam_q = qmul(head_q, qpitch(pitch))
    to_cam = qconj(qpitch(pitch))
    hmax = 0.0
    for c in corners:
        cc = qrot(to_cam, c)
        hmax = max(hmax, abs(cc[0]) / -cc[2])
    h = min(math.atan(hmax) + MARGIN_H, CAP)
    v = min(0.5 * (top - bottom) + MARGIN_V, CAP)
    if fp_body:
        ej = qrot(head_q, EYE_FROM_JOINT)
        neck = add(sub(centre, ej), EYE_FROM_JOINT)
        hl = math.hypot(neck[0], neck[2])
        if hl > 0.4:
            neck[0] *= 0.4 / hl
            neck[2] *= 0.4 / hl
        neck[1] = min(max(neck[1], -1.2), 0.4)
        off = add(ej, neck)
    else:
        off = list(EYE_FROM_JOINT)
    return cam_q, 2 * v, math.tan(h) / math.tan(v), off, pitch, h, v


A4_STATS = {"old": 0.0, "new": 0.0, "n": 0, "near_miss": 99.0, "pitch": 0.0}


def a4_fovs(rng):
    # the test's own pair, or a random asymmetric pair (each eye mirrored across), some tilted outward a little
    if rng.random() < 0.3:
        return FOVS, 0.0
    l, r = math.radians(rng.uniform(-55, -40)), math.radians(rng.uniform(35, 50))
    u, d = math.radians(rng.uniform(38, 50)), math.radians(rng.uniform(-58, -42))
    return [[l, r, u, d], [-r, -l, u, d]], math.radians(rng.choice((0.0, 0.0, 3.0)))


def a4_case(rng, port, m, up, psx, psy, label):
    fails = []
    scale = 100.0
    fovs, cant = a4_fovs(rng)
    q, c, eyes = head_pose(rng)
    # each eye's orientation: the head's, turned outward by `cant` about the head's up
    eyes = [(eyes[0][0], qmul(q, qaxis([0, 1, 0], cant))), (eyes[1][0], qmul(q, qaxis([0, 1, 0], -cant)))]
    centre = scl(add(eyes[0][0], eyes[1][0]), 0.5)
    joint = [rng.uniform(-5000, 5000) for _ in range(3)]
    for fp_body in (1, 0):
        cam_q, fovy, aspect, off, pitch, h, v = plan_a4(fovs, [eyes[0][1], eyes[1][1]], q, centre, fp_body)
        fwd = Port.map_dir(m, qrot(cam_q, [0, 0, -1]))
        upv = Port.map_dir(m, qrot(cam_q, [0, 1, 0]))
        eye_c = add(joint, scl(Port.map_dir(m, off), scale))
        view = engine_view(eye_c, add(eye_c, scl(fwd, scale)), upv)
        proj = perspective(fovy, aspect, psx, psy, near=4.0)
        split = decompose(mul(proj, view))
        if split is None:
            fails.append(f"{label}: A4 decompose found no camera")
            continue
        p_s, v_s, f = split
        if dot(view[1][0:3], up) * dot(qrot(cam_q, [0, 1, 0]), [0, 1, 0]) < -1e-6:
            fails.append(f"{label}: A4 first person upside down")
        inv_q = qconj(cam_q)
        vp = mul(proj, view)
        # 0.5.3's culling camera for the comparison: the head's own axes, 5 degrees every side, symmetric
        hv_old = max(max(abs(x[0]), abs(x[1])) for x in fovs) + math.radians(5)
        vv_old = max(max(abs(x[2]), abs(x[3])) for x in fovs) + math.radians(5)
        fwd_o = Port.map_dir(m, qrot(q, [0, 0, -1]))
        vp_old = mul(perspective(2 * vv_old, math.tan(hv_old) / math.tan(vv_old), psx, psy, near=4.0),
                     engine_view(eye_c, add(eye_c, scl(fwd_o, scale)), Port.map_dir(m, qrot(q, [0, 1, 0]))))
        for e, (p_e, q_e) in enumerate(eyes):
            # what tasm2vr.cpp keeps: g_frame_rel_c against the pitched camera
            rel_pos = qrot(inv_q, sub(p_e, centre))
            rel_q = qmul(inv_q, q_e)
            corr = port.eye_correction(p_s, f, rel_pos, rel_q, fovs[e], scale)
            eye_w = add(eye_c, scl(Port.map_dir(m, sub(p_e, centre)), scale))
            ax = [Port.map_dir(m, qrot(q_e, b)) for b in ([1, 0, 0], [0, 1, 0], [0, 0, 1])]
            p_truth = eye_truth_projection(proj, fovs[e], psx, psy)
            v_truth = eye_view(eye_w, ax)
            w = worst_error(rng, corr, vp, p_truth, v_truth, eye_w, ax, scale)
            if w > 1e-4:
                fails.append(f"{label}: A4 (fp_body {fp_body}), eye {e} off by {w:.2e} (NDC)")
            b_check(rng, fails, f"{label}: A4 (fp_body {fp_body}), eye {e}", port, p_s, f, vp, rel_pos, rel_q, q_e,
                    eye_w, lambda v: Port.map_dir(m, v), fovs[e], scale)
            # every point this eye sees from NEAR_OK on (along its ray) is inside the engine's frustum (what it culls with)
            tl, tr, tu, td = (math.tan(a) for a in fovs[e])
            for k in range(60):
                if k < 4:
                    tx, ty = (tl, tr)[k & 1], (tu, td)[k >> 1]  # the corners themselves
                else:
                    tx, ty = rng.uniform(tl, tr), rng.uniform(td, tu)
                d = norm([tx, ty, -1.0])
                for dist in (NEAR_OK, 1.0, 30.0, 300.0) if k < 4 else (rng.uniform(NEAR_OK, 300.0),):
                    pw = add(eye_w, scl([sum(ax[j][i] * d[j] for j in range(3)) for i in range(3)], dist * scale))
                    cl = mulv(vp, pw + [1.0])
                    if not (cl[3] > 0 and abs(cl[0]) <= cl[3] * (1 + 1e-6) and abs(cl[1]) <= cl[3] * (1 + 1e-6)):
                        fails.append(f"{label}: A4 eye {e} sees a point {dist:.2f} m away the engine culls")
                        break
                # how near the coverage holds at the corners (the eyes are 3.2 cm off the centre)
                if k < 4:
                    lo = 0.01
                    while lo < 2.0:
                        pw = add(eye_w, scl([sum(ax[j][i] * d[j] for j in range(3)) for i in range(3)], lo * scale))
                        cl = mulv(vp, pw + [1.0])
                        if cl[3] > 0 and abs(cl[0]) <= cl[3] and abs(cl[1]) <= cl[3]:
                            break
                        lo += 0.01
                    A4_STATS.setdefault("worst_near", 0.0)
                    A4_STATS["worst_near"] = max(A4_STATS["worst_near"], lo)
                    if cant == 0.0:
                        lo = 0.01
                        while lo < 2.0:
                            pw = add(eye_w, scl([sum(ax[j][i] * d[j] for j in range(3)) for i in range(3)], lo * scale))
                            cl = mulv(vp_old, pw + [1.0])
                            if cl[3] > 0 and abs(cl[0]) <= cl[3] and abs(cl[1]) <= cl[3]:
                                break
                            lo += 0.01
                        A4_STATS.setdefault("worst_near_old", 0.0)
                        A4_STATS["worst_near_old"] = max(A4_STATS["worst_near_old"], lo)
        if fp_body:
            # B: unclamped, the eyes' centre moves exactly as the tracked eyes do (a head turn or a lean, 1:1)
            q2 = qmul(q, qaxis([0, 1, 0], rng.uniform(-0.6, 0.6)))
            c2 = add(c, [rng.uniform(-0.1, 0.1) for _ in range(3)])
            e2 = [add(c2, qrot(q2, [-0.032, 0, 0])), add(c2, qrot(q2, [0.032, 0, 0]))]
            centre2 = scl(add(e2[0], e2[1]), 0.5)
            _, _, _, off2, _, _, _ = plan_a4(fovs, [q2, q2], q2, centre2, 1)
            n1 = add(sub(centre, qrot(q, EYE_FROM_JOINT)), EYE_FROM_JOINT)
            n2 = add(sub(centre2, qrot(q2, EYE_FROM_JOINT)), EYE_FROM_JOINT)
            if max(math.hypot(n[0], n[2]) for n in (n1, n2)) < 0.4 and all(-1.2 < n[1] < 0.4 for n in (n1, n2)):
                moved = sub(off2, off)
                want = sub(centre2, centre)
                if max(abs(x - y) for x, y in zip(moved, want)) > 1e-9:
                    fails.append(f"{label}: B, the eyes do not move as the tracked eyes do")
            # a lean of 1.5 m: his neck goes 0.4 m at most across
            far = add(centre, [1.2, -0.3, -0.9])
            _, _, _, off3, _, _, _ = plan_a4(fovs, [q, q], q, far, 1)
            neck = sub(off3, qrot(q, EYE_FROM_JOINT))
            if math.hypot(neck[0], neck[2]) > 0.4 + 1e-9:
                fails.append(f"{label}: B, a 1.5 m lean moves the neck {math.hypot(neck[0], neck[2]):.2f} m across")
            # the area the engine culls with, against 0.5.3's (5 degrees every side, symmetric)
            hv_old = max(max(abs(x[0]), abs(x[1])) for x in fovs) + math.radians(5)
            vv_old = max(max(abs(x[2]), abs(x[3])) for x in fovs) + math.radians(5)
            if cant == 0.0:
                A4_STATS["old"] += math.tan(hv_old) * math.tan(vv_old)
                A4_STATS["new"] += math.tan(h) * math.tan(v)
                A4_STATS["n"] += 1
                A4_STATS["pitch"] = pitch
        else:
            if off != EYE_FROM_JOINT:
                fails.append(f"{label}: the neck camera's eyes move")
    return fails


# ---------------------------------------------------------------------------------------------------------------
# 0.6.2 cutscenes around him (option "cutscenes" 0), line for line: tasm2vr.cpp plan_eyes + plan_cutscene (A4's frustum
# with the port's 10-degree margin, the head's turn and place against where he faced and stood as the cutscene began,
# 0.5 m at most) and engine_camera.cpp game_camera_basis + build_inputs' cutscene branch (the room mapped with THIS
# step's cutscene camera: levelled, or its whole basis). Checked for cutscene cameras pitched and rolled (some straight
# up or down), any recentre (anchor place and yaw) and any start yaw:
#  - both eyes exact (the owned path: g_frame_rel_c against the pitched camera);
#  - the horizon level (Keep the horizon level on): a head with no roll sees no roll, the engine's right and each eye's
#    right square to the world's up, however the cutscene camera pitches and rolls;
#  - the view the same for any recentre yaw / place (only the head's movement since the start counts);
#  - the head as it began sees along the cutscene camera's yaw (level) or exactly its view (whole basis);
#  - a turn of the cutscene camera about the up turns the view by as much (the anchor follows it; a cut moves the view);
#  - the head's place 1:1 within 0.5 m of the start, 0.5 m at most beyond;
#  - every point either eye sees from 60 cm on inside the engine's frustum (no black sky where he looks).

CINE_MARGIN = math.radians(10.0)
CINE_RNG = random.Random(62)
CINE_REACH = 0.5
CINE_STATS = {"n": 0, "vertical": 0, "clamped": 0, "level": 0, "whole": 0, "worst_eye": 0.0, "worst_tilt": 0.0}


def tracking_yaw(q):
    fw = qrot(q, [0, 0, -1])
    return math.atan2(-fw[0], -fw[2])


def yaw_q(a):
    return qaxis([0, 1, 0], a)


def game_camera_basis(pos, target, up, world_up, level, mirror):  # engine_camera.cpp
    F = sub(target, pos)
    lf = math.sqrt(dot(F, F))
    if lf < 1e-6:
        return None
    F = scl(F, 1 / lf)
    U = sub(up, scl(F, dot(up, F)))
    lu = math.sqrt(dot(U, U))
    have_up = lu > 1e-6
    if have_up:
        U = scl(U, 1 / lu)
    if level:
        W = norm(world_up)
        fw = dot(F, W)
        flat = sub(F, scl(W, fw))
        if math.sqrt(dot(flat, flat)) < 0.05:
            if not have_up:
                return None
            s = 1.0 if fw < 0 else -1.0
            flat = scl(sub(U, scl(W, dot(U, W))), s)
        lfl = math.sqrt(dot(flat, flat))
        if lfl < 1e-6:
            return None
        f, u = scl(flat, 1 / lfl), W
    else:
        if not have_up:
            return None
        f, u = F, U
    r = scl(cross(f, u), mirror)
    return r, u, f


def bmap(b, v):
    r, u, f = b
    return [v[0] * r[i] + v[1] * u[i] - v[2] * f[i] for i in range(3)]


def plan_eyes(fovs, rel_eyes, margin):  # tasm2vr.cpp plan_eyes (A4)
    head_q = rel_eyes[0][1]
    centre = scl(add(rel_eyes[0][0], rel_eyes[1][0]), 0.5)
    head_inv = qconj(head_q)
    top, bottom, corners = -10.0, 10.0, []
    for e in range(2):
        q = qmul(head_inv, rel_eyes[e][1])
        for k in range(4):
            c = qrot(q, [math.tan(fovs[e][k & 1]), math.tan(fovs[e][2 + (k >> 1)]), -1.0])
            corners.append(c)
            el = math.atan2(c[1], -c[2])
            top, bottom = max(top, el), min(bottom, el)
    pitch = 0.5 * (top + bottom)
    cam_q = qmul(head_q, qpitch(pitch))
    to_cam = qconj(qpitch(pitch))
    hmax = 0.0
    for c in corners:
        cc = qrot(to_cam, c)
        if cc[2] < -1e-3:
            hmax = max(hmax, abs(cc[0]) / -cc[2])
    h = min(math.atan(hmax) + margin, CAP)
    v = min(0.5 * (top - bottom) + margin, CAP)
    return head_q, cam_q, centre, 2 * v, math.tan(h) / math.tan(v)


def plan_cutscene(fovs, rel_eyes, origin):  # tasm2vr.cpp plan_cutscene: room vectors from the start
    head_q, cam_q, centre, fovy, aspect = plan_eyes(fovs, rel_eyes, CINE_MARGIN)
    if origin is None:
        origin = (tracking_yaw(head_q), centre)
    to_start = qconj(yaw_q(origin[0]))
    fwd = qrot(to_start, qrot(cam_q, [0, 0, -1]))
    upv = qrot(to_start, qrot(cam_q, [0, 1, 0]))
    off = qrot(to_start, sub(centre, origin[1]))
    reach = math.sqrt(dot(off, off))
    if reach > CINE_REACH:
        off = scl(off, CINE_REACH / reach)
    return dict(cam_q=cam_q, centre=centre, fovy=fovy, aspect=aspect, fwd=fwd, up=upv, off=off, origin=origin,
                to_start=to_start)


def hook_cutscene(plan, gpos, gtarget, gup, world_up, level, mirror, scale):  # engine_camera.cpp build_inputs
    b = game_camera_basis(gpos, gtarget, gup, world_up, level, mirror)
    eye_c = add(gpos, scl(bmap(b, plan["off"]), scale))
    return b, eye_c, bmap(b, plan["fwd"]), bmap(b, plan["up"])


def rel_to_anchor(anchor_pos, anchor_yaw, p, q):  # relative_to_anchor
    inv = qconj(yaw_q(anchor_yaw))
    return qrot(inv, sub(p, anchor_pos)), qmul(inv, q)


def tracked_eyes(c, q, cant):
    return [(add(c, qrot(q, [-0.032, 0, 0])), qmul(q, qaxis([0, 1, 0], cant))),
            (add(c, qrot(q, [0.032, 0, 0])), qmul(q, qaxis([0, 1, 0], -cant)))]


def cutscene_camera(rng, up, up_axis, kind):
    e1, e2 = (up_axis + 1) % 3, (up_axis + 2) % 3
    a = rng.uniform(-math.pi, math.pi)
    if kind == "vertical":  # straight up or down, or within 2.3 degrees of it (the basis from its up)
        p = math.copysign(math.pi / 2 - rng.choice((0.0, rng.uniform(0.0, 0.04))), rng.uniform(-1, 1))
    else:
        p = rng.uniform(-1.3, 1.3)
    roll = rng.uniform(-0.8, 0.8)
    flat = [0.0] * 3
    flat[e1], flat[e2] = math.cos(a), math.sin(a)
    F = add(scl(flat, math.cos(p)), scl(up, math.sin(p)))
    right0 = cross(F, up)
    if math.sqrt(dot(right0, right0)) < 1e-6:
        right0 = cross(F, flat)  # (straight up or down: its picture's sides from the yaw)
    right0 = norm(right0)
    up0 = cross(right0, F)
    rolled = add(scl(up0, math.cos(roll)), scl(right0, math.sin(roll)))
    gpos = [rng.uniform(-5000, 5000) for _ in range(3)]
    gup = add(scl(rolled, rng.uniform(0.5, 2.0)), scl(F, rng.uniform(-0.3, 0.3)))  # (an up input not square to it)
    return gpos, add(gpos, scl(F, 300.0)), gup, F, rolled


def cine_case(rng, port, up, up_axis, psx, psy, label):
    fails = []
    scale = 100.0
    mirror = port.up_sign * port.yaw_sign
    fovs, cant = a4_fovs(rng)
    for level in (True, False):
        kind = "vertical" if (level and rng.random() < 0.25) else "any"
        gpos, gtarget, gup, F, rolled = cutscene_camera(rng, up, up_axis, kind)
        CINE_STATS["vertical"] += kind == "vertical"
        CINE_STATS["level" if level else "whole"] += 1
        # the start: a head somewhere in the room, any yaw, a little pitch and roll; the recentre anywhere, any yaw
        q_s = qmul(yaw_q(rng.uniform(-math.pi, math.pi)), qmul(qaxis([1, 0, 0], rng.uniform(-0.4, 0.4)),
                                                                qaxis([0, 0, 1], rng.uniform(-0.2, 0.2))))
        c_s = [rng.uniform(-1.5, 1.5), rng.uniform(1.0, 1.9), rng.uniform(-1.5, 1.5)]
        # now: the head turned (no roll: the horizon check) and moved (sometimes past the reach)
        q_n = qmul(yaw_q(rng.uniform(-math.pi, math.pi)), qaxis([1, 0, 0], rng.uniform(-1.0, 1.0)))
        step = [rng.uniform(-1, 1) for _ in range(3)]
        reach = rng.choice((rng.uniform(0.0, 0.45), rng.uniform(0.55, 1.5)))
        c_n = add(c_s, scl(norm(step), reach))
        views = []
        for anchor in range(2):  # the same head with two different recentres: the same view
            a_pos = [rng.uniform(-2, 2), rng.uniform(1.0, 1.9), rng.uniform(-2, 2)]
            a_yaw = rng.uniform(-math.pi, math.pi)
            rel_s = [rel_to_anchor(a_pos, a_yaw, p, q) for p, q in tracked_eyes(c_s, q_s, cant)]
            rel_n = [rel_to_anchor(a_pos, a_yaw, p, q) for p, q in tracked_eyes(c_n, q_n, cant)]
            start = plan_cutscene(fovs, rel_s, None)
            plan = plan_cutscene(fovs, rel_n, start["origin"])
            b, eye_c, fwd, upv = hook_cutscene(plan, gpos, gtarget, gup, up, level, mirror, scale)
            views.append((eye_c, fwd, upv))
            view = engine_view(eye_c, add(eye_c, scl(fwd, scale)), upv)
            proj = perspective(plan["fovy"], plan["aspect"], psx, psy, near=10.0)
            split = decompose(mul(proj, view))
            if split is None:
                fails.append(f"{label}: cutscene decompose found no camera")
                continue
            p_s, v_s, f = split
            # the room (anchor axes) in the world: eye_c + B * R(-yaw0) * (p - centre) * scale
            to_world = lambda v: bmap(b, qrot(plan["to_start"], v))
            inv_q = qconj(plan["cam_q"])
            vp = mul(proj, view)
            for e, (p_e, q_e) in enumerate(rel_n):
                rel_pos = qrot(inv_q, sub(p_e, plan["centre"]))
                rel_q = qmul(inv_q, q_e)
                corr = port.eye_correction(p_s, f, rel_pos, rel_q, fovs[e], scale)
                eye_w = add(eye_c, scl(to_world(sub(p_e, plan["centre"])), scale))
                ax = [to_world(qrot(q_e, bv)) for bv in ([1, 0, 0], [0, 1, 0], [0, 0, 1])]
                p_truth = eye_truth_projection(proj, fovs[e], psx, psy)
                v_truth = eye_view(eye_w, ax)
                w = worst_error(rng, corr, vp, p_truth, v_truth, eye_w, ax, scale)
                CINE_STATS["worst_eye"] = max(CINE_STATS["worst_eye"], w)
                b_check(rng, fails, f"{label}: cutscene, eye {e}", port, p_s, f, vp, rel_pos, rel_q, q_e, eye_w, to_world,
                        fovs[e], scale)
                if w > 1e-4:
                    fails.append(f"{label}: cutscene (level {level}, {kind}), eye {e} off by {w:.2e} (NDC)")
                if level and cant == 0.0:  # (eyes canted outward are each a little rolled when the head pitches)
                    tilt = abs(dot(ax[0], up))
                    CINE_STATS["worst_tilt"] = max(CINE_STATS["worst_tilt"], tilt)
                    if tilt > 1e-6:
                        fails.append(f"{label}: cutscene, eye {e}'s horizon tilted ({tilt:.2e}) by a cutscene camera's roll")
                # what this eye sees from 60 cm on is inside the engine's frustum (culled where he looks: nothing)
                tl, tr, tu, td = (math.tan(a) for a in fovs[e])
                for k in range(12):
                    tx, ty = ((tl, tr)[k & 1], (tu, td)[(k >> 1) & 1]) if k < 4 else (rng.uniform(tl, tr),
                                                                                    rng.uniform(td, tu))
                    d = norm([tx, ty, -1.0])
                    dist = (NEAR_OK, 300.0)[k & 1] if k < 4 else rng.uniform(NEAR_OK, 300.0)
                    pw = add(eye_w, scl([sum(ax[j][i] * d[j] for j in range(3)) for i in range(3)], dist * scale))
                    cl = mulv(vp, pw + [1.0])
                    if not (cl[3] > 0 and abs(cl[0]) <= cl[3] * (1 + 1e-6) and abs(cl[1]) <= cl[3] * (1 + 1e-6)):
                        fails.append(f"{label}: cutscene eye {e} sees a point {dist:.2f} m away the engine culls")
                        break
            if level:
                # the room's up IS the world's up: the horizon level whatever the cutscene camera's pitch and roll
                room_up = to_world([0.0, 1.0, 0.0])
                tilt = max(abs(x - y) for x, y in zip(room_up, up))
                CINE_STATS["worst_tilt"] = max(CINE_STATS["worst_tilt"], tilt)
                if tilt > 1e-6:
                    fails.append(f"{label}: cutscene, the room's up is not the world's ({tilt:.2e})")
                right_eng = view[0][0:3]
                if cant == 0.0 and abs(dot(right_eng, up)) > 1e-6:
                    fails.append(f"{label}: cutscene, the engine's view rolled with the cutscene camera")
                if dot(view[1][0:3], up) < -1e-6:
                    fails.append(f"{label}: cutscene upside down")
            # the head's place: 1:1 within the reach, the reach at most
            moved = math.sqrt(dot(sub(eye_c, gpos), sub(eye_c, gpos))) / scale
            want = min(reach, CINE_REACH)
            CINE_STATS["clamped"] += reach > CINE_REACH and anchor == 0
            if abs(moved - want) > 1e-6:
                fails.append(f"{label}: cutscene, the eyes {moved:.3f} m from its camera, not {want:.3f}")
        if len(views) == 2:
            d = max(max(abs(x - y) for x, y in zip(views[0][i], views[1][i])) for i in range(3))
            if d > 1e-6 * scale:
                fails.append(f"{label}: cutscene, the view depends on the recentre ({d:.2e})")
        # the head as it began: level, it looks along the cutscene camera's yaw; whole, exactly its view (no pitch or
        # roll at the start, as the cutscene camera's own picture)
        a_yaw = rng.uniform(-math.pi, math.pi)
        q0 = yaw_q(rng.uniform(-math.pi, math.pi)) if not level else q_s
        rel0 = [rel_to_anchor([0.3, 1.6, -0.2], a_yaw, p, q) for p, q in tracked_eyes(c_s, q0, 0.0)]
        p0 = plan_cutscene(fovs, rel0, None)
        b0, eye0, _, _ = hook_cutscene(p0, gpos, gtarget, gup, up, level, mirror, scale)
        head_f = bmap(b0, qrot(p0["to_start"], qrot(rel0[0][1], [0, 0, -1])))
        head_u = bmap(b0, qrot(p0["to_start"], qrot(rel0[0][1], [0, 1, 0])))
        if level:
            hf = sub(head_f, scl(up, dot(head_f, up)))
            if kind != "vertical":
                ff = norm(sub(F, scl(up, dot(F, up))))
                if math.sqrt(dot(hf, hf)) > 1e-3 and dot(norm(hf), ff) < 1 - 1e-6:
                    fails.append(f"{label}: cutscene, the head as it began does not look along the camera's yaw")
            else:
                uf = sub(rolled, scl(up, dot(rolled, up)))
                if math.sqrt(dot(uf, uf)) > 1e-3 and math.sqrt(dot(hf, hf)) > 1e-3:
                    s = 1.0 if dot(F, up) < 0 else -1.0
                    if dot(norm(hf), scl(norm(uf), s)) < 1 - 1e-6:
                        fails.append(f"{label}: cutscene, straight up/down: not the picture's top ahead")
        else:
            uu = norm(sub(gup, scl(F, dot(gup, F))))
            if max(abs(x - y) for x, y in zip(head_f, F)) > 1e-6 or max(abs(x - y) for x, y in zip(head_u, uu)) > 1e-6:
                fails.append(f"{label}: cutscene (whole basis), the head as it began does not see the camera's view")
        if max(abs(x - y) for x, y in zip(eye0, gpos)) > 1e-6 * scale:
            fails.append(f"{label}: cutscene, the head as it began is not at the cutscene camera")
        # the cutscene camera turned about the up by phi (a pan, or a cut): the view turns by phi (the anchor follows)
        if kind != "vertical":
            phi = rng.uniform(-math.pi, math.pi)
            rot = qaxis(up, phi)
            plan1 = plan_cutscene(fovs, rel0, p0["origin"])
            _, _, fw1, up1 = hook_cutscene(plan1, gpos, gtarget, gup, up, level, mirror, scale)
            t2 = add(gpos, qrot(rot, sub(gtarget, gpos)))
            _, _, fw2, up2 = hook_cutscene(plan1, gpos, t2, qrot(rot, gup), up, level, mirror, scale)
            if max(abs(x - y) for x, y in zip(qrot(rot, fw1), fw2)) > 1e-6 or \
                    max(abs(x - y) for x, y in zip(qrot(rot, up1), up2)) > 1e-6:
                fails.append(f"{label}: cutscene, a turn of its camera does not turn the view by as much")
        CINE_STATS["n"] += 1
    return fails


def main():
    rng = random.Random(52)
    fails = []
    cases = 0
    old_wrong = [0]
    flips_y = 0
    for up_axis in range(3):
        for up_sign in (1.0, -1.0):
            for psx, psy in ((1.0, 1.0), (1.0, -1.0), (-1.0, 1.0), (-1.0, -1.0)):
                for k in range(25):
                    label = (f"{'+' if up_sign > 0 else '-'}{'XYZ'[up_axis]} up, projection x {psx:+.0f} "
                             f"y {psy:+.0f}, case {k}")
                    before = old_wrong[0]
                    fails += run_case(rng, up_axis, up_sign, psx, psy, label, old_wrong)
                    if psx > 0 and psy < 0:
                        flips_y += 1
                        if old_wrong[0] == before:
                            fails.append(f"{label}: 0.5.1's up would have been right here (the diagnosis is wrong)")
                    elif psx > 0 and old_wrong[0] != before:
                        fails.append(f"{label}: 0.5.1's up wrong without a y flip")
                    cases += 1
    for f in fails[:25]:
        print("FAIL", f)
    if fails:
        print(f"test_camera: {len(fails)} failed of {cases} cases")
        sys.exit(1)
    print(f"test_camera: all {cases} cases hold (6 world axes x 4 projection flips: the up, the projection's y and the "
          f"turn learned; first person never mirrored or upside down; both eyes exact in first and third person; the "
          f"hands where the eyes see them). 0.5.1's up from the split view was wrong in all {flips_y} cases with a "
          f"y-flipped projection and right in every other.")
    print(f"test_camera: 0.6.0 plan_camera (A4 pitched culling camera, B eyes on his head joint): both eyes exact, every "
          f"point either eye sees from {NEAR_OK * 100:.0f} cm on inside the engine's frustum (at the very corners from "
          f"{A4_STATS['worst_near'] * 100:.0f} cm on along the ray; 0.5.3's from {A4_STATS['worst_near_old'] * 100:.0f} cm), the eyes 1:1 with the tracked eyes, the neck 0.4 m at most across; "
          f"the test's own eyes' frustum pitched {math.degrees(A4_STATS['pitch']):+.1f} deg, tan h * tan v "
          f"{A4_STATS['new'] / max(1, A4_STATS['n']):.3f} against 0.5.3's {A4_STATS['old'] / max(1, A4_STATS['n']):.3f} "
          f"({100 * (1 - A4_STATS['new'] / max(1e-9, A4_STATS['old'])):.0f}% less area to cull in, the uncanted eyes).")
    print(f"test_camera: 0.6.2 cutscenes around him: {CINE_STATS['n']} cutscene views ({CINE_STATS['level']} with the "
          f"horizon kept level, {CINE_STATS['whole']} with the camera's whole basis; {CINE_STATS['vertical']} cutscene "
          f"cameras straight up or down; {CINE_STATS['clamped']} heads past the 0.5 m reach), cutscene cameras pitched "
          f"and rolled, any recentre place and yaw, any start yaw: both eyes exact (worst {CINE_STATS['worst_eye']:.1e} "
          f"NDC), the horizon level (the room's up the world's to {CINE_STATS['worst_tilt']:.1e}; no roll from the "
          f"camera), the view the same for any recentre, the head as it began on the camera's yaw (or its exact view), "
          f"a turn of the camera turns the view by as much, the head 1:1 within 0.5 m, everything the eyes see from "
          f"{NEAR_OK * 100:.0f} cm on inside the engine's frustum.")
    print(f"test_camera: 0.6.4 the game's frustum from each eye's place (vr/eye_frustum.h, first person and cutscenes "
          f"around him, {B_STATS['n']} eye views): every point where the headset shows it from the eye's place through "
          f"the camera's turn and its own frustum (worst {B_STATS['worst']:.1e} NDC where the eye looks, {B_STATS['worst_edge']:.1e} in the picture's margin), the game's depth kept bit for bit, "
          f"each eye's own frustum inside the picture ({B_STATS['margin']:.1f} deg to spare at the least).")


if __name__ == "__main__":
    main()
