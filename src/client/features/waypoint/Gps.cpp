// The road route for GPS while driving: finds car path route to the player's waypoint,
// partner waypoint, or mission destination.
#include "features/waypoint/Gps.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/lib/core/Core.h"

namespace coop {

namespace {
using namespace game;

constexpr int kTraces = 250;
constexpr uintptr_t kTraceSize = 0x30;

uintptr_t Trace(int i) { return DE(CRadar_ms_RadarTrace) + (uintptr_t)i * kTraceSize; }
bool InUse(int i) { return Ref<uint8_t>(Trace(i) + 0x29) & 2; }
bool IsTarget(int i) { return Ref<uint8_t>(Trace(i) + 0x2A) & 0x40; }

std::vector<CVector2D> g_route;
CVector2D g_target, g_partner;
bool g_targetOn = false, g_partnerOn = false;
bool g_mission = false;
uint64_t g_searchMs = 0;

float Dist(CVector2D a, CVector2D b) { return std::hypot(a.x - b.x, a.y - b.y); }

bool Target(CVector2D& out, CVector2D from) {
    g_mission = false;
    if (!game::de::Has(game::de::Id::CRadar_ms_RadarTrace)) return false;
    for (int i = 0; i < kTraces; ++i) {
        if (InUse(i) && IsTarget(i)) {
            out = {Ref<float>(Trace(i) + 0x08), Ref<float>(Trace(i) + 0x0C)};
            return true;
        }
    }
    if (g_partnerOn) {
        out = g_partner;
        return true;
    }
    float best = 1e30f;
    for (int k = 0; k < kTraces; ++k) {
        if (!InUse(k)) continue;
        uint8_t disp = Ref<uint8_t>(Trace(k) + 0x2A);
        uint8_t sprite = Ref<uint8_t>(Trace(k) + 0x28);
        // plain coordinate blip on radar with no sprite
        if ((disp & 3) && (disp >> 2) == 4 && sprite == 0) {
            CVector2D p{Ref<float>(Trace(k) + 0x08), Ref<float>(Trace(k) + 0x0C)};
            if (float d = Dist(p, from); d < best) {
                best = d;
                out = p;
                g_mission = true;
            }
        }
    }
    return g_mission;
}

void Drop() {
    g_targetOn = false;
    g_route.clear();
}

class Gps : public Module {
public:
    const char* Name() const override { return "Gps"; }

    void OnGameShutdown() override { Drop(); }

    void OnPostProcess() override {
        CPlayerPed* me = core::IsPlayerReady() ? FindPlayerPed(0) : nullptr;
        CVehicle* car = me ? me->VehicleIfIn() : nullptr;
        int type = car ? car->VehicleSubClass() : -1;
        CVector from = car ? car->GetPosition() : CVector{};
        CVector2D to, here{from.x, from.y};

        bool on = Cfg().gps && car && ((type >= 0 && type <= VEHICLE_TYPE_QUAD) || car->IsBike()) &&
                  !me->AreaCode() && Target(to, here);
        if (!on || Dist(here, to) < 30.0f) {
            Drop();
            return;
        }
        uint64_t now = NowMs();
        bool urgent = !g_targetOn || Dist(to, g_target) > 5.0f;
        if (now - g_searchMs < (urgent ? 250u : 1000u)) return;
        g_searchMs = now;
        g_target = to;
        g_targetOn = true;
    }

    static Gps& Instance() {
        static Gps m;
        return m;
    }
};

struct Reg {
    Reg() { core::RegisterModule(&Gps::Instance()); }
} g_reg;

}  // namespace

void gps::DrawRoute(const std::map<uint8_t, game::CVector2D>& remote) {
    g_partnerOn = !remote.empty();
    if (g_partnerOn) g_partner = remote.begin()->second;
    // DE HUD is driven by Unreal Engine widgets (WIDGET_RADAR, Slate/UMG);
    // 1.0's CSprite2d::Draw2DPolygon on CRadar::DrawBlips has no direct RenderWare/D3D9 draw surface here.
}

}  // namespace coop
