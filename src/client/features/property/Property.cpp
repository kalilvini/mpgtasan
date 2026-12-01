// Bought property belongs to the shared world. Once the player buys a for-sale pickup, the game's buying threads
// (BUY_PRO, BUY1-3) launch BUYPRO1 (mission 134) with the property's index in $12620, and it shows the house and applies
// the purchase. Each game reports its own purchases and applies the other player's:
//  * an ordinary house (3..31) quietly, as BUYPRO1 does it but without its camera: the bought flag, no for-sale
//    pickup, the save house blip, the entrance and the garage;
//  * the three story purchases (0 Wang Cars, 1 Zero's RC shop, 2 Verdant Meadows) start mission chains, so only the
//    host's game applies the partner's one, with BUYPRO1 itself once the host is free. The partner gets the host's
//    ones with the host's world.
// After a world load the partner applies his purchases again: one made just before the host saved its world is not in it.
// DE: the main script's globals moved (mainV1.scm, docs/de/worlda_drops.md). Every "$N" below is the BYTE offset into
// CTheScripts::ScriptSpace, the operand of the script opcodes (04AE $12620 = k is bytes 4C 31 = 0x314C), like 1.0's.
// The layout is checked before use: a script space that does not look like it (flags other than 0/1, a for-sale pickup
// handle that is no pickup handle) turns the sync off instead of writing into the wrong variables.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <utility>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/session/Flow.h"
#include "shared/api/net-session/Session.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/lib/core/Core.h"
#include "shared/ui/chat/Chat.h"

