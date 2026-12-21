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

#include "Pi1571.h"
#if defined(PI1571SUPPORT)
#if defined(__CIRCLE__)
#include <circle/cputhrottle.h>
#endif
#include "debug.h"
#include "Options.h"
#include "ROMs.h"
#include <string.h>
#include <stdio.h>

extern Options options;
extern u8 s_u8Memory[0xc000];
extern ROMs roms;
extern IEC_Bus* iec_bus;

Pi1571 pi1571;
///////////////////////////////////////////////////////////////////////////////////////
// 1571
//
// $0000-$0fff RAM (2 kB, mirrored)   $1800 VIA1   $1c00 VIA2
// $2000-$3fff WD1770 (4 registers, mirrored)
// $4000-$7fff 6526 CIA (fast serial)  $8000-$ffff ROM (32 kB)
//
// VIA1 port A: PA0 track 0 sensor (0 = head on track 1), PA1 fast serial
// direction (1 = out), PA2 side, PA5 1/2 MHz (1 = 2 MHz), PA7 byte ready
// (0 = a byte is ready, until VIA2 port A is read). Port B as on the 1541.
// (Wiring as in VICE's via1d1541.c / memiec.c; FSDIR polarity from the
// 1571 ROM, which sets PA1 together with the CIA's serial port output.)
///////////////////////////////////////////////////////////////////////////////////////
enum
{
	VIA1PA_TRACK0 = 0x01,
	VIA1PA_FSDIR = 0x02,
	VIA1PA_SIDE = 0x04,
	VIA1PA_2MHZ = 0x20,
	VIA1PA_BYTE_READY = 0x80,
};

#ifdef DIAG1571_LOG
///////////////////////////////////////////////////////////////////////////////////////
// 1571 diagnostics (test builds): a ring of the last events, written to
// SD:/pi1571-diag.txt when the 1571 emulation is left.
// Types 1-10 come from the CIA (see Pi1581.cpp F81Log): 1 SEND (SDR write),
// 3 RECV (byte from the host), 4 serial port mode, ...
// 11-14 WD1770 write reg 0-3, 15-18 WD1770 read reg 0-3 (only changes),
// 20 VIA1 port A out (b1 FSDIR, b2 side, b5 2 MHz), 21 job queue $00-$05 change
///////////////////////////////////////////////////////////////////////////////////////
bool g1571Diag = false;
// Set by the webserver (/diag1571.html): the emulation loop writes
// SD:/pi1571-diag-now.txt without leaving the emulation.
volatile bool g1571DumpRequest = false;
u32 g1571Loops, g1571Overruns, g1571Overruns2MHz, g1571MaxCt;
u32 g1571ProfN[2], g1571ProfMax[2];	// [0] 1 MHz loops, [1] 2 MHz loops
u64 g1571Prof[2][6];
// Inside the drive update (ARM cycles): [0] disk, [1] VIAs, [2] log,
// [3] CIA + fast serial, [4] WD1770, [5] swap/IRQ, [6] 2nd cycle VIAs, [7] 2nd cycle CIA etc.
u64 g1571Sub[2][10];	// [8] bus read (GPLEV0) at the start of the loop
// The fine timing points cost ~75 ARM cycles per microsecond themselves:
// only in a build made to measure (D71SUBPROF 1).
#define PMUR(v) asm volatile ("mrc p15,0,%0,c9,c13,0" : "=r" (v))
#define PMUS(v) PMUR(v)
#define SUBADD(m, i, d) (g1571Sub[m][i] += (d))
// ARM cycles per loop section
struct Diag1571Entry { u32 t; u16 pc; u8 type, v; };
static const u32 D71_N = 16384;	// power of two
static Diag1571Entry d71Log[D71_N];
static u32 d71Pos;
u32 d71Cycles;
static u8 d71LastWDRead[4];
static u8 d71LastJobs[6];

