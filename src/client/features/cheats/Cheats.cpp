// Cheats that change the shared world (weather, game speed, traffic, pedestrians, themes, car behaviour) work in both
// games: the other game applies the same cheat (CCheat::ApplyCheat), a switch only when its own state differs. Cheats
// for the player alone (weapons, money, health, wanted level, vehicles, body, skills) stay in the game where they were
// typed.
#include <cstdlib>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "entities/session/Flow.h"
#include "common/lib/util/Util.h"
#include "shared/api/net-session/Session.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"
#include "shared/game/Script.h"
#include "shared/ui/chat/Chat.h"

namespace coop {

namespace {
using namespace game;
using game::script::Cmd;

constexpr int kCheats = 117;  // DE: the table built by sub_14106F4D0
// DE: the ids are the 1.0 ids + 11 from id 3 on (14 = HESOYAM, 17 = sunny, 22 = faster clock, 37 = blow up all cars)
constexpr int kShift = 11;

// the 1.0 numbering of the cheats that change the shared world
bool WorldCheat(int id) {
    if (id < 3 + kShift || id >= kCheats) return false;
    switch (id - kShift) {
    case 6: case 7: case 8: case 9: case 10:  // weather
    case 11: case 12: case 13:                // faster clock, faster and slower gameplay
    case 14: case 15: case 16:                // mayhem, bounty, everyone armed
    case 26: case 27: case 28:                // blow up all cars, invisible cars, perfect handling
    case 30: case 31: case 32: case 33: case 34: case 35:  // green lights, aggressive drivers, pink/black traffic, water
    case 39: case 40: case 41: case 42: case 43: case 44: case 45: case 46: case 47: case 48: case 49:  // themes, gangs
    case 53: case 54: case 55: case 56: case 57: case 58:  // nitro, floating cars, midnight, orange sky, storms
    case 69: case 70: case 74: case 75:       // riot, funhouse, reduced and country traffic
        return true;
    }
    return false;
}
// DE: a cheat with a function (non-null in the table ApplyCheat indexes) acts at once, the rest toggle a flag byte the
// game's systems read. A function that toggles state of its own is applied here whenever the other game's player
// typed it: Limitation: two games whose state differed stay apart, the 1.0 flag compare needs a state byte per function.
bool HasFunc(int id) { return Ref<uint64_t>(DE(CCheat_m_aCheatFuncs) + (uintptr_t)id * 8) != 0; }
uint8_t& Flag(int id) { return Ref<uint8_t>(DE(CCheat_m_aCheatsActive) + id); }

// the matched cheat reaches CCheat::ApplyCheat(id, 0, 0) from the typed-text matcher (sub_14107BD00), the one call site
// every typed cheat goes through
using ApplyFn = int64_t (*)(int64_t, int64_t, int64_t);
ApplyFn g_origApply = nullptr;
int64_t HookCheatTyped(int64_t id, int64_t a2, int64_t a3) {
    if (flow::InSharedWorld() && id >= 0 && id < kCheats && WorldCheat((int)id)) {
        Writer w(proto::G_CHEAT);
        w.U8((uint8_t)id);
        w.U8(HasFunc((int)id) ? 1 : !Flag((int)id));  // applied right after this: a switch flips
        Net().Send(proto::CH_RELIABLE, w);
        LOGI("Cheat %d typed: sent", (int)id);
    }
    return g_origApply(id, a2, a3);
}

class Cheats : public Module {
public:
    const char* Name() const override { return "Cheats"; }

