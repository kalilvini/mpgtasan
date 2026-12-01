// Android (arm64 libUE4.so 1.87.0) rows of docs/de/map_scriptsave.tsv: A_ROW(Id, mangled symbol, addend).
// A TODO line is a row not resolved yet: the Id stays 0 and its module switches off.
A_ROW(CCutsceneMgr_ms_animLoaded, "_ZN12CCutsceneMgr13ms_animLoadedE", 0)  // auto: CCutsceneMgr::ms_animLoaded
A_ROW(CCutsceneMgr_ms_cutsceneLoadStatus, "_ZN12CCutsceneMgr21ms_cutsceneLoadStatusE", 0)  // auto: CCutsceneMgr::ms_cutsceneLoadStatus
A_ROW(CCutsceneMgr_ms_running, "_ZN12CCutsceneMgr10ms_runningE", 0)  // auto: CCutsceneMgr::ms_running
A_ROW(COnscreenTimer_Init, "_ZN14COnscreenTimer4InitEv", 0)  // auto: COnscreenTimer::Init()
A_ROW(CPedScriptedTaskRecordData_Flush, "_ZN26CPedScriptedTaskRecordData5FlushEv", 0)  // auto: CPedScriptedTaskRecordData::Flush()
A_ROW(CPedScriptedTaskRecord_GetVacantSlot, "_ZN22CPedScriptedTaskRecord13GetVacantSlotEv", 0)  // auto: CPedScriptedTaskRecord::GetVacantSlot()
A_ROW(CPedScriptedTaskRecord_Process, "_ZN22CPedScriptedTaskRecord7ProcessEv", 0)  // auto: CPedScriptedTaskRecord::Process()
A_ROW(CPedScriptedTaskRecord_ms_scriptedTasks, "_ZN22CPedScriptedTaskRecord16ms_scriptedTasksE", 0)  // auto: CPedScriptedTaskRecord::ms_scriptedTasks
A_ROW(CPlayerPed_CanPlayerStartMission, "_ZN10CPlayerPed21CanPlayerStartMissionEv", 0)  // auto: CPlayerPed::CanPlayerStartMission()
A_ROW(CRunningScript_Init, "_ZN14CRunningScript4InitEv", 0)  // auto: CRunningScript::Init()
A_ROW(CRunningScript_Process, "_ZN14CRunningScript7ProcessEv", 0)  // auto: CRunningScript::Process()
A_ROW(CTheScripts_MainScriptSize, "_ZN11CTheScripts14MainScriptSizeE", 0)  // auto: CTheScripts::MainScriptSize
A_ROW(CTheScripts_MissionCleanUp, "_ZN11CTheScripts14MissionCleanUpE", 0)  // auto: CTheScripts::MissionCleanUp
A_ROW(CTheScripts_OnAMissionFlag, "_ZN11CTheScripts14OnAMissionFlagE", 0)  // auto: CTheScripts::OnAMissionFlag
// Android: table of 16-byte {handler, this-adjust} entries (not 8-byte qwords as on PC), indexed by op/100 for op < 0xA8C (27 entries). Dispatch: x0 += adjust >> 1; call handler(script, op). Evidence: CRunningScript::ProcessOneCommand 0x053B05AC (adrp 0xa2d4000 + 0x620, index = (op*16/100) & ~15). No symbol at 0xa2d4620: offset 0x370 from _ZTV9CPathFind (0xa2d42b0). Device check: entry 0 adjust word is 0 and handler is a valid function.
A_ROW(CTheScripts_OpcodeHandlerTable, "_ZTV9CPathFind", 0x370)  // table at 0x0A2D4620 (not 0x0A2D42B0); see above
A_ROW(CTheScripts_ScriptCheckpointArray, "_ZN11CTheScripts21ScriptCheckpointArrayE", 0)  // auto: CTheScripts::ScriptCheckpointArray
A_ROW(CTheScripts_ScriptParams, "ScriptParams", 0)  // unmangled global 0x0aa637e4 size 128 (32 x i32). Android: CollectParameters 0x053AD014 and StoreParameters 0x053AD3B8 reach it through GOT slot 0xa8b9420 (R_AARCH64_RELATIVE -> 0x0aa637e4)
A_ROW(CTheScripts_ScriptSpace, "_ZN11CTheScripts11ScriptSpaceE", 0)  // auto: CTheScripts::ScriptSpace
A_ROW(CTheScripts_ScriptSphereArray, "_ZN11CTheScripts17ScriptSphereArrayE", 0)  // auto: CTheScripts::ScriptSphereArray
// Android: single-argument overload pops pIdleScripts (0xA8B9000+0x190 global) and links to pActiveScripts; PC StartNewScript (10B46F0) has the same shape. The (unsigned char*, unsigned short) overload 0x053AF380 places a script at a fixed index instead, so it is not the PC function.
A_ROW(CTheScripts_StartNewScript, "_ZN11CTheScripts14StartNewScriptEPh", 0)  // CTheScripts::StartNewScript(unsigned char*) 0x053AF168, 536 bytes
A_ROW(CTheScripts_pActiveScripts, "_ZN11CTheScripts14pActiveScriptsE", 0)  // auto: CTheScripts::pActiveScripts
A_ROW(CTheScripts_pIdleScripts, "_ZN11CTheScripts12pIdleScriptsE", 0)  // auto: CTheScripts::pIdleScripts
A_ROW(CUserDisplay_OnscnTimer, "_ZN12CUserDisplay10OnscnTimerE", 0)  // auto: CUserDisplay::OnscnTimer
