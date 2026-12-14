// The handheld a recomp module runs on, from NextUI's $PLATFORM: the TrimUI Brick (tg5040) or an Anbernic H700 handheld
// (h700: the RG40XXH, the RG SP). One module serves both; what differs is asked here.
#pragma once
#include <string>

namespace deadstation::device
{

enum class Kind { Brick, H700 };

// $PLATFORM as NextUI sets it; any other value (or none) ends the module with the reason in its log, before the game starts
Kind kind();
inline bool brick() { return kind() == Kind::Brick; }
inline bool h700() { return kind() == Kind::H700; }
// "tg5040" or "h700"
const char *platformName();
// The Vulkan driver to open directly, as Deadstation names it in DEADSTATION_VULKAN_DRIVER (an H700's malisx2, in its pak);
// empty where it names none (the Brick: the system's Vulkan loader)
std::string vulkanDriver();

}