    void OnInstallHooks() override {
        if (!game::de::Has(game::de::Id::CCheat_AddToCheatString_call) || !game::de::Has(game::de::Id::CCheat_ApplyCheat) ||
            !game::de::Has(game::de::Id::CCheat_m_aCheatsActive) || !game::de::Has(game::de::Id::CCheat_m_aCheatFuncs)) {
            LOGE("Cheats: address rows unresolved: cheat sync is off");
            return;
        }
        m_hooked = true;
        mem::RedirectCallFn(DE(CCheat_AddToCheatString_call), &HookCheatTyped, &g_origApply);
        Net().SetHandler(proto::G_CHEAT, [](uint8_t from, Reader& r) {
            int id = r.U8();
            bool on = r.U8() != 0;
            if (!r.Ok() || !WorldCheat(id) || !core::IsPlayerReady() || !flow::InSharedWorld()) return;
            CPlayerPed* me = FindPlayerPed(0);
            CPedClothesDesc look{};
            bool hasLook = me && me->ClothesDesc();
            if (hasLook) look = *me->ClothesDesc();
            int melee = me ? me->Weapons()[1].type : 0;
            int current = me ? me->ActiveWeapon().type : 0;
            if (HasFunc(id) || (Flag(id) != 0) != on) Call<int64_t>(DE(CCheat_ApplyCheat), (int64_t)id, (int64_t)0, (int64_t)0);
            if (me && hasLook && memcmp(me->ClothesDesc(), &look, sizeof(look)) != 0) {
                *me->ClothesDesc() = look;
                if (me->PedState() != 50 && game::de::Has(game::de::Id::CClothes_RebuildPlayer))
                    Call<void>(DE(CClothes_RebuildPlayer), me, false);
                LOGD("Cheat %d: our clothes kept", id);
            }
            if (me) {
                int h = GetPedRef(me);
                if (me->Weapons()[1].type == 8 && melee != 8) {
                    Cmd(0x0555).I(h).I(8).Run();  // REMOVE_WEAPON_FROM_CHAR
                    if (melee) Cmd(0x01B2).I(h).I(melee).I(1).Run();  // GIVE_WEAPON_TO_CHAR: its own back
                    Cmd(0x01B9).I(h).I(current).Run();                // SET_CURRENT_CHAR_WEAPON
                    LOGD("Cheat %d: its katana taken back (%d in hand)", id, current);
                }
            }
            ui::TheChat().AddSystem(
                Format(TR("Чит-код от %s действует и у вас.", "The cheat %s entered works for you too."), Net().PeerName(from).c_str()));
            LOGI("Cheat %d from player %d applied", id, from);
        });
    }
    void OnPeerResync(uint8_t) override {
        if (!Net().IsHost() || !m_hooked) return;
        for (int id = 0; id < kCheats; ++id) {
            if (WorldCheat(id) && Flag(id) != 0) {
                Writer w(proto::G_CHEAT);
                w.U8((uint8_t)id);
                w.U8(1);
                Net().Send(proto::CH_RELIABLE, w);
            }
        }
    }

    // E2E (tools/e2e/worlda.py has no script channel into the game): SACOOP_E2E_WORLDA=1 on the server's host types
    // cheat 27 (everyone armed, a flag cheat) once a partner is in; both games print its flag ("E2E cheat: ...").
    void OnPostProcess() override {
        static const bool on = getenv("SACOOP_E2E_WORLDA") != nullptr;
        if (!m_hooked || !on || !core::IsPlayerReady() || !Net().Online() || NowMs() - m_e2eMs < 2000) return;
        m_e2eMs = NowMs();
        bool partner = false;
        for (auto& [id, peer] : Net().Peers()) partner |= id != Net().MyId();
        if (Net().IsHost() && !m_e2eSet && partner) {
            m_e2eSet = true;
            HookCheatTyped(27, 0, 0);
        }
        LOGI("E2E cheat: %s flag27 %d", Net().IsHost() ? "host" : "partner", Flag(27));
    }

    static Cheats& Instance() {
        static Cheats m;
        return m;
    }

private:
    uint64_t m_e2eMs = 0;
    bool m_hooked = false, m_e2eSet = false;
};

struct Reg {
    Reg() { core::RegisterModule(&Cheats::Instance()); }
} g_reg;
}  // namespace

}  // namespace coop
