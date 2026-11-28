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
#include "circle-types.h"
#else
#include "Timer.h"
#include "SpinLock.h"
#endif
#include "ssd_logo_1581.h"
#include "ssd_logo.h"
#include "cmdui.h"
#include "Options.h"
#include "ScreenLCD.h"
#include "iec_bus.h"
#include "Pi1541.h"
#include "Pi1581.h"
#include "InputMappings.h"

// globals
extern volatile EmulatingMode emulating;
extern ScreenLCD *screenLCD;
extern IEC_Bus *iec_bus;	/* need dynamic allocation, as printer as its own instance */
extern Options options;
extern SpinLock core0RefreshingScreen;
extern Pi1541 pi1541;
#if defined(PI1581SUPPORT)
extern Pi1581 pi1581;
#endif
extern u8 deviceID;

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
// Drive front on the LCD for the 1541/1581 emulations: the drive's front as a
// picture, the device number and track on the top line and the image name on
// the second. Set dirty when something else (the caddy list) drew over it.
volatile bool lcdDriveFrontDirty = false;
// The CMD HD's device number before any of its SWAPs (0 = not known yet).
volatile u8 cmdhdOwnDevice = 0;
bool lcdDriveFrontPending = false;

// The drive LED in the picture: on while reading or writing, and blinking on
// an error, because it simply follows the emulated drive's own LED. Both
// pictures have it in page 5 (y 40-47). Caller holds core0RefreshingScreen.
void DrawDriveFrontLED(bool on, bool refresh)
{
	u32 x0, x1, y0, y1;
	if (emulating == EMULATING_1581)
	{
		x0 = 20; x1 = 24; y0 = 41; y1 = 42;	// inside the activity LED outline
	}
	else
	{
		x0 = 10; x1 = 14; y0 = 43; y1 = 44;	// between the 1541-II LED's lines
	}
	for (u32 y = y0; y <= y1; ++y)
		for (u32 x = x0; x <= x1; ++x)
			screenLCD->PlotPixel(x, y, on ? RGBA(0xff, 0xff, 0xff, 0xff) : 0);
	if (refresh)
		screenLCD->RefreshPage(5);
}

// Caller holds core0RefreshingScreen. Only the picture: the one status
// line (16 pixels of font) sits in the free band above it.
void DrawDriveFront()
{
	screenLCD->PlotRawImage(emulating == EMULATING_1581 ? logo_ssd_1581front : logo_ssd_1541ii, 0, 0, 128, 64);
	DrawDriveFrontLED(iec_bus->OutputLED, false);
}

bool lcdDriveFrontLED;

// Called from the display loop: follow the drive LED.
static void UpdateDriveFrontLED()
{
	if (!screenLCD || lcdDriveFrontPending)
		return;
	bool led = iec_bus->OutputLED;
	if (led == lcdDriveFrontLED)
		return;
	lcdDriveFrontLED = led;
#if not defined(EXPERIMENTALZERO)
	core0RefreshingScreen.Acquire();
#endif
	DrawDriveFrontLED(led, true);
#if not defined(EXPERIMENTALZERO)
	core0RefreshingScreen.Release();
#endif
}

// Is the image in the emulated 1541/1581 write protected? (read on core 0)
bool DriveImageWriteProtected()
{
	const DiskImage* image = 0;
	if (emulating == EMULATING_1541)
		image = pi1541.drive.GetDiskImage();
#if defined(PI1581SUPPORT)
	else if (emulating == EMULATING_1581)
		image = pi1581.GetDiskImage();
#endif
	return image && image->GetReadOnly();
}


void DisplayMessage(int x, int y, bool LCD, const char* message, u32 textColour, u32 backgroundColour);

// The CMD HD's exit button (CMDHDButtonExit) leaves the 1541 and 1581
// emulations as well, so exit is on the same button whatever is mounted.
// While it is set, ENTER no longer exits them.
static inline bool EmulationButtonReleased(unsigned b, bool& prev);
static inline bool CMDHDExitButtonReleased(bool& prev)
{
	return EmulationButtonReleased(options.GetCMDHDButtonExit(), prev);
}

