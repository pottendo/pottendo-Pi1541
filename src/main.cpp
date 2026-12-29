// Pi1541 - A Commodore 1541 disk drive emulator
// Copyright(C) 2018 Stephen White
//
// This file is part of Pi1541.
// 
// Pi1541 is free software : you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
// 
// Pi1541 is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
// 
// You should have received a copy of the GNU General Public License
// along with Pi1541. If not, see <http://www.gnu.org/licenses/>.

#include <string.h>
#include <strings.h>
#include "defs.h"
#if defined(__CIRCLE__) 
#include "circle-kernel.h"
#elif defined(__PICO2__)
// XXX PICO specific includes here
#include "pico2.h"
#elif defined(ESP32)
// XXX ESP32 specifics
#include "esp32.h"
#else
#include "Timer.h"
#include "SpinLock.h"
#endif
#include "ROMs.h"
#include "stb_image.h"
extern "C"
{
#if defined(__CIRCLE__)
#include "circle-types.h"
#elif defined(__PICO2__)
// XXX some pico2 specifics here
#include "pico/stdlib.h"
#elif defined(ESP32)
#else
#include "rpi-aux.h"
#include "rpi-i2c.h"
#include "rpi-gpio.h"
#include "startup.h"
#include "cache.h"
#include "rpi-mailbox-interface.h"
#include "interrupt.h"
#include <uspi.h>
#include "sample.h"
#endif

#include "rpi-mailbox.h"
}
#include "InputMappings.h"
#include "Options.h"
#include "iec_commands.h"
#include "diskio.h"
#include "Pi1541.h"
#include "FileBrowser.h"
#if defined(PI1581SUPPORT)
#include "Pi1581.h"
#include "Pi1571.h"
#endif
#if defined(CMDHD_SUPPORT)
EXIT_TYPE EmulateCMDHD(FileBrowser* fileBrowser);
#define PI1541BUILD 1
#include "picmdhd.h"
#include <time.h>
#endif
#include "ScreenLCD.h"
#include "ScreenHeadless.h"

#include "logo.h"
#include "ssd_logo.h"
#include "version.h"
#include "cmdui.h"

static unsigned ctb, cta;

unsigned versionMajor = 3;
unsigned versionMinor = 1;
#if defined (__CIRCLE__)
#define CV "c"
#else
#define CV
#endif
// When the emulated CPU starts we execute the first million odd cycles in non-real-time (ie as fast as possible so the emulated 1541 becomes responsive to CBM-Browser asap)
// During these cycles the CPU is executing the ROM self test routines (these do not need to be cycle accurate)
// ***1581*** Skip to AFCA (how many cycles is this?)
const int FAST_BOOT_CYCLES = 1003061;

#define COLOUR_BLACK RGBA(0, 0, 0, 0xff)
#define COLOUR_WHITE RGBA(0xff, 0xff, 0xff, 0xff)
#define COLOUR_RED RGBA(0xff, 0, 0, 0xff)
#define COLOUR_GREEN RGBA(0, 0xff, 0, 0xff)
#define COLOUR_CYAN RGBA(0, 0xff, 0xff, 0xff)
#define COLOUR_MAGENTA RGBA(0xff, 0, 0xff, 0xff)
#define COLOUR_YELLOW RGBA(0xff, 0xff, 0x00, 0xff)

// Hash Jiffy: 0x533845a9, 1541-II: 0x9eef0d97, 1541: 0x64a2ddd6
// To exit a mounted disk image we need to watch(snoop) what the emulated CPU is doing when it executes code at some critical ROM addresses.
#define SNOOP_CD_CBM 0xEA2D
#define SNOOP_CD_CBM1581 0xAEB7
#define SNOOP_CD_CBM1581_JIFFY 0xE281
#define SNOOP_CD_JIFFY_BOTH 0xFC07
#define SNOOP_CD_JIFFY_BOTH_V6_00 0xFC12
#define SNOOP_CD_JIFFY_DRIVEONLY 0xEA16

volatile EmulatingMode emulating;
void DisplayMessage(int x, int y, bool LCD, const char* message, u32 textColour, u32 backgroundColour);

typedef void(*func_ptr)();

const long int tempBufferSize = 1024;
char tempBuffer[tempBufferSize];
ROMs roms;

const long int CBMFont_size = 4096;
unsigned char CBMFontData[4096];
unsigned char* CBMFont = 0;

#define LCD_LOGO_MAX_SIZE 1024
u8 LcdLogoFile[LCD_LOGO_MAX_SIZE];

u8 s_u8Memory[0xc000];

int numberOfUSBMassStorageDevices = 0;
DiskCaddy diskCaddy;
Pi1541 pi1541;
Options options;
#if defined(PI1581SUPPORT)
Pi1581 pi1581;
#endif
#if defined(CMDHD_SUPPORT)
extern PiCMDHD piCMDHD;
// Filename the CMD HD boot ROM was loaded from, shown by the browser next to
// the device number. The ROM itself lives in PiCMDHD.
char cmdhdRomName[256] = { 0 };

void setPiCMDTime(void)
{
	time_t now = time(nullptr);
	now += options.GetTZ() * 3600;;
	struct tm *tm = localtime(&now);
			/* DEBUG_LOG("%s: clock is %04d-%02d-%02d %02d:%02d:%02d:%02d", __FUNCTION__, 
				tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday, tm->tm_hour, tm->tm_min, tm->tm_sec, tm->tm_wday); */
	piCMDHD.rtc.SetTime((options.GetNetWifi() | options.GetNetEthernet()), tm->tm_sec, tm->tm_min, tm->tm_hour, tm->tm_mday, tm->tm_mon + 1, tm->tm_year - 100, tm->tm_wday);
}

#endif
#if !defined(__CIRCLE__) && !defined(__PICO2__) && !defined(ESP32)
CEMMCDevice	m_EMMC;
#else
bool usb_mass_update = false;
#endif
Screen *screen;
Screen *screen_hdmi; 
ScreenHeadLess *screen_headless;
ScreenLCD* screenLCD = 0;
static u32 lcdTrackRow = 0;
const char* fileBrowserSelectedName;
u8 globalDeviceID = 31;
// The device number from options.txt: a bus reset (the computer switched
// on or reset) always puts the drive back on it, whatever the buttons, the
// web page or a SWAP 8/9 changed since.
static u8 resetDeviceID = 8;
IEC_Commands *_m_IEC_Commands;	/* need dynamic allocation for ESPs with PSRAM */
IEC_Bus *iec_bus;	/* need dynamic allocation, as printer has its own instance */
InputMappings* inputMappings;
#if not defined(EXPERIMENTALZERO)
Keyboard* keyboard;
#endif
bool USBKeyboardDetected = false;
//bool resetWhileEmulating = false;
bool selectedViaIECCommands = false;
u16 pc;
#if defined(RPI2)
u32 clockCycles1MHz;
#endif

#if not defined(EXPERIMENTALZERO)
SpinLock core0RefreshingScreen;
// Who holds core0RefreshingScreen: source line (+100000 in cmdui.cpp),
// core in bits 24+; 0 when free. For the log when the lock seems stuck.
volatile u32 screenLockSite = 0;
void ScreenLockTaken(u32 line)
{
	u32 core = 0;
#if defined(__CIRCLE__) && !defined(__aarch64__)
	asm volatile ("mrc p15, 0, %0, c0, c0, 5" : "=r" (core));
#endif
	screenLockSite = line ? (line | ((core & 3) << 24)) : 0;
}
unsigned SpinLockMicros(void) { return read32(ARM_SYSTIMER_CLO); }
#endif
void AcquireLCDLock(u32 line)
{
	//DEBUG_LOG("%s: Acquiring LCD lock at line %d", __FUNCTION__, line);
#if not defined(EXPERIMENTALZERO)
	// LCD LOCK: acquire/release this around complete LCD frame updates.
	core0RefreshingScreen.Acquire();
	ScreenLockTaken(line);
#endif
}

void ReleaseLCDLock()
{
	//DEBUG_LOG("%s: Releasing LCD lock", __FUNCTION__);
#if not defined(EXPERIMENTALZERO)
	ScreenLockTaken(0);
	core0RefreshingScreen.Release();
#endif
}
unsigned int screenWidth = 1024;
unsigned int screenHeight = 768;

const char* termainalTextRed = "\E[31m";
const char* termainalTextNormal = "\E[0m";

static int playsound = 0;
static int headSoundFreq;
static int headSoundCounterDuration;

#if !defined(__CIRCLE__) && !defined(__PICO2__) && !defined(ESP32) 
// Hooks required for USPi library
extern "C"
{
	void LogWrite(const char *pSource, unsigned Severity, const char *pMessage, ...)
	{
		va_list args;
		va_start(args, pMessage);
		vprintf(pMessage, args);
		va_end(args);
	}

	int GetMACAddress(unsigned char Buffer[6])
	{
		rpi_mailbox_property_t* mp;

		RPI_PropertyInit();
		RPI_PropertyAddTag(TAG_GET_BOARD_MAC_ADDRESS);
		RPI_PropertyProcess();

		if ((mp = RPI_PropertyGet(TAG_GET_BOARD_MAC_ADDRESS)))
		{
			for (int i = 0; i < 6; ++i)
			{
				Buffer[i] = mp->data.buffer_8[i];
			}
			return 1;
		}

		return 0;
	}

	int SetPowerStateOn(unsigned id)
	{
		volatile u32* mailbox;
		u32 result;

		mailbox = (u32*)(PERIPHERAL_BASE | 0xB880);
		while (mailbox[6] & 0x80000000);
		mailbox[8] = 0x80;
		do {
			while (mailbox[6] & 0x40000000);
		} while (((result = mailbox[0]) & 0xf) != 0);
		return result == 0x80;
	}

	int GetTemperature(unsigned& value)
	{
		rpi_mailbox_property_t* mp;

		RPI_PropertyInit();
		RPI_PropertyAddTag(TAG_GET_TEMPERATURE);
		RPI_PropertyProcess();

		value = 0;
		if ((mp = RPI_PropertyGet(TAG_GET_TEMPERATURE)))
		{
			value = mp->data.buffer_32[1];
			return 1;
		}

		return 0;
	}

	void usDelay(unsigned nMicroSeconds)
	{
		unsigned before;
		unsigned after;
		for (u32 count = 0; count < nMicroSeconds; ++count)
		{
			before = read32(ARM_SYSTIMER_CLO);
			do
			{
				after = read32(ARM_SYSTIMER_CLO);
			} while (after == before);
		}
	}

	void MsDelay(unsigned nMilliSeconds)
	{
		usDelay(nMilliSeconds * 1000);
	}

	unsigned StartKernelTimer(unsigned nHzDelay, TKernelTimerHandler* pHandler, void* pParam, void* pContext)
	{
		return TimerStartKernelTimer(nHzDelay, pHandler, pParam, pContext);
	}

	void CancelKernelTimer(unsigned hTimer)
	{
		TimerCancelKernelTimer(hTimer);
	}

	typedef void TInterruptHandler(void* pParam);

	// USPi uses USB IRQ 9
	void ConnectInterrupt(unsigned nIRQ, TInterruptHandler* pHandler, void *pParam)
	{
		InterruptSystemConnectIRQ(nIRQ, pHandler, pParam);
	}
}

// Case-insensitive string comparison for platforms that don't have strcasecmp
static char *strcasestr(const char *s1, const char *s2)
{
	const char *p1 = s1;
	const char *p2 = s2;
	if (!*p2)
		return (char *)p1;
	while (*p1)
	{
		const char *p1_begin = p1;
		p2 = s2;
		while (*p1 && *p2 && tolower((unsigned char)*p1) == tolower((unsigned char)*p2))
		{
			++p1;
			++p2;
		}
		if (!*p2)
			return (char *)p1_begin;
		p1 = p1_begin + 1;
	}
	return NULL;
}
#endif

// Hooks for FatFs
#if !defined (__CIRCLE__) && !defined(__PICO2__) && !defined(ESP32)
DWORD get_fattime() { return 0; }	// If you have hardware RTC return a correct value here. THis can then be reflected in file modification times/dates.
#endif

extern u8 read6502(u16 address);
extern u8 read6502ExtraRAM(u16 address);
extern void write6502(u16 address, const u8 value);
extern void write6502ExtraRAM(u16 address, const u8 value);
extern u8 read6502_1581(u16 address);
extern void write6502_1581(u16 address, const u8 value);
#if defined(PI1571SUPPORT)
extern u8 read6502_1571(u16 address);
extern void write6502_1571(u16 address, const u8 value);
#endif

void InitialiseHardware()
{
#if !defined (__CIRCLE__)
#if !defined(__PICO2__) && !defined(ESP32)
	RPI_GpioVirtInit();
#endif	
#if defined(RPI3)
	RPI_TouchInit();
#endif
#else
	if (Kernel.screen_available())
		options.SetHeadLess(1);
#endif
#if not defined(EXPERIMENTALZERO)
	if (!options.GetHeadLess())
	{
		screen = new Screen();
		DEBUG_LOG("%s: opening screen\r\n", __FUNCTION__);
	}
	else 
#endif
	{
		screen = new ScreenHeadLess();
		DEBUG_LOG("%s: running headless\n", __FUNCTION__);
	}
#if !defined(__PICO2__)	&& !defined(ESP32)
	if (!options.GetDisableHDMI())
		screen->Open(screenWidth, screenHeight, 16);
#endif	
#if !defined (__CIRCLE__) && !defined (__PICO2__) && !defined(ESP32)
	RPI_PropertyInit();
	RPI_PropertyAddTag(TAG_GET_MAX_CLOCK_RATE, ARM_CLK_ID);
	RPI_PropertyProcess();

	rpi_mailbox_property_t* mp;
	u32 MaxClk = 0;
	if ((mp = RPI_PropertyGet(TAG_GET_MAX_CLOCK_RATE)))
	{
		MaxClk = mp->data.buffer_32[1];
	}
	RPI_PropertyInit();
	RPI_PropertyAddTag(TAG_SET_CLOCK_RATE, ARM_CLK_ID, MaxClk);
	RPI_PropertyProcess();

#if defined(RPI2)
	// Enable clock cycle counter
	asm volatile ("mcr p15,0,%0,c9,c12,0" :: "r" (0b0001));
	asm volatile ("mcr p15,0,%0,c9,c12,1" :: "r" ((1 << 31)));

	clockCycles1MHz = MaxClk / 1000000;
#endif
#endif		/* __CIRCLE__ */
}

#if !defined(__PICO2__) && !defined(ESP32)
void InitialiseLCD()
{
	FILINFO filLcdIcon;

	int i2cBusMaster = options.I2CBusMaster();
	int i2cLcdAddress = options.I2CLcdAddress();
	int i2cLcdFlip = options.I2CLcdFlip();
	int i2cLcdOnContrast = options.I2CLcdOnContrast();
	int i2cLcdDimContrast = options.I2CLcdDimContrast();
	int i2cLcdDimTime = options.I2CLcdDimTime();
	int i2cLcdUseCBMChar = options.I2cLcdUseCBMChar();
	LCD_MODEL i2cLcdModel = options.I2CLcdModel();

	if (i2cLcdModel)
	{
		int width = 128;
		int height = 64;
		if (i2cLcdModel == LCD_1306_128x32)
			height = 32;
		if (i2cLcdModel == LCD_1107_128x128)
			height = 128;
		screenLCD = new ScreenLCD();
		screenLCD->Open(width, height, 1, i2cBusMaster, i2cLcdAddress, i2cLcdFlip, i2cLcdModel, i2cLcdUseCBMChar);
		screenLCD->SetContrast(i2cLcdOnContrast);
		screenLCD->ClearInit(0); // sh1106 needs this

		bool logo_done = false;
		if ( (height >= 64) && (strcasecmp(options.GetLcdLogoName(), "1541ii") == 0) )
		{
			screenLCD->PlotRawImage(logo_ssd_1541ii, 0, 0, width, 64);
			snprintf(tempBuffer, tempBufferSize, "Pi1541 V%d.%02d" CV, versionMajor, versionMinor);
			screenLCD->PrintText(false, 16, 0, tempBuffer, 0xffffffff);
			logo_done = true;
		}
		else if (( height >= 64) && (strcasecmp(options.GetLcdLogoName(), "1541classic") == 0) )
		{
			screenLCD->PlotRawImage(logo_ssd_1541classic_boot, 0, 0, width, 64);
			logo_done = true;
		}
		else if (f_stat(options.GetLcdLogoName(), &filLcdIcon) == FR_OK && filLcdIcon.fsize <= LCD_LOGO_MAX_SIZE)
		{
			FIL fp;
			FRESULT res;

			res = f_open(&fp, filLcdIcon.fname, FA_READ);
			if (res == FR_OK)
			{
				UINT bytesRead;
				f_read(&fp, LcdLogoFile, LCD_LOGO_MAX_SIZE, &bytesRead);
				f_close(&fp);
				screenLCD->PlotRawImage(LcdLogoFile, 0, 0, width, height);
				logo_done = true;
			}
		}

		if (!logo_done)
		{
			snprintf(tempBuffer, tempBufferSize, "Pi1541 V%d.%02d" CV, versionMajor, versionMinor);
			int x = (width - 8*strlen(tempBuffer) ) /2;
			int y = (height-16)/2;
			screenLCD->PrintText(false, x, y, tempBuffer, 0x0);
		}
		screenLCD->RefreshScreen();
		if (!options.QuickBoot()) MsDelay(3000);
	}
	else
	{
		screenLCD = 0;
	}
}

