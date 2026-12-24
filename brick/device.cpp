#include "device.h"
#include "log.h"

#include <cstdlib>
#include <cstring>

namespace deadstation::device
{

namespace
{

Kind detect()
{
	const char *platform = getenv("PLATFORM");
	if (platform != nullptr && strcmp(platform, "tg5040") == 0)
		return Kind::Brick;
	if (platform != nullptr && strcmp(platform, "h700") == 0)
		return Kind::H700;
	DS_LOG("recomp module: runs on NextUI's tg5040 or h700, not on PLATFORM=%s", platform != nullptr ? platform : "(none)");
	exit(4);
}

}

Kind kind()
{
	static const Kind k = detect();
	return k;
}

const char *platformName()
{
	return brick() ? "tg5040" : "h700";
}

std::string vulkanDriver()
{
	const char *driver = getenv("DEADSTATION_VULKAN_DRIVER");
	return driver != nullptr ? driver : "";
}

}
