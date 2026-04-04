#include "export.h"
#include "vox.h"

#include <cstdio>
#include <fstream>

bool exportWav(const VoxData &vox, const std::string &path) {
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    f.write((const char*)vox.wavData.data(), vox.wavData.size());
    return true;
}

std::string msToTimestamp(int ms) {
    int hours = ms / 3600000;
    int minutes = (ms % 3600000) / 60000;
    int seconds = (ms % 60000) / 1000;
    int millis = ms % 1000;
    char buf[32];
    snprintf(buf, sizeof(buf), "%02d:%02d:%02d,%03d", hours, minutes, seconds, millis);
    return buf;
}

bool exportSrt(const VoxData &vox, const std::string &path) {
    auto &captions = vox.captionsLang2;
    std::ofstream f(path);
    if (!f) return false;
    for (size_t i = 0; i < captions.size(); i++) {
        f << (i + 1) << "\n";
        f << msToTimestamp(captions[i].timeMs) << " --> " << msToTimestamp(captions[i].timeMs + captions[i].durationMs) << "\n";
        f << captions[i].text << "\n\n";
    }
    return true;
}
