#include "codec.h"
#include "sdl_state.h"
#include "vox.h"
#include "face.h"
#include "playback.h"

#include <cstdio>
#include <algorithm>
#include <thread>
#include <chrono>

// Helper to get the actual bank index from the view index
static int getBankIndex(const std::vector<int> &filteredIndices, int viewIdx) {
    return filteredIndices.empty() ? viewIdx : filteredIndices[viewIdx];
}

static int getViewSize(const std::vector<int> &filteredIndices, int totalBanks) {
    return filteredIndices.empty() ? totalBanks : (int)filteredIndices.size();
}

// Render one frame of the browser
static void renderBrowser(int winW, int winH,
                          const std::string &title, const std::vector<BankEntry> &banks,
                          const std::vector<int> &filteredIndices,
                          const std::string &searchQuery, bool searching,
                          int selected, int scrollOffset, int &pageSize) {
    int viewSize = getViewSize(filteredIndices, (int)banks.size());
    int marginX = 20, marginY = 12;
    int titleScale = 2, listScale = 1;
    int titleLineH = 8 * titleScale + 6;
    int listLineH = 8 * listScale + 5;
    int listCharW = 8 * listScale;

    SDL_Color greenBright = {80, 200, 120, 255};
    SDL_Color greenDim    = {40, 100, 55, 255};
    SDL_Color greenActive = {100, 240, 150, 255};
    SDL_Color white       = {200, 220, 205, 255};
    SDL_Color dimGray     = {90, 105, 90, 255};

    SDL_SetRenderDrawColor(g_renderer, 6, 12, 6, 255);
    SDL_RenderClear(g_renderer);

    // Title
    char titleBuf[256];
    if (searchQuery.empty()) {
        snprintf(titleBuf, sizeof(titleBuf), "MGS1 Voice Player -- %s (%zu conversations)",
                 title.c_str(), banks.size());
    } else {
        snprintf(titleBuf, sizeof(titleBuf), "Search: %s (%d matches)",
                 searchQuery.c_str(), viewSize);
    }
    sdlDrawText(g_renderer, marginX, marginY, titleBuf, greenBright, titleScale);

    int divY = marginY + titleLineH + 2;
    SDL_SetRenderDrawColor(g_renderer, 25, 60, 35, 255);
    SDL_Rect divider = {marginX, divY, winW - marginX * 2, 1};
    SDL_RenderFillRect(g_renderer, &divider);

    // Column layout
    int headerY = divY + 6;
    int colBank    = marginX;
    int colDur     = marginX + 6 * listCharW;
    int colChara   = marginX + 12 * listCharW;
    int colCaption = marginX + 34 * listCharW;
    int maxCharaChars = 20;
    int maxCaptionChars = std::max(1, (winW - colCaption - marginX) / listCharW);

    sdlDrawText(g_renderer, colBank, headerY, "BANK", greenDim, listScale);
    sdlDrawText(g_renderer, colDur, headerY, "TIME", greenDim, listScale);
    sdlDrawText(g_renderer, colChara, headerY, "CHARACTERS", greenDim, listScale);
    sdlDrawText(g_renderer, colCaption, headerY, "CAPTION", greenDim, listScale);

    int sepY = headerY + 8 * listScale + 3;
    SDL_SetRenderDrawColor(g_renderer, 20, 45, 28, 255);
    SDL_Rect sep = {marginX, sepY, winW - marginX * 2, 1};
    SDL_RenderFillRect(g_renderer, &sep);

    int listY = sepY + 4;
    int footerH = 40;
    int availH = winH - listY - footerH;
    int visibleItems = std::max(1, availH / listLineH);
    pageSize = visibleItems;

    int end = std::min(viewSize, scrollOffset + visibleItems);

    for (int vi = scrollOffset; vi < end; vi++) {
        int bi = getBankIndex(filteredIndices, vi);
        if (bi < 0 || bi >= (int)banks.size()) continue;
        auto &b = banks[bi];
        int y = listY + (vi - scrollOffset) * listLineH;

        if (vi == selected) {
            SDL_SetRenderDrawBlendMode(g_renderer, SDL_BLENDMODE_BLEND);
            SDL_SetRenderDrawColor(g_renderer, 30, 100, 50, 100);
            SDL_Rect hlRect = {marginX - 2, y - 1, winW - marginX * 2 + 4, listLineH};
            SDL_RenderFillRect(g_renderer, &hlRect);
            SDL_SetRenderDrawBlendMode(g_renderer, SDL_BLENDMODE_NONE);
        }

        SDL_Color textCol = (vi == selected) ? greenActive : white;
        SDL_Color capCol  = (vi == selected) ? greenBright : dimGray;

        // Bank number
        char numBuf[16];
        snprintf(numBuf, sizeof(numBuf), "%d", bi);
        sdlDrawText(g_renderer, colBank, y, numBuf, capCol, listScale);

        // Duration
        char durBuf[16];
        if (b.durationSec >= 60)
            snprintf(durBuf, sizeof(durBuf), "%d:%02d", b.durationSec / 60, b.durationSec % 60);
        else
            snprintf(durBuf, sizeof(durBuf), "0:%02d", b.durationSec);
        sdlDrawText(g_renderer, colDur, y, durBuf, capCol, listScale);

        // Characters
        std::string charaStr;
        for (size_t c = 0; c < b.charas.size(); c++) {
            if (c > 0) charaStr += ", ";
            charaStr += b.charas[c];
        }
        if ((int)charaStr.length() > maxCharaChars)
            charaStr = charaStr.substr(0, maxCharaChars - 2) + "..";
        if (charaStr.empty()) charaStr = "-";
        sdlDrawText(g_renderer, colChara, y, charaStr.c_str(), textCol, listScale);

        // Caption preview
        std::string preview = b.firstCaption;
        for (auto &ch : preview) if (ch == '\n') ch = ' ';
        while (!preview.empty() && preview[0] == ' ') preview.erase(0, 1);
        if ((int)preview.length() > maxCaptionChars - 1)
            preview = preview.substr(0, maxCaptionChars - 3) + "...";
        sdlDrawText(g_renderer, colCaption, y, preview.c_str(), capCol, listScale);
    }

    // Footer
    int footerDivY = winH - footerH;
    SDL_SetRenderDrawColor(g_renderer, 25, 60, 35, 255);
    SDL_Rect footerDiv = {marginX, footerDivY, winW - marginX * 2, 1};
    SDL_RenderFillRect(g_renderer, &footerDiv);

    int footerY = footerDivY + 6;
    if (searching) {
        char searchBuf[256];
        snprintf(searchBuf, sizeof(searchBuf), "Search: %s_", searchQuery.c_str());
        sdlDrawText(g_renderer, marginX, footerY, searchBuf, greenActive, listScale);
        sdlDrawText(g_renderer, marginX, footerY + listLineH,
                    "Type to search   ENTER Confirm   ESC Cancel", dimGray, listScale);
    } else {
        sdlDrawText(g_renderer, marginX, footerY,
                    "UP/DOWN Navigate   ENTER Play   / Search   Q Quit", greenDim, listScale);
        if (viewSize > 0) {
            char posBuf[64];
            snprintf(posBuf, sizeof(posBuf), "%d-%d of %d", scrollOffset + 1, end, viewSize);
            int posW = sdlTextWidth(posBuf, listScale);
            sdlDrawText(g_renderer, winW - marginX - posW, footerY, posBuf, dimGray, listScale);
        }
    }

    SDL_RenderPresent(g_renderer);
}

