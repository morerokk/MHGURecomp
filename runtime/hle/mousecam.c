// Mouse look on the hunt camera's own angles, not through the right stick. The stick turns the camera at a speed
// (past a round dead zone of about 39% tilt, faster with more tilt), so a mouse fed into it can't make small precise
// turns; here each count moved turns the camera by a fixed angle (MOUSECAM_DEG_PER_COUNT x [Mouse]
// MouseSensitivity), as in a PC game.
//
// The quest camera (uQuestCamera, 0xb00 bytes) keeps its angles as 16-bit units (0x10000 = a full turn): +0x9e8 /
// +0x9ec the pitch / yaw it heads for, +0x9e0 / +0x9e4 where it is (smoothed toward those each update), +0x9d8 /
// +0x9dc the angles the eye is placed by (the smoothed ones, the pitch then lifted off the ground). The stick handler
// (main+0x255CC; r0 = the camera, r1 = the game's invert option: bit 0 up / down, bit 1 left / right, from options
// byte +0x64, copied to +0x97c, or +0x980's for the second camera type) adds the stick's turn to +0x9e8 / +0x9ec,
// pitch clamped to +-0x3f00 (89 degrees). The game calls it only while the player may turn the camera (not in
// cutscenes, menus, while carving...), so it is hooked: after it, the mouse's movement since the last update goes to
// both the heading and the smoothed angles (no smoothing lag), with the game's invert option.
//
// While aiming (the Bow's R, a Bowgun's aim...) the stick turns the hunter instead and the camera follows: the
// handler isn't called, the hunter's turn is applied by 0x4a1738 (r0 = the player, r1 = which weapon's aim), to the
// hunter's yaw +0x14a0 and aim pitch +0x14b8 / +0x14bc (a float, -100 to 100; +0x2714, 16-bit units, for mode 1). The
// aim camera (0x226e84) takes +0x9ec from that yaw and +0x9e8 from that pitch, spread over its aim limits (camera
// parameters 0x1d up and 0x1e down, degrees), and steps +0x9d8 / +0x9dc straight toward them. So 0x4a1738 is hooked
// too, with the invert option for aiming (options byte +0x66), adding to the eye's angles as well (no lag).
// On a ballista (mode 2) the aim is a whole number from -100 (35 degrees down) to 100 (45 up) that the game truncates
// every update, so the mouse moves it in whole units (ballista_pitch).
//
// Walking while aimed with a bowgun (action 0002:016) runs both each update: 0x4a1738, then the stick handler, so the
// mouse goes to the camera. The yaw sticks (the hunter follows the camera), but the aim camera, still running, puts
// +0x9e8 back from the hunter's aim pitch, so the mouse couldn't aim up or down. So the aim camera is hooked as well:
// when it ran for this camera since the stick handler last did, its pitch follows the aim, and the mouse's pitch
// goes to the aim as in 0x4a1738's hook. Its yaw goes to the camera and also straight to the hunter's yaw and the
// eye's, which otherwise ease toward the camera's over many updates (it felt like the stick). (The Bow charging on the move runs both too, but not the aim camera: there
// the camera's own pitch is the aim, and stays the mouse's.)
//
// The stick itself only moves the heading, and the camera update (0x225308) eases +0x9e0 / +0x9e4 toward it each update
// (0x21c3cc: a share of the gap, times the update's frame time): turns start and stop softly. [Controls] StickCameraSmoothing = Off (issue
// #443) adds the stick's turn to the eased angles too, after the handler, as for the mouse (stick_unsmoothed).
//
// Where neither runs (villages, whose camera doesn't turn, or other cameras) host_input.c gives the mouse to the
// right stick as before (mousecam_active).
//
// The CameraLeft / Right / Up / Down game actions (runtime/actions.h; keys for players whose Control Type has no D-pad
// camera) turn the same angles the same way, at [Controls] CameraKeySpeed degrees a second while held: left / right as
// the mouse moved that way, up / down likewise (with the game's invert options, as the stick; not MouseInvertY), at
// CAMKEY_PITCH_SHARE of the speed. The right stick at full tilt turns about 166 degrees a second across and 62 up and
// down (measured 2026-12-10, 240 fps, quest 101): the default speed and the share match it.
#include <math.h>
#include <pthread.h>

#include "../config.h"
#include "../hle.h"
#include "input_view.h"
#include "mousecam.h"