// The exit button in the 1541/1581 emulations: a short press exits (on
// release, as before); held for a second it inserts the next image of the
// selection instead, without leaving the emulation - like swapping the disk
// in a real drive, so loaders and copy protection code running in the drive
// keep running. Only when more than one image was selected; otherwise a
// long press still exits.
bool PanelExitButton(bool canSwapDisk, bool& nextDisk)
{
	static bool prev = false, consumed = false;
	static u32 since = 0;
	nextDisk = false;
	unsigned b = options.GetCMDHDButtonExit();
	if (b >= 5)
		return false;
	if ((int)b != InputMappings::INPUT_BUTTON_ENTER &&
		(int)b != InputMappings::INPUT_BUTTON_UP &&
		(int)b != InputMappings::INPUT_BUTTON_DOWN)
		iec_bus->UpdateButton(b);
	bool now = iec_bus->GetInputButton(b);
	u32 t = read32(ARM_SYSTIMER_CLO);
	bool exit = false;
	if (now && !prev)
	{
		since = t;
		consumed = false;
	}
	if (now && !consumed && canSwapDisk && (t - since) >= 1000000)
	{
		nextDisk = true;
		consumed = true;
	}
	if (!now && prev && !consumed)
		exit = true;
	prev = now;
	return exit;
}

// SWAP 8 / SWAP 9 for the 1541 and 1581 emulations, on the CMD HD's buttons.
// Like the real CMD HD it moves the drive that has the number out of the way
// by sending it "U0>" plus our own number, then takes the number itself;
// pressing it again swaps back. A bus reset puts every drive back to its own
// number, us included. Only the standard serial protocol is used, so it
// works with any computer (C64, C128, VIC-20) and any drive that knows U0>.
//
// Talking to the other drive needs the Pi to drive ATN:
//  - split lines (Pi1541io and similar): through CMDHDAtnOutGPIO (24 on a
//    Pi1541io, the ATN input pin through its bidirectional level shifter);
//    inverting (7406) or non-inverting (7407) buffers both work.
//  - plain wiring, one GPIO per line: ATN's own pin, like NIBTools does.
// Without a way to drive ATN the swap only changes our own number - the
// computer has to make sure nobody else has it, as with the device setting.
enum IECLine { IEC_ATN, IEC_CLK, IEC_DATA };

static struct
{
	bool split;
	bool invertOut;
	bool invertIn;
	u32 atnPin;		// pin that pulls ATN low, 0 if there is none
} iecHw;

bool IECSetupHardware()
{
#if defined(CIRCLE_GPIO) || (defined(RASPPI) && RASPPI == 5) || defined(__PICO2__) || defined(ESP32)
	return false;	// no plain GPIO register access on this build
#else
	iecHw.split = options.SplitIECLines() != 0;
	iecHw.invertOut = options.InvertIECOutputs() != 0;
	iecHw.invertIn = options.InvertIECInputs() != 0;
	if (iecHw.split)
	{
		u32 pin = options.GetCMDHDAtnOutGPIO();
		iecHw.atnPin = (pin > 0 && pin <= 27) ? pin : 0;
	}
	else
		iecHw.atnPin = PIGPIO_ATN;
	return iecHw.atnPin != 0;
#endif
}

#if !(defined(CIRCLE_GPIO) || (defined(RASPPI) && RASPPI == 5) || defined(__PICO2__) || defined(ESP32))
static inline u32 IECInPin(IECLine line)
{
	if (line == IEC_ATN)
		return iecHw.split ? PIGPIO_IN_ATN : PIGPIO_ATN;
	if (line == IEC_CLK)
		return iecHw.split ? PIGPIO_IN_CLOCK : PIGPIO_CLOCK;
	return iecHw.split ? PIGPIO_IN_DATA : PIGPIO_DATA;
}

static inline bool IECIsLow(IECLine line)
{
	u32 mask = 1u << IECInPin(line);
	return (read32(ARM_GPIO_GPLEV0) & mask) == (iecHw.invertIn ? mask : 0);
}

// Pull a line low by turning its pin into an output driving 0, or let it go
// by turning it back into an input (open collector done with the pin).
static void IECPinOpenCollector(u32 pin, bool low)
{
	u32 reg = ARM_GPIO_GPFSEL0 + ((pin / 10) * 4);
	u32 shift = (pin % 10) * 3;
	u32 value = read32(reg) & ~(7u << shift);
	if (low)
	{
		write32(ARM_GPIO_GPCLR0, 1u << pin);
		value |= (FS_OUTPUT << shift);
	}
	write32(reg, value);
}

