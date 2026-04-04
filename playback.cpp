#include "playback.h"
#include "miniaudio.h"
#include "vox.h"
#include "codec.h"
#include "sdl_state.h"
#include "face.h"

#include <cstdio>
#include <cstdlib>
#include <thread>
#include <chrono>

std::atomic<bool> g_running{true};
std::atomic<bool> g_stopPlayback{false};

void signalHandler(int) {
    g_running = false;
    g_stopPlayback = true;
}

int playVox(VoxData &vox, bool useLang1, bool useLang2, int bankIndex) {
    bool pickLang1 = useLang1 || (!useLang2 && vox.captionsLang1.size() >= vox.captionsLang2.size());
    auto &captions = pickLang1 ? vox.captionsLang1 : vox.captionsLang2;
    auto &trackChanges = pickLang1 ? vox.trackChangesLang1 : vox.trackChangesLang2;
    auto &lipFrames = pickLang1 ? vox.lipFramesLang1 : vox.lipFramesLang2;

    // Select best face group for this conversation's characters and refresh textures
    if (!g_faceGroups.empty()) {
        selectFaceGroup(vox.charas, bankIndex);
        for (auto &[name, tex] : g_faceTextures) SDL_DestroyTexture(tex);
        g_faceTextures.clear();
        initFaceTextures();
        for (auto &[code, tex] : g_mouthOpenTextures) SDL_DestroyTexture(tex);
        g_mouthOpenTextures.clear();
        for (auto &[code, tex] : g_mouthClosedTextures) SDL_DestroyTexture(tex);
        g_mouthClosedTextures.clear();
        for (auto &[code, tex] : g_eyeBlinkTextures) SDL_DestroyTexture(tex);
        g_eyeBlinkTextures.clear();
        g_mouthOverlayInfo.clear();
        g_eyeOverlayInfo.clear();
        initMouthTextures();
    }

    // Init audio
    ma_decoder decoder;
    ma_decoder_config decoderConfig = ma_decoder_config_init(ma_format_f32, 0, 0);
    ma_result result = ma_decoder_init_memory(vox.wavData.data(), vox.wavData.size(), &decoderConfig, &decoder);
    if (result != MA_SUCCESS) {
        fprintf(stderr, "Failed to init audio decoder: %d\n", result);
        return 1;
    }

    ma_device_config deviceConfig = ma_device_config_init(ma_device_type_playback);
    deviceConfig.playback.format   = decoder.outputFormat;
    deviceConfig.playback.channels = decoder.outputChannels;
    deviceConfig.sampleRate        = decoder.outputSampleRate;
    deviceConfig.dataCallback      = [](ma_device *device, void *output, const void *, ma_uint32 frameCount) {
        ma_decoder *dec = (ma_decoder*)device->pUserData;
        ma_decoder_read_pcm_frames(dec, output, frameCount, NULL);
    };
    deviceConfig.pUserData = &decoder;

    ma_device device;
    result = ma_device_init(NULL, &deviceConfig, &device);
    if (result != MA_SUCCESS) {
        fprintf(stderr, "Failed to init audio device: %d\n", result);
        ma_decoder_uninit(&decoder);
        return 1;
    }

    result = ma_device_start(&device);
    if (result != MA_SUCCESS) {
        fprintf(stderr, "Failed to start audio device: %d\n", result);
        ma_device_uninit(&device);
        ma_decoder_uninit(&decoder);
        return 1;
    }

    ma_uint64 totalFrames;
    ma_decoder_get_length_in_pcm_frames(&decoder, &totalFrames);
    int totalMs = (int)((double)totalFrames / decoder.outputSampleRate * 1000);

    int scanlineY = 0;
    float openAnim = 0.0f;
    bool paused = false;
    g_stopPlayback = false;
    int stableTrack = -1;
    int pendingTrack = -1;
    int pendingStartMs = 0;
    const int debounceMs = 200;

    while (g_running && !g_stopPlayback) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) g_stopPlayback = true;
            if (ev.type == SDL_KEYDOWN) {
                auto sym = ev.key.keysym.sym;
                if (sym == SDLK_q || sym == SDLK_ESCAPE)
                    g_stopPlayback = true;
                else if (sym == SDLK_SPACE) {
                    paused = !paused;
                    if (paused)
                        ma_device_stop(&device);
                    else
                        ma_device_start(&device);
                }
                else if (sym == SDLK_RIGHT || sym == SDLK_n) {
                    ma_uint64 cur;
                    ma_decoder_get_cursor_in_pcm_frames(&decoder, &cur);
                    int nowMs = (int)((double)cur / decoder.outputSampleRate * 1000);
                    bool found = false;
                    for (auto &c : captions) {
                        if (c.timeMs > nowMs + 100) {
                            ma_uint64 target = (ma_uint64)((double)c.timeMs / 1000.0 * decoder.outputSampleRate);
                            ma_decoder_seek_to_pcm_frame(&decoder, target);
                            found = true;
                            break;
                        }
                    }
                    if (!found) {
                        ma_decoder_seek_to_pcm_frame(&decoder, totalFrames);
                    }
                } else if (sym == SDLK_LEFT) {
                    ma_uint64 cur;
                    ma_decoder_get_cursor_in_pcm_frames(&decoder, &cur);
                    int nowMs = (int)((double)cur / decoder.outputSampleRate * 1000);
                    int prevTime = 0;
                    for (auto &c : captions) {
                        if (c.timeMs >= nowMs - 200) break;
                        prevTime = c.timeMs;
                    }
                    ma_uint64 target = (ma_uint64)((double)prevTime / 1000.0 * decoder.outputSampleRate);
                    ma_decoder_seek_to_pcm_frame(&decoder, target);
                }
            }
        }
        if (g_stopPlayback) break;

        ma_uint64 cursor;
        ma_decoder_get_cursor_in_pcm_frames(&decoder, &cursor);
        int posMs = (int)((double)cursor / decoder.outputSampleRate * 1000);
        if (posMs >= totalMs) break;

        int activeTrack = -1;
        for (auto &tc : trackChanges) {
            if (posMs >= tc.timeMs)
                activeTrack = tc.index;
        }

        if (activeTrack != pendingTrack) {
            pendingTrack = activeTrack;
            pendingStartMs = posMs;
        }
        if (pendingTrack != stableTrack && posMs - pendingStartMs >= debounceMs) {
            stableTrack = pendingTrack;
        }

        std::string caption;
        for (auto &c : captions) {
            if (posMs >= c.timeMs && posMs <= c.timeMs + c.durationMs) {
                caption = c.text;
                break;
            }
        }

        int mouthFrame = 0;
        for (auto &lk : lipFrames) {
            if (lk.trackIndex == activeTrack &&
                posMs >= lk.timeMs && posMs < lk.timeMs + lk.durationMs) {
                mouthFrame = lk.level;
                break;
            }
        }

        static int blinkTimer = 0;
        static int blinkFrame = 0;
        static int nextBlinkAt = 60 + rand() % 90;
        bool eyeBlink = false;
        blinkTimer++;
        if (blinkFrame > 0) {
            blinkFrame++;
            eyeBlink = (blinkFrame >= 2 && blinkFrame <= 5);
            if (blinkFrame > 6) blinkFrame = 0;
        } else if (blinkTimer >= nextBlinkAt) {
            blinkFrame = 1;
            blinkTimer = 0;
            nextBlinkAt = 60 + rand() % 90;
        }

        if (openAnim < 1.0f) openAnim += 0.09f;
        if (openAnim > 1.0f) openAnim = 1.0f;

        sdlRenderCodecFrame(g_renderer, g_window, vox, g_faceTextures,
                            stableTrack, posMs, totalMs, caption, scanlineY, bankIndex,
                            mouthFrame, eyeBlink, openAnim, paused);
        scanlineY += 2;

        std::this_thread::sleep_for(std::chrono::milliseconds(33));
    }

    bool userStopped = g_stopPlayback;
    ma_device_uninit(&device);
    ma_decoder_uninit(&decoder);
    return userStopped ? 2 : 0;
}
