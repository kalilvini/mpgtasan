// Android rows resolved by RE slice re_a (see the row comments for the proof).

A_ROW(CWeaponInfo_aWeaponInfo, "aWeaponInfo", 0)  // global: aWeaponInfo exported, size 8960; CWeaponInfo::GetWeaponInfo (0x5869d9c) loads GOT 0xa8ba3f0 -> 0xae71578, stride 0x70

A_ROW(CVehicle_SpecialHydraulicWheels0, "_ZN8CVehicle23m_aSpecialHydraulicDataE", 0x18)  // global: CVehicle::m_aSpecialHydraulicData + 0x18; CAutomobile::ProcessControl (0x57e559c: ldr s1, [x10, #0x18]), CVehicle::GetSpecialColModel (0x5840dbc: stp xzr, xzr, [x8, #0x18])

A_ROW(CAnimSkeleton_GetBoneMatrix, "_ZN19CAnimBlendClumpData16GetGTABoneMatrixEib", 0)  // fn: CAnimBlendClumpData::GetGTABoneMatrix(int, bool) (0x52a85ec); CTaskSimpleHoldEntity::SetPedPosition (0x57c9f84: bl 0x52a85ec) passing skeleton actor+0x308 and boneTag boneFrame+0x18

A_ROW(CModelInfo_MI_OYSTER, "MI_OYSTER", 0)  // global: MI_OYSTER exported (0x0a960b3c, size 2); loaded via GOT 0xa8b9060 in InitModelIndices

A_ROW(CModelInfo_MI_HORSESHOE, "MI_HORSESHOE", 0)  // global: MI_HORSESHOE exported (0x0a960b3e, size 2); loaded via GOT 0xa8b9068 in InitModelIndices

// TODO CVehicle_SetCreatedBy: inlined into all callers (e.g. CRunningScript::ProcessCommands400To499 at 0x53d246c); callers should use CCarCtrl::UpdateCarCount(v, 1), v+0x780 = by, CCarCtrl::UpdateCarCount(v, 0)

A_ROW(CTrain_pTrackNodes, "pTrackNodes", 0)  // global: pTrackNodes exported (0x0ae3ce98, size 32 = 4x8); CTrain::InitTrains (0x582fbd4: ldr x21, [x21, #0xeb8])

A_ROW(CTrain_NumTrackNodes, "NumTrackNodes", 0)  // global: NumTrackNodes exported (0x0ae3ce84, size 16 = 4x4); CTrain::InitTrains (0x582fbd8: ldr x8, [x8, #0xec8])

A_ROW(CTaskComplexGoPickUpEntity_ctor, "_ZN26CTaskComplexGoPickUpEntityC1EP7CEntity12AssocGroupId", 0)  // fn: CTaskComplexGoPickUpEntity::CTaskComplexGoPickUpEntity(CEntity*, AssocGroupId) (0x57caec8)

A_ROW(CModelInfo_MI_BRIBE, "MI_PICKUP_BRIBE", 0)  // global: MI_PICKUP_BRIBE exported (0x0a960b22, size 2); CPickup::Update (0x53981ac: ldr x28, [x28, #0xff0]; ldrh w9, [x28])

A_ROW(CGarages_aCarsInSafeHouses, "_ZN8CGarages16aCarsInSafeHouseE", 0)  // global: CGarages::aCarsInSafeHouse (0x0aa47b50, size 5120 = 20x4x64); CGarages::Update (0x5380c20), CGarage::Update (0x5381054)

A_ROW(CGarages_Update_call, "_ZN8CGarages6UpdateEv", 0x8c)  // callsite: CGarages::Update (0x5380b74) + 0x8c -> 0x5380c00 (bl 0x5380d04 <CGarage::Update(int)>)

