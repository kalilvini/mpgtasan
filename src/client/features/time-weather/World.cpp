// Time of day and weather follow the host: the host broadcasts them every second, the others correct
// their clock when it drifts (between updates every game advances its own clock at the same rate).
#include <algorithm>
#include <cstdlib>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/session/Flow.h"
#include "entities/mission/Mission.h"
#include "shared/api/net-session/Session.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"

namespace coop {

__attribute__((weak)) void* RunningMission() {
    using namespace game;
    if (!game::de::Has(game::de::Id::CTheScripts_pActiveScripts)) return nullptr;
    for (void* s = Ref<void*>(DE(CTheScripts_pActiveScripts)); s; s = Field<void*>(s, 0x00))
        if (Field<uint8_t>(s, 0x12C)) return s;
    return nullptr;
}

namespace {
using namespace game;


// DE: CClock::Update is inlined in CGame::Process; minutes and weekday have their own rows (their distance from the
// hours byte differs per build: Rockstar +4/+3, Steam +12/+11)
uint8_t& ClockHours() { return Ref<uint8_t>(DE(CClock_ms_nGameClockHours)); }
uint8_t& ClockMinutes() { return Ref<uint8_t>(DE(CClock_ms_nGameClockMinutes)); }
uint8_t& ClockWeekday() { return Ref<uint8_t>(DE(CClock_ms_nGameDayOfWeek)); }
uint32_t& LastClockTick() { return Ref<uint32_t>(DE(CClock_ms_nLastClockTick)); }  // CTimer ms
uint32_t MsPerGameMinute() { return Ref<uint32_t>(DE(CClock_ms_nMillisecondsPerGameMinute)); }
int16_t& OldWeather() { return Ref<int16_t>(DE(CWeather_OldWeatherType)); }
int16_t& NewWeather() { return Ref<int16_t>(DE(CWeather_NewWeatherType)); }
int16_t& ForcedWeather() { return Ref<int16_t>(DE(CWeather_ForcedWeatherType)); }
float& WeatherInterpolation() { return Ref<float>(DE(CWeather_InterpolationValue)); }

constexpr int kNumWeatherTypes = 23;

// CGameLogic::PassTime moves the clock on after a death or an arrest (12 h), a save (6 h), a trip or a train skip. The
// world's clock is the host's: on the partner the host's clock took it back a second later and the light jumped twice
// (a moment of night after a respawn by day). Its days passed and its pickups still count.
// The host's death or arrest made night fall for everybody in the middle of the day: while partners are in the game,
// that 12 h jump is left out on the host too. A save still passes 6 h: that is how players wait for a mission's hour.
using SetClockFn = int64_t (*)(uint8_t, uint8_t, uint8_t);
SetClockFn g_origSetClock = nullptr;
bool g_respawning = false;  // PassTime after a death or an arrest

bool PartnersIn() {
    for (auto& [id, peer] : Net().Peers())
        if (id != Net().MyId()) return true;
    return false;
}

int64_t HookPassTimeClock(uint8_t hours, uint8_t minutes, uint8_t day) {
    if (Net().Online() && !Net().IsHost() && flow::InHostWorld()) return 0;
    if (g_respawning && Net().IsHost() && PartnersIn()) {
        LOGI("Respawn: the clock stays at %02d:%02d (partners in the game)", ClockHours(), ClockMinutes());
        return 0;
    }
    return g_origSetClock(hours, minutes, day);
}

using PassTimeFn = int64_t (*)(int);
PassTimeFn g_origPassTime[3] = {};
#ifdef __ANDROID__  // CClock::SetGameClock is inlined into CGameLogic::PassTime there: PassTime itself is held back
PassTimeFn g_origPassTimeFn = nullptr;
int64_t HookPassTime(int minutes) {
    if (Net().Online() && !Net().IsHost() && flow::InHostWorld()) return 0;
    if (g_respawning && Net().IsHost() && PartnersIn()) {
        LOGI("Respawn: the clock stays at %02d:%02d (partners in the game)", ClockHours(), ClockMinutes());
        return 0;
    }
    return g_origPassTimeFn(minutes);
}
#endif
template <int N>
int64_t HookRespawnPassTime(int minutes) {
    g_respawning = true;
    int64_t r = g_origPassTime[N](minutes);
    g_respawning = false;
    return r;
}

class World : public Module {
public:
    const char* Name() const override { return "World"; }

    void OnInstallHooks() override {
        const game::de::Id need[] = {game::de::Id::CClock_ms_nGameClockHours, game::de::Id::CClock_ms_nGameClockMinutes,
                                     game::de::Id::CClock_ms_nGameDayOfWeek, game::de::Id::CClock_ms_nLastClockTick,
                                     game::de::Id::CClock_ms_nMillisecondsPerGameMinute, game::de::Id::CWeather_OldWeatherType,
                                     game::de::Id::CWeather_NewWeatherType, game::de::Id::CWeather_ForcedWeatherType,
                                     game::de::Id::CWeather_InterpolationValue,
#ifdef __ANDROID__
                                     game::de::Id::CGameLogic_PassTime,
#else
                                     game::de::Id::CGameLogic_PassTime_SetGameClock_call,
#endif
                                     game::de::Id::CGameLogic_PassTime_respawn1_call, game::de::Id::CGameLogic_PassTime_respawn2_call,
                                     game::de::Id::CGameLogic_PassTime_respawn3_call};
        for (auto id : need)
            if (!game::de::Has(id)) {
                LOGE("World: address row #%d unresolved: time and weather sync are off", (int)id);
                return;
            }
        m_hooked = true;
#ifdef __ANDROID__
        mem::HookFn(DE(CGameLogic_PassTime), &HookPassTime, &g_origPassTimeFn, "CGameLogic::PassTime");
#else
        mem::RedirectCallFn(DE(CGameLogic_PassTime_SetGameClock_call), &HookPassTimeClock, &g_origSetClock);  // CGameLogic::PassTime -> CClock::SetGameClock
#endif
        // PassTime(720): after a death and after an arrest (CGameLogic::Update), CGameLogic::ResetStuffUponResurrection
        mem::RedirectCallFn(DE(CGameLogic_PassTime_respawn1_call), &HookRespawnPassTime<0>, &g_origPassTime[0]);
        mem::RedirectCallFn(DE(CGameLogic_PassTime_respawn2_call), &HookRespawnPassTime<1>, &g_origPassTime[1]);
        mem::RedirectCallFn(DE(CGameLogic_PassTime_respawn3_call), &HookRespawnPassTime<2>, &g_origPassTime[2]);
        Net().SetHandler(proto::G_WORLD_STATE, [](uint8_t from, Reader& r) { Handle(from, r); });
    }

