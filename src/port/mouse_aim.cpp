#include "mouse_aim.h"

#include <libultraship/libultraship.h>
#include "libultraship/src/Context.h"
#include <algorithm>
#include <cstdint>
#include <cmath>

extern "C" {
#include "sys.h"
#include <sf64context.h>
}

namespace {

constexpr float kTickSeconds = 1.0f / 30.0f; // game logic rate

float sTargetYaw = 0.0f;
float sTargetPitch = 0.0f;
float sYaw = 0.0f;
float sPitch = 0.0f;
float sAimWorldYaw = 0.0f; // all-range only: aim direction in world space (degrees)
float sPrevYaw = 0.0f;
float sPrevPitch = 0.0f;
float sPendingDx = 0.0f; // mouse pixels read by the render loop that the next logic frame has not consumed yet
float sPendingDy = 0.0f;
uint32_t sTickId = 0;

struct ReticleReg {
    uint32_t tick = 0xFFFFFFFFu;
    void* dest = nullptr;
    float m0[16] = {};
    float dYaw[3] = {};
    float dPitch[3] = {};
};
ReticleReg sReg[2];
bool sWasAllRange = false;
bool sCaptured = false;

bool Enabled() {
    return CVarGetInteger("gMouseAim", 0) != 0;
}

bool InFlight() {
    if (gPlayer == nullptr || gGameState != GSTATE_PLAY || gVersusMode ||
        (gLevelMode != LEVELMODE_ON_RAILS && gLevelMode != LEVELMODE_ALL_RANGE) ||
        gPlayer[0].state != PLAYERSTATE_ACTIVE) {
        return false;
    }
    const auto form = gPlayer[0].form;
    return form == FORM_ARWING || form == FORM_LANDMASTER || form == FORM_BLUE_MARINE;
}

bool AllRange() {
    return gLevelMode == LEVELMODE_ALL_RANGE;
}

// wrap an angle in degrees to [-180, 180]
float Wrap180(float a) {
    while (a > 180.0f) {
        a -= 360.0f;
    }
    while (a < -180.0f) {
        a += 360.0f;
    }
    return a;
}

void SetCapture(bool capture) {
    if (capture == sCaptured) {
        return;
    }
    auto window = Ship::Context::GetInstance()->GetWindow();
    window->SetMouseCapture(capture);
    if (capture) {
        window->GetMouseDelta(); // discard whatever accumulated before capture
    }
    sCaptured = capture;
}

} // namespace

