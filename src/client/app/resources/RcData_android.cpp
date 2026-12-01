// Android: coop.rc's RCDATA from RcBlobs_android.S (Windows reads the module's resources).
#include "app/resources/RcData.h"

#include <cwchar>

extern "C" const char rc_microphone[], rc_microphone_end[], rc_cutscene_ways[], rc_cutscene_ways_end[], rc_cutscene_places[],
    rc_cutscene_places_end[];

std::string_view RcData(const wchar_t* name) {
    static const struct { const wchar_t* name; const char *begin, *end; } kAll[] = {
        {L"MICROPHONE", rc_microphone, rc_microphone_end},
        {L"CUTSCENE_WAYS", rc_cutscene_ways, rc_cutscene_ways_end},
        {L"CUTSCENE_PLACES", rc_cutscene_places, rc_cutscene_places_end}};
    for (auto& r : kAll)
        if (!wcscmp(r.name, name)) return std::string_view(r.begin, r.end - r.begin);
    return {};
}
