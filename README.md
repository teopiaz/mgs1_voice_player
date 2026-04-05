# MGS1 Voice Player

A standalone player for Metal Gear Solid (PS1) codec conversations. Extracts and plays voice data directly from game files with the original codec screen visuals, lip-sync animation, and subtitles.

![player](./screen_player.png)
![list](./screen_list.png)
![fmv](./screen_fmv_player.png)

## Features

- Play all codec conversations from VOX.DAT
- Play cutscene audio from DEMO.DAT (without video)
- Read directly from PS1 disc images (.bin/.cue/.iso) — no extraction needed
- SDL2 codec screen with character faces, green CRT scanlines, and frequency display
- Lip-sync mouth animation and eye blink from FACE.DAT sprites
- Per-conversation face selection from 22 FACE.DAT groups
- Subtitles with speaker names
- Full-text search across all conversations
- Auto-advance to next conversation
- Codec open animation, pause, skip forward/back

## Build

Requires SDL2 and a C++17 compiler.

```bash
# macOS (with Homebrew)
brew install sdl2
make

# Linux
sudo apt install libsdl2-dev
make
```

## Usage

### From a disc image (recommended)

```bash
./mgs_player game.cue                            # browse VOX.DAT conversations
./mgs_player game.bin --disc-file MGS/DEMO.DAT   # browse DEMO.DAT cutscenes
```

### From extracted DAT files

```bash
./mgs_player /path/to/VOX.DAT                    # interactive browser
./mgs_player /path/to/DEMO.DAT                   # DEMO.DAT also supported
```

### Play a specific conversation

```bash
./mgs_player VOX.DAT --bank 43                   # play bank 43 directly
```

### Search conversations

```bash
./mgs_player VOX.DAT --search "metal gear"       # search captions and character names
```

### List all conversations

```bash
./mgs_player VOX.DAT --list
```

### Export

```bash
./mgs_player VOX.DAT --bank 43 --export-wav out.wav
./mgs_player VOX.DAT --bank 43 --export-srt out.srt
```

## Controls

### Browser

| Key | Action |
|-----|--------|
| Up/Down, j/k | Navigate list |
| Left/Right, PgUp/PgDn | Page up/down |
| Enter | Play selected (auto-advances) |
| / | Search |
| Esc | Clear search / quit |
| Home/End | Jump to first/last |
| Q | Quit |

### Playback

| Key | Action |
|-----|--------|
| Space | Pause / resume |
| Right, N | Skip to next sentence |
| Left | Go to previous sentence |
| Right (at last sentence) | Skip to next bank |
| Q, Esc | Stop and return to browser |


## Dependencies

- **SDL2** — windowed rendering (the only external library)
- **miniaudio** — audio playback (bundled, header-only)
- **stb_image** — PNG loading fallback (bundled, header-only)

## Credits

- VOX format reverse engineering by [SecaProject / metalgeardev](https://github.com/metalgeardev/MGS1)
- VAG-to-WAV conversion based on [psxsdk](https://github.com/ColdSauce/psxsdk)
- FACE.DAT structures from [Joy-Division/tools-mgs](https://github.com/Joy-Division/tools-mgs) and the [MGS reverse engineering project](https://github.com/FoxdieTeam/mgs_reversing)
- MGS font table from the [MGS1 Voice Player](https://github.com/) Qt project
- Idea and MGS font table from the [MGS1 Voice Player](https://github.com/g-e-o/mgs_voice_player) g-e-o project