//void UpdateUartControls(bool refreshStatusDisplay, bool LED, bool Motor, bool ATN, bool DATA, bool CLOCK, u32 Track, u32 romIndex)
//{
//	//InputMappings* inputMappings = InputMappings::Instance();
//
//	//if (emulating)
//	//	inputMappings->CheckUart();
//
//	if (refreshStatusDisplay && emulating)
//		printf("\E[1ALED %s%d\E[0m Motor %d Track %0d.%d ATN %d DAT %d CLK %d %s\r\n", LED ? termainalTextRed : termainalTextNormal, LED, Motor, Track >> 1, Track & 1 ? 5 : 0, ATN, DATA, CLOCK, roms.ROMNames[romIndex]);
//}
void UpdateLCD(const char* track, unsigned temperature)
{
	if (screenLCD)
	{
		AcquireLCDLock(__LINE__);

		iec_bus->WaitMicroSeconds(100);

#if defined(CMDHD_SUPPORT)
		char trstr[16];
		if (!track)
		{
			snprintf(trstr, 16, "%03d", piCMDHD.GetHeadPosition());
			track = trstr;
		}
		// A whole-disk scan blocks the emulated CPU, so the lamps and the track
		// number cannot change while one runs. Show its progress instead, or the
		// drive looks hung for as long as it takes.
		if (piCMDHD.IsScanning())
		{
			snprintf(tempBuffer, tempBufferSize, "SCANNING %2d%%", piCMDHD.ScanPercent());
		}
		else if (piCMDHD.IsBootRomAnswering())
		{
			// Device 30: the boot ROM has the bus rather than HDOS. Which of
			// the three that is depends on what the front panel asked for at
			// reset, not on the device number.
			switch (piCMDHD.GetFrontPanelMode())
			{
				case PiCMDHD::PANEL_INSTALL:
					snprintf(tempBuffer, tempBufferSize, "INSTALL MODE"); break;
				case PiCMDHD::PANEL_CONFIG:
					snprintf(tempBuffer, tempBufferSize, "CONFIG MODE"); break;
				default:
					snprintf(tempBuffer, tempBufferSize, "NO INSTALL"); break;
			}
			//DEBUG_LOG("%s: CMD HD boot ROM answering, front panel mode %d\n", __FUNCTION__, piCMDHD.GetFrontPanelMode());
		}
		else 
#endif
#if defined(CMDHD_SUPPORT)
		if (options.GetCMDUI() && 
			(emulating == EMULATING_1541 || emulating == EMULATING_1571 || emulating == EMULATING_1581))
		{
			// Which device we answer as (SWAP 8/9) and write protection.
			const char* wp = DriveImageWriteProtected() ? " WP" : "";
			// ">8": a swap waiting for the computer to free the bus.
			char pending[4] = "";
			if (swapPendingTarget)
				snprintf(pending, sizeof(pending), ">%u", (unsigned)swapPendingTarget);
			if (options.DisplayTemperature())
				snprintf(tempBuffer, tempBufferSize, "#%u%s T%s%s %02dC %s", (unsigned)globalDeviceID, pending, track, wp, temperature, roms.GetSelectedROMName());
			else
				snprintf(tempBuffer, tempBufferSize, "#%u%s T%s%s %s", (unsigned)globalDeviceID, pending, track, wp, roms.GetSelectedROMName());
		}
		else 
#endif		
		if (options.DisplayTemperature())
			snprintf(tempBuffer, tempBufferSize, "%s %02dC %s", track, temperature, roms.GetSelectedROMName());
		else
			snprintf(tempBuffer, tempBufferSize, "%s %s", track, roms.GetSelectedROMName());

		// Pad to the full row. These strings are different lengths - "NO INSTALL"
		// is shorter than "SCANNING 97%" - and PrintText only paints the
		// characters it is given, so without this the tail of the longer one
		// survives underneath the shorter.
		u32 cols = screenLCD->Width() / screenLCD->GetFontWidth();
		if (cols > tempBufferSize - 1)
			cols = tempBufferSize - 1;
		for (u32 pad = strlen(tempBuffer); pad < cols; ++pad)
			tempBuffer[pad] = ' ';
		tempBuffer[cols] = 0;

#if defined(CMDHD_SUPPORT)
		if (options.GetCMDUI() &&
			(emulating == EMULATING_1541 || emulating == EMULATING_1571 || emulating == EMULATING_1581))
		{
			// Drive front: status on the top line, above the picture.
			bool front = lcdDriveFrontPending;
			if (front)
			{
				lcdDriveFrontPending = false;
				DrawDriveFront();
				lcdDriveFrontLED = iec_bus->OutputLED;
			}
			screenLCD->PrintText(false, 0, 0, tempBuffer, 0, RGBA(0xff, 0xff, 0xff, 0xff));
			if (front)
				screenLCD->RefreshScreen();
			else
				screenLCD->RefreshRows(0, 1);
		}
		else
#endif		
		{
			screenLCD->PrintText(false, 0, lcdTrackRow * screenLCD->GetFontHeight(), tempBuffer, 0, RGBA(0xff, 0xff, 0xff, 0xff));
			screenLCD->RefreshRows(lcdTrackRow, 1);
		}

		iec_bus->WaitMicroSeconds(100);
		ReleaseLCDLock();
	}
}

#if defined(CMDHD_SUPPORT)

// Show the CMD HD's front panel indicator lamps on the LCD.
//
// The panel is monochrome, so a lit lamp cannot be a different colour - it is
// drawn as an inverse video block instead, which reads clearly at a glance.
// (ScreenLCD::PrintText treats any non zero background colour as inverse.)
// Only redrawn when a lamp actually changes, to keep I2C traffic off core 0.
void UpdateLCDLamps(void)
{
#if not defined(EXPERIMENTALZERO)
	static u8 oldLamps = 0xff;
	static bool oldPower = false;

	if (!screenLCD || !options.GetCMDHDLcdLamps())
		return;

	if (emulating != EMULATING_CMDHD)
	{
		oldPower = false;
		oldLamps = 0xff;		// force a redraw when emulation next starts
		return;
	}

	u8 lamps = piCMDHD.LEDs;
	if (lamps == oldLamps && oldPower)
		return;
	oldLamps = lamps;
	oldPower = true;

	u32 fontHeight = screenLCD->GetFontHeight();
	u32 rows = screenLCD->Height() / fontHeight;
	if (rows == 0)
		return;

	// The first four lamps get a full width field; the last three share the
	// bottom row as short tags, because three names will not fit across
	// sixteen characters. Only the first four therefore have a wide form.
	static const u32 WIDE_LAMPS = 4;

	bool on[7];
	const char* wide[WIDE_LAMPS];
	const char* narrow[7];

	on[0] = true;								// POWER - the drive is running
	on[1] = piCMDHD.IsActivityLEDOn();
	on[2] = piCMDHD.IsErrorLEDOn();
	on[3] = piCMDHD.IsWriteProtectLEDOn();
	on[4] = piCMDHD.IsSwap8LEDOn();
	on[5] = piCMDHD.IsSwap9LEDOn();
	on[6] = piCMDHD.IsGeosLEDOn();

	wide[0] = "POWER";   narrow[0] = "PWR";
	wide[1] = "ACTIVE";  narrow[1] = "ACT";
	wide[2] = "ERROR";   narrow[2] = "ERR";
	wide[3] = "WR PROT"; narrow[3] = "WP";
	                     narrow[4] = "D8";
	                     narrow[5] = "D9";
	                     narrow[6] = "GEOS";

	// LCD LOCK: protect the complete lamp redraw from browser/caddy updates.
	AcquireLCDLock(__LINE__);
	iec_bus->WaitMicroSeconds(100);

	u32 lampRows;
	if (rows >= 4)
	{
		// 16 characters across. Use two wide fields on the first rows, then a
		// compact final row so GEOS still fits on 128x64 panels.
		lampRows = 3;
		for (int i = 0; i < 4; ++i)
		{
			snprintf(tempBuffer, tempBufferSize, "%-8s", wide[i]);
			screenLCD->PrintText(false, (i & 1) ? 8 * 8 : 0, (i >> 1) * fontHeight,
				tempBuffer, 0, on[i] ? RGBA(0xff, 0xff, 0xff, 0xff) : 0);
		}

		// Three four character tags cover columns 0-11 of a sixteen column
		// row, so blank the row first - otherwise columns 12-15 keep the
		// browser or logo pixels that were there when emulation started,
		// and nothing ever clears them because this function returns early
		// whenever the lamp state is unchanged.
		snprintf(tempBuffer, tempBufferSize, "%-16s", "");
		screenLCD->PrintText(false, 0, 2 * fontHeight, tempBuffer, 0, 0);

		for (int i = 4; i < 7; ++i)
		{
			snprintf(tempBuffer, tempBufferSize, "%-4s", narrow[i]);
			screenLCD->PrintText(false, (i - 4) * 4 * 8, 2 * fontHeight,
				tempBuffer, 0, on[i] ? RGBA(0xff, 0xff, 0xff, 0xff) : 0);
		}
	}
	else
	{
		// Only room for a couple of rows: four short tags each, with GEOS on
		// the second row so 128x32 panels can still show it.
		lampRows = 2;
		for (int i = 0; i < 4; ++i)
		{
			snprintf(tempBuffer, tempBufferSize, "%-4s", narrow[i]);
			screenLCD->PrintText(false, i * 4 * 8, 0,
				tempBuffer, 0, on[i] ? RGBA(0xff, 0xff, 0xff, 0xff) : 0);
		}

		// Three four character tags cover columns 0-11 of a sixteen column
		// row, so blank the row first - otherwise columns 12-15 keep the
		// browser or logo pixels that were there when emulation started,
		// and nothing ever clears them because this function returns early
		// whenever the lamp state is unchanged.
		snprintf(tempBuffer, tempBufferSize, "%-16s", "");
		screenLCD->PrintText(false, 0, fontHeight, tempBuffer, 0, 0);

		for (int i = 4; i < 7; ++i)
		{
			snprintf(tempBuffer, tempBufferSize, "%-4s", narrow[i]);
			screenLCD->PrintText(false, (i - 4) * 4 * 8, fontHeight,
				tempBuffer, 0, on[i] ? RGBA(0xff, 0xff, 0xff, 0xff) : 0);
		}
	}
	screenLCD->RefreshRows(0, lampRows);

	// Keep the track/temperature line below the lamps if there is room for it.
	lcdTrackRow = (rows > lampRows) ? lampRows : 0;

	iec_bus->WaitMicroSeconds(100);
	ReleaseLCDLock();
#endif
}

#if defined(CMDHD_SUPPORT)
void lcd_show_drive(bool &refreshLCDStatusDisplay)
{
	// The 1541/1581 status line shows the device number (it changes
	// with SWAP 8/9) and WP while the image is write protected.
	static u8 oldShownDevice = 0;
	static bool oldShownWP = false;
	static EmulatingMode oldShownMode = IEC_COMMANDS;
	if (options.GetCMDUI() &&
		(emulating == EMULATING_1541 || emulating == EMULATING_1571 || emulating == EMULATING_1581))
	{
		// Draw the drive front when emulation starts and again
		// whenever the caddy list has been drawn over it.
		if (emulating != oldShownMode || lcdDriveFrontDirty)
		{
			lcdDriveFrontDirty = false;
			lcdDriveFrontPending = true;
			refreshLCDStatusDisplay = true;
		}
		bool wp = DriveImageWriteProtected();
		static u8 oldShownPending = 0;
		if (globalDeviceID != oldShownDevice || wp != oldShownWP || swapPendingTarget != oldShownPending)
		{
			oldShownDevice = globalDeviceID;
			oldShownWP = wp;
			oldShownPending = swapPendingTarget;
			refreshLCDStatusDisplay = true;
		}
		UpdateDriveFrontLED();
	}
	oldShownMode = emulating;
}
#endif /* not EXPERMIENTALZERO */

#endif /* CMDHD_SUPPORT */

