#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace coop::flow {
// Android: a PC DE save (format 41) rewritten in place to the phone's format (35); false with the reason when it cannot be
bool IsPcSave(const std::vector<uint8_t>& save);
bool ConvertPcSave(std::vector<uint8_t>& save, std::string& why);
}  // namespace coop::flow
