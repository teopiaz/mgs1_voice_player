/*
 * MGS1 Voice Player - Standalone (no Qt)
 * Plays .vox/.dmo files and browses VOX.DAT archives from Metal Gear Solid.
 *
 * Based on:
 * - https://github.com/metalgeardev/MGS1/blob/master/unDemoVox.rb by SecaProject
 * - https://github.com/ColdSauce/psxsdk/blob/master/tools/vag2wav.c
 */

#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include "stb_image.h"

#include "vox.h"
#include "face.h"
#include "disc.h"
#include "codec.h"
#include "sdl_state.h"
#include "playback.h"
#include "export.h"
#include "radio.h"
#include "fmv.h"

#include <SDL.h>

#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cmath>
#include <vector>
#include <string>
#include <fstream>
#include <iostream>
#include <algorithm>
#include <thread>
#include <chrono>
#include <atomic>
#include <csignal>
#include <map>
#include <set>
#include <unistd.h>

// browser is declared in browser.cpp
void sdlBrowser(const std::string &title, const std::vector<uint8_t> &fileData,
                const std::vector<BankEntry> &banks, bool useLang1, bool useLang2,
                const FmvBrowserCtx *fmv = nullptr);

// ── Main ──

static void printUsage(const char *prog) {
    printf("MGS1 Voice Player (standalone)\n\n");
    printf("Usage: %s <file.vox|file.dmo|VOX.DAT|DEMO.DAT> [options]\n\n", prog);
    printf("For .vox/.dmo files:\n");
    printf("  Plays the conversation directly.\n\n");
    printf("For VOX.DAT / DEMO.DAT archives:\n");
    printf("  Opens an interactive browser to select and play conversations.\n");
    printf("  (RADIO.DAT is not supported - different format)\n\n");
    printf("Options:\n");
    printf("  --lang1               Show lang1 captions (default: auto-select)\n");
    printf("  --lang2               Show lang2 captions\n");
    printf("  --bank <n>            Play bank #n directly (archive mode)\n");
    printf("  --list                List all banks (archive mode)\n");
    printf("  --faces <dir>         Path to face PNG directory\n");
    printf("  --export-wav <path>   Export audio to WAV file\n");
    printf("  --export-srt <path>   Export subtitles to SRT file\n");
    printf("  --no-play             Don't play audio (just export)\n");
    printf("  --search <text>       Search conversations by caption text or character\n");
    printf("  --disc-file <path>    File to extract from disc image (default: MGS/VOX.DAT)\n");
    printf("  --face-dat <path>     Path to FACE.DAT file\n");
    printf("  --info                Show file info only\n");
    printf("\nFMV playback (ZMOVIE.STR):\n");
    printf("  --fmv <n>             Play FMV movie #n\n");
    printf("  --list-fmv            List available FMV movies\n");
    printf("\nDisc images (.bin/.cue/.iso) are supported directly.\n");
}

static bool isArchive(const std::string &path) {
    std::string upper = path;
    std::transform(upper.begin(), upper.end(), upper.begin(), ::toupper);
    return upper.size() >= 4 && upper.substr(upper.size() - 4) == ".DAT";
}

static std::string findRadioDat(const std::string &inputPath) {
    auto dir = inputPath.substr(0, inputPath.find_last_of("/\\"));
    std::vector<std::string> candidates = {
        dir + "/RADIO.DAT",
        dir + "/../MGS/RADIO.DAT",
    };
    for (auto &c : candidates) {
        if (access(c.c_str(), R_OK) == 0) return c;
    }
    return "";
}

static std::string findZmovieStr(const std::string &inputPath) {
    auto dir = inputPath.substr(0, inputPath.find_last_of("/\\"));
    std::vector<std::string> candidates = {
        dir + "/ZMOVIE.STR",
        dir + "/../MGS/ZMOVIE.STR",
    };
    for (auto &c : candidates) {
        if (access(c.c_str(), R_OK) == 0) return c;
    }
    return "";
}

