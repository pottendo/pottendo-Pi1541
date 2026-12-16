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

#ifndef DISKIMAGE_H
#define DISKIMAGE_H
#include "defs.h"
#include "types.h"
#if !defined (__CIRCLE__)
#if defined(__PICO2__) || defined(ESP32)
#include "ff.h"
#else
#include "types.h"
#include "ff-local.h"
#endif
#endif
void initDiskImage(void);
#if defined(__PICO2__) || defined(ESP32)
#define READBUFFER_SIZE 1024 * 512 * 1 // Now need over 800K for D81s
#else
#define READBUFFER_SIZE 1024 * 512 * 2 // Now need over 800K for D81s
#endif

#define MAX_TRACK_LENGTH 0x2000
#define NIB_TRACK_LENGTH 0x2000

#define BAM_OFFSET 4
#define BAM_ENTRY_SIZE 4

#define DIR_ENTRY_OFFSET_TYPE 0
#define DIR_ENTRY_OFFSET_NAME 3
#define DIR_ENTRY_OFFSET_BLOCKS 28

#define DIR_ENTRY_NAME_LENGTH 18-2

static const unsigned char HALF_TRACK_COUNT = 84;
static const unsigned char D81_TRACK_COUNT = 80;

static const unsigned short G64_MAX_TRACK_LENGTH = 7928;

static const unsigned short D81_SECTOR_LENGTH = 512;

class DiskImage
{
public:
	enum DiskType
	{
		NONE,
		D64,
		G64,
		NIB,
		NBZ,
		LST,
		D71,
		D81,
		T64,
		PRG,
		RAW,
		DHD,
		IMD		// ImageDisk: MFM disks (CP/M formats) for the 1571's WD1770
	};

	DiskImage();
	~DiskImage();

	static unsigned CreateNewDiskInRAM(const char* filenameNew, const char* ID, unsigned char* destBuffer = 0);
	static unsigned CreateNewD71DiskInRAM(const char* filenameNew, const char* ID, unsigned char* destBuffer = 0);
	static unsigned CreateNewD81DiskInRAM(const char* filenameNew, const char* ID, unsigned char* destBuffer = 0);

	bool OpenD64(const FILINFO* fileInfo, unsigned char* diskImage, unsigned size);
	bool OpenG64(const FILINFO* fileInfo, unsigned char* diskImage, unsigned size);
	bool OpenNIB(const FILINFO* fileInfo, unsigned char* diskImage, unsigned size);
	bool OpenNBZ(const FILINFO* fileInfo, unsigned char* diskImage, unsigned size);
	bool OpenD71(const FILINFO* fileInfo, unsigned char* diskImage, unsigned size);
#if defined(PI1571SUPPORT)
	bool OpenIMD(const FILINFO* fileInfo, unsigned char* diskImage, unsigned size);
#endif
	bool OpenD81(const FILINFO* fileInfo, unsigned char* diskImage, unsigned size);
	bool OpenT64(const FILINFO* fileInfo, unsigned char* diskImage, unsigned size);
	bool OpenPRG(const FILINFO* fileInfo, unsigned char* diskImage, unsigned size);

	void Close();

	bool GetDecodedSector(u32 track, u32 sector, u8* buffer);

	inline unsigned char GetNextByte(u32 track, u32 byte)
	{
#if defined(EXPERIMENTALZERO)
		return tracks[(track << 13) + byte];
#else
		return TrackPtr(track)[byte];
#endif
	}

	inline bool GetNextBit(u32 track, u32 byte, u32 bit)
	{
		//if (attachedImageSize == 0)
		//	return 0;

#if defined(EXPERIMENTALZERO)
		return ((tracks[(track << 13) + byte] >> bit) & 1) != 0;
#else
		return ((TrackPtr(track)[byte] >> bit) & 1) != 0;
#endif
	}


