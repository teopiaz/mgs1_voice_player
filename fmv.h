#ifndef FMV_H
#define FMV_H

#include <cstdint>
#include <vector>
#include <string>

// ── STR Table of Contents ──

struct FmvMovie {
    uint16_t id;
    uint16_t frameCount;
    int32_t  startSector;
};

// ── Demuxed frame ──

struct FmvFrame {
    std::vector<uint8_t> mdecData;  // assembled MDEC bitstream
    int width;
    int height;
    int frameIndex;                 // 1-based
};

// Parse ZMOVIE.STR table of contents (first 2048-byte sector)
std::vector<FmvMovie> parseFmvToc(const std::vector<uint8_t> &data);

// Extract and assemble all frames from a movie
std::vector<FmvFrame> extractFmvFrames(const std::vector<uint8_t> &data,
                                       const FmvMovie &movie);

// Decode an MDEC bitstream to RGB24 pixels (width * height * 3 bytes)
bool decodeMdecFrame(const uint8_t *mdecData, int dataSize,
                     int width, int height,
                     std::vector<uint8_t> &outPixels);

// List movies to stdout
void listFmvMovies(const std::vector<uint8_t> &data);

// Play a movie with SDL2 (video only, no audio)
void playFmv(const std::vector<uint8_t> &strData, int movieIndex);

// Check if data looks like a ZMOVIE.STR file
bool isZmovieStr(const std::vector<uint8_t> &data);

#endif // FMV_H
