#include "../src/ImagePreview.h"

#include <cassert>
#include <cstring>
#include <list>
#include <string>
#include <vector>

typedef std::vector<unsigned char> Bytes;

static void put16(Bytes& data, unsigned p, unsigned value)
{
	data[p] = value & 255;
	data[p + 1] = value >> 8;
}

static void testD71()
{
	Bytes image(349696, 0);
	const unsigned bam = 0x16500, dir = bam + 256, secondSideDir = 0x2ab00;
	image[bam] = 18;
	image[bam + 1] = 1;
	memset(&image[bam + 0x90], 0xa0, 16);
	memcpy(&image[bam + 0x90], "TEST", 4);
	image[bam + 4] = 21;
	image[bam + 0xdd] = 20;
	image[dir] = 36;
	image[dir + 1] = 0;
	image[dir + 2] = 0x82;
	memset(&image[dir + 5], 0xa0, 16);
	memcpy(&image[dir + 5], "FIRST", 5);
	put16(image, dir + 30, 123);
	image[dir + 32 + 2] = 0x83;
	memcpy(&image[dir + 32 + 5], "SIXTEENCHARACTRS", 16);
	image[secondSideDir + 2] = 0x41;
	memset(&image[secondSideDir + 5], 0xa0, 16);
	memcpy(&image[secondSideDir + 5], "SECOND", 6);
	std::list<std::string> lines;
	assert(PreviewD71(image.data(), image.size(), lines));
	assert(lines.size() == 5);
	std::list<std::string>::iterator it = lines.begin();
	assert(it++->substr(0, 7) == "0 \"TEST");
	assert(*it++ == "123  \"FIRST\"            PRG ");
	assert(*it++ == "0    \"SIXTEENCHARACTRS\" USR ");
	assert(*it++ == "0    \"SECOND\"          *SEQ<");
	assert(*it == "41 BLOCKS FREE.");
	image[secondSideDir] = 18;
	image[secondSideDir + 1] = 1;
	lines.clear();
	assert(!PreviewD71(image.data(), image.size(), lines) && lines.empty());
	assert(!PreviewD71(image.data(), image.size() - 1, lines));
	image[secondSideDir] = 0;
	image.resize(351062);
	assert(PreviewD71(image.data(), image.size(), lines));
}

static Bytes header()
{
	const unsigned char bytes[] = {'I','M','D',' ',0x1a};
	return Bytes(bytes, bytes + sizeof(bytes));
}

static void track(Bytes& image, unsigned cylinder, unsigned head, unsigned count,
				  unsigned firstId, const Bytes& firstSectors)
{
	image.push_back(3);
	image.push_back(cylinder);
	image.push_back(head);
	image.push_back(count);
	image.push_back(2);
	for (unsigned s = 0; s < count; ++s)
		image.push_back(firstId + s);
	for (unsigned s = 0; s < count; ++s)
	{
		if ((s + 1) * 512 <= firstSectors.size())
		{
			image.push_back(1);
			image.insert(image.end(), firstSectors.begin() + s * 512,
						 firstSectors.begin() + (s + 1) * 512);
		}
		else
		{
			image.push_back(2);
			image.push_back(0xe5);
		}
	}
}

static void testKaypro()
{
	Bytes image = header(), dir(2048, 0xe5), empty;
	dir[0] = 0;
	memcpy(&dir[1], "HELLO   COM", 11);
	dir[15] = 128;
	memcpy(&dir[32], &dir[0], 32);
	dir[32 + 12] = 1;
	dir[64] = 2;
	memcpy(&dir[65], "HELLO   COM", 11);
	dir[64 + 15] = 1;
	for (unsigned c = 0; c < 40; ++c)
		track(image, c, 0, 10, 0, c == 1 ? dir : empty);
	std::list<std::string> lines;
	assert(PreviewIMD(image.data(), image.size(), lines));
	assert(lines.size() == 3);
	std::list<std::string>::iterator it = lines.begin();
	assert(*it++ == "KAYPRO CP/M DIRECTORY (ASSUMED)");
	assert(*it++ == "0: HELLO.COM");
	assert(*it == "2: HELLO.COM");
	image.pop_back();
	lines.clear();
	assert(!PreviewIMD(image.data(), image.size(), lines) && lines.empty());
}

static void testKayproIV()
{
	Bytes image = header(), dir(4096, 0xe5), empty;
	dir[0] = 0;
	memcpy(&dir[1], "CPMPLUS SYS", 11);
	dir[15] = 1;
	for (unsigned c = 0; c < 40; ++c)
	{
		track(image, c, 0, 10, 0, empty);
		track(image, c, 1, 10, 10, c == 0 ? dir : empty);
	}
	std::list<std::string> lines;
	assert(PreviewIMD(image.data(), image.size(), lines));
	assert(lines.size() == 2 && lines.back() == "0: CPMPLUS.SYS");
}

static void testC128CPM()
{
	Bytes image(349696, 0);
	memcpy(image.data(), "CBM", 3);
	image[255] = 0xff;
	for (unsigned n = 0; n < 16; ++n)
		memset(&image[((n + 2) * 5 % 21) * 256], 0xe5, 256);
	unsigned first = 10 * 256;
	image[first] = 0;
	memcpy(&image[first + 1], "CPM+    SYS", 11);
	image[first + 15] = 1;
	unsigned last = 1 * 256;
	image[last] = 1;
	memcpy(&image[last + 1], "TEST    COM", 11);
	image[last + 15] = 1;
	std::list<std::string> lines;
	assert(PreviewD71(image.data(), image.size(), lines));
	assert(lines.size() == 3 && lines.front() == "C128 CP/M DIRECTORY");
	assert(lines.back() == "1: TEST.COM");
}

static void testDOS()
{
	Bytes image = header(), data(9 * 512, 0);
	put16(data, 11, 512);
	data[13] = 2;
	put16(data, 14, 1);
	data[16] = 2;
	put16(data, 17, 112);
	put16(data, 19, 720);
	put16(data, 22, 2);
	put16(data, 24, 9);
	put16(data, 26, 2);
	memcpy(&data[5 * 512], "PROGRAM EXE", 11);
	memcpy(&data[5 * 512 + 32], "SUBDIR     ", 11);
	data[5 * 512 + 32 + 11] = 0x10;
	track(image, 0, 0, 9, 1, data);
	std::list<std::string> lines;
	assert(PreviewIMD(image.data(), image.size(), lines));
	assert(lines.size() == 3);
	std::list<std::string>::iterator it = lines.begin();
	assert(*it++ == "MS-DOS FAT12 DIRECTORY");
	assert(*it++ == "PROGRAM.EXE");
	assert(*it == "SUBDIR <DIR>");
	image[0] = 'X';
	lines.clear();
	assert(!PreviewIMD(image.data(), image.size(), lines) && lines.empty());
}

static void testUnsupported()
{
	Bytes image = header(), empty;
	track(image, 0, 0, 1, 1, empty);
	std::list<std::string> lines;
	assert(PreviewIMD(image.data(), image.size(), lines));
	assert(lines.size() == 1 && lines.front() == "IMD DIRECTORY UNSUPPORTED OR UNREADABLE");
}

int main()
{
	testD71();
	testKaypro();
	testKayproIV();
	testC128CPM();
	testDOS();
	testUnsupported();
}
