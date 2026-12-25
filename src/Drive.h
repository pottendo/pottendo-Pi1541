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

#ifndef DRIVE_H
#define DRIVE_H

#include "m6522.h"
#include "DiskImage.h"
#include <stdlib.h>


// The integer drive mechanics (written for the Pi Zero) are about 4x
// cheaper than the float version. The 1571 at 2 MHz needs that time on a
// Pi 3, so the 1571 build uses them for the 1541 as well.
#if defined(EXPERIMENTALZERO) || defined(PI1571SUPPORT)
	#define FAST_CODE 1
#endif

#if defined(FAST_CODE) && !defined(__PICO2__)
inline int ceil(float num) {
	int inum = (int)num;
	if (num == (float)inum) {
		return inum;
	}
	return inum + 1;
}
#endif


class Drive
{
public:
	Drive();

	void SetVIA(m6522* pVIA)
	{
		m_pVIA = pVIA;
		pVIA->GetPortB()->SetPortOut(this, OnPortOut);
	}

	static void OnPortOut(void*, unsigned char status);

	bool Update();
#if defined(FAST_CODE)
	void DriveLoopWrite();
	void DriveLoopRead();
	void DriveLoopReadNoFluxNoCycles();
	void DriveLoopReadNoFlux();
	void DriveLoopReadNoCycles();
#endif

	void Insert(DiskImage* diskImage);
	inline const DiskImage* GetDiskImage() const { return diskImage; }
	void Eject();
	void Reset();
	inline unsigned Track() const { return headTrackPos; }
	// 1571: head (side) select. Side 1 of a D71 is stored from half track
	// HALF_TRACK_COUNT on; a single sided image has nothing on side 1.
	// Set while emulating a 1571: D71 images may be inserted.
	bool allowDoubleSided = false;
	// A byte was shifted in/out since the flag was last cleared, whether or
	// not "byte ready" (SOE, VIA2 CA2) is enabled. The 1571 polls this on
	// VIA1 PA7 at 2 MHz.
	bool byteCompleted = false;
	void SetSide(unsigned side)
	{
		side &= 1;
		if (side == this->side)
			return;
		this->side = side;
		UpdateSide();
	}
	inline unsigned Side() const { return side; }
	inline void UpdateSide()
	{
		bool doubleSided = diskImage && diskImage->IsD71();
		sideOffset = (side && doubleSided) ? HALF_TRACK_COUNT : 0;
		sideNoMedia = side && !doubleSided;
		// An MFM disk (IMD) is read by the WD1770: the GCR side sees no flux.
		if (diskImage && diskImage->IsMFM())
		{
			sideOffset = 0;
			sideNoMedia = true;
		}
		cachedheadTrackPos = -1;
		UpdateHeadSectorPosition();
	}
	inline unsigned ImageTrack() const { return headTrackPos + sideOffset; }
	inline unsigned SectorPos() const { return headBitOffset >> 3; }
	inline unsigned GetHeadBitOffset() const { return headBitOffset; }
	inline bool IsMotorOn() const { return motor; }
	inline bool IsLEDOn() const { return LED; }

	inline unsigned char GetLastHeadDirection() const { return lastHeadDirection; } // For simulated head movement sounds
private:
#if defined(FAST_CODE)
	int32_t localSeed;
	inline void ResetEncoderDecoder(unsigned int min, unsigned int /*max*/span)
	{
		UE7Counter = 16 - CLOCK_SEL_AB;	// A and B inputs of UE7 come from the VIA's CLOCK SEL A/B outputs (ie PB5/6)
		UF4Counter = 0;
		localSeed = ((localSeed * 1103515245) + 12345) & 0x7fffffff;
		fluxReversalCyclesLeft = (span) * (localSeed >> 11) + min;
	}
#else
	inline float GenerateRandomFluxReversalTime(float min, float max) { return ((max - min) * ((float)rand() / RAND_MAX)) + min; } // Inputs in micro seconds

	inline void ResetEncoderDecoder(float min, float max)
	{
		UE7Counter = CLOCK_SEL_AB;	// A and B inputs of UE7 come from the VIA's CLOCK SEL A/B outputs (ie PB5/6)
		UF4Counter = 0;
		randomFluxReversalTime = GenerateRandomFluxReversalTime(min, max);
	}
#endif
	inline void UpdateHeadSectorPosition()
	{
		// Disk spins at 300rpm = 5rps so to calculate how many 16Mhz cycles one rotation takes;-
		// 16000000 / 5 = 3200000;
		static const float CYCLES_16Mhz_PER_ROTATION = 3200000.0f;

		if (diskImage)
		{
			unsigned oldBits = bitsInTrack;
			bitsInTrack = diskImage->BitsInTrack(ImageTrack());
			if (!bitsInTrack)
				bitsInTrack = 7692 << 3;	// no GCR track here (MFM disk, empty side): any length
			// The disk keeps turning while the head steps: keep the angular
			// position (same fraction of a rotation), not the bit number, as
			// tracks differ in length (6200-7700 bytes).
			if (oldBits && oldBits != bitsInTrack)
				headBitOffset = (u32)(((u64)headBitOffset * bitsInTrack) / oldBits);
			headBitOffset %= bitsInTrack;
			cyclesPerBit = CYCLES_16Mhz_PER_ROTATION / (float)bitsInTrack;
#if defined(FAST_CODE)
			cyclesPerBitInt = cyclesPerBit;
			cyclesPerBitErrorConstant = (unsigned int)((cyclesPerBit - ((float)cyclesPerBitInt)) * static_cast<float>(0xffffffff));
			cyclesForBitErrorCounter = (unsigned int)(((cyclesForBit)-(int)(cyclesForBit)) * static_cast<float>(0xffffffff));
#endif
		}
	}