void Diag1571Log(unsigned char type, unsigned char value)
{
	Diag1571Entry& e = d71Log[d71Pos & (D71_N - 1)];
	e.t = d71Cycles;
	e.pc = pi1571.m6502.GetPC();
	e.type = type;
	e.v = value;
	d71Pos++;
}

// The timing figures only: after a live dump, so the next one covers only
// what happened in between.
void Diag1571ResetTiming()
{
	g1571Loops = g1571Overruns = g1571Overruns2MHz = g1571MaxCt = 0;
	memset(g1571Prof, 0, sizeof(g1571Prof));
	memset(g1571Sub, 0, sizeof(g1571Sub));
	memset(g1571ProfN, 0, sizeof(g1571ProfN));
	memset(g1571ProfMax, 0, sizeof(g1571ProfMax));
}

void Diag1571Reset()
{
	g1571Loops = g1571Overruns = g1571Overruns2MHz = g1571MaxCt = 0;
	memset(g1571Prof, 0, sizeof(g1571Prof));
	memset(g1571Sub, 0, sizeof(g1571Sub));
	memset(g1571ProfN, 0, sizeof(g1571ProfN));
	memset(g1571ProfMax, 0, sizeof(g1571ProfMax));
	d71Pos = 0;
	d71Cycles = 0;
	memset(d71LastWDRead, 0xff, sizeof(d71LastWDRead));
	memset(d71LastJobs, 0, sizeof(d71LastJobs));
}