static void loadRadioAndSetAssignments(const std::vector<uint8_t> &radioData,
                                        const std::vector<BankEntry> &banks) {
    if (radioData.empty() || banks.empty()) return;
    std::vector<size_t> bankOffsets;
    bankOffsets.reserve(banks.size());
    for (auto &b : banks) bankOffsets.push_back(b.offset);
    auto assignments = parseRadioFaceAssignments(radioData, bankOffsets);
    if (!assignments.empty())
        setRadioFaceAssignments(assignments);
}

int main(int argc, char *argv[]) {
    if (argc < 2) {
        printUsage(argv[0]);
        return 1;
    }

    std::string inputPath = argv[1];
    std::string exportWavPath, exportSrtPath;
    std::string facesDir;
    std::string discFile = "MGS/VOX.DAT";
    std::string searchQuery;
    std::string faceDatArg;
    bool useLang1 = false, useLang2 = false;
    bool noPlay = false, infoOnly = false;
    bool listBanks = false;
    bool listFmv = false;
    int bankNum = -1;
    int fmvNum = -1;

    for (int i = 2; i < argc; i++) {
        std::string arg = argv[i];
        if (arg == "--lang1") useLang1 = true;
        else if (arg == "--lang2") useLang2 = true;
        else if (arg == "--export-wav" && i + 1 < argc) exportWavPath = argv[++i];
        else if (arg == "--export-srt" && i + 1 < argc) exportSrtPath = argv[++i];
        else if (arg == "--faces" && i + 1 < argc) facesDir = argv[++i];
        else if (arg == "--disc-file" && i + 1 < argc) discFile = argv[++i];
        else if (arg == "--search" && i + 1 < argc) searchQuery = argv[++i];
        else if (arg == "--face-dat" && i + 1 < argc) faceDatArg = argv[++i];
        else if (arg == "--no-play") noPlay = true;
        else if (arg == "--info") infoOnly = true;
        else if (arg == "--list") listBanks = true;
        else if (arg == "--list-fmv") listFmv = true;
        else if (arg == "--fmv" && i + 1 < argc) fmvNum = atoi(argv[++i]);
        else if (arg == "--bank" && i + 1 < argc) bankNum = atoi(argv[++i]);
        else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            printUsage(argv[0]);
            return 1;
        }
    }

    signal(SIGINT, signalHandler);

    // ── FMV mode: handle ZMOVIE.STR files ──
    // Check if the input is a ZMOVIE.STR file or if --fmv/--list-fmv was specified
    if (fmvNum >= 0 || listFmv) {
        std::vector<uint8_t> strData;

        if (isDiscImage(inputPath)) {
            // Extract ZMOVIE.STR from disc
            std::string binPath = inputPath;
            std::string upperPath = inputPath;
            std::transform(upperPath.begin(), upperPath.end(), upperPath.begin(), ::toupper);
            if (upperPath.size() >= 4 && upperPath.substr(upperPath.size() - 4) == ".CUE") {
                binPath = parseCueFile(inputPath);
                if (binPath.empty()) {
                    fprintf(stderr, "Failed to parse .cue file: %s\n", inputPath.c_str());
                    return 1;
                }
            }
            DiscImage disc;
            disc.fp = fopen(binPath.c_str(), "rb");
            if (!disc.fp) {
                fprintf(stderr, "Failed to open disc image: %s\n", binPath.c_str());
                return 1;
            }
            if (!discDetectFormat(disc)) {
                fprintf(stderr, "Not a valid disc image: %s\n", binPath.c_str());
                fclose(disc.fp);
                return 1;
            }
            auto file = discFindFile(disc, "MGS/ZMOVIE.STR");
            if (file.size == 0) {
                fprintf(stderr, "ZMOVIE.STR not found on disc.\n");
                fclose(disc.fp);
                return 1;
            }
            fprintf(stderr, "Found ZMOVIE.STR: LBA=%u, size=%.1f MB\n",
                    file.lba, file.size / (1024.0 * 1024.0));
            strData = discReadFile(disc, file);

            // Extract XA audio while disc is still open (BIN only)
            if (!listFmv && fmvNum >= 0) {
                auto movies = parseFmvToc(strData);
                if (fmvNum < (int)movies.size()) {
                    auto &m = movies[fmvNum];
                    uint32_t totalSectors = (uint32_t)(strData.size() / 2048);
                    uint32_t endSector = (fmvNum + 1 < (int)movies.size())
                                        ? (uint32_t)movies[fmvNum + 1].startSector
                                        : totalSectors;
                    FmvAudio fmvAudio;
                    if (extractFmvAudio(disc, file.lba, m, endSector, fmvAudio)) {
                        fprintf(stderr, "XA audio: %dHz %s, %.1fs\n",
                                fmvAudio.freq,
                                fmvAudio.channels == 2 ? "stereo" : "mono",
                                (double)fmvAudio.pcm.size() / (fmvAudio.freq * fmvAudio.channels));
                        fclose(disc.fp);

                        if (!isZmovieStr(strData)) {
                            fprintf(stderr, "File does not appear to be a valid ZMOVIE.STR.\n");
                            return 1;
                        }
                        initSDL();
                        playFmv(strData, fmvNum, &fmvAudio);
                        cleanupSDL();
                        return 0;
                    }
                }
            }
            fclose(disc.fp);
        } else {
            // Try to find ZMOVIE.STR next to the input file (e.g. VOX.DAT given)
            std::string strPath = inputPath;
            std::string upperInput = inputPath;
            std::transform(upperInput.begin(), upperInput.end(), upperInput.begin(), ::toupper);
            if (upperInput.find("ZMOVIE.STR") == std::string::npos) {
                std::string found = findZmovieStr(inputPath);
                if (!found.empty()) {
                    fprintf(stderr, "Found ZMOVIE.STR: %s\n", found.c_str());
                    strPath = found;
                }
            }
            std::ifstream file(strPath, std::ios::binary);
            if (!file) {
                fprintf(stderr, "Failed to open: %s\n", strPath.c_str());
                return 1;
            }
            strData.assign(std::istreambuf_iterator<char>(file),
                           std::istreambuf_iterator<char>());
            file.close();
        }

        if (!isZmovieStr(strData)) {
            fprintf(stderr, "File does not appear to be a valid ZMOVIE.STR.\n");
            return 1;
        }

        if (listFmv) {
            listFmvMovies(strData);
            return 0;
        }

        initSDL();
        playFmv(strData, fmvNum);
        cleanupSDL();
        return 0;
    }

    // Also auto-detect ZMOVIE.STR if loaded as a regular file
    {
        std::string upper = inputPath;
        std::transform(upper.begin(), upper.end(), upper.begin(), ::toupper);
        if (upper.find("ZMOVIE.STR") != std::string::npos) {
            std::ifstream file(inputPath, std::ios::binary);
            if (file) {
                std::vector<uint8_t> strData((std::istreambuf_iterator<char>(file)),
                                              std::istreambuf_iterator<char>());
                file.close();
                if (isZmovieStr(strData)) {
                    // Default to listing movies
                    listFmvMovies(strData);
                    printf("\nUse --fmv <n> to play a movie.\n");
                    return 0;
                }
            }
        }
    }

    // Load face images (PNG fallback)
    if (!facesDir.empty()) {
        g_facesDir = facesDir;
    } else {
        g_facesDir = findFacesDir(inputPath);
    }
    if (!g_facesDir.empty()) {
        loadAllFaces();
    }

    // Load FACE.DAT (from explicit path, filesystem, or disc image)
    if (!faceDatArg.empty()) {
        g_faceDatPath = faceDatArg;
    } else {
        g_faceDatPath = findFaceDat(inputPath);
    }
    if (!g_faceDatPath.empty()) {
        parseFaceDatFile(g_faceDatPath);
    }

    // If input is a disc image and FACE.DAT not yet loaded, extract from disc
    if (g_gameFaces.empty() && isDiscImage(inputPath)) {
        std::string binPath = inputPath;
        std::string upperPath = inputPath;
        std::transform(upperPath.begin(), upperPath.end(), upperPath.begin(), ::toupper);
        if (upperPath.size() >= 4 && upperPath.substr(upperPath.size() - 4) == ".CUE")
            binPath = parseCueFile(inputPath);
        if (!binPath.empty()) {
            DiscImage disc;
            disc.fp = fopen(binPath.c_str(), "rb");
            if (disc.fp && discDetectFormat(disc)) {
                auto faceDatFile = discFindFile(disc, "MGS/FACE.DAT");
                if (faceDatFile.size > 0) {
                    fprintf(stderr, "Loading FACE.DAT from disc...\n");
                    auto faceDatData = discReadFile(disc, faceDatFile);
                    parseFaceDat(faceDatData);
                }
                fclose(disc.fp);
            } else if (disc.fp) {
                fclose(disc.fp);
            }
        }
    }

    // Apply hardcoded face mapping
    initFaceMapping();
    if (!g_gameFaces.empty() && !g_faceMapping.empty()) {
        applyFaceMapping();
    }

    // ── Disc image mode ──
    if (isDiscImage(inputPath)) {
        std::string binPath = inputPath;
        std::string upperPath = inputPath;
        std::transform(upperPath.begin(), upperPath.end(), upperPath.begin(), ::toupper);
        if (upperPath.size() >= 4 && upperPath.substr(upperPath.size() - 4) == ".CUE") {
            binPath = parseCueFile(inputPath);
            if (binPath.empty()) {
                fprintf(stderr, "Failed to parse .cue file: %s\n", inputPath.c_str());
                return 1;
            }
        }

        DiscImage disc;
        disc.fp = fopen(binPath.c_str(), "rb");
        if (!disc.fp) {
            fprintf(stderr, "Failed to open disc image: %s\n", binPath.c_str());
            return 1;
        }

        if (!discDetectFormat(disc)) {
            fprintf(stderr, "Not a valid ISO9660 disc image: %s\n", binPath.c_str());
            fclose(disc.fp);
            return 1;
        }
        fprintf(stderr, "Disc image: %s (sector=%d, data offset=%d)\n",
                binPath.c_str(), disc.sectorSize, disc.dataOffset);

        auto file = discFindFile(disc, discFile);
        if (file.size == 0) {
            fprintf(stderr, "File not found on disc: %s\n", discFile.c_str());
            fclose(disc.fp);
            return 1;
        }
        fprintf(stderr, "Found %s: LBA=%u, size=%.1f MB\n",
                discFile.c_str(), file.lba, file.size / (1024.0 * 1024.0));

        // Try to load FACE.DAT from disc if not already loaded
        if (g_gameFaces.empty() && g_faceDatPath.empty()) {
            auto faceDatFile = discFindFile(disc, "MGS/FACE.DAT");
            if (faceDatFile.size > 0) {
                fprintf(stderr, "Found FACE.DAT on disc: LBA=%u, size=%.1f KB\n",
                        faceDatFile.lba, faceDatFile.size / 1024.0);
                auto faceDatData = discReadFile(disc, faceDatFile);
                parseFaceDat(faceDatData);
            }
        }

        // Try to load RADIO.DAT from disc for face assignments
        std::vector<uint8_t> radioData;
        auto radioDatFile = discFindFile(disc, "MGS/RADIO.DAT");
        if (radioDatFile.size > 0) {
            fprintf(stderr, "Found RADIO.DAT on disc: LBA=%u, size=%.1f KB\n",
                    radioDatFile.lba, radioDatFile.size / 1024.0);
            radioData = discReadFile(disc, radioDatFile);
        }

        fprintf(stderr, "Reading from disc...\n");
        auto fileData = discReadFile(disc, file);

        // Try to load ZMOVIE.STR for FMV entries in the browser
        FmvBrowserCtx fmvCtx;
        {
            auto strFile = discFindFile(disc, "MGS/ZMOVIE.STR");
            if (strFile.size > 0) {
                fprintf(stderr, "Found ZMOVIE.STR: LBA=%u, size=%.1f MB\n",
                        strFile.lba, strFile.size / (1024.0 * 1024.0));
                fmvCtx.strData = discReadFile(disc, strFile);
                fmvCtx.movies  = parseFmvToc(fmvCtx.strData);
                fmvCtx.binPath = binPath;
                fmvCtx.strLba  = strFile.lba;
            }
        }
        fclose(disc.fp);

        fprintf(stderr, "Scanning banks...\n");
        auto banks = scanArchive(fileData);
        fprintf(stderr, "Found %zu conversations\n", banks.size());

        // Parse RADIO.DAT face assignments
        if (!radioData.empty() && !banks.empty())
            loadRadioAndSetAssignments(radioData, banks);

        if (banks.empty()) return 1;

        std::string archiveName = discFile;
        auto slash = archiveName.find_last_of("/\\");
        if (slash != std::string::npos) archiveName = archiveName.substr(slash + 1);

        if (listBanks) {
            printf("%-6s  %-6s  %-6s  %-4s  %-40s  %s\n", "Bank", "Time", "Rate", "Ch", "Characters", "Captions");
            for (size_t i = 0; i < banks.size(); i++) {
                auto &b = banks[i];
                std::string charaStr;
                for (size_t c = 0; c < b.charas.size(); c++) {
                    if (c > 0) charaStr += ", ";
                    charaStr += b.charas[c];
                }
                if (charaStr.empty()) charaStr = "-";
                char durStr[16];
                if (b.durationSec >= 60)
                    snprintf(durStr, sizeof(durStr), "%d:%02d", b.durationSec / 60, b.durationSec % 60);
                else
                    snprintf(durStr, sizeof(durStr), "0:%02d", b.durationSec);
                printf("%-6zu  %-6s  %-6d  %-4d  %-40s  %d\n",
                       i, durStr, b.sampleRate, b.channels, charaStr.c_str(),
                       b.numCaptionsLang1 + b.numCaptionsLang2);
            }
            return 0;
        }

        if (bankNum >= 0) {
            if (bankNum >= (int)banks.size()) {
                fprintf(stderr, "Bank %d out of range (0-%zu)\n", bankNum, banks.size() - 1);
                return 1;
            }
            auto &b = banks[bankNum];
            std::vector<uint8_t> bankData(fileData.begin() + b.offset,
                                          fileData.begin() + b.offset + b.size);
            VoxData vox;
            char bankName[32];
            snprintf(bankName, sizeof(bankName), "bank_%d.vox", bankNum);
            if (!parseVoxBuffer(bankData, bankName, vox)) return 1;
            printf("Bank %d: %dHz / %s\n", bankNum, vox.sampleRate,
                   vox.channels < 2 ? "Mono" : "Stereo");
            if (!noPlay && !infoOnly) {
                initSDL(); initFaceTextures(); initMouthTextures();
                playVox(vox, useLang1, useLang2, bankNum);
                cleanupSDL();
            }
            return 0;
        }

        initSDL(); initFaceTextures(); initMouthTextures();
        sdlBrowser(archiveName, fileData, banks, useLang1, useLang2,
                   fmvCtx.movies.empty() ? nullptr : &fmvCtx);
        cleanupSDL();
        return 0;
    }

    // ── Archive mode ──
    if (isArchive(inputPath)) {
        fprintf(stderr, "Loading archive: %s\n", inputPath.c_str());
        std::ifstream file(inputPath, std::ios::binary);
        if (!file) {
            fprintf(stderr, "Failed to open: %s\n", inputPath.c_str());
            return 1;
        }
        std::vector<uint8_t> fileData((std::istreambuf_iterator<char>(file)),
                                       std::istreambuf_iterator<char>());
        file.close();
        fprintf(stderr, "File size: %.1f MB\n", fileData.size() / (1024.0 * 1024.0));

        fprintf(stderr, "Scanning banks...\n");
        auto banks = scanArchive(fileData);
        fprintf(stderr, "Found %zu conversations\n", banks.size());

        if (banks.empty()) {
            fprintf(stderr, "No conversations found in archive.\n");
            return 1;
        }

        // Try to load RADIO.DAT from filesystem for face assignments
        std::string radioDatPath = findRadioDat(inputPath);
        if (!radioDatPath.empty()) {
            fprintf(stderr, "Loading RADIO.DAT from %s\n", radioDatPath.c_str());
            std::ifstream radioFile(radioDatPath, std::ios::binary);
            if (radioFile) {
                std::vector<uint8_t> radioData((std::istreambuf_iterator<char>(radioFile)),
                                                std::istreambuf_iterator<char>());
                radioFile.close();
                loadRadioAndSetAssignments(radioData, banks);
            }
        }

        // --list mode
        if (listBanks) {
            printf("%-6s  %-6s  %-6s  %-4s  %-40s  %s\n", "Bank", "Time", "Rate", "Ch", "Characters", "Captions");
            for (size_t i = 0; i < banks.size(); i++) {
                auto &b = banks[i];
                std::string charaStr;
                for (size_t c = 0; c < b.charas.size(); c++) {
                    if (c > 0) charaStr += ", ";
                    charaStr += b.charas[c];
                }
                if (charaStr.empty()) charaStr = "-";
                char durStr[16];
                if (b.durationSec >= 60)
                    snprintf(durStr, sizeof(durStr), "%d:%02d", b.durationSec / 60, b.durationSec % 60);
                else
                    snprintf(durStr, sizeof(durStr), "0:%02d", b.durationSec);
                printf("%-6zu  %-6s  %-6d  %-4d  %-40s  %d\n",
                       i, durStr, b.sampleRate, b.channels, charaStr.c_str(),
                       b.numCaptionsLang1 + b.numCaptionsLang2);
            }
            return 0;
        }

        // --search mode (CLI output only)
        if (!searchQuery.empty() && bankNum < 0) {
            auto results = searchBanks(banks, searchQuery);
            printf("Search: \"%s\" - %zu matches\n\n", searchQuery.c_str(), results.size());
            printf("%-6s  %-22s  %s\n", "Bank", "Characters", "Caption");
            int prevW = 60;
            for (int bi : results) {
                auto &b = banks[bi];
                std::string charaStr;
                for (size_t c = 0; c < b.charas.size(); c++) {
                    if (c > 0) charaStr += ", ";
                    charaStr += b.charas[c];
                }
                if ((int)charaStr.length() > 20) charaStr = charaStr.substr(0, 20) + "..";
                if (charaStr.empty()) charaStr = "-";
                std::string preview = b.firstCaption;
                for (auto &c2 : preview) if (c2 == '\n') c2 = ' ';
                if ((int)preview.length() > prevW - 1)
                    preview = preview.substr(0, prevW - 4) + "...";
                printf("%-6d  %-22s  %s\n", bi, charaStr.c_str(), preview.c_str());
            }
            return 0;
        }

        // --bank N mode: play specific bank
        if (bankNum >= 0) {
            if (bankNum >= (int)banks.size()) {
                fprintf(stderr, "Bank %d out of range (0-%zu)\n", bankNum, banks.size() - 1);
                return 1;
            }
            auto &b = banks[bankNum];
            std::vector<uint8_t> bankData(fileData.begin() + b.offset,
                                          fileData.begin() + b.offset + b.size);
            VoxData vox;
            char bankName[32];
            snprintf(bankName, sizeof(bankName), "bank_%d.vox", bankNum);

            if (!parseVoxBuffer(bankData, bankName, vox)) {
                fprintf(stderr, "Failed to parse bank %d\n", bankNum);
                return 1;
            }

            printf("Bank %d: %dHz / %s\n", bankNum, vox.sampleRate,
                   vox.channels < 2 ? "Mono" : "Stereo");
            printf("Characters: ");
            for (size_t i = 0; i < vox.charas.size(); i++) {
                if (i > 0) printf(", ");
                printf("%s", vox.charas[i].c_str());
            }
            printf("\n");

            if (!exportWavPath.empty()) {
                if (exportWav(vox, exportWavPath))
                    printf("Exported WAV: %s\n", exportWavPath.c_str());
            }
            if (!exportSrtPath.empty()) {
                if (exportSrt(vox, exportSrtPath))
                    printf("Exported SRT: %s\n", exportSrtPath.c_str());
            }
            if (!noPlay && !infoOnly) {
                initSDL(); initFaceTextures(); initMouthTextures();
                playVox(vox, useLang1, useLang2, bankNum);
                cleanupSDL();
            }
            return 0;
        }

        // Try to load ZMOVIE.STR from the filesystem for FMV browser entries
        FmvBrowserCtx fmvCtx;
        {
            std::string strPath = findZmovieStr(inputPath);
            if (!strPath.empty()) {
                std::ifstream sf(strPath, std::ios::binary);
                if (sf) {
                    fmvCtx.strData.assign(std::istreambuf_iterator<char>(sf), {});
                    sf.close();
                    fmvCtx.movies = parseFmvToc(fmvCtx.strData);
                    // No binPath: filesystem STR has no raw sectors for audio
                }
            }
        }

        // Interactive browser (default for archives)
        initSDL(); initFaceTextures(); initMouthTextures();
        std::string archiveName = inputPath;
        auto slash = archiveName.find_last_of("/\\");
        if (slash != std::string::npos) archiveName = archiveName.substr(slash + 1);
        sdlBrowser(archiveName, fileData, banks, useLang1, useLang2,
                   fmvCtx.movies.empty() ? nullptr : &fmvCtx);
        cleanupSDL();
        return 0;
    }

    // ── Single file mode ──
    VoxData vox;
    if (!parseVoxFile(inputPath, vox)) {
        return 1;
    }

    printf("File: %s\n", vox.fileName.c_str());
    printf("Format: %dHz / %s\n", vox.sampleRate, vox.channels < 2 ? "Mono" : "Stereo");
    printf("Characters: ");
    for (size_t i = 0; i < vox.charas.size(); i++) {
        if (i > 0) printf(", ");
        printf("%s", vox.charas[i].c_str());
    }
    printf("\n");
    printf("Captions Lang1: %zu, Lang2: %zu\n", vox.captionsLang1.size(), vox.captionsLang2.size());

    if (!exportWavPath.empty()) {
        if (exportWav(vox, exportWavPath))
            printf("Exported WAV: %s\n", exportWavPath.c_str());
        else
            fprintf(stderr, "Failed to export WAV\n");
    }
    if (!exportSrtPath.empty()) {
        if (exportSrt(vox, exportSrtPath))
            printf("Exported SRT: %s\n", exportSrtPath.c_str());
        else
            fprintf(stderr, "Failed to export SRT\n");
    }

    if (infoOnly || noPlay) return 0;

    initSDL();
    initFaceTextures();
    initMouthTextures();
    playVox(vox, useLang1, useLang2);
    cleanupSDL();
    return 0;
}
