#ifndef DISC_H
#define DISC_H

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

bool isDiscImage(const std::string &path);

struct DiscImage {
    FILE *fp = nullptr;
    int sectorSize = 2352;
    int dataOffset = 24;   // Mode 2 Form 1
};

struct IsoFile {
    uint32_t lba;
    uint32_t size;
};

bool discReadSector(DiscImage &disc, uint32_t lba, uint8_t *buf);
// Read arbitrary byte range within a raw 2352-byte sector (BIN only)
bool discReadSectorRange(DiscImage &disc, uint32_t lba, int from, uint8_t *buf, int len);
bool discDetectFormat(DiscImage &disc);
IsoFile discFindFile(DiscImage &disc, const std::string &targetPath);
std::vector<uint8_t> discReadFile(DiscImage &disc, const IsoFile &file);
std::string parseCueFile(const std::string &cuePath);

#endif // DISC_H
