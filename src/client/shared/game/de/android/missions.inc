// Android (arm64 libUE4.so 1.87.0) rows of docs/de/map_missions.tsv: A_ROW(Id, mangled symbol, addend).
// A TODO line is a row not resolved yet: the Id stays 0 and its module switches off.
A_ROW(C3dMarkers_PlaceMarker, "_ZN10C3dMarkers11PlaceMarkerEytR7CVectorfhhhhtfsfffbb8FRotatorb", 0)  // auto: C3dMarkers::PlaceMarker(unsigned long long, unsigned short, CVector&, float, unsigned char, unsigned char, unsigned char, unsigned char, unsigned short, float, short, float, float, float, bool, bool, FRotator, bool)
A_ROW(C3dMarkers_PlaceMarkerSet, "_ZN10C3dMarkers14PlaceMarkerSetEytR7CVectorfhhhhtfsb", 0)  // auto: C3dMarkers::PlaceMarkerSet(unsigned long long, unsigned short, CVector&, float, unsigned char, unsigned char, unsigned char, unsigned char, unsigned short, float, short, bool)
A_ROW(C3dMarkers_m_aMarkerArray, "_ZN10C3dMarkers14m_aMarkerArrayE", 0)  // auto: C3dMarkers::m_aMarkerArray
// TODO CAudioEngine [global_ref] no symbol of that name. PC name: CAudioEngine
// The CAudioEngine mission-audio wrappers are inlined into the script handlers: their calls into CAEScriptAudioEntity there
// are what MissionSpeech.cpp redirects (bl sites, checked by disassembly; the conversations' own calls are not the script's)
A_NEW(Script_PreloadMissionAudio_call, "_ZN14CRunningScript23ProcessCommands900To999Ei", 0x228)  // bl CAEScriptAudioEntity::PreloadMissionAudio(uchar, int)
A_NEW(Script_PlayLoadedMissionAudio_call, "_ZN14CRunningScript23ProcessCommands900To999Ei", 0x1448)  // bl CAEScriptAudioEntity::PlayLoadedMissionAudio(uchar)
A_NEW(Script_ClearMissionAudio_call, "_ZN14CRunningScript25ProcessCommands1000To1099Ei", 0x33C)  // bl CAEScriptAudioEntity::ClearMissionAudio(uchar)
A_ROW(CAudioEngine_ClearMissionAudio, "_ZN12CAudioEngine17ClearMissionAudioEh", 0)  // auto: CAudioEngine::ClearMissionAudio(unsigned char)
A_ROW(CAudioEngine_GetMissionAudioLoadingStatus, "_ZN12CAudioEngine28GetMissionAudioLoadingStatusEh", 0)  // auto: CAudioEngine::GetMissionAudioLoadingStatus(unsigned char)
A_ROW(CAudioEngine_PlayLoadedMissionAudio, "_ZN12CAudioEngine22PlayLoadedMissionAudioEh", 0)  // auto: CAudioEngine::PlayLoadedMissionAudio(unsigned char)
A_ROW(CAudioEngine_PreloadMissionAudio, "_ZN12CAudioEngine19PreloadMissionAudioEhi", 0)  // auto: CAudioEngine::PreloadMissionAudio(unsigned char, int)
// TODO CAudioEngine_SetMissionAudioTarget [fn] no symbol of that name. PC name: CAudioEngine::SetMissionAudioTarget
A_ROW(CCamera_Fade, "_ZN7CCamera4FadeEfs", 0)  // auto: CCamera::Fade(float, short)
A_ROW(CCarCtrl_CarDensityMultiplier, "_ZN8CCarCtrl20CarDensityMultiplierE", 0)  // auto: CCarCtrl::CarDensityMultiplier
A_ROW(CCheckpoint_Render, "_ZN11CCheckpoint6RenderEv", 0)  // auto: CCheckpoint::Render()
A_ROW(CCheckpoints_Render, "_ZN12CCheckpoints6RenderEv", 0)  // auto: CCheckpoints::Render()
// TODO CCheckpoints_m_aCheckpnts [global_ref] no symbol of that name. PC name: CCheckpoints::m_aCheckpnts
A_ROW(CHud_SetHelpMessage, "_ZN4CHud14SetHelpMessageERK7FStringbbbji", 0)  // auto: CHud::SetHelpMessage(FString const&, bool, bool, bool, unsigned int, int)
A_ROW(CMessages_AddBigMessageQ, "_ZN9CMessages14AddBigMessageQEPtjt", 0)  // auto: CMessages::AddBigMessageQ(unsigned short*, unsigned int, unsigned short)
A_ROW(CMessages_AddMessage, "_ZN9CMessages10AddMessageEPKcPtjtb", 0)  // auto: CMessages::AddMessage(char const*, unsigned short*, unsigned int, unsigned short, bool)
A_ROW(CMessages_AddMessageJumpQ, "_ZN9CMessages15AddMessageJumpQEPKcPtjtb", 0)  // auto: CMessages::AddMessageJumpQ(char const*, unsigned short*, unsigned int, unsigned short, bool)
A_ROW(CMessages_ClearSmallMessagesOnly, "_ZN9CMessages22ClearSmallMessagesOnlyEv", 0)  // auto: CMessages::ClearSmallMessagesOnly()
A_ROW(CObject_ObjectDamage, "_ZN7CObject12ObjectDamageEfP7CVectorS1_P7CEntity11eWeaponType", 0)  // auto: CObject::ObjectDamage(float, CVector*, CVector*, CEntity*, eWeaponType)
// TODO CPad_Pad0 [global_ref] no symbol of that name. PC name: CPad::Pad0
A_ROW(CPed_OurPedCanSeeThisEntity, "_ZN4CPed22OurPedCanSeeThisEntityEP7CEntityb", 0)  // auto: CPed::OurPedCanSeeThisEntity(CEntity*, bool)
A_ROW(CPopulation_PedDensityMultiplier, "_ZN11CPopulation20PedDensityMultiplierE", 0)  // auto: CPopulation::PedDensityMultiplier
// The radar's on-mission test, inlined in both: `ldr wF,[OnAMissionFlag]; cbz wF,show; ldr wF,[ScriptSpace,xF]; cmp wF,#1;
// b.eq hide`. The row is the cbz; the ScriptSpace load is row+0xC (PatchRadar hooks both).
A_ROW(CRadar_Draw3dMarkers_IsPlayerOnAMission, "_ZN6CRadar13Draw3dMarkersEv", 0x24C)  // 0x5504428 cbz w9; +0xC 0x5504434 ldr w9,[x10,x9] (x10 ScriptSpace); hide = 0x55042a4
A_ROW(CRadar_DrawCoordBlip_IsPlayerOnAMission, "_ZN6CRadar13DrawCoordBlipEihib", 0x64)  // 0x5502454 cbz w8; +0xC 0x5502460 ldr w8,[x9,x8] (x9 ScriptSpace); hide = 0x55027b4
A_ROW(CRadar_ms_RadarTrace, "_ZN6CRadar13ms_RadarTraceE", 0)  // auto: CRadar::ms_RadarTrace
A_ROW(CRunningScript_Process_CommandCall, "_ZN14CRunningScript7ProcessEv", 368)  // Android: CRunningScript::Process+0x170 = "blr x8" (member-pointer call, this = x19 + (x9 asr 1)); "tst w0,#0xff; b.ne" follows. PC pattern 41 8B D0 48 8B CB FF D0 84 C0 74. Stub not yet written (see Missions.cpp).
A_ROW(CRunningScript_UpdateCompareFlag, "_ZN14CRunningScript17UpdateCompareFlagEh", 0)  // auto: CRunningScript::UpdateCompareFlag(unsigned char)
A_ROW(CStats_LastMissionPassedName, "_ZN6CStats21LastMissionPassedNameE", 0)  // auto: CStats::LastMissionPassedName
A_ROW(CText_Get, "_ZN5CText3GetEPKc", 0)  // auto: CText::Get(char const*)
// TODO CText_MissionName [global_ref] no symbol of that name. PC name: CText::MissionName
// TODO CTheScripts_ClearArea_ClearExcitingStuffFromArea_call [callsite] callsite/insn: needs the arm64 site. PC name: CTheScripts::ClearArea.ClearExcitingStuffFromArea.call
// TODO CTheScripts_DrawSphere_PlaceMarkerSet_call [callsite] callsite/insn: needs the arm64 site. PC name: CTheScripts::DrawSphere.PlaceMarkerSet.call
A_ROW(CTheScripts_HighlightImportantArea, "_ZN11CTheScripts22HighlightImportantAreaEyfffff", 0)  // auto: CTheScripts::HighlightImportantArea(unsigned long long, float, float, float, float, float)
A_ROW(CTheScripts_OpcodeGroup3, "_ZN14CRunningScript23ProcessCommands300To399Ei", 0)  // Android: CRunningScript::ProcessCommands300To399(int); range 300..399 per PC notes; prologue uses w1 as opcode and does not write x8.
A_ROW(CTheScripts_OpcodeGroup6, "_ZN14CRunningScript23ProcessCommands600To699Ei", 0)  // Android: CRunningScript::ProcessCommands600To699(int); range 600..699 per PC notes.
A_ROW(CTheScripts_UsedObjectArray_model, "_ZN11CTheScripts15UsedObjectArrayE", 0x18)  // the model of entry 0, as PC's row (Objects.cpp "- 0x18"): {char name[24], int index} x 395 = 11060 B (symbol size)
// TODO CTheScripts_bFadeOutScript [global_ref] no symbol of that name. PC name: CTheScripts::bFadeOutScript
A_ROW(CWanted_MaximumWantedLevel, "_ZN7CWanted18MaximumWantedLevelE", 0)  // auto: CWanted::MaximumWantedLevel
A_ROW(CWorld_ClearExcitingStuffFromArea, "_ZN6CWorld26ClearExcitingStuffFromAreaERK7CVectorfh", 0)  // auto: CWorld::ClearExcitingStuffFromArea(CVector const&, float, unsigned char)
A_ROW(TheCamera_m_bWideScreenBorder, "TheCamera", 0x41)  // proven: CCamera::SetWideScreenOn 0x542cb08 strh 0x100,[x0,#0x40] (+0x41 = on); SetWideScreenOff copies +0x41 to +0x40
