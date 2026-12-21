// ftpd is a server implementation based on the following:
// - RFC  959 (https://tools.ietf.org/html/rfc959)
// - RFC 3659 (https://tools.ietf.org/html/rfc3659)
// - suggested implementation details from https://cr.yp.to/ftp/filesystem.html
// - Deflate transmission mode for FTP
//   (https://tools.ietf.org/html/draft-preston-ftpext-deflate-04)
//
// Copyright (C) 2024 Michael Theall
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

#include "platform.h"

#include "log.h"

#include <dswifi9.h>
#include <fat.h>

#include <pthread.h>
#include <netinet/in.h>

#include <cstring>

#ifndef CLASSIC
#error "NDS must be built in classic mode"
#endif

PrintConsole g_statusConsole;
PrintConsole g_logConsole;
PrintConsole g_sessionConsole;

namespace
{
/// \brief Host address
in_addr s_addr = {0};
/// \brief Which side of double-buffer we're on
bool s_backBuffer = false;
/// \brief Whether to power backlight
bool s_backlight = true;
}

extern "C" {
extern const char* status_string;
const char* status_string = "";
}

struct in_addr ip, gateway, mask, dns1, dns2;
bool platform::networkVisible ()
{
	int status = Wifi_AssocStatus ();
	status_string = ASSOCSTATUS_STRINGS[status];
	switch (status)
	{
	case ASSOCSTATUS_DISCONNECTED:
		s_addr.s_addr = 0;
		// Wifi_AutoConnect ();
		break;

	case ASSOCSTATUS_SEARCHING:
	case ASSOCSTATUS_ASSOCIATING:
	case ASSOCSTATUS_ACQUIRINGDHCP:
		s_addr.s_addr = 0;
		break;

	case ASSOCSTATUS_ASSOCIATED:
		if (!s_addr.s_addr)
			s_addr = Wifi_GetIPInfo (&gateway, &mask, &dns1, &dns2);
		return true;
	}

	return false;
}

bool platform::networkAddress (SockAddr &addr_)
{
	sockaddr_in addr;
	addr.sin_family = AF_INET;
	addr.sin_addr   = Wifi_GetIPInfo (&gateway, &mask, &dns1, &dns2);

	addr_ = addr;
	return true;
}

bool platform::init ()
{
	bool a = fatInitDefault ();
	(void)a;
    // if(!nandInit(true))
    {
        // printf("Nand init failed\n");
        // wait_forever();
    }
	// chdir("nand2:/");
	defaultExceptionHandler ();

	// turn off unused arm7 hardware
	powerOff (PM_SOUND_AMP);
	powerOn (PM_SOUND_MUTE);

	// turn off unused arm9 hardware
	powerOff (POWER_MATRIX | POWER_3D_CORE);

	videoSetMode (MODE_0_2D);
	videoSetModeSub (MODE_0_2D);

	vramSetBankA (VRAM_A_MAIN_BG);
	vramSetBankC (VRAM_C_SUB_BG);

	std::memset (BG_MAP_RAM (4), 0, 0x1000);
	std::memset (BG_MAP_RAM_SUB (4), 0, 0x1000);

	consoleInit (&g_statusConsole, 0, BgType_Text4bpp, BgSize_T_256x256, 4, 0, true, true);
	g_logConsole = g_statusConsole;
	consoleInit (&g_sessionConsole, 0, BgType_Text4bpp, BgSize_T_256x256, 4, 0, false, true);

	consoleSetWindow (&g_statusConsole, 0, 0, 32, 1);
	consoleSetWindow (&g_logConsole, 0, 1, 32, 23);
	consoleSetWindow (&g_sessionConsole, 0, 0, 32, 24);

	// consoleDebugInit (DebugDevice_NOCASH);
	// std::setvbuf (stderr, nullptr, _IONBF, 0);

	Wifi_InitDefault (INIT_ONLY | WIFI_ATTEMPT_DSI_MODE );
	for(int i = 0; i < 30; ++i)
		cothread_yield_irq(IRQ_VBLANK);
	Wifi_EnableWifi();
	for(int i = 0; i < 30; ++i)
		cothread_yield_irq(IRQ_VBLANK);
	Wifi_AutoConnect ();
	for(int i = 0; i < 30; ++i)
		cothread_yield_irq(IRQ_VBLANK);

	return true;
}

