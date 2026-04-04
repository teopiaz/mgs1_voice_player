#ifndef PLAYBACK_H
#define PLAYBACK_H

#include <atomic>
#include <string>
#include <vector>

struct VoxData;

extern std::atomic<bool> g_running;
extern std::atomic<bool> g_stopPlayback;

void signalHandler(int);

// Returns: 0=finished naturally, 1=user quit, 2=user stopped (ESC/Q)
int playVox(VoxData &vox, bool useLang1, bool useLang2, int bankIndex = -1);

#endif // PLAYBACK_H