	inline void SetBit(u32 track, u32 byte, u32 bit, bool value)
	{
		if (attachedImageSize == 0)
			return;

#if defined(EXPERIMENTALZERO)
		u8 dataOld = tracks[(track << 13) + byte];
		u8 bitMask = 1 << bit;
		if (value)
		{
			TestDirty(track, (dataOld & bitMask) == 0);
			tracks[(track << 13) + byte] |= bitMask;
		}
		else
		{
			TestDirty(track, (dataOld & bitMask) != 0);
			tracks[(track << 13) + byte] &= ~bitMask;
		}
#else
		u8 dataOld = TrackPtr(track)[byte];
		u8 bitMask = 1 << bit;
		if (value)
		{
			TestDirty(track, (dataOld & bitMask) == 0);
			TrackPtr(track)[byte] |= bitMask;
		}
		else
		{
			TestDirty(track, (dataOld & bitMask) != 0);
			TrackPtr(track)[byte] &= ~bitMask;
		}
#endif
	}

#if !defined(EXPERIMENTALZERO) && !defined(__PICO2__) && !defined(ESP32)
	// Half track storage. A D71's second side starts at half track
	// HALF_TRACK_COUNT (84): with PI1581SUPPORT the union with tracksD81
	// provides 2 * HALF_TRACK_COUNT tracks of storage.
	inline unsigned char* TrackPtr(u32 track) { return &tracks[0][0] + track * MAX_TRACK_LENGTH; }
	inline const unsigned char* TrackPtr(u32 track) const { return &tracks[0][0] + track * MAX_TRACK_LENGTH; }
#endif
#if defined(PI1571SUPPORT)
	static const unsigned D71_SIDE1_HALFTRACK = HALF_TRACK_COUNT;
#endif

	static const unsigned char SectorsPerTrack[42];

	void DumpTrack(unsigned track);

	const char* GetName() { return fileInfo->fname; }

	inline unsigned BitsInTrack(unsigned track) const { return trackLengths[track] << 3; }
	inline unsigned TrackLength(unsigned track) const { return trackLengths[track]; }

	inline bool IsD81() const { return diskType == D81; }
	inline bool IsD71() const { return diskType == D71; }
	inline bool IsMFM() const { return diskType == IMD; }
#if defined(PI1581SUPPORT)	
	inline unsigned char GetD81Byte(unsigned track, unsigned headIndex, unsigned headPos) const { return tracksD81[track][headIndex][headPos]; }
	inline void SetD81Byte(unsigned track, unsigned headIndex, unsigned headPos, unsigned char data)
	{
		if (tracksD81[track][headIndex][headPos] != data)
		{
			tracksD81[track][headIndex][headPos] = data;
			trackDirty[track] = true;
			trackUsed[track] = true;
			dirty = true;
		}
	}

	inline bool IsD81ByteASync(unsigned track, unsigned headIndex, unsigned headPos) const
	{ 
		return (trackD81SyncBits[track][headIndex][headPos >> 3] & (1 << (headPos & 7))) != 0;
	}
	inline void SetD81SyncBit(unsigned track, unsigned headIndex, unsigned headPos, bool sync)
	{
		if (sync)
			trackD81SyncBits[track][headIndex][headPos >> 3] |= 1 << (headPos & 7);
		else
			trackD81SyncBits[track][headIndex][headPos >> 3] &= ~(1 << (headPos & 7));

	}
#endif /* PI1581SUPPORT */

	static DiskType GetDiskImageTypeViaExtention(const char* diskImageName);
	static bool IsDiskImageExtention(const char* diskImageName);
	static bool IsDiskImageD81Extention(const char* diskImageName);
	static bool IsDiskImageD71Extention(const char* diskImageName);
	static bool IsDiskImageIMDExtention(const char* diskImageName);
	static bool IsLSTExtention(const char* diskImageName);
	static bool IsTextFileExtention(const char* diskImageName);
	static bool IsEditableExtention(const char* name);
	static bool IsPicFileExtention(const char* diskImageName);
	static bool IsDiskImageCMDHDExtention(const char* diskImageName);
	static bool IsPrinterFileExtension(const char *file);
	
	bool GetReadOnly() const { return readOnly; }
	void SetReadOnly(bool readOnly) { this->readOnly = readOnly; }

