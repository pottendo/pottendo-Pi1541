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

#ifndef PI1571_H
#define PI1571_H
#include "defs.h"
#if defined(PI1571SUPPORT)
#include "Drive.h"
#include "m6502.h"
#include "iec_bus.h"
#include "m8520.h"
#include "wd177x.h"

// Fine timing points inside the loop (diag file "inside update/step").
// They cost ~75 ARM cycles per microsecond themselves: 1 only in a build
// made to measure.
#ifndef D71SUBPROF
#define D71SUBPROF 0
#endif
// ATN/CLK/DATA edges in the diag log (~20 ARM cycles per microsecond).
#ifndef D71LINELOG
#define D71LINELOG 0
#endif

// The 1571: the 1541's 6502, VIAs and GCR mechanics (two sides), plus
// VIA1 port A (track 0 sensor, fast serial direction, side, 1/2 MHz,
// byte ready), a 6526 CIA at $4000 for fast serial, a WD1770 at $2000 for
// MFM disks and a 32 kB ROM. Its own object and emulation loop
// (Emulate1571 in main.cpp), like the 1581, so the 1541 loop carries none
// of it.
class Pi1571
{

public:
	Pi1571();

	void Initialise();

	void Update();				// once per microsecond
	void UpdateSecondCycle();	// the second CPU cycle of a microsecond at 2 MHz

	void Reset();
	void FullReset();

	Drive drive;
	m6522 VIA[2];

	M6502 m6502;

	m8520 CIA;
	WD177x wd1770;

	enum PortPins
	{
		VIAPORTPINS_DEVSEL0 = 0x20,	//pb5
		VIAPORTPINS_DEVSEL1 = 0x40,	//pb6
	};

	inline void SetDeviceID(u8 id)
	{
		VIA[0].GetPortB()->SetInput(VIAPORTPINS_DEVSEL0, id & 1);
		VIA[0].GetPortB()->SetInput(VIAPORTPINS_DEVSEL1, id & 2);
	}

	bool fast2MHz = false;
	bool fastSerialOut = false;
	bool byteReadyLatch = false;	// VIA1 PA7, held until VIA2 port A is read
	bool drivingSRQ = false;
	u32 wdActiveCycles = 0;			// WD1770 is clocked only while in use
	const DiskImage* wdDisk = 0;	// the image the WD1770 was given
	// Disk swap report: after a swap the first read/write job ends with
	// error 0B (disk ID mismatch), so CP/M logs the drive in again.
	const DiskImage* swapLastDisk = 0;
	bool swapPending = false;
	bool swapByUser = false;	// set by main.cpp when the caddy swaps (button/keyboard/web)
	u32 swapIgnored = 0;
	u32 swapCount = 0;		// disk changes not caused by a caddy swap
	bool swapFix46 = false;
	bool swapReported = false;	// 0B already given for this swap
	bool wdBlind = false;		// WD1770 shown no disk for the first sector command after a swap
	u8 wdLastCmd = 0;
	u8 swapJobs[6];
	void DiskChangeJobs();
	// The CPU's IRQ line is shared (wired OR) by both VIAs and the CIA. The
	// Interrupt object is a single flag that a releasing source clears even
	// when another one still pulls the line, so with three sources the
	// line is recomputed from all of them after every cycle.
	Interrupt ciaIRQ;
	inline void SyncIRQ()
	{
		if (VIA[0].IRQOutput() || VIA[1].IRQOutput() || CIA.IRQOutput())
			m6502.IRQ.Assert();
		else
			m6502.IRQ.Release();
	}

	void FastSerial();
	// The CIA's timers run only for fast serial transfers. With both
	// stopped, m8520::Execute() only clears these flags (same result,
	// without the call).
	inline void CIAExecute()
	{
		if (!CIA.timerAActive && !CIA.timerBActive && !CIA.PCAsserted)
		{
			CIA.CNTPinOld = CIA.CNTPin;
			CIA.timerAReloaded = false;
			CIA.timerBReloaded = false;
			return;
		}
		CIA.Execute();
	}
	void SetFastSerialDirection(bool out);
};

extern Pi1571 pi1571;
u8 read6502_1571(u16 address);
void write6502_1571(u16 address, const u8 value);

#endif /* PI1571SUPPORT */
#endif
