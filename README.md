<p align="center"><img src="docs/icon.png" width="160" alt="Retro Tracks"></p>

# Retro Tracks

An Android app that finds the music inside your own games and plays it like a music library: by console, by game, as
one long list, in playlists. From the NES to the Switch.

<p align="center">
  <img src="docs/screenshots/consoles.jpg" width="23%" alt="The consoles with their songs">
  <img src="docs/screenshots/songs.jpg" width="23%" alt="The songs of Chrono Trigger">
  <img src="docs/screenshots/playing-genesis.jpg" width="23%" alt="A song playing in the Genesis look, with a visualizer">
  <img src="docs/screenshots/playing-game-boy.jpg" width="23%" alt="Pallet Town playing, with the Green Screen visualizer">
</p>

- **Your games stay as they are.** They are only read. Nothing is written into your game folders.
- **Private.** No account needed, no ads, no tracking. What goes over the internet, and when, is [listed below](#what-goes-online).
- **Plays as the console did**: the consoles' sound chips and the games' own sound programs are run, not recorded.
  [How it works, in numbers](#how-retro-tracks-plays-your-music).
- **One entry per game.** Other versions, further discs and ROM hacks are listed inside it, with only the songs that are new.
- Search, shuffle, playlists, favourites, a queue, playing with the screen off, controls on the lock screen and widgets.
- **Your data is yours**: playlists, names, scans, settings and pictures lie in one folder you can open, move and keep.
- Export to MP3 or FLAC with names and box art, or keep a game's music without the game.
- Retro visualizers. Works with a controller, too.

**This is an early version.** Things will change, and some games give wrong or no songs. [Reports are welcome](#reporting).

**On this page:** [How it plays your music](#how-retro-tracks-plays-your-music) · [Getting started](#getting-started) · [Features](#features) · [What it can read](#what-it-can-read) · [What you need to bring](#what-you-need-to-bring) · [What goes online](#what-goes-online) · [Reporting](#reporting) · [Building it](#building-it)

## How Retro Tracks plays your music

**Doesn't it just play the music files inside a game?** Most games have none. The app's list knows 45,050 releases with music, and they keep
it in three ways:

- **58% have no music files at all** (26,042 releases: NES, Super Nintendo, Genesis, Game Boy, Commodore 64, Amiga and more). The music is part of the
  game's program, which tells the sound chip what to do about sixty times a second. Retro Tracks starts the game on a small console of its
  own, without a picture, finds out how the game asks for a song, and plays what the sound chip is told. Every one of these games needs
  its own instructions for that, and the list has them.
- **20% hold sheet music** (8,908 releases: Nintendo 64, Nintendo DS, Game Boy Advance, GameCube, MS-DOS and more): which note, when, on which
  instrument, with the instruments stored somewhere else in the game. Retro Tracks has to be the orchestra.
- **22% hold recordings** (10,100 releases, most of them on discs), usually without a name and often buried inside huge files.

| | In numbers |
| ---: | :--- |
| **869,000** | songs in the app's list |
| **23** | small emulators, for 32 systems |
| **About 65** | note players, one for each kind of sheet music |
| **88** | sound formats |
| **About 95** | games whose sound programs were disassembled and studied, one by one |

**Some games took detective work.** Where a game would not give up its songs, its sound program was disassembled: turned from bare numbers back
into readable processor instructions, then followed step by step until it was clear how a song is started. About 95 games got that treatment:
20 on the Genesis, 17 on the Nintendo 64, 11 on the Super Nintendo, 10 on arcade boards and Neo Geo, 8 each on PlayStation and 32X, and the rest on
nine other systems. 84 of them play now. One sound program, once understood, opened 606 Genesis releases with 9,849 songs.

No game code is in the app or its list, only where the songs are and how to ask for them.

The sound chips and most of the formats for recordings come from other free projects, such as libvgm, Game Music Emu, vgmstream and FFmpeg.
[All of them are thanked here](CREDITS.md).

<details>
<summary>What the games of each system hold</summary>

| System | Releases with music | Part of the program | Sheet music | Recordings |
| --- | ---: | ---: | ---: | ---: |
| NES | 4,395 | 4,395 | – | – |
| Super Nintendo | 3,743 | 3,743 | – | – |
| Game Boy Advance | 3,427 | 1,684 | 1,743 | – |
| Genesis | 3,158 | 3,158 | – | – |
| Nintendo DS | 2,679 | – | 1,975 | 704 |
| Game Boy Color | 2,345 | 2,345 | – | – |
| Commodore 64 | 2,194 | 2,194 | – | – |
| Game Boy | 2,132 | 2,132 | – | – |
| Amiga | 2,121 | 1,206 | 915 | – |
| PlayStation | 2,106 | – | 500 | 1,606 |
| PICO-8 | 1,780 | – | 1,780 | – |
| PlayStation 2 | 1,492 | 1 | 73 | 1,418 |
| Dreamcast | 1,393 | – | 342 | 1,051 |
| PSP | 1,213 | – | 1 | 1,212 |
| Wii | 1,052 | 2 | 33 | 1,017 |
| Nintendo 64 | 1,009 | – | 968 | 41 |
| Master System | 770 | 770 | – | – |
| Game Gear | 731 | 731 | – | – |
| MSX | 652 | 652 | – | – |
| Arcade | 644 | 644 | – | – |
| Switch | 637 | – | 5 | 632 |
| GameCube | 616 | 1 | 51 | 564 |
| Saturn | 611 | 155 | – | 456 |
| Sega CD | 447 | – | – | 447 |
| Nintendo 3DS | 387 | – | 35 | 352 |
| MS-DOS | 346 | – | 333 | 13 |
| Famicom Disk System | 325 | 325 | – | – |
| PC Engine | 313 | 313 | – | – |
| Atari Lynx | 201 | 201 | – | – |
| Atari 2600 | 189 | 189 | – | – |
| Atari ST | 185 | 185 | – | – |
| Neo Geo | 164 | 164 | – | – |
| PC Engine CD | 133 | – | – | 133 |
| WonderSwan | 123 | 123 | – | – |
| Amiga CD32 | 121 | – | 40 | 81 |
| SG-1000 | 120 | 120 | – | – |
| ColecoVision | 114 | 114 | – | – |
| Atari 7800 | 113 | 113 | – | – |
| WonderSwan Color | 111 | 111 | – | – |
| Neo Geo CD | 102 | – | – | 102 |
| 3DO | 92 | – | – | 92 |
| Wii U | 92 | – | 2 | 90 |
| Neo Geo Pocket Color | 77 | 77 | – | – |
| Atari Jaguar | 64 | – | 64 | – |
| Atari 5200 | 59 | 59 | – | – |
| Commodore VIC-20 | 51 | 51 | – | – |
| CD-i | 43 | – | – | 43 |
| Sega 32X | 42 | 42 | – | – |
| Arduboy | 41 | – | 41 | – |
| Xbox | 27 | – | – | 27 |
| Virtual Boy | 24 | 24 | – | – |
| Xbox 360 | 11 | – | – | 11 |
| Atari 8-bit computers | 10 | 10 | – | – |
| Neo Geo Pocket | 9 | 9 | – | – |
| PlayStation 3 | 8 | – | – | 8 |
| Nintendo 64DD | 7 | – | 7 | – |
| SuperGrafx | 5 | 5 | – | – |
| **All** | **45,056** | **26,048** | **8,908** | **10,100** |

A release is counted by what most of its songs are. About 1,500 mix two kinds. (Version 0.8.6)

</details>

<details>
<summary>What each system needs: search programs, players and emulators</summary>

| System | Search programs | Note players | Sound formats | What is emulated |
| --- | ---: | ---: | ---: | --- |
| NES | 1 | – | – | whole console, about 70 kinds of cartridge |
| Super Nintendo | 1 | – | – | both processors, 3 extra cartridge chips |
| Game Boy Advance | 2 | 1 | – | whole console |
| Genesis | 4 | – | – | both processors, both sound chips |
| Nintendo DS | 9 | 6 | 18 | – |
| Game Boy Color | 1 | – | – | whole console |
| Commodore 64 | 1 | – | – | whole computer and its cassette drive |
| Game Boy | 1 | – | – | whole console |
| Amiga | 1 | 7 | – | whole computer, for games without music files |
| PlayStation | 5 | 14 | 6 | – |
| PICO-8 | 1 | 1 | – | – |
| PlayStation 2 | 9 | 3 | 27 | – |
| Dreamcast | 3 | 3 | 17 | – |
| PSP | 6 | 1 | 14 | – |
| Wii | 2 | 2 | 36 | – |
| Nintendo 64 | 31 | 13 | 2 | – |
| Master System | 1 | – | – | whole console |
| Game Gear | 1 | – | – | whole console |
| MSX | 1 | – | – | whole computer |
| Arcade | 1 | – | – | sound half of 391 boards, 19 sound chips |
| Switch | 3 | 3 | 29 | (a few GBA collections) |
| GameCube | 2 | 2 | 27 | – |
| Saturn | 4 | – | 16 | sound half |
| Sega CD | 1 | – | 5 | – |
| Nintendo 3DS | 2 | 1 | 18 | – |
| MS-DOS | 3 | 19 | 4 | – |
| Famicom Disk System | 1 | – | – | console and disk drive |
| PC Engine | 1 | – | – | whole console |
| Atari Lynx | 1 | – | – | whole console |
| Atari 2600 | 2 | – | – | whole console, 12 kinds of cartridge |
| Atari ST | 1 | – | – | whole computer and its disk drive |
| Neo Geo | 1 | – | – | sound half |
| PC Engine CD | 1 | – | 1 | – |
| WonderSwan | 1 | – | – | whole console |
| Amiga CD32 | 1 | – | 1 | – |
| SG-1000 | 1 | – | – | whole console |
| ColecoVision | 1 | – | – | whole console |
| Atari 7800 | 1 | – | – | whole console, 7 kinds of cartridge |
| WonderSwan Color | 1 | – | – | whole console |
| Neo Geo CD | 1 | – | 1 | – |
| 3DO | 1 | – | 6 | – |
| Wii U | 2 | 1 | 16 | – |
| Neo Geo Pocket Color | 1 | – | – | both processors |
| Atari Jaguar | 0 | 1 | – | – |
| Atari 5200 | 1 | – | – | whole console |
| Commodore VIC-20 | 1 | – | – | whole computer |
| CD-i | 1 | – | 2 | – |
| Sega 32X | 1 | – | – | Genesis plus the 32X's two processors |
| Arduboy | 1 | 1 | – | – |
| Xbox | 2 | – | 6 | – |
| Virtual Boy | 1 | – | – | whole console |
| Xbox 360 | 2 | – | 7 | – |
| Atari 8-bit computers | 1 | – | – | whole computer and its disk drive |
| Neo Geo Pocket | 1 | – | – | both processors |
| PlayStation 3 | 2 | – | 4 | – |
| Nintendo 64DD | 1 | 1 | – | – |
| SuperGrafx | 1 | – | – | whole console |

Some systems share a search program or a player (Game Boy and Game Boy Color, for example), so the columns add up to more than the totals above.

</details>

## Getting started

You need a 64-bit phone or tablet with Android 11 or newer (nearly every phone since 2017), and your own games.

### 1. Install the app

1. On your phone, download the newest `.apk` from the [Releases page](https://github.com/retrotracks/retro-tracks/releases/latest) and open it.
2. Allow your browser or file manager to install apps, if Android asks.
3. Google Play Protect may say it hasn't seen this app before and offer to scan it. That is normal for an app from outside the Play Store: tap
   **Scan app**, and install once it has finished.

<details>
<summary>Check that the file is ours (optional)</summary>

Each release says its SHA-256 and the fingerprint of the key it is signed with:

    sha256sum RetroTracks-*.apk
    apksigner verify --print-certs RetroTracks-*.apk

</details>

### 2. Allow access to files

At the first start, tap **Open Android's setting** and turn on **Allow access to manage all files**, then go back. The app needs this to read
your game folders. Android's text also speaks of changing and deleting, because it has only this one permission for all of it: Retro Tracks
only reads your games and never writes into their folders.

### 3. Choose your games folder

Pick the folder that holds a folder for each console, such as `ROMs`. The app suggests the ones it finds; **Pick a folder** takes any other,
on the phone or on a memory card. You can choose more than one. Then tap **Continue**. Android asks about notifications next: they show
the player's buttons and how far a scan is.

    ROMs/
      snes/      Chrono Trigger.sfc
      n64/       Banjo-Kazooie.z64
      psx/       Metal Gear Solid.m3u
      ...

The same page asks where the **Retro Tracks folder** goes: on the phone, on a memory card, or any other place. It keeps your playlists, song
names, scans, settings, box art and kept music, and it stays when the app is deleted. If one is there from before, the app finds it and goes on
with it, settings and game folders included. [What is in it](#your-files).

To add a folder later, or to say which console a folder is for: **Settings → Game folders**. The app reads your folders when you scan, so after
adding or removing games, run a scan. A few consoles need a file from your own
console first, [listed here](#what-you-need-to-bring): **Settings → Keys**.

<p align="center">
  <img src="docs/screenshots/start-access.jpg" width="30%" alt="Android's setting for access to all files">
  <img src="docs/screenshots/start-folder.jpg" width="30%" alt="Choosing the games folder at the first start">
  <img src="docs/screenshots/scan.jpg" width="30%" alt="The Scan games page">
</p>

### 4. Scan your games

Tap **Look through … games** on the first page. Games the database knows are done first, in seconds each; games it doesn't know are searched
after that, which takes longer. You can listen to what has been found, or use other apps, while it works.

Nothing is scanned unless you start it. For new games, or to choose the consoles, open **⋮ → Scan games**:

| Option | What it does |
|---|---|
| Consoles | Tick the ones to scan, or **Select all** |
| **Scan now** | Scans the games that haven't been scanned yet |
| **Rescan** | Scans every game of the ticked consoles again. Games that gave no music wait for the next update |
| **Rescan Updated Games** | After an update: only the games whose music changed |

Two switches in Settings go easy on the battery: **Scan only while charging**, and **Rest when the phone gets warm**.

### 5. Add box art and videos (optional)

Box art comes by itself from the libretro collection while you are on Wi-Fi. For more pictures, and short gameplay videos on Now playing, use
[ScreenScraper](https://www.screenscraper.fr):

1. Open **Settings → ScreenScraper Settings** and sign in. An account is free (**Create a free account** opens their site) and gives you more
   games a day. Your password stays on your phone, locked with a key that never leaves it, and is only ever sent to ScreenScraper.
2. Have you scraped with ES-DE or another app already? Under **Downloaded media**, choose its `downloaded_media` folder. Its pictures and videos
   are used, and new ones are added there.
3. Open **Settings → Scrape games**, tick the consoles, turn on **Scrape videos** if you want them (a few MB each), and tap **Scrape now**.

It uses Wi-Fi only, unless you turn on **Scrape on mobile data**. ScreenScraper is told a game's file name, size and checksum, never the game itself.

### 6. Help the database grow (optional)

Turn on **Settings → Share my scans**. When your phone finds music in a game the database doesn't know yet, it sends in where the music
lies, so the next person's scan takes seconds. It is off until you turn it on, and the same switch turns it off again. No music, no file names and nothing about you
is sent: [here is exactly what is](#sharing-what-your-phone-finds).

<p align="center">
  <img src="docs/screenshots/screenscraper.jpg" width="30%" alt="ScreenScraper Settings: media folder and sign-in">
  <img src="docs/screenshots/scrape.jpg" width="30%" alt="The Scrape games page">
  <img src="docs/screenshots/share.jpg" width="30%" alt="The Share my scans switch in Settings">
</p>

## Features

### A look for every console

Each console's games come in its own colors, type and background, and Now playing changes with the song. Under **Settings → Theme** you can also
use one console's look for the whole app, or choose **Custom** with two colors of your own. When a console gets a new look, its earlier one stays
in that list as "(old)".

<p align="center">
  <img src="docs/screenshots/playing-genesis.jpg" width="23%" alt="Genesis">
  <img src="docs/screenshots/playing-game-boy.jpg" width="23%" alt="Game Boy">
  <img src="docs/screenshots/playing-super-nintendo.jpg" width="23%" alt="Super Nintendo">
  <img src="docs/screenshots/playing-nintendo-64.jpg" width="23%" alt="Nintendo 64">
</p>

- Consoles as a list or a grid, with their logos or as 3D models
- Two, three or four games in a row
- Light, dark, or as the phone
- **Retro CRT**: scan lines over the whole app, like an old TV (on at first)

<p align="center">
  <img src="docs/screenshots/themes.jpg" width="23%" alt="The list of themes">
  <img src="docs/screenshots/consoles-3d.jpg" width="23%" alt="The consoles as 3D models">
  <img src="docs/screenshots/games.jpg" width="23%" alt="Super Nintendo games, three in a row">
  <img src="docs/screenshots/playing-32x.jpg" width="23%" alt="A song playing in the Sega 32X look">
</p>

### Visualizers and game videos

Now playing shows the box art, the game's video (if you scraped videos) or a visualizer. **Settings → Picture on Now playing** puts them in the
order you like: the first one a game has is shown. Tap the picture for the next one, swipe to change the visualizer. There are twelve,
drawn after old games and hardware, and they move to the music. **Match the console** picks one that suits each game.

<p align="center"><img src="docs/screenshots/visualizers.jpg" width="100%" alt="Eight of the visualizers: Green Screen, Pixel Bars, Rock Field, Formation, Brick Breaker, Block Drop, Jungle Run and Horizon"></p>

<p align="center"><img src="docs/screenshots/picture-order.jpg" width="40%" alt="The order of box art, game video and visualizer in Settings"></p>

### A real music library

- Browse by console, game or song, or shuffle everything. Swipe sideways to change tabs.
- **Search** with the magnifying glass at the top of every list: consoles, games, tracks and playlists in one list. Only what has
  every word you type is shown, so a game's name and a song's name together find that one song. Hold a result to select several, games and
  tracks together, then export them, hide them or add them to a playlist.
- Playlists, favourites, a queue, and sorting by name, newest or most played.
- Music, jingles and sound effects have tabs of their own. If a song is in the wrong one, hold it and move it; you can rename or hide it, too.
- Many songs have their real names, from the app's own list. Nothing has to be looked up.
- Discs, other versions and ROM hacks are listed inside their game, with only the songs that are new. **Hide ROM hacks** leaves the hacks out.
- Plays with the screen off, with controls on the lock screen. Works with a controller, too.

### On the home screen

Hold an empty spot on the home screen, choose **Widgets**, then Retro Tracks. There are three:

- **Music controls**: the song on its box art, with previous, play, next, favourite and shuffle
- **Small music controls**: a square with previous, play and next on the box art
- **Favourite songs**: a single play/pause button for your Favourites, shuffled

<p align="center">
  <img src="docs/screenshots/search.jpg" width="30%" alt="A search, with games and tracks selected">
  <img src="docs/screenshots/widgets.jpg" width="30%" alt="The three widgets on a home screen">
</p>

### Take the music with you

**Export** on a game's page, or on songs you have selected, saves them as:

- **MP3** or **FLAC**, with names and box art, in your Download folder
- **Sound files**: the game's own music files (VGM, SPC, ADX...), where there are any
- **Keep in Retro Tracks**: a small copy inside the app, so the songs play without the game

An export never replaces a file that is there. A song exported again after an update, with other sound than before, is saved beside the old one.

<p align="center"><img src="docs/screenshots/export.jpg" width="40%" alt="The export choices for Banjo-Kazooie"></p>

### Your files

Everything you may want to keep lies in one folder, `Retro Tracks`, which you can open with any file manager. Deleting the app leaves it alone, and a
new install that is given the folder carries on where the old one stopped.

| In the folder | What it is |
| --- | --- |
| `tracker.db` | Your scans, song names, favourites and playlists |
| `settings.json` | Your settings, game folders and song speeds |
| `media` | Box art and videos: a folder for each console, laid out like ES-DE's `downloaded_media` |
| `keys` | The files from your own consoles |
| `soundtracks` | Kept music, and soundtracks you put there |
| `recycle-bin` | What you deleted in the app, until you empty it |

A picture of your own for a game goes into `media/<console>/my covers`, named after the game's file (`Game (USA).png` for `Game (USA).zip`). It is shown
instead of the downloaded one, and the app never replaces it. Videos work the same way in `my videos`.

Only the ScreenScraper password stays out of the folder, because other apps could read it there. You sign in again after a new install.
Your key files are in it, so leave out `keys` when you give the folder to someone.

Under **Settings → Your files**:

- **Retro Tracks folder** moves it to another place. The app checks the free space, copies everything, compares every copy with its original, and
  only then uses the new folder. You decide whether the old files are deleted.
- **Manage data** lists what the app has stored: exported songs, kept music, soundtracks, pictures and videos, with their sizes. What you delete
  there goes to a recycle bin, which stays until you empty it.

<p align="center">
  <img src="docs/screenshots/your-files.jpg" width="40%" alt="Your files in Settings: the Retro Tracks folder and Manage data">
  <img src="docs/screenshots/manage-data.jpg" width="40%" alt="Manage data: what is stored, with sizes, and the recycle bin">
</p>

### Updates that keep everything

Settings, **Check for updates** shows whether there is a newer app or music database, fetches either one with a tap, and lists what
changed in a few lines. When something new is there, the app asks once as it opens: **Update** goes to that page, **Skip** leaves you in peace
until the version after it. A switch in Settings turns the question off. The first time, Android asks whether Retro Tracks may install apps. After an update, **Rescan Updated Games** scans only the games whose music changed since you scanned them.

The app keeps a **scan tracker**: what it found, with which version, and your favourites, playlists and song names. An update never
loses scans of your own that the database doesn't have. A copy lies in the folder `Retro Tracks`, so even a new install finds them again.

## What it can read

46 systems, from the NES to the Switch, and 12 as an experiment: MS-DOS, Commodore 64 (cassettes, cartridges and disks), Amiga, VIC-20,
Atari 2600, 5200, 7800, Lynx, Jaguar, ST and 8-bit computers, and the Arduboy. The app comes with a list of about 45,000 releases and where their music
lies, so those are read in seconds. Other games are searched, which takes a little longer.

<details>
<summary>All systems, with how many releases have music</summary>

| Console | Releases tried | With music |
| --- | ---: | ---: |
| Nintendo Entertainment System | 6,365 | 4,395 |
| Famicom Disk System | 399 | 325 |
| Super Nintendo | 4,162 | 3,743 |
| Game Boy | 2,623 | 2,132 |
| Game Boy Color | 3,543 | 2,345 |
| Game Boy Advance | 3,881 | 3,427 |
| Virtual Boy | 27 | 24 |
| Nintendo 64 | 1,322 | 1,009 |
| Nintendo 64DD | 15 | 7 |
| Nintendo DS | 3,040 | 2,679 |
| Nintendo 3DS | 441 | 387 |
| GameCube | 687 | 616 |
| Wii | 1,355 | 1,052 |
| Wii U | 116 | 92 |
| Nintendo Switch | 1,155 | 637 |
| PlayStation | 2,299 | 2,106 |
| PlayStation Portable | 1,377 | 1,213 |
| PlayStation 2 | 1,651 | 1,492 |
| PlayStation 3 | 10 | 8 |
| SG-1000 | 188 | 120 |
| Master System | 1,037 | 770 |
| Game Gear | 823 | 731 |
| Genesis / Mega Drive | 3,645 | 3,158 |
| Sega CD / Mega-CD | 506 | 447 |
| Sega 32X | 50 | 42 |
| Sega Saturn | 650 | 611 |
| Dreamcast | 1,451 | 1,393 |
| Xbox | 33 | 27 |
| Xbox 360 | 18 | 11 |
| PC Engine / TurboGrafx-16 | 323 | 313 |
| SuperGrafx | 5 | 5 |
| PC Engine CD / TurboGrafx-CD | 134 | 133 |
| Arcade | 806 | 644 |
| Neo Geo | 174 | 164 |
| Neo Geo CD | 105 | 102 |
| Neo Geo Pocket | 9 | 9 |
| Neo Geo Pocket Color | 82 | 77 |
| WonderSwan | 146 | 123 |
| WonderSwan Color | 133 | 111 |
| Arduboy | 423 | 41 |
| Atari 2600 | 837 | 189 |
| Atari 5200 | 117 | 59 |
| Atari 7800 | 228 | 113 |
| Atari Lynx | 321 | 201 |
| Atari Jaguar | 264 | 64 |
| Atari 8-bit computers | 33 | 10 |
| Atari ST | 321 | 185 |
| ColecoVision | 185 | 114 |
| Commodore Amiga | 6,270 | 2,121 |
| Amiga CD32 | 154 | 121 |
| Commodore CDTV | 4 | 0 |
| Commodore 64 | 3,750 | 2,194 |
| Commodore VIC-20 | 232 | 51 |
| MSX and MSX2 | 941 | 652 |
| MS-DOS | 1,753 | 346 |
| Philips CD-i | 58 | 43 |
| 3DO | 196 | 92 |
| PICO-8 | 2,533 | 1,780 |

(Counted by release: regions, revisions and hacks apart.)

</details>

## What you need to bring

The app contains **no games, no music, no console keys and no system files**, and will not say where to get them.

- Android 11 or newer.
- Your own games, in folders named after their consoles (`gba`, `N64`, `PlayStation 2`...). Any folder can be matched by hand.
- For Nintendo Switch: `prod.keys` from your own console. For Famicom Disk System: `disksys.rom`. For ColecoVision: `colecovision.rom`. For Rock Band: `harmonix.keys`.
- For the computers and one Atari console, their system files: Commodore 64 `c64-kernal.bin` and `c64-basic.bin` (and `drive-1541.bin` for disks), VIC-20 `vic20-kernal.bin` and
  `vic20-basic.bin`, Atari ST `tos.img` (TOS 1.02), Atari 8-bit `ATARIXL.ROM`, Atari 5200 `5200.rom`. For some Amiga games:
  `kick34005.A500` (Kickstart 1.3).
- For Wii: an installed Dolphin emulator (the app looks for the common key in it), or a file with the key.

Import them in Settings, Keys, or put them into `keys` in the `Retro Tracks` folder yourself. The app never sends them anywhere.

## Sharing what your phone finds

Off until you turn it on: Settings, **Share my scans**. Then the app sends, on Wi-Fi only,

- for games the database doesn't know yet: a fingerprint of the game, its title when the file is named like an official release, where
  in the game the songs lie, their lengths and the names the game's own files give them;
- song names you typed, and songs you moved between Music, Jingles and Sounds.

No music, no part of a game, no file names or folders of yours, no playlists or play counts, nothing about you or your phone. A random
number goes along, so that one phone counts once. A find is only used when two phones agree on it or our own scan does.

It goes to a small mailbox at Cloudflare, whose program is [part of this project](tools/share/worker.js). It keeps the
parcel and the time, not the internet address it came from. (Cloudflare itself sees that address, as every host does.)

"Share as a file" makes the same kind of list as a text file, to look at or to attach to an issue.

## What goes online

| What | When | Switch |
|---|---|---|
| A game's title, to libretro's and GitHub's servers, for its box art | when a game is shown | Automatic box art (on) |
| File name, size and checksum, to ScreenScraper | when you press Scrape | |
| A look for newer versions, at this project's page | when the app opens, and when you open Check for updates | Check when the app opens (on) |
| What your scans found, to this project's mailbox at Cloudflare | after a scan, on Wi-Fi | Share my scans (off) |

## Reporting

A game that gives no music, wrong songs or a crash: open an [issue](https://github.com/retrotracks/retro-tracks/issues) with the game's name, its
console, region and kind of file (`.chd`, `.zip`...), and what happened. Settings, About, Share the log adds the app's log;
it holds the names of the files that were read, so look through it first. Please never attach games, music or keys.

## Building it

You need Android Studio (or its command-line tools) with NDK 28.2.13676358 and CMake 3.31.5, and a Java 21 JDK.

    ./gradlew :app:assembleRelease

ScreenScraper wants to know which app is asking, so the Scrape page needs a developer name and password from them: two lines in a file
named `screenscraper.key` in the project's folder, or `-Pscreenscraper=<file>`. Without it everything else works, and that page is left out.

The parts of FFmpeg in `music/ffmpeg` are ready-made; `music/ffmpeg/build.sh` makes them again from FFmpeg's own source.
The result is unsigned, for signing with a key of your own (`apksigner`). To try a build out, add `-Pdebugkey`: it is then
signed with your debug key. For phones only, without the emulator's half: `-Pabi=arm64-v8a`.

- `app/` is the app itself (Kotlin, Jetpack Compose).
- `music/` finds and plays the music (C++, with a thin Kotlin side in `MusicNative.kt`).
- `music/libs/` holds the libraries it uses, with a note where something was changed.
- `music/src/main/cpp/readers/solutions_data.cpp` is the list of games, packed. `tools/games_list.py` turns it into plain
  text and back, and says what its columns are.

## Licence

[GNU Affero General Public License 3.0](LICENSE). What it is built on, and whom to thank, is in [CREDITS.md](CREDITS.md).

The music belongs to those who made it. This app plays what is in the games you own; it hands out none. It is not
connected with Nintendo, Sony, Sega, Microsoft or any other maker of consoles or games; their names and logos are theirs
and only say which console is meant.
