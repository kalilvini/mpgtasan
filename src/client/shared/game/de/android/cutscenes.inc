// Android (arm64 libUE4.so 1.87.0) rows of docs/de/map_cutscenes.tsv: A_ROW(Id, mangled symbol, addend).
// A TODO line is a row not resolved yet: the Id stays 0 and its module switches off.
A_ROW(CAnimManager_LoadAnimFile, "_ZN12CAnimManager12LoadAnimFileEP8RwStreambPA32_Kc", 0)  // CAnimManager::LoadAnimFile(RwStream*, bool, char const (*)[32]), the stream overload (PC FF1380)
A_ROW(CCutsceneMgr_FinishCutscene, "_ZN12CCutsceneMgr14FinishCutsceneEv", 0)  // auto: CCutsceneMgr::FinishCutscene()
A_ROW(CCutsceneMgr_IsSkipPressed, "_ZN12CCutsceneMgr32IsCutsceneSkipButtonBeingPressedEv", 0)  // bool(void) (PC IsSkipPressed FF8A30)
A_ROW(CCutsceneMgr_LoadCutsceneData, "_ZN12CCutsceneMgr16LoadCutsceneDataEPKc", 0)  // auto: CCutsceneMgr::LoadCutsceneData(char const*)
A_ROW(CCutsceneMgr_Start, "_ZN12CCutsceneMgr13StartCutsceneEv", 0)  // void(void) (PC Start FF6910)
A_ROW(CCutsceneMgr_ms_cutsceneOffset, "_ZN12CCutsceneMgr17ms_cutsceneOffsetE", 0)  // auto: CCutsceneMgr::ms_cutsceneOffset
// TODO CCutsceneMgr_ms_finished [global_ref] unexported: PC byte 0xaa1d9a5 is read by FinishCutscene and never written there; the owned code uses CCutsceneMgr_HasCutsceneFinished instead
A_ROW(CCutsceneMgr_ms_mode, "_ZN12CCutsceneMgr21ms_cutscenePlayStatusE", 0)  // PC ms_mode FF7B21: StartCutscene stores 1 then 2 here
A_ROW(CCutsceneMgr_ms_numCutsceneObjs, "_ZN12CCutsceneMgr18ms_numCutsceneObjsE", 0)  // auto: CCutsceneMgr::ms_numCutsceneObjs
// TODO CCutsceneMgr_ms_numUeObjects [global_ref] no symbol of that name. PC name: CCutsceneMgr::ms_numUeObjects
A_ROW(CCutsceneMgr_ms_pCutsceneObjects, "_ZN12CCutsceneMgr19ms_pCutsceneObjectsE", 0)  // auto: CCutsceneMgr::ms_pCutsceneObjects
// TODO CCutsceneMgr_ms_ueObjects [global_ref] no symbol of that name. PC name: CCutsceneMgr::ms_ueObjects
A_ROW(CFile_Close, "_ZN8CFileMgr9CloseFileEy", 0)  // CFileMgr::CloseFile(unsigned long long) (PC CFile::Close ADB7B0)
A_ROW(CFile_Open, "_ZN8CFileMgr8OpenFileEPKcS1_", 0)  // CFileMgr::OpenFile(char const*, char const*) returns the handle (PC CFile::Open ADA8C0)
// TODO FName_FromString [fn] no symbol of that name. PC name: FName::FromString
// TODO FName_NamePool [global_ref] no symbol of that name. PC name: FName::NamePool
A_NEW(CCutsceneMgr_HasCutsceneFinished, "_ZN12CCutsceneMgr19HasCutsceneFinishedEv", 0)  // bool(void), true when no cutscene runs; Android stand-in for PC ms_finished
