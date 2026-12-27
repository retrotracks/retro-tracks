<p align="center"><img src="docs/icon.png" width="160" alt="Retro Tracks"></p>

# Retro Tracks

An Android app that finds the music inside your own games and plays it like a music library: by console, by game, as
one long list, in playlists. From the NES to the Switch.

- **Your games stay as they are.** They are only read. Nothing is written into your game folders.
- **Private.** No account needed, no ads, no tracking. What goes over the internet, and when, is [listed below](#what-goes-online).
- **Plays as the console did**: the consoles' sound chips and the games' own sound programs are run, not recorded.
- **One entry per game.** Other versions, further discs and ROM hacks are listed inside it, with only the songs that are new.
- Shuffle, playlists, favourites, a queue, playing with the screen off, controls on the lock screen.
- Export to MP3 or FLAC with names and box art, or keep a game's music without the game.
- Retro visualizers. Works with a controller, too.

**This is an early version.** Things will change, and some games give wrong or no songs. [Reports are welcome](#reporting).

## Installing

Take the newest `.apk` from the [Releases page](https://github.com/retrotracks/retro-tracks/releases/latest), open it on the phone, and allow your browser or file manager to
install apps when Android asks. Google Play Protect may offer to scan it first, as it does with any app it hasn't seen before;
that is up to you, and "Install without scanning" works as well. It needs Android 11 or newer on a 64-bit phone (nearly every phone since 2017).

At the first start the app asks for the folder with your games and for the right to read files; then Settings, Scan games
finds the music. Updates go over the installed app and keep everything.

Each release says its SHA-256 and the fingerprint of the key it is signed with, so you can check that the file is ours:

    sha256sum RetroTracks-*.apk
    apksigner verify --print-certs RetroTracks-*.apk

## What it can read

The app comes with a list of games and where their music lies, so those are read in seconds. Other games are searched,
which takes a little longer.

| Console | Releases tried | With music |
| --- | ---: | ---: |
| Nintendo Entertainment System | 5,830 | 3,603 |
| Famicom Disk System | 200 | 140 |
| Super Nintendo | 3,479 | 3,113 |
| Game Boy | 2,157 | 1,872 |
| Game Boy Color | 2,581 | 1,924 |
| Game Boy Advance | 3,707 | 3,232 |
| Virtual Boy | 22 | 21 |
| Nintendo 64 | 1,277 | 804 |
| Nintendo 64DD | 15 | 7 |
| Nintendo DS | 1,771 | 1,380 |
| Nintendo 3DS | 430 | 377 |
| GameCube | 655 | 482 |
| Wii | 1,354 | 1,022 |
| Wii U | 113 | 90 |
| Nintendo Switch | 1,031 | 533 |
| PlayStation | 2,060 | 1,857 |
| PlayStation Portable | 1,188 | 1,034 |
| PlayStation 2 | 1,618 | 1,460 |
| SG-1000 | 188 | 110 |
| Master System | 1,023 | 698 |
| Game Gear | 800 | 654 |
| Genesis / Mega Drive | 3,481 | 2,937 |
| Sega CD / Mega-CD | 35 | 31 |
| Sega Saturn | 633 | 551 |
| Dreamcast | 136 | 114 |
| Xbox | 13 | 12 |
| Xbox 360 | 1 | 0 |
| PC Engine / TurboGrafx-16 | 297 | 267 |
| SuperGrafx | 5 | 5 |
| PC Engine CD / TurboGrafx-CD | 95 | 94 |
| Arcade | 768 | 622 |
| Neo Geo | 174 | 164 |
| Neo Geo CD | 77 | 76 |
| Neo Geo Pocket | 9 | 9 |
| Neo Geo Pocket Color | 73 | 70 |
| WonderSwan | 120 | 102 |
| WonderSwan Color | 104 | 88 |
| ColecoVision | 139 | 84 |
| Amiga CD32 | 154 | 89 |
| Commodore CDTV | 3 | 0 |
| MSX and MSX2 | 682 | 451 |
| Philips CD-i | 54 | 40 |
| 3DO | 196 | 92 |
| PICO-8 | 2,533 | 1,780 |

(Counted by release: regions, revisions and hacks apart.)

## What you need to bring

The app contains **no games, no music, no console keys and no system files**, and will not say where to get them.

- Android 11 or newer.
- Your own games, in folders named after their consoles (`gba`, `N64`, `PlayStation 2`...). Any folder can be matched by hand.
- For Nintendo Switch: `prod.keys` from your own console. For Famicom Disk System: `disksys.rom`. For ColecoVision: `colecovision.rom`. For Rock Band: `harmonix.keys`.
- For Wii: an installed Dolphin emulator (the app looks for the common key in it), or a file with the key.

They are imported in Settings, Keys, and stay in the app's private folder.

## Box art and videos

- **Automatic box art:** libretro's and GitHub's servers are asked for a game's picture by its name. A switch in the settings turns that off.
- **Settings, Scrape games** asks [ScreenScraper](https://www.screenscraper.fr) for the box art of the consoles you tick, and for short gameplay
  videos if you want them (off at first). It is told a game's file name, size and checksum, never the game itself.
- **ScreenScraper Settings:** an account there is free and gives you more games a day. The password is kept on your phone, locked with a
  key that never leaves it, and is only ever sent to ScreenScraper. On the same page you can pick a **media folder** that another app
  has filled already, such as ES-DE's `downloaded_media`: its pictures and videos are used, and new ones are added to it.
- **Mobile data** is only used for this when "Scrape on mobile data" is on.

## Updates

Settings, **Check for updates** shows whether there is a newer app or music database, fetches either one with a tap, and lists what
changed in a few lines. After an update, **Rescan Updated Games** scans only the games whose music changed since you scanned them.

The app keeps a **scan tracker**: what it found, with which version, and your favourites, playlists and song names. An update never
loses scans of your own that the database doesn't have. A copy lies in the folder `Retro Tracks`, so even a new install finds them again.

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
| A look for newer versions, at this project's page | when you open Check for updates | |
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
