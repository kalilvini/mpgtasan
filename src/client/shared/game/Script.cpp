#include "shared/game/Script.h"

#ifdef __ANDROID__
#include "shared/ui/input/Input.h"
#else
#include <windows.h>
#endif

#include <cstdlib>

#include "common/lib/log/Log.h"
#include "shared/game/Game.h"
#include "shared/ui/chat/Chat.h"

namespace game::script {

namespace {
// DE: CRunningScript is 0x130 bytes (StartNewScript allocates 304; CRunningScript::Init 0x1410B2600 clears it). Offsets from
// CRunningScript::Process 0x1410B5210 (ProcessOneCommand inlined): next +0, prev +8, name[8] +0x10, base IP +0x18,
// current IP +0x20, stack +0x28, locals from +0x6C (parameter type 3: a1 + 4*(idx+27)), comparison result +0x115 and
// the opcode's NOT bit +0x122 (both written by the compare helper 0x1410E2020), mission-cleanup flag +0x116,
// is-mission flag +0x12C (selects the global mission locals instead of +0x6C).
constexpr size_t kRunningScriptSize = 0x130;
constexpr int kOffBaseIP = 0x18, kOffCurIP = 0x20, kOffLocals = 0x6C, kOffCondResult = 0x115, kOffNot = 0x122;
constexpr int kOffUseMissionCleanup = 0x116, kOffIsMission = 0x12C, kOffName = 0x10;
constexpr int kScriptParamCount = 32;  // Limitation: the game's ScriptParams array is larger, our commands pass at most ~12
constexpr uint16_t kFirstFlatOpcode = 0xA8C;  // DE: ops below dispatch through the 100-per-group table, the rest to one fn

alignas(16) uint8_t g_script[kRunningScriptSize];
int g_depth = 0;

// DE: the loop body of CRunningScript::Process (0x1410B5210): read the opcode at the IP, advance it, store the NOT bit,
// call the group handler `char(script, opcode)`. The handler returns 1 for a yielding command; one command runs here.
char ProcessOneCommand(uint8_t* script) {
    auto*& ip = Field<uint16_t*>(script, kOffCurIP);
    uint16_t raw = *ip++;
    script[kOffNot] = raw >> 15;
    uint16_t op = raw & 0x7FFF;
#ifdef __ANDROID__
    // Android: table entries are 16 bytes {handler, this-adjust}, not PC's 8-byte qwords. Ops >= 0xA8C tail-call
    // CommandGroupAbove2699 with `this` unchanged. Evidence: ProcessOneCommand 0x053B05AC; table 0xA2D4620.
    uintptr_t handler = DE(CRunningScript_CommandGroupAbove2699);
    uint8_t* self = script;
    if (op < kFirstFlatOpcode) {
        uint8_t* entry = reinterpret_cast<uint8_t*>(DE(CTheScripts_OpcodeHandlerTable)) + 16u * (op / 100u);
        handler = Field<uintptr_t>(entry, 0);
        self += Field<intptr_t>(entry, 8) >> 1;  // asr #1 in ProcessOneCommand; the adjust word is 0
    }
    return Call<char>(handler, (void*)self, (int)op);
#else
    uintptr_t handler = op < kFirstFlatOpcode ? Ref<uintptr_t>(DE(CTheScripts_OpcodeHandlerTable) + 8u * (op / 100u))
                                              : DE(CRunningScript_CommandGroupAbove2699);
    return Call<char>(handler, (void*)script, (int)op);
#endif
}
}  // namespace

Cmd::Cmd(uint16_t opcode) { Put(&opcode, 2); }

void Cmd::Put(const void* p, size_t n) {
    if (m_size + n > sizeof(m_code)) {
        m_overflow = true;
        return;
    }
    memcpy(m_code + m_size, p, n);
    m_size += n;
}

Cmd& Cmd::I(int32_t v) {
    uint8_t t = 1;  // SCRIPTPARAM_STATIC_INT_32BITS
    Put(&t, 1);
    Put(&v, 4);
    return *this;
}

Cmd& Cmd::F(float v) {
    uint8_t t = 6;  // SCRIPTPARAM_STATIC_FLOAT
    Put(&t, 1);
    Put(&v, 4);
    return *this;
}

Cmd& Cmd::S(const char* str) {
    uint8_t t = 0x0E;  // SCRIPTPARAM_STATIC_PASCAL_STRING
    // CRunningScript::ReadTextLabelFromScript copies it unbounded into the handler's stack buffer (24 bytes for an
    // animation name, 16 for its block) and takes a length of 128 or more as negative
    size_t n = strlen(str);
    if (n > 23) {
        LOGE("script::Cmd string too long: %s", str);
        n = 23;
    }
    uint8_t len = (uint8_t)n;
    Put(&t, 1);
    Put(&len, 1);
    Put(str, n);
    return *this;
}

Cmd& Cmd::S8(const char* str) {
    uint8_t t = 0x09;  // SCRIPTPARAM_STATIC_SHORT_STRING
    char buf[8] = {};
    strncpy(buf, str, 7);
    Put(&t, 1);
    Put(buf, 8);
    return *this;
}

Cmd& Cmd::Out(int32_t* result) {
    if (m_numOuts >= 16 || m_nextLocal >= 32) {
        m_overflow = true;
        return *this;
    }
    uint8_t t = 3;  // SCRIPTPARAM_LOCAL_NUMBER_VARIABLE
    Put(&t, 1);
    Put(&m_nextLocal, 2);
    m_outs[m_numOuts++] = {result, m_nextLocal++};
    return *this;
}

Cmd& Cmd::Out(float* result) { return Out(reinterpret_cast<int32_t*>(result)); }

Cmd& Cmd::End() {
    uint8_t t = 0;
    Put(&t, 1);
    return *this;
}

const uint8_t* NextArg(const uint8_t* a) {
    switch (a[0]) {
        case 0x01: case 0x06: return a + 5;                                               // int32, float
        case 0x02: case 0x03: case 0x0A: case 0x0B: case 0x10: case 0x11: return a + 3;  // variables
        case 0x04: return a + 2;                                                          // int8
        case 0x05: return a + 3;                                                          // int16
        case 0x07: case 0x08: case 0x0C: case 0x0D: case 0x12: case 0x13: return a + 7;  // arrays
        case 0x09: return a + 9;                                                          // 8-byte string
        case 0x0E: return a + 2 + a[1];                                                   // string of a length
        case 0x0F: return a + 17;                                                         // 16-byte string
    }
    return nullptr;
}

int32_t* OutVar(const uint8_t* a) {
    if (!a) return nullptr;
    uint16_t n = *(const uint16_t*)(a + 1);
    if (a[0] == 0x02) return (int32_t*)(DE(CTheScripts_ScriptSpace) + n);
    if (a[0] == 0x03) return (int32_t*)(DE(CTheScripts_LocalVariablesForCurrentMission) + (uintptr_t)n * 4);
    return nullptr;
}

bool ArgValue(const uint8_t* a, int32_t& value) {
    if (!a) return false;
    switch (a[0]) {
        case 0x01: return value = *(const int32_t*)(a + 1), true;
        case 0x04: return value = (int8_t)a[1], true;
        case 0x05: return value = *(const int16_t*)(a + 1), true;
    }
    int32_t* var = OutVar(a);
    return var && (value = *var, true);
}

bool Running() { return g_depth > 0; }

bool g_asMission = false;
void AsMission(bool on) { g_asMission = on; }

bool Cmd::Run() {
    if (m_overflow) {
        LOGE("script::Cmd overflow (opcode %04X)", *(uint16_t*)m_code);
        return false;
    }
    // padding so a buggy handler that over-reads does not run into garbage
    uint8_t zero[8] = {};
    Put(zero, sizeof(zero));

    // Our commands may be issued from inside hooks that run in the middle of another script
    // command (e.g. CMessages::AddMessage called by a mission). The game keeps collected
    // parameters in the global ScriptParams array, so preserve it.
    uint32_t savedParams[kScriptParamCount];
    auto* params = reinterpret_cast<uint32_t*>(DE(CTheScripts_ScriptParams));
    memcpy(savedParams, params, sizeof(savedParams));
    uint8_t savedScript[kRunningScriptSize];
    bool nested = g_depth++ > 0;
    if (nested) memcpy(savedScript, g_script, sizeof(g_script));

    memset(g_script, 0, sizeof(g_script));
    Call<void>(DE(CRunningScript_Init), (void*)g_script);
    memcpy(g_script + kOffName, "coop", 5);
    g_script[kOffIsMission] = g_asMission ? 1 : 0;
    g_script[kOffUseMissionCleanup] = 0;
    Field<uint8_t*>(g_script, kOffBaseIP) = m_code;
    Field<uint8_t*>(g_script, kOffCurIP) = m_code;

    ProcessOneCommand(g_script);

    for (int i = 0; i < m_numOuts; ++i)
        *reinterpret_cast<int32_t*>(m_outs[i].ptr) = Field<int32_t>(g_script, kOffLocals + m_outs[i].index * 4);
    bool cond = g_script[kOffCondResult] != 0;

    if (nested) memcpy(g_script, savedScript, sizeof(g_script));
    g_depth--;
    memcpy(params, savedParams, sizeof(savedParams));
    return cond;
}

// DE: IS_BUTTON_PRESSED / GET_POSITION_OF_ANALOGUE_STICKS read the dead CPad state (only a controller fills it, 0x1410E4A70
// reads Pads[0]+0x38..), so the keyboard/mouse player is asked directly. Keys as the PC defaults (ZERO4's button numbers).
namespace {
#ifdef __ANDROID__
bool KeyDown(int vk) { (void)vk; return false; }
#else
bool KeyDown(int vk) {
    return game::IsForeground() && !coop::ui::TheChat().IsOpen() && (GetAsyncKeyState(vk) & 0x8000);
}
#endif
}  // namespace

bool PadHeld(int button) {
    if (Cmd(0x00E1).I(0).I(button).Run()) return true;
    switch (button) {
    case 13: return KeyDown('V');                                  // select: change camera
    case 14: return KeyDown(VK_LSHIFT);                            // square: jump
    case 15: return KeyDown('F') || KeyDown(VK_RETURN);            // triangle: enter a car
    case 16: return KeyDown(VK_SPACE);                             // cross: sprint
    case 17: return KeyDown(VK_LBUTTON);                           // circle: fire
    default: return false;
    }
}

void PadSticks(int32_t (&s)[4]) {
    Cmd(0x0494).I(0).Out(&s[0]).Out(&s[1]).Out(&s[2]).Out(&s[3]).Run();
    // left stick WASD, right stick arrows (the dance / lowrider game's direction); the pad wins when it moves more
    const int keys[4][2] = {{VK_LEFT, VK_RIGHT}, {VK_UP, VK_DOWN}, {VK_LEFT, VK_RIGHT}, {VK_UP, VK_DOWN}};
    const int wasd[2][2] = {{'A', 'D'}, {'W', 'S'}};
    for (int i = 0; i < 4; ++i) {
        int a = i < 2 ? wasd[i][0] : keys[i][0], b = i < 2 ? wasd[i][1] : keys[i][1];
        int v = (KeyDown(b) ? 128 : 0) - (KeyDown(a) ? 128 : 0);
        if (std::abs(v) > std::abs(s[i])) s[i] = v;
    }
}

}  // namespace game::script