static void IECPull(IECLine line, bool low)
{
	if (line == IEC_ATN)
	{
		IECPinOpenCollector(iecHw.atnPin, low);
		return;
	}
	u32 pin = (line == IEC_CLK) ? (iecHw.split ? PIGPIO_OUT_CLOCK : PIGPIO_CLOCK)
								: (iecHw.split ? PIGPIO_OUT_DATA : PIGPIO_DATA);
	if (iecHw.split)
	{
		// Through a buffer: an inverting one pulls the line low on a high
		// pin, a non inverting one on a low pin.
		bool pinHigh = (low == iecHw.invertOut);
		write32(pinHigh ? ARM_GPIO_GPSET0 : ARM_GPIO_GPCLR0, 1u << pin);
	}
	else
		IECPinOpenCollector(pin, low);
}
#else
static inline bool IECIsLow(IECLine) { return false; }
static inline void IECPull(IECLine, bool) {}
#endif

static inline void IECPullAtn(bool low) { IECPull(IEC_ATN, low); }

void IECDelayUs(u32 us)
{
	u32 start = read32(ARM_SYSTIMER_CLO);
	while ((read32(ARM_SYSTIMER_CLO) - start) < us)
		;
}

static bool IECWaitLine(IECLine pin, bool low, u32 timeoutUs)
{
	u32 start = read32(ARM_SYSTIMER_CLO);
	while (IECIsLow(pin) != low)
	{
		if ((read32(ARM_SYSTIMER_CLO) - start) > timeoutUs)
			return false;
	}
	return true;
}

static int iecFailStage;	// diagnostics: 1 not ready, 4 no frame ack, 5 CLK held
static u32 iecClkWaitUs;	// diagnostics: how long CLK took to be released

// Send one byte as the talker, standard (slow) serial timing.
static bool IECSendByte(u8 b, bool eoi)
{
	iecFailStage = 0;
	IECPull(IEC_CLK, false);					// ready to send
	// The computer may be holding CLK low itself (it does after some
	// commands, and ATN does not make it let go). Then nothing we send can
	// get through: the drives keep waiting for CLK and hold DATA.
	// A drive left as talker also lets go of CLK on ATN, but only once its
	// CPU gets round to it (the ATN acknowledge on DATA is hardware and
	// comes first). After a fast serial transfer a 1571 took longer than
	// 10ms; the CMD HD's own firmware copes, so wait up to half a second.
	u32 clkWaitStart = read32(ARM_SYSTIMER_CLO);
	bool clkFree = IECWaitLine(IEC_CLK, false, 500000);
	iecClkWaitUs = read32(ARM_SYSTIMER_CLO) - clkWaitStart;
	if (!clkFree)
	{
		iecFailStage = 5;
		return false;
	}
	if (!IECWaitLine(IEC_DATA, false, 100000))	// all listeners ready
	{
		iecFailStage = 1;
		return false;
	}
	if (eoi)
	{
		// Last byte: wait for the listeners to acknowledge the EOI.
		if (!IECWaitLine(IEC_DATA, true, 100000))
		{
			iecFailStage = 2;	// no EOI acknowledge
			return false;
		}
		if (!IECWaitLine(IEC_DATA, false, 100000))
		{
			iecFailStage = 3;	// EOI acknowledge never ended
			return false;
		}
	}
	IECPull(IEC_CLK, true);
	IECDelayUs(60);
	for (int i = 0; i < 8; ++i)
	{
		// C64-like timing: bit setup ~70us, data valid ~70us. Shorter
		// settings lost bytes now and then against the internal 1571.
		IECPull(IEC_DATA, (b & 1) == 0);		// a released line is a 1
		b >>= 1;
		IECDelayUs(70);
		IECPull(IEC_CLK, false);			// bit valid
		IECDelayUs(70);
		IECPull(IEC_CLK, true);
		IECPull(IEC_DATA, false);
	}
	// We may have been holding DATA low for the last bit ourselves. Give the
	// line time to rise first, or our own low reads as the listener's frame
	// handshake: we then ran into the next byte while the drive was still
	// busy, it lost that byte and hung until the next reset.
	IECDelayUs(20);
	if (!IECWaitLine(IEC_DATA, true, 2000))	// byte accepted
	{
		iecFailStage = 4;
		return false;
	}
	return true;
}