#define FN_CAMERA_STICK 0x2255ccu  // uQuestCamera's right stick handler: r0 = the camera, r1 = the invert bits
#define FN_AIM_TURN     0x4a1738u  // the hunter's turn while aiming: r0 = the player, r1 = the mode
#define FN_CAM_PARAM    0x21eadcu  // (camera, parameter): s0 = the camera's parameter
#define FN_AIM_CAMERA   0x226e84u  // the aim camera's update: r0 = the camera
#define G_OPTIONS       0x1a8ca48u  // the game's options object *
#define OPT_AIM_INVERT  0x66u      // options byte: the invert bits while aiming
#define QC_PLAYER       0x85cu
#define QC_EYE_PITCH    0x9d8u
#define QC_EYE_YAW      0x9dcu
#define QC_PITCH_NOW    0x9e0u
#define QC_YAW_NOW      0x9e4u
#define QC_PITCH_TO     0x9e8u
#define QC_YAW_TO       0x9ecu
#define QC_PARAM_AIM_UP   0x1du
#define QC_PARAM_AIM_DOWN 0x1eu
#define PL_AIM_YAW      0x14a0u
#define PL_AIM_PITCH    0x14b8u    // (the float, and +4 the copy the camera reads)
#define PL_AIM_PITCH2   0x14bcu
#define PL_AIM_LEAN     0x2714u    // (mode 1's pitch: 16-bit units, +-AIM_LEAN_MAX)
#define AIM_LEAN_MAX    0x2000
#define AIM_PITCH_MAX   100.0f
#define UNITS_PER_DEG   (65536.0f / 360.0f)
#define PITCH_MAX       0x3f00     // (the stick handler's clamp)
#define MOUSECAM_DEG_PER_COUNT 0.08f
#define ACTIVE_NS 200000000ull     // the handler ran this recently: the mouse is the camera's
#define CAMKEY_PITCH_SHARE 0.375f  // (the camera keys' up / down speed, of CameraKeySpeed: the stick's 62 of 166)

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static float g_dx, g_dy;           // counts moved since the handler last ran (x right, y down)
static volatile uint64_t g_seen_ns;  // when a handler last ran
static float g_rest_yaw, g_rest_pitch;  // (the fractions of a unit left over, so slow movements add up)
static float g_trail_dx, g_trail_dy;    // (counts a smoothing setting still holds back)
static int g_log_on = -1;               // MHGU_MOUSECAM_LOG=1: every turn applied, with the camera's angles
static bool g_last_aim;                 // (the last turn went to the aiming hunter)
static uint32_t g_cam;             // (the game's thread) the camera the stick handler last had
static uint32_t g_stick_runs;      // (the game's thread) how many times it ran
static uint32_t g_aimcam_cam, g_aimcam_runs;  // (the game's thread) the camera the aim camera last ran for, at which g_stick_runs
static uint32_t g_aim_mode;        // (the game's thread) the mode 0x4a1738 last had

static bool sane(uint32_t a) { return a >= 0x08000000u && a < 0xF0000000u && !(a & 3); }

bool mousecam_active(void) {
    uint64_t seen = g_seen_ns;
    return seen && plat_now_ns() - seen < ACTIVE_NS;
}

void mousecam_add(float dx, float dy) {
    pthread_mutex_lock(&g_lock);
    g_dx += dx, g_dy += dy;
    pthread_mutex_unlock(&g_lock);
}