int Diag1571Format(char* text, int size)
{
	int n = 0;
	#define D71APPEND(...) \
		do { if (n < size) n += snprintf(text + n, size - n, __VA_ARGS__); } while (0)
	D71APPEND("Pi1571 diagnostics\r\n\r\n");
	{
		// The front buttons as the emulation sees them (1 = pressed), and the pins.

		extern volatile u32 screenLockSite;
		D71APPEND("Screen lock: %s line %u core %u\r\n", screenLockSite ? "held at" : "free, last", (unsigned)(screenLockSite & 0xffffff), (unsigned)(screenLockSite >> 24));
		u32 lev = read32(ARM_GPIO_GPLEV0);
		D71APPEND("Buttons: seen %d%d%d%d%d, GPLEV0 %08x, snapshot %08x, FSEL1 %08x FSEL2 %08x\r\n",
			(int)iec_bus->GetInputButton(0), (int)iec_bus->GetInputButton(1), (int)iec_bus->GetInputButton(2),
			(int)iec_bus->GetInputButton(3), (int)iec_bus->GetInputButton(4),
			(unsigned)lev, (unsigned)IEC_Bus::DiagGplev0(), (unsigned)read32(ARM_GPIO_GPFSEL0 + 4), (unsigned)read32(ARM_GPIO_GPFSEL0 + 8));
	}
	u16 PC; u8 SP, A, X, Y, P;
	pi1571.m6502.GetRegs(PC, SP, A, X, Y, P);
	D71APPEND("CPU at exit: PC=%04x A=%02x X=%02x Y=%02x SP=%02x P=%02x, 2 MHz %d, side %u, half track %u\r\n",
		(unsigned)PC, (unsigned)A, (unsigned)X, (unsigned)Y, (unsigned)SP, (unsigned)P,
		(int)pi1571.fast2MHz, pi1571.drive.Side(), pi1571.drive.Track());
	{
		DiskImage* d = (DiskImage*)pi1571.drive.GetDiskImage();
		const DiskImage* w = pi1571.wd1770.GetDiskImage();
		D71APPEND("Disk in the drive: %s (D71 %d, MFM %d), WD1770 has %s\r\n",
			d ? d->GetName() : "none", d ? (int)d->IsD71() : 0, d ? (int)d->IsMFM() : 0,
			w ? (w == d ? "the same disk" : "another disk") : "no disk");
		D71APPEND("Disk changes: %u reported (caddy swaps), %u ignored (not a caddy swap), report pending %d\r\n",
			(unsigned)pi1571.swapCount, (unsigned)pi1571.swapIgnored, (int)pi1571.swapPending);
	}
	D71APPEND("Loop timing: %u loops, %u overran 1 us (%u of them at 2 MHz), longest %u us\r\n",
		(unsigned)g1571Loops, (unsigned)g1571Overruns, (unsigned)g1571Overruns2MHz, (unsigned)g1571MaxCt);
	for (int m = 0; m < 2; ++m)
	{
		u32 c = g1571ProfN[m] ? g1571ProfN[m] : 1;
		D71APPEND("Profile %s: %u loops, average ARM cycles: step %u, outs/led %u, buttons %u, update %u, 2nd cycle %u, total %u (max %u)\r\n",
			m ? "2 MHz" : "1 MHz", (unsigned)g1571ProfN[m],
			(unsigned)(g1571Prof[m][0] / c), (unsigned)(g1571Prof[m][1] / c), (unsigned)(g1571Prof[m][2] / c),
			(unsigned)(g1571Prof[m][3] / c), (unsigned)(g1571Prof[m][4] / c), (unsigned)(g1571Prof[m][5] / c),
			(unsigned)g1571ProfMax[m]);
#if D71SUBPROF
		D71APPEND("  inside update: disk %u, VIAs %u, log %u, CIA %u, WD1770 %u, swap/IRQ %u; 2nd cycle: VIAs %u, CIA %u\r\n",
			(unsigned)(g1571Sub[m][0] / c), (unsigned)(g1571Sub[m][1] / c), (unsigned)(g1571Sub[m][2] / c),
			(unsigned)(g1571Sub[m][3] / c), (unsigned)(g1571Sub[m][4] / c), (unsigned)(g1571Sub[m][5] / c),
			(unsigned)(g1571Sub[m][6] / c), (unsigned)(g1571Sub[m][7] / c));
		D71APPEND("  inside step: bus read %u, 6502 %u\r\n",
			(unsigned)(g1571Sub[m][8] / c), (unsigned)(g1571Prof[m][0] / c - g1571Sub[m][8] / c));
#endif
	}
	{
		// The ARM clock as it is now (a warm Pi 3B+ drops from 1400 MHz).
		u32 c0, c1, t0 = read32(ARM_SYSTIMER_CLO);
		PMUR(c0);
		while (read32(ARM_SYSTIMER_CLO) - t0 < 1000)
			;
		PMUR(c1);
		D71APPEND("ARM clock now: %u MHz (ARM cycles in 1 ms / 1000)", (unsigned)((c1 - c0) / 1000));
#if defined(__CIRCLE__)
		CCPUThrottle* th = CCPUThrottle::Get();
		if (th)
			D71APPEND(", SoC %u C, firmware clock %u MHz (max %u)", th->GetTemperature(),
				th->GetClockRate() / 1000000, th->GetMaxClockRate() / 1000000);
#endif
		D71APPEND("\r\n");
	}
	D71APPEND("RAM $00-$0f: ");
	for (int i = 0; i < 16; ++i) D71APPEND("%02x ", s_u8Memory[i]);
	D71APPEND("\r\nRAM $0200-$022f (command buffer): ");
	for (int i = 0; i < 0x30; ++i) D71APPEND("%02x ", s_u8Memory[0x200 + i]);
	D71APPEND("\r\nRAM $02a0-$02bf: ");
	for (int i = 0; i < 0x20; ++i) D71APPEND("%02x ", s_u8Memory[0x2a0 + i]);
	D71APPEND("\r\n\r\nEvents, oldest first (t in microseconds):\r\n");
	u32 count = d71Pos < D71_N ? d71Pos : D71_N;
	u32 start = d71Pos - count;
	for (u32 i = 0; i < count; ++i)
	{
		const Diag1571Entry& e = d71Log[(start + i) & (D71_N - 1)];
		const char* nm = "?";
		static const char* cia[11] = { "?", "SEND", "RECV-RD", "RECV", "MODE", "DIR", "ATN", "SEND-BUSY", "SDR-W-IN", "CLK", "DATA" };
		static const char* wd[8] = { "WD-W-CMD", "WD-W-TRK", "WD-W-SEC", "WD-W-DAT", "WD-R-STA", "WD-R-TRK", "WD-R-SEC", "WD-R-DAT" };
		char jb[16];
		if (e.type < 11) nm = cia[e.type];
		else if (e.type >= 11 && e.type <= 18) nm = wd[e.type - 11];
		else if (e.type == 20) nm = "VIA1-PA";
		else if (e.type == 27) nm = "SRQ";
		else if (e.type == 28) nm = "WD-CYL";
		else if (e.type == 29) nm = "WD-DISK";
		else if (e.type == 30) nm = "WD-INS";
		else if (e.type == 31) nm = "SWAP";
		else if (e.type == 32) nm = "SLOW";
		else if (e.type == 33) nm = "J-5D";
		else if (e.type == 34) nm = "J-4B";
		else if (e.type == 35) nm = "J-ADR";
		else if (e.type >= 21 && e.type <= 26) { snprintf(jb, sizeof(jb), "JOB%u", (unsigned)(e.type - 21)); nm = jb; }
		char c = (e.v >= 0x20 && e.v < 0x7f) ? (char)e.v : '.';
		D71APPEND("%10u %04x %-9s %02x %c\r\n", (unsigned)e.t, (unsigned)e.pc, nm, (unsigned)e.v, c);
	}
	return n;
}