enum SwapResult { SWAP_OK, SWAP_NO_DEVICE, SWAP_FAILED, SWAP_BUSY };

// Send a command to another drive's command channel (15).
// Swap diagnostics (not for merging): swap-diag.txt on leaving emulation.
char swapLog[8192];
int swapLogLen;
#define SWAPLOG(...) \
	do { if (swapLogLen < (int)sizeof(swapLog)) swapLogLen += snprintf(swapLog + swapLogLen, sizeof(swapLog) - swapLogLen, __VA_ARGS__); } while (0)

void SwapLogWrite()
{
	if (swapLogLen == 0)
		return;
	FIL fp;
	UINT written;
	if (f_open(&fp, "SD:/swap-diag.txt", FA_OPEN_APPEND | FA_WRITE) == FR_OK)
	{
		f_write(&fp, swapLog, swapLogLen > (int)sizeof(swapLog) ? (int)sizeof(swapLog) : swapLogLen, &written);
		f_close(&fp);
	}
	swapLogLen = 0;
}

static SwapResult IECSendCommand(u8 device, const u8* cmd, int len)
{
	IECPull(IEC_DATA, false);
	IECPull(IEC_CLK, false);
	IECPullAtn(false);
	IECDelayUs(10);
	SWAPLOG("  to device %u: lines before (1 = low) ATN %d CLK %d DATA %d\r\n", (unsigned)device,
		(int)IECIsLow(IEC_ATN), (int)IECIsLow(IEC_CLK), (int)IECIsLow(IEC_DATA));

	// Only when the bus is still: ATN released and CLK and DATA not changing
	// for 2ms. CLK itself may stay low - a drive left as talker after a
	// transfer holds it until the next command - because every device lets
	// go of CLK as soon as ATN goes low. Waiting for CLK to be released made
	// the swap buttons do nothing until the computer had sent something.
	u32 start = read32(ARM_SYSTIMER_CLO);
	u32 quietSince = start;
	bool lastClk = IECIsLow(IEC_CLK);
	bool lastData = IECIsLow(IEC_DATA);
	while ((read32(ARM_SYSTIMER_CLO) - quietSince) < 2000)
	{
		bool clk = IECIsLow(IEC_CLK);
		bool data = IECIsLow(IEC_DATA);
		if (IECIsLow(IEC_ATN) || clk != lastClk || data != lastData)
			quietSince = read32(ARM_SYSTIMER_CLO);
		lastClk = clk;
		lastData = data;
		if ((read32(ARM_SYSTIMER_CLO) - start) > 500000)
		{
			SWAPLOG("  bus never quiet (ATN %d CLK %d)\r\n",
				(int)IECIsLow(IEC_ATN), (int)IECIsLow(IEC_CLK));
			return SWAP_BUSY;
		}
	}

	IECPullAtn(true);
	IECDelayUs(5);
	bool atnSeen = IECIsLow(IEC_ATN);
	IECPull(IEC_CLK, true);
	if (!IECWaitLine(IEC_DATA, true, 1000))
	{
		// Every drive answers ATN, so nobody answering means our ATN never
		// got onto the bus - not that the drive is missing.
		SWAPLOG("  no ATN answer (ATN low as read back: %d)\r\n", (int)atnSeen);
		IECPullAtn(false);
		IECPull(IEC_CLK, false);
		return SWAP_BUSY;
	}
	IECDelayUs(100);
	bool ok = IECSendByte(0x20 | device, false);
	SWAPLOG("  LISTEN %s (stage %d, CLK free after %u us)\r\n", ok ? "ok" : "FAILED", iecFailStage, (unsigned)iecClkWaitUs);
	if (!ok)
	{
		// Every drive takes part in the LISTEN byte, whoever it is for, so
		// this failing says nothing about the drive we want - the bus is
		// not usable right now (CLK held by the computer, a drive busy).
		// Never read this as "nobody there".
		IECDelayUs(20);
		IECPullAtn(false);
		IECDelayUs(20);
		IECPull(IEC_CLK, false);
		IECPull(IEC_DATA, false);
		return SWAP_BUSY;
	}
	ok = IECSendByte(0x6f, false);	// channel 15
	SWAPLOG("  SECOND %s (stage %d)\r\n", ok ? "ok" : "FAILED", iecFailStage);
	IECDelayUs(20);
	IECPullAtn(false);
	IECDelayUs(100);
	if (!ok || !IECIsLow(IEC_DATA))
	{
		// The other drives stop listening after a LISTEN that was not for
		// them, so an unanswered secondary address - or no drive holding
		// DATA once ATN is gone - means nobody has that number.
		SWAPLOG("  no drive on %u\r\n", (unsigned)device);
		IECPull(IEC_CLK, false);
		IECPull(IEC_DATA, false);
		return SWAP_NO_DEVICE;
	}
	for (int i = 0; ok && i < len; ++i)
	{
		// EOI on the last byte: without it the 1571 took the whole command
		// but never ran it. 100us between bytes.
		IECDelayUs(100);
		ok = IECSendByte(cmd[i], i == len - 1);
		if (!ok)
			SWAPLOG("  command byte %d FAILED (stage %d)\r\n", i, iecFailStage);
	}
	// UNLISTEN
	IECPullAtn(true);
	IECPull(IEC_CLK, true);
	IECDelayUs(100);
	bool unlistened = IECSendByte(0x3f, false);
	SWAPLOG("  UNLISTEN %s (stage %d)\r\n", unlistened ? "ok" : "FAILED", iecFailStage);
	IECDelayUs(20);
	IECPullAtn(false);
	IECDelayUs(20);
	IECPull(IEC_CLK, false);
	IECPull(IEC_DATA, false);
	return ok ? SWAP_OK : SWAP_FAILED;
}