// This runs on core0 and frees up core1 to just run the emulator.
// Care must be taken not to crowd out the shared cache with core1 as this could slow down core1 so that it no longer can perform its duties in the 1us timings it requires.
void UpdateScreen(void *ip)
{
	IEC_Bus *ibus = (IEC_Bus *)ip;
	if (!ibus)
		ibus = iec_bus;
#if not defined(EXPERIMENTALZERO)
	static bool oldLED = false;
	static bool oldMotor = false;
	static bool oldATN = false;
	static bool oldDATA = false;
	static bool oldCLOCK = false;
	static bool oldSRQ = false;
	static bool refreshLCDStatusDisplay;
	static bool atn, clock, data, srq; 
	static u32 oldTrack = 0;
	static u32 textColour = COLOUR_BLACK;
	static u32 bgColour = COLOUR_WHITE;
	static u32 oldTemperature = 0;
	static u32 caddyIndexChangedTimer = 0;
#if defined(CMDHD_SUPPORT)	
	static u8 oldLamps = 0xff;
	static u32 oldWriteErrors = 0;
#endif	

	const RGBA atnColour = COLOUR_YELLOW;
	const RGBA dataColour = COLOUR_GREEN;
	const RGBA clockColour = COLOUR_CYAN;
	const RGBA SRQColour = COLOUR_MAGENTA;
	RGBA BkColour = FileBrowser::Colour(VIC2_COLOUR_INDEX_BLUE);

	static bool screenGeometryInitialized = false;
	static int height = 0;
	static int screenHeight = 0;
	static int screenWidthM1 = 0;
	static int top, top2, top3, top4;
	static int bottom;
	static int graphX = 0;
  //bool refreshUartStatusDisplay;
	static unsigned temperature = 0;

	const long int tempBufferTrackSize = 16;
	static char tempBufferTrack[tempBufferTrackSize] = "18.0";	// shown before the first track change

	if (!screenGeometryInitialized)
	{
		height = screen->ScaleY(60);
		screenHeight = screen->Height();
		screenWidthM1 = screen->Width() - 1;
		screenGeometryInitialized = true;
	}

	top = screenHeight - height / 2;
	bottom = screenHeight - 1;

	top2 = top - (bottom - top);
	top3 = top2 - (bottom - top);
	top4 = top3 - (bottom - top);

	while (1)
	{
		bool value;
		u32 y = screen->ScaleY(STATUS_BAR_POSITION_Y);

		//RPI_UpdateTouch();
		//refreshUartStatusDisplay = false;

		bool led = false;
		bool motor = false;

		refreshLCDStatusDisplay = false;
#if defined(CMDHD_SUPPORT)		
		if (emulating == EMULATING_CMDHD)
		{
			led = piCMDHD.IsActivityLEDOn();
			motor = piCMDHD.IsErrorLEDOn();	// The CMD HD has no motor; show the error LED here instead.
			atn = piCMDHD.GetPI_Atn();
			clock = piCMDHD.GetPI_Clock();
			data = piCMDHD.GetPI_Data();
			srq = piCMDHD.GetPI_SRQ();
		}
		else
#endif
		{	
			atn = ibus->GetPI_Atn();
			clock = ibus->GetPI_Clock();
			data = ibus->GetPI_Data();
			srq = ibus->GetPI_SRQ();
		}
		if (emulating == EMULATING_1541)
		{
			led = pi1541.drive.IsLEDOn();
			motor = pi1541.drive.IsMotorOn();
		}
#if defined(PI1571SUPPORT)
		else if (emulating == EMULATING_1571)
		{
			led = pi1571.drive.IsLEDOn();
			motor = pi1571.drive.IsMotorOn();
		}
#endif
		else if (emulating == EMULATING_1581)
		{
			led = pi1581.IsLEDOn();
			motor = pi1581.IsMotorOn();
		}

		if (options.HDMIDisplayIECActivity())
		{
			value = led;
			if (value != oldLED)
			{
				//			SetACTLed(value);
				oldLED = value;
				snprintf(tempBuffer, tempBufferSize, "%d", value);
				screen->PrintText(false, 4 * 8, y, tempBuffer, value ? COLOUR_RED : textColour, bgColour);
				// refreshUartStatusDisplay = true;
			}
		}

		if (options.HDMIDisplayIECActivity())
		{
			value = motor;
			if (value != oldMotor)
			{
				oldMotor = value;
				snprintf(tempBuffer, tempBufferSize, "%d", value);
				screen->PrintText(false, 12 * 8, y, tempBuffer, textColour, bgColour);
				// refreshUartStatusDisplay = true;
			}
		}
#if defined (__CIRCLE__)
		{
			const char *p = 0;
			static char op[32];
			Kernel.get_ip(&p);
			if (strcmp(p, op) != 0) {
				snprintf(tempBuffer, tempBufferSize, "IP address: %s, iec_bus device: %d", p, ibus->GetDeviceID());
				screen->PrintText(false, 0, y + screen->GetFontHeight(), tempBuffer, textColour, bgColour);
				strncpy(op, p, 32);
				snprintf(tempBuffer, tempBufferSize,
					"pottendo-Pi1541 (%s) Pi1541 V%d.%02d", PPI1541VERSION, versionMajor, versionMinor);
				screen->PrintText(false, 0, y + screen->GetFontHeight() * 2, tempBuffer, textColour, bgColour);
			}
			if (Kernel.usb_updatepnp())
			{
				if  (!USBKeyboardDetected && (USBKeyboardDetected = USPiKeyboardAvailable()))
					keyboard->re_register();
				numberOfUSBMassStorageDevices = USPiMassStorageDeviceAvailable();
				usb_mass_update = true;
			}
		}
#endif
#if defined(CMDHD_SUPPORT)
		// The CMD HD's front panel indicator lamps. The board only has one LED
		// but the drive signals a lot through these six (configuration mode,
		// FPPS partition digits, write protect state, errors), so show them.
		if (emulating == EMULATING_CMDHD)
		{
			u8 lamps = piCMDHD.LEDs;
			// The write error count belongs on this line too. A failed flush
			// means data the computer was told had landed did not, and until
			// now the only trace of that was a debug log nobody reads - the
			// count existed and was displayed nowhere. It is sticky on
			// purpose: this is the one number worth noticing after the fact.
			u32 writeErrors = ScsiImage::WriteErrorCount();

			if (lamps != oldLamps || writeErrors != oldWriteErrors)
			{
				oldLamps = lamps;
				oldWriteErrors = writeErrors;
				snprintf(tempBuffer, tempBufferSize, "%s %s %s %s %s %s %s             ",
					piCMDHD.IsActivityLEDOn() ? "ACT" : "   ",
					piCMDHD.IsErrorLEDOn() ? "ERR" : "   ",
					piCMDHD.IsSwap8LEDOn() ? "SW8" : "   ",
					piCMDHD.IsSwap9LEDOn() ? "SW9" : "   ",
					piCMDHD.IsWriteProtectLEDOn() ? "WP" : "  ",
					piCMDHD.IsGeosLEDOn() ? "GEOS" : "    ",
					writeErrors ? "WRITE FAIL" : "          ");
				screen->PrintText(false, 0, y - screen->GetFontHeight(), tempBuffer, textColour, bgColour);
			}
		}
#endif

		if (options.HDMIGraphIEC())
			screen->DrawLineV(graphX, top4, bottom, BkColour);

		value = srq;
		if (options.HDMIGraphIEC())
		{
			bottom = top3 - 2;
			if (value ^ oldSRQ)
			{
				screen->DrawLineV(graphX, top4, bottom, SRQColour);
			}
			else
			{
				if (value) screen->PlotPixel(graphX, top4, SRQColour);
				else screen->PlotPixel(graphX, bottom, SRQColour);
			}
		}
		if (value != oldSRQ)
		{
			oldSRQ = value;
			snprintf(tempBuffer, tempBufferSize, "%d", value);
			screen->PrintText(false, 47 * 8, y, tempBuffer, textColour, bgColour);
			//refreshUartStatusDisplay = true;
		}
		value = atn;
		if (options.HDMIGraphIEC())
		{
			bottom = top2 - 2;
			if (value ^ oldATN)
			{
				screen->DrawLineV(graphX, top3, bottom, atnColour);
			}
			else
			{
				if (value)
					screen->PlotPixel(graphX, top3, atnColour);
				else
					screen->PlotPixel(graphX, bottom, atnColour);
			}
		}

		if (options.HDMIDisplayIECActivity())
		{
			if (value != oldATN)
			{
				oldATN = value;
				snprintf(tempBuffer, tempBufferSize, "%d", value);
				screen->PrintText(false, 29 * 8, y, tempBuffer, textColour, bgColour);
				// refreshUartStatusDisplay = true;
			}
		}

		value = data;
		if (options.HDMIGraphIEC())
		{
			bottom = top - 2;
			if (value ^ oldDATA)
			{
				screen->DrawLineV(graphX, top2, bottom, dataColour);
			}
			else
			{
				if (value) screen->PlotPixel(graphX, top2, dataColour);
				else
					screen->PlotPixel(graphX, bottom, dataColour);
			}
		}
		if (options.HDMIDisplayIECActivity())
		{
			if (value != oldDATA)
			{
				oldDATA = value;
				snprintf(tempBuffer, tempBufferSize, "%d", value);
				screen->PrintText(false, 35 * 8, y, tempBuffer, textColour, bgColour);
				// refreshUartStatusDisplay = true;
			}
		}
		value = clock;
		if (options.HDMIGraphIEC())
		{
			bottom = screenHeight - 1;
			if (value ^ oldCLOCK)
			{
				screen->DrawLineV(graphX, top, bottom, clockColour);
			}
			else
			{
				if (value) screen->PlotPixel(graphX, top, clockColour);
				else screen->PlotPixel(graphX, bottom, clockColour);
			}
		}
		if (options.HDMIDisplayIECActivity())
		{
			if (value != oldCLOCK)
			{
				oldCLOCK = value;
				snprintf(tempBuffer, tempBufferSize, "%d", value);
				screen->PrintText(false, 41 * 8, y, tempBuffer, textColour, bgColour);
				// refreshUartStatusDisplay = true;
			}
		}
		if (graphX++ > screenWidthM1) graphX = 0;
// black vertical line ahead of graph
		if (options.HDMIGraphIEC())
			screen->DrawLineV(graphX, top4, bottom, COLOUR_BLACK);
		u32 track;
#if defined(CMDHD_SUPPORT)		
		if (emulating == EMULATING_CMDHD)
		{
			// Show the rough head position (0-199) like VICE's track indicator.
			track = piCMDHD.GetHeadPosition();
			if (track != oldTrack)
			{
				oldTrack = track;
				snprintf(tempBufferTrack, tempBufferTrackSize, "%03d ", oldTrack);
				screen->PrintText(false, 20 * 8, y, tempBufferTrack, textColour, bgColour);
				//refreshUartStatusDisplay = true;
				refreshLCDStatusDisplay = true;
			}
		} 
		else 
#endif		
		if (emulating == EMULATING_1541
#if defined(PI1571SUPPORT)
			|| emulating == EMULATING_1571
#endif
			)
		{
#if defined(PI1571SUPPORT)
			track = emulating == EMULATING_1571 ? pi1571.drive.Track() : pi1541.drive.Track();
#else
			track = pi1541.drive.Track();
#endif
			if (track != oldTrack)
			{
				oldTrack = track;
				snprintf(tempBufferTrack, tempBufferTrackSize, "%02d.%d", (oldTrack >> 1) + 1, oldTrack & 1 ? 5 : 0);
				if (options.HDMIDisplayIECActivity())
					screen->PrintText(false, 20 * 8, y, tempBufferTrack, textColour, bgColour);
				//refreshUartStatusDisplay = true;refreshLCDStatusDisplay
				refreshLCDStatusDisplay = true;
			}
		}
		else if (emulating == EMULATING_1581)
		{
			track = pi1581.wd177x.GetCurrentTrack();
			if (track != oldTrack)
			{
				oldTrack = track;
				snprintf(tempBufferTrack, tempBufferTrackSize, "%02d  ", (oldTrack)+1);
				if (options.HDMIDisplayIECActivity())
					screen->PrintText(false, 20 * 8, y, tempBufferTrack, textColour, bgColour);
				//refreshUartStatusDisplay = true;
				refreshLCDStatusDisplay = true;
			}
		}
		if (emulating != IEC_COMMANDS)
		{

			// Putting the semaphore around diskCaddy.Update() keeps this core awake and this breaks emulation on option B hardware.
			// Don't know why. Disabling for now.
//#if not defined(EXPERIMENTALZERO)
//			core0RefreshingScreen.Acquire();
//#endif
			if (diskCaddy.Update())
				caddyIndexChangedTimer = 1000;

//#if not defined(EXPERIMENTALZERO)
//			core0RefreshingScreen.Release();
//#endif

			if (options.DisplayTemperature())
			{
				if (GetTemperature(temperature))
				{
					temperature /= 1000;
					if (temperature != oldTemperature)
					{
						oldTemperature = temperature;
						//DEBUG_LOG("Temperature: %d\r\n", temperature);
						snprintf(tempBuffer, tempBufferSize, "%02d", temperature);
						screen->PrintText(false, 49 * 8, y, tempBuffer, textColour, bgColour);
						refreshLCDStatusDisplay = true;
					}
				}
			}
#if defined(CMDHD_SUPPORT)			
			// Nothing else changes while a whole-disk scan runs - that is the
			// point of showing it - so ask for the refresh ourselves.
			static u8 oldDeviceNumber = 0xff;
			u8 deviceNumber = piCMDHD.GetDeviceNumber();
			// Remember the number the HD came up with, so that leaving the CMD
			// HD after one of its SWAPs can give the other drive its number
			// back (main loop). 30 is the boot ROM, not HDOS.
			if (emulating == EMULATING_CMDHD)
			{
				if (cmdhdOwnDevice == 0 && deviceNumber >= 4 && deviceNumber != 30)
					cmdhdOwnDevice = deviceNumber;
			}
			if (deviceNumber != oldDeviceNumber)
			{
				oldDeviceNumber = deviceNumber;
				refreshLCDStatusDisplay = true;
				if (deviceNumber == 30)
				{
					const char* what;
					switch (piCMDHD.GetFrontPanelMode())
					{
						case PiCMDHD::PANEL_INSTALL: what = "INSTALL MODE - ready for HD-TOOLS   "; break;
						case PiCMDHD::PANEL_CONFIG:  what = "CONFIG MODE                         "; break;
						default:                     what = "NO INSTALL - no HDOS on this image  "; break;
					}
					snprintf(tempBuffer, tempBufferSize, "device 30: %s", what);
				}
				else if (deviceNumber)
					snprintf(tempBuffer, tempBufferSize, "device %-2d                                    ", deviceNumber);
				else
					snprintf(tempBuffer, tempBufferSize, "                                              ");
				screen->PrintText(false, 0, y - 3*16, tempBuffer, textColour, bgColour);
			}

			// Longest the emulated CPU has been stuck inside one SD access.
			// The drive cannot answer ATN while that happens, so if this creeps
			// into the milliseconds the computer will start seeing the drive
			// disappear mid-transfer.
			static u32 oldWorstStall = 0xffffffff;
			u32 worstStall = ScsiImage::WorstStallMicros();
			if (worstStall != oldWorstStall)
			{
				oldWorstStall = worstStall;
				snprintf(tempBuffer, tempBufferSize, "worst SD stall %u.%03u ms                        ",
					worstStall / 1000, worstStall % 1000);
				screen->PrintText(false, 0, y - 4*16, tempBuffer, textColour, bgColour);
			}

			static u32 oldScanPercent = 0xffffffff;
			if (piCMDHD.IsScanning())
			{
				u32 pc = piCMDHD.ScanPercent();
				if (pc != oldScanPercent)
				{
					oldScanPercent = pc;
					refreshLCDStatusDisplay = true;
					snprintf(tempBuffer, tempBufferSize, "scanning disk %3d%% ", pc);
					screen->PrintText(false, 0, y - 16, tempBuffer, textColour, bgColour);
				}
			}
			else if (oldScanPercent != 0xffffffff)
			{
				oldScanPercent = 0xffffffff;
				refreshLCDStatusDisplay = true;
				snprintf(tempBuffer, tempBufferSize, "                    ");
				screen->PrintText(false, 0, y - 16, tempBuffer, textColour, bgColour);
			}

			// The lamps go first: they own the rows above the track line
			// and set which row that line uses.
			UpdateLCDLamps();
			lcd_show_drive(refreshLCDStatusDisplay);
#endif /* not EXPERIMENTALZERO */
if (caddyIndexChangedTimer == 0)
			{
#if defined(CMDHD_SUPPORT)
				// The lamps go first: they own the rows above the track line
				// and set which row that line uses.
				UpdateLCDLamps();
				static PiCMDHD::FrontPanelMode oldFrontPanelMode = PiCMDHD::PANEL_NONE;
				if (piCMDHD.GetFrontPanelMode() != oldFrontPanelMode)
				{
					oldFrontPanelMode = piCMDHD.GetFrontPanelMode();
					refreshLCDStatusDisplay = true;
				}
#endif				
				if (refreshLCDStatusDisplay)
				{
					UpdateLCD(tempBufferTrack, temperature);
				}
			}
			else
			{
				caddyIndexChangedTimer--;
			}
		}
		//if (options.GetSupportUARTInput())
		//	UpdateUartControls(refreshUartStatusDisplay, oldLED, oldMotor, oldATN, oldDATA, oldCLOCK, oldTrack, romIndex);

		// Go back to sleep. The USB irq will wake us up again.
#if defined (__CIRCLE__)
		break; // loop is outside in circle core 0
#else
		__asm ("WFE");
#endif
	}
#endif
}

#endif /* !defined(__PICO2__) && !defined(ESP32) */

static const u8 snoopBackCommand[] = {
	'C', 'D', ':', '_', '?'	//0x43, 0x44, 0x3a, 0x5f, 3f
};
static int snoopIndex = 0;
static bool Snoop(u8 a, int max)
{
	bool ret = false;
	if (a == 0 && snoopIndex == 0)	// dos1541 gives 0s along the collection of the command, so ignore 0s
		return ret;
	if ((a == snoopBackCommand[snoopIndex]) ||
		((snoopIndex++ == 2) && (a == snoopBackCommand[3])))		// The CD_ without the : case
	{
		snoopIndex++;
		if (snoopIndex == max)
		{
			snoopIndex = 0;
			ret = true;
		}
	}
	else
		snoopIndex = 0;
	return ret;
}

//--------------------------------------------------------------------------------------
// This is an implementation of FNV-1a
// (http://www.isthe.com/chongo/tech/comp/fnv/)
//--------------------------------------------------------------------------------------
u32 HashBuffer(const void* pBuffer, u32 length)
{
	u8*	pu8Buffer = (u8*)pBuffer;
	u32	hash = 0x811c9dc5U;

	while (length)
	{
		hash ^= *pu8Buffer++;
		hash *= 16777619U;
		--length;
	}
	return hash;
}

EmulatingMode BeginEmulating(FileBrowser* fileBrowser, const char* filenameForIcon)
{
#if defined(CMDHD_SUPPORT)
	const char *imagePath = fileBrowser->SelectedDHDPath();
	//DEBUG_LOG("%s: imagePath = '%s', filenameForIcon='%s'\n", __FUNCTION__, imagePath, filenameForIcon);
	if (imagePath != 0 && imagePath[0] != 0)
	{
		bool readOnly = fileBrowser->SelectedDHDReadOnly();
		if (piCMDHD.Insert(imagePath, readOnly))
		{
			fileBrowser->DisplayDHDInfo(imagePath, piCMDHD.imagesize, filenameForIcon);
			fileBrowser->ShowRomName();
			fileBrowser->DisplayStatusBar();
			DEBUG_LOG("%s: Attached DHD Image '%s'", __FUNCTION__, imagePath);
			MsDelay(30);
			return EMULATING_CMDHD;
		}
		DEBUG_LOG("%s: Failed to attach %s", __FUNCTION__, imagePath);
		fileBrowser->ClearSelections();
		DisplayMessage(0,0,true,"ROM not found", 0xffffff, 0x0);
		return IEC_COMMANDS;
	}
#endif
	DiskImage* diskImage = diskCaddy.SelectFirstImage();
	DEBUG_LOG("%s: image = %s", __FUNCTION__, diskImage->GetName());
	if (diskImage)
	{
#if defined(PI1581SUPPORT)
		if (diskImage->IsD81())
		{
			pi1581.Insert(diskImage);
			fileBrowser->DisplayDiskInfo(diskImage, filenameForIcon);
			fileBrowser->ShowDeviceAndROM( roms.ROMName1581 );
			return EMULATING_1581;
		}
		else
#endif
		{
#if defined(PI1571SUPPORT)
			// D71 always runs on the emulated 1571, other images when
			// D64On1571 = 1 - as long as a 1571 ROM was found.
			bool use1571 = roms.ROM1571Valid && (diskImage->IsD71() || diskImage->IsMFM() || options.GetD64On1571());
			if ((diskImage->IsD71() || diskImage->IsMFM()) && !use1571)
			{
				DEBUG_LOG("%s: no 1571 ROM (ROM1571 / dos1571), cannot run %s", __FUNCTION__, diskImage->GetName());
				inputMappings->WaitForClearButtons();
				fileBrowser->ClearSelections();
				DisplayMessage(0,0,true,"ROM not found", 0xffffff, 0x0);
				return IEC_COMMANDS;
			}
			if (use1571)
			{
				pi1571.drive.Insert(diskImage);
				fileBrowser->DisplayDiskInfo(diskImage, filenameForIcon);
				fileBrowser->ShowDeviceAndROM(roms.ROMName1571);
				return EMULATING_1571;
			}
#endif
			pi1541.drive.Insert(diskImage);
			fileBrowser->DisplayDiskInfo(diskImage, filenameForIcon);
			fileBrowser->ShowDeviceAndROM();
			return EMULATING_1541;
		}
	}
	inputMappings->WaitForClearButtons();
	return IEC_COMMANDS;
}
#if !defined (__CIRCLE__)
#if not defined(EXPERIMENTALZERO)
static u32* dmaSound;

struct DMA_ControlBlock
{
	u32 transferInformation;
	u32* sourceAddress;
	u32 destinationAddress;
	u32 transferLength;
	u32 stride;
	DMA_ControlBlock* nextControlBlock;
	u32 res0, res1;
} __attribute__((aligned(32)));

DMA_ControlBlock dmaSoundCB =
{
	DMA_DEST_DREQ + DMA_PERMAP_5 + DMA_SRC_INC,
	0,
	//0x7E000000 + PWM_BASE + PWM_FIF1
	0x7E000000 + 0x20C000 + 0x18,
	(u32)(Sample_bin_size * 4),
	0,
	0,//&dmaSoundCB,
	0, 0
};

static void PlaySoundDMA(bool play)
{
	if (play != 0) 
		return;
	write32(PWM_DMAC, PWM_ENAB + 0x0001);
	write32(DMA_ENABLE, 1);	// DMA_EN0
	write32(DMA0_BASE + DMA_CONBLK_AD, (u32)&dmaSoundCB);
	write32(DMA0_BASE + DMA_CS, DMA_ACTIVE);
}
#endif	/* EXPERIMENTALZERO */
#endif	/* __CIRCLE__ */

void GlobalSetDeviceID(u8 id)
{
	DEBUG_LOG("%s: setting device id: %d", __FUNCTION__, id);
	globalDeviceID = id;
	if (!_m_IEC_Commands)
		return;
	_m_IEC_Commands->SetDeviceId(id);
	pi1541.SetDeviceID(id);
#if defined(PI1571SUPPORT)
	pi1571.SetDeviceID(id);
#endif
#if defined(PI1581SUPPORT)
	pi1581.SetDeviceID(id);
#endif
}

void CheckAutoMountImage(EXIT_TYPE reset_reason , FileBrowser* fileBrowser)
{
	const char* autoMountImageName = options.GetAutoMountImageName();
	if (autoMountImageName[0] != 0)
	{
		switch (reset_reason)
		{
			case EXIT_UNKNOWN:
			case EXIT_AUTOLOAD:
			case EXIT_RESET:
				fileBrowser->SelectAutoMountImage(autoMountImageName);
			break;
			case EXIT_CD:
			case EXIT_KEYBOARD:
			break;
			default:
			break;
		}
	}
}

#if defined(CMDHD_SUPPORT)
// The front panel layout replaces the browser's disk swapping buttons.
static inline bool PanelLayout() 
{ 
	return (options.GetCMDUI() && (options.GetCMDHDButtonExit() < 5));
}
#endif

