#include "../src/DiskImage.h"
#include "../src/ImagePreview.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <list>
#include <string>
#include <vector>

int main(int argc, char** argv)
{
	const unsigned size = 1366 * 256;
	std::vector<unsigned char> image(size + 1, 0x7e);
	assert(DiskImage::CreateNewD71DiskInRAM("/1541/TEST.d71", "42", image.data()) == size);
	assert(image[size] == 0x7e);
	const unsigned char* bam = image.data() + 0x16500;
	const unsigned char* secondBam = image.data() + 0x41000;
	assert(bam[0] == 18 && bam[1] == 1 && bam[2] == 'A' && bam[3] == 0x80);
	assert(bam[0x90] == 0xd4 && bam[0x91] == 0xc5 && bam[0x92] == 0xd3 && bam[0x93] == 0xd4);
	assert(bam[0x94] == 0xa0 && bam[0xa2] == '4' && bam[0xa3] == '2');
	assert(image[0x16600] == 0 && image[0x16601] == 0xff);
	unsigned free = 0;
	for (unsigned track = 0; track < 35; ++track)
	{
		unsigned count = track == 17 ? 0 : DiskImage::SectorsPerTrackD64(track);
		assert(bam[0xdd + track] == count);
		unsigned bitmap = secondBam[3 * track] | (secondBam[3 * track + 1] << 8) |
			(secondBam[3 * track + 2] << 16);
		assert(bitmap == (1u << count) - 1);
		if (track != 17)
			free += bam[4 + 4 * track];
		free += count;
	}
	assert(free == 1328);
	std::list<std::string> lines;
	assert(PreviewD71(image.data(), size, lines));
	assert(lines.size() == 2 && lines.back() == "1328 BLOCKS FREE.");

	if (argc == 2)
	{
		FILE* file = fopen(argv[1], "wb");
		assert(file && fwrite(image.data(), 1, size, file) == size);
		assert(fclose(file) == 0);
	}
	DiskImage::CreateNewD71DiskInRAM("abcdefghijklmnopq.D71", "xy", image.data());
	bam = image.data() + 0x16500;
	assert(memcmp(bam + 0x90, "ABCDEFGHIJKLMNOP", 16) == 0);
	assert(bam[0xa0] == 0xa0 && bam[0xa1] == 0xa0);
	assert(bam[0xa2] == 'X' && bam[0xa3] == 'Y');
	DiskImage::CreateNewD71DiskInRAM(nullptr, "00", image.data());
	assert(bam[0x97] == 0xcf && bam[0x98] == 0xa0);
}