bool swapBusy;	// the last swap found the bus held and did nothing

// Is a drive answering on 'device'? Up to three tries; 'busy' if the
// computer had the bus and nothing could be asked.
static bool ProbeDrive(u8 device, bool& busy)
{
	busy = false;
	for (int i = 0; i < 3; ++i)
	{
		SwapResult r = IECSendCommand(device, 0, 0);
		if (r == SWAP_OK)
			return true;
		if (r == SWAP_BUSY)
		{
			busy = true;
			return false;
		}
		IECDelayUs(20000);
	}
	return false;
}

// Swap with the drive on 'target', or back if we already are 'target'.
// Returns true if our device number changed.
bool DriveSwapRaw(u8 target)
{
	u8 own = (u8)options.GetDeviceID();
	swapBusy = false;
	if (own == target)
		return false;
	u8 cur = deviceID;
	u8 other = (cur == target) ? own : target;
	if (!IECSetupHardware())
	{
		// No way to drive ATN: we cannot ask or move the other drive, so
		// only change our own number.
		SWAPLOG("SWAP: no ATN output (CMDHDAtnOutGPIO), only changing our number %u -> %u\r\n",
			(unsigned)cur, (unsigned)other);
		GlobalSetDeviceID(other);
		return true;
	}
	SWAPLOG("SWAP: we are %u, drive on %u becomes %u\r\n", (unsigned)cur, (unsigned)other, (unsigned)cur);
	if (!MoveOtherDrive(other, cur))
		return false;
	GlobalSetDeviceID(other);
	return true;
}

