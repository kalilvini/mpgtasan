// Android rows resolved after the rebase on v0.2.0-de (SA:COOP 0.3.3): exact symbol matches, overload chosen by the PC
// signature and the call site. A_ROW(Id, mangled symbol, addend).
A_ROW(CRunningScript_CollectParameters, "_ZN14CRunningScript17CollectParametersEs", 0)  // (this, short count), PC call passes int16
A_ROW(CKeyGen_GetUppercaseKey, "_ZN7CKeyGen15GetUppercaseKeyEPKc", 0)
// the overload with eSkidmarkType and bool*: the hook is (id, pos, dirX, dirY, type, bool*, length)
A_ROW(CSkidmarks_RegisterOne, "_ZN10CSkidmarks11RegisterOneEjRK7CVectorff13eSkidmarkTypePbf", 0)
A_ROW(CShopping_ms_numBuyableItems, "_ZN9CShopping18ms_numBuyableItemsE", 0)
// Android: uint32[560], stride 4 (CShopping::GetItemIndex 0x53f95e4 `ldr w10,[x9,x0,lsl #2]`, 0x230 entries); PC: stride 24
A_ROW(CShopping_ms_keys, "_ZN9CShopping7ms_keysE", 0)
A_ROW(CShopping_ms_bHasBought, "_ZN9CShopping13ms_bHasBoughtE", 0)  // u8[560], HasPlayerBought 0x53fd5f4 `ldrb w0,[x9,x8]`
A_ROW(CPedGroups_RemoveGroup, "_ZN10CPedGroups11RemoveGroupEi", 0)
A_ROW(CGarages_Save, "_ZN8CGarages4SaveEv", 0)
A_ROW(CEntryExitManager_ms_visibleEntityList, "_ZN17CEntryExitManager20ms_visibleEntityListE", 0)  // CEntity*[32] (256 bytes)
A_ROW(CEntryExitManager_ms_oldAreaCode, "_ZN17CEntryExitManager14ms_oldAreaCodeE", 0)
A_ROW(CEntryExitManager_ms_numVisibleEntities, "_ZN17CEntryExitManager21ms_numVisibleEntitiesE", 0)
A_ROW(CBike_VehicleDamage, "_ZN5CBike13VehicleDamageEftP7CEntityP7CVectorS3_11eWeaponType", 0)
A_ROW(CAutomobile_VehicleDamage, "_ZN11CAutomobile13VehicleDamageEftP7CEntityP7CVectorS3_11eWeaponType", 0)
A_ROW(CAudioEngine_ReportFrontendAudioEvent, "_ZN12CAudioEngine24ReportFrontendAudioEventEiff", 0)
A_ROW(CAudioEngine_IsMissionAudioSampleFinished, "_ZN12CAudioEngine28IsMissionAudioSampleFinishedEh", 0)
// (this, signed char station, signed char bass, float gain, uchar): PC checks the station in dl (`cmp dl,0Eh`)
A_ROW(CAERadioTrackManager_StartRadio, "_ZN20CAERadioTrackManager10StartRadioEaafh", 0)
A_ROW(CPlayerPed_SetWantedLevelNoDrop, "_ZN10CPlayerPed20SetWantedLevelNoDropEi", 0)
A_ROW(CPickups_WeaponForModel, "_ZN8CPickups14WeaponForModelEi", 0)
A_ROW(CCutsceneMgr_ms_cutsceneTimer, "_ZN12CCutsceneMgr16ms_cutsceneTimerE", 0)  // float
A_ROW(AudioEngine, "AudioEngine", 0)  // the CAudioEngine object (12472 bytes)
A_ROW(CAudioEngine, "AudioEngine", 0)  // PC's second reference to the same object
A_ROW(AERadioTrackManager, "AERadioTrackManager", 0)
// CVehicle::SetCreatedBy is inlined on Android: Vehicles.cpp does UpdateCarCount(v, 1); +0x780 = by; UpdateCarCount(v, 0)
A_NEW(CCarCtrl_UpdateCarCount, "_ZN8CCarCtrl14UpdateCarCountEP8CVehicleh", 0)  // 0x0533a9d4 (CVehicle*, uint8 remove)
A_NEW(CGameLogic_PassTime, "_ZN10CGameLogic8PassTimeEj", 0)  // SetGameClock inlined into it (0x5363c5c..); World.cpp hooks it whole
// PC merged these four into one (SetMissionAudioTarget); Android keeps 1.0's, MissionSpeech.cpp hooks each (re_a.inc)
A_NEW(CAudioEngine_SetMissionAudioPosition, "_ZN12CAudioEngine23SetMissionAudioPositionEhR7CVector", 0)  // 0x52f7650
A_NEW(CAudioEngine_AttachMissionAudioToPed, "_ZN12CAudioEngine23AttachMissionAudioToPedEhP4CPed", 0)  // 0x52f7678
A_NEW(CAudioEngine_AttachMissionAudioToObject, "_ZN12CAudioEngine26AttachMissionAudioToObjectEhP7CObject", 0)  // 0x52f769c
A_NEW(CAudioEngine_AttachMissionAudioToPhysical, "_ZN12CAudioEngine28AttachMissionAudioToPhysicalEhP9CPhysical", 0)  // 0x52f76c0
