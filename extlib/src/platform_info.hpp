#pragma once

#include <string>

struct rc_client_t;

namespace ra::platform {

// Returns a concise OS descriptor like "Windows 11", "macOS 15.3", or "Linux".
std::string get_os_descriptor();

// Formats a RetroAchievements-compliant User-Agent header:
//   BanjoRecompRA/<version> (<OS>) rcheevos/<ver>
std::string build_user_agent(rc_client_t* client);

} // namespace ra::platform