// The mouse's movement since the last update, as whole units of yaw and pitch (false: it didn't move).
static bool take_turn(uint32_t invert, int *iy, int *ip) {
    uint64_t now = plat_now_ns(), seen = g_seen_ns;
    g_seen_ns = now;
    pthread_mutex_lock(&g_lock);
    float dx = g_dx, dy = g_dy;
    g_dx = g_dy = 0;
    pthread_mutex_unlock(&g_lock);
    bool stale = !seen || now - seen >= ACTIVE_NS;
    if (stale) g_rest_yaw = g_rest_pitch = g_trail_dx = g_trail_dy = 0, dx = dy = 0;  // (moved while it didn't run)
    float sm = config_live_mouse_smoothing();  // (smoothing: each update takes the share of what is waiting that 1 - sm says)
    if (sm > 0.0f) {
        g_trail_dx += dx, g_trail_dy += dy;
        dx = g_trail_dx * (1.0f - sm), dy = g_trail_dy * (1.0f - sm);
        g_trail_dx -= dx, g_trail_dy -= dy;
        if (fabsf(g_trail_dx) < 0.01f && fabsf(dx) < 0.01f) g_trail_dx = 0, dx = 0;
        if (fabsf(g_trail_dy) < 0.01f && fabsf(dy) < 0.01f) g_trail_dy = 0, dy = 0;
    } else {
        g_trail_dx = g_trail_dy = 0;
    }
    // the camera keys: their speed for the time since the last update (none in the first: no time to measure)
    float key_yaw = 0, key_pitch = 0;
    unsigned keys = input_view_camera_keys();
    if (keys && !stale) {
        float step = (float)config_live_camera_key_speed() * UNITS_PER_DEG * (float)(now - seen) * 1e-9f;
        key_yaw = ((keys & 1) ? step : 0.0f) - ((keys & 2) ? step : 0.0f);    // (left raises the yaw: the mouse's right lowers it)
        step *= CAMKEY_PITCH_SHARE;
        key_pitch = ((keys & 4) ? step : 0.0f) - ((keys & 8) ? step : 0.0f);  // (up raises the pitch, as the mouse's up)
    }
    if (dx == 0 && dy == 0 && key_yaw == 0 && key_pitch == 0) return false;
    float s = MOUSECAM_DEG_PER_COUNT * UNITS_PER_DEG * config_live_mouse_sensitivity();
    float yaw = -dx * s, pitch = -dy * s * config_live_mouse_sensitivity_y();  // (right turns the yaw down, up raises the pitch: as the stick)
    if (config_live_mouse_invert_y()) pitch = -pitch;
    yaw += key_yaw, pitch += key_pitch;
    if (invert & 1) pitch = -pitch;
    if (invert & 2) yaw = -yaw;
    yaw += g_rest_yaw, pitch += g_rest_pitch;
    *iy = (int)yaw, *ip = (int)pitch;
    g_rest_yaw = yaw - (float)*iy, g_rest_pitch = pitch - (float)*ip;
    return true;
}

static int clamp_pitch(int p) { return p < -PITCH_MAX ? -PITCH_MAX : p > PITCH_MAX ? PITCH_MAX : p; }

static void log_turn(const char *what, uint32_t cam, int iy, int ip, uint32_t yaw0, uint32_t pitch0) {
    if (g_log_on < 0) g_log_on = getenv("MHGU_MOUSECAM_LOG") != NULL;
    if (!g_log_on) return;
    LOG("[mousecam] %s turn yaw %+d pitch %+d units; camera yaw %04x -> %04x, pitch %04x -> %04x\n", what, iy, ip, yaw0,
        LD32(cam + QC_YAW_TO) & 0xffffu, pitch0, LD32(cam + QC_PITCH_TO) & 0xffffu);
}

// (control file "camstat": where the hunt camera looks and whether the mouse has it)
void mousecam_status(void) {
    uint32_t cam = g_cam;
    if (!sane(cam)) return (void)LOG("[mousecam] no hunt camera seen yet (active %d)\n", mousecam_active());
    LOG("[mousecam] camera %08x active %d yaw %04x (now %04x) pitch %04x (now %04x) aim-last %d\n", cam, mousecam_active(),
        LD32(cam + QC_YAW_TO) & 0xffffu, LD32(cam + QC_YAW_NOW) & 0xffffu, LD32(cam + QC_PITCH_TO) & 0xffffu,
        LD32(cam + QC_PITCH_NOW) & 0xffffu, g_last_aim);
}

static int aim_pitch_turn(Cpu *c, uint32_t cam, uint32_t pl, uint32_t mode, int ip);

// [Controls] StickCameraSmoothing Off: the stick's turn this update (what the handler added to the heading) goes to the
// eased angles as well, so the camera turns with the stick instead of easing after it. Only the turn moves them: a
// gap the camera was already easing through (a reset behind the hunter) is kept.
static void stick_unsmoothed(uint32_t cam, uint32_t yaw_to0, uint32_t pitch_to0) {
    int dy = (int16_t)(uint16_t)(LD32(cam + QC_YAW_TO) - yaw_to0);
    int dp = (int16_t)LD32(cam + QC_PITCH_TO) - (int16_t)pitch_to0;
    if (dy) ST32(cam + QC_YAW_NOW, (LD32(cam + QC_YAW_NOW) + (uint32_t)dy) & 0xffffu);
    if (dp) ST32(cam + QC_PITCH_NOW, (uint32_t)clamp_pitch((int16_t)LD32(cam + QC_PITCH_NOW) + dp) & 0xffffu);
}