static inline void Diag1571WDRead(unsigned reg, u8 value)
{
	if (d71LastWDRead[reg] != value)
	{
		d71LastWDRead[reg] = value;
		Diag1571Log(15 + reg, value);
	}
}

void Diag1571Jobs()
{
	for (int i = 0; i < 6; ++i)
		if (s_u8Memory[i] != d71LastJobs[i])
		{
			d71LastJobs[i] = s_u8Memory[i];
			Diag1571Log(21 + i, s_u8Memory[i]);
		}
}
#else
#define PMUS(v) ((v) = 0)
#define SUBADD(m, i, d) ((void)(d))
#endif // DIAG1571_LOG

u8 read6502_1571(u16 address)
{
	if (address & 0x8000)
		return roms.Read1571(address);
	switch (address >> 12)
	{
		case 0x0:
#ifdef DIAG1571_LOG
			if (address == 0x85 && g1571Diag)
			{
				// Slow serial byte (ACPTR $E9C9 returns it with LDA $85 at
				// $EA2B): ATN commands and slow data.
				u16 pc = pi1571.m6502.GetPC();
				// JiffyDOS: $B168 (bit by bit, also under ATN) and $B31C
				// (JiffyDOS transfer) return it the same way.
				if ((pc >= 0xea2b && pc <= 0xea2d) || (pc >= 0xb168 && pc <= 0xb16a) || (pc >= 0xb31c && pc <= 0xb31e) || (pc >= 0xb3b4 && pc <= 0xb3b6))
					Diag1571Log(32, s_u8Memory[0x85]);
			}
#endif // DIAG1571_LOG
			return s_u8Memory[address & 0x7ff];
		case 0x1:
			if ((address & 0x1c00) == 0x1800)
				return pi1571.VIA[0].Read(address);
			if ((address & 0x1c00) == 0x1c00)
			{
				// Reading the GCR data (VIA2 port A) clears byte ready.
				unsigned reg = address & 0xf;
				if (reg == 1 || reg == 15)
					pi1571.byteReadyLatch = false;
				return pi1571.VIA[1].Read(address);
			}
			break;
		case 0x2:
		case 0x3:
			pi1571.wdActiveCycles = 4000000;
			{
				u8 v = pi1571.wd1770.Read(address & 3);
#ifdef DIAG1571_LOG
				Diag1571WDRead(address & 3, v);
#endif // DIAG1571_LOG
				// A Read/Write Sector that ended without error (not busy, no
				// Record Not Found / CRC error) ends the swap report.
				if ((address & 3) == 0 && pi1571.swapPending && pi1571.swapReported && (pi1571.wdLastCmd & 0xc0) == 0x80 && !(v & 0x19))
					pi1571.swapPending = false;
				return v;
			}
		case 0x4: case 0x5: case 0x6: case 0x7:
			return pi1571.CIA.Read(address);
	}
	return address >> 8;	// Empty address bus
}

