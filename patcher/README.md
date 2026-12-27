# Jackbox patcher

Note to macOS users like me: macOS will tell you this is likely malware. It isn't, and getting rid of that message would involve me paying over £100 a year for an Apple Signing Certificate. To bypass this, open system settings, go to privacy and security, scroll to the very bottom and find where it says "Apple could not verify "Jackbox Patcher.command" was free from malware. Running this app may put your Mac and data at risk.", click open anyway, click open anyway in the next warning that comes up, type your password, and click open anyway again (This message used to sound a lot less sinister in previous versions of macOS, and you used to be able to bypass it by right clicking it and clicking open anyway. They stopped allowing this, presumably to encourage more devs to pay for signing certificates and put their apps through App Review.)

Turns a Jackbox game install into a folder Flashplayer Emu runs on the Wii U. It was made for The Jackbox
Party Starter and also takes the Party Packs (`TJPPLoader.swf`), Drawful 2 (`Drawful2.swf`), Quiplash
(`Quiplash.swf`) and Fibbage (`Fib.swf`); Party Starter and Party Pack 9 have been tested on the Wii U. It does what used
to be done by hand: patches the game's loader SWF, edits the `jbg.config.jet` files, turns the FMOD sound banks
into MP3s with `fmod/fmod-index.json`, converts the loose `.ogg` sounds (the narrator's lines, spoken prompts and
some music) to MP3, and converts the CRIWARE `.usm` videos to `.flv`.

