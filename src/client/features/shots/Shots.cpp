// The other player's shots from a vehicle that its copy here does not fire itself (#76). A drive-by mod (any weapon at
// the wheel, an aim of its own) shoots by its own code, which runs for its own player only: the copy here sat still while
// that player shot, and neither saw the other's shots. Each game tells the bullets its player fires from a vehicle
// (CWeapon::DoBulletImpact: where from, where to, the weapon), and the other game draws them on that player's copy: the
// tracer, the muzzle flash and the shot's sound. A copy that fired itself meanwhile (the game's own drive-by goes over by
// its pad) is left to its own shots, so they do not come twice. The hits count as before: the shooter's game reports them.
// The guns fixed on a vehicle (the Hunter's, the Seasparrow's, the Rustler's, the Predator's) go over the same way: the
// copy never fires them (CVehicle::ProcessWeapons runs for a player's vehicle only).
#include <algorithm>
#include <cmath>
#include <map>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "features/shots/Shots.h"
#include "shared/api/net-session/Session.h"
#include "shared/game/Game.h"
#include "shared/game/de/Addr.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"

namespace coop {

namespace {
using namespace game;
using game::de::Id;

constexpr uint64_t kWaitMs = 200;      // a bullet is drawn this late: the copy's own shot by the pad comes meanwhile
constexpr uint64_t kOwnShotMs = 400;   // a copy that fired itself this recently draws its own
constexpr float kDrawRange = 200.0f;
constexpr int kMaxPerFrame = 8;

struct Bullet {
    Vec3 from, to;
    uint8_t weapon;
};
struct Queued {
    uint8_t player;
    Bullet b;
    uint64_t at;
};
std::vector<Bullet> g_ours;   // this frame's, to send
std::vector<Queued> g_theirs;
std::map<uint8_t, uint64_t> g_copyFired;  // when each player's copy here fired a bullet of its own
std::map<uint8_t, uint64_t> g_soundMs;    // its last shot's sound here: a shotgun's pellets are one shot
std::map<uint8_t, uint64_t> g_traceMs;    // its last shot's trace here: one a shot (a shotgun's pellets too)

using DoBulletImpactFn = void(__fastcall*)(void*, CEntity*, CEntity*, CVector*, CVector*, void*, int);
DoBulletImpactFn g_origImpact = nullptr;
void __fastcall HookDoBulletImpact(void* weapon, CEntity* by, CEntity* victim, CVector* start, CVector* end, void* hit,
                                   int incremental) {
    g_origImpact(weapon, by, victim, start, end, hit, incremental);
    if (!Net().Online() || !by || !start || !end) return;
    CPlayerPed* me = FindPlayerPed(0);
    if (by->IsPed()) {
        if (RemotePlayer* rp = Players::Instance().FindByPed((CPed*)by)) {
            g_copyFired[rp->id] = NowMs();
            if (uint64_t& last = g_traceMs[rp->id]; NowMs() - last >= 50) {
                last = NowMs();
                CVector to = victim && hit ? *(CVector*)hit : *end;
                int weap = weapon ? Field<int32_t>(weapon, 0) : 0;
#ifdef __ANDROID__
                if (game::de::Has(Id::CBulletTraces_AddTrace))
                    game::Call<void>(DE(CBulletTraces_AddTrace), start, &to, weap, by);  // Android: AddTrace(CVector*, CVector*, int, CEntity*)
#else
                if (game::de::Has(Id::CBulletTraces_AddTrace))
                    game::Call<void>(DE(CBulletTraces_AddTrace), &weap, by, start, &to, 1.0f);
#endif
            }
            return;
        }
        if ((CPed*)by != me || !me->InVehicle() || (int)g_ours.size() >= kMaxPerFrame) return;
        CVector to = victim && hit ? *(CVector*)hit : *end;
        g_ours.push_back({{start->x, start->y, start->z}, {to.x, to.y, to.z}, (uint8_t)Field<int32_t>(weapon, 0x00)});
    } else if (by->IsVehicle()) {
        // vehicle fixed machine guns fired by our vehicle (DE routes FireFixedMachineGuns through FireInstantHit -> DoBulletImpact)
        if (!me || !me->InVehicle() || me->Vehicle() != (CVehicle*)by || (int)g_ours.size() >= kMaxPerFrame) return;
        CVector to = victim && hit ? *(CVector*)hit : *end;
        g_ours.push_back({{start->x, start->y, start->z}, {to.x, to.y, to.z}, 38});  // minigun
    }
}

void Handle(uint8_t from, Reader& r) {
    int n = std::min<int>(r.U8(), kMaxPerFrame);
    uint64_t at = NowMs() + kWaitMs;
    for (int i = 0; i < n; ++i) {
        Bullet b{r.Vec(), r.Vec(), r.U8()};
        if (!r.Ok()) return;
        if (b.weapon >= 22 && b.weapon <= 38) g_theirs.push_back({from, b, at});  // the guns: pistol to minigun
    }
}

void Draw(RemotePlayer& rp, const Bullet& b) {
    CVector from{b.from.x, b.from.y, b.from.z}, to{b.to.x, b.to.y, b.to.z};
    CPlayerPed* me = FindPlayerPed(0);
    if (!rp.ped || !me || rp.ped->AreaCode() != me->AreaCode() || (rp.ped->GetPosition() - me->GetPosition()).Length() > kDrawRange)
        return;
    CVector dir = to - from;
    float len = dir.Length();
    if (len < 0.01f || len > 1000.0f) return;
    dir = dir * (1.0f / len);
    int weap = (int)b.weapon;
#ifdef __ANDROID__
    if (game::de::Has(Id::CBulletTraces_AddTrace))
        game::Call<void>(DE(CBulletTraces_AddTrace), &from, &to, weap, (CEntity*)rp.ped);  // Android: AddTrace(CVector*, CVector*, int, CEntity*)
#else
    if (game::de::Has(Id::CBulletTraces_AddTrace))
        game::Call<void>(DE(CBulletTraces_AddTrace), &weap, (CEntity*)rp.ped, &from, &to, 1.0f);
#endif
    if (game::de::Has(Id::Fx_c_TriggerGunshot))
        game::Call<void>(DE(Fx_c_TriggerGunshot), (CEntity*)rp.ped, (void*)nullptr, &from, &dir, true, (CEntity*)nullptr);
    uint64_t& sound = g_soundMs[rp.id];
    if (NowMs() - sound < 60) return;
    sound = NowMs();
    if (game::de::Has(Id::CAEPedWeaponAudioEntity_WeaponFire))
        game::Call<void>(DE(CAEPedWeaponAudioEntity_WeaponFire), (uint8_t*)rp.ped + 0x4F8, weap, (uintptr_t)rp.ped, 0u);
}

class Shots : public Module {
public:
    const char* Name() const override { return "Shots"; }
    void OnInstallHooks() override {
        if (game::de::Has(Id::CWeapon_DoBulletImpact))
            mem::HookFn(DE(CWeapon_DoBulletImpact), &HookDoBulletImpact, &g_origImpact, "CWeapon::DoBulletImpact");
        Net().SetHandler(proto::G_BULLET, &Handle);
    }
    void OnSessionEnd() override { g_ours.clear(), g_theirs.clear(), g_copyFired.clear(), g_traceMs.clear(); }
    void OnPeerLeave(uint8_t id) override {
        g_copyFired.erase(id);
        g_theirs.erase(std::remove_if(g_theirs.begin(), g_theirs.end(), [id](const Queued& q) { return q.player == id; }), g_theirs.end());
    }
    void OnPostProcess() override {
        if (!Net().Online()) return g_ours.clear();
        if (!g_ours.empty()) {
            Writer w(proto::G_BULLET);
            w.U8((uint8_t)g_ours.size());
            for (const Bullet& b : g_ours) w.Vec(b.from), w.Vec(b.to), w.U8(b.weapon);
            Net().Send(proto::CH_STATE, w);
            g_ours.clear();
        }
        uint64_t now = NowMs();
        for (auto it = g_theirs.begin(); it != g_theirs.end();) {
            if (it->at > now) {
                ++it;
                continue;
            }
            RemotePlayer* rp = Players::Instance().Get(it->player);
            auto fired = g_copyFired.find(it->player);
            bool own = fired != g_copyFired.end() && now - fired->second < kOwnShotMs + kWaitMs;
            if (rp && core::IsPlayerReady() && !own) Draw(*rp, it->b);
            it = g_theirs.erase(it);
        }
    }

    static Shots& Instance() {
        static Shots s;
        return s;
    }
};

struct Reg {
    Reg() { core::RegisterModule(&Shots::Instance()); }
} g_reg;
}  // namespace

}  // namespace coop