void sdlBrowser(const std::string &title, const std::vector<uint8_t> &fileData,
                const std::vector<BankEntry> &banks, bool useLang1, bool useLang2) {
    int selected = 0;
    int scrollOffset = 0;
    int pageSize = 35;
    std::string searchQuery;
    std::vector<int> filteredIndices;
    bool searching = false;

    SDL_StartTextInput();

    while (g_running) {
        int viewSize = getViewSize(filteredIndices, (int)banks.size());

        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) {
                g_running = false;
                break;
            }
            if (searching) {
                if (ev.type == SDL_KEYDOWN) {
                    if (ev.key.keysym.sym == SDLK_ESCAPE) {
                        searching = false;
                        searchQuery.clear();
                        filteredIndices.clear();
                        selected = 0;
                        scrollOffset = 0;
                    } else if (ev.key.keysym.sym == SDLK_RETURN) {
                        searching = false;
                        if (!searchQuery.empty()) {
                            filteredIndices = searchBanks(banks, searchQuery);
                            selected = 0;
                            scrollOffset = 0;
                        }
                    } else if (ev.key.keysym.sym == SDLK_BACKSPACE) {
                        if (!searchQuery.empty()) {
                            searchQuery.pop_back();
                            if (searchQuery.empty()) {
                                filteredIndices.clear();
                            } else {
                                filteredIndices = searchBanks(banks, searchQuery);
                            }
                            selected = 0;
                            scrollOffset = 0;
                        }
                    }
                } else if (ev.type == SDL_TEXTINPUT) {
                    searchQuery += ev.text.text;
                    if (searchQuery.length() >= 2) {
                        filteredIndices = searchBanks(banks, searchQuery);
                    }
                    selected = 0;
                    scrollOffset = 0;
                }
            } else {
                if (ev.type == SDL_KEYDOWN) {
                    auto sc = ev.key.keysym.scancode;
                    auto sym = ev.key.keysym.sym;
                    if (sym == SDLK_q) {
                        g_running = false;
                    } else if (sym == SDLK_SLASH || sym == SDLK_f) {
                        searching = true;
                        searchQuery.clear();
                        filteredIndices.clear();
                        selected = 0;
                        scrollOffset = 0;
                        SDL_FlushEvent(SDL_TEXTINPUT);
                    } else if (sym == SDLK_ESCAPE) {
                        if (!searchQuery.empty()) {
                            searchQuery.clear();
                            filteredIndices.clear();
                            selected = 0;
                            scrollOffset = 0;
                        } else {
                            g_running = false;
                        }
                    } else if (sc == SDL_SCANCODE_UP || sym == SDLK_k) {
                        if (selected > 0) selected--;
                        if (selected < scrollOffset) scrollOffset = selected;
                    } else if (sc == SDL_SCANCODE_DOWN || sym == SDLK_j) {
                        if (selected < viewSize - 1) selected++;
                        if (selected >= scrollOffset + pageSize)
                            scrollOffset = selected - pageSize + 1;
                    } else if (sc == SDL_SCANCODE_PAGEUP || sc == SDL_SCANCODE_LEFT) {
                        selected = std::max(0, selected - pageSize);
                        scrollOffset = std::max(0, scrollOffset - pageSize);
                        if (selected < scrollOffset) scrollOffset = selected;
                    } else if (sc == SDL_SCANCODE_PAGEDOWN || sc == SDL_SCANCODE_RIGHT) {
                        selected = std::min(viewSize - 1, selected + pageSize);
                        if (selected >= scrollOffset + pageSize)
                            scrollOffset = selected - pageSize + 1;
                    } else if (sym == SDLK_HOME) {
                        selected = 0;
                        scrollOffset = 0;
                    } else if (sym == SDLK_END) {
                        selected = std::max(0, viewSize - 1);
                        scrollOffset = std::max(0, viewSize - pageSize);
                    } else if (sym == SDLK_RETURN) {
                        // Play from selected bank, auto-advance to next
                        while (viewSize > 0 && g_running) {
                            int bi = getBankIndex(filteredIndices, selected);
                            if (bi < 0 || bi >= (int)banks.size()) break;
                            auto &b = banks[bi];
                            std::vector<uint8_t> bankData(fileData.begin() + b.offset,
                                                          fileData.begin() + b.offset + b.size);
                            VoxData vox;
                            char bankName[32];
                            snprintf(bankName, sizeof(bankName), "bank_%d.vox", bi);

                            int ret = 1;
                            if (parseVoxBuffer(bankData, bankName, vox)) {
                                ret = playVox(vox, useLang1, useLang2, bi);
                            }
                            g_stopPlayback = false;
                            if (ret != 0) break;
                            if (selected < viewSize - 1) {
                                selected++;
                                if (selected >= scrollOffset + pageSize)
                                    scrollOffset = selected - pageSize + 1;
                            } else {
                                break;
                            }
                        }
                    }
                }
            }
        }
        if (!g_running) break;

        // Render
        int winW, winH;
        SDL_GetWindowSize(g_window, &winW, &winH);
        renderBrowser(winW, winH, title, banks, filteredIndices,
                      searchQuery, searching, selected, scrollOffset, pageSize);

        std::this_thread::sleep_for(std::chrono::milliseconds(33));
    }

    SDL_StopTextInput();
}