Already have patched games on your SD card? [Jackbox Doctor](#jackbox-doctor) brings them, and Flashplayer Emu, up
to date.

The game install is only read; everything is written to a new folder.

**Which version you have:** it's in the window's title bar and at the top of the log, e.g. `2026.12.22` (the
date of the change). From Terminal: `python3 jackbox_patcher.py --version`.

**Not affiliated with Jackbox Games.** You need your own copy of the games. This folder has no game files
(no art, sounds, videos, fonts or Jackbox code): everything game-related is read from your copy while
patching and only written to your own computer or SD card. Please don't share patched games.

## Compatibility

**Computers the patcher runs on**

| | Status |
| --- | --- |
| macOS (Intel and Apple Silicon) | Tested. Has a double-click launcher and installs what it needs for you. |
| Linux | Works (developed and tested there). Run it from a terminal; install the tools yourself (below). |
| Windows | Should work, but untested. Run it from Command Prompt; install the tools yourself (below). |

**Which copy of the game**

The patcher needs the game's own files: its loader SWF (e.g. `TJPPLoader.swf`), the `games/` folder, the
FMOD `.bank` sound files and the CRIWARE `.usm` videos. It tells you straight away if it can't find a loader.

| Copy | Status |
| --- | --- |
| Mac (Steam) | Tested. Give it the `.app` or the folder holding it. |
| Windows (Steam) | Untested, but it has the same game files as the Mac copy, so it should work. |
| Linux / SteamOS (Steam) | Unknown. Steam's "SteamOS + Linux" versions run on most distros, but I don't know how it runs on Linux, since adobe never released a version of AIR for Linux, and I don't have a Linux PC to check how it works. If it doesn't have the files needed, get the Windows version instead: in Steam, the game's Properties > Compatibility > "Force the use of a specific Steam Play compatibility tool" > pick a Proton version. |

To find the game's folder in Steam: right-click the game > Manage > Browse local files.

**Games on the Wii U**

| Game | Status |
| --- | --- |
| The Jackbox Party Starter (`TJSPLoader`) | Tested. Quiplash 3 and Tee K.O. work; Trivia Murder Party 2 doesn't fit in the Wii U's memory. |
| The Jackbox Party Pack 7 (`TJPPLoader`) | Tested: all five games open, and switching between them works. The Devils and the Details and Talking Points take about a minute to load. Full games are untested. |
| The Jackbox Party Pack 9 (`TJPPLoader`) | Tested: the menu, music and room codes work. |
| Drawful 2 (`Drawful2`) | Runs, but very slowly. Turn off "Patch FMOD": it barely uses FMOD. |
| Other Party Packs, Quiplash, Fibbage | Untested. The patcher accepts them; whether they run on the Wii U is unknown. |

## Setting up (once, on a Mac) (RECOMMENDED)

The easy way: open the patcher (double-click `Jackbox Patcher.command`, then follow the tutorial at the top of this page to bypass Gatekeeper). If anything it needs is missing, it
offers to install it: vgmstream and ffmpeg with Homebrew (installing Homebrew first if needed) in a Terminal
window, WannaCRI with pip, and it opens the Adoptium page for Java (Eclipse Temurin). On an Intel Mac,
Homebrew builds everything from source, which takes much longer. If you say Not now, it's under
Advanced options > Install prerequisites.

By hand (not recommended):

1: Install Xcode (recommended) or, if you want to save space, Apple Command Line Tools (https://developer.apple.com/download/all/?q=command%20line%20tools) (Requires an Apple Developer Account)

2. Install [Homebrew](https://brew.sh) if you don't have it.

3. In Terminal:
   
   Apple Silicon Mac:
   ```bash
   brew install ffmpeg vgmstream libvorbis mpg123 openjdk
   ```


    then follow the note brew prints about linking `openjdk` (so `java -version` works).
   
   Intel Mac:
    ```bash
   brew install ffmpeg vgmstream libvorbis mpg123
    ```
    
4: (Intel Mac Only) Go to https://adoptium.net/en-GB/download?link=https%3A%2F%2Fgithub.com%2Fadoptium%2Ftemurin25-binaries%2Freleases%2Fdownload%2Fjdk-25.0.5.1%252B2%2FOpenJDK25U-jdk_x64_mac_hotspot_25.0.5.1_2.pkg&vendor=Adoptium&checksum=18c3ecee6bd4bc7aedfb4be196e303d337b951a3e8b0d62a4b4cd4e52aa0b995 and install it.

5: 
```bash
python3 -m pip install --user wannacri
```

FFDec (the Flash decompiler) is downloaded by the patcher the first time it runs.

## Setting up on Windows or Linux (Experimental)

1. **Python 3.8 or newer.**
   - Windows: from [python.org](https://www.python.org/downloads/). In the installer, tick
     "Add python.exe to PATH".
   - Linux: usually already there. The window also needs Tk: `sudo apt install python3-tk` (Debian/Ubuntu),
     `python3-tkinter` (Fedora) or `tk` (Arch).
2. **ffmpeg.**
   - Windows: `winget install Gyan.FFmpeg` in Command Prompt.
   - Linux: `sudo apt install ffmpeg`, or your distro's package.
3. **vgmstream.** Download `vgmstream-win64.zip` or `vgmstream-linux-cli.zip` from
   [its releases](https://github.com/vgmstream/vgmstream/releases), unzip it, and put the folder on your PATH
   (on Linux, copying `vgmstream-cli` into `~/.local/bin` is enough).
4. **Java:** Eclipse Temurin from [adoptium.net](https://adoptium.net), or on Linux `sudo apt install default-jre`.
5. **WannaCRI:** `py -m pip install --user wannacri` on Windows, `python3 -m pip install --user wannacri` on
   Linux. If a newer distro refuses with "externally-managed-environment", add `--break-system-packages`,
   or install it in a venv and run the patcher with that venv's Python.

Then open a new terminal (so it sees the new PATH), go to this folder and run `py jackbox_patcher.py`
(Windows) or `python3 jackbox_patcher.py` (Linux) with nothing after it to get the window. On Windows,
double-clicking `jackbox_patcher.py` usually works too. The window checks for these tools when it opens and
lists anything still missing (Advanced options > Install prerequisites checks again).

On Linux, the SD card is found under `/media`, `/run/media` or `/mnt` once it's mounted. On Windows, it's
found by drive letter. Either way, it needs a `wiiu` folder at the top.

## Running it

**With the window:** double-click `Jackbox Patcher.command` (Mac/linux only) (or run `python3 jackbox_patcher.py` with nothing
after it). Choose the game (on a Mac, "Choose app…" picks the .app; "Choose folder…" the folder holding it) and where to save, tick what to convert, and press Start. If macOS says
the .command file can't be opened, follow the big, stupid workaround at the top of the page.

- **SD card:** with the Wii U's SD card in the Mac, the patcher writes the game straight onto it
  (`wiiu/apps/flashplayeremu/swf/<game>/`, e.g. `swf/JackboxPartyPack9/`), puts the latest Flashplayer Emu
  for Jackbox on it if it isn't there already, and makes Flashplayer Emu start that game straight away
  (hold B while it opens to get the menu; Minus in the game goes to the menu as usual). Flashplayer Emu
  then shows on the Wii U Menu with that game's name and icon (after a restart; see below).
- **Several games on one card:** each game gets a folder named after it, so games that share a loader
  (every Party Pack's is `TJPPLoader.swf`; Quiplash and Quiplash 2 both use `Quiplash.swf`) can sit side by
  side. Flashplayer Emu's menu lists them by their names. A game patched before this is in a folder named
  after its loader (e.g. `swf/TJPPLoader/`); it still works, and when you patch the same game again the
  patcher offers to delete the old copy.
- **Folder:** makes a folder named after the game (e.g. `JackboxPartyPack9`) inside the folder you
  choose, for you to copy to the card yourself. Avoid the Desktop and Documents if iCloud
  keeps them: it moves the files off the Mac.
- **While it runs:** a bar and a clock under Start show the current step and, once it has gone a little way,
  about how long that step has left. Copying and the videos are the long steps.
- **Convert sounds (FMOD):** turning it off makes patching much quicker, but most of the game's sound
  (music, effects, the host) won't play. The loose `.ogg` sounds aren't part of this: they're always converted.
- **Convert videos (CRIWARE .usm):** turning it off makes patching much quicker and can make the game run
  better in places, but a lot of it will be black or broken (especially in Quiplash 3), and some parts may
  not load at all.

### Jackbox Doctor

For games that are already on the SD card: put the card in and press **Jackbox Doctor…** (bottom left). It looks
at Flashplayer Emu and every game on the card, and lists what's out of date or missing. Nothing is changed until
you press Fix, and you can untick anything you don't want. It can:

- **update Flashplayer Emu** to the latest one, keeping your autoboot game's name and icon. If the card has a
  newer test build, that stays;
- **convert the `.ogg` sounds** that patcher versions before 2026.12.27 left as they were, which is why the
  narrator could be silent. Each `.ogg` is deleted from the card once its MP3 is there (Flashplayer Emu can't
  play `.ogg` files);
- **rebuild the sound list and the loader** if an older patcher made them or you patched the game by hand. If
  sounds from the FMOD banks are missing, it converts those banks again;
- **put right** wrong settings in the `jbg.config.jet` files, and Quiplash 3's missing safety quips file.

A game patched by hand needs its original too, because its loader has to be patched again. The Doctor looks for
it in this computer's Steam library, and lets you choose it if it isn't there. Your own patched loader is kept
beside the new one (`TJSPLoader.swf.byhand`).

If it stops half-way (the card is full, or gets pulled out), run it again: it carries on with what's left.

### Advanced options

These are at the bottom right. The first three redo one part of a game you patched before, choosing its
folder (e.g. `swf/TJPPLoader` on the card):

- **Regenerate FMOD banks:** rebuilds the sound list (`fmod/fmod-index.json`) and the loader's sound code
  from the MP3s already there. Takes seconds and writes little, so it's the one to use after a patcher
  update that changes how sounds are matched, or when a game plays another game's narrator or music. For a
  copy you patched by hand, it asks for the original game too, because its loader has to be patched again.
  Jackbox Doctor does this for every game on the card that needs it.
- **Patch FMOD only:** converts the sound banks again (the old MP3s are deleted).
- **Patch CRIWare only:** converts the videos again, from the game chosen in Game folder.
- **Pick game to autoboot:** lists the games on the SD card; the one you pick starts straight away when
  Flashplayer Emu opens ("None" shows its menu). Flashplayer Emu's name and icon on the Wii U Menu become
  that game's, taken from your own copy of the game: its name and icon from the AIR descriptor
  (`META-INF/AIR/application.xml`), or the .app's icon on a Mac. They're saved in the game's folder on the
  card (`_patcher/`) when it's patched; for a game patched before this, the patcher asks for the original
  game once. The banner (boot screen) stays Flashplayer Emu's own, and picking None puts its own name and
  icon back. Restart the console to see the change.

**Wanna make life hard and use the Terminal?:**

1. Find the game folder: in Steam, right-click the game > Manage > Browse local files. On a Mac you can
   give the `.app` itself; the patcher finds the loader (`TJSPLoader.swf`, `TJPPLoader.swf`, `Drawful2.swf` …) inside it.
2. From this folder:
   ```bash
   python3 jackbox_patcher.py "/path/to/the game folder" ~/Desktop/JackboxPartyStarter
   ```
   Converting the videos takes a while (several minutes to an hour, depending on the Mac).
3. Copy the folder it made to the SD card into `sd:/wiiu/apps/flashplayeremu/swf/` (any folder name works,
   as long as each game has its own), then pick it in Flashplayer Emu's menu. Leave out the second path and
   the folder is made next to the patcher, named after the game.

Jackbox Doctor: `--doctor /Volumes/<card>` checks the card and fixes what it finds; add `--check` to only look.
For a copy patched by hand whose original isn't in your Steam library, put the original game folder at the end.

Redoing one part: `--regenerate-sounds PATCHED`, `--sounds-only PATCHED`, or
`--videos-only PATCHED "/path/to/the game folder"`, where PATCHED is the patched game's folder. For a copy
patched by hand, put the original game folder after PATCHED for the first two as well.
Autoboot: `--list-games /Volumes/<card>`, then `--autoboot /Volumes/<card> TJPPLoader` (or `none`); put the
original game's path first to take its name and icon from it.

Options: `--skip-video`, `--skip-audio`, `--skip-ogg`, `--skip-loader` (to redo one part), `--ffdec /path/to/ffdec.jar`,
`--vgmstream /path/to/vgmstream-cli`, `--java /path/to/bin/java`, `--jobs N`, and for the SD card
`--sd /Volumes/<card>` (with `--replace`, `--no-emulator`, `--no-autostart`).

## Usage stats (opt-in)

The first time the window opens, it asks whether to share anonymous usage stats; Advanced options has a
switch to change that. Nothing is sent unless you say yes, nothing is ever sent from Terminal, and
`JACKBOX_PATCHER_NO_ANALYTICS=1` turns it off completely.

If you say yes, each patch or Advanced option sends Google Analytics: a random ID made on your computer
(a new one if you turn it off and on again), Mac/Windows and Intel/Apple Silicon, the patcher's version,
which loader (e.g. `TJPPLoader`; anything else is sent as "other"), the options ticked, how long it took,
and whether it worked or the kind of problem (e.g. "ffmpeg missing"). Never file or folder names, your
name, or anything from the game or the SD card. It's all in `analytics.py`.

Yes, the Google Analytics secret is stored in plain text because I couldn't think of a better way to do it without spending money. Please don't abuse that 🤬.

## What's in here

- `jackbox_patcher.py`: the patcher.
- `jackbox_patcher_gui.py` and `Jackbox Patcher.command`: its window.
- `doctor.py`: Jackbox Doctor. Which patcher version last did a game's loader and sound list is kept in the
  game's folder (`_patcher/version.json`).
- `loader_patch.py` and `audio_fallback.as`: the changes to the loader's `JBGLoader` (getUrl fix) and
  `AudioEvent` (plays the MP3s instead of FMOD). They're made method by method on the decompiled classes,
  so they fit any loader that has those classes, and compiled back in with FFDec. If a loader can't be
  patched, the patcher says so and leaves it as it was.
- `fmod_bank.py`: reads which sounds each FMOD event plays straight from the `.bank` and `.strings.bank`
  files, so the game gets exactly the right sound (and the right language) for each event. Sounds it can't
  place are matched by file name as before. It also reads each event's timeline: sounds layered together
  or trimmed are mixed into one MP3 (`fmod/_mixed`), and music loops from the loop point the game set
  in FMOD instead of from the start.
- `wuhb_brand.py`: finds the game's name and icon, and swaps them into Flashplayer Emu's `.wuhb` on the
  card (its `meta/meta.ini` and `meta/iconTex.tga.gz`; everything else is copied unchanged). Its own name
  and icon are kept in `flashplayeremu-default/` next to it, to put back.
- `analytics.py`: the opt-in usage stats described above.
- `fmod-overrides.json`: sounds whose FMOD event name doesn't match the file's name, plus the music and
  effects volumes. Copied into `fmod-index.json`.

This folder holds no game files or Jackbox code; `audio_fallback.as` is our own code.