void write6502_1571(u16 address, const u8 value)
{
	if (address & 0x8000)
		return;
	switch (address >> 12)
	{
		case 0x0:
		{
			unsigned a = address & 0x7ff;
			u8 v = value;
			if (a == 0x5e && pi1571.swapPending && pi1571.m6502.GetPC() == 0x85f3)
			{
				// $5E: the burst status byte ($85E9 stores it here, then in $46
				// to send it). After a disk swap a failed MFM command reports
				// disk change (0B) so CP/M logs the drive in again.
				if (v & 0x0e)
				{
					v = (v & 0xf0) | 0x0b;
					pi1571.swapFix46 = true;
					pi1571.swapReported = true;
#ifdef DIAG1571_LOG
					Diag1571Log(31, 3);
#endif // DIAG1571_LOG
				}
				if (pi1571.wdBlind)
				{
					// The blinded sector command is over: give the WD1770 its
					// disk back now, the log-in checks the index pulses before
					// it sends a new command.
					pi1571.wdBlind = false;
					const DiskImage* disk = pi1571.drive.GetDiskImage();
					pi1571.wd1770.Insert(disk && disk->IsMFM() ? (DiskImage*)disk : 0);
					pi1571.wdDisk = disk;
				}
				else if (pi1571.swapReported)
					pi1571.swapPending = false;
			}
			else if (a == 0x46 && pi1571.swapFix46)
			{
				pi1571.swapFix46 = false;
				v = s_u8Memory[0x5e];
			}
			s_u8Memory[a] = v;
			break;
		}
		case 0x1:
			if ((address & 0x1c00) == 0x1800)
			{
				// $180D bit 0: the ROM clears the disk-change flag when the
				// C128 checks the disk (burst Inquire Disk $848B, Write Status
				// $85A1). The C128 knows the new disk then: nothing to report.
				if ((address & 0xf) == 0xd && (value & 1) && pi1571.swapPending && !pi1571.wdBlind)
				{
					pi1571.swapPending = false;
#ifdef DIAG1571_LOG
					Diag1571Log(31, 6);
#endif // DIAG1571_LOG
				}
				pi1571.VIA[0].Write(address, value);
			}
			else if ((address & 0x1c00) == 0x1c00)
			{
				// Writing the next GCR byte (VIA2 port A) clears byte ready as
				// well, or a write at 2 MHz would not wait for the next byte.
				unsigned reg = address & 0xf;
				if (reg == 1 || reg == 15)
					pi1571.byteReadyLatch = false;
				pi1571.VIA[1].Write(address, value);
			}
			break;
		case 0x2:
		case 0x3:
			pi1571.wdActiveCycles = 4000000;	// keep the WD1770 clocked for ~2 s
#ifdef DIAG1571_LOG
			Diag1571Log(11 + (address & 3), value);
#endif // DIAG1571_LOG
			if ((address & 3) == 0)
			{
				pi1571.wdLastCmd = value;
				// Write Track = formatting: whatever disk is in now gets a new
				// format, so there is no disk change left to report (the
				// verify read after it must see the disk).
				if ((value & 0xf0) == 0xf0 && pi1571.swapPending)
				{
					pi1571.swapPending = false;
#ifdef DIAG1571_LOG
					Diag1571Log(31, 5);
#endif // DIAG1571_LOG
				}
				// After a swap the first Read/Write Sector fails (Record Not
				// Found), so the 1571 ROM takes its own error path and the
				// status becomes 0B. Reading the sector with the old format
				// could work (Kaypro and Epson share sector numbers 1-9) and
				// CP/M would never re-check the format.
				if (pi1571.swapPending && !pi1571.swapReported && (value & 0xc0) == 0x80)
				{
					pi1571.wdBlind = true;
					pi1571.wd1770.Insert(0);
				}
				else if (pi1571.wdBlind)
				{
					pi1571.wdBlind = false;
					const DiskImage* disk = pi1571.drive.GetDiskImage();
					pi1571.wd1770.Insert(disk && disk->IsMFM() ? (DiskImage*)disk : 0);
					pi1571.wdDisk = disk;
				}
				// What the WD1770 sees when a command starts: the cylinder,
				// and disk (b0 a disk, b1 MFM, b2 side 1, b3 head on cylinder 0).
				const DiskImage* d = pi1571.wd1770.GetDiskImage();
#ifdef DIAG1571_LOG
				Diag1571Log(28, (u8)pi1571.wd1770.GetCurrentTrack());
				Diag1571Log(29, (u8)((d ? 1 : 0) | (d && d->IsMFM() ? 2 : 0) | (pi1571.drive.Side() ? 4 : 0) | (pi1571.drive.Track() < 2 ? 8 : 0)));
#endif // DIAG1571_LOG
			}
			pi1571.wd1770.Write(address & 3, value);
			break;
		case 0x4: case 0x5: case 0x6: case 0x7:
			pi1571.CIA.Write(address, value);
			break;
	}
}

