# Jackbox on the Wii U (this fork)

This fork adds what the Jackbox Party Starter needs to run on the Wii U: internet connections (HTTPS and secure sockets, so room codes work and phones can join from jackbox.tv), faster H.264 video, and fixes for running out of memory.

**You need your own copy of a Jackbox game (known working: Pack 7, Pack 9, Party Starter (recommended)), patched to run in Flash Player.** I can't share the game files because I am being very careful about this projects legality (I don't want Jackbox to hate me for this lmao), and this guide is not perfect yet. The steps below are the outline. An AI assistant (Claude, Codex, ...) can help point you in the right direction if you point it at this file.

This requires an Aroma modded console (wiiu.hacks.guide). Tiramisu/Haxchi/Mocha/Stock/Other HB setups will not work using this build. While a private, installable version compatible with these legacy homebrew setups exists, it has not been release due to containing Nintendo Keys and Jackbox copyright material.

| Game | Status |
| --- | --- |
| Quiplash 3 | Works, with room codes and phones. It can sometimes crash if you play too many rounds because memory management is still poor. It is recommended that after 2 games you go to the pack menu (which clears the memory) and open it again. |
| Tee K.O. | Works. |
| Trivia Murder Party 2 | Tested to menu. It pre loads a ridiculous amount in to RAM and the app has to compress it’s memory aggressively which will likely cause very poor performance. Audio will sound weird due to the voice being artificially deepened and having effects applied using FMOD, which this project uses a hacky workaround for. |
| Fibbage 4 | Tested working up to the menu screen, not tested beyond there. |
| Drawful 2 | Runs but painfully slowly. |

Other Jackbox Party Packs built the same way (such as Party Pack 8) might work with the same changes, but they're untested. 
Trivia Murder Party 3 does not work and never will work (with this project at least) because it's engine is fundamentally very very different.

### The easy way: the Jackbox patcher