extern "C" void MouseAim_Update(void) {
    sTickId++;
    const bool flying = Enabled() && InFlight();
    auto window = Ship::Context::GetInstance()->GetWindow();
    auto gui = window->GetGui();
    // The full menu (Esc) freezes the aim. A menu *bar* that is pinned open (gOpenMenuBar) must not: aim keeps
    // working, but the mouse is only captured (cursor hidden) once the bar is hidden (F1).
    const bool menuOpen = gui->GetMenu() != nullptr && gui->GetMenu()->IsVisible();
    const bool barOpen = gui->GetMenuBar() != nullptr && gui->GetMenuBar()->IsVisible();

    SetCapture(flying && !menuOpen && !barOpen);

    if (!flying) {
        sPrevYaw = sPrevPitch = 0.0f;
        sPendingDx = sPendingDy = 0.0f;
        sTargetYaw = sTargetPitch = sYaw = sPitch = 0.0f;
        sWasAllRange = false;
        return;
    }

    // All-range: start aiming straight ahead whenever we (re)enter that mode.
    if (AllRange() && !sWasAllRange) {
        sAimWorldYaw = gPlayer[0].yRot_114;
        sTargetPitch = sPitch = gPlayer[0].rot.x;
    } else if (!AllRange() && sWasAllRange) {
        sTargetYaw = sTargetPitch = sYaw = sPitch = 0.0f;
    }
    sWasAllRange = AllRange();
    if (menuOpen) {
        return; // freeze aim while the menu is up
    }

    sPrevYaw = sYaw;
    sPrevPitch = sPitch;
    Ship::Coords delta = window->GetMouseDelta(); // raw pixels moved since last tick, no OS acceleration
    delta.x += static_cast<decltype(delta.x)>(sPendingDx); // anything the render loop already read
    delta.y += static_cast<decltype(delta.y)>(sPendingDy);
    sPendingDx = sPendingDy = 0.0f;
    const float sensX = CVarGetFloat("gMouseAimSensX", 0.15f);
    const float sensY = CVarGetFloat("gMouseAimSensY", 0.15f);
    const float invert = (CVarGetInteger("gInvertYAxis", 0) == 1) ? -1.0f : 1.0f;
    const float range = CVarGetFloat("gMouseAimRange", 40.0f);

    // Mouse right -> rot.y decreases, mouse up -> rot.x decreases (matches stick right / stick up).
    sTargetPitch += static_cast<float>(delta.y) * sensY * invert;
    sTargetPitch = std::clamp(sTargetPitch, -range, range);
    if (AllRange()) {
        // The ship turns toward the aim, so keep the aim in world space and express it relative to the heading.
        const float heading = gPlayer[0].yRot_114;
        sAimWorldYaw -= static_cast<float>(delta.x) * sensX;
        float rel = std::clamp(Wrap180(sAimWorldYaw - heading), -range, range);
        sAimWorldYaw = heading + rel; // the aim can drag the heading around once it hits the edge of the cone
        sTargetYaw = rel;
    } else {
        sTargetYaw -= static_cast<float>(delta.x) * sensX;
        sTargetYaw = std::clamp(sTargetYaw, -range, range);
    }

    // Optional frame-time-independent smoothing (time constant in ms, 0 = raw).
    const float tauMs = CVarGetFloat("gMouseAimSmoothing", 0.0f);
    if (tauMs > 0.5f) {
        const float alpha = 1.0f - std::exp(-kTickSeconds / (tauMs * 0.001f));
        sYaw += (sTargetYaw - sYaw) * alpha;
        sPitch += (sTargetPitch - sPitch) * alpha;
    } else {
        sYaw = sTargetYaw;
        sPitch = sTargetPitch;
    }
}

extern "C" int MouseAim_Active(void) {
    return Enabled() && InFlight() ? 1 : 0;
}

extern "C" void MouseAim_GetAngles(float* yaw, float* pitch) {
    *yaw = sYaw;
    *pitch = sPitch;
}

extern "C" float MouseAim_FollowStrength(void) {
    // All-range has no fixed path, so the ship has to turn toward the aim for mouse flight to work at all.
    if (AllRange()) {
        return std::clamp(CVarGetFloat("gMouseAimFollowAllRange", 1.0f), 0.0f, 1.0f);
    }
    return std::clamp(CVarGetFloat("gMouseAimFollow", 0.0f), 0.0f, 1.0f);
}

extern "C" int MouseAim_AimTiltEnabled(void) {
    // The Landmaster uses Z/R for its jets and rolls, so it has its own separate option.
    if (gPlayer != nullptr && gPlayer[0].form == FORM_LANDMASTER) {
        return CVarGetInteger("gMouseAimTiltTank", 1) != 0 ? 1 : 0;
    }
    return CVarGetInteger("gMouseAimTiltL", 1) != 0 ? 1 : 0;
}

extern "C" void MouseAim_TankTurret(float bodyYaw, float* turretYaw, float* turretPitch) {
    // Turret yaw is relative to the tank body: total yaw = bodyYaw - turretYaw (same convention as rot.y).
    *turretYaw = std::clamp(bodyYaw - sYaw, -90.0f, 90.0f);
    // Stick-equivalent mapping from the game: unk_17C = stick * 0.7 - 8, limited to [-40, 0]; stick = -pitch / 0.68.
    *turretPitch = std::clamp(-sPitch * (0.7f / 0.68f) - 8.0f, -40.0f, 0.0f);
}