// Make the drive on 'from' become 'to' ("U0>" + to). True once nobody is on
// 'from' any more: it moved, or there was nobody. False if the bus was held
// (swapBusy) or the drive would not move. Needs IECSetupHardware().
bool MoveOtherDrive(u8 from, u8 to)
{
	const u8 cmd[4] = { 'U', '0', '>', to };
	const u8 other = from;
#if defined(__CIRCLE__)
	// Bit timing is open loop and a listener takes a gap of more than 200us
	// after it is ready as EOI, so an interrupt at the wrong moment broke
	// the transfer. No interrupts on this core while we drive the bus.
	EnterCritical(FIQ_LEVEL);
#endif
	// Is there a drive on that number? An empty number shows up as the
	// secondary address (or the hold after it) not being answered: the other
	// drives stop listening once the LISTEN was not for them. A transfer
	// error looks the same, so ask a few times before believing it.
	bool busy = false;
	bool present = ProbeDrive(other, busy);
	bool move = false;
	swapBusy = busy;
	if (busy)
		SWAPLOG("  bus busy, nothing done\r\n");
	else if (!present)
	{
		SWAPLOG("  no drive on %u\r\n", (unsigned)other);
		move = true;
	}
	else
	{
		for (int attempt = 1; attempt <= 3 && !move && !busy; ++attempt)
		{
			SwapResult r = IECSendCommand(other, cmd, 4);
			SWAPLOG("  attempt %d: %s\r\n", attempt,
				r == SWAP_OK ? "sent" : r == SWAP_BUSY ? "bus busy" : "FAILED");
			busy = (r == SWAP_BUSY);
			swapBusy = busy;
			// Whatever the transfer said: only the drive having gone from
			// that number counts. Moving while it is still there would put
			// two drives on one number, staying while it has gone would
			// put two on ours.
			IECDelayUs(50000);
			bool checkBusy = false;
			if (!busy && !ProbeDrive(other, checkBusy) && !checkBusy)
			{
				SWAPLOG("  drive has left %u\r\n", (unsigned)other);
				move = true;
			}
			else if (!busy)
				IECDelayUs(100000);	// let the drive settle before trying again
		}
	}
#if defined(__CIRCLE__)
	LeaveCritical();
#endif
	SWAPLOG("  result %s\r\n", move ? "moving" : "not moving");
	return move;
}

static inline bool EmulationButtonReleased(unsigned b, bool& prev)
{
	if (b >= 5)
		return false;
	// While emulating only ENTER, UP and DOWN are polled (the minimal check
	// in ReadGPIOUserInput), so poll the exit button here or it never
	// changes. Not if it is one of those three: that would debounce twice.
	if ((int)b != InputMappings::INPUT_BUTTON_ENTER &&
		(int)b != InputMappings::INPUT_BUTTON_UP &&
		(int)b != InputMappings::INPUT_BUTTON_DOWN)
		iec_bus->UpdateButton(b);
	bool now = iec_bus->GetInputButton(b);
	bool released = prev && !now;
	prev = now;
	return released;
}

// SWAP 8 / SWAP 9 like the CMD HD: from a swapped state, swap back first.
static bool DriveSwapTo(u8 target)
{
	u8 own = (u8)options.GetDeviceID();
	if (own == target)
		return false;
	bool changed = false;
	if (deviceID != own && deviceID != target)
		changed |= DriveSwapRaw(deviceID);	// undo the other swap
	changed |= DriveSwapRaw(target);
	return changed;
}

// WRITE PROTECT button: toggle the mounted image's write protection.
static void ToggleWriteProtect(bool is1581)
{
	if (is1581)
	{
#if defined(PI1581SUPPORT)
		DiskImage* image = (DiskImage*)pi1581.GetDiskImage();
		if (!image)
			return;
		image->SetReadOnly(!image->GetReadOnly());
		pi1581.wd177x.SetWriteProtect(image->GetReadOnly());
		DEBUG_LOG("WP %d\r\n", (int)image->GetReadOnly());
#endif
	}
	else
	{
		DiskImage* image = (DiskImage*)pi1541.drive.GetDiskImage();
		if (!image)
			return;
		image->SetReadOnly(!image->GetReadOnly());
		// D2 VIA PB4 is the write protect sensor, low = protected.
		pi1541.VIA[1].GetPortB()->SetInput(0x10, !image->GetReadOnly());
		DEBUG_LOG("WP %d\r\n", (int)image->GetReadOnly());
	}
}

// The CMD HD front panel layout for the 1541/1581 emulations: SWAP 8,
// SWAP 9, WRITE PROTECT and RESET on the CMD HD's buttons (exit is checked
// with the other exit inputs). Returns true if the emulated drive has to be
// reset: after RESET, and after a swap, because the ROM only reads its
// device number at reset.
// A swap that found the bus held - the C128 keeps CLK low after some
// transfers until its next command - waits here and runs by itself as soon
// as the bus is free, for up to 30 seconds. The status line shows ">8".
volatile u8 swapPendingTarget;
static u32 swapPendingSince;
static u32 swapIdleCycles;