The **[Jackbox patcher](https://github.com/Cheeseburgerburger123/jackboxpartyport/tree/jackbox/patcher)** does steps 1 to 3 for you. It works best on a Mac, however can work on Windows or Linux provided you install the prerequisites yourself (Note: The only computer I own with an SD Reader is a Mac, so that's where the entire project has been happening, and what the patcher is optimised for. If someone with a Windows or Linux PC that actually has an SD reader wants to contribute, feel free to submit a PR with any fixes!). Point it at your copy of the game and your Wii U's SD card. It converts the sounds and videos, patches the loader and configs, puts the right Flashplayer Emu build on the card, and can make it start the game straight away. Its [README](https://github.com/Cheeseburgerburger123/jackboxpartyport/blob/jackbox/patcher/README.md) says how to get it running. It includes no game files: it only reads your own copy.

Note: macOS will tell you this is likely malware. It isn't, and getting rid of that message would involve me paying over £100 a year for a Apple Signing Certificate.

Already have patched games on your SD card? Its **[Jackbox Doctor](https://github.com/Cheeseburgerburger123/jackboxpartyport/tree/jackbox/patcher#jackbox-doctor)** brings them, and Flashplayer Emu, up to date.

The steps below are what it does, if you'd rather do them by hand.

### 1. Download the right build

Use this fork's build, not the original Flashplayer Emu: the original has no internet support and does not support some key Jackbox engine requirements that this one does. The one in here is also very optimised specifically for Jackbox and has GamePad support.

1. Download `flashplayeremu.wuhb` from the **[Flashplayer Emu for Jackbox](https://github.com/Cheeseburgerburger123/jackboxpartyport/releases/tag/flashplayeremu-latest)** release (on the Releases page).
2. Copy it to `sd:/wiiu/apps/` on your SD card, inside it's own folder.

For the very latest, untested changes: the **Actions** tab, the latest successful **Build Wii U** run, **flashplayeremu-wiiu** at the bottom of the page (you need to be signed in to GitHub to download it).

### 2. Patch the game files (on a computer)

The PC version plays its sound with FMOD and its videos with CRIWARE. Why they license FMOD when CriWare can do audio on its own is beyond me. Either way Flash Player/Ruffle can't play either of those. I could find a way to implement it, but doing so would be illegal because you need the Wii U CriWare/FMOD Packages which is Nintendo software. But you aren't really missing out on much, it only takes longer during the first time setup where you have to wait for them all to convert. So:

- **Audio:**
  - Extract the sounds from the FMOD `.bank` files and convert them to MP3.
  - Make an `fmod-index.json` that maps each sound's name to its MP3 file. It's built from the names of the extracted files; you don't need to play the game to make it.
  - Convert the loose `.ogg` files to MP3 too, each next to where it was, with the same name. The narrator's lines, spoken prompts and some music aren't in the banks.
- **Video:** convert the CRIWARE `.usm` videos to `.flv` with H.264 video. Shrink them to 640×360, because full-size video is too slow on the Wii U.
- **Config files:** edit every `jbg.config.jet`: the main one, plus the one in each game's folder.
  - Set `env` to `air`.
  - Set `swfRoot`.
  - Change the video and audio file extensions to `.flv` and `.mp3`.
  - Set `"debug":"false"`. With debug on, loading is so slow that the game gets stopped.
- **Loader:** `TJSPLoader.swf` needs two changes, made with FFDec (JPEXS Free Flash Decompiler, recommended), Adobe Flash Professional CC 2016, or Adobe Animate:
  - a fix to how it builds file addresses (`getUrl`);
  - a stand-in for FMOD's `AudioEvent` that plays the MP3s using `fmod-index.json`.
- **Missing file:** copy `games/quiplash3/content/Quiplash3SafetyQuips.jet` into `games/quiplash3/content/en/` too. Quiplash 3 looks for it there when not running in the Jackbox client and for some reason, using a safety quip in quiplash 3 without it will crash the game.

### 3. Copy the game to the SD card

Make a **folder** for the game in `sd:/wiiu/apps/flashplayeremu/swf/`, e.g. `swf/TJSPLoader/`, and put `TJSPLoader.swf` and all the other game files inside it. Each game needs its own folder. Naming it after the loader SWF works everywhere. With a build from 22 Dec 2026 or later, any name works, e.g. `swf/JackboxPartyPack9/` and `swf/JackboxPartyPack7/`, even though both hold a `TJPPLoader.swf`. That's what the patcher does.

### 4. Play

1. Make sure the Wii U is online and its date and time are correct. The secure connection to Jackbox's servers fails if the clock is wrong.
2. Open **Flashplayer Emu** and pick the game (e.g. **TJSPLoader**, or the pack's name if the patcher made it).
3. If it gets stuck taking pictures of the games for the menu, restart the app.

Controls in Jackbox (the app's normal controls, listed further down):

| Input | Does |
| --- | --- |
| D-pad | Move through menus |
| Plus or A | Select (Enter) |
| B | ESC |
| GamePad touch screen | Click |
| **Use GamePad as controller** (button on the GamePad's screen) | Joins the room as a player, so you can play without a phone. Tap it once the room code is showing. Works in Quiplash 3 and Tee K.O. so far. |
| Minus | Back to the flashplayeremu UI |

If something goes wrong, the app writes a log to `sd:/wiiu/apps/flashplayeremu/log.txt`, which is overwritten each time you start it, so make sure to grab the log first before restarting if you're gonna submit an issue.

There's also a version that boots straight into Jackbox from its own Wii U menu tile, and one that installs like a normal game with its own boot screen and sound. They aren't released, because they use Jackbox's artwork and need your console's own key to install.

NOTE: This project used a lot of Claude code. Jackbox’s flash implementation is weird especially when it comes to audio and it would have taken a long time to do by hand.

Feel free to contribute, most of this is done with the very little free time I have, so if you own another Jackbox game that isn’t working properly and you or your Claude has found the solution, please submit a PR! If you are trying to debug textures being black or not loading, a good place to start in is always to consider how much the game actually loads, some games such as Trivia Murder Party 2 load a ridiculous amount of textures which makes then very hard to support without aggressive compression and moving things out of memory.

LEGAL DISCLAIMER: THIS PROJECT IS NOT AFFILIATED WITH NINTENDO, JACKBOX GAMES, JELLYVISION GAMES, ADOBE, MACROMEDIA, RUFFLE, FMOD, OR CRI MIDDLEWARE. IF ANY SAID PARTIES WISH FOR THIS PROJECT TO BE REMOVED PLEASE CONTACT ME AND I WILL DO SO. THIS PROJECT DOES NOT CONTAIN COPYRIGHT MATERIAL FROM ANY SAID PARTIES. THE JACKBOX PARTY PACK, DRAWFUL, FIBBAGE, TEE-KO, QUIPLASH AND TRIVIA MURDER PARTY ARE REGISTERED TRADEMARKS OF JACKBOX GAMES IN THE US AND OTHER COUNTRIES. FLASH IS A REGISTERED TRADEMARK OF ADOBE IN THE US AND OTHER COUNTRIES.

Running it in Ruffle on PC/Mac
A Mac version of the custom Ruffle patch exists. Will upload here in the future.
---

<p align="center">
  <img src="docs/banner.png" alt="Flashplayer Emu logo" width="720">
</p>

<h1 align="center">Flashplayer Emu</h1>

<p align="center"><b>Flash games on your Wii U!</b><br>Wii U port by Charliebear31</p>

Flashplayer Emu plays Adobe Flash games (`.swf`) natively on the Wii U, with no PC or internet connection needed. It runs on [Ruffle](https://ruffle.rs), the open source Flash player, which is built for the console through WebAssembly and wasm2c.

**No games are included.** You supply your own `.swf` files.

## Screenshots

| Classic theme: Alien Hominid | Adobe Flash theme: Awesome Tanks | Halloween theme: Super Mario 63 |
| --- | --- | --- |
| ![Alien Hominid running in the Classic theme](docs/classic-alien-hominid.png) | ![Awesome Tanks running in the Adobe Flash theme](docs/flash-awesome-tanks.png) | ![Super Mario 63 running in the Halloween theme](docs/halloween-super-mario-63.png) |

## Please read: not every game will work

**All games might not work.** We are working with 1 GB of DDR3, because that is all the Wii U can use for games. Very large Flash games can run out of memory, and demanding ones can run below full speed, because the Wii U has far less memory and CPU power than the PCs these games were made for.

Other known limits:

- Online play: the original Flashplayer Emu has no network connections. This fork adds HTTPS requests and sockets, but many old Flash games' servers have shut down, so their online features still won't work.
- Camera and microphone aren't supported.
- Some less common parts of Flash are still missing or incomplete, such as per-element text rotation (right-to-left text is basic, and Arabic letters only join with a game's own embedded font), cube texture mipmaps, and Stage3D textures that only carry PVRTC or ETC data.
- Some Pixel Bender shaders don't draw correctly yet.
- Only one H.264 video can decode smoothly at a time, because each decoder needs about 40 MB.

## Features

### Flash support
- ActionScript 1, 2 and 3 games
- Vector shapes, bitmaps, gradients, masks and all the common blend modes
- Filters: blur, glow, drop shadow, bevel, gradient glow and bevel, colour matrix, convolution and displacement map, with the most common ones running on the GPU
- Stage3D (3D games), with shaders compiled on the console, including cube textures, mipmaps and ATF textures
- Works without the Armor Games and Kongregate online services, and without CPMStar ads: games that wait for those files still start, with scoreboards and logins turned off
- Text engine: line wrapping, mixed formats, baselines, justification, inline graphics, font metrics from the font file, mirror regions, right-to-left runs, fi/fl ligatures, joined Arabic letters, rotated lines
- BitmapData.perlinNoise runs natively on all three cores
- Pixel Bender shaders (partial)
- Video: H.263, VP6 and Screen Video, plus H.264 through the console's own decoder
- Game saves: each game's save data is kept on the SD card
- Device fonts for games that use system text
- Games can't open websites or links, and sitelocked games can be given the address they expect

### Menu
- Game grid with pictures taken automatically from each game
- Folders: drag one game onto another to make a folder, then rename it or reorder your games
- Three themes, each with its own music: **Classic**, **Adobe Flash** and **Halloween**
- Settings for theme, menu music volume, side borders, FPS counter and retaking game pictures
- Side borders with art and a controls guide, shown around games that don't fill the screen

### Controls
| Input | In games |
| --- | --- |
| GamePad touch screen | Mouse |
| D-pad / right stick | Arrow keys |
| Left stick | Moves a mouse arrow |
| L / R | Left / right click |
| A / B / X / Y | Space / Z / X / C |
| Plus | Enter |
| ZL / ZR | Shift / Ctrl |
| Minus | Back to the game list |

- **Wii Remote** with pointer, **Nunchuk**, **Classic Controller** and **Pro Controller** are supported through the same layout. These haven't been tested as much as the GamePad.
- **On-screen keyboard:** tap the small keyboard button at the bottom left of the GamePad to get every key a game might ask for. It stays on the GamePad and never appears on the TV.
- **System keyboard:** the Wii U's own keyboard opens when you tap a text box in a game. Wii Remotes and the other controllers can type on it too.

## How to install

1. Download `flashplayeremu.wuhb` from the [Releases](../../releases) page.
2. Copy it to `sd:/wiiu/apps/flashplayeremu/` on your SD card.
3. Put your games in `sd:/wiiu/apps/flashplayeremu/swf/`.
4. Start **Flashplayer Emu** from the Homebrew Launcher or the Aroma menu.

Games that come as a folder of files can be kept in their own folder, with all their files next to the `.swf`. A game saved together with its website also works: copy the whole folder into `swf/`, keeping the web page in it, and the game is found through that page.

For a sitelocked game, add a text file named `<game>.swf.url` next to it, containing the web address the game expects.

## Building from source

The build runs on Windows. It needs devkitPro with devkitPPC and wut, Rust with the `wasm32-wasip1` target, WABT (wasm2c), Java, LLVM with the wasm target, and CafeGLSL. See [ruffle-wiiu/NOTES.md](ruffle-wiiu/NOTES.md) for how the pieces fit together.

```powershell
.\ruffle-wiiu\tools\build-wiiu.ps1 -Configure
```

The scripts expect these tools in a `buildtools` folder next to `ruffle-wiiu`; `ruffle-wiiu/tools/env.ps1` lists them. Ruffle's large test suite is left out of this repository: get `tests/tests/swfs` from the Ruffle project if you want to run it.

## Credits

- **Wii U port:** Charliebear31
- **Flash engine:** [Ruffle](https://ruffle.rs) by the Ruffle contributors (MIT / Apache-2.0, see [its license](ruffle-wiiu/ruffle/LICENSE.md))
- **Classic theme music:** "Cipher" by Kevin MacLeod (incompetech.com), Creative Commons Attribution
- **Adobe Flash theme music:** "Sneaky Snitch" by Kevin MacLeod (incompetech.com), Creative Commons Attribution
- **Halloween theme music:** "Not As It Seems" by Kevin MacLeod (incompetech.com), Creative Commons Attribution
- **Tools and libraries:** wasm2c (WABT), devkitPro/wut, CafeGLSL by Exzap (MIT), minimp3 by lieff (CC0), libnds 8x8 font (zlib), Liberation Fonts (SIL OFL 1.1)

Flash games belong to their creators. This project isn't affiliated with Adobe or Nintendo.
