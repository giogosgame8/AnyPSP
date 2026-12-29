#pragma once

#include <cstdint>

namespace anypsp::prx {

/// How sceMeBootStart last started the Media Engine. Games find it in mode 2, and the menu uses mode 3, in which it
/// can also decode AAC the way that the menu's video player asks for.
inline constexpr uint32_t kMediaEngineOfGames = 2, kMediaEngineOfMenu = 3;
uint32_t media_engine_mode();
void set_media_engine_mode(uint32_t mode);

} // namespace anypsp::prx