static bool SwapButton(u8 target)
{
	bool changed = DriveSwapTo(target);
	if (!changed && swapBusy)
	{
		swapPendingTarget = target;
		swapPendingSince = read32(ARM_SYSTIMER_CLO);
		swapIdleCycles = 0;
		SWAPLOG("  waiting for the bus to be free\r\n");
	}
	else
		swapPendingTarget = 0;
	return changed;
}

bool PanelButtons(bool is1581)
{
	static bool prev8 = false, prev9 = false, prevWP = false, prevReset = false;
	bool reset = false;
	if (swapPendingTarget)
	{
		if ((read32(ARM_SYSTIMER_CLO) - swapPendingSince) > 30000000)
		{
			SWAPLOG("  gave up waiting for the bus\r\n");
			swapPendingTarget = 0;
		}
		else if (IECSetupHardware() && !IECIsLow(IEC_ATN) && !IECIsLow(IEC_CLK))
		{
			// Called once per emulated microsecond: ~2ms of free bus.
			if (++swapIdleCycles >= 2000)
			{
				SWAPLOG("[bus free, pending swap to %u]\r\n", (unsigned)swapPendingTarget);
				reset |= SwapButton(swapPendingTarget);
				swapIdleCycles = 0;
			}
		}
		else
			swapIdleCycles = 0;
	}
	if (EmulationButtonReleased(options.GetCMDHDButtonSwap8(), prev8))
	{
		SWAPLOG("[SWAP 8 button, device %u]\r\n", (unsigned)deviceID);
		reset |= SwapButton(8);
	}
	if (EmulationButtonReleased(options.GetCMDHDButtonSwap9(), prev9))
	{
		SWAPLOG("[SWAP 9 button, device %u]\r\n", (unsigned)deviceID);
		reset |= SwapButton(9);
	}
	if (EmulationButtonReleased(options.GetCMDHDButtonWP(), prevWP))
	{
		SWAPLOG("[WRITE PROTECT button]\r\n");
		ToggleWriteProtect(is1581);
	}
	if (EmulationButtonReleased(options.GetCMDHDButtonReset(), prevReset))
	{
		SWAPLOG("[RESET button]\r\n");
		reset = true;
	}
	return reset;
}


#if defined(PI1581SUPPORTXX)
void F81Reset();
int F81Format(char* text, int size);

EXIT_TYPE Emulate1581(FileBrowser* fileBrowser)
{
	EXIT_TYPE exitReason = EXIT_UNKNOWN;
	F81Reset();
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

#if not defined(EXPERIMENTALZERO)
	core0RefreshingScreen.Acquire();
#endif
	diskCaddy.Display();
#if not defined(EXPERIMENTALZERO)
	core0RefreshingScreen.Release();
#endif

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
		if (options.GetCMDHDButtonExit() < 5)
		{
			// Same as the CMD HD: only the exit button leaves, ENTER does not.
			// Held for a second it inserts the next selected image instead.
			exitEmulation = PanelExitButton(numberOfImages > 1, panelNextDisk);
#if not defined(EXPERIMENTALZERO)
			exitEmulation |= inputMappings->KeyboardEscape();
#endif
		}
		else
			exitEmulation = inputMappings->Exit();
		bool exitDoAutoLoad = inputMappings->AutoLoad();

		{
			if (PanelButtons(true))
			{
				// The 1581 ROM only reads its device number at reset.
				pi1581.Reset();
				pi1581.SetDeviceID(deviceID);
				pi1581.m6502.Reset();
				continue;
			}
		}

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
			// With the front panel layout the buttons are taken, so: PAGE UP /
			// PAGE DOWN on a keyboard, or the exit button held (next image).
			// (prevDisk is the one that goes to the next image in the caddy.)
			bool nextDisk = PanelLayout() ? inputMappings->KeyboardNextDisk() : inputMappings->NextDisk();
			bool prevDisk = PanelLayout() ? (panelNextDisk || inputMappings->KeyboardPrevDisk()) : inputMappings->PrevDisk();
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
	// Fast serial diagnostics (not for merging): read pi1581-diag.txt on a PC.
	{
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
	return exitReason;
}
#endif

