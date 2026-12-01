// Map waypoints. Each game sends its player's waypoint (the target set on the pause menu map) and shows the other
// players' ones on its radar and map as ordinary radar blips with the waypoint's sprite. They are blips of ours, found
// again by their sprite when a loaded world carries them (the host's snapshot is a save).
#include <cmath>
#include <cstdlib>
#include <map>
#include <string>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/api/net-session/Session.h"
#include "features/waypoint/Gps.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"

namespace coop {

namespace {
using namespace game;
using game::script::Cmd;

// DE: CRadar::ms_RadarTrace[250], 0x30 bytes: +8 CVector, +0x14 u16 counter, +0x28 u8 sprite, +0x29 flags (2 = in use), +0x2A
// display (0x40 = the map menu's target blip: sub_1411C2D50 sets it on the blip it makes, with sprite 64 [INFERENCE: the
// sprite byte it writes], size 5, colour 7). A blip's handle is index | counter << 16.
constexpr int kTraces = 250;
constexpr uintptr_t kTraceSize = 0x30;
constexpr int kWaypointSprite = 64;
uintptr_t Trace(int i) { return DE(CRadar_ms_RadarTrace) + (uintptr_t)i * kTraceSize; }
bool InUse(int i) { return Ref<uint8_t>(Trace(i) + 0x29) & 2; }
bool IsTarget(int i) { return Ref<uint8_t>(Trace(i) + 0x2A) & 0x40; }
int HandleOf(int i) { return i | (Ref<uint16_t>(Trace(i) + 0x14) << 16); }

std::map<uint8_t, CVector2D> g_remote;  // the other players' waypoints
std::map<uint8_t, int> g_blips;         // ... and their blips
bool g_sentOn = false;
CVector2D g_sent;
uint64_t g_pollMs = 0, g_e2eMs = 0;
int g_e2eStage = 0;
bool g_hooked = false;

// the blip the map menu placed, while it is in use
bool LocalWaypoint(CVector2D& out) {
    for (int i = 0; i < kTraces; ++i) {
        if (!InUse(i) || !IsTarget(i)) continue;
        const CVector& p = Ref<CVector>(Trace(i) + 0x08);
        out = {p.x, p.y};
        return true;
    }
    return false;
}

void RemoveBlip(int handle) { Cmd(0x0164).I(handle).Run(); }  // REMOVE_BLIP

void Show(uint8_t id, const CVector2D& p) {
    auto old = g_blips.find(id);
    if (old != g_blips.end()) RemoveBlip(old->second);
    int blip = 0;
    Cmd(0x0570).F(p.x).F(p.y).F(0.0f).I(kWaypointSprite).Out(&blip).Run();  // ADD_SPRITE_BLIP_FOR_COORD
    if (blip) Cmd(0x018B).I(blip).I(2).Run();                                // CHANGE_BLIP_DISPLAY: radar and map, no marker
    g_blips[id] = blip;
}

void Hide(uint8_t id) {
    auto it = g_blips.find(id);
    if (it != g_blips.end()) RemoveBlip(it->second);
    g_blips.erase(id);
    g_remote.erase(id);
}

class Waypoints : public Module {
public:
    const char* Name() const override { return "Waypoints"; }

    void OnInstallHooks() override {
        if (!game::de::Has(game::de::Id::CRadar_ms_RadarTrace)) {
            LOGE("Waypoints: the radar trace row is unresolved: waypoint sync is off");
            return;
        }
        g_hooked = true;
        Net().SetHandler(proto::G_WAYPOINT, [](uint8_t from, Reader& r) {
            bool on = r.U8() != 0;
            CVector2D p{r.F32(), r.F32()};
            if (!r.Ok() || !core::IsPlayerReady()) return;
            LOGI("Waypoint of player %d: %s %.0f, %.0f", from, on ? "set" : "cleared", p.x, p.y);
            if (on) {
                g_remote[from] = p;
                Show(from, p);
            } else {
                Hide(from);
            }
        });
    }
    void OnSessionStart() override {
        g_remote.clear();
        g_blips.clear();
        g_sentOn = false;
    }
    void OnSessionEnd() override {
        for (auto& [id, blip] : g_blips) RemoveBlip(blip);
        g_remote.clear();
        g_blips.clear();
    }
    void OnPeerJoin(uint8_t) override { g_sentOn = false; }  // a newcomer gets the current one
    void OnPeerLeave(uint8_t id) override { Hide(id); }