	unsigned LastTrackUsed();
	static void CRC(unsigned short& runningCRC, unsigned char data);
	bool IsDirty() const { return dirty; }

#if !defined(__PICO2__) && !defined(ESP32)
	//	static unsigned char readBuffer[READBUFFER_SIZE];
	static unsigned char *readBuffer;
	union
	{
#if defined(EXPERIMENTALZERO)
		unsigned char tracks[HALF_TRACK_COUNT * MAX_TRACK_LENGTH];
#else
		unsigned char tracks[HALF_TRACK_COUNT][MAX_TRACK_LENGTH];
#endif
#if defined(PI1581SUPPORT)
		unsigned char tracksD81[HALF_TRACK_COUNT][2][MAX_TRACK_LENGTH];
#endif		
	};
#else	/* for small mem-footprint allocate these dynamically */
	static unsigned char *readBuffer;
	unsigned char *tracks;
#endif

	bool WriteD64(char* name = 0);
	bool WriteG64(char* name = 0);

#if defined(PI1581SUPPORT)
	bool WriteD81(char *name = 0);
#endif	

	unsigned GetHash() const { return hash; }

	inline static unsigned GetSpeedZoneIndexD64(unsigned track)
	{
		return (track < 30) + (track < 24) + (track < 17);
	}

	static unsigned SectorsPerTrackD64(unsigned track);

private:
	void CloseD64();
	void CloseG64();
	void CloseNIB();
	void CloseNBZ();
	void CloseD71();
#if defined (PI1581SUPPORT)
	void CloseD81();
#endif	
	void CloseT64();
#if defined(PI1571SUPPORT)
	void CloseIMD();
	bool WriteIMD();
	bool BuildMFMTrack(unsigned cyl, unsigned head, unsigned nsec, unsigned sizeCode,
		const unsigned char* ids, const unsigned char* cylMap, const unsigned char* headMap,
		const unsigned char* types, const unsigned char* const* data);
	// IMD: the comment (with its 0x1a end) and the mode of each track
	// record, to write the file back. imdMode 0xff: no such track.
	char imdComment[512];
	unsigned imdCommentLength;
	unsigned char imdMode[HALF_TRACK_COUNT][2];
#endif

	bool WriteNIB();
	bool WriteNBZ();
	bool WriteD71();
	bool WriteT64(char* name = 0);

	inline void TestDirty(u32 track, bool isDirty)
	{
		if (isDirty)
		{
			trackDirty[track] = true;
			trackUsed[track] = true;
			dirty = true;
		}
	}

	bool ConvertSector(unsigned track, unsigned sector, unsigned char* buffer);
	void DecodeBlock(unsigned track, int bitIndex, unsigned char* buf, int num);
	unsigned GetID(unsigned track, unsigned char* id);
	int FindSectorHeader(unsigned track, unsigned sector, unsigned char* id);
	int FindSync(unsigned track, int bitIndex, int maxBits, int* syncStartIndex = 0);

	void OutputD81HeaderByte(unsigned char*& dest, unsigned char byte);
	void OutputD81DataByte(unsigned char*& src, unsigned char*& dest);

	static bool AddFileToRAMD64(unsigned char* ramD64, const char* name, const unsigned char* data, unsigned length);
	static unsigned char* RAMD64AddDirectoryEntry(unsigned char* ramD64, const char* name, const unsigned char* data, unsigned length);
	static int RAMD64GetSectorOffset(int track, int sector);
	static int RAMD64FreeSectors(unsigned char* ramD64);
	static bool RAMD64FindFreeSector(bool searchForwards, unsigned char* ramD64, int lastTrackUsed, int lastSectorUsed, int& track, int& sector);
	static bool RAMD64AllocateSector(unsigned char* ramD64, int track, int sector);
	static bool WriteRAMD64(unsigned char* diskImage, unsigned size);
	
	bool readOnly;
	bool dirty;
	unsigned attachedImageSize;
	DiskType diskType;
	const FILINFO* fileInfo;
	unsigned hash;

	unsigned short trackLengths[HALF_TRACK_COUNT * 2];
	union
	{
		unsigned char trackDensity[HALF_TRACK_COUNT];
#if defined(PI1581SUPPORT)		
		unsigned char trackD81SyncBits[HALF_TRACK_COUNT][2][MAX_TRACK_LENGTH >> 3];
#endif		
	};
	bool trackDirty[HALF_TRACK_COUNT * 2];
	bool trackUsed[HALF_TRACK_COUNT * 2];

	unsigned short crc;
	static const unsigned short CRC1021[256];
};

#endif
