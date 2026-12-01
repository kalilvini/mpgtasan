// Android (arm64 libUE4.so 1.87.0) rows of docs/de/map_session.tsv: A_ROW(Id, mangled symbol, addend).
// A TODO line is a row not resolved yet: the Id stays 0 and its module switches off.
A_ROW(CGame_ShutDownForRestart, "_ZN5CGame18ShutDownForRestartEv", 0)  // auto: CGame::ShutDownForRestart()
// CGenericGameStorage_SaveLoadSlot = CGenericGameStorage::GTASerialize(int slot, bool save, bool). Android has no SaveLoadSlot; PC (int, bool) has 2 args, Android 3. Callers pass true as the third. slot -1 = use LastSlotNum. Save: w1=1, load: w1=0. Evidence: GenericSave (0x05663898) tail-calls GTASerialize(w0, 1, 1); GenericLoad (0x056638C4) calls GTASerialize(slot, 0, 1).
A_ROW(CGenericGameStorage_SaveLoadSlot, "_ZN19CGenericGameStorage12GTASerializeEibb", 0)  // GTASerialize(int, bool, bool) 0x056C33E8; see above
// TODO CMenuManager_DoSettingsBeforeStartingAGame [fn] no Android equivalent: the mobile menu does not run it. The Android flow is ShutDownForRestart + InitialiseWhenRestarting (see Flow.cpp)
// Android: IsSlotValid(int, bool) is CheckSlotDataValid(int slot, bool): the bool is never read. Evidence: 0x056503C0, 260 bytes, returns CheckDataNotCorrupt(slot, name) & 1.
A_ROW(CMenuManager_IsSlotValid, "_ZN19CGenericGameStorage18CheckSlotDataValidEib", 0)  // CGenericGameStorage::CheckSlotDataValid(int, bool) 0x056503C0
// TODO CMenuManager_RequestLoadSlot [fn] no Android equivalent: the mobile menu sets its own flag. Android load: LastSlotNum + gMobileMenu+0x6d, then ShutDownForRestart + InitialiseWhenRestarting (see Flow.cpp)
// Android: m_nSelectedSlot is the global CGenericGameStorage::LastSlotNum (int32, 0x0A965D20). PC 0-based; slot file names are 1-based (GetSaveFilename formats slot+1).
A_ROW(CMenuManager_m_nSelectedSlot, "_ZN19CGenericGameStorage11LastSlotNumE", 0)  // global int32 0x0A965D20, size 4
// TODO CPlatformFeatures_Get [fn] no Android equivalent: PC uses its ISaveGameSystem vtable ([3] SaveGame, [4] LoadGame); Android saves through C_PcSave::SaveSlotToDisk. Keep the PC path under #else
// Android: TArray<uint8>::ResizeGrow(int) takes (this, n) only; the PC second argument (oldMax) is dropped. Evidence: 0x04AE9588, 256 bytes; data +0, num +8, max +0xC.
A_ROW(TArray_ResizeGrow, "_ZN6TArrayIh22TSizedDefaultAllocatorILi32EEE10ResizeGrowEi", 0)  // TArray<unsigned char, TSizedDefaultAllocator<32>>::ResizeGrow(int) 0x04AE9588
A_NEW(CGame_InitialiseWhenRestarting, "_ZN5CGame24InitialiseWhenRestartingEv", 0)  // Android load: runs GenericLoad(LastSlotNum) when the flag byte is set. 0x0545BFD0
A_NEW(CGame_InitialiseWhenRestarting_LoadFlag, "gMobileMenu", 0x6d)  // byte flag at gMobileMenu+0x6d: load requested. Set to 1 before InitialiseWhenRestarting; cleared by it. Name not identified