#if defined(PI1571SUPPORT)
#ifdef DIAG1571_LOG
#define G1571_DIAG_TEXT 900000
static char g1571DiagText[G1571_DIAG_TEXT];	// diag text, at exit and for /diag1571.html
#endif /* DIAG1571_LOG */
#endif
EXIT_TYPE __not_in_flash_func(Emulate1541) (FileBrowser* fileBrowser)
{
	EXIT_TYPE exitReason = EXIT_UNKNOWN;
	bool oldLED = false;
#if defined(ESP32)
	uint64_t ctBefore = 0, ctAfter = 0;
#else
	unsigned ctBefore = 0;
	unsigned ctAfter = 0;
#endif	
	int cycleCount = 0;
	unsigned caddyIndex;
	int headSoundCounter = 0;
	int headSoundFreqCounter = 0;
	unsigned char oldHeadDir = 0;
	int resetCount = 0;
	bool refreshOutsAfterCPUStep = true;
	unsigned numberOfImages = diskCaddy.GetNumberOfImages();
	unsigned numberOfImagesMax = numberOfImages;
	int exitCyclesRemaining = 0;
	bool jiffyHostDetected = false;
	bool jiffyFastDetected = false;
	bool standardTransferDetected = false;

	if (numberOfImagesMax > 10)
		numberOfImagesMax = 10;

	diskCaddy.Display();

	inputMappings->directDiskSwapRequest = 0;
	// Force an update on all the buttons now before we start emulation mode. 
	iec_bus->ReadBrowseMode();

	bool extraRAM = options.GetExtraRAM();
	DataBusReadFn dataBusRead = extraRAM ? read6502ExtraRAM : read6502;
	DataBusWriteFn dataBusWrite = extraRAM ? write6502ExtraRAM : write6502;
	pi1541.m6502.SetBusFunctions(dataBusRead, dataBusWrite);

	iec_bus->VIA = &pi1541.VIA[0];
	iec_bus->port = pi1541.VIA[0].GetPortB();
	pi1541.Reset();	// will call iec_bus->Reset();

	iec_bus->LetSRQBePulledHigh();

	//resetWhileEmulating = false;
	selectedViaIECCommands = false;

	u32 hash = pi1541.drive.GetDiskImage()->GetHash();
	if (hash != 0)
		DEBUG_LOG("%s: Disk image hash = 0x%x\n", __FUNCTION__, hash);
	// 0x42c02586 = maniac_mansion_s1[lucasfilm_1989](ntsc).g64
	// 0x18651422 = aliens[electric_dreams_1987].g64
	// 0x2a7f4b77 = zak_mckracken_boot[activision_1988](manual)(!).g64, 0x778fecda, 0x6ab92e00 (german version)
	// 0x97732c3e = maniac_mansion_s1[activision_1987](!).g64
	// 0x63f809d2 = 4x4_offroad_racing_s1[epyx_1988](ntsc)(!).g64
	if (hash == 0x42c02586 || hash == 0x18651422 || hash == 0x2a7f4b77 || hash == 0x97732c3e ||
		hash == 0x63f809d2 || hash == 0x778fecda || hash == 0x6ab92e00 || hash == 0x3adb56b7)
	{
		refreshOutsAfterCPUStep = false;
		DEBUG_LOG("%s: .g64 hash = 0x%x, refreshOutsAfterCPUStep = false", __FUNCTION__, hash);
	}

	// Quickly get through 1541's self test code.
	// This will make the emulated 1541 responsive to commands asap.
	// During this time we don't need to set outputs.

	while (cycleCount < FAST_BOOT_CYCLES)
	{
		iec_bus->ReadEmulationMode1541();

		pi1541.m6502.SYNC();

		pi1541.m6502.Step();

		pi1541.Update();

		cycleCount++;
	}
#if defined(__PICO2__)	
	overclock(312000);
#endif	
	
	// Self test code done. Begin realtime emulation.
	while (exitReason == EXIT_UNKNOWN)
	{

#if defined(RPI2)
	asm volatile ("mrc p15,0,%0,c9,c13,0" : "=r" (ctBefore));
#else
#if defined(__CIRCLE__)
	ctBefore = Kernel.get_clock_ticks();
#elif defined(__PICO2__)
	ctBefore = time_us_32();
#elif defined(ESP32)
	ctBefore = get_ticks();
#else
	ctBefore = read32(ARM_SYSTIMER_CLO);
#endif	
#endif

		if (refreshOutsAfterCPUStep)
			iec_bus->ReadEmulationMode1541();

		if (pi1541.m6502.SYNC())	// About to start a new instruction.
		{
			pc = pi1541.m6502.GetPC();
			// See if the emulated cpu is executing CD:_ (ie back out of emulated image)
			if (pc == SNOOP_CD_CBM || 
				pc == SNOOP_CD_JIFFY_BOTH || 
				pc == SNOOP_CD_JIFFY_BOTH_V6_00 || 
				(pc == SNOOP_CD_JIFFY_DRIVEONLY && 
					(roms.GetHash() != 0x9eef0d97) && // don't know which rom this is but it doesn't have the CD_ code at the same place as the other roms so we need to ignore it otherwise we get false positives when running this rom. dos1541 needs a workaround for this.
					(roms.GetHash() != 0x64a2ddd6))) // dos1541 needs a workaround as Acc show 0's inbetween collecting the CD:_ commmand
			{
				if (Snoop(pi1541.m6502.GetA(), sizeof(snoopBackCommand)))
				{
					exitCyclesRemaining = 40000;
					DEBUG_LOG("%s: Snoop command detected, exiting in %d cycles.", __FUNCTION__, exitCyclesRemaining);
				}
			}
			else if (options.GetAutoJiffy() && !standardTransferDetected)
			{
				if (pc == 0xF67F && !jiffyHostDetected)
				{
					jiffyHostDetected = true;
					//DEBUG_LOG("%s: JiffyDOS host handshake accepted", __FUNCTION__);
					roms.currentROMIndex = 0; // Set to the first ROM when JiffyDOS host is detected
					fileBrowser->ShowDeviceAndROM(roms.GetSelectedROMName());
				}
				else if (pc == 0xE787 && !jiffyFastDetected)
				{
					jiffyFastDetected = true;
					//DEBUG_LOG("%s: JiffyDOS fast transfer active", __FUNCTION__);
					roms.currentROMIndex = 0; // Set to the first ROM when JiffyDOS host is detected
					fileBrowser->ShowDeviceAndROM(roms.GetSelectedROMName());
				}
				else if (pc == 0xE918 && !standardTransferDetected)
				{
					standardTransferDetected = true;
					//DEBUG_LOG("%s: conventional IEC transfer active", __FUNCTION__);
					roms.currentROMIndex = 1; // Set to the ROM2 when conventional IEC transfer is detected
					fileBrowser->ShowDeviceAndROM(roms.GetSelectedROMName());
				}
			}
		}
		if (exitCyclesRemaining > 0)
		{
			exitCyclesRemaining--;
			if (exitCyclesRemaining == 0)
			{
				emulating = IEC_COMMANDS;
				exitReason = EXIT_CD;
			}
		}
		pi1541.m6502.Step();	// If the CPU reads or writes to the VIA then clk and data can change

		//To artificialy delay the outputs later into the phi2's cycle (do this on future Pis that will be faster and perhaps too fast)
		//read32(ARM_SYSTIMER_CLO);	//Each one of these is > 100ns
		//read32(ARM_SYSTIMER_CLO);
		//read32(ARM_SYSTIMER_CLO);

//		iec_bus->ReadEmulationMode1541();
		if (refreshOutsAfterCPUStep)
			iec_bus->RefreshOuts1541();	// Now output all outputs.
		iec_bus->OutputLED = pi1541.drive.IsLEDOn();

		if (iec_bus->OutputLED ^ oldLED)
		{
			SetACTLed(iec_bus->OutputLED);
			oldLED = iec_bus->OutputLED;
			iec_bus->RefreshOutLED(); /*FCP*/
		}


		// Do head moving sound
		unsigned char headDir = pi1541.drive.GetLastHeadDirection();
		if (headDir != oldHeadDir)	// Need to start a new sound?
		{
			oldHeadDir = headDir;
			if (playsound > 0)
			{
				headSoundCounter = headSoundCounterDuration;
				headSoundFreqCounter = headSoundFreq;
			}
			else
			{
#if not defined(EXPERIMENTALZERO)
				PlaySoundDMA(playsound);
#endif
			}
		}

		iec_bus->ReadGPIOUserInput(true);

		// Other core will check the uart (as it is slow) (could enable uart irqs - will they execute on this core?)
#if not defined(EXPERIMENTALZERO)
		inputMappings->CheckKeyboardEmulationMode(numberOfImages, numberOfImagesMax);
#endif
		inputMappings->CheckButtonsEmulationMode();

		bool exitEmulation;
		bool panelNextDisk = false;

#if defined(CMDHD_SUPPORT)
		if (PanelLayout())
		{
			// Same as the CMD HD: only the exit button leaves, ENTER does not.
			// Held for a second it inserts the next selected image instead.
			exitEmulation = PanelExitButton(numberOfImages > 1, panelNextDisk);
#if not defined(EXPERIMENTALZERO) // review later
			exitEmulation |= inputMappings->KeyboardEscape();
#endif
		}
		else
#endif
			exitEmulation = inputMappings->Exit();
		bool exitDoAutoLoad = inputMappings->AutoLoad();
#if defined(CMDHD_SUPPORT)
		{
			if (options.GetCMDUI() && PanelButtons(false))
			{
				pi1541.FullReset();
				for (int c = 0; c < FAST_BOOT_CYCLES; ++c)
				{
					iec_bus->ReadEmulationMode1541();
					pi1541.m6502.SYNC();
					pi1541.m6502.Step();
					pi1541.Update();
				}
				continue;
			}
		}
#endif
		// We have now output so HERE is where the next phi2 cycle starts.
		pi1541.Update();


		bool reset = iec_bus->IsReset();
		if (reset)
			resetCount++;
		else
			resetCount = 0;
#if defined(__CIRCLE__)
extern bool webserver_upload;
		if (webserver_upload)
		{
			DEBUG_LOG("%s: webserver upload done.", __FUNCTION__);
			webserver_upload = false;
			exitDoAutoLoad = true;
		}
extern char mount_img[256];
extern int mount_new;
		if (mount_new)
		{
			DEBUG_LOG("%s: mount_img = '%s'", __FUNCTION__, mount_img);
			emulating = IEC_COMMANDS;
			exitEmulation = true;
		}
#endif		
		if ((emulating == IEC_COMMANDS) || (resetCount > 10) || exitEmulation || exitDoAutoLoad)
		{
			if (reset)
				exitReason = EXIT_RESET;
			if (exitEmulation)
				exitReason = EXIT_KEYBOARD;
			if (exitDoAutoLoad)
				exitReason = EXIT_AUTOLOAD;
		}
#if defined(RPI2)
		do  // Sync to the 1MHz clock
		{
			asm volatile ("mrc p15,0,%0,c9,c13,0" : "=r" (ctAfter));
		} while ((ctAfter - ctBefore) < clockCycles1MHz);
#else
		do	// Sync to the 1MHz clock
		{
#if defined (__CIRCLE__)
			ctAfter = Kernel.get_clock_ticks();
#elif defined(__PICO2__)
			ctAfter = time_us_32();
#elif defined(ESP32)			
			ctAfter = get_ticks();
#else
			ctAfter = read32(ARM_SYSTIMER_CLO);
#endif	
			unsigned ct = ctAfter - ctBefore;
			if (ct > 1)
			{
				// If this ever occurs then we have taken too long (ie >1us) and lost a cycle.
				// Cycle accuracy is now in jeopardy. If this occurs during critical communication loops then emulation can fail!
#if defined(__PICO2__) || defined(ESP32)
				DEBUG_LOG("%s: ! ct = %d\n", __FUNCTION__, ct);
#endif				
				//delay(1000 * 10);
				//sprintf(tempBuffer, "-%d-", ct);
				//DisplayMessage(0, 20, true, tempBuffer, RGBA(255, 255, 255, 255), RGBA(0,0,0,0));
			}
		} while (ctAfter == ctBefore);
#endif
		ctBefore = ctAfter;
		
		if (!refreshOutsAfterCPUStep)
		{
			iec_bus->ReadEmulationMode1541();
			iec_bus->RefreshOuts1541();	// Now output all outputs.
		}

		if ((playsound > 0) && headSoundCounter > 0)
		{
			headSoundFreqCounter--;		// Continue updating a GPIO non DMA sound.
			if (headSoundFreqCounter <= 0)
			{
				headSoundFreqCounter = headSoundFreq;
				headSoundCounter -= headSoundFreq * 8;
				if (headSoundCounter <= 0)
					iec_bus->OutputSound = 0;
				else
					iec_bus->OutputSound = !iec_bus->OutputSound;
				iec_bus->RefreshOutSound(); /*FCP*/
			}
		}

		if (numberOfImages > 1)
		{
#if !defined (CMDHD_SUPPORT)
			bool nextDisk = inputMappings->NextDisk();
			bool prevDisk = inputMappings->PrevDisk();
#else
			// With the front panel layout the buttons are taken, so: PAGE UP /
			// PAGE DOWN on a keyboard, or the exit button held (next image).
			// (prevDisk is the one that goes to the next image in the caddy.)
			bool nextDisk = PanelLayout() ? inputMappings->KeyboardNextDisk() : inputMappings->NextDisk();
			bool prevDisk = PanelLayout() ? (panelNextDisk || inputMappings->KeyboardPrevDisk()) : inputMappings->PrevDisk();
#endif
			if (nextDisk)
			{
				pi1541.drive.Insert(diskCaddy.PrevDisk());
#if defined(EXPERIMENTALZERO)
				diskCaddy.Update();
#endif
#if defined(__CIRCLE__)
				if (options.GetHeadLess())
					diskCaddy.Update();
#endif
			}
			else if (prevDisk)
			{
				pi1541.drive.Insert(diskCaddy.NextDisk());
#if defined(EXPERIMENTALZERO)
				diskCaddy.Update();
#endif
#if defined(__CIRCLE__)
				if (options.GetHeadLess())
					diskCaddy.Update();
#endif
			}
#if not defined(EXPERIMENTALZERO)
			else if (inputMappings->directDiskSwapRequest != 0)
			{
				for (caddyIndex = 0; caddyIndex < numberOfImagesMax; ++caddyIndex)
				{
					if (inputMappings->directDiskSwapRequest & (1 << caddyIndex))
					{
						DiskImage* diskImage = diskCaddy.SelectImage(caddyIndex);
						if (diskImage && diskImage != pi1541.drive.GetDiskImage())
						{
							pi1541.drive.Insert(diskImage);
							break;
						}
					}
				}
				inputMappings->directDiskSwapRequest = 0;
			}
#endif
		}
	}
	if (options.GetAutoJiffy())
	{
		jiffyHostDetected = jiffyFastDetected = standardTransferDetected = false;
		roms.currentROMIndex = 0;
		fileBrowser->ShowDeviceAndROM(roms.GetSelectedROMName());
	}

	return exitReason;
}


