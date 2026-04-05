#include "disc.h"

#include <cstring>
#include <fstream>
#include <algorithm>

bool isDiscImage(const std::string &path) {
    std::string upper = path;
    std::transform(upper.begin(), upper.end(), upper.begin(), ::toupper);
    auto ext = upper.substr(upper.find_last_of('.') + 1);
    return ext == "BIN" || ext == "ISO" || ext == "CUE" || ext == "IMG";
}

bool discReadSector(DiscImage &disc, uint32_t lba, uint8_t *buf) {
    if (fseek(disc.fp, (long)lba * disc.sectorSize + disc.dataOffset, SEEK_SET) != 0)
        return false;
    return fread(buf, 1, 2048, disc.fp) == 2048;
}

bool discReadSectorRange(DiscImage &disc, uint32_t lba, int from, uint8_t *buf, int len) {
    if (disc.sectorSize != 2352) return false;
    if (fseek(disc.fp, (long)lba * 2352 + from, SEEK_SET) != 0) return false;
    return (int)fread(buf, 1, len, disc.fp) == len;
}

bool discDetectFormat(DiscImage &disc) {
    // Try to find ISO9660 PVD signature "CD001" at sector 16
    uint8_t buf[2048];
    // Try Mode 2 Form 1 (offset 24, sector 2352)
    disc.sectorSize = 2352; disc.dataOffset = 24;
    if (discReadSector(disc, 16, buf) && memcmp(buf + 1, "CD001", 5) == 0) return true;
    // Try Mode 1 (offset 16, sector 2352)
    disc.dataOffset = 16;
    if (discReadSector(disc, 16, buf) && memcmp(buf + 1, "CD001", 5) == 0) return true;
    // Try ISO (offset 0, sector 2048)
    disc.sectorSize = 2048; disc.dataOffset = 0;
    if (discReadSector(disc, 16, buf) && memcmp(buf + 1, "CD001", 5) == 0) return true;
    return false;
}

IsoFile discFindFile(DiscImage &disc, const std::string &targetPath) {
    uint8_t buf[2048];
    // Read PVD
    discReadSector(disc, 16, buf);
    uint32_t rootLba = *(uint32_t*)(buf + 156 + 2);
    uint32_t rootSize = *(uint32_t*)(buf + 156 + 10);

    // Split path into components (e.g. "MGS/VOX.DAT" -> ["MGS", "VOX.DAT"])
    std::vector<std::string> parts;
    std::string part;
    for (char c : targetPath) {
        if (c == '/' || c == '\\') {
            if (!part.empty()) { parts.push_back(part); part.clear(); }
        } else {
            part += toupper(c);
        }
    }
    if (!part.empty()) parts.push_back(part);

    uint32_t dirLba = rootLba;
    uint32_t dirSize = rootSize;

    for (size_t pi = 0; pi < parts.size(); pi++) {
        bool isLast = (pi == parts.size() - 1);
        // Read directory
        std::vector<uint8_t> dirData;
        for (uint32_t s = 0; s < (dirSize + 2047) / 2048; s++) {
            discReadSector(disc, dirLba + s, buf);
            dirData.insert(dirData.end(), buf, buf + 2048);
        }

        bool found = false;
        for (size_t i = 0; i < dirSize; ) {
            uint8_t recLen = dirData[i];
            if (recLen == 0) { i = (i / 2048 + 1) * 2048; continue; }
            uint8_t nameLen = dirData[i + 32];
            std::string name((char*)&dirData[i + 33], nameLen);
            // Strip ";1" version suffix
            auto semi = name.find(';');
            if (semi != std::string::npos) name = name.substr(0, semi);
            // Uppercase for comparison
            std::string nameUpper = name;
            std::transform(nameUpper.begin(), nameUpper.end(), nameUpper.begin(), ::toupper);

            uint32_t fileLba = *(uint32_t*)&dirData[i + 2];
            uint32_t fileSize = *(uint32_t*)&dirData[i + 10];
            bool isDir = dirData[i + 25] & 2;

            if (nameUpper == parts[pi]) {
                if (isLast && !isDir) {
                    return {fileLba, fileSize};
                } else if (!isLast && isDir) {
                    dirLba = fileLba;
                    dirSize = fileSize;
                    found = true;
                    break;
                }
            }
            i += recLen;
        }
        if (!found && !isLast) return {0, 0};
    }
    return {0, 0};
}

std::vector<uint8_t> discReadFile(DiscImage &disc, const IsoFile &file) {
    std::vector<uint8_t> data(file.size);
    uint8_t buf[2048];
    uint32_t sectors = (file.size + 2047) / 2048;
    for (uint32_t s = 0; s < sectors; s++) {
        discReadSector(disc, file.lba + s, buf);
        size_t copySize = std::min((size_t)2048, (size_t)(file.size - s * 2048));
        memcpy(data.data() + s * 2048, buf, copySize);
    }
    return data;
}

std::string parseCueFile(const std::string &cuePath) {
    std::ifstream f(cuePath);
    std::string line;
    while (std::getline(f, line)) {
        // Look for: FILE "something.bin" BINARY
        auto pos = line.find("FILE");
        if (pos != std::string::npos) {
            auto q1 = line.find('"', pos);
            auto q2 = line.find('"', q1 + 1);
            if (q1 != std::string::npos && q2 != std::string::npos) {
                std::string binName = line.substr(q1 + 1, q2 - q1 - 1);
                // Make path relative to .cue directory
                auto dir = cuePath.substr(0, cuePath.find_last_of("/\\") + 1);
                return dir + binName;
            }
        }
    }
    return "";
}
