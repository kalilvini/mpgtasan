// Android rows resolved by RE slice re_c (see the row comments for the proof).
A_ROW(CWeapon_TakePhotograph_call, "_ZN7CWeapon4FireEP7CEntityP7CVectorS3_S1_S3_S3_b", 2916)  // BL 0x58612d0 <CWeapon::TakePhotograph(CEntity*, CVector*)> at CWeapon::Fire+0xb64 (0x585d6ac)
A_ROW(CCutsceneMgr_ms_ueObjects, "_ZN12CCutsceneMgr23m_pCutscenePlayerObjectE", 0)  // Data pointer of TArray<CCutsceneObject*> (LoadCutsceneData_postload 0x529b590: ldr x8,[x24])
// TODO CTheScripts_DrawSphere_PlaceMarkerSet_call: C3dMarkers::PlaceMarkerSet was inlined into CRunningScript::ProcessCommands900To999Ei; opcode 0x03A1 calls C3dMarkers::PlaceMarker directly at 0x53de034 (+0x1680, 18 args). Missions.cpp:506 HookDrawSphere signature and line 3308 orig func must change before hooking
A_ROW(CTheScripts_ClearArea_ClearExcitingStuffFromArea_call, "_ZN14CRunningScript23ProcessCommands900To999Ei", 4800)  // BL 0x54bf040 <CWorld::ClearExcitingStuffFromArea> in opcode 0x0395 at ProcessCommands900To999+0x12c0 (0x53ddc74)
// TODO CPopulation_PopulateInterior_call: unused on Android; Population.cpp:436 hooks CPopulation_PopulateInterior as a function (#ifdef __ANDROID__), its only caller is a tail branch B at 0x536e62c with no BL site
A_ROW(CGangWars_m_fProvocation, "_ZN9CGangWars11ProvocationE", 0)  // float Provocation at 0x0aa3dd18 (AddKillToProvocation 0x5369a78 ldr s0,[x8]; fadd; str s0,[x8])
A_ROW(CGangWars_StartOffensiveGangWar_call, "_ZN9CGangWars6UpdateEv", 392)  // BL 0x5375134 <CGangWars::StartOffensiveGangWar()> at CGangWars::Update+0x188 (0x5377424)
A_ROW(CGangWars_StartDefensiveGangWar_call, "_ZN9CGangWars6UpdateEv", 2988)  // BL 0x53761c4 <CGangWars::StartDefensiveGangWar()> at CGangWars::Update+0xbae (0x5377e48)
// TODO CGangWars_GangWarFightingGoingOn_crime_call: CGangWars::GangWarFightingGoingOn was fully inlined on Android (body is 12 insns testing State!=0||State2==2); no BL callsite exists in libUE4.so
A_ROW(CGameLogic_PassTime_respawn3_call, "_ZN10CGameLogic26ResetStuffUponResurrectionEv", 208)  // BL 0x5363b84 <CGameLogic::PassTime> (w0=720) at ResetStuffUponResurrection+0xd0 (0x536f2ac)
A_ROW(CGameLogic_PassTime_respawn2_call, "_ZN10CGameLogic28HandleRespawnAtPoliceStationEv", 1132)  // BL 0x5363b84 <CGameLogic::PassTime> (w0=720) at HandleRespawnAtPoliceStation+0x46c (0x5370d40)
A_ROW(CGameLogic_PassTime_respawn1_call, "_ZN10CGameLogic23HandleRespawnAtHospitalEv", 1096)  // BL 0x5363b84 <CGameLogic::PassTime> (w0=720) at HandleRespawnAtHospital+0x448 (0x5370608)
// TODO CGameLogic_PassTime_SetGameClock_call: CClock::SetGameClock was inlined into CGameLogic::PassTime on Android (writes directly to CClock globals at 0x5363c5c-0x5363c7c); no BL callsite exists in PassTime
A_ROW(CEventScriptCommand_vtable, "_ZTV19CEventScriptCommand", 16)  // CEventScriptCommand::CEventScriptCommand 0x54ce620 add x8,#0x10; str x8,[x0] (Itanium vptr is vtable+0x10)
A_ROW(CCutsceneMgr_ms_numUeObjects, "_ZN12CCutsceneMgr23m_pCutscenePlayerObjectE", 8)  // NumElements int32 of TArray<CCutsceneObject*> (LoadCutsceneData_postload 0x529b574: ldp w20,w8,[x24,#8])
// TODO CCutsceneMgr_ms_finished: unexported byte at 0xaa1d9a5 (_ZN12CCutsceneMgr13ms_animLoadedE+1) is read but never written on Android; ScenePartner.cpp uses CCutsceneMgr_HasCutsceneFinished instead under #ifdef __ANDROID__
A_ROW(CGangWars_GangRatingWithWhat, "_ZN9CGangWars5Gang1E", 0)  // int32 enemy gang ID at 0x0aa43dbc; StartOffensiveGangWar 0x5375338 str w10,[x24] (Gang1, read by Zones.cpp:170)
A_ROW(CTheScripts_DrawSphere_PlaceMarkerSet_call, "_ZN14CRunningScript23ProcessCommands900To999Ei", 0x1680)  // 0x53de034 bl C3dMarkers::PlaceMarker (DRAW_SPHERE inlines PlaceMarkerSet); Missions.cpp HookDrawSpherePlace