#if defined(PI1571SUPPORT)
// The 1571 (Pi1571.cpp): its own loop, like the 1581, so the 1541 loop
// carries none of it.
EXIT_TYPE __not_in_flash_func(Emulate1571) (FileBrowser* fileBrowser)
{
	EXIT_TYPE exitReason = EXIT_UNKNOWN;
	bool oldLED = false;
#if defined(ESP32)
	uint64_t ctBefore = 0, ctAfter = 0;
#else
	unsigned ctBefore = 0;
	unsigned ctAfter = 0;
#endif	
	int cycleCount = 0;
	unsigned caddyIndex;
	int headSoundCounter = 0;
	int headSoundFreqCounter = 0;
	unsigned char oldHeadDir = 0;
	int resetCount = 0;
	unsigned numberOfImages = diskCaddy.GetNumberOfImages();
	unsigned numberOfImagesMax = numberOfImages;

	if (numberOfImagesMax > 10)
		numberOfImagesMax = 10;

	diskCaddy.Display();

	inputMappings->directDiskSwapRequest = 0;
	// Force an update on all the buttons now before we start emulation mode. 
	iec_bus->ReadBrowseMode();
#ifdef DIAG1571_LOG
	// Diagnostics (SD:/pi1571-diag.txt at exit, /diag1571.html live).
	extern bool g1571Diag;
	void Diag1571Reset();
	g1571Diag = true;
	Diag1571Reset();
	// Cycle counter for the loop profile (diag file).
	asm volatile ("mcr p15,0,%0,c9,c12,0" :: "r" (0b0001));
	asm volatile ("mcr p15,0,%0,c9,c12,1" :: "r" ((1u << 31)));
	extern u32 g1571ProfN[2], g1571ProfMax[2];
	extern u64 g1571Prof[2][6];
	#define PMU1571(v) asm volatile ("mrc p15,0,%0,c9,c13,0" : "=r" (v))
#else
	#define PMU1571(v)
#endif /* DIAG1571_LOG */
	u32 uiDiv = 0;
	// The 1571 also drives SRQ (fast serial clock), so it uses the 1581's
	// output function, which includes SRQ.
	pi1571.m6502.SetBusFunctions(read6502_1571, write6502_1571);

	iec_bus->VIA = &pi1571.VIA[0];
	iec_bus->port = pi1571.VIA[0].GetPortB();
	pi1571.Reset();	// will call iec_bus->Reset();

	iec_bus->LetSRQBePulledHigh();

	//resetWhileEmulating = false;
	selectedViaIECCommands = false;

	// Quickly get through the 1571's self test code.
	// This will make the emulated 1571 responsive to commands asap.
	// During this time we don't need to set outputs.

	while (cycleCount < FAST_BOOT_CYCLES)
	{
		iec_bus->ReadEmulationMode1571();

		pi1571.m6502.SYNC();

		pi1571.m6502.Step();

		pi1571.Update();

		cycleCount++;
	}
#if defined(__PICO2__)	
	overclock(312000);
#endif	
	
	// Self test code done. Begin realtime emulation.
	while (exitReason == EXIT_UNKNOWN)
	{

#if defined(RPI2)
	asm volatile ("mrc p15,0,%0,c9,c13,0" : "=r" (ctBefore));
#else
#if defined(__CIRCLE__)
	ctBefore = Kernel.get_clock_ticks();
#elif defined(__PICO2__)
	ctBefore = time_us_32();
#elif defined(ESP32)
	ctBefore = get_ticks();
#else
	ctBefore = read32(ARM_SYSTIMER_CLO);
#endif	
#endif
#ifdef DIAG1571_LOG
		u32 pt0 = 0, pt1 = 0, pt2 = 0, pt3 = 0, pt4 = 0, pt5 = 0;
		PMU1571(pt0);
#endif /* DIAG1571_LOG */
		iec_bus->ReadEmulationMode1571();
#ifdef DIAG1571_LOG
		{
			u32 ptR; PMU1571(ptR);
			extern u64 g1571Sub[2][10];
			g1571Sub[pi1571.fast2MHz ? 1 : 0][8] += ptR - pt0;
		}
#endif /* DIAG1571_LOG */

		pi1571.m6502.SYNC();
		pi1571.m6502.Step();	// If the CPU reads or writes to the VIA then clk and data can change
		PMU1571(pt1);

		//To artificialy delay the outputs later into the phi2's cycle (do this on future Pis that will be faster and perhaps too fast)
		//read32(ARM_SYSTIMER_CLO);	//Each one of these is > 100ns
		//read32(ARM_SYSTIMER_CLO);
		//read32(ARM_SYSTIMER_CLO);

//		iec_bus->ReadEmulationMode1571();
		iec_bus->RefreshOuts1581();	// Now output all outputs.
		iec_bus->OutputLED = pi1571.drive.IsLEDOn();

		if (iec_bus->OutputLED ^ oldLED)
		{
			SetACTLed(iec_bus->OutputLED);
			oldLED = iec_bus->OutputLED;
			iec_bus->RefreshOutLED(); /*FCP*/
		}


		// Do head moving sound
		unsigned char headDir = pi1571.drive.GetLastHeadDirection();
		if (headDir != oldHeadDir)	// Need to start a new sound?
		{
			oldHeadDir = headDir;
			if (playsound > 0)
			{
				headSoundCounter = headSoundCounterDuration;
				headSoundFreqCounter = headSoundFreq;
			}
			else
			{
#if not defined(EXPERIMENTALZERO)
				PlaySoundDMA(playsound);
#endif
			}
		}

		PMU1571(pt2);
		// The 1571 loop barely fits in its microsecond: look at the buttons
		// and keyboard only every 4th microsecond (every 16th at 2 MHz).
		// At 1 MHz a C128 without JiffyDOS clocks bits with a 17 us window,
		// and an overrunning loop missed them (device not present).
		// (The disk swap below follows the same rhythm.)
		bool uiRan = ((++uiDiv & (pi1571.fast2MHz ? 15 : 3)) == 0);
		IEC_Bus::buttonStep = pi1571.fast2MHz ? 16 : 4;
		bool exitEmulation = false;
		bool panelNextDisk = false;
		bool exitDoAutoLoad = false;
		if (uiRan)
		{
#ifdef DIAG1571_LOG
			{
				extern volatile bool g1571DumpRequest;
				if (g1571DumpRequest)
				{
					g1571DumpRequest = false;
					{
						int Diag1571Format(char *text, int size);
						char *dump = g1571DiagText;
						int n = Diag1571Format(dump, G1571_DIAG_TEXT);
						if (n > (int)G1571_DIAG_TEXT)
							n = G1571_DIAG_TEXT;
						FIL fp;
						UINT written;
						if (f_open(&fp, "SD:/pi1571-diag-now.txt", FA_CREATE_ALWAYS | FA_WRITE) == FR_OK)
						{
							f_write(&fp, dump, n, &written);
							f_close(&fp);
						}
						void Diag1571ResetTiming();
						Diag1571ResetTiming();
					}
				}
			}
#endif /* DIAG1571_LOG */
			iec_bus->ReadGPIOUserInput(true);

			// Other core will check the uart (as it is slow) (could enable uart irqs - will they execute on this core?)
#if not defined(EXPERIMENTALZERO)
			inputMappings->CheckKeyboardEmulationMode(numberOfImages, numberOfImagesMax);
#endif
			inputMappings->CheckButtonsEmulationMode();

#if defined(CMDHD_SUPPORT)
			if (PanelLayout())
			{
				// Same as the CMD HD: only the exit button leaves, ENTER does not.
				// Held for a second it inserts the next selected image instead.
				exitEmulation = PanelExitButton(numberOfImages > 1, panelNextDisk);
#if not defined(EXPERIMENTALZERO) // review later
				exitEmulation |= inputMappings->KeyboardEscape();
#endif
			}
			else
#endif
				exitEmulation = inputMappings->Exit();
			exitDoAutoLoad = inputMappings->AutoLoad();
#if defined(CMDHD_SUPPORT)
			{
				if (options.GetCMDUI() && PanelButtons(false))
				{
					pi1571.FullReset();
					for (int c = 0; c < FAST_BOOT_CYCLES; ++c)
					{
						iec_bus->ReadEmulationMode1571();
						pi1571.m6502.SYNC();
						pi1571.m6502.Step();
						pi1571.Update();
					}
					continue;
				}
			}
#endif
		} // uiRan
		PMU1571(pt3);
		// We have now output so HERE is where the next phi2 cycle starts.
		pi1571.Update();
		PMU1571(pt4);
#ifdef DIAG1571_LOG
		pt5 = pt4;
#endif /* DIAG1571_LOG */		
		bool second = pi1571.fast2MHz;
		if (second)
		{
			// 2 MHz: a second CPU cycle in this microsecond. The disk
			// (drive.Update) keeps its real speed; VIAs and CIA follow the CPU.
			// The bus is read and written once per microsecond only: a
			// second GPIO round trip here made the loop overrun its
			// microsecond on a Pi 3 (missing the C128's SRQ clock edges).
			pi1571.m6502.SYNC();
			pi1571.m6502.Step();
			pi1571.UpdateSecondCycle();
			PMU1571(pt5);
		}
#ifdef DIAG1571_LOG
		{
			int m = second ? 1 : 0;
			g1571Prof[m][0] += pt1 - pt0;
			g1571Prof[m][1] += pt2 - pt1;
			g1571Prof[m][2] += pt3 - pt2;
			g1571Prof[m][3] += pt4 - pt3;
			g1571Prof[m][4] += pt5 - pt4;
			g1571Prof[m][5] += pt5 - pt0;
			g1571ProfN[m]++;
			if (pt5 - pt0 > g1571ProfMax[m]) g1571ProfMax[m] = pt5 - pt0;
		}
#endif /* DIAG1571_LOG */
		bool reset = iec_bus->IsReset();
		if (reset)
			resetCount++;
		else
			resetCount = 0;
#if defined(__CIRCLE__)
extern bool webserver_upload;
		if (webserver_upload)
		{
			DEBUG_LOG("%s: webserver upload done.", __FUNCTION__);
			webserver_upload = false;
			exitDoAutoLoad = true;
		}
extern char mount_img[256];
extern int mount_new;
		if (mount_new)
		{
			DEBUG_LOG("%s: mount_img = '%s'", __FUNCTION__, mount_img);
			emulating = IEC_COMMANDS;
			exitEmulation = true;
		}
#endif		
		if ((emulating == IEC_COMMANDS) || (resetCount > 10) || exitEmulation || exitDoAutoLoad)
		{
			if (reset)
				exitReason = EXIT_RESET;
			if (exitEmulation)
				exitReason = EXIT_KEYBOARD;
			if (exitDoAutoLoad)
				exitReason = EXIT_AUTOLOAD;
		}
#if defined(RPI2)
		do  // Sync to the 1MHz clock
		{
			asm volatile ("mrc p15,0,%0,c9,c13,0" : "=r" (ctAfter));
		} while ((ctAfter - ctBefore) < clockCycles1MHz);
#else
		do	// Sync to the 1MHz clock
		{
#if defined (__CIRCLE__)
			ctAfter = Kernel.get_clock_ticks();
#elif defined(__PICO2__)
			ctAfter = time_us_32();
#elif defined(ESP32)			
			ctAfter = get_ticks();
#else
			ctAfter = read32(ARM_SYSTIMER_CLO);
#endif	
			unsigned ct = ctAfter - ctBefore;
			if (ct > 1)
			{
				// If this ever occurs then we have taken too long (ie >1us) and lost a cycle.
				// Cycle accuracy is now in jeopardy. If this occurs during critical communication loops then emulation can fail!
#if defined(__PICO2__) || defined(ESP32)
				DEBUG_LOG("%s: ! ct = %d\n", __FUNCTION__, ct);
#endif				
				//delay(1000 * 10);
				//sprintf(tempBuffer, "-%d-", ct);
				//DisplayMessage(0, 20, true, tempBuffer, RGBA(255, 255, 255, 255), RGBA(0,0,0,0));
			}
		} while (ctAfter == ctBefore);
#endif
#ifdef DIAG1571_LOG
		{
			extern u32 g1571Loops, g1571Overruns, g1571Overruns2MHz, g1571MaxCt;
			unsigned loopCt = ctAfter - ctBefore;
			g1571Loops++;
			if (loopCt > 1)
			{
				g1571Overruns++;
				if (pi1571.fast2MHz) g1571Overruns2MHz++;
				if (loopCt > g1571MaxCt) g1571MaxCt = loopCt;
			}
		}
#endif /* DIAG1571_LOG */		
		ctBefore = ctAfter;


		if ((playsound > 0) && headSoundCounter > 0)
		{
			headSoundFreqCounter--;		// Continue updating a GPIO non DMA sound.
			if (headSoundFreqCounter <= 0)
			{
				headSoundFreqCounter = headSoundFreq;
				headSoundCounter -= headSoundFreq * 8;
				if (headSoundCounter <= 0)
					iec_bus->OutputSound = 0;
				else
					iec_bus->OutputSound = !iec_bus->OutputSound;
				iec_bus->RefreshOutSound(); /*FCP*/
			}
		}

		if (uiRan && numberOfImages > 1)
		{
#if !defined (CMDHD_SUPPORT)
			bool nextDisk = inputMappings->NextDisk();
			bool prevDisk = inputMappings->PrevDisk();
#else
			// With the front panel layout the buttons are taken, so: PAGE UP /
			// PAGE DOWN on a keyboard, or the exit button held (next image).
			// (prevDisk is the one that goes to the next image in the caddy.)
			bool nextDisk = PanelLayout() ? inputMappings->KeyboardNextDisk() : inputMappings->NextDisk();
			bool prevDisk = PanelLayout() ? (panelNextDisk || inputMappings->KeyboardPrevDisk()) : inputMappings->PrevDisk();
#endif
			if (nextDisk)
			{
				pi1571.swapByUser = true;
				pi1571.drive.Insert(diskCaddy.PrevDisk());
#if defined(EXPERIMENTALZERO)
				diskCaddy.Update();
#endif
#if defined(__CIRCLE__)
				if (options.GetHeadLess())
					diskCaddy.Update();
#endif
			}
			else if (prevDisk)
			{
				pi1571.swapByUser = true;
				pi1571.drive.Insert(diskCaddy.NextDisk());
#if defined(EXPERIMENTALZERO)
				diskCaddy.Update();
#endif
#if defined(__CIRCLE__)
				if (options.GetHeadLess())
					diskCaddy.Update();
#endif
			}
#if not defined(EXPERIMENTALZERO)
			else if (inputMappings->directDiskSwapRequest != 0)
			{
				for (caddyIndex = 0; caddyIndex < numberOfImagesMax; ++caddyIndex)
				{
					if (inputMappings->directDiskSwapRequest & (1 << caddyIndex))
					{
						DiskImage* diskImage = diskCaddy.SelectImage(caddyIndex);
						if (diskImage && diskImage != pi1571.drive.GetDiskImage())
						{
							pi1571.swapByUser = true;
							pi1571.drive.Insert(diskImage);
							break;
						}
					}
				}
				inputMappings->directDiskSwapRequest = 0;
			}
#endif
		}
	}

	iec_bus->SetFastSerialSRQ(false);
	iec_bus->SetFastSerialData(false);
	iec_bus->RefreshOuts1581();
#ifdef DIAG1571_LOG
	// 1571 diagnostics (test builds): SD:/pi1571-diag.txt
	int Diag1571Format(char *text, int size);
	g1571Diag = false;
	char *text = g1571DiagText;
	int n = Diag1571Format(text, G1571_DIAG_TEXT);
	if (n > (int)G1571_DIAG_TEXT)
		n = G1571_DIAG_TEXT;
	FIL fp;
	UINT written;
	// Keep the two previous logs (a C128 reset also ends the emulation
	// and would overwrite the log of what went wrong).
	f_unlink("SD:/pi1571-diag-2.txt");
	f_rename("SD:/pi1571-diag-1.txt", "SD:/pi1571-diag-2.txt");
	f_rename("SD:/pi1571-diag.txt", "SD:/pi1571-diag-1.txt");
	if (f_open(&fp, "SD:/pi1571-diag.txt", FA_CREATE_ALWAYS | FA_WRITE) == FR_OK)
	{
		f_write(&fp, text, n, &written);
		f_close(&fp);
	}
#endif /* DIAG1571_LOG */
#undef PMU1571

	IEC_Bus::buttonStep = 1; // the browser reads the buttons on every pass
	return exitReason;
}

#endif

#if defined(PI1581SUPPORT)
EXIT_TYPE Emulate1581(FileBrowser* fileBrowser)
{
	EXIT_TYPE exitReason = EXIT_UNKNOWN;
#ifdef DIAG1581_LOG
void F81Reset();
	F81Reset();
#endif // DIAG1581_LOG
	bool oldLED = false;
	unsigned ctBefore = 0;
	unsigned ctAfter = 0;
	int cycleCount = 0;
	unsigned caddyIndex;
	int headSoundCounter = 0;
	int headSoundFreqCounter = 0;
	unsigned int oldTrack = 0;
	int resetCount = 0;
	int exitCyclesRemaining = 0;

	unsigned numberOfImages = diskCaddy.GetNumberOfImages();
	unsigned numberOfImagesMax = numberOfImages;
	if (numberOfImagesMax > 10)
		numberOfImagesMax = 10;

	diskCaddy.Display();

	inputMappings->directDiskSwapRequest = 0;
	// Force an update on all the buttons now before we start emulation mode. 
	iec_bus->ReadBrowseMode();

	DataBusReadFn dataBusRead = read6502_1581;
	DataBusWriteFn dataBusWrite = write6502_1581;
	pi1581.m6502.SetBusFunctions(dataBusRead, dataBusWrite);

	iec_bus->CIA = &pi1581.CIA;
	iec_bus->port = pi1581.CIA.GetPortB();
	pi1581.Reset();	// will call iec_bus->Reset();

#if defined(RPI2)
	asm volatile ("mrc p15,0,%0,c9,c13,0" : "=r" (ctBefore));
#else
#if defined (__CIRCLE__)
	ctBefore = Kernel.get_clock_ticks();
#else
	ctBefore = read32(ARM_SYSTIMER_CLO);
#endif	
#endif

	//resetWhileEmulating = false;
	selectedViaIECCommands = false;

	oldTrack = pi1581.wd177x.GetCurrentTrack();

	while (exitReason == EXIT_UNKNOWN)
	{
		iec_bus->ReadEmulationMode1581();

		for (int cycle2MHz = 0; cycle2MHz < 2; ++cycle2MHz)
		{
			if (pi1581.m6502.SYNC())	// About to start a new instruction.
			{
				pc = pi1581.m6502.GetPC();
				// See if the emulated cpu is executing CD:_ (ie back out of emulated image)
				if (pc == SNOOP_CD_CBM1581 || 
					pc == SNOOP_CD_CBM1581_JIFFY)
				{
					if (Snoop(pi1581.m6502.GetA(), sizeof(snoopBackCommand) - 1))
						exitCyclesRemaining = 40000;
				}
			}

			if (exitCyclesRemaining > 0)
			{
				exitCyclesRemaining--;
				if (exitCyclesRemaining == 0)
				{
					emulating = IEC_COMMANDS;
					exitReason = EXIT_CD;
				}
			}

			pi1581.m6502.Step();
			pi1581.Update();
		}

		iec_bus->RefreshOuts1581();	// Now output all outputs.

		iec_bus->OutputLED = pi1581.IsLEDOn();

		if (iec_bus->OutputLED ^ oldLED)
		{
			SetACTLed(iec_bus->OutputLED);
			oldLED = iec_bus->OutputLED;
			iec_bus->RefreshOutLED(); /*FCP*/
		}


		// Do head moving sound
		unsigned int track = pi1581.wd177x.GetCurrentTrack();
		if (track != oldTrack)	// Need to start a new sound?
		{
			oldTrack = track;
			if (playsound > 0)
			{
				headSoundCounter = headSoundCounterDuration;
				headSoundFreqCounter = headSoundFreq;
			}
			else
			{
#if not defined(EXPERIMENTALZERO)
				PlaySoundDMA(playsound);
#endif
			}
		}

		iec_bus->ReadGPIOUserInput(true);

		// Other core will check the uart (as it is slow) (could enable uart irqs - will they execute on this core?)
#if not defined(EXPERIMENTALZERO)
		inputMappings->CheckKeyboardEmulationMode(numberOfImages, numberOfImagesMax);
#endif
		inputMappings->CheckButtonsEmulationMode();

		bool exitEmulation;
		bool panelNextDisk = false;
#if defined(CMDHD_SUPPORT)
		if (PanelLayout())
		{
			// Same as the CMD HD: only the exit button leaves, ENTER does not.
			// Held for a second it inserts the next selected image instead.
			exitEmulation = PanelExitButton(numberOfImages > 1, panelNextDisk);
#if not defined(EXPERIMENTALZERO) // review later
			exitEmulation |= inputMappings->KeyboardEscape();
#endif
		}
		else
#endif		
			exitEmulation = inputMappings->Exit();
		bool exitDoAutoLoad = inputMappings->AutoLoad();
#if defined(CMDHD_SUPPORT)
		{
			if (options.GetCMDUI() && PanelButtons(true))
			{
				pi1581.FullReset();
				continue;
			}
		}
#endif
		bool reset = iec_bus->IsReset();
		if (reset)
			resetCount++;
		else
			resetCount = 0;
#if defined(__CIRCLE__)
		extern bool webserver_upload;
		if (webserver_upload)
		{
			DEBUG_LOG("%s: webserver upload done.", __FUNCTION__);
			webserver_upload = false;
			exitDoAutoLoad = true;
		}
		extern char mount_img[256];
		extern int mount_new;
		if (mount_new)
		{
			DEBUG_LOG("%s: mount_img = '%s'", __FUNCTION__, mount_img);
			emulating = IEC_COMMANDS;
			exitEmulation = true;
		}
#endif
		if ((emulating == IEC_COMMANDS) || (resetCount > 10) || exitEmulation || exitDoAutoLoad)
		{
			if (reset)
				exitReason = EXIT_RESET;
			if (exitEmulation)
				exitReason = EXIT_KEYBOARD;
			if (exitDoAutoLoad)
				exitReason = EXIT_AUTOLOAD;
		}

#if defined(RPI2)
		do  // Sync to the 1MHz clock
		{
			asm volatile ("mrc p15,0,%0,c9,c13,0" : "=r" (ctAfter));
		} while ((ctAfter - ctBefore) < clockCycles1MHz);
#else
		do	// Sync to the 1MHz clock
		{
#if defined (__CIRCLE__)
			ctAfter = Kernel.get_clock_ticks();
#else
			ctAfter = read32(ARM_SYSTIMER_CLO);
#endif	
			unsigned ct = ctAfter - ctBefore;
			if (ct > 1)
			{
				// If this ever occurs then we have taken too long (ie >1us) and lost a cycle.
				// Cycle accuracy is now in jeopardy. If this occurs during critical communication loops then emulation can fail!
				//DEBUG_LOG("!");
			}
		} while (ctAfter == ctBefore);
#endif
		ctBefore = ctAfter;

		if ((playsound > 0) && headSoundCounter > 0)
		{
			headSoundFreqCounter--;		// Continue updating a GPIO non DMA sound.
			if (headSoundFreqCounter <= 0)
			{
				headSoundFreqCounter = headSoundFreq;
				headSoundCounter -= headSoundFreq * 8;
				if (headSoundCounter <= 0)
					iec_bus->OutputSound = 0;
				else
					iec_bus->OutputSound = !iec_bus->OutputSound;
				iec_bus->RefreshOutSound(); /*FCP*/
			}
		}

		if (numberOfImages > 1)
		{
#if !defined(CMDHD_SUPPORT)
			bool nextDisk = inputMappings->NextDisk();
			bool prevDisk = inputMappings->PrevDisk();
#else
			// With the front panel layout the buttons are taken, so: PAGE UP /
			// PAGE DOWN on a keyboard, or the exit button held (next image).
			// (prevDisk is the one that goes to the next image in the caddy.)
			bool nextDisk = PanelLayout() ? inputMappings->KeyboardNextDisk() : inputMappings->NextDisk();
			bool prevDisk = PanelLayout() ? (panelNextDisk || inputMappings->KeyboardPrevDisk()) : inputMappings->PrevDisk();
#endif			
			if (nextDisk)
			{
				pi1581.Insert(diskCaddy.PrevDisk());
#if defined(EXPERIMENTALZERO)
				diskCaddy.Update();
#endif
#if defined(__CIRCLE__)
				if (options.GetHeadLess())
					diskCaddy.Update();
#endif
			}
			else if (prevDisk)
			{
				pi1581.Insert(diskCaddy.NextDisk());
#if defined(EXPERIMENTALZERO)
				diskCaddy.Update();
#endif
#if defined(__CIRCLE__)
				if (options.GetHeadLess())
					diskCaddy.Update();
#endif
			}
#if not defined(EXPERIMENTALZERO)
			else if (inputMappings->directDiskSwapRequest != 0)
			{
				for (caddyIndex = 0; caddyIndex < numberOfImagesMax; ++caddyIndex)
				{
					if (inputMappings->directDiskSwapRequest & (1 << caddyIndex))
					{
						DiskImage* diskImage = diskCaddy.SelectImage(caddyIndex);
						if (diskImage && diskImage != pi1581.GetDiskImage())
						{
							pi1581.Insert(diskImage);
							break;
						}
					}
				}
				inputMappings->directDiskSwapRequest = 0;
			}
#endif
		}

	}
#ifdef DIAG1581_LOG
	// Fast serial diagnostics (not for merging): read pi1581-diag.txt on a PC.
	{
		int F81Format(char* text, int size);

		static char text[600000];
		int n = F81Format(text, sizeof(text));
		if (n > (int)sizeof(text)) n = sizeof(text);
		FIL fp;
		UINT written;
#if defined(__CIRCLE__)
		if (f_open(&fp, "SD:/pi1581-diag.txt", FA_CREATE_ALWAYS | FA_WRITE) == FR_OK)
#else
		if (f_open(&fp, "pi1581-diag.txt", FA_CREATE_ALWAYS | FA_WRITE) == FR_OK)
#endif
		{
			f_write(&fp, text, n, &written);
			f_close(&fp);
		}
	}
#endif /* DIAG1581_LOG */
	return exitReason;
}
#endif

