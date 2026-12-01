#pragma once
#include <cstdint>

namespace coop {

bool VoiceIsSpeaking(uint8_t playerId);  // a voice frame of this player was played in the last moment
bool VoiceIsTransmitting();              // the local microphone is being sent
#ifdef __ANDROID__
namespace voice {
void SetTalking(bool talking);  // the touch push-to-talk button, pressed or released
}  // namespace voice
#endif

}  // namespace coop