	inline void MoveHead(unsigned char headDirection)
	{
		if (lastHeadDirection != headDirection && allowDoubleSided)
		{
			// 1571: the energised phase pulls the head to the nearest half
			// track with the same position mod 4 (Reset: half track 36,
			// phase 0). At the track 0 stop the head stays put and keeps
			// its phase alignment, so after a bump it ends on a whole track
			// again; the step-counting below would leave it a half track off.
			unsigned want = (headDirection - headTrackPos) & 3;	// 1 in, 3 out, 2 opposite
			if (want == 1 && headTrackPos < HALF_TRACK_COUNT - 1)
				headTrackPos++;
			else if (want == 3 && headTrackPos > 0)
				headTrackPos--;
			lastHeadDirection = headDirection;
			UpdateHeadSectorPosition();
		}
		else if (lastHeadDirection != headDirection)
		{
			if (((lastHeadDirection - 1) & 3) == headDirection)
			{
				if (headTrackPos > 0) headTrackPos--;
				// else head bang
			}
			else if (((lastHeadDirection + 1) & 3) == headDirection)
			{
				if (headTrackPos < HALF_TRACK_COUNT - 1) headTrackPos++;
			}
			lastHeadDirection = headDirection;
			UpdateHeadSectorPosition();
		}
	}

	void DumpTrack(unsigned track); // Used for debugging disk images.

#if defined(FAST_CODE)
	inline u32 AdvanceSectorPosition(int& byteOffset)
	{
		if (++headBitOffset == bitsInTrack)
			headBitOffset = 0;
		byteOffset = headBitOffset >> 3;
		return (~headBitOffset) & 7;
	}
#else
	inline u32 AdvanceSectorPosition(int& byteOffset)
	{
		++headBitOffset %= bitsInTrack;
		byteOffset = headBitOffset >> 3;
		return (~headBitOffset) & 7;
	}
#endif
	unsigned cachedheadTrackPos = -1;
	int cachedbyteOffset = -1;
	unsigned char cachedByte = 0;
	inline bool GetNextBit()
	{
		int byteOffset;
		int bit = AdvanceSectorPosition(byteOffset);

		//Why is it faster to check both conditions here than to update the cache when moving the head?
		unsigned imageTrack = ImageTrack();
		if (sideNoMedia)
			return false;	// a single sided image seen from side 1: no flux at all
		if (byteOffset != cachedbyteOffset || cachedheadTrackPos != imageTrack)
		{
			cachedByte = diskImage->GetNextByte(imageTrack, byteOffset);
			cachedbyteOffset = byteOffset;
			cachedheadTrackPos = imageTrack;
			
		}
		return ((cachedByte >> bit) & 1) != 0;
		//return diskImage->GetNextBit(headTrackPos, byteOffset, bit);
	}

	inline void SetNextBit(bool value)
	{
		int byteOffset;
		int bit = AdvanceSectorPosition(byteOffset);
		if (!sideNoMedia)
			diskImage->SetBit(ImageTrack(), byteOffset, bit, value);
	}

	DiskImage* diskImage;
	// When swapping disks some code waits for the write protect signal to go high which will happen if a human ejects a disk.
	// Emulate this by asserting the write protect signal for a few cycles before inserting the new disk image.
	u32	newDiskImageQueuedCylesRemaining;

	// CA1 (input)
	//	- !BYTE SYNC
	// CA2 (output)
	//	- BYTE SYNC enable
	// CB1 (NC)
	//	- check pulled H/L
	// CB2 (output)
	//	- R/!W
	m6522* m_pVIA;
#if defined(FAST_CODE)
	unsigned int cyclesLeftForBit;
	unsigned int fluxReversalCyclesLeft;
	unsigned int UE7Counter;
	u32 writeShiftRegister;
	unsigned int cyclesForBitErrorCounter;
	unsigned int cyclesPerBitErrorConstant;
	unsigned int cyclesPerBitInt;
#else
	int UE7Counter;
	u8 writeShiftRegister;
#endif
	float cyclesForBit;
	u32 readShiftRegister;
	unsigned headTrackPos;
	unsigned side = 0;
	unsigned sideOffset = 0;
	bool sideNoMedia = false;
	u32 headBitOffset;
	float randomFluxReversalTime;
	int UF4Counter;
	int UE3Counter;
	int CLOCK_SEL_AB;
	bool SO;
	unsigned char lastHeadDirection;
	u32 bitsInTrack;
	float cyclesPerBit;
	bool motor;
	bool LED;
};
#endif