namespace coop {

namespace {
using namespace game;
using game::script::Cmd;

constexpr int kProperties = 32;
// the garages BUYPRO1 activates (none for the rest)
const char* const kGarage[kProperties] = {nullptr, nullptr, nullptr, "BEACSV", "VESVGRG", "CN2GAR1", "BLOB69", "BLOB7",
                                          "BURBDOO", "BLOB6", "CARLAS1", "SAV1SFE", "CESAFE1", "SAV1SFW", "SVGSFS1",
                                          nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                                          nullptr, "BURBDO2"};

// mainV1.scm globals (byte offsets), the arrays indexed by the property: bought flags, for-sale pickups, blips, position
constexpr int kIndex = 12620, kBought = 2932, kPickup = 12420, kBlip = 12164, kPosX = 11776, kPosY = 11904, kPosZ = 12032;
constexpr int kMission = 134;  // BUYPRO1
constexpr int kNumPickups = 620;
constexpr uintptr_t kPickupSize = 0x24;  // CPickups::aPickUps element: reference index u16 +0x1E, type u8 +0x20

int32_t& Global(int offset) { return Ref<int32_t>(DE(CTheScripts_ScriptSpace) + offset); }
float GlobalF(int offset) { return Ref<float>(DE(CTheScripts_ScriptSpace) + offset); }
int32_t& Bought(int k) { return Global(kBought + 4 * k); }

// the pickup a handle (index | reference index << 16) names, or null once it is gone
uintptr_t PickupOf(int handle) {
    if (!game::de::Has(game::de::Id::CPickups_aPickUps)) return 0;
    uintptr_t p = DE(CPickups_aPickUps) + (uintptr_t)(handle & 0xFFFF) * kPickupSize;
    return (handle & 0xFFFF) < kNumPickups && Ref<uint8_t>(p + 0x20) && Ref<uint16_t>(p + 0x1E) == (uint16_t)(handle >> 16) ? p : 0;
}

bool LayoutOk() {
    for (int k = 0; k < kProperties; ++k) {
        int flag = Bought(k), pickup = Global(kPickup + 4 * k);
        if (flag != 0 && flag != 1) return false;
        if (pickup && ((pickup & 0xFFFF) >= kNumPickups || !(pickup >> 16))) return false;  // not a pickup handle (index | reference << 16)
    }
    return true;
}
bool Usable() {
    static bool warned = false;
    bool ok = LayoutOk();
    if (!ok && !warned) {
        LOGE("Property: the script space does not look like the DE main script's: property sync is off");
        for (int k = 0; k < kProperties; ++k)
            LOGE("Property: k %d flag %d pickup %d (entry %s) blip %d", k, Bought(k), Global(kPickup + 4 * k),
                 PickupOf(Global(kPickup + 4 * k)) ? "live" : "none", Global(kBlip + 4 * k));
    }
    warned = !ok;
    return ok;
}

void* FindScript(const char* name) {
    for (void* s = Ref<void*>(DE(CTheScripts_pActiveScripts)); s; s = Field<void*>(s, 0x00))  // next +0, name +0x10
        if (!_strnicmp((const char*)s + 0x10, name, 8)) return s;
    return nullptr;
}

std::vector<std::pair<uint8_t, int>> g_pending;  // (player, property) bought by the others, to apply here
std::set<int> g_mine;                             // partner: bought here this session
bool g_buying = false;                            // a BUYPRO1 runs
bool g_ours = false;                              // ... launched here for the host's partner
int g_buyIndex = -1;                              // ... for this property ($12620 when it began)
int g_e2eK = -1;                                  // E2E: the property under test

void ApplyQuietly(int k) {
    Bought(k) = 1;
    if (int pickup = Global(kPickup + 4 * k)) Cmd(0x0215).I(pickup).Run();  // REMOVE_PICKUP: the for-sale one
    int32_t& blip = Global(kBlip + 4 * k);
    float x = GlobalF(kPosX + 4 * k), y = GlobalF(kPosY + 4 * k), z = GlobalF(kPosZ + 4 * k);
    if (blip) Cmd(0x0164).I(blip).Run();                // REMOVE_BLIP
    Cmd(0x0570).F(x).F(y).F(z).I(35).Out(&blip).Run();  // ADD_SHORT_RANGE_SPRITE_BLIP_FOR_CONTACT_POINT: a save house
    Cmd(0x018B).I(blip).I(2).Run();                     // CHANGE_BLIP_DISPLAY: radar only
    Cmd(0x09B4).F(x).F(y).F(k == 31 ? 5.0f : 10.0f).I(16384).I(1).Run();  // SET_CLOSEST_ENTRY_EXIT_FLAG: the door opens
    if (kGarage[k]) Cmd(0x0299).S8(kGarage[k]).Run();                     // ACTIVATE_GARAGE
    Cmd(0x030C).I(1).Run();                                               // PLAYER_MADE_PROGRESS
}

// a story purchase, as its BUYn thread makes it; false while the host is busy
bool LaunchStoryPurchase(int k, bool& launched) {
    CPlayerPed* me = FindPlayerPed(0);
    if (!me || core::IsOnMission() || me->InVehicle() || me->AreaCode() != 0 || Ref<uint8_t>(DE(CCutsceneMgr_ms_running))) return false;
    char thread[8];
    snprintf(thread, sizeof(thread), "buy%d", k + 1);
    launched = FindScript(thread) != nullptr;  // gone: bought here already
    if (!launched) return true;
    CVector propPos{GlobalF(kPosX + 4 * k), GlobalF(kPosY + 4 * k), GlobalF(kPosZ + 4 * k)};
    float dist = (me->GetPosition() - propPos).Length();
    if (dist > 100.0f) {
        // Far away: do not launch BUYPRO1 camera pan across unstreamed map (avoids UE pure virtual crash)
        Cmd(0x0459).S8(thread).Run();  // TERMINATE_ALL_SCRIPTS_WITH_THIS_NAME
        ApplyQuietly(k);
        flow::WorldProgressed();
        return true;
    }
    Cmd(0x03DD).F(propPos.x).F(propPos.y).F(propPos.z).Run();  // LOAD_SCENE: stream property area first
    Global(kIndex) = k;
    Cmd(0x0459).S8(thread).Run();  // TERMINATE_ALL_SCRIPTS_WITH_THIS_NAME
    if (int pickup = Global(kPickup + 4 * k)) Cmd(0x0215).I(pickup).Run();  // REMOVE_PICKUP
    Cmd(0x0417).I(kMission).Run();  // LOAD_AND_LAUNCH_MISSION_INTERNAL BUYPRO1
    g_ours = true;
    return true;
}

void Send(int k) {
    Writer w(proto::G_PROPERTY);
    w.U8((uint8_t)k);
    Net().Send(proto::CH_RELIABLE, w);
}

class Property : public Module {
public:
    const char* Name() const override { return "Property"; }

    void OnInstallHooks() override {
        const game::de::Id need[] = {game::de::Id::CPickups_aPickUps};
        for (auto id : need)
            if (!game::de::Has(id)) {
                LOGE("Property: address row #%d unresolved: property sync is off", (int)id);
                return;
            }
        m_ready = true;
        Net().SetHandler(proto::G_PROPERTY, [](uint8_t from, Reader& r) {
            int k = r.U8();
            if (r.Ok() && k < kProperties && flow::InSharedWorld()) g_pending.emplace_back(from, k);
        });
    }
    void OnSessionEnd() override {
        g_pending.clear();
        g_mine.clear();
    }
    void OnGameStarted() override {
        if (!m_ready) return;
        g_buying = FindScript("buypro1") != nullptr;
        g_ours = false;
        m_gameStart = NowMs();
        if (!Net().Online() || Net().IsHost()) return;
        for (int k : g_mine) {
            if (k >= 3 && Bought(k)) continue;
            if (k >= 3) ApplyQuietly(k);
            Send(k);
            LOGI("Property %d: bought here before the world load, applied again", k);
        }
    }