extern "C" int MouseAim_TankGroundSteady(void) {
    return CVarGetInteger("gMouseAimTankGroundTilt", 1) == 0 ? 1 : 0;
}

// ---- Render-rate Arwing reticle ----
extern "C" int MouseAim_RenderRateEnabled(void) {
    return (Enabled() && InFlight() && gPlayer[0].form == FORM_ARWING &&
            CVarGetInteger("gMouseAimRenderRate", 0) != 0)
               ? 1
               : 0;
}

extern "C" void MouseAim_RenderPoll(void) {
    if (!MouseAim_RenderRateEnabled()) {
        return;
    }
    auto window = Ship::Context::GetInstance()->GetWindow();
    auto gui = window->GetGui();
    if (gui->GetMenu() != nullptr && gui->GetMenu()->IsVisible()) {
        return; // aim is frozen while the full menu is open
    }
    const Ship::Coords d = window->GetMouseDelta();
    sPendingDx += static_cast<float>(d.x);
    sPendingDy += static_cast<float>(d.y);
}

// f = how far (0..1) the frame being drawn is between the previous and the current logic frame.
extern "C" int MouseAim_GetRenderOffset(float f, float* yawDeg, float* pitchDeg) {
    if (!MouseAim_RenderRateEnabled()) {
        return 0;
    }
    bool registered = false;
    for (const auto& r : sReg) {
        registered = registered || (r.dest != nullptr && r.tick == sTickId);
    }
    if (!registered) {
        return 0;
    }
    const float sensX = CVarGetFloat("gMouseAimSensX", 0.15f);
    const float sensY = CVarGetFloat("gMouseAimSensY", 0.15f);
    const float invert = (CVarGetInteger("gInvertYAxis", 0) == 1) ? -1.0f : 1.0f;
    const float range = CVarGetFloat("gMouseAimRange", 40.0f);

    // Same conventions as MouseAim_Update, applied to the pixels read since the last logic frame.
    float freshYaw = -sPendingDx * sensX;
    float freshPitch = sPendingDy * sensY * invert;
    freshYaw = std::clamp(sYaw + freshYaw, -range, range) - sYaw;
    freshPitch = std::clamp(sPitch + freshPitch, -range, range) - sPitch;

    // The interpolated reticle shows lerp(previous, current, f); the aim should already be at current + fresh.
    *yawDeg = (1.0f - f) * (sYaw - sPrevYaw) + freshYaw;
    *pitchDeg = (1.0f - f) * (sPitch - sPrevPitch) + freshPitch;
    return 1;
}

extern "C" void MouseAim_RegisterReticle(int index, void* mtxDest, const float* m0, const float* dYaw,
                                         const float* dPitch) {
    if (index < 0 || index > 1) {
        return;
    }
    ReticleReg& r = sReg[index];
    r.tick = sTickId;
    r.dest = mtxDest;
    for (int i = 0; i < 16; i++) {
        r.m0[i] = m0[i];
    }
    for (int i = 0; i < 3; i++) {
        r.dYaw[i] = dYaw[i];
        r.dPitch[i] = dPitch[i];
    }
}

extern "C" int MouseAim_GetReticle(int index, void** mtxDest, float* m0, float* dYaw, float* dPitch) {
    if (index < 0 || index > 1 || sReg[index].dest == nullptr || sReg[index].tick != sTickId) {
        return 0;
    }
    const ReticleReg& r = sReg[index];
    *mtxDest = r.dest;
    for (int i = 0; i < 16; i++) {
        m0[i] = r.m0[i];
    }
    for (int i = 0; i < 3; i++) {
        dYaw[i] = r.dYaw[i];
        dPitch[i] = r.dPitch[i];
    }
    return 1;
}
