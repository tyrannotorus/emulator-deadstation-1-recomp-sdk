// The driver's pipeline cache, kept on the card between runs. A driver trusts what it is given and can crash on damaged data (a card
// pulled out, the power lost as it was written), at every start: so the file is checked before the driver sees it, and one it
// crashed over all the same is not given to it twice.
#pragma once
#include "vk.h"

#include <cstdint>
#include <string>
#include <vector>

namespace deadstation::pipelinecache
{

// The cache in the file, whole and made by this driver on this GPU; else empty, the file deleted and why in the log (the driver
// then makes the pipelines anew: a slower start, once). Until done(), the driver is taken to be reading it.
std::vector<uint8_t> load(const std::string& file, vk::PhysicalDevice gpu);
// the driver has made what it reads the cache for: a run that ends before this has its cache deleted at the next start
void done(const std::string& file);
// written beside the file, then in its place; false (logged, the file as it was) if it can't be
bool save(const std::string& file, const std::vector<uint8_t>& data);

}
