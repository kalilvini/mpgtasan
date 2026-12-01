#pragma once
// Android: a text of coop.rc by its name (L"CUTSCENE_PLACES"), empty if there is none.
#include <string_view>

std::string_view RcData(const wchar_t* name);
