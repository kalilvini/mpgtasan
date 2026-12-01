// Android (arm64 libUE4.so 1.87.0) rows of docs/de/map_vehicles.tsv: A_ROW(Id, mangled symbol, addend).
// A TODO line is a row not resolved yet: the Id stays 0 and its module switches off.
A_NEW(CAEVehicleAudioEntity_ProcessVehicleSirenAlarmHorn, "_ZN21CAEVehicleAudioEntity28ProcessVehicleSirenAlarmHornER14cVehicleParams", 0)  // GetHornState is inlined into it (no caller of its own): Vehicles.cpp hooks this
A_ROW(CAEVehicleAudioEntity_GetHornState, "_ZN21CAEVehicleAudioEntity12GetHornStateEPhR14cVehicleParams", 0)  // auto: CAEVehicleAudioEntity::GetHornState(unsigned char*, cVehicleParams&)
// TODO CAEVehicleAudioEntity_PlayHorn [fn] no symbol of that name. PC name: CAEVehicleAudioEntity::PlayHorn
A_ROW(CAEVehicleAudioEntity_Service, "_ZN21CAEVehicleAudioEntity7ServiceEv", 0)  // auto: CAEVehicleAudioEntity::Service()
A_ROW(CAutomobile_Fix, "_ZN11CAutomobile3FixEv", 0)  // auto: CAutomobile::Fix()
A_ROW(CAutomobile_SetupDamageAfterLoad, "_ZN11CAutomobile20SetupDamageAfterLoadEv", 0)  // auto: CAutomobile::SetupDamageAfterLoad()
A_ROW(CCarCtrl_SteerAICarWithPhysics, "_ZN8CCarCtrl21SteerAICarWithPhysicsEP8CVehicle", 0)  // auto: CCarCtrl::SteerAICarWithPhysics(CVehicle*)
A_ROW(CEntity_GetColModel, "_ZN7CEntity11GetColModelEv", 0)  // auto: CEntity::GetColModel()
// TODO CSkidmarks_RegisterOne [fn] ambiguous. PC name: CSkidmarks::RegisterOne. candidates: _ZN10CSkidmarks11RegisterOneEjRK7CVectorff13eSkidmarkTypePbf = CSkidmarks::RegisterOne(unsigned int, CVector const&, float, float, eSkidmarkType, bool*, float); _ZN10CSkidmarks11RegisterOneEjRK7CVectorffPbS3_f = CSkidmarks::RegisterOne(unsigned int, CVector const&, float, float, bool*, bool*, float)
A_ROW(CTaskSimpleGangDriveBy_ProcessPed, "_ZN22CTaskSimpleGangDriveBy10ProcessPedEP4CPed", 0)  // auto: CTaskSimpleGangDriveBy::ProcessPed(CPed*)
A_ROW(CVehicle_GetSpecialColModel, "_ZN8CVehicle18GetSpecialColModelEv", 0)  // auto: CVehicle::GetSpecialColModel()
// TODO CVehicle_SetCreatedBy [fn] no symbol of that name. PC name: CVehicle::SetCreatedBy
// TODO CVehicle_SetTowLink [fn] no symbol of that name. PC name: CVehicle::SetTowLink
// TODO CVehicle_SpecialHydraulicWheels0 [global_ref] no symbol of that name. PC name: CVehicle::SpecialHydraulicWheels0
