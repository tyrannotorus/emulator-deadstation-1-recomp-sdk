#include "panel.h"
#include "device.h"
#include "log.h"

#include <algorithm>
#include <chrono>
#include <numeric>
#include <cmath>
#include <ctime>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace
{
// the Brick, in NextUI's mode: its pages before, ours from there (an H700's are worked out from fb0: init)
constexpr uint32_t FirstPage = 16;

// Allwinner's dma-buf export of the framebuffer's memory
struct FbDmabuf
{
	uint32_t fd;
	uint32_t flags;
};
constexpr unsigned long FBIOGET_DMABUF = _IOR('F', 0x21, FbDmabuf);
}

bool Panel::init(vk::Device device, bool native, std::string& error, uint32_t smallWidth)
{
	this->device = device;
	fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
	if (fd < 0)
	{
		error = std::string("/dev/fb0: ") + strerror(errno);
		return false;
	}
	fb_fix_screeninfo fix{};
	if (ioctl(fd, FBIOGET_VSCREENINFO, &var) != 0 || ioctl(fd, FBIOGET_FSCREENINFO, &fix) != 0)
	{
		error = "fb0: no screen info";
		return false;
	}
	if (var.bits_per_pixel != 32 || var.red.offset != 16 || var.green.offset != 8 || var.blue.offset != 0)
	{
		error = "fb0 is not BGRA8";
		return false;
	}
	// the page put back at the end: NextUI's first if the one shown is past its mode's (left by an emulator that ended
	// without restoring it: NextUI draws without panning, so it stayed on the screen)
	if (var.yoffset > var.yres_virtual - std::min(var.yres, var.yres_virtual))
	{
		DS_LOG("panel: fb0 shows row %u, past its mode's %u: NextUI's first page at the end", var.yoffset, var.yres_virtual);
		var.yoffset = 0;
	}
	nativeLine = fix.line_length;
	void *map = mmap(nullptr, fix.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (map != MAP_FAILED)
	{
		mapped = (uint8_t *)map;
		mappedSize = fix.smem_len;
	}
	else
		DS_LOG("panel: fb0 not mapped: %s", strerror(errno));
	const double line = var.xres + var.left_margin + var.right_margin + var.hsync_len;
	const double rows = var.yres + var.upper_margin + var.lower_margin + var.vsync_len;
	const double hz = var.pixclock != 0 ? 1e12 / (var.pixclock * line * rows) : 60.0;
	refresh = hz >= 30 && hz <= 120 ? (float)hz : 60.f;

	// the Brick: smallWidth at 4:3 (640 x 480 unless told), scaled by the display engine, unless native. An H700: the
	// screen's own size, NextUI's (a 4:3 mode would be stretched to an RG SP's 3:2; the picture is 4:3 in it, picture()),
	// its mode's height only raised to all of fb0's pages, showing NextUI's page until the first frame
	mode = var;
	const uint32_t smallHeight = smallWidth * 3 / 4;
	if (deadstation::device::h700())
	{
		mode.yres_virtual = fix.line_length != 0 ? fix.smem_len / fix.line_length : var.yres_virtual;
		if (ioctl(fd, FBIOPUT_VSCREENINFO, &mode) != 0 || ioctl(fd, FBIOGET_VSCREENINFO, &mode) != 0
				|| ioctl(fd, FBIOGET_FSCREENINFO, &fix) != 0 || mode.xres != var.xres || mode.yres != var.yres)
		{
			DS_LOG("panel: fb0's height not raised to all of its pages");
			restoreMode();
			mode = var;
			ioctl(fd, FBIOGET_FSCREENINFO, &fix);
		}
	}
	else if (!native && var.xres >= smallWidth && var.yres >= smallHeight)
	{
		mode.xres = smallWidth;
		mode.yres = smallHeight;
		mode.xres_virtual = smallWidth;
		mode.xoffset = mode.yoffset = 0;
		if (ioctl(fd, FBIOPUT_VSCREENINFO, &mode) != 0 || ioctl(fd, FBIOGET_VSCREENINFO, &mode) != 0
				|| ioctl(fd, FBIOGET_FSCREENINFO, &fix) != 0 || mode.xres != smallWidth || mode.yres != smallHeight)
		{
			DS_LOG("fb0 cannot be %u x %u, the panel's size then", smallWidth, smallHeight);
			restoreMode();
			mode = var;
			ioctl(fd, FBIOGET_FSCREENINFO, &fix);
		}
	}
	firstRow = FirstPage * var.yres;
	lineLength = fix.line_length;
	pageRows = mode.yres;
	pages = MaxPages;
	borrow = false;
	const uint32_t imageWidth = fix.line_length / 4;
	// as wide as fb0's lines: frames are drawn in its first mode.xres columns
	vk::ExternalMemoryImageCreateInfo external(vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT);
	const vk::ImageCreateInfo imageCreateInfo(vk::ImageCreateFlags(), vk::ImageType::e2D, format(), vk::Extent3D(imageWidth, mode.yres, 1), 1, 1,
			vk::SampleCountFlagBits::e1, vk::ImageTiling::eLinear, vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferSrc,
			vk::SharingMode::eExclusive, nullptr, vk::ImageLayout::eUndefined, &external);
	uint32_t held = 0;
	vk::DeviceSize imageBytes = 0;
	if (deadstation::device::h700() && fix.line_length != 0 && fix.line_length % 4 == 0 && imageWidth >= mode.xres)
	{
		// each page's first row where its image can be bound: the driver's alignment (4096 bytes, 8 rows of 640 x 480; an
		// RG SP's 480 rows of 720 are not a multiple of it) a whole number of lines. DEADUI_FB_PAGE_ROWS (tests only): more.
		vk::MemoryRequirements req;
		{
			vk::UniqueImage probe = device.createImageUnique(imageCreateInfo);
			req = device.getImageMemoryRequirements(*probe);
		}
		const vk::DeviceSize align = req.alignment;
		imageBytes = req.size;
		const uint32_t rowAlign = align > 1 ? (uint32_t)(align / std::gcd<vk::DeviceSize>(align, fix.line_length)) : 1;
		pageRows = (mode.yres + rowAlign - 1) / rowAlign * rowAlign;
		if (const char *test = getenv("DEADUI_FB_PAGE_ROWS"); test != nullptr && (uint32_t)atoi(test) > pageRows)
			pageRows = ((uint32_t)atoi(test) + rowAlign - 1) / rowAlign * rowAlign;
		const uint32_t rows = fix.smem_len / fix.line_length;
		held = rows >= mode.yres ? (rows - mode.yres) / pageRows + 1 : 0;
		// the pages as Deadstation's menu over the module counts them (the shared UI's menuPages): of NextUI's mode, those
		// its mode reaches when they are enough, else all of fb0's memory (DEADUI_FB_PAGES, tests only: fewer). With NextUI's
		// two and three more, the frames in the last ones from max(2, pages - 5) (an RG40XXH's 2-5), the menu in the two
		// before (NextUI's own 0 and 1); with fewer, the frames in every page from 0, three at least, the menu borrowing
		// two of them while the module is paused
		const uint32_t reached = var.yres_virtual / var.yres;
		uint32_t total = reached >= 5 ? reached : (uint32_t)(fix.smem_len / ((size_t)fix.line_length * var.yres));
		if (const char *test = getenv("DEADUI_FB_PAGES"); test != nullptr && atoi(test) > 0)
			total = std::min(total, (uint32_t)atoi(test));
		DS_LOG("panel: fb0 %u x %u (virtual %u x %u), %u bytes a line, %u bytes, images at %u bytes: %u pages of %u x %u, %u rows apart, %u as the menu counts them",
				var.xres, var.yres, var.xres_virtual, var.yres_virtual, fix.line_length, fix.smem_len, (uint32_t)align, held, mode.xres, mode.yres,
				pageRows, total);
		if (total >= 5)
		{
			const uint32_t first = std::max(2u, total - 5);
			firstRow = (first * var.yres + rowAlign - 1) / rowAlign * rowAlign;
			const uint32_t after = rows >= firstRow + mode.yres ? (rows - firstRow - mode.yres) / pageRows + 1 : 0;
			pages = std::min({ MaxPages, total - first, after });
		}
		else
		{
			firstRow = 0;
			pages = std::min({ MaxPages, total, held });
			borrow = true;
		}
	}
	else if (deadstation::device::h700())
		held = fix.line_length != 0 && mode.yres != 0 ? (uint32_t)(fix.smem_len / ((size_t)fix.line_length * mode.yres)) : 0;
	const uint32_t rowsUsed = pages >= 3 ? rowOf(pages - 1) + mode.yres : 0;
	// the last page's image to its end as the driver sizes it (rounded up to its alignment: 2048 bytes past an RG SP's last row)
	const vk::DeviceSize size = pages >= 3 ? std::max((vk::DeviceSize)fix.line_length * rowsUsed,
			(vk::DeviceSize)fix.line_length * rowOf(pages - 1) + imageBytes) : 0;
	if (fix.line_length % 4 != 0 || imageWidth < mode.xres || pages < 3 || size > fix.smem_len || mode.yres_virtual < rowsUsed)
	{
		char text[160];
		if (deadstation::device::h700())
			snprintf(text, sizeof(text), "fb0 has too few pages: %u of %u x %u (%u bytes, %u a line), 3 needed", held, mode.xres, mode.yres,
					fix.smem_len, fix.line_length);
		else
			snprintf(text, sizeof(text), "fb0 has too few pages");
		error = text;
		restoreMode();
		return false;
	}

	FbDmabuf dmabuf{};
	if (ioctl(fd, FBIOGET_DMABUF, &dmabuf) != 0)
	{
		error = std::string("fb0: no dma-buf (") + strerror(errno) + ")";
		restoreMode();
		return false;
	}
	vk::MemoryFdPropertiesKHR fdProperties = device.getMemoryFdPropertiesKHR(vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT, (int)dmabuf.fd);
	if (fdProperties.memoryTypeBits == 0)
	{
		::close((int)dmabuf.fd);
		error = "fb0's dma-buf: no memory type";
		restoreMode();
		return false;
	}
	const uint32_t type = __builtin_ctz(fdProperties.memoryTypeBits);
	vk::ImportMemoryFdInfoKHR import(vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT, (int)dmabuf.fd);	// the memory's once imported
	memory = device.allocateMemoryUnique(vk::MemoryAllocateInfo(size, type, &import));
	for (uint32_t i = 0; i < pages; i++)
	{
		images.push_back(device.createImageUnique(imageCreateInfo));
		const vk::SubresourceLayout layout = device.getImageSubresourceLayout(*images.back(), vk::ImageSubresource(vk::ImageAspectFlagBits::eColor, 0, 0));
		const vk::MemoryRequirements req = device.getImageMemoryRequirements(*images.back());
		const vk::DeviceSize offset = (vk::DeviceSize)fix.line_length * rowOf(i);
		if (layout.rowPitch != fix.line_length || layout.offset != 0 || !(req.memoryTypeBits & (1u << type))
				|| offset % req.alignment != 0 || offset + req.size > size)
		{
			char text[200];
			snprintf(text, sizeof(text), "fb0's pages cannot be images: page %u at %llu bytes (%llu aligned), %llu a row (fb0's %u), %llu bytes of %llu",
					i, (unsigned long long)offset, (unsigned long long)req.alignment, (unsigned long long)layout.rowPitch, fix.line_length,
					(unsigned long long)(offset + req.size), (unsigned long long)size);
			error = text;
			images.clear();
			memory.reset();
			restoreMode();
			return false;
		}
		device.bindImageMemory(*images.back(), *memory, offset);
		views.push_back(device.createImageViewUnique(vk::ImageViewCreateInfo(vk::ImageViewCreateFlags(), *images.back(), vk::ImageViewType::e2D,
				format(), vk::ComponentMapping(), vk::ImageSubresourceRange(vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1))));
	}
	DS_LOG("panel %d x %d on %d x %d, %.2f Hz, fb0 rows %d to %d, %u pages%s", mode.xres, mode.yres, var.xres, var.yres, refresh,
			firstRow, rowsUsed - 1, pages, borrow ? ", the pictures in two of them" : "");
	// NextUI's mode and picture until the first frame
	if (sizeDiffers())
	{
		fb_var_screeninfo v = var;
		ioctl(fd, FBIOPUT_VSCREENINFO, &v);
		v = var;
		ioctl(fd, FBIOPAN_DISPLAY, &v);
		modeAtFrame = true;
	}
	stopping = false;
	pictures = pictureMode = false;
	shownPage = -1;
	queuedCount = shownCount = 0;
	thread = std::thread([this] { showLoop(); });
	return true;
}

// The Brick's panel refreshes at about 60.23 Hz, an NTSC PlayStation at about 59.82 Hz. While a module runs, the DSI
// controller's frame is 789 lines instead of 784: about 59.85 Hz, close to the console, and what the emulator runs its
// games at. The display driver offers no way to it (DISP_LCD_SET_FPS fails). Deadstation's launch.sh restores it, should a
// module crash. Sound doesn't care: it's mixed for the speaker, not by frames (PSXRecomp patch 0033).
static constexpr uintptr_t DsiBase = 0x06504000;	// DSI0 (the display node's reg)
static constexpr uint32_t DsiFrameReg = 0x1c;		// lines a frame << 16 | lines shown
static constexpr uint32_t BrickFrame = (784u << 16) | 768u;
static constexpr uint32_t GameFrame = (789u << 16) | 768u;

// An H700's LCD controller (TCON_LCD0) times the panel in dots of the pixel clock. While a module runs the dots a line
// are as close to the game's rate as a quarter of the front porch and 1% of the line allow. Lines a frame are left alone:
// some panels show no picture with fewer (an RG SP went dark).
static constexpr uintptr_t TconBase = 0x06511000;
static constexpr uint32_t TconLineReg = 0x4c;		// (dots a line - 1) << 16 | back porch and sync - 1
static constexpr uint32_t TconFrameReg = 0x50;		// lines a frame x 2 << 16 | back porch and sync - 1
static constexpr uint32_t TconTotal = 0x1fffu << 16;

static volatile uint32_t *mapRegs(uintptr_t base, int& memFd, void *& map)
{
	memFd = open("/dev/mem", O_RDWR | O_SYNC);
	if (memFd < 0)
		return nullptr;
	map = mmap(nullptr, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, memFd, base);
	if (map == MAP_FAILED)
	{
		::close(memFd);
		return nullptr;
	}
	return (volatile uint32_t *)map;
}

static void unmapRegs(int memFd, void *map)
{
	munmap(map, 0x1000);
	::close(memFd);
}

// fb0's dots a line and lines a frame, its timing's own
static uint32_t fbDots(const fb_var_screeninfo& v) { return v.xres + v.left_margin + v.right_margin + v.hsync_len; }
static uint32_t fbLines(const fb_var_screeninfo& v) { return v.yres + v.upper_margin + v.lower_margin + v.vsync_len; }
// how far from fb0's dots a line matchH700Rate goes
static int dotsRange(const fb_var_screeninfo& v) { return std::min((int)v.right_margin / 4, (int)fbDots(v) / 100); }

bool Panel::matchRate(double fps)
{
	return deadstation::device::brick() ? matchBrickRate() : matchH700Rate(fps);
}

bool Panel::matchBrickRate()
{
	int memFd;
	void *map;
	volatile uint32_t *regs = mapRegs(DsiBase, memFd, map);
	if (regs == nullptr)
	{
		DS_LOG("panel: the DSI's timing can't be reached: %s", strerror(errno));
		return false;
	}
	volatile uint32_t *frame = regs + DsiFrameReg / 4;
	const uint32_t found = *frame;
	// the Brick's own timing, or what a run that was killed left (Deadcast's is 788 lines)
	const bool brick = (found & 0xffff) == 768 && (found >> 16) >= 784 && (found >> 16) <= 790;
	if (brick)
	{
		*frame = GameFrame;
		rateChanged = true;
		refresh *= 784.f / 789.f;
		DS_LOG("panel: 789 lines a frame (was %u): about %.3f Hz", found >> 16, refresh);
	}
	else
		DS_LOG("panel: the DSI's frame is %08x, not the Brick's: left as it is", found);
	unmapRegs(memFd, map);
	return brick;
}

bool Panel::matchH700Rate(double fps)
{
	// fb0's timing is the panel's own, but not always its pixel clock: the clock from the rate measured, by pans to the page
	// on the screen, each waiting for a vblank (FBIO_WAITFORVSYNC returns at once here)
	const uint32_t dots = fbDots(var), lines = fbLines(var);
	double measured = 0.0;
	{
		fb_var_screeninfo v {};
		constexpr int Frames = 24;
		bool ok = ioctl(fd, FBIOGET_VSCREENINFO, &v) == 0 && ioctl(fd, FBIOPAN_DISPLAY, &v) == 0;
		const auto start = std::chrono::steady_clock::now();
		for (int i = 0; ok && i < Frames; i++)
			ok = ioctl(fd, FBIOPAN_DISPLAY, &v) == 0;
		const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
		if (ok && seconds > 0)
			measured = Frames / seconds;
	}
	if (measured < 30.0 || measured > 120.0)
	{
		DS_LOG("panel: its rate not measured (%.2f Hz): left as it is", measured);
		return false;
	}
	int memFd;
	void *map;
	volatile uint32_t *regs = mapRegs(TconBase, memFd, map);
	if (regs == nullptr)
	{
		DS_LOG("panel: the LCD controller's timing can't be reached: %s", strerror(errno));
		return false;
	}
	// the rate measured is the panel's at the timing it has now: fb0's, or a run's left unrestored
	refresh = (float)measured;
	const uint32_t lineFound = regs[TconLineReg / 4], frameFound = regs[TconFrameReg / 4];
	const uint32_t nowDots = ((lineFound >> 16) & 0x1fff) + 1, nowLines = ((frameFound >> 16) & 0x1fff) / 2;
	const double clock = measured * nowDots * nowLines;
	uint32_t bestDots = dots;
	double bestOff = std::abs(clock / ((double)dots * lines) - fps);
	const int range = dotsRange(var);
	for (int d = -range; d <= range; d++)
	{
		const double off = std::abs(clock / ((double)(dots + d) * lines) - fps);
		if (off < bestOff - 1e-6 || (off < bestOff + 1e-6 && std::abs(d) < std::abs((int)bestDots - (int)dots)))
		{
			bestOff = off;
			bestDots = dots + d;
		}
	}
	const uint32_t lineOwn = (lineFound & ~TconTotal) | ((dots - 1) << 16);
	const uint32_t lineSet = (lineFound & ~TconTotal) | ((bestDots - 1) << 16);
	bool ok = true;
	if (nowLines != lines || (nowDots != dots && std::abs((int)nowDots - (int)dots) > range))
	{
		DS_LOG("panel: the LCD controller's timing (%08x %08x) is not fb0's %u x %u dots: the panel's rate left as it is",
				lineFound, frameFound, dots, lines);
		ok = false;
	}
	else if (bestOff > 0.05)
	{
		// (fb0's own dots again, should a run have left others)
		if (lineFound != lineOwn)
			regs[TconLineReg / 4] = lineOwn;
		refresh = (float)(clock / ((double)dots * lines));
		DS_LOG("panel: %u x %u dots, %.3f Hz, left as it is: the game's %.3f Hz is out of reach", dots, lines, refresh, fps);
		ok = false;
	}
	else if (lineFound != lineSet)
		regs[TconLineReg / 4] = lineSet;
	unmapRegs(memFd, map);
	if (!ok)
		return false;
	// fb0's own timing back at the end: from what a run left unrestored too
	if (lineSet != lineOwn)
		rateRegs.push_back({ TconLineReg, lineOwn, lineSet });
	refresh = (float)(clock / ((double)bestDots * lines));
	DS_LOG("panel: %u x %u dots a frame (fb0's %u x %u, %.3f Hz measured, %.0f kHz): %.4f Hz, the game's %.4f Hz",
			bestDots, lines, dots, lines, measured, clock / 1000.0, (double)refresh, fps);
	return true;
}

void Panel::restoreLeftRate()
{
	int memFd;
	void *map;
	if (deadstation::device::brick())
	{
		volatile uint32_t *regs = mapRegs(DsiBase, memFd, map);
		if (regs == nullptr)
		{
			DS_LOG("panel: the DSI's timing can't be restored: %s", strerror(errno));
			return;
		}
		if (regs[DsiFrameReg / 4] == GameFrame)
			regs[DsiFrameReg / 4] = BrickFrame;
		unmapRegs(memFd, map);
		return;
	}
	// an H700: fb0's dots a line again, where the LCD controller's are others within what matchH700Rate sets
	const int fb = open("/dev/fb0", O_RDONLY | O_CLOEXEC);
	fb_var_screeninfo v {};
	const bool read = fb >= 0 && ioctl(fb, FBIOGET_VSCREENINFO, &v) == 0;
	if (fb >= 0)
		::close(fb);
	volatile uint32_t *regs = read ? mapRegs(TconBase, memFd, map) : nullptr;
	if (regs == nullptr)
	{
		DS_LOG("panel: the LCD controller's timing can't be restored: %s", strerror(errno));
		return;
	}
	const uint32_t line = regs[TconLineReg / 4], frame = regs[TconFrameReg / 4];
	const uint32_t nowDots = ((line >> 16) & 0x1fff) + 1, nowLines = ((frame >> 16) & 0x1fff) / 2, dots = fbDots(v);
	if (nowLines == fbLines(v) && nowDots != dots && std::abs((int)nowDots - (int)dots) <= dotsRange(v))
	{
		regs[TconLineReg / 4] = (line & ~TconTotal) | ((dots - 1) << 16);
		DS_LOG("panel: %u dots a line again (left at %u)", dots, nowDots);
	}
	unmapRegs(memFd, map);
}

void Panel::restoreRate()
{
	if (rateChanged)
		restoreLeftRate();
	rateChanged = false;
	if (rateRegs.empty())
		return;
	int memFd;
	void *map;
	if (volatile uint32_t *regs = mapRegs(TconBase, memFd, map))
	{
		for (const RateReg& reg : rateRegs)
			if (regs[reg.offset / 4] == reg.set)
				regs[reg.offset / 4] = reg.found;
		unmapRegs(memFd, map);
	}
	rateRegs.clear();
}

void Panel::term()
{
	if (thread.joinable())
	{
		{
			std::lock_guard<std::mutex> lock(mutex);
			stopping = true;
		}
		changed.notify_all();
		thread.join();
	}
	restoreRate();
	views.clear();
	images.clear();
	if (fd >= 0)
	{
		restoreMode();		// NextUI's mode and page again
		if (mapped != nullptr)
			munmap(mapped, mappedSize);
		mapped = nullptr;
		::close(fd);
		fd = -1;
	}
	memory.reset();
}

void Panel::waitWritable(uint32_t)
{
	std::unique_lock<std::mutex> lock(mutex);
	changed.wait(lock, [this] { return queuedCount - shownCount < 2; });
}

void Panel::waitDrawn(uint32_t page)
{
	std::unique_lock<std::mutex> lock(mutex);
	changed.wait(lock, [this, page] { return drawnFor[page] == queuedFor[page]; });
}

void Panel::queue(uint32_t page, vk::Fence fence)
{
	{
		std::lock_guard<std::mutex> lock(mutex);
		frames.push_back({ page, fence });
		queuedCount++;
		queuedFor[page]++;
	}
	changed.notify_all();
}

void Panel::drain()
{
	std::unique_lock<std::mutex> lock(mutex);
	changed.wait(lock, [this] { return shownCount == queuedCount; });
}

void Panel::showLoop()
{
	pthread_setname_np(pthread_self(), "ds-panel");
	std::unique_lock<std::mutex> lock(mutex);
	while (true)
	{
		changed.wait(lock, [this] { return stopping || !frames.empty(); });
		if (frames.empty())
			break;
		Frame frame = frames.front();
		lock.unlock();
		const auto from = std::chrono::steady_clock::now();
		vk::Result res = device.waitForFences(frame.fence, true, UINT64_MAX);
		if (res != vk::Result::eSuccess)
			DS_LOG("panel: waitForFences failed %d", (int)res);
		{
			std::lock_guard<std::mutex> drawn(mutex);
			drawnFor[frame.page]++;
		}
		changed.notify_all();
		const auto fenced = std::chrono::steady_clock::now();
		// (tests: a frame much brighter or darker than the last, as the panel will show it, wherever that came from: a flash, if it's for a frame)
		static const bool watching = getenv("DEADSTATION_PERF") != nullptr;
		if (watching && mapped != nullptr)
		{
			static float lastLight = -1.f;
			uint32_t sum = 0;
			const uint32_t pageRow = rowOf(frame.page);
			for (uint32_t row = 1; row < 9; row++)
				for (uint32_t column = 1; column < 9; column++)
				{
					const uint8_t *px = mapped + (size_t)lineLength * (pageRow + mode.yres * row / 9) + (size_t)(mode.xres * column / 9) * 4;
					sum += ((uint32_t)px[0] + px[1] + px[2]) * (px[3] == 255 ? 1u : 0u);
				}
			const float light = (float)sum / (64.f * 3.f);
			if (lastLight >= 0.f && std::fabs(light - lastLight) > std::max(10.f, lastLight * 0.3f))
			{
				timespec up {};
				clock_gettime(CLOCK_BOOTTIME, &up);
				DS_LOG("panel: light %.0f to %.0f at uptime %.3f, page %u", lastLight, light, (double)up.tv_sec + up.tv_nsec * 1e-9, frame.page);
			}
			lastLight = light;
		}
		drawCorners(frame.page);
		if (modeAtFrame.exchange(false))
			frameMode(frame.page);
		pan(frame.page);
		const auto panned = std::chrono::steady_clock::now();
		const double fenceMs = std::chrono::duration<double>(fenced - from).count() * 1000.0, flipMs = std::chrono::duration<double>(panned - fenced).count() * 1000.0;
		if (fenceMs > 50.0 || flipMs > 50.0)
			DS_LOG("panel: a slow frame: waiting for the GPU %.0f ms, the flip %.0f ms", fenceMs, flipMs);
		shownPage = (int)frame.page;
		lock.lock();
		frames.pop_front();
		shownCount++;
		changed.notify_all();
	}
}

void Panel::setCorners(std::vector<Corner> corners)
{
	if (mapped == nullptr && !corners.empty())
		DS_LOG("panel: fb0 is not mapped: no counter or messages on the screen");
	std::vector<uint32_t> pixels;
	std::vector<CornerRun> runs;
	for (const Corner& corner : corners)
	{
		const int top = (int)mode.yres - corner.bottom - corner.height;
		if (top < 0 || corner.width > (int)mode.xres)
			continue;
		for (int y = 0; y < corner.height; y++)
		{
			const uint32_t *row = &corner.pixels[(size_t)y * corner.width];
			for (int x = 0; x < corner.width; )
			{
				if ((row[x] & 0xffffff) == Corner::Box)
				{
					x++;
					continue;
				}
				int end = x;
				while (end < corner.width && (row[end] & 0xffffff) != Corner::Box)
					end++;
				runs.push_back({ (size_t)lineLength * (top + y) + (size_t)x * 4, (uint32_t)pixels.size(), (uint32_t)(end - x) });
				pixels.insert(pixels.end(), row + x, row + end);
				x = end;
			}
		}
	}
	std::lock_guard<std::mutex> lock(cornersMutex);
	cornerPixels = std::move(pixels);
	cornerRuns = std::move(runs);
}

uint64_t Panel::framesShown()
{
	std::lock_guard<std::mutex> lock(mutex);
	return shownCount;
}

// the frame's fence has signalled and nothing shows this page yet
void Panel::drawCorners(uint32_t page)
{
	std::lock_guard<std::mutex> lock(cornersMutex);
	if (mapped == nullptr)
		return;
	uint8_t *start = mapped + (size_t)lineLength * rowOf(page);
	for (const CornerRun& run : cornerRuns)
		memcpy(start + run.offset, &cornerPixels[run.source], (size_t)run.count * 4);
}

bool Panel::readShown(std::vector<uint8_t>& rgb, int& width, int& height)
{
	const int page = shownPage;
	if (fd < 0 || page < 0)
		return false;
	// the PlayStation's picture: the page less any black around it
	const vk::Rect2D shown = picture();
	width = (int)shown.extent.width;
	height = (int)shown.extent.height;
	std::vector<uint8_t> row(lineLength);
	rgb.resize((size_t)width * height * 3);
	// (the display blends by each pixel's alpha, over black: what's not opaque here isn't what's on the panel, whatever these colours say)
	size_t notOpaque = 0;
	for (int y = 0; y < height; y++)
	{
		const off_t offset = (off_t)lineLength * (rowOf(page) + shown.offset.y + y) + (off_t)shown.offset.x * 4;
		if (mapped != nullptr)
			memcpy(row.data(), mapped + offset, (size_t)width * 4);
		else if (pread(fd, row.data(), (size_t)width * 4, offset) != (ssize_t)width * 4)
			return false;
		uint8_t *out = &rgb[(size_t)y * width * 3];
		for (int x = 0; x < width; x++)
		{
			out[x * 3] = row[x * 4 + 2];
			out[x * 3 + 1] = row[x * 4 + 1];
			out[x * 3 + 2] = row[x * 4];
			notOpaque += row[x * 4 + 3] != 255;
		}
	}
	DS_LOG("panel: a picture of the page shown: %.2f%% of it not opaque", 100.0 * (double)notOpaque / ((double)width * height));
	return true;
}

bool Panel::beginPictures(int& width, int& height)
{
	if (fd < 0 || nativeLine < var.xres * 4)
	{
		DS_LOG("panel: no pictures: fb0 %s, %u bytes a line for %u dots", fd < 0 ? "closed" : "open", nativeLine, var.xres);
		return false;
	}
	drain();
	if (borrow)
	{
		// an H700 whose fb0 holds too few pages: two frame pages other than the one on the screen, from the last while there
		// is none yet (the first frames go to the first), in Deadstation's mode
		const int shown = shownPage;
		uint32_t n = 0;
		for (int p = (int)pages - 1; p >= 0 && n < 2; p--)
			if (p != shown)
				pictureRows[n++] = rowOf((uint32_t)p);
		picturePage = 0;
		pictures = true;
		pictureMode = false;
		// fb0 still in NextUI's mode (no frame yet): Deadstation's with the first picture
		pictureNeedsMode = modeAtFrame.exchange(false) && sizeDiffers();
		width = mode.xres;
		height = mode.yres;
		return true;
	}
	uint32_t row = 0;		// an H700: NextUI's two pages, before ours
	if (deadstation::device::brick())
	{
		// past our pages, and past the one NextUI showed last (shown again at the end)
		const uint64_t ours = (uint64_t)lineLength * (rowOf(pages - 1) + mode.yres);
		row = (uint32_t)((ours + nativeLine - 1) / nativeLine);
		if (row < var.yoffset + var.yres && row + 2 * var.yres > var.yoffset)
			row = var.yoffset + var.yres;
		if (row + 2 * var.yres > var.yres_virtual)
		{
			// at the panel's own size ours reach too far: before them then, off NextUI's page (NextUI is not
			// running while a game is; its page is put back at the end)
			const uint32_t before = (uint32_t)((uint64_t)lineLength * firstRow / nativeLine);
			row = var.yoffset >= 2 * var.yres ? 0 : var.yoffset + var.yres;
			if (row + 2 * var.yres > before)
			{
				DS_LOG("panel: no room in fb0 for pictures");
				return false;
			}
		}
	}
	else if (row + 2 * var.yres > firstRow)
	{
		DS_LOG("panel: no room in fb0 for pictures");
		return false;
	}
	pictureRows[0] = row;
	pictureRows[1] = row + var.yres;
	picturePage = 0;
	pictures = true;
	// still in NextUI's mode if no frame came after the last ones
	pictureMode = modeAtFrame.exchange(false);
	width = var.xres;
	height = var.yres;
	return true;
}

void Panel::showPicture(const uint32_t *bgra)
{
	if (!pictures)
		return;
	// in NextUI's mode, or Deadstation's in borrowed frame pages
	const fb_var_screeninfo& in = borrow ? mode : var;
	const uint32_t line = borrow ? lineLength : nativeLine;
	const uint32_t row = pictureRows[picturePage];
	const size_t rowBytes = (size_t)in.xres * 4;
	if (mapped != nullptr)
	{
		for (uint32_t y = 0; y < in.yres; y++)
			memcpy(mapped + (size_t)line * (row + y), bgra + (size_t)y * in.xres, rowBytes);
		// all of it in memory before the display is pointed at it
		__asm__ volatile("dsb st" ::: "memory");
	}
	else
	{
		for (uint32_t y = 0; y < in.yres; y++)
			if (pwrite(fd, bgra + (size_t)y * in.xres, rowBytes, (off_t)line * (row + y)) != (ssize_t)rowBytes)
			{
				DS_LOG("panel: picture not written: %s", strerror(errno));
				break;
			}
	}
	fb_var_screeninfo v = in;
	v.xoffset = 0;
	v.yoffset = row;
	if (borrow)
	{
		// Deadstation's mode, at this page, if fb0 is still in NextUI's
		if (pictureNeedsMode && ioctl(fd, FBIOPUT_VSCREENINFO, &v) != 0)
			DS_LOG("panel: fb0 not in Deadstation's mode for pictures: %s", strerror(errno));
		pictureNeedsMode = false;
		v = in;
		v.xoffset = 0;
		v.yoffset = row;
		ioctl(fd, FBIOPAN_DISPLAY, &v);
		picturePage ^= 1;
		return;
	}
	// the first: NextUI's mode, already at this page
	if (!pictureMode && sizeDiffers() && ioctl(fd, FBIOPUT_VSCREENINFO, &v) != 0)
		DS_LOG("panel: fb0 not in its own mode for pictures: %s", strerror(errno));
	pictureMode = true;
	v = var;
	v.xoffset = 0;
	v.yoffset = row;
	ioctl(fd, FBIOPAN_DISPLAY, &v);
	picturePage ^= 1;
}

void Panel::endPictures(After after)
{
	if (!pictures)
		return;
	pictures = false;
	if (borrow)
	{
		if (after == After::Stay)
			return;		// the last picture stays up, through the end (restoreMode)
		// no picture shown: still NextUI's mode, Deadstation's with the next frame
		if (pictureNeedsMode)
			modeAtFrame = true;
		pictureNeedsMode = false;
		// the last frame again, in the page the pictures left alone; else the next frame pans to its own
		const int page = shownPage;
		if (after == After::LastFrame && page >= 0)
			pan(page);
		return;
	}
	if (after == After::Stay || !pictureMode)
		return;
	pictureMode = false;
	const int page = shownPage;
	if (after == After::NextFrame || page < 0)
	{
		// the pictures stay up until the next frame (the first, if none yet)
		modeAtFrame = true;
		return;
	}
	frameMode(page);
	pan(page);
}

// Deadstation's mode (from NextUI's), at page
void Panel::frameMode(uint32_t page)
{
	fb_var_screeninfo v = mode;
	v.xoffset = 0;
	v.yoffset = rowOf(page);
	fb_fix_screeninfo fix{};
	if (sizeDiffers()
			&& (ioctl(fd, FBIOPUT_VSCREENINFO, &v) != 0 || ioctl(fd, FBIOGET_FSCREENINFO, &fix) != 0 || fix.line_length != lineLength))
		DS_LOG("panel: fb0 not in Deadstation's mode");
}

void Panel::restoreMode()
{
	// NextUI's mode and page again, what the screen shows kept up until NextUI draws: one rule for every end, Deadstation's and
	// a module's (and launch.sh's after a killed run, as far as a shell can: it only pans). A page within NextUI's two stays on
	// the screen (Deadstation's menu, Quit chosen, where it is drawn in them); one past them, a frame or a picture in pages of
	// ours, is copied into NextUI's page as found, or into its other where the one found overlaps the screen's rows (an RG SP's
	// pages are 512 rows apart, NextUI's 480), and shown there. Where the screen's mode is not NextUI's size and lines (the
	// Brick's smaller one), NextUI's page as found, untouched. Asked before NextUI's mode goes back, which pans to its page.
	const uint32_t rows = var.yres;
	const uint32_t nextUiRows = std::min(2 * rows, var.yres_virtual);
	uint32_t row = var.yoffset;
	fb_var_screeninfo now{};
	fb_fix_screeninfo nowFix{};
	if (ioctl(fd, FBIOGET_VSCREENINFO, &now) == 0 && ioctl(fd, FBIOGET_FSCREENINFO, &nowFix) == 0 && now.xres == var.xres
			&& now.yres == rows && nowFix.line_length == nativeLine)
	{
		if (now.yoffset + rows <= nextUiRows)
			row = now.yoffset;
		else if (mapped != nullptr)
		{
			const size_t shown = (size_t)nativeLine * now.yoffset, bytes = (size_t)nativeLine * rows;
			const auto overlaps = [&](uint32_t at) {
				return (size_t)nativeLine * at < shown + bytes && shown < (size_t)nativeLine * at + bytes;
			};
			if (overlaps(row) && nextUiRows >= 2 * rows)
				row = row == 0 ? rows : 0;
			if (!overlaps(row) && shown + bytes <= mappedSize)
			{
				memcpy(mapped + (size_t)nativeLine * row, mapped + shown, bytes);
				__asm__ volatile("dsb st" ::: "memory");
			}
			else
				row = var.yoffset;
		}
	}
	fb_var_screeninfo v = var;
	v.yoffset = row;
	if (sizeDiffers() || mode.yres_virtual != var.yres_virtual)
	{
		fb_var_screeninfo m = v;
		ioctl(fd, FBIOPUT_VSCREENINFO, &m);
		mode = var;
	}
	ioctl(fd, FBIOPAN_DISPLAY, &v);
}

vk::Rect2D Panel::picture() const
{
	// the widest 4:3 the page holds, centred
	uint32_t width = mode.xres, height = mode.yres;
	if (width * 3 > height * 4)
		width = height * 4 / 3;
	else if (width * 3 < height * 4)
		height = width * 3 / 4;
	return vk::Rect2D({ (int32_t)(mode.xres - width) / 2, (int32_t)(mode.yres - height) / 2 }, { width, height });
}

void Panel::pan(uint32_t page)
{
	fb_var_screeninfo v = mode;
	v.xoffset = 0;
	v.yoffset = rowOf(page);
	if (ioctl(fd, FBIOPAN_DISPLAY, &v) != 0)
	{
		static bool told;
		if (!told)
			DS_LOG("panel: FBIOPAN_DISPLAY failed: %s", strerror(errno));
		told = true;
	}
}
