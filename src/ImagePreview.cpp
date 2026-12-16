#include "ImagePreview.h"

#include <cstdio>
#include <cstring>
#include <vector>

namespace {

unsigned sectorsOnD71Track(unsigned track)
{
	track = (track - 1) % 35 + 1;
	return track <= 17 ? 21 : track <= 24 ? 19 : track <= 30 ? 18 : 17;
}

const unsigned char* d71Sector(const unsigned char* image, unsigned size, unsigned track, unsigned sector)
{
	if (!track || track > 70 || sector >= sectorsOnD71Track(track))
		return 0;
	unsigned offset = sector;
	for (unsigned t = 1; t < track; ++t)
		offset += sectorsOnD71Track(t);
	offset *= 256;
	return offset <= size && size - offset >= 256 ? image + offset : 0;
}

unsigned le16(const unsigned char* p) { return p[0] | (p[1] << 8); }

struct IMDSector
{
	unsigned cyl, head, id, size, type;
	bool addressMatches;
	const unsigned char* data;
};

struct IMDImage
{
	std::vector<IMDSector> sectors;

	bool parse(const unsigned char* image, unsigned size)
	{
		if (size < 4 || memcmp(image, "IMD", 3))
			return false;
		unsigned p = 3;
		while (p < size && image[p] != 0x1a)
			++p;
		if (p == size)
			return false;
		++p;
		bool tracks[84][2] = {};
		while (p < size)
		{
			if (size - p < 5)
				return false;
			unsigned mode = image[p++], cyl = image[p++], head = image[p++];
			unsigned count = image[p++], code = image[p++];
			if (mode > 5 || cyl >= 84 || (head & 0x3e) || !count || count > 64 || code > 3)
				return false;
			if (tracks[cyl][head & 1])
				return false;
			tracks[cyl][head & 1] = true;
			unsigned maps = 1 + ((head & 0x80) != 0) + ((head & 0x40) != 0);
			if (size - p < count * maps)
				return false;
			const unsigned char* ids = image + p;
			const unsigned char* cylMap = (head & 0x80) ? ids + count : 0;
			const unsigned char* headMap = (head & 0x40) ? ids + count + (cylMap ? count : 0) : 0;
			p += count * maps;
			bool usedIds[256] = {};
			for (unsigned i = 0; i < count; ++i)
			{
				if (usedIds[ids[i]])
					return false;
				usedIds[ids[i]] = true;
				if (p == size)
					return false;
				unsigned type = image[p++];
				if (type > 8)
					return false;
				unsigned length = type ? ((type & 1) ? (128u << code) : 1) : 0;
				if (size - p < length)
					return false;
				bool matches = (!cylMap || cylMap[i] == cyl) &&
					(!headMap || headMap[i] <= 1);
				IMDSector s = {cyl, head & 1, ids[i], 128u << code, type, matches, image + p};
				sectors.push_back(s);
				p += length;
			}
		}
		return !sectors.empty();
	}

	bool read(unsigned cyl, unsigned head, unsigned id, unsigned length, unsigned char* out) const
	{
		for (size_t i = 0; i < sectors.size(); ++i)
		{
			const IMDSector& s = sectors[i];
			if (s.cyl != cyl || s.head != head || s.id != id)
				continue;
			if (s.size != length || !s.addressMatches || !s.type || s.type >= 5)
				return false;
			if (s.type & 1)
				memcpy(out, s.data, length);
			else
				memset(out, s.data[0], length);
			return true;
		}
		return false;
	}
};

std::string filename(const unsigned char* entry)
{
	std::string name;
	for (unsigned i = 0; i < 8 && (entry[i] & 0x7f) != ' '; ++i)
		name += (char)(entry[i] & 0x7f);
	if ((entry[8] & 0x7f) != ' ')
	{
		name += '.';
		for (unsigned i = 8; i < 11 && (entry[i] & 0x7f) != ' '; ++i)
			name += (char)(entry[i] & 0x7f);
	}
	return name;
}

bool validName(const unsigned char* entry)
{
	if ((entry[0] & 0x7f) == ' ')
		return false;
	for (unsigned i = 0; i < 11; ++i)
	{
		unsigned c = entry[i] & 0x7f;
		if (c < 0x20 || c > 0x7e || c == '/' || c == '\\')
			return false;
	}
	return true;
}

bool addCPMEntries(const unsigned char* data, unsigned length, std::list<std::string>& lines)
{
	for (unsigned offset = 0; offset < length; offset += 32)
	{
		const unsigned char* e = data + offset;
		if (e[0] == 0xe5 || (e[0] >= 0x10 && e[0] <= 0x21))
			continue;
		if (e[0] > 15 || !validName(e + 1) || e[15] > 128)
			return false;
		char user[8];
		snprintf(user, sizeof(user), "%u", e[0]);
		std::string line = std::string(user) + ": " + filename(e + 1);
		bool duplicate = false;
		for (std::list<std::string>::const_iterator it = lines.begin(); it != lines.end(); ++it)
			if (*it == line)
				duplicate = true;
		if (!duplicate)
			lines.push_back(line);
	}
	return true;
}

bool previewDOS(const IMDImage& image, std::list<std::string>& lines)
{
	unsigned char sector[512];
	if (!image.read(0, 0, 1, sizeof(sector), sector))
		return false;
	unsigned bytes = le16(sector + 11), cluster = sector[13], reserved = le16(sector + 14);
	unsigned fats = sector[16], entries = le16(sector + 17), fatSize = le16(sector + 22);
	unsigned spt = le16(sector + 24), heads = le16(sector + 26);
	unsigned total = le16(sector + 19);
	if (bytes != 512 || !cluster || (cluster & (cluster - 1)) || !reserved ||
		!fats || fats > 2 || !entries || entries > 512 || !fatSize ||
		!spt || spt > 64 || !heads || heads > 2 || !total)
		return false;
	unsigned root = reserved + fats * fatSize;
	unsigned rootSectors = (entries * 32 + 511) / 512;
	if (root + rootSectors >= total || (total - root - rootSectors) / cluster >= 4085)
		return false;

	std::list<std::string> result;
	result.push_back("MS-DOS FAT12 DIRECTORY");
	bool end = false;
	for (unsigned n = 0; n < rootSectors && !end; ++n)
	{
		unsigned lba = root + n;
		if (!image.read(lba / (spt * heads), (lba / spt) % heads, lba % spt + 1, 512, sector))
			return false;
		for (unsigned j = 0; j < 512 && n * 16 + j / 32 < entries; j += 32)
		{
			const unsigned char* e = sector + j;
			if (!e[0]) { end = true; break; }
			if (e[0] == 0xe5 || (e[11] & 0x08))
				continue;
			if (!validName(e))
				return false;
			result.push_back(filename(e) + ((e[11] & 0x10) ? " <DIR>" : ""));
		}
	}
	lines.swap(result);
	return true;
}

bool previewKaypro(const IMDImage& image, std::list<std::string>& lines)
{
	// Kaypro IV numbers its second side's sectors 10-19.
	bool heads[2] = {false, false};
	bool cylinders[40][2] = {};
	for (size_t i = 0; i < image.sectors.size(); ++i)
	{
		const IMDSector& s = image.sectors[i];
		if (s.cyl >= 40 || s.id < s.head * 10 || s.id >= s.head * 10 + 10 || s.size != 512)
			return false;
		heads[s.head] = true;
		cylinders[s.cyl][s.head] = true;
	}
	for (unsigned c = 0; c < 40; ++c)
		for (unsigned h = 0; h <= (heads[1] ? 1u : 0u); ++h)
			if (!cylinders[c][h])
				return false;
	if (!heads[0] || image.sectors.size() != (heads[1] ? 800u : 400u))
		return false;

	std::list<std::string> result;
	result.push_back("KAYPRO CP/M DIRECTORY (ASSUMED)");
	unsigned char sector[512];
	unsigned dirSectors = heads[1] ? 8 : 4;
	for (unsigned s = 0; s < dirSectors; ++s)
	{
		if (!image.read(heads[1] ? 0 : 1, heads[1] ? 1 : 0,
						(heads[1] ? 10 : 0) + s, 512, sector) ||
			!addCPMEntries(sector, 512, result))
			return false;
	}
	lines.swap(result);
	return true;
}
}