A_ROW(CGarages_CloseHideOutGaragesBeforeSave_StoreCars_call, "_ZN8CGarages29CloseHideOutGaragesBeforeSaveEv", 0x54)  // callsite: CGarages::CloseHideOutGaragesBeforeSave (0x5387d0c) + 0x54 -> 0x5387d60 (bl 0x5384bd8 <CGarage::StoreAndRemoveCarsForThisHideOut(CStoredCar*, int)>)

A_ROW(CGarage_Update_StoreCars_call, "_ZN7CGarage6UpdateEi", 0x358)  // callsite: CGarage::Update (0x5380d04) + 0x358 -> 0x538105c (bl 0x5384bd8 <CGarage::StoreAndRemoveCarsForThisHideOut(CStoredCar*, int)>)

A_ROW(CGarage_Update_PositionStoredCars_call, "_ZN7CGarage6UpdateEi", 0x5fc)  // callsite: CGarage::Update (0x5380d04) + 0x5fc -> 0x5381300 (bl 0x5385434 <CGarage::NeatlyLineUpStoredCars(CStoredCar*)>)

A_ROW(CGarage_PositionStoredCars, "_ZN7CGarage22NeatlyLineUpStoredCarsEP10CStoredCar", 0)  // fn: CGarage::NeatlyLineUpStoredCars(CStoredCar*) (0x5385434); lines up first 3 cars (+0x3c, +0x3d, +0x8, +0x0)

// TODO CAudioEngine_SetMissionAudioTarget: PC merged SetMissionAudioPosition and AttachMissionAudioTo{Ped,Object,Physical} into sub_141017630; Android keeps separate exports _ZN12CAudioEngine23SetMissionAudioPositionEhR7CVector (0x52f7650), _ZN12CAudioEngine23AttachMissionAudioToPedEhP4CPed (0x52f7678), _ZN12CAudioEngine26AttachMissionAudioToObjectEhP7CObject (0x52f769c), _ZN12CAudioEngine28AttachMissionAudioToPhysicalEhP9CPhysical (0x52f76c0)

A_ROW(CAEVehicleAudioEntity_PlayerCarSettings, "_ZN21CAEVehicleAudioEntity31s_pVehicleAudioSettingsForRadioE", 0)  // global: CAEVehicleAudioEntity::s_pVehicleAudioSettingsForRadio (0x0aa30690, size 8); returned by CAEVehicleAudioEntity::StaticGetPlayerVehicleAudioSettingsForRadio (0x52cccdc)

A_ROW(CAEVehicleAudioEntity_PlayHorn, "_ZN21CAEVehicleAudioEntity15PlayHornOrSirenEhhhR14cVehicleParams", 0)  // fn: CAEVehicleAudioEntity::PlayHornOrSiren(unsigned char, unsigned char, unsigned char, cVehicleParams&) (0x52eb12c); CAEVehicleAudioEntity::ProcessVehicleSirenAlarmHorn (0x52dead0: bl 0x52eb12c; sets bytes at +0x10a, +0x10b, +0x10c)

A_ROW(CAERadioTrackManager_CheckForStationRetune_call, "_ZN20CAERadioTrackManager7ServiceEi", 0xd8)  // callsite: CAERadioTrackManager::Service(int) (0x52c8020) + 0xd8 -> 0x52c80f8 (bl 0x52c9524 <CAERadioTrackManager::CheckForStationRetune()>)

A_ROW(CAEPedWeaponAudioEntity_WeaponFire, "_ZN20CAEWeaponAudioEntity10WeaponFireE11eWeaponTypeP9CPhysicali", 0)  // fn: CAEWeaponAudioEntity::WeaponFire(eWeaponType, CPhysical*, int) (0x52f03d0); CPlayerPed::ProcessControl (0x55e80fc: bl 0x52f03d0 with this = ped + 0x4f8)

A_ROW(CEntity_CreateRwObject, "_ZN7CEntity11CreateActorEv", 0)  // fn: CEntity::CreateActor() (0x5437310); creates UE actor at entity+0x20 using CModelInfo::ms_modelInfoPtrs[entity+0x3A]