    void OnPostProcess() override {
        if (!m_hooked) return;
        E2e();
        if (!Net().IsHost() || !core::IsPlayerReady() || NowMs() - m_lastSend < 1000) return;
        m_lastSend = NowMs();
        Writer w(proto::G_WORLD_STATE);
        w.U8(ClockHours());
        w.U8(ClockMinutes());
        w.U8(ClockWeekday());
        w.U32(TimeMs() - LastClockTick());  // progress inside the current game minute
        w.I16(OldWeather());
        w.I16(NewWeather());
        w.I16(ForcedWeather());
        w.F32(WeatherInterpolation());
        Net().Send(proto::CH_STATE, w);
    }

    static void Handle(uint8_t from, Reader& r) {
        uint8_t h = r.U8(), m = r.U8(), weekday = r.U8();
        uint32_t into = r.U32();
        int16_t oldW = r.I16(), newW = r.I16(), forced = r.I16();
        r.F32();  // the host's InterpolationValue: ours comes from our clock (see below)
        if (!r.Ok() || Net().IsHost() || from != Net().HostId() || !core::IsPlayerReady()) return;
        uint32_t per = MsPerGameMinute();
        if (h > 23 || m > 59 || per == 0) return;
        into = std::min(into, per - 1);  // the host's clock may be frozen (cutscene)

        int64_t dayLen = 24LL * 60 * per;
        int64_t host = ((int64_t)h * 60 + m) * per + into;
        int64_t mine = ((int64_t)ClockHours() * 60 + ClockMinutes()) * per + (TimeMs() - LastClockTick());
        int64_t diff = ((host - mine) % dayLen + dayLen + dayLen / 2) % dayLen - dayLen / 2;  // shortest way round
        if (std::llabs(diff) > per / 2) {
            if (std::llabs(diff) > per * 2) LOGI("Clock set to the host's %02d:%02d (was %02d:%02d)", h, m, ClockHours(), ClockMinutes());
            ClockHours() = h;
            ClockMinutes() = m;
            if (weekday >= 1 && weekday <= 7) ClockWeekday() = weekday;
            LastClockTick() = TimeMs() - into;
            // CWeather::Update takes InterpolationValue going down for a new hour and moves the weather on to its own
            // next one: a clock set back did that, and so did the host's value written here every second (a bit ahead
            // of ours with the network's delay), so the partner's weather and colours flipped each second
            uint32_t seconds = into * 60 / per;  // as CClock::Update counts them
            WeatherInterpolation() = std::max(0.0f, (seconds / 60.0f + m) / 60.0f - 1e-5f);
        }
        // weather ids index fixed tables: never take an out-of-range one from the network. The pair is the host's
        // the partner's own side activity forcing its weather (the flight school's, the boat school's) keeps it: the
        // host's, written over it every second, undid it
        if (RunningMission() && ForcedWeather() != -1) return;
        // hour's: at the turn of the hour one game is in the next hour first and keeps its own pair until the other is
        if (h == ClockHours() && oldW >= 0 && oldW < kNumWeatherTypes && newW >= 0 && newW < kNumWeatherTypes) {
            OldWeather() = oldW;
            NewWeather() = newW;
        }
        if (forced >= -1 && forced < kNumWeatherTypes) ForcedWeather() = forced;
    }

private:
    // E2E (tools/e2e/worlda.py has no script channel into the game): SACOOP_E2E_WORLDA=1 on the server's host sets a
    // clock and a weather through the game's own commands, then prints what the partner must show. Both games print
    // their clock and weather every few seconds ("E2E world: ...").
    void E2e() {
        static const bool on = getenv("SACOOP_E2E_WORLDA") != nullptr;
        if (!on || !core::IsPlayerReady() || !Net().Online() || NowMs() - m_e2eMs < 2000) return;
        m_e2eMs = NowMs();
        if (Net().IsHost() && !m_e2eSet && PartnersIn()) {
            m_e2eSet = true;
            script::Cmd(0x00C0).I(3).I(30).Run();  // SET_TIME_OF_DAY 03:30
            script::Cmd(0x01B6).I(8).Run();        // FORCE_WEATHER_NOW 8 (rainy; in DE the 1.0 numbering holds)
            LOGI("E2E world: host set 03:30 weather 8");
        }
        LOGI("E2E world: %s clock %02d:%02d weather old %d new %d forced %d", Net().IsHost() ? "host" : "partner", ClockHours(),
             ClockMinutes(), OldWeather(), NewWeather(), ForcedWeather());
    }

    uint64_t m_lastSend = 0, m_e2eMs = 0;
    bool m_hooked = false, m_e2eSet = false;
};

World g_world;
struct Reg {
    Reg() { core::RegisterModule(&g_world); }
} g_reg;
}  // namespace

}  // namespace coop