static void VIA1PortA_OnPortOut_1571(void* pUserData, unsigned char status)
{
	Pi1571* pi = (Pi1571*)pUserData;
#ifdef DIAG1571_LOG
	Diag1571Log(20, status);
#endif // DIAG1571_LOG
	pi->drive.SetSide((status & VIA1PA_SIDE) ? 1 : 0);
	pi->wd1770.SetSide((status & VIA1PA_SIDE) ? 1 : 0);
	pi->fast2MHz = (status & VIA1PA_2MHZ) != 0;
	pi->SetFastSerialDirection((status & VIA1PA_FSDIR) != 0);
}

void Pi1571::SetFastSerialDirection(bool out)
{
	if (out == fastSerialOut)
		return;
	fastSerialOut = out;
	if (!out)
	{
		// The 74LS241 lets go of DATA and SRQ. DATA is the VIA's again.
		iec_bus->SetFastSerialSRQ(false);
		drivingSRQ = false;
		IOPort* portB = VIA[0].GetPortB();
		iec_bus->PortB_OnPortOut(0, portB->GetOutput() & portB->GetDirection());
	}
}

// Wire the CIA's serial port to the bus, as Pi1581::Update does for the 1581.
void Pi1571::FastSerial()
{
	if (fastSerialOut)
	{
		// SP -> DATA, CNT -> SRQ (both through inverters)
		iec_bus->SetFastSerialData(!CIA.GetPinSP());
		iec_bus->SetFastSerialSRQ(!CIA.GetPinCNT());
		drivingSRQ = !CIA.GetPinCNT();
	}
	else
	{
		// DATA -> SP, SRQ -> CNT
		CIA.SetPinSP(!iec_bus->GetPI_Data());
		if (drivingSRQ)
			drivingSRQ = false;	// still our own level, not the host's
		else
			CIA.SetPinCNT(!iec_bus->GetPI_SRQ());
	}
}