bool PreviewD71(const unsigned char* image, unsigned size, std::list<std::string>& lines)
{
	if (size != 349696 && size != 351062)
		return false;
	const unsigned char* boot = d71Sector(image, size, 1, 0);
	if (memcmp(boot, "CBM", 3) == 0 && boot[255] == 0xff)
	{
		std::list<std::string> result;
		result.push_back("C128 CP/M DIRECTORY");
		// The first 16 logical sectors use a five-sector skew, after
		// the two reserved sectors on track 1.
		for (unsigned n = 0; n < 16; ++n)
		{
			const unsigned char* data = d71Sector(image, size, 1, ((n + 2) * 5) % 21);
			if (!data || !addCPMEntries(data, 256, result))
				return false;
		}
		lines.swap(result);
		return true;
	}
	const unsigned char* bam = d71Sector(image, size, 18, 0);
	if (!bam)
		return false;
	std::list<std::string> result;
	std::string header = "0 \"";
	header.append((const char*)bam + 0x90, 16);
	header += "\" ";
	header.append((const char*)bam + 0xa2, 5);
	result.push_back(header);
	bool visited[70][21] = {};
	unsigned track = bam[0], sector = bam[1];
	static const char* types[] = {"DEL", "SEQ", "PRG", "USR", "REL", "???", "???", "???"};
	while (track)
	{
		const unsigned char* data = d71Sector(image, size, track, sector);
		if (!data || visited[track - 1][sector])
			return false;
		visited[track - 1][sector] = true;
		for (unsigned i = 0; i < 8; ++i)
		{
			const unsigned char* e = data + i * 32;
			if (!e[2])
				continue;
			char prefix[12];
			snprintf(prefix, sizeof(prefix), "%-4u \"", le16(e + 30));
			std::string line(prefix);
			unsigned length = 0;
			while (length < 16 && e[5 + length] != 0xa0)
				++length;
			line.append((const char*)e + 5, length);
			line += '"';
			line.append(16 - length, ' ');
			line += (e[2] & 0x80) ? ' ' : '*';
			line += types[e[2] & 7];
			line += (e[2] & 0x40) ? '<' : ' ';
			result.push_back(line);
		}
		track = data[0];
		sector = data[1];
	}
	unsigned free = 0;
	for (unsigned t = 0; t < 35; ++t)
	{
		if (t != 17)
			free += bam[4 + t * 4];
		free += bam[0xdd + t];
	}
	char footer[32];
	snprintf(footer, sizeof(footer), "%u BLOCKS FREE.", free);
	result.push_back(footer);
	lines.swap(result);
	return true;
}

bool PreviewIMD(const unsigned char* image, unsigned size, std::list<std::string>& lines)
{
	IMDImage disk;
	if (!disk.parse(image, size))
		return false;
	if (previewDOS(disk, lines) || previewKaypro(disk, lines))
		return true;
	lines.push_back("IMD DIRECTORY UNSUPPORTED OR UNREADABLE");
	return true;
}