static void camera_stick(Cpu *c) {
    uint32_t cam = c->r[0], invert = c->r[1];
    bool aim_cam = cam == g_aimcam_cam && g_aimcam_runs == g_stick_runs;  // (the aim camera ran since the last time)
    bool unsmoothed = !aim_cam && sane(cam) && !config_live_stick_camera_smoothing();  // (aiming: the aim camera's angles)
    uint32_t yaw_to0 = unsmoothed ? LD32(cam + QC_YAW_TO) : 0, pitch_to0 = unsmoothed ? LD32(cam + QC_PITCH_TO) : 0;
    fnhook_call_original(c, FN_CAMERA_STICK);
    if (unsmoothed) stick_unsmoothed(cam, yaw_to0, pitch_to0);
    g_cam = cam, g_stick_runs++;
    int iy, ip;
    if (!take_turn(invert, &iy, &ip) || !sane(cam)) return;
    g_last_aim = false;
    uint32_t yaw0 = LD32(cam + QC_YAW_TO) & 0xffffu, pitch0 = LD32(cam + QC_PITCH_TO) & 0xffffu;
    if (iy) {
        ST32(cam + QC_YAW_TO, (LD32(cam + QC_YAW_TO) + (uint32_t)iy) & 0xffffu);
        ST32(cam + QC_YAW_NOW, (LD32(cam + QC_YAW_NOW) + (uint32_t)iy) & 0xffffu);
    }
    uint32_t pl = LD32(cam + QC_PLAYER);
    if (aim_cam && sane(pl)) {  // (the eye follows the hunter's aim: turn the hunter and the eye too, without their easing)
        if (iy) {
            ST32(pl + PL_AIM_YAW, (LD32(pl + PL_AIM_YAW) + (uint32_t)iy) & 0xffffu);
            ST32(cam + QC_EYE_YAW, (LD32(cam + QC_EYE_YAW) + (uint32_t)iy) & 0xffffu);
        }
        if (!ip) {
            if (g_log_on == 1) LOG("[mousecam] camera turn yaw %+d units (aiming); camera yaw %04x -> %04x\n", iy, yaw0, LD32(cam + QC_YAW_TO) & 0xffffu);
            return;
        }
        if ((LD8(LD32(G_OPTIONS) + OPT_AIM_INVERT) ^ invert) & 1) ip = -ip;  // (the aim's invert option; the fraction left stays the camera's way)
        int moved = aim_pitch_turn(c, cam, pl, g_aim_mode, ip);
        if (g_log_on == 1) LOG("[mousecam] camera turn yaw %+d units, aim pitch %+d units (moved %+d, mode %u); camera yaw %04x -> %04x\n", iy, ip, moved, g_aim_mode, yaw0, LD32(cam + QC_YAW_TO) & 0xffffu);
        return;
    }
    if (ip) {
        int to = (int16_t)LD32(cam + QC_PITCH_TO), next = clamp_pitch(to + ip);
        int now_p = clamp_pitch((int16_t)LD32(cam + QC_PITCH_NOW) + next - to);
        ST32(cam + QC_PITCH_TO, (uint32_t)next & 0xffffu);
        ST32(cam + QC_PITCH_NOW, (uint32_t)now_p & 0xffffu);
        if (next != to + ip) g_rest_pitch = 0;  // (at the limit)
    }
    log_turn("camera", cam, iy, ip, yaw0, pitch0);
}

static float cam_param(Cpu *c, uint32_t cam, uint32_t id) {
    c->r[0] = cam, c->r[1] = id;
    guest_call(c, FN_CAM_PARAM);
    return c->v.f[0];
}

// The hunter's aim pitch moved by ip camera units; the units the camera's pitch really moved (0 at the limits).
static int aim_pitch(Cpu *c, uint32_t cam, uint32_t pl, int ip) {
    int up = (int)(cam_param(c, cam, QC_PARAM_AIM_UP) * UNITS_PER_DEG + 0.5f);
    int down = (uint16_t)(int)(cam_param(c, cam, QC_PARAM_AIM_DOWN) * UNITS_PER_DEG + 0.5f);
    int range = (uint16_t)(up + down);  // (as the aim camera's: its pitch = -down + (aim + 100) * range / 200)
    if (!range) return 0;
    float units_per_aim = (float)range / (2.0f * AIM_PITCH_MAX);
    float was = LDF(pl + PL_AIM_PITCH), aim = was + (float)ip / units_per_aim;
    if (aim > AIM_PITCH_MAX) aim = AIM_PITCH_MAX, g_rest_pitch = 0;
    if (aim < -AIM_PITCH_MAX) aim = -AIM_PITCH_MAX, g_rest_pitch = 0;
    STF(pl + PL_AIM_PITCH, aim);
    STF(pl + PL_AIM_PITCH2, aim);
    return (int)((aim - was) * units_per_aim);
}

