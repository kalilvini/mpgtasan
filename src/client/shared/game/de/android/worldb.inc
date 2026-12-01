// Android (arm64 libUE4.so 1.87.0) rows of docs/de/map_worldb.tsv: A_ROW(Id, mangled symbol, addend).
// A TODO line is a row not resolved yet: the Id stays 0 and its module switches off.
A_ROW(CAEPedSpeechAudioEntity_AddSayEvent, "_ZN23CAEPedSpeechAudioEntity11AddSayEventEisjfhhh", 0)  // auto: CAEPedSpeechAudioEntity::AddSayEvent(int, short, unsigned int, float, unsigned char, unsigned char, unsigned char)
A_ROW(CAEPedSpeechAudioEntity_LoadAndPlaySpeech, "_ZN23CAEPedSpeechAudioEntity17LoadAndPlaySpeechEj", 0)  // auto: CAEPedSpeechAudioEntity::LoadAndPlaySpeech(unsigned int)
A_ROW(CAEPedSpeechAudioEntity_SetNextPlayTime, "_ZN23CAEPedSpeechAudioEntity15SetNextPlayTimeEs", 0)  // auto: CAEPedSpeechAudioEntity::SetNextPlayTime(short)
A_ROW(CAEPedSpeechAudioEntity_StopCurrentSpeech, "_ZN23CAEPedSpeechAudioEntity17StopCurrentSpeechEv", 0)  // auto: CAEPedSpeechAudioEntity::StopCurrentSpeech()
A_ROW(CAEPedSpeechAudioEntity_s_NextSpeechSlot, "_ZN23CAEPedSpeechAudioEntity16s_NextSpeechSlotE", 0)  // auto: CAEPedSpeechAudioEntity::s_NextSpeechSlot
A_ROW(CAEPedSpeechAudioEntity_s_PedSpeechSlots, "_ZN23CAEPedSpeechAudioEntity16s_PedSpeechSlotsE", 0)  // auto: CAEPedSpeechAudioEntity::s_PedSpeechSlots
A_ROW(CAEPedSpeechAudioEntity_s_bAllSpeechDisabled, "_ZN23CAEPedSpeechAudioEntity20s_bAllSpeechDisabledE", 0)  // auto: CAEPedSpeechAudioEntity::s_bAllSpeechDisabled
A_ROW(CAnimManager_ms_aAnimAssocGroups, "_ZN12CAnimManager19ms_aAnimAssocGroupsE", 0)  // auto: CAnimManager::ms_aAnimAssocGroups
// TODO CAnimSkeleton_GetBoneMatrix [fn] no symbol of that name. PC name: CAnimSkeleton::GetBoneMatrix
A_ROW(CCrime_ReportCrime, "_ZN6CCrime11ReportCrimeE10eCrimeTypeP7CEntityP4CPed", 0)  // auto: CCrime::ReportCrime(eCrimeType, CEntity*, CPed*)
A_ROW(CDarkel_RegisterKillByPlayer, "_ZN7CDarkel20RegisterKillByPlayerEPK4CPed11eWeaponTypebi", 0)  // auto: CDarkel::RegisterKillByPlayer(CPed const*, eWeaponType, bool, int)
A_ROW(CEventHandler_RegisterKill, "_ZN13CEventHandler12RegisterKillEPK4CPedPK7CEntity11eWeaponTypeb", 0)  // auto: CEventHandler::RegisterKill(CPed const*, CEntity const*, eWeaponType, bool)
A_ROW(CExplosion_AddExplosion, "_ZN10CExplosion12AddExplosionEP7CEntityS1_14eExplosionType7CVectorjhfh", 0)  // Android: CVector pos by value (s0-s2), PC passes const CVector*; 0x05856da8
A_ROW(CFireManager_StartEntityFire, "_ZN12CFireManager9StartFireEP7CEntityS1_fhja", 0)  // Android entity overload = PC StartEntityFire; size float and bool unused (startfire2.s: s0 written only, w3 never read)
A_ROW(CFireManager_StartFire, "_ZN12CFireManager9StartFireE7CVectorfhP7CEntityjah", 0)  // Android spot overload: CVector by value (s0-s2); float size and bool unused (startfire1.s)
A_ROW(CFireManager_m_aFires, "gFireManager", 0)  // Android: gFireManager base (15848 B), CFire[60] stride 0x108 at +0
A_ROW(CFire_CreateFxSysForStrength, "_ZN5CFire22CreateFxSysForStrengthEP5RwV3dP8RwMatrix", 0)  // auto: CFire::CreateFxSysForStrength(RwV3d*, RwMatrix*)
A_ROW(CFire_Extinguish, "_ZN5CFire10ExtinguishEv", 0)  // auto: CFire::Extinguish()
A_ROW(CGlass_IsObjectGlass, "_ZN6CGlass13IsObjectGlassEP7CEntity", 0)  // auto: CGlass::IsObjectGlass(CEntity*)
A_ROW(CGlass_WindowRespondsToCollision, "_ZN6CGlass25WindowRespondsToCollisionEP7CEntityf7CVectorS2_b", 0)  // auto: CGlass::WindowRespondsToCollision(CEntity*, float, CVector, CVector, bool)
A_ROW(CModelInfo_MI_ROADBLOCKFUCKEDCAR1, "MI_ROADBLOCKFUCKEDCAR1", 0)  // i16 model index; exact symbol 0x0a960b40 size 2
A_ROW(CModelInfo_MI_ROADWORKBARRIER1, "MI_ROADWORKBARRIER1", 0)  // i16 model index; exact symbol 0x0a960b42 size 2
A_ROW(CObject_SetIsStatic, "_ZN7CObject11SetIsStaticEb", 0)  // auto: CObject::SetIsStatic(bool)
A_ROW(CPed_KillPedWithCar, "_ZN4CPed14KillPedWithCarEP8CVehiclefb", 0)  // auto: CPed::KillPedWithCar(CVehicle*, float, bool)
A_ROW(CPhysical_AttachEntityToEntity, "_ZN9CPhysical20AttachEntityToEntityEP7CEntity7CVectorS2_", 0)  // Android: offset and euler CVector by value (s0-s5); layout +0x160/+0x168/+0x174 matches PC; 0x05483454
A_ROW(CPools_ms_pDummyPool, "_ZN6CPools13ms_pDummyPoolE", 0)  // auto: CPools::ms_pDummyPool
A_ROW(CProjectileInfo_AddProjectile, "_ZN15CProjectileInfo13AddProjectileEP7CEntity11eWeaponType7CVectorfPS3_S1_", 0)  // Android: CVector pos by value (s0-s2), force s3; dir and target pointers; 0x058583b4
A_ROW(CProjectileInfo_gaProjectileInfo, "gaProjectileInfo", 0x24)  // active byte of entry 0 (PC 0x14568262C); Fire.cpp "- 0x1C" = entry +8; stride 0x38
A_ROW(CProjectileInfo_ms_apProjectile, "_ZN15CProjectileInfo15ms_apProjectileE", 0)  // auto: CProjectileInfo::ms_apProjectile
A_ROW(CTaskSimplePlayerOnFoot_PlayIdleAnimations, "_ZN23CTaskSimplePlayerOnFoot18PlayIdleAnimationsEP10CPlayerPed", 0)  // auto: CTaskSimplePlayerOnFoot::PlayIdleAnimations(CPlayerPed*)
A_ROW(CTrain_CreateMissionTrain, "_ZN6CTrain18CreateMissionTrainE7CVectorbjPPS_S2_iibi", 0)  // auto: CTrain::CreateMissionTrain(CVector, bool, unsigned int, CTrain**, CTrain**, int, int, bool, int)
A_ROW(CTrain_bDisableRandomTrains, "_ZN6CTrain20bDisableRandomTrainsE", 0)  // auto: CTrain::bDisableRandomTrains
A_ROW(CVehicle_FireTruckControl, "_ZN11CAutomobile16FireTruckControlEP5CFire", 0)  // Android: CAutomobile member (PC CVehicle); 0x05646d1c; no UpdateOne call in its body
A_ROW(CVehicle_InflictDamage, "_ZN8CVehicle13InflictDamageEP7CEntity11eWeaponTypef7CVector", 0)  // auto: CVehicle::InflictDamage(CEntity*, eWeaponType, float, CVector)
A_ROW(CWaterCannons_aCannons, "_ZN13CWaterCannons8aCannonsE", 0)  // auto: CWaterCannons::aCannons
A_ROW(CWeapon_GenerateDamageEvent, "_ZN7CWeapon19GenerateDamageEventEP4CPedP7CEntity11eWeaponTypei14ePedPieceTypesi", 0)  // Android: x0 = victim CPed (flags +0x634 read at entry), no CWeapon used; PC args; 0x05856268