void Pi1571::Update()
{
	u32 s0, s1, s2;
	PMUS(s0);
	if (drive.Update())
	{
		byteReadyLatch = true;
		//This pin sets the overflow flag on a negative transition from TTL one to TTL zero.
		// SO is sampled at the trailing edge of P1, the cpu V flag is updated at next P1.
		m6502.SO();
	}
	PMUS(s1);
	VIA[1].Execute();
	VIA[0].Execute();
	PMUS(s2);
	{
		int m = fast2MHz ? 1 : 0;
		SUBADD(m, 0, s1 - s0);
		SUBADD(m, 1, s2 - s1);
	}

	// Byte ready: on the 1571 also wired to VIA1 PA7 (polled at 2 MHz).
	// drive.Update() returned true this microsecond: m6502.SO() was raised.
	if (drive.byteCompleted)
	{
		drive.byteCompleted = false;
		byteReadyLatch = true;
	}
	IOPort* portA = VIA[0].GetPortA();
	portA->SetInput(VIA1PA_BYTE_READY, !byteReadyLatch);
	portA->SetInput(VIA1PA_TRACK0, drive.Track() != 0);

	u32 u0, u1, u2, u3, u4;
	PMUS(u0);
#ifdef DIAG1571_LOG
	d71Cycles++;
	if ((d71Cycles & 63) == 0)
		Diag1571Jobs();
	{
		// bus lines as the drive sees them (1 = low)
		static bool la, lc, ld, ls;
		bool a = iec_bus->GetPI_Atn(), c = iec_bus->GetPI_Clock(), d = iec_bus->GetPI_Data(), q = iec_bus->GetPI_SRQ();
		if (a != la) { Diag1571Log(6, a); la = a; }
		if (c != lc) { Diag1571Log(9, c); lc = c; }
		if (d != ld) { Diag1571Log(10, d); ld = d; }
		if (q != ls) { ls = q; }	// (SRQ edges filled the log; not logged)
	}
#endif /* DIAG1571_LOG */
	PMUS(u1);
	CIAExecute();
	FastSerial();
	PMUS(u2);

	if (wdActiveCycles)
	{
		wdActiveCycles--;
		// The WD1770 reads the disk only if it is an MFM disk (IMD), on the
		// cylinder the 1571's stepper has put the head (40 tracks: every
		// second half track).
		const DiskImage* disk = drive.GetDiskImage();
		if (disk != wdDisk && !wdBlind)
		{
			wdDisk = disk;
			wd1770.Insert(disk && disk->IsMFM() ? (DiskImage*)disk : 0);
#ifdef DIAG1571_LOG
			Diag1571Log(30, (u8)((disk ? 1 : 0) | (disk && disk->IsMFM() ? 2 : 0)));
#endif /* DIAG1571_LOG */
		}
		wd1770.SetHeadTrack(drive.Track() >> 1);
		wd1770.Execute8();	// WD1770 at 8 MHz: 8 ticks
	}
	PMUS(u3);
	{
		const DiskImage* cur = drive.GetDiskImage();
		if (cur != swapLastDisk)
		{
			if (swapLastDisk && cur && !swapByUser)
			{
				// Not a caddy swap (e.g. the image was reloaded): no disk
				// change for the DOS.
				swapIgnored++;
#ifdef DIAG1571_LOG
				Diag1571Log(31, 4);
#endif /* DIAG1571_LOG */
			}
			else if (swapLastDisk && cur)
			{
				swapPending = true;
				swapReported = false;
				for (int i = 0; i < 6; ++i) swapJobs[i] = s_u8Memory[i];
				swapCount++;
#ifdef DIAG1571_LOG
				Diag1571Log(31, 1);
#endif /* DIAG1571_LOG */
			}
			swapLastDisk = cur;
			swapByUser = false;
		}
		if (swapPending)
		{
			DiskChangeJobs();
		}
	}
	SyncIRQ();
	PMUS(u4);
	{
		int m = fast2MHz ? 1 : 0;
		SUBADD(m, 2, u1 - u0);
		SUBADD(m, 3, u2 - u1);
		SUBADD(m, 4, u3 - u2);
		SUBADD(m, 5, u4 - u3);
	}
}

