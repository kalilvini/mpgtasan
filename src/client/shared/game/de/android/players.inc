// Android (arm64 libUE4.so 1.87.0) rows of docs/de/map_players.tsv: A_ROW(Id, mangled symbol, addend).
// A TODO line is a row not resolved yet: the Id stays 0 and its module switches off.
// TODO CAEPedWeaponAudioEntity_WeaponFire [fn] no symbol of that name. PC name: CAEPedWeaponAudioEntity::WeaponFire
A_ROW(CBulletTraces_AddTrace, "_ZN13CBulletTraces8AddTraceEP7CVectorS1_iP7CEntity", 0)  // CBulletTraces::AddTrace(CVector*, CVector*, int, CEntity*); PC (int*, CEntity*, CVector*, CVector*, float). Android args: start, end, weapon, creator
A_ROW(CClothes_RebuildPlayer, "_ZN8CClothes13RebuildPlayerEP10CPlayerPedb", 0)  // auto: CClothes::RebuildPlayer(CPlayerPed*, bool)
A_ROW(CEntryExitManager_ms_exitEnterState, "_ZN17CEntryExitManager17ms_exitEnterStateE", 0)  // auto: CEntryExitManager::ms_exitEnterState
// TODO CPad_AimAction [global_ref] no symbol of that name. PC name: CPad::AimAction
// TODO CPad_AimHeldTimer [global_ref] no symbol of that name. PC name: CPad::AimHeldTimer
// TODO CPad_Getter_1155970 [fn] no symbol of that name. PC name: CPad::Getter_1155970
// TODO CPad_Getter_1155D40 [fn] no symbol of that name. PC name: CPad::Getter_1155D40
// TODO CPad_Getter_1155F00 [global_ref] no symbol of that name. PC name: CPad::Getter_1155F00
// TODO CPad_Getter_1155FF0 [global_ref] no symbol of that name. PC name: CPad::Getter_1155FF0
A_ROW(CPad_Getter_1156520, "_ZN4CPad19GetPedWalkLeftRightEbi", 0)  // CPad::GetPedWalkLeftRight(bool, int) 0546addc; PC notes "walk left/right"; args (AB, AD) match
A_ROW(CPad_Getter_1156640, "_ZN4CPad16GetPedWalkUpDownEbi", 0)  // CPad::GetPedWalkUpDown(bool, int) 0546af9c; PC notes "walk up/down"; args (AB, AD) match
A_ROW(CPad_Getter_1156760, "_ZN4CPad11GetLookLeftEv", 0)  // CPad::GetLookLeft() 0546e5b0; read by DoDriveByShootings first (docs/de/map_players.tsv CPad_DoDriveByShootings note: look left/right getters 1156760/1156930)
A_ROW(CPad_Getter_1156930, "_ZN4CPad12GetLookRightEv", 0)  // CPad::GetLookRight() 0546e824; same DoDriveByShootings note
// TODO CPad_Getter_1156B00 [global_ref] no symbol of that name. PC name: CPad::Getter_1156B00
// TODO CPad_Getter_1156C20 [global_ref] no symbol of that name. PC name: CPad::Getter_1156C20
// TODO CPad_Getter_1156D40 [fn] no symbol of that name. PC name: CPad::Getter_1156D40
// TODO CPad_Getter_1156FB0 [fn] no symbol of that name. PC name: CPad::Getter_1156FB0
// TODO CPad_Getter_1157130 [global_ref] no symbol of that name. PC name: CPad::Getter_1157130
A_ROW(CPad_Getter_11572B0, "_ZN4CPad7GetHornEv", 0)  // CPad::GetHorn() 0546cbd0; PC prologue cmp byte [+0x14C] (horn flag), Android flag +0x148 (device check)
// TODO CPad_Getter_1157420 [fn] no symbol of that name. PC name: CPad::Getter_1157420
A_ROW(CPad_Getter_11575D0, "_ZN4CPad14GetCarGunFiredEbbb", 0)  // CPad::GetCarGunFired(bool, bool, bool) 0546fb80; PC (pad, char, char, char) -> u16; key uses args 2-3 as before
// TODO CPad_Getter_11579D0 [fn] no symbol of that name. PC name: CPad::Getter_11579D0
// TODO CPad_Getter_1157A50 [fn] no symbol of that name. PC name: CPad::Getter_1157A50
// TODO CPad_Getter_1157BB0 [fn] no symbol of that name. PC name: CPad::Getter_1157BB0
// TODO CPad_Getter_1157BE0 [fn] no symbol of that name. PC name: CPad::Getter_1157BE0
// TODO CPad_Getter_1157F50 [global_ref] no symbol of that name. PC name: CPad::Getter_1157F50
A_ROW(CPad_Getter_1158230, "_ZN4CPad14GetExitVehicleEi", 0)  // CPad::GetExitVehicle(int) 05470e44; PC prologue cmp byte [+0x15D]; Android flag +0x15D
// TODO CPad_Getter_11584C0 [fn] no symbol of that name. PC name: CPad::Getter_11584C0
// TODO CPad_Getter_1158760 [fn] no symbol of that name. PC name: CPad::Getter_1158760
// TODO CPad_Getter_1158830 [global_ref] no symbol of that name. PC name: CPad::Getter_1158830
// TODO CPad_Getter_1158B80 [fn] no symbol of that name. PC name: CPad::Getter_1158B80
// TODO CPad_Getter_1158BE0 [fn] no symbol of that name. PC name: CPad::Getter_1158BE0
// TODO CPad_Getter_1158C50 [fn] no symbol of that name. PC name: CPad::Getter_1158C50
A_ROW(CPad_Getter_1158D50, "_ZN4CPad12DuckJustDownEP4CPed", 0)  // CPad::DuckJustDown(CPed*) 05472450; PC prologue cmp byte [+0x15E]; Android flag +0x15E
// TODO CPad_Getter_1158E30 [fn] no symbol of that name. PC name: CPad::Getter_1158E30
// TODO CPad_Getter_1158F30 [fn] no symbol of that name. PC name: CPad::Getter_1158F30
// TODO CPad_Getter_1158F80 [fn] no symbol of that name. PC name: CPad::Getter_1158F80
// TODO CPad_Getter_11590B0 [fn] no symbol of that name. PC name: CPad::Getter_11590B0
// TODO CPad_Getter_1159180 [fn] no symbol of that name. PC name: CPad::Getter_1159180
// TODO CPad_Getter_1159640 [global_ref] no symbol of that name. PC name: CPad::Getter_1159640
// TODO CPad_Getter_1159720 [global_ref] no symbol of that name. PC name: CPad::Getter_1159720
// TODO CPad_Getter_1159800 [fn] no symbol of that name. PC name: CPad::Getter_1159800
A_ROW(CPad_Getter_115AE40, "_ZN4CPad14WeaponJustDownEP4CPedb", 0)  // CPad::WeaponJustDown(CPed*, bool) 05474b80; only bool getter with (CPed*, bool); Android flag +0x15B
// TODO CPad_Getter_115B2D0 [fn] no symbol of that name. PC name: CPad::Getter_115B2D0
// TODO CPad_Getter_115BCA0 [fn] no symbol of that name. PC name: CPad::Getter_115BCA0
// TODO CPad_HidDeviceIndex [global_ref] no symbol of that name. PC name: CPad::HidDeviceIndex
// TODO CPad_HidDevices [global_ref] no symbol of that name. PC name: CPad::HidDevices
A_ROW(CPedGroups_ms_activeGroups, "_ZN10CPedGroups15ms_activeGroupsE", 0)  // auto: CPedGroups::ms_activeGroups
A_ROW(CPedGroups_ms_groups, "_ZN10CPedGroups9ms_groupsE", 0)  // auto: CPedGroups::ms_groups
A_ROW(CPedIntelligence_ClearTaskDuckSecondary, "_ZN16CPedIntelligence22ClearTaskDuckSecondaryEv", 0)  // auto: CPedIntelligence::ClearTaskDuckSecondary()
A_ROW(CPedIntelligence_FlushImmediately, "_ZN16CPedIntelligence16FlushImmediatelyEb", 0)  // auto: CPedIntelligence::FlushImmediately(bool)
A_ROW(CPedIntelligence_GetTaskJetPack, "_ZNK16CPedIntelligence14GetTaskJetPackEv", 0)  // auto: CPedIntelligence::GetTaskJetPack() const
A_ROW(CPedIntelligence_GetTaskUseGun, "_ZNK16CPedIntelligence13GetTaskUseGunEv", 0)  // auto: CPedIntelligence::GetTaskUseGun() const
A_ROW(CPedIntelligence_SetTaskDuckSecondary, "_ZN16CPedIntelligence20SetTaskDuckSecondaryEt", 0)  // auto: CPedIntelligence::SetTaskDuckSecondary(unsigned short)
A_ROW(CPlayerPed_ProcessControl, "_ZN10CPlayerPed14ProcessControlEv", 0)  // auto: CPlayerPed::ProcessControl()
A_ROW(CTaskSimpleUseGun_ControlGun, "_ZN17CTaskSimpleUseGun10ControlGunEP4CPedP7CEntitya", 0)  // auto: CTaskSimpleUseGun::ControlGun(CPed*, CEntity*, signed char)
A_ROW(CTaskSimpleUseGun_SetPedPosition, "_ZN17CTaskSimpleUseGun14SetPedPositionEP4CPed", 0)  // auto: CTaskSimpleUseGun::SetPedPosition(CPed*)
A_ROW(CTheScripts_RemoveThisPed_call, "_ZN14CRunningScript23ProcessCommands100To199Ei", 0x10C4)  // BL 053b26d8 in ProcessCommands100To199 (DELETE_CHAR 0x9B); PC 10B67CA
A_ROW(CTimer_ms_fTimeScale, "_ZN6CTimer13ms_fTimeScaleE", 0)  // auto: CTimer::ms_fTimeScale
A_ROW(CVehicle_DoDriveByShootings, "_ZN8CVehicle18DoDriveByShootingsEv", 0)  // auto: CVehicle::DoDriveByShootings()
// TODO CVehicle_FireFixedMachineGuns_Call1 [callsite] callsite/insn: needs the arm64 site. PC name: CVehicle::FireFixedMachineGuns_Call1
// TODO CVehicle_FireFixedMachineGuns_Call2 [callsite] callsite/insn: needs the arm64 site. PC name: CVehicle::FireFixedMachineGuns_Call2
A_ROW(CWeapon_DoBulletImpact, "_ZN7CWeapon14DoBulletImpactEP7CEntityS1_P7CVectorS3_P9CColPointi", 0)  // auto: CWeapon::DoBulletImpact(CEntity*, CEntity*, CVector*, CVector*, CColPoint*, int)
A_ROW(CWeapon_Fire, "_ZN7CWeapon4FireEP7CEntityP7CVectorS3_S1_S3_S3_b", 0)  // auto: CWeapon::Fire(CEntity*, CVector*, CVector*, CEntity*, CVector*, CVector*, bool)
A_ROW(CWorld_FindGroundZFor3DCoord, "_ZN6CWorld21FindGroundZFor3DCoordEfffPbPP7CEntityP7CVector", 0)  // auto: CWorld::FindGroundZFor3DCoord(float, float, float, bool*, CEntity**, CVector*)
A_ROW(CWorld_ProcessLineOfSight, "_ZN6CWorld18ProcessLineOfSightERK7CVectorS2_R9CColPointRP7CEntitybbbbbbbbP6TArrayIS6_22TSizedDefaultAllocatorILi32EEE", 0)  // auto: CWorld::ProcessLineOfSight(CVector const&, CVector const&, CColPoint&, CEntity*&, bool, bool, bool, bool, bool, bool, bool, bool, TArray<CEntity*, TSizedDefaultAllocator<32>>*)
A_ROW(Fx_c_TriggerGunshot, "_ZN4Fx_c14TriggerGunshotEP9AGTAActorR7CVectorS3_bP10AGTAWeapon", 0)  // auto: Fx_c::TriggerGunshot(AGTAActor*, CVector&, CVector&, bool, AGTAWeapon*)
// TODO Gameface_Singleton [global_ref] no symbol of that name. PC name: Gameface::Singleton