    void OnPostProcess() override {
        if (!m_ready || !Net().Online() || !core::IsPlayerReady() || !Usable()) return;
        E2e();
        // a purchase made here
        bool buying = FindScript("buypro1") != nullptr;
        if (buying && !g_buying) g_buyIndex = Global(kIndex);
        // a story purchase belongs to the story: the partners get the host's world after it, as after a mission (it was
        // no mission for them, and they could buy the property again)
        if (!buying && g_buying && Net().IsHost() && g_buyIndex >= 0 && g_buyIndex < 3) flow::WorldProgressed();
        if (buying && !g_buying && !g_ours) {
            int k = Global(kIndex);
            if (k >= 0 && k < kProperties && flow::InSharedWorld()) {
                Send(k);
                if (!Net().IsHost()) g_mine.insert(k);
                LOGI("Property %d bought here", k);
            }
        }
        if (!buying) g_ours = false;
        g_buying = buying;

        for (auto it = g_pending.begin(); it != g_pending.end();) {
            auto [from, k] = *it;
            bool applied = false;
            if (k >= 3) {
                applied = !Bought(k);
                if (applied) ApplyQuietly(k);
            } else if (Net().IsHost() && !LaunchStoryPurchase(k, applied)) {
                ++it;
                continue;
            }  // a story purchase of the host comes to the partner with the host's world
            LOGI("Property %d bought by player %d: %s", k, from, applied ? "applied" : "not applied here");
            if (applied) {
                g_e2eK = k;
                ui::TheChat().AddSystem(Format(TR("Недвижимость, купленная %s, теперь есть и у вас.",
                                                  "The property %s bought is yours too now."),
                                               Net().PeerName(from).c_str()));
            }
            it = g_pending.erase(it);
        }
    }

    // E2E (tools/e2e/worlda.py): SACOOP_E2E_WORLDA=1 makes the server's host buy the first free ordinary house the way the
    // buying threads do (money, $12620 = k, BUYPRO1). Both games print the house's flag, for-sale pickup and blip ("E2E
    // property: ...") every few seconds: the partner's must show it bought, its pickup gone and the new blip.
    void E2e() {
        static const bool on = getenv("SACOOP_E2E_WORLDA") != nullptr;
        if (!on || NowMs() - m_e2eMs < 2000) return;
        m_e2eMs = NowMs();
        CPlayerPed* me = FindPlayerPed(0);
        bool partner = false;
        for (auto& [id, peer] : Net().Peers()) partner |= id != Net().MyId();
        if (!partner) m_partnerSince = 0;
        else if (!m_partnerSince) m_partnerSince = NowMs();
        if (g_e2eK < 0 && Net().IsHost() && partner && me && me->AreaCode() == 0 && !core::IsOnMission() && !FindScript("buypro1") &&
            NowMs() - m_partnerSince > 45000) {  // the partner is in the world by then
            if (!m_moved) {  // BUYPRO1 shows the house: its camera crashes the game with the house's ground not loaded, so go there first
                for (int k = 3; k < kProperties && m_k < 0; ++k)
                    if (!Bought(k) && PickupOf(Global(kPickup + 4 * k))) m_k = k;
                if (m_k < 0) {
                    LOGI("E2E property: host has no free house");
                    return;
                }
                Cmd(0x00A1).I(GetPedRef(me)).F(GlobalF(kPosX + 4 * m_k)).F(GlobalF(kPosY + 4 * m_k)).F(GlobalF(kPosZ + 4 * m_k) + 1.0f).Run();
                m_moved = NowMs();
                LOGI("E2E property: host goes to house %d", m_k);
                return;
            }
            if (NowMs() - m_moved < 8000) return;
            g_e2eK = m_k;
            LOGI("E2E property: host buying %d, before: bought %d pickup %s blip %d", g_e2eK, Bought(g_e2eK),
                 PickupOf(Global(kPickup + 4 * g_e2eK)) ? "alive" : "gone", Global(kBlip + 4 * g_e2eK));
            Cmd(0x0109).I(0).I(1000000).Run();  // ADD_SCORE: the price
            Bought(g_e2eK) = 1;                 // BUY_PRO: the flag and the taken pickup, then BUYPRO1
            if (int pickup = Global(kPickup + 4 * g_e2eK)) Cmd(0x0215).I(pickup).Run();
            Global(kIndex) = g_e2eK;
            Cmd(0x0417).I(kMission).Run();
        } else if (g_e2eK >= 0) {
            LOGI("E2E property: %s k %d bought %d pickup %s blip %d", Net().IsHost() ? "host" : "partner", g_e2eK, Bought(g_e2eK),
                 PickupOf(Global(kPickup + 4 * g_e2eK)) ? "alive" : "gone", Global(kBlip + 4 * g_e2eK));
        }
    }

    static Property& Instance() {
        static Property m;
        return m;
    }

private:
    bool m_ready = false;
    uint64_t m_e2eMs = 0, m_gameStart = 0, m_partnerSince = 0, m_moved = 0;
    int m_k = -1;
};

struct Reg {
    Reg() { core::RegisterModule(&Property::Instance()); }
} g_reg;
}  // namespace

}  // namespace coop