FileBrowser* fileBrowser;
void __not_in_flash_func(emulator)(void)
{
#if not defined(EXPERIMENTALZERO)
	Keyboard* keyboard = Keyboard::Instance();
#endif
	EXIT_TYPE exitReason = EXIT_UNKNOWN;
	bool emu_running = true;
	roms.lastManualSelectedROMIndex = 0;
	diskCaddy.SetScreen(screen, screenLCD, &roms);
	fileBrowser = new FileBrowser(inputMappings, &diskCaddy, &roms, &globalDeviceID, options.DisplayPNGIcons(), screen, screenLCD, options.ScrollHighlightRate());
	pi1541.Initialise();
#if defined(PI1571SUPPORT)
	pi1571.Initialise();
#endif

	_m_IEC_Commands->SetAutoBootFB128(options.AutoBootFB128());
	_m_IEC_Commands->Set128BootSectorName(options.Get128BootSectorName());
	_m_IEC_Commands->SetLowercaseBrowseModeFilenames(options.LowercaseBrowseModeFilenames());
	_m_IEC_Commands->SetNewDiskType(options.GetNewDiskType());
	_m_IEC_Commands->SetCDSlashSlashToRoot(options.CDSlashSlashToRoot() != 0);

	emulating = IEC_COMMANDS;
	while (emu_running)
	{
		if (emulating == IEC_COMMANDS)
		{
			iec_bus->VIA = 0;
			iec_bus->CIA = 0;
			iec_bus->port = 0;

			iec_bus->Reset();

			iec_bus->LetSRQBePulledHigh();
			iec_bus->WaitMicroSeconds(100);

			roms.ResetCurrentROMIndex();
			fileBrowser->ClearScreen();

			fileBrowserSelectedName = 0;
			fileBrowser->ClearSelections();

			fileBrowser->RefeshDisplay(); // Just redisplay the current folder.
			selectedViaIECCommands = false;

			inputMappings->Reset();
#if not defined(EXPERIMENTALZERO)
			inputMappings->SetKeyboardBrowseLCDScreen(screenLCD && options.KeyboardBrowseLCDScreen());
#endif
			fileBrowser->ShowDeviceAndROM();
#if defined (__CIRCLE__)
			if (usb_mass_update)
			{
				fileBrowser->PopFolder();
				usb_mass_update = false;
			}
#endif
			if (!options.GetDisableSD2IECCommands())
			{
				_m_IEC_Commands->SimulateIECBegin();

				CheckAutoMountImage(exitReason, fileBrowser);

				while (emulating == IEC_COMMANDS)
				{
					IEC_Commands::UpdateAction updateAction = _m_IEC_Commands->SimulateIECUpdate();

					switch (updateAction)
					{
						case IEC_Commands::RESET:
							// undo a SWAP 8/9: the reset moved the others back
							if (globalDeviceID != resetDeviceID || options.GetDeviceID() != resetDeviceID)
							{
								options.SetDeviceID(resetDeviceID);
								fileBrowser->ShowDeviceAndROM();
							}
							if (options.GetOnResetChangeToStartingFolder())
								fileBrowser->DisplayRoot();
							iec_bus->Reset();
							_m_IEC_Commands->SimulateIECBegin();
							CheckAutoMountImage(EXIT_UNKNOWN, fileBrowser);
							break;
						case IEC_Commands::NONE:
							fileBrowser->Update();
							// Check selections made via FileBrowser
							if (fileBrowser->SelectionsMade())
								emulating = BeginEmulating(fileBrowser, fileBrowser->LastSelectionName());
							break;
						case IEC_Commands::IMAGE_SELECTED:
							// Check selections made via IEC commands (like fb64)

							fileBrowserSelectedName = _m_IEC_Commands->GetNameOfImageSelected();

							if (DiskImage::IsLSTExtention(fileBrowserSelectedName))
							{
								if (fileBrowser->SelectLST(fileBrowserSelectedName))
								{
									emulating = BeginEmulating(fileBrowser, fileBrowserSelectedName);
								}
								else
								{
									_m_IEC_Commands->Reset();
									fileBrowserSelectedName = 0;
								}
							}
							else if (DiskImage::IsDiskImageExtention(fileBrowserSelectedName))
							{
								const FILINFO* filInfoSelected = _m_IEC_Commands->GetImageSelected();
								DEBUG_LOG("%s: IEC mounting %s\r\n", __FUNCTION__, filInfoSelected->fname);
								bool readOnly = (filInfoSelected->fattrib & AM_RDO) != 0;

								if (diskCaddy.Insert(filInfoSelected, readOnly))
								{
									emulating = BeginEmulating(fileBrowser, filInfoSelected->fname);
								}
								else
								{
									DEBUG_LOG("%s: no mount\r\n", __FUNCTION__);
									_m_IEC_Commands->MountFailed();
									fileBrowserSelectedName = 0;
								}
							}
							else
							{
								fileBrowserSelectedName = 0;
							}

							if (fileBrowserSelectedName == 0)
								_m_IEC_Commands->Reset();

							selectedViaIECCommands = true;
							break;
						case IEC_Commands::DIR_PUSHED:
							fileBrowser->FolderChanged();
							break;
						case IEC_Commands::POP_DIR:
							fileBrowser->PopFolder();
							break;
						case IEC_Commands::POP_TO_ROOT:
							fileBrowser->DisplayRoot();
							break;
						case IEC_Commands::REFRESH:
							fileBrowser->FolderChanged();
							break;
						case IEC_Commands::DEVICEID_CHANGED:
							//DEBUG_LOG("DECIVEID_CHANGED\r\n");
							GlobalSetDeviceID( _m_IEC_Commands->GetDeviceId() );
							fileBrowser->ShowDeviceAndROM();
							continue;
							break;
						case IEC_Commands::DEVICE_SWITCHED:
							//DEBUG_LOG("DECIVE_SWITCHED\r\n");
							fileBrowser->DeviceSwitched();
							continue;
							break;
						default:
							break;
					}
#if defined(__CIRCLE__)
extern char mount_img[256];
extern char mount_path[256];
extern int mount_new;
					FILINFO fi;
					if (mount_new)
					{
						if (mount_new == 10)	// 10 == exit emulator
						{
							emu_running = false;
							DEBUG_LOG("%s: ending emulator stopped on user request", __FUNCTION__);
							mount_new = 0;
							emulating = NONE;
							break;
						}
						DEBUG_LOG("%s: webserver requests to mount in dir '%s' img '%s'", __FUNCTION__, mount_path, mount_img);
						char *t = strchr(mount_path, ':');
						if (t)
						{
							int r;
							char tt;
							t++;
							tt = *t;
							if ((r = f_chdrive(mount_path)) != FR_OK)
								DEBUG_LOG("%s: f_chdrive to '%s' failed with %d", __FUNCTION__, mount_path, r);
							*t = tt;
						}
						else
						{
							DEBUG_LOG("%s: mount_path '%s' has no drive specifier!", __FUNCTION__, mount_path);
						}	
						if (f_chdir(mount_path) != FR_OK)
							DEBUG_LOG("%s: chdir to '%s' failed", __FUNCTION__, mount_path);
						else if (mount_new == 1)
						{

							fileBrowser->FolderChanged();
							if (DiskImage::IsDiskImageCMDHDExtention(mount_img))
							{
								fileBrowser->SetSelectedDHD(mount_img, false);
								fileBrowser->Update();
								emulating = BeginEmulating(fileBrowser, mount_img);
							}
							else
							{
								strncpy(fi.fname, mount_img, 255);
								if (diskCaddy.Insert(&fi, false))
								{
									fileBrowser->Update();
									emulating = BeginEmulating(fileBrowser, mount_img);
								}
							}
						}
						else if (mount_new == 2)/* .LST */
						{
							fileBrowser->FolderChanged();
							if (fileBrowser->SelectLST(mount_img))
								fileBrowser->SetSelectionsMade(true);
						}
						mount_new = 0;
					}
#endif
					usDelay(1);
				}
			}
			else
			{
				// Browse mode is off: stay silent on the bus, as if the drive
				// were switched off, until an image is chosen. The buttons are
				// only sampled by ReadBrowseMode, which SimulateIECUpdate would
				// normally call, so do it here or they never respond. Auto
				// mounting has to happen here as well for the same reason.
				CheckAutoMountImage(exitReason, fileBrowser);
				bool wasReset = false;
				while (emulating == IEC_COMMANDS)
				{
					iec_bus->ReadBrowseMode();
					bool inReset = iec_bus->IsReset();
					if (wasReset && !inReset)
					{
						// The reset put the other drives back on their own
						// numbers: undo a SWAP 8/9 here too.
						if (globalDeviceID != resetDeviceID || options.GetDeviceID() != resetDeviceID)
						{
							options.SetDeviceID(resetDeviceID);
							fileBrowser->ShowDeviceAndROM();
						}
						if (options.GetOnResetChangeToStartingFolder())
							fileBrowser->DisplayRoot();
						CheckAutoMountImage(EXIT_RESET, fileBrowser);
					}
					wasReset = inReset;
#if defined(__CIRCLE__)
					extern char mount_img[256];
					extern char mount_path[256];
					extern int mount_new;
					FILINFO fi;
					if (mount_new)
					{
						DEBUG_LOG("%s: webserver requests to mount in dir '%s' img '%s'", __FUNCTION__, mount_path, mount_img);
						char *t = strchr(mount_path, ':');
						if (t)
						{
							int r;
							char tt;
							t++;
							tt = *t;
							if ((r = f_chdrive(mount_path)) != FR_OK)
								DEBUG_LOG("%s: f_chdrive to '%s' failed with %d", __FUNCTION__, mount_path, r);
							*t = tt;
						}
						else
						{
							DEBUG_LOG("%s: mount_path '%s' has no drive specifier!", __FUNCTION__, mount_path);
						}
						if (f_chdir(mount_path) != FR_OK)
							DEBUG_LOG("%s: chdir to '%s' failed", __FUNCTION__, mount_path);
						else if (mount_new == 1)
						{

							fileBrowser->FolderChanged();
							if (DiskImage::IsDiskImageCMDHDExtention(mount_img))
							{
								fileBrowser->SetSelectedDHD(mount_img, false);
								fileBrowser->Update();
								emulating = BeginEmulating(fileBrowser, mount_img);
							}
							else
							{
								strncpy(fi.fname, mount_img, 255);
								if (diskCaddy.Insert(&fi, false))
								{
									fileBrowser->Update();
									emulating = BeginEmulating(fileBrowser, mount_img);
								}
							}
						}
						else if (mount_new == 2) /* .LST */
						{
							fileBrowser->FolderChanged();
							fileBrowser->SelectLST(mount_img);
							if (fileBrowser->SelectLST(mount_img))
								fileBrowser->SetSelectionsMade(true);
						}
						mount_new = 0;
					}
#endif
					fileBrowser->Update();
					if (fileBrowser->SelectionsMade())
						emulating = BeginEmulating(fileBrowser, fileBrowser->LastSelectionName());
					usDelay(1);
				}
			}
		}
		else
		{
			const bool leftDrive = (emulating == EMULATING_1541 || emulating == EMULATING_1571 || emulating == EMULATING_1581);
			if (emulating == EMULATING_1541)
				exitReason = Emulate1541(fileBrowser);
#if defined(PI1571SUPPORT)
			else if (emulating == EMULATING_1571)
				exitReason = Emulate1571(fileBrowser);
#endif
#if defined(PI1581SUPPORT)
			else if (emulating == EMULATING_1581)
				exitReason = Emulate1581(fileBrowser);
#endif
#if defined(CMDHD_SUPPORT)
			else if (emulating == EMULATING_CMDHD)
			{
				cmdhdOwnDevice = 0;
				exitReason = EmulateCMDHD(fileBrowser);
				u8 hdNow = piCMDHD.GetDeviceNumber();	// before Eject, from HDOS's RAM
				piCMDHD.Eject();
				fileBrowser->SetSelectedDHD(nullptr, false);
				// Leaving the CMD HD after one of its SWAPs: the other drive
				// has the HD's number. Give it its own back, as for our own
				// swap below - unless a bus reset already did.
				u8 hdOwn = cmdhdOwnDevice;
				if (exitReason != EXIT_RESET && hdOwn && hdNow >= 4 && hdNow != 30 && hdNow != hdOwn
					&& IECSetupHardware())
				{
					SWAPLOG("[left the CMD HD on %u (its own number %u): the drive on %u gets %u back]\r\n",
						(unsigned)hdNow, (unsigned)hdOwn, (unsigned)hdOwn, (unsigned)hdNow);
					for (int i = 0; i < 40; ++i)
					{
						if (MoveOtherDrive(hdOwn, hdNow) || !swapBusy)
							break;
						IECDelayUs(50000);
					}
				}
			}
#endif
			DEBUG_LOG("%s: Exited emulation %d\r\n", __FUNCTION__, exitReason);
#if defined(CMDHD_SUPPORT)			
			SWAPLOG("[left emulation, reason %d (%s), device %u]\r\n", (int)exitReason,
				exitReason == EXIT_RESET ? "bus reset" : exitReason == EXIT_KEYBOARD ? "exit button" : "other",
				(unsigned)globalDeviceID);
			// A bus reset puts the other drives back on their own numbers,
			// so undo a SWAP 8 as well or two drives answer as 8.
			if (exitReason == EXIT_RESET && (globalDeviceID != resetDeviceID || options.GetDeviceID() != resetDeviceID))
			{
				options.SetDeviceID(resetDeviceID);
				SWAPLOG("  swap undone, back to %u\r\n", (unsigned)globalDeviceID);
			}
			else if (leftDrive && globalDeviceID != (u8)options.GetDeviceID())
			{
				// Our drive goes away (another image, the CMD HD, the browser):
				// like switching a drive off, so give the other drive its
				// number back - otherwise it stays on ours and nothing is on
				// 8. If the computer holds the bus, keep trying for 2s.
				const u8 own = (u8)options.GetDeviceID();
				SWAPLOG("  leaving the drive: undoing the swap\r\n");
				// A program that holds CLK (GEOS, a turbo loader waiting for
				// data) keeps the bus busy for as long as it runs. Each try
				// waits 0.5 s for the bus, so give up after 3: 40 tries made
				// EXIT take about 22 s.
				for (int i = 0; i < 3 && globalDeviceID != own; ++i)
				{
					DriveSwapRaw(globalDeviceID);	// the drive on our own number takes its number back
					if (globalDeviceID == own || !swapBusy)
						break;
					IECDelayUs(50000);
				}
				if (globalDeviceID != own)
				{
					SWAPLOG("  could not give the number back, the other drive stays put\r\n");
					GlobalSetDeviceID(own);
				}
			}
			SwapLogWrite();
#endif			
#ifdef HEAP_DEBUG
			CMemorySystem::DumpStatus();
#endif	

			// Clearing the caddy now
			//	- will write back all changed/dirty/written to disk images now
#if defined(CMDHD_SUPPORT)
			SWAPLOG("  taking the screen lock\r\n");
			SwapLogWrite();
#endif
#if not defined(EXPERIMENTALZERO)
			// LCD LOCK: protect the caddy save/clear sequence.
			// Not for ever: a lock that is never given back hung the whole Pi
			// here (network too). Log who has it and carry on.
			bool screenLocked = true;
			{
				u32 t0 = read32(ARM_SYSTIMER_CLO);
				while (screenLockSite && (read32(ARM_SYSTIMER_CLO) - t0) < 2000000)
					;
				if (screenLockSite)
					screenLocked = false;
				else
					core0RefreshingScreen.Acquire();
			}
			if (screenLocked)
				ScreenLockTaken(__LINE__);
#if defined(CMDHD_SUPPORT)
			else
			{
				SWAPLOG("  SCREEN LOCK NOT FREE: held at line %u (core %u), going on without it\r\n",
					(unsigned)(screenLockSite & 0xffffff), (unsigned)(screenLockSite >> 24));
				SwapLogWrite();
			}
#endif
#endif
#if defined(CMDHD_SUPPORT)
			SWAPLOG("  screen lock taken, emptying the caddy\r\n");
			SwapLogWrite();
#endif
			bool caddyWasDirty = diskCaddy.Empty();
#if not defined(EXPERIMENTALZERO)
			// LCD LOCK: release before waiting for IEC reset or refreshing
			// the browser; both can outlive or recursively use this lock.
			if (screenLocked)
			{
				ScreenLockTaken(0);
				core0RefreshingScreen.Release();
			}
#endif
			if (caddyWasDirty)
				iec_bus->WaitMicroSeconds(2 * 1000000);
#if defined(CMDHD_SUPPORT)
			SWAPLOG("  caddy emptied, waiting for the reset to end\r\n");
			SwapLogWrite();
#endif
			iec_bus->WaitUntilReset();
			emulating = IEC_COMMANDS;
#if defined(CMDHD_SUPPORT)
			SWAPLOG("  reset over, waiting for the buttons\r\n");
			SwapLogWrite();
#endif
	
			if ((exitReason == EXIT_RESET) && (options.GetOnResetChangeToStartingFolder() || selectedViaIECCommands))
				fileBrowser->DisplayRoot(); // TO CHECK

			inputMappings->WaitForClearButtons();
#if defined(CMDHD_SUPPORT)
			SWAPLOG("  buttons clear, back to the browser\r\n");
			SwapLogWrite();
#endif

		}
	}
	delete fileBrowser;
}