std::string const &platform::hostname ()
{
	static std::string const hostname_ds = "nds-ftpd";
	static std::string const hostname_dsi = "ndsi-ftpd";

	if (isDSiMode())
		return hostname_dsi;
	else
		return hostname_ds;
}

bool platform::loop ()
{
	// if (!pmMainLoop ())
		// return false;
	// Wifi_EnableWifi();

	scanKeys ();

	// check if the user wants to exit
	auto const kDown = keysDown ();
	if (kDown & KEY_START)
		return false;

	// check if the user wants to toggle the backlight
	if (kDown & KEY_SELECT)
	{
		s_backlight = !s_backlight;
		(s_backlight ? powerOn : powerOff) (POWER_LCD);
	}

	return true;
}

void platform::render ()
{
	// make consoles point to maps being drawn
	g_statusConsole.fontBgMap  = bgGetMapPtr (g_statusConsole.bgId);
	g_logConsole.fontBgMap     = g_statusConsole.fontBgMap;
	g_sessionConsole.fontBgMap = bgGetMapPtr (g_sessionConsole.bgId);

	cothread_yield_irq(IRQ_VBLANK);

	// point maps to back buffer to draw on next frame
	bgInit (0, BgType_Text4bpp, BgSize_T_256x256, 4 + s_backBuffer, 0);
	bgInitSub (0, BgType_Text4bpp, BgSize_T_256x256, 4 + s_backBuffer, 0);

	// initialize back buffer with previous contents
	dmaCopyWordsAsynch (0, bgGetMapPtr (g_statusConsole.bgId), g_statusConsole.fontBgMap, 0x800);
	dmaCopyWordsAsynch (1, bgGetMapPtr (g_sessionConsole.bgId), g_sessionConsole.fontBgMap, 0x800);
	while ((DMA_CR (0) & DMA_BUSY) || (DMA_CR (1) & DMA_BUSY))
	{
	}

	// flip buffers
	s_backBuffer = !s_backBuffer;
}

void platform::exit ()
{
	powerOn (POWER_LCD);
}

///////////////////////////////////////////////////////////////////////////
/// \brief Platform thread pimpl
class platform::Thread::privateData_t
{
public:
	privateData_t ()
	{
	}

	/// \brief Parameterized constructor
	/// \param func_ Thread entry point
	privateData_t (std::function<void ()> &&func_) : thread (-1), func (std::move (func_))
	{
		pthread_create(&thread, NULL, (void* (*)(void *))(uintptr_t)&privateData_t::threadFunc, this);
	}

	/// \brief Underlying thread entry point
	/// \param arg_ Thread pimpl object
	static void threadFunc (void *const arg_)
	{
		// call passed-in entry point
		auto const t = static_cast<privateData_t *> (arg_);
		t->func ();
	}

	/// \brief Underlying thread
	pthread_t thread = -1;
	/// \brief Thread entry point
	std::function<void ()> func;
};

///////////////////////////////////////////////////////////////////////////
platform::Thread::~Thread () = default;

platform::Thread::Thread () : m_d (new privateData_t ())
{
}

platform::Thread::Thread (std::function<void ()> &&func_)
    : m_d (new privateData_t (std::move (func_)))
{
}

platform::Thread::Thread (Thread &&that_) : m_d (new privateData_t ())
{
	std::swap (m_d, that_.m_d);
}

platform::Thread &platform::Thread::operator= (Thread &&that_)
{
	std::swap (m_d, that_.m_d);
	return *this;
}

void platform::Thread::join ()
{
	pthread_join(m_d->thread, NULL);
}

void platform::Thread::sleep (std::chrono::milliseconds const timeout_)
{
	usleep(timeout_.count() * 1000);
}

///////////////////////////////////////////////////////////////////////////

/// \brief Platform mutex pimpl
class platform::Mutex::privateData_t
{
public:
	/// \brief Underlying mutex
	pthread_mutex_t mutex;
};

///////////////////////////////////////////////////////////////////////////
platform::Mutex::~Mutex () = default;

platform::Mutex::Mutex () : m_d (new privateData_t ())
{
	pthread_mutex_init(&m_d->mutex, NULL);
}

void platform::Mutex::lock ()
{
	pthread_mutex_lock(&m_d->mutex);
}

void platform::Mutex::unlock ()
{
	pthread_mutex_unlock(&m_d->mutex);
}
