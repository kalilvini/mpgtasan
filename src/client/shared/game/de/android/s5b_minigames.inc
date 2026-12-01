// Android (arm64 libUE4.so 1.87.0) rows of docs/de/map_s5b_minigames.tsv: A_ROW(Id, mangled symbol, addend).
// A TODO line is a row not resolved yet: the Id stays 0 and its module switches off.
A_ROW(CAEAudioHardware_GetBeatInfo_GetTrackPlayTime_call, "_ZN16CAEAudioHardware11GetBeatInfoEP9tBeatInfo", 0x5D8)  // callsite: bl CAEAudioHardware::GetTrackPlayTime at 0x052b107c, GetBeatInfo 0x052b0aa4 (only bl to it in GetBeatInfo)
A_NEW(AEAudioHardware, "AEAudioHardware", 0)  // the CAEAudioHardware instance: GetTrackPlayTime's `this`
A_ROW(CAEAudioHardware_GetTrackPlayTime, "_ZN16CAEAudioHardware16GetTrackPlayTimeEv", 0)  // auto: CAEAudioHardware::GetTrackPlayTime()