//static void MouseHandler(unsigned nButtons,
//	int nDisplacementX,		// -127..127
//	int nDisplacementY)		// -127..127
//{
//	DEBUG_LOG("Mouse: %x %d %d\r\n", nButtons, nDisplacementX, nDisplacementY);
//}

#if defined(HAS_MULTICORE) && !defined(__CIRCLE__)
extern "C" 
{
	void run_core() 
	{
		enable_MMU_and_IDCaches();
		_enable_unaligned_access();

		DEBUG_LOG("%s: emulator running on core %d\r\n", __FUNCTION__, _get_core());
		emulator();
	}
}
static void start_core(int core, func_ptr func)
{
	write32(0x4000008C + 0x10 * core, (unsigned int)func);
	__asm ("SEV");	// and wake it up.
}
#endif

#if defined(CMDHD_SUPPORT)
// Load the CMD HD boot ROM. Accepts 16K images and 32K dumps (which contain
// the 16K image twice).
static bool AttemptToLoadROMCMDHD(const char* ROMName)
{
	FIL fp;
	static unsigned char bootROM[0x8000];

	char ROMName2[256] = "/roms/";

	if (ROMName[0] != '/')	// not a full path, prepend /roms/
		strncat (ROMName2, ROMName, 240);
	else
		ROMName2[0] = 0;

	if ( (FR_OK == f_open(&fp, ROMName, FA_READ))
		|| (FR_OK == f_open(&fp, ROMName2, FA_READ)) )
	{
		u32 bytesRead;
		SetACTLed(true);
		f_read(&fp, bootROM, sizeof(bootROM), &bytesRead);
		SetACTLed(false);
		f_close(&fp);

		if (piCMDHD.SetROM(bootROM, bytesRead))
		{
			strncpy(cmdhdRomName, ROMName, sizeof(cmdhdRomName) - 1);
			DEBUG_LOG("%s: Opened CMD HD boot ROM %s (%d bytes)\r\n", __FUNCTION__, cmdhdRomName, bytesRead);
			return true;
		}
		DEBUG_LOG("%s: CMD HD boot ROM %s has the wrong size (%d bytes; expected 16384 or 32768)\r\n", __FUNCTION__, ROMName, bytesRead);
		return false;
	}
	else
	{
		DEBUG_LOG("%s: COULD NOT OPEN ROM FILE;- %s!\r\n", __FUNCTION__, ROMName);
		return false;
	}
}
#endif

static bool AttemptToLoadROM(const char* ROMName, int index)
{
	FIL fp;
	FRESULT res;
	u32 widthText, heightText;
	u32 widthScreen = screen->Width();
	u32 heightScreen = screen->Height();
	u32 xpos, ypos;

	char ROMName2[256] = "/roms/";

	if (ROMName[0] != '/')	// not a full path, prepend /roms/
		strncat (ROMName2, ROMName, 240);
	else
		ROMName2[0] = 0;

	if ( (FR_OK == f_open(&fp, ROMName, FA_READ))
		|| (FR_OK == f_open(&fp, ROMName2, FA_READ)) )
	{
		u32 hash;
		UINT bytesRead;

		screen->Clear(COLOUR_BLACK);
		snprintf(tempBuffer, tempBufferSize, "Loading ROM %s\r\n", ROMName);
		screen->MeasureText(false, tempBuffer, &widthText, &heightText);
		xpos = (widthScreen - widthText) >> 1;
		ypos = (heightScreen - heightText) >> 1;
		screen->PrintText(false, xpos, ypos, tempBuffer, COLOUR_WHITE, COLOUR_RED);

		SetACTLed(true);
		f_read(&fp, roms.ROMImages[index], ROMs::ROM_SIZE, &bytesRead);
		if ((bytesRead == 0x4000) || (bytesRead == 0x8000))
		 	roms.ROMMask[index] = bytesRead - 1;
		else
		{
			roms.ROMMask[index] = ROMs::ROM_SIZE - 1;
			DEBUG_LOG("%s: ROM size read %d may not be valid for 1541 ROMs!", __FUNCTION__, bytesRead);
		}

		DEBUG_LOG("%s: ROM size %d, mask set to 0x%04x", __FUNCTION__, bytesRead, roms.ROMMask[index]);
		hash = HashBuffer(roms.ROMImages[index], (roms.ROMMask[index] + 1));
		roms.ROMHash[index] = hash;

		strncpy(roms.ROMNames[index], ROMName, 255);
		roms.ROMValid[index] = true;
		SetACTLed(false);
		f_close(&fp);
		DEBUG_LOG("%s: Opened ROM %s %d %d %d 0x%08x\r\n", __FUNCTION__, ROMName, ROMs::ROM_SIZE, bytesRead, bytesRead == ROMs::ROM_SIZE, hash);
		return true;
	}
	else
	{
		roms.ROMValid[index] = false;
		DEBUG_LOG("%s: COULD NOT OPEN ROM FILE;- %s!\r\n", __FUNCTION__, ROMName);
		return false;
	}
}

static void DisplayLogo()
{
#if not defined(EXPERIMENTALZERO)
	int w;
	int h;
	int channels_in_file;
	stbi_uc* image = stbi_load_from_memory((stbi_uc const*)I__logo_png, I__logo_png_size, &w, &h, &channels_in_file, 0);

	screen->PlotImage((u32*)image, 0, 0, w, h);

	snprintf(tempBuffer, tempBufferSize, "V%d.%02d pottendo-Pi1541 (%s)" , versionMajor, versionMinor, PPI1541VERSION);
	screen->PrintText(false, 20, 180, tempBuffer, FileBrowser::Colour(VIC2_COLOUR_INDEX_BLUE));
#endif
}

static void LoadOptions()
{
	FIL fp;
	FRESULT res;

	res = f_open(&fp, "options.txt", FA_READ);
	if (res == FR_OK)
	{
		UINT bytesRead;
		SetACTLed(true);
		f_read(&fp, s_u8Memory, sizeof(s_u8Memory), &bytesRead);
		SetACTLed(false);
		f_close(&fp);

		options.Process((char*)s_u8Memory);

		screenWidth = options.ScreenWidth();
		screenHeight = options.ScreenHeight();
	} else {
		DEBUG_LOG("%s: couldn't load options.txt - %d\n", __FUNCTION__, res);
	}
}

void DisplayOptions(int y_pos)
{
#if not defined(EXPERIMENTALZERO)
	// print confirmation of parsed options
	snprintf(tempBuffer, tempBufferSize, "ignoreReset = %d\r\n", options.IgnoreReset());
	screen->PrintText(false, 0, y_pos += 16, tempBuffer, COLOUR_WHITE, COLOUR_BLACK);
	snprintf(tempBuffer, tempBufferSize, "RAMBOard = %d\r\n", options.GetRAMBOard());
	screen->PrintText(false, 0, y_pos += 16, tempBuffer, COLOUR_WHITE, COLOUR_BLACK);
	snprintf(tempBuffer, tempBufferSize, "splitIECLines = %d\r\n", options.SplitIECLines());
	screen->PrintText(false, 0, y_pos += 16, tempBuffer, COLOUR_WHITE, COLOUR_BLACK);
	snprintf(tempBuffer, tempBufferSize, "invertIECInputs = %d\r\n", options.InvertIECInputs());
	screen->PrintText(false, 0, y_pos += 16, tempBuffer, COLOUR_WHITE, COLOUR_BLACK);
	snprintf(tempBuffer, tempBufferSize, "invertIECOutputs = %d\r\n", options.InvertIECOutputs());
	screen->PrintText(false, 0, y_pos += 16, tempBuffer, COLOUR_WHITE, COLOUR_BLACK);
	snprintf(tempBuffer, tempBufferSize, "i2cLcdAddress = %d\r\n", options.I2CLcdAddress());
	screen->PrintText(false, 0, y_pos += 16, tempBuffer, COLOUR_WHITE, COLOUR_BLACK);
	snprintf(tempBuffer, tempBufferSize, "i2cLcdFlip = %d\r\n", options.I2CLcdFlip());
	screen->PrintText(false, 0, y_pos += 16, tempBuffer, COLOUR_WHITE, COLOUR_BLACK);
	snprintf(tempBuffer, tempBufferSize, "LCDName = %s\r\n", options.GetLCDName());
	screen->PrintText(false, 0, y_pos += 16, tempBuffer, COLOUR_WHITE, COLOUR_BLACK);
	snprintf(tempBuffer, tempBufferSize, "LcdLogoName = %s\r\n", options.GetLcdLogoName());
	screen->PrintText(false, 0, y_pos += 16, tempBuffer, COLOUR_WHITE, COLOUR_BLACK);
	snprintf(tempBuffer, tempBufferSize, "AutoBaseName = %s\r\n", options.GetAutoBaseName());
	screen->PrintText(false, 0, y_pos += 16, tempBuffer, COLOUR_WHITE, COLOUR_BLACK);
#endif
}

void DisplayI2CScan(int y_pos)
{
#if not defined(EXPERIMENTALZERO)
	int BSCMaster = options.I2CBusMaster();

	snprintf(tempBuffer, tempBufferSize, "Scanning i2c bus %d ...\r\n", BSCMaster);
	screen->PrintText(false, 0, y_pos , tempBuffer, COLOUR_WHITE, COLOUR_BLACK);

	RPI_I2CInit(BSCMaster, 1);

	int count=0;
	int ptr = 0;
	ptr = snprintf (tempBuffer+ptr, tempBufferSize-ptr, "Found ");
	for (int address = 0; address<128; address++)
	{
		if (RPI_I2CScan(BSCMaster, address))
		{
			ptr += snprintf (tempBuffer+ptr, tempBufferSize-ptr, "%3d ", address);
			count++;
		}
	}
	if (count == 0)
		ptr += snprintf (tempBuffer+ptr, tempBufferSize-ptr, "Nothing");

	screen->PrintText(false, 0, y_pos+16, tempBuffer, COLOUR_WHITE, COLOUR_BLACK);
#endif
}

static void CheckOptions()
{
	FIL fp;
	FRESULT res;

	u32 widthText, heightText;
	u32 widthScreen = screen->Width();
	u32 heightScreen = screen->Height();
	u32 xpos, ypos;

	globalDeviceID = (u8)options.GetDeviceID();
	resetDeviceID = globalDeviceID;
	DEBUG_LOG("%s: DeviceID = %d\r\n", __FUNCTION__, globalDeviceID);

	const char* FontROMName = options.GetRomFontName();
	if (FontROMName)
	{
		char FontROMName2[256] = "/roms/";

		if (FontROMName[0] != '/')	// not a full path, prepend /roms/
			strncat (FontROMName2, FontROMName, 240);
		else
			FontROMName2[0] = 0;

		//DEBUG_LOG("%d Rom Name = %s\r\n", ROMIndex, ROMName);
		if ( (FR_OK == f_open(&fp, FontROMName, FA_READ))
			|| (FR_OK == f_open(&fp, FontROMName2, FA_READ)) )
		{
			UINT bytesRead;

			screen->Clear(COLOUR_BLACK);
			snprintf(tempBuffer, tempBufferSize, "Loading Font ROM %s\r\n", FontROMName);
			screen->MeasureText(false, tempBuffer, &widthText, &heightText);
			xpos = (widthScreen - widthText) >> 1;
			ypos = (heightScreen - heightText) >> 1;
			screen->PrintText(false, xpos, ypos, tempBuffer, COLOUR_WHITE, COLOUR_RED);

			SetACTLed(true);
			res = f_read(&fp, CBMFontData, CBMFont_size, &bytesRead);
			SetACTLed(false);
			f_close(&fp);
			if (res == FR_OK && bytesRead == CBMFont_size)
			{
				CBMFont = CBMFontData;
			}
			//DEBUG_LOG("Read ROM %s from options\r\n", ROMName);
		}
	}

#if defined(PI1581SUPPORT)
	const char* ROMName1581 = options.GetRomName1581();
	if (ROMName1581)
	{
		//DEBUG_LOG("%d Rom Name = %s\r\n", ROMIndex, ROMName);
		if ((FR_OK == f_open(&fp, ROMName1581, FA_READ)))
		{
			UINT bytesRead;

			screen->Clear(COLOUR_BLACK);
			snprintf(tempBuffer, tempBufferSize, "Loading ROM %s\r\n", ROMName1581);
			screen->MeasureText(false, tempBuffer, &widthText, &heightText);
			xpos = (widthScreen - widthText) >> 1;
			ypos = (heightScreen - heightText) >> 1;
			screen->PrintText(false, xpos, ypos, tempBuffer, COLOUR_WHITE, COLOUR_RED);

			SetACTLed(true);
			res = f_read(&fp, roms.ROMImage1581, ROMs::ROM1581_SIZE, &bytesRead);
			SetACTLed(false);
			if (res == FR_OK && bytesRead == ROMs::ROM1581_SIZE)
			{
				strncpy(roms.ROMName1581, ROMName1581, 255);
				roms.UpdateLongestRomNameLen(strlen(roms.ROMName1581));
			}
			f_close(&fp);
			//DEBUG_LOG("Read ROM %s from options\r\n", ROMName);
		}
	}
#endif
#if defined(PI1571SUPPORT)
	{
		// 1571 ROM (32 kB): ROM1571 from options.txt, else dos1571
		const char* ROMName1571 = options.GetRomName1571();
		if (ROMName1571 && FR_OK == f_open(&fp, ROMName1571, FA_READ))
		{
			UINT bytesRead;
			SetACTLed(true);
			res = f_read(&fp, roms.ROMImage1571, ROMs::ROM1571_SIZE, &bytesRead);
			SetACTLed(false);
			if (res == FR_OK && bytesRead == ROMs::ROM1571_SIZE)
			{
				strncpy(roms.ROMName1571, ROMName1571, 255);
				roms.ROM1571Valid = true;
				roms.UpdateLongestRomNameLen(strlen(roms.ROMName1571));
			}
			f_close(&fp);
		}
		DEBUG_LOG("%s: 1571 ROM %s: %s", __FUNCTION__, ROMName1571, roms.ROM1571Valid ? "loaded" : "not found (D71 images will not run)");
	}
#endif
#if defined(CMDHD_SUPPORT)
	// Load the CMD HD boot ROM. Try the name from options.txt first, then
	// some common names.
	const char* ROMNameCMDHD = options.GetRomNameCMDHD();

	if (!(ROMNameCMDHD && ROMNameCMDHD[0] && AttemptToLoadROMCMDHD(ROMNameCMDHD))
		&& !AttemptToLoadROMCMDHD("cmdhd-bootrom.bin")
		&& !AttemptToLoadROMCMDHD("bootromCMDHD-v2-80.bin")
		&& !AttemptToLoadROMCMDHD("cmd_hd_bootrom_v2.80.bin")
		&& !AttemptToLoadROMCMDHD("cmdhd.rom"))
	{
		snprintf(tempBuffer, tempBufferSize, "No CMD HD boot ROM found!\r\nPlease copy a CMD HD boot ROM (16K or 32K, eg v2.80) into the root folder\r\nof the SD card and name it 'cmdhd-bootrom.bin'\r\n(or set CMDHDRomName in options.txt).");
		if (screen)
		{
			screen->MeasureText(false, tempBuffer, &widthText, &heightText);
			xpos = (widthScreen - widthText) >> 1;
			ypos = (heightScreen - heightText) >> 1;
			screen->PrintText(false, xpos, ypos, tempBuffer, COLOUR_WHITE, COLOUR_RED);
		}
		DEBUG_LOG("%s: %s", __FUNCTION__, tempBuffer);
	}
	else
		DEBUG_LOG("%s: CMD HD boot ROM loaded from %s", __FUNCTION__, cmdhdRomName);
	// Options for the CMD HD emulation itself.
	piCMDHD.SetForcedDeviceID((u8)options.GetCMDHDDeviceID());
	ScsiImage::InitCache(options.GetCMDHDCacheMB() * 1024 * 1024);
#endif

	int ROMIndex;

	for (ROMIndex = ROMs::MAX_ROMS - 1; ROMIndex >= 0; --ROMIndex)
	{
		roms.ROMValid[ROMIndex] = false;
		const char* ROMName = options.GetRomName(ROMIndex);

		if (ROMName[0] == 0)
			continue;

		AttemptToLoadROM(ROMName, ROMIndex);
	}

	if (roms.ROMValid[0] == false && !(AttemptToLoadROM("d1541.rom", 0) || AttemptToLoadROM("dos1541", 0) || AttemptToLoadROM("d1541II", 0) || AttemptToLoadROM("Jiffy.bin", 0)))
	{
		snprintf(tempBuffer, tempBufferSize, "No ROM file found!\r\nPlease copy a valid 1541 ROM file in the root folder of the SD card.\r\nThe file needs to be called 'dos1541'.");
		screen->MeasureText(false, tempBuffer, &widthText, &heightText);
		xpos = (widthScreen - widthText) >> 1;
		ypos = (heightScreen - heightText) >> 1;
		do
		{
			screen->Clear(COLOUR_RED);
			iec_bus->WaitMicroSeconds(20000);
			screen->PrintText(false, xpos, ypos, tempBuffer, COLOUR_WHITE, COLOUR_RED);
			iec_bus->WaitMicroSeconds(100000);
		}
		while (1);
	}
	// special handling for autoJiffy
	if (options.GetAutoJiffy())
	{
		// if ROM1 contains some 'jiffy' in the name then attempt to enable autoJiffy
		if ((roms.ROMNames[0][0] == 0) ||
			(roms.ROMNames[1][0] == 0) ||
			(strcasestr((const char *)roms.ROMNames[0], "jiffy") == nullptr))
		{
			options.SetAutoJiffy(0);
			DEBUG_LOG("%s: AutoJiffy disabled: ROM1 '%s' not 'jiffy' or ROM2 empty", 
				__FUNCTION__, roms.ROMNames[0]);
		}
		else
			DEBUG_LOG("%s: AutoJiffy enabled", __FUNCTION__);
	}
	else
	{
		DEBUG_LOG("%s: AutoJiffy disabled", __FUNCTION__);
	}	

	inputMappings->INPUT_BUTTON_ENTER = options.GetButtonEnter();
	inputMappings->INPUT_BUTTON_UP = options.GetButtonUp();
	inputMappings->INPUT_BUTTON_DOWN = options.GetButtonDown();
	inputMappings->INPUT_BUTTON_BACK = options.GetButtonBack();
	inputMappings->INPUT_BUTTON_INSERT = options.GetButtonInsert();

	//DEBUG_LOG("%s: done", __FUNCTION__);
}