// The ballista's aim (mode 2) moved by ip camera units. Its aim (+0x14b8) is a whole number the game truncates every
// update (toward 0: a fraction written here would drag the aim back to 0 one unit an update), 100 = 45 degrees up and
// -100 = 35 degrees down; +0x2714 is made from it as 0x4a1738 does. The fraction of an aim unit waits for the next turn.
static void ballista_pitch(uint32_t pl, int ip) {
    static float rest;
    float was = (float)(int)LDF(pl + PL_AIM_PITCH);
    float per = (was > 0.0f || (was == 0.0f && ip > 0) ? 45.0f : 35.0f) * UNITS_PER_DEG / AIM_PITCH_MAX;
    float d = (float)ip / per + rest;
    int whole = (int)d;
    rest = d - (float)whole;
    float aim = was + (float)whole;
    if (aim > AIM_PITCH_MAX) aim = AIM_PITCH_MAX, rest = 0, g_rest_pitch = 0;
    if (aim < -AIM_PITCH_MAX) aim = -AIM_PITCH_MAX, rest = 0, g_rest_pitch = 0;
    STF(pl + PL_AIM_PITCH, aim);
    ST16(pl + PL_AIM_LEAN, (uint16_t)(int)(aim / AIM_PITCH_MAX * (aim >= 0.0f ? 45.0f : 35.0f) * 182.044449f + 0.5f));
}

// The aiming hunter's pitch moved by ip camera units, the eye's with it: the units the eye moved.
static int aim_pitch_turn(Cpu *c, uint32_t cam, uint32_t pl, uint32_t mode, int ip) {
    if (mode == 2) return ballista_pitch(pl, ip), 0;
    if (mode == 1) {
        int lean = (int16_t)LD16(pl + PL_AIM_LEAN) + ip;
        ST16(pl + PL_AIM_LEAN, lean < -AIM_LEAN_MAX ? -AIM_LEAN_MAX : lean > AIM_LEAN_MAX ? AIM_LEAN_MAX : lean);
        return 0;
    }
    int moved = aim_pitch(c, cam, pl, ip);
    ST32(cam + QC_EYE_PITCH, (LD32(cam + QC_EYE_PITCH) + (uint32_t)moved) & 0xffffu);
    return moved;
}

static void aim_turn(Cpu *c) {
    uint32_t pl = c->r[0], mode = c->r[1], cam = g_cam;
    fnhook_call_original(c, FN_AIM_TURN);
    g_aim_mode = mode;
    static uint32_t last_runs;
    bool stick_ran = g_stick_runs != last_runs;  // (some options keep the stick on the camera while aiming)
    last_runs = g_stick_runs;
    if (stick_ran || !sane(pl) || !sane(cam) || LD32(cam + QC_PLAYER) != pl) return;
    int iy, ip;
    if (!take_turn(LD8(LD32(G_OPTIONS) + OPT_AIM_INVERT), &iy, &ip)) return;
    g_last_aim = true;
    uint32_t yaw0 = LD32(pl + PL_AIM_YAW) & 0xffffu, pitch0 = LD32(cam + QC_EYE_PITCH) & 0xffffu;
    if (iy) {
        ST32(pl + PL_AIM_YAW, (LD32(pl + PL_AIM_YAW) + (uint32_t)iy) & 0xffffu);
        ST32(cam + QC_EYE_YAW, (LD32(cam + QC_EYE_YAW) + (uint32_t)iy) & 0xffffu);
    }
    if (!ip) return;
    aim_pitch_turn(c, cam, pl, mode, ip);
    if (g_log_on == 1) LOG("[mousecam] aim turn yaw %+d pitch %+d units; hunter yaw %04x -> %04x, eye pitch %04x -> %04x (mode %u)\n", iy, ip, yaw0, LD32(pl + PL_AIM_YAW) & 0xffffu, pitch0, LD32(cam + QC_EYE_PITCH) & 0xffffu, mode);
}

static void aim_camera(Cpu *c) {
    uint32_t cam = c->r[0];
    fnhook_call_original(c, FN_AIM_CAMERA);
    g_aimcam_cam = cam, g_aimcam_runs = g_stick_runs;
}

void mousecam_init(void) {
    g_log_on = getenv("MHGU_MOUSECAM_LOG") != NULL;
    fnhook_set(FN_CAMERA_STICK, hle_register("mousecam:camera_stick", camera_stick));
    fnhook_set(FN_AIM_TURN, hle_register("mousecam:aim_turn", aim_turn));
    fnhook_set(FN_AIM_CAMERA, hle_register("mousecam:aim_camera", aim_camera));
}
