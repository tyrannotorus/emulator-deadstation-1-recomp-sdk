#include "pipeline_cache.h"
#include "log.h"

#include "crc32.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <unistd.h>

namespace deadstation::pipelinecache
{
namespace
{

// before the driver's data in the file
struct Header
{
	char magic[8];
	uint64_t size;		// the data's, in bytes
	uint32_t crc;		// its CRC-32
	uint32_t zero;
};
constexpr char Magic[8] = { 'D', 'S', 'P', 'I', 'P', 'E', 'S', '1' };

// there while the driver reads the cache
std::string marker(const std::string& file)
{
	return file + ".reading";
}

// the file's data, as it was saved; false with why
bool readWhole(FILE *f, std::vector<uint8_t>& data, const char *&why)
{
	Header header;
	if (std::fread(&header, sizeof(header), 1, f) != 1 || std::memcmp(header.magic, Magic, sizeof(Magic)) != 0)
	{
		why = "not in this version's form";
		return false;
	}
	std::fseek(f, 0, SEEK_END);
	const long end = std::ftell(f);
	if (end < 0 || header.size != (uint64_t)end - sizeof(header))
	{
		why = "not its whole length";
		return false;
	}
	std::fseek(f, sizeof(header), SEEK_SET);
	data.resize(header.size);
	if (std::fread(data.data(), 1, data.size(), f) != data.size())
	{
		why = "not readable";
		return false;
	}
	if (crc32_compute(data.data(), data.size()) != header.crc)
	{
		why = "damaged";
		return false;
	}
	return true;
}

// whether this driver on this GPU made the data, by the header Vulkan has every driver start it with
bool madeHere(const std::vector<uint8_t>& data, vk::PhysicalDevice gpu)
{
	VkPipelineCacheHeaderVersionOne header;
	if (data.size() < sizeof(header))
		return false;
	std::memcpy(&header, data.data(), sizeof(header));
	const vk::PhysicalDeviceProperties props = gpu.getProperties();
	return header.headerSize >= sizeof(header) && header.headerSize <= data.size() && header.headerVersion == VK_PIPELINE_CACHE_HEADER_VERSION_ONE &&
			header.vendorID == props.vendorID && header.deviceID == props.deviceID &&
			std::memcmp(header.pipelineCacheUUID, props.pipelineCacheUUID.data(), VK_UUID_SIZE) == 0;
}

}

std::vector<uint8_t> load(const std::string& file, vk::PhysicalDevice gpu)
{
	std::vector<uint8_t> data;
	const char *why = nullptr;
	if (FILE *f = std::fopen(file.c_str(), "rb"))
	{
		if (access(marker(file).c_str(), F_OK) == 0)
			why = "the last run ended as the driver read it";
		else if (readWhole(f, data, why) && !madeHere(data, gpu))
			why = "another driver's";
		std::fclose(f);
	}
	std::remove(marker(file).c_str());
	if (why != nullptr)
	{
		DS_LOG("recomp gpu: the driver's cache deleted (%s): its pipelines made anew", why);
		std::remove(file.c_str());
		return {};
	}
	if (!data.empty())
		if (FILE *f = std::fopen(marker(file).c_str(), "w"))
			std::fclose(f);
	return data;
}

void done(const std::string& file)
{
	std::remove(marker(file).c_str());
}

bool save(const std::string& file, const std::vector<uint8_t>& data)
{
	Header header {};
	std::memcpy(header.magic, Magic, sizeof(Magic));
	header.size = data.size();
	header.crc = crc32_compute(data.data(), data.size());
	const std::string made = file + ".new";
	bool written = false;
	if (FILE *f = std::fopen(made.c_str(), "wb"))
	{
		written = std::fwrite(&header, sizeof(header), 1, f) == 1 && std::fwrite(data.data(), 1, data.size(), f) == data.size() &&
				std::fflush(f) == 0 && fsync(fileno(f)) == 0;
		written = std::fclose(f) == 0 && written;
	}
	if (written && std::rename(made.c_str(), file.c_str()) == 0)
		return true;
	DS_LOG("recomp gpu: the driver's cache not saved: %s", std::strerror(errno));
	std::remove(made.c_str());
	return false;
}

}