void Reboot_Pi()
{
#if !defined(__PICO2__)	&& !defined(ESP32)
	if (screenLCD)
		screenLCD->ClearInit(0);
#endif		
	reboot_now();
}

bool SwitchDrive(const char* drive)
{
	FRESULT res;

	res = f_chdrive(drive);
	//DEBUG_LOG("%s: to drive '%s' res %d\r\n", __FUNCTION__, drive, res);
	return res == FR_OK;
}

void UpdateFirmwareToSD()
{
#if not defined(EXPERIMENTALZERO)
	const char* firmwareName = "kernel.img";
	DIR dir;
	FILINFO filInfo;
	FRESULT res;
	u32 widthText, heightText;
	u32 widthScreen = screen->Width();
	u32 heightScreen = screen->Height();
	u32 xpos, ypos;
#if defined(__CIRCLE__)
	std::string kn;
	CKernel::get_machine_info(kn);
	firmwareName = kn.c_str();
#endif
	if (SwitchDrive("USB01:"))
	{
		DEBUG_LOG("%s: found USB01, checking for firmware update; expected kernel: %s\r\n", __FUNCTION__, firmwareName);
		char cwd[1024];
		if (f_getcwd(cwd, 1024) == FR_OK)
		{
			f_chdir("\\");

			bool found = f_findfirst(&dir, &filInfo, ".", firmwareName) == FR_OK;

			if (found)
			{
				char* mem = (char*)malloc((u32)filInfo.fsize);
				if (mem)
				{
					FIL fp;
					u32 bytes;
					res = f_open(&fp, firmwareName, FA_READ);
					if (res == FR_OK)
					{
						screen->Clear(COLOUR_BLACK);
						snprintf(tempBuffer, tempBufferSize, "Checking firmware on USB.\r\n");
						screen->MeasureText(false, tempBuffer, &widthText, &heightText);
						xpos = (widthScreen - widthText) >> 1;
						ypos = (heightScreen - heightText) >> 1;
						screen->PrintText(false, xpos, ypos, tempBuffer, COLOUR_WHITE, COLOUR_RED);

						res = f_read(&fp, mem, (u32)filInfo.fsize, &bytes);
						f_close(&fp);
						if ((res == FR_OK) && ((u32)filInfo.fsize == bytes))
						{
							if (SwitchDrive("SD:"))
							{
								if (f_chdir("\\") == FR_OK)
								{
									bool same = true;
									if (FR_OK == f_open(&fp, firmwareName, FA_READ))
									{
										char* ptr = mem;
										char buffer[256];
										unsigned bufferIndex = 0;
										unsigned bytesRead;
										do
										{
											f_read(&fp, buffer, 256, &bytesRead);

											for (unsigned index = 0; index < bytesRead; ++index)
											{
												if (buffer[index] != mem[bufferIndex + index])
												{
													same = false;
													break;
												}
											}
											bufferIndex += bytesRead;
										} while (same && (bufferIndex < (u32)filInfo.fsize));
										f_close(&fp);
									}

									screen->Clear(COLOUR_BLACK);
									if (!same && (FR_OK == f_open(&fp, firmwareName, FA_CREATE_ALWAYS | FA_WRITE)))
									{
										snprintf(tempBuffer, tempBufferSize, "Updating firmware.\r\n");
										screen->MeasureText(false, tempBuffer, &widthText, &heightText);
										xpos = (widthScreen - widthText) >> 1;
										ypos = (heightScreen - heightText) >> 1;
										screen->PrintText(false, xpos, ypos, tempBuffer, COLOUR_WHITE, COLOUR_RED);

										res = f_write(&fp, mem, (u32)filInfo.fsize, &bytes);
										f_close(&fp);
									}
								}
							}
						}
					}
					else
					{
						DEBUG_LOG("%s: Aborted update, missing kernel '%s' (%d)\r\n", __FUNCTION__, firmwareName, (int)res);
					}
					free(mem);
				}
			}

			SwitchDrive("USB01:");
			f_chdir(cwd);
		}
	}
#endif
}

void DisplayMessage(int x, int y, bool LCD, const char* message, u32 textColour, u32 backgroundColour)
{
#if not defined(EXPERIMENTALZERO)
	char buffer[256] = { 0 };

	if (!LCD)
	{
		x = screen->ScaleX(x);
		y = screen->ScaleY(y);

		screen->PrintText(false, x, y, (char*)message, textColour, backgroundColour);
	}
	else if (screenLCD)
	{
		RGBA BkColour = RGBA(0, 0, 0, 0xFF);

		// LCD LOCK: serialize transient messages with all other LCD updates.
		AcquireLCDLock(__LINE__);

		screenLCD->Clear(BkColour);
		screenLCD->PrintText(false, x, y, (char*)message, textColour, backgroundColour);
		screenLCD->SwapBuffers();

		ReleaseLCDLock();
	}
#else
	RGBA BkColour = RGBA(0, 0, 0, 0xFF);

	screenLCD->Clear(BkColour);
	screenLCD->PrintText(false, x, y, (char*)message, textColour, backgroundColour);
	screenLCD->SwapBuffers();

#endif
}

void list_directory(const char *path) {
    FRESULT fr;              // Result code
    FILINFO fno;             // File information structure
    DIR dir;                 // Directory object
	FileBrowser::BrowsableList::Entry entry;
	FileBrowser::BrowsableList list;

    // Open the directory
    fr = f_opendir(&dir, path);
    if (fr != FR_OK) {
        printf("Failed to open directory: %d\n", fr);
        return;
    }

    printf("Contents of directory '%s':\n", path);

    while (1) {
        // Read a directory item
        fr = f_readdir(&dir, &entry.filImage);
        if (fr != FR_OK || entry.filImage.fname[0] == 0) break; // Break on error or end of dir
		list.entries.push_back(entry);
#if 0		
        if (entry.filImage.fattrib & AM_DIR) {
            printf("[DIR]  %s\n", entry.filImage.fname);
        } else {
            printf("[FILE] %s\t(%lu bytes)\n", entry.filImage.fname, (unsigned long)entry.filImage.fsize);
        }
#endif		
    }

    // Close the directory
    f_closedir(&dir);
	for (auto it : list.entries)
	{
	        if (it.filImage.fattrib & AM_DIR) {
            printf("[DIR]  %s\n", it.filImage.fname);
        } else {
            printf("[FILE] %s\t(%lu bytes)\n", it.filImage.fname, (unsigned long)it.filImage.fsize);
        }
	}
    printf("%s: done\n", __FUNCTION__);
}

void xPortB_OnPortOut(void* pUserData, unsigned char status)
{
	IEC_Bus *iecb = static_cast<IEC_Bus *>(pUserData);
	//DEBUG_LOG("%s: iec_bus = %p, status = %02x", __FUNCTION__, iecBus, status);
	iecb->PortB_OnPortOut(nullptr, status);
}

extern "C"
{
	void kernel_main(unsigned int r0, unsigned int r1, unsigned int atags)
	{
		FRESULT res;
		FATFS fileSystemSD;

		DEBUG_LOG("%s: Pi1541 Kernel Main\n", __FUNCTION__);
#if !defined(EXPERIMENTALZERO)		
		FATFS fileSystemUSB[16];
#endif		

#if !defined(__CIRCLE__) && !defined(__PICO2__) && !defined(ESP32)
		m_EMMC.Initialize();
#if not defined(EXPERIMENTALZERO)
		RPI_AuxMiniUartInit(115200, 8);
#endif
		disk_setEMM(&m_EMMC);
		f_mount(&fileSystemSD, "SD:", 1);
#endif
		initDiskImage();
#if defined(ESP32)
		if (esp32_initSD() != 0)
			return;
		plfio_showstat();
		list_directory("/");
#endif
#if defined(__PICO2__)
		FRESULT fr = f_mount(&fileSystemSD, "SD:", 1);
    	if (FR_OK != fr) {
		DEBUG_LOG("%s: f_mount error: (%d)\n", __FUNCTION__, fr);
			return;
    	}		
#endif
		LoadOptions();
#if defined(__CIRCLE__)
		options.SetHeadLess(options.GetDisableHDMI());
#endif			
		iec_bus = new IEC_Bus(options.GetDeviceID(), 0);
		_m_IEC_Commands = new IEC_Commands(iec_bus);

		InitialiseHardware();
#if !defined (__CIRCLE__) && !defined(__PICO2__) && !defined(ESP32)
		enable_MMU_and_IDCaches();
		_enable_unaligned_access();
#endif
#if !defined(__PICO2__) && !defined(ESP32)
		write32(ARM_GPIO_GPCLR0, 0xFFFFFFFF);	//XXXPICO?
#endif		
		InitialiseLCD();
		DisplayLogo();

#if not defined(EXPERIMENTALZERO)
		int y_pos = 184;
		snprintf(tempBuffer, tempBufferSize, "Copyright(C) 2018 Stephen White");
		screen->PrintText(false, 0, y_pos+=16, tempBuffer, COLOUR_WHITE, COLOUR_BLACK);
		snprintf(tempBuffer, tempBufferSize, "This program comes with ABSOLUTELY NO WARRANTY.");
		screen->PrintText(false, 0, y_pos+=16, tempBuffer, COLOUR_WHITE, COLOUR_BLACK);
		snprintf(tempBuffer, tempBufferSize, "This is free software, and you are welcome to redistribute it.");
		screen->PrintText(false, 0, y_pos+=16, tempBuffer, COLOUR_WHITE, COLOUR_BLACK);
#if defined (__CIRCLE__)
		snprintf(tempBuffer, tempBufferSize, "Circle port done by pottendo, 2024");
		screen->PrintText(false, 0, y_pos+=16, tempBuffer, COLOUR_WHITE, COLOUR_BLACK);
#endif
		if (options.I2CScan())
			DisplayI2CScan(y_pos+=32);

		if (options.ShowOptions())
			DisplayOptions(y_pos+=32);

#endif
		playsound = options.SoundOnGPIO();
		headSoundFreq = 1000000 / options.SoundOnGPIOFreq();	// 1200Hz = 1/1200 * 10^6;
		headSoundCounterDuration = 1000 * options.SoundOnGPIODuration();
		DEBUG_LOG("%s: Sound: %s", __FUNCTION__, (playsound > 0) ? "GPIO" : (playsound == 0) ? "DMA" : "OFF") ;
		if (playsound > 0)
			DEBUG_LOG("%s: %d Freq, %dus duration", __FUNCTION__, options.SoundOnGPIOFreq(), options.SoundOnGPIODuration());

		if (!options.QuickBoot() && options.LogoDisplayDelay())
			iec_bus->WaitMicroSeconds(options.LogoDisplayDelay() * 1000000);

#if !defined (__CIRCLE__) && !defined(__PICO2__) && !defined(ESP32)
		InterruptSystemInitialize();
#endif
#if not defined(EXPERIMENTALZERO)
#if !defined (__CIRCLE__)		
		TimerSystemInitialize();
#endif
		USPiInitialize();
		numberOfUSBMassStorageDevices = USPiMassStorageDeviceAvailable();
		DEBUG_LOG("%s: %d USB Mass Storage Devices found\r\n", __FUNCTION__, numberOfUSBMassStorageDevices);

		USBKeyboardDetected = USPiKeyboardAvailable();
		if (!USBKeyboardDetected)
			DEBUG_LOG("%s: Keyboard not found\r\n", __FUNCTION__);
		else
			DEBUG_LOG("%s: Keyboard found\r\n", __FUNCTION__);

		//if (!USPiMouseAvailable())
		//	DEBUG_LOG("Mouse not found\r\n");
		//else
		//	DEBUG_LOG("Mouse found\r\n");

		keyboard = new Keyboard();
#endif
		inputMappings = new InputMappings();
		//USPiMouseRegisterStatusHandler(MouseHandler);

		CheckOptions();

		iec_bus->SetSplitIECLines(options.SplitIECLines());
		iec_bus->SetInvertIECInputs(options.InvertIECInputs());
		iec_bus->SetInvertIECOutputs(options.InvertIECOutputs());
		iec_bus->SetIgnoreReset(options.IgnoreReset());
		//ROTARY: Added for rotary encoder support - 09/05/2019 by Geo...
		iec_bus->SetRotaryEncoderEnable(options.RotaryEncoderEnable());
		//ROTARY: Added for rotary encoder inversion (Issue#185) - 08/13/2020 by Geo...
		iec_bus->SetRotaryEncoderInvert(options.RotaryEncoderInvert());

		iec_bus->Initialise();

#if not defined(EXPERIMENTALZERO)
		if (playsound == 0)
		{
#if !defined (__CIRCLE__)			
			dmaSound = (u32*)malloc(Sample_bin_size * 4);
			for (int i = 0; i < Sample_bin_size; ++i)
			{
				dmaSound[i] = Sample_bin[i];
			}
			dmaSoundCB.sourceAddress = dmaSound;
			//PlaySoundDMA();
#endif			
		}

		for (int USBDriveIndex = 0; USBDriveIndex < numberOfUSBMassStorageDevices; ++USBDriveIndex)
		{
			char USBDriveId[16];
			//disk_setUSB(USBDriveIndex);
			sprintf(USBDriveId, "USB%02d:", USBDriveIndex + 1);
			res = f_mount(&fileSystemUSB[USBDriveIndex], USBDriveId, 1);
		}
		if (numberOfUSBMassStorageDevices > 0)
		{
			if (SwitchDrive("USB01:"))
				UpdateFirmwareToSD();

			if (!options.StartInUSBDrive())
				SwitchDrive("SD:");
		}
#endif
		f_chdir("/1541");
		_m_IEC_Commands->SetStarFileName(options.GetStarFileName());
		GlobalSetDeviceID(options.GetDeviceID());

		pi1541.drive.SetVIA(&pi1541.VIA[1]);
		pi1541.VIA[0].GetPortB()->SetPortOut(iec_bus, xPortB_OnPortOut);
#if defined(PI1571SUPPORT)
		pi1571.drive.SetVIA(&pi1571.VIA[1]);
		pi1571.VIA[0].GetPortB()->SetPortOut(iec_bus, xPortB_OnPortOut);
#endif

#if !defined(__CIRCLE__) && !defined(__PICO2__) && !defined(ESP32)
		if (screenLCD)
			screenLCD->ClearInit(0);
#ifdef HAS_MULTICORE
		start_core(3, _spin_core);
		start_core(2, _spin_core);
#ifdef USE_MULTICORE
		start_core(1, _init_core);
		if (options.GetHeadLess() && options.GetDisableHDMI())
		{
			while (1) 
				MsDelay(1000*3600);
		} else 
		{
			UpdateScreen(nullptr);		// core0 now loops here where it will handle interrupts and passively update the screen->
		}
		while (1);
#else
		start_core(1, _spin_core);
#endif
#endif
#ifndef USE_MULTICORE
		emulator();	// If only one core the emulator runs on it now.
#endif
#endif
#if defined(__PICO2__) || defined(ESP32)
		emulator();
#endif
	}
}

#if defined (ESP32)
void esp32_setup(void);
void esp32_loop(void);
void setup(void)
{
	esp32_setup();
}
void loop(void)
{
	esp32_loop();
}
#endif

#if defined (__PICO2__)
void pico2_setup(void);
void pico2_loop(void);
extern "C" void setup(void)
{
	pico2_setup();
}
extern "C" void loop(void)
{
	pico2_loop();
}
#endif
