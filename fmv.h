#ifndef FMV_H
#define FMV_H

#include "disc.h"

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

// Decoded XA audio from the STR stream
struct FmvAudio {
    std::vector<int16_t> pcm;  // interleaved stereo (L,R,L,R,...) or mono
    int freq     = 37800;
    int channels = 2;
};

// Extract XA ADPCM audio from raw disc sectors.
// strLba   : LBA of the first sector of ZMOVIE.STR on disc
// movie    : the movie entry from parseFmvToc()
// endSectorInStr : first sector of the next movie (or total sectors in file)
// Returns true if any audio was found (only works with 2352-byte BIN images).
bool extractFmvAudio(DiscImage &disc, uint32_t strLba,
                     const FmvMovie &movie, uint32_t endSectorInStr,
                     FmvAudio &out);

// Play a movie with SDL2. Pass audio=nullptr for silent playback.
void playFmv(const std::vector<uint8_t> &strData, int movieIndex,
             const FmvAudio *audio = nullptr);

// Context passed to the browser to show FMV entries alongside codec conversations
struct FmvBrowserCtx {
    std::vector<FmvMovie>  movies;   // parsed TOC
    std::vector<uint8_t>   strData;  // full ZMOVIE.STR bytes
    std::string            binPath;  // raw BIN path for audio (empty = no audio)
    uint32_t               strLba = 0; // LBA of STR on disc
};

// Check if data looks like a ZMOVIE.STR file
bool isZmovieStr(const std::vector<uint8_t> &data);

#endif // FMV_H