void Pi1571::DiskChangeJobs()
{
	for (int i = 0; i < 6; ++i)
	{
		u8 j = s_u8Memory[i];
		if (swapJobs[i] >= 0x80 && swapJobs[i] < 0xa0 && j < 0x80)
		{
			// A read or write job just ended. The DOS retries a failed job
			// many times, so every failure reports the disk change until the
			// burst status has carried it to the C128 ($5E, swapReported).
			// After that the jobs run normally: the log-in that follows
			// must see the real result (no sync = try MFM).
			if (j == 1)
			{
				if (swapReported) swapPending = false;
			}
			else if (!swapReported)
			{
				s_u8Memory[i] = j = 0x0b;
#ifdef DIAG1571_LOG
				Diag1571Log(31, 2);
#endif /* DIAG1571_LOG */
			}
		}
		swapJobs[i] = j;
	}
}

void Pi1571::UpdateSecondCycle()
{
	// At 2 MHz the VIAs and the CIA run off the CPU clock too.
	u32 v0, v1, v2;
	PMUS(v0);
	VIA[1].Execute();
	VIA[0].Execute();
	PMUS(v1);
	CIAExecute();
	FastSerial();
	VIA[0].GetPortA()->SetInput(VIA1PA_BYTE_READY, !byteReadyLatch);
	SyncIRQ();
	PMUS(v2);
	SUBADD(1, 6, v1 - v0);
	SUBADD(1, 7, v2 - v1);
}
Pi1571::Pi1571()
{
	VIA[0].ConnectIRQ(&m6502.IRQ);
	VIA[1].ConnectIRQ(&m6502.IRQ);
	CIA.ConnectIRQ(&ciaIRQ);
	drive.allowDoubleSided = true;
}

void Pi1571::Initialise()
{
	VIA[0].ConnectIRQ(&m6502.IRQ);
	VIA[1].ConnectIRQ(&m6502.IRQ);
	CIA.ConnectIRQ(&ciaIRQ);
	drive.allowDoubleSided = true;
	VIA[0].GetPortA()->SetPortOut(this, VIA1PortA_OnPortOut_1571);
}

void Pi1571::Reset()
{
	IOPort* VIABortB;

	// Must reset the VIAs first as the devices will initialise inputs (eg CA1 ports etc)
	// - VIAs will reset the inputs to a default value
	//		- devices will then set the inputs
	//			- could cause a IR_CXX IRQ
	//				- possibilities
	//					- reset while an ATN
	//					- reset while !BYTE SYNC
	//			- should be fine as VIA's functionControlRegister is reset to 0 and IRQs will be turned off
	VIA[0].Reset();
	VIA[1].Reset();
	drive.Reset();
	CIA.Reset();
	wd1770.Reset();
	wd1770.exactWrite = true;
	wd1770.indexHoleCycles = 8 * 4000;	// 4 ms
	wd1770.Insert(0);
	wdDisk = 0;
	swapLastDisk = 0;
	swapPending = false; swapFix46 = false; wdBlind = false;
#ifdef DIAG1571_LOG
	Diag1571Log(30, 0x80 | (drive.GetDiskImage() ? 1 : 0) | (drive.GetDiskImage() && drive.GetDiskImage()->IsMFM() ? 2 : 0));
#endif /* DIAG1571_LOG */
	fast2MHz = false;
	byteReadyLatch = false;
	drivingSRQ = false;
	wdActiveCycles = 0;
	fastSerialOut = false;
	// VIA1 port A inputs: PA0 track 0 sensor, PA7 byte ready, the rest
	// pulled up (VICE: $7e)
	VIA[0].GetPortA()->SetInput(0xff);
	iec_bus->Reset();
	// On a real drive the outputs look like they are being pulled high (when set to inputs) (Taking an input from the front end of an inverter)
	VIABortB = VIA[0].GetPortB();
	VIABortB->SetInput(VIAPORTPINS_DATAOUT, true);
	VIABortB->SetInput(VIAPORTPINS_CLOCKOUT, true);
	VIABortB->SetInput(VIAPORTPINS_ATNAOUT, true);
}

void Pi1571::FullReset()
{
	extern u8 globalDeviceID;
	// The ROM only reads its device number at reset.
	if (!iec_bus) return;
	Reset();
	SetDeviceID(globalDeviceID);
	m6502.Reset();
}
#endif /* PI1571SUPPORT */