    // A save keeps its waypoint, so the host's world gave the partner the host's waypoint as his own (see Sweep for the
    // copies that come back as plain blips).
    void OnGameStarted() override {
        if (!g_hooked) return;
        g_blips.clear();  // the old world's blips are gone
        for (int i = 0; i < kTraces; ++i)
            if (InUse(i) && IsTarget(i) && Net().Online() && !Net().IsHost()) RemoveBlip(HandleOf(i));
        for (auto& [id, p] : g_remote) Show(id, p);
    }

    // A blip at another player's waypoint that is not ours is a copy the loaded world carried (the host's own target blip
    // in its snapshot, our blip in a world saved after it): the radar blips are in the save, and the radar loads after the
    // game starts. Swept every poll.
    void Sweep() {
        for (auto& [id, p] : g_remote) {
            auto mine = g_blips.find(id);
            for (int i = 0; i < kTraces; ++i) {
                if (!InUse(i) || (mine != g_blips.end() && HandleOf(i) == mine->second)) continue;
                if (std::fabs(Ref<float>(Trace(i) + 0x08) - p.x) < 1.0f && std::fabs(Ref<float>(Trace(i) + 0x0C) - p.y) < 1.0f) RemoveBlip(HandleOf(i));
            }
        }
    }

    void OnPostProcess() override {
        if (!g_hooked || !Net().Online() || NowMs() - g_pollMs < 500) return;
        g_pollMs = NowMs();
        if (core::IsPlayerReady()) Sweep();
        gps::DrawRoute(g_remote);
        E2e();
        CVector2D p;
        bool on = core::IsPlayerReady() && LocalWaypoint(p);
        if (on == g_sentOn && (!on || std::fabs(p.x - g_sent.x) + std::fabs(p.y - g_sent.y) < 1.0f)) return;
        g_sentOn = on;
        g_sent = p;
        Writer w(proto::G_WAYPOINT);
        w.U8(on);
        w.F32(p.x);
        w.F32(p.y);
        Net().Send(proto::CH_RELIABLE, w);
    }

    static Waypoints& Instance() {
        static Waypoints m;
        return m;
    }

private:
    // E2E (tools/e2e/worlda.py has no map menu): SACOOP_E2E_WORLDA=1 makes the server's host place a target blip at
    // (2400, -1650) as the map menu does (a blip with the 0x40 display bit). Both games print what they see every few
    // seconds ("E2E waypoint: ...": our target blip, the other players' waypoints and whether a blip of ours shows there).
    void E2e() {
        static const bool on = getenv("SACOOP_E2E_WORLDA") != nullptr;
        if (!on || !core::IsPlayerReady() || NowMs() - g_e2eMs < 2000) return;
        g_e2eMs = NowMs();
        if (Net().IsHost() && g_e2eStage == 0) {
            bool partner = false;
            for (auto& [id, peer] : Net().Peers()) partner |= id != Net().MyId();
            if (partner) {
                g_e2eStage = 1;
                int blip = 0;
                Cmd(0x0570).F(2400.0f).F(-1650.0f).F(0.0f).I(kWaypointSprite).Out(&blip).Run();
                if (blip) Ref<uint8_t>(Trace(blip & 0xFFFF) + 0x2A) |= 0x40;
                LOGI("E2E waypoint: host placed a target blip, handle %d", blip);
            }
        }
        CVector2D mine;
        bool has = LocalWaypoint(mine);
        int seen = 0;
        std::string sprites;
        for (auto& [id, p] : g_remote)
            for (int i = 0; i < kTraces; ++i)
                if (InUse(i) && !IsTarget(i) && std::fabs(Ref<float>(Trace(i) + 0x08) - p.x) < 1.0f && std::fabs(Ref<float>(Trace(i) + 0x0C) - p.y) < 1.0f) {
                    ++seen;
                    sprites += Format(" %d", Ref<uint8_t>(Trace(i) + 0x28));
                }
        LOGI("E2E waypoint: %s own %d (%.0f, %.0f) remote %zu shown %d sprites%s", Net().IsHost() ? "host" : "partner", has,
             has ? mine.x : 0.0f, has ? mine.y : 0.0f, g_remote.size(), seen, sprites.c_str());
    }
};

struct Reg {
    Reg() { core::RegisterModule(&Waypoints::Instance()); }
} g_reg;
}  // namespace

}  // namespace coop
