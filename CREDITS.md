# Credits

Retro Tracks is free software under the GNU Affero General Public License, version 3 (see LICENSE). It is built on the
work of many others. What follows is in the app, with its licence and what was changed.

## Reading and playing the music

- **gamemusic**, from emufii (https://github.com/jojodogm-ctrl/emufii), AGPL-3.0: finds the music inside game files.
  Retro Tracks adds its own readers on top (`music/src/main/cpp/readers`, `packs`, `chips`, and much of `gamemusic`).
- **vgmstream** (https://github.com/vgmstream/vgmstream), ISC: the sound formats games use. Changed: its FFmpeg bridge
  reports the end when a read gives nothing, so a cut file cannot make it ask for ever; Harmonix's .vgs songs keep all 15 parts;
  the Fourier transform for Relic's sound (`coding/libs/relic_mixfft.c`) is written anew, as the old one forbade commercial use.
- **FFmpeg** 9.0.2 (https://ffmpeg.org, commit 946fcce), LGPL 2.1 or later: compressed sound (MP3, AAC, ATRAC and others).
  Unchanged, and built without its GPL parts by `music/ffmpeg/build.sh`.
- **Game Music Emu** (https://github.com/libgme/game-music-emu), LGPL 2.1: NES, Super Nintendo, Game Boy, PC Engine and MSX
  music files. Changed: what a song writes to the sound chip can be noted (`gme/Chip_Log.h`), to find how long it is.
- **libvgm** (https://github.com/ValleyBell/libvgm): the sound chips of many consoles. Each chip's source carries its own
  licence (BSD, MIT, LGPL, GPL-2.0 or later). Left out: the chip under GPL-2.0 only (YMF278B), and Ootake's PC Engine chip,
  whose author forbids commercial use (MAME's plays instead).
- **LazyUSF2** (https://github.com/derselbst/lazyusf2), GPL-2.0 or later, and **psflib**, MIT: Nintendo 64 music files. Changed:
  a safety stop for sets that never make a sound, and a copy of the machine can be made and put back, for jumping about in a song.
- **Musashi** (https://github.com/kstenerud/Musashi), MIT: the Saturn's sound processor. Changed: without its floating point
  and memory management, which that processor doesn't have.
- **MAME's SCSP** (BSD-3-Clause; ElSemi, R. Belmont, kingshriek): the Saturn's sound chip. Changed: its timers, interrupts and
  sound memory copies put back. How Saturn sequences are kept was learned from seq2mid (CyberWarriorX, Misty De Meo).
- **MAME** (https://github.com/mamedev/mame), BSD-3-Clause: how the sound parts of arcade boards and Neo Geo cartridges are put
  together, and how some of them hide their programs (S. Smith, David Haywood, Fabio Priuli, Paul Leaman, Mike Harris, Nicola
  Salmoria, Olivier Galibert, Juergen Buchmueller, Mike Balfour, Howie Cohen, Aaron Giles and the authors of the boards'
  drivers). None of MAME's programs run in the app: its descriptions became lists (`chips/board_layouts.inc`,
  `readers/board_sets.inc`) for Retro Tracks' own small machines.
- Neo Geo Pocket: how its timers, interrupts and system functions behave was learned from **NeoPop** (neopop_uk, GPL-2.0 or later), as
  kept in Mednafen and **Beetle NeoPop** (https://github.com/libretro/beetle-ngp-libretro). The player is ours.
- PICO-8 carts: how the console turns its patterns into sound was learned from **zepto8** (https://github.com/samhocevar/zepto8,
  WTFPL, Sam Hocevar) and **FAKE-08** (https://github.com/jtothebell/fake-08, MIT). The player is ours.
- Arduboy: how its games write down their tunes was learned from **ArduboyPlaytune** (MIT, Chris J. Martinez, Kevin Bates, Josh
  Goebel, Scott Allen), which is based on **arduino-playtune** (https://github.com/LenShustek/arduino-playtune, Len Shustek), and
  **ArduboyTones** (https://github.com/MLXXXp/ArduboyTones, MIT). The reader is ours.
- **libchdr** (https://github.com/rtissera/libchdr), BSD-3-Clause, with **zstd** (BSD), **miniz** (MIT) and the **LZMA SDK**
  (public domain): CHD discs.
- **mpg123**, LGPL 2.1, **Ogg** and **Vorbis**, BSD: MP3 and Ogg Vorbis.
- **LAME** 3.100 (https://lame.sourceforge.io), LGPL 2: songs saved as MP3.
- Rock Band's locked songs: unlocked as **themethod3** (https://github.com/DarkRTA/themethod3, Copyright (C) 2024 Dark, GPL-3.0
  or later, with thanks to Maxton and LocalH) does, its method rewritten in C++. No key is part of Retro Tracks.
- **SGDK** (https://github.com/Stephane-D/SGDK), MIT, by Stephane Dallongeville: its converter shows how the songs of homebrew
  Genesis games (XGM) are laid out. The reader for them is ours.
- PlayStation and PlayStation 2 songs kept as notes: Retro Tracks' own player, written with what **VGMTrans**
  (https://github.com/vgmtrans/vgmtrans, zlib licence) and **OpenGOAL** (https://github.com/open-goal/jak-project) found out.
  For the games of Square's driver family also **xenogears-ex-machina** (https://github.com/brianblakely/xenogears-ex-machina, Brian Blakely, MIT licence).
  How two more games lay out their songs was learned from the descriptions in **CTR-tools** (https://github.com/DCxDemo/CTR-tools)
  and **CTR-ModSDK** (https://github.com/CTR-tools/CTR-ModSDK). None of their code is used.
  OpenGOAL's ISC licence reads:

      Copyright (c) 2020-2026 OpenGOAL Team
      Permission to use, copy, modify, and/or distribute this software for any purpose with or without fee is hereby
      granted, provided that the above copyright notice and this permission notice appear in all copies.
      THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES WITH REGARD TO THIS SOFTWARE INCLUDING
      ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY SPECIAL,
      DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS,
      WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE USE
      OR PERFORMANCE OF THIS SOFTWARE.

## Song names

Most real song names come from people who listened and wrote them down over many years, above all the communities of
**Zophar's Domain** (https://www.zophar.net) and **VGMRips** (https://vgmrips.net). Thank you.
The CD tracks' titles of many disc games come from **MusicBrainz** (https://musicbrainz.org), whose core data is in the
public domain (CC0). Thank you.

## The app

- **AndroidX**, **Jetpack Compose**, **Kotlin** and **kotlinx.coroutines**, Apache-2.0, and **Coil**
  (https://github.com/coil-kt/coil), Apache-2.0, with **AndroidSVG**, **OkHttp**, **Okio** and **Accompanist**, Apache-2.0.
- The fonts: **DM Sans** (https://github.com/googlefonts/dm-fonts), and for the consoles' looks **VT323** (Peter Hull), **Exo 2** (Natanael Gama) and **Oxygen** (Vernon Adams), all SIL Open Font License 1.1.
- The consoles' logos: from **linear-es-de**
  (https://gitlab.com/es-de/emulationstation-de/-/tree/master/themes/linear-es-de), MIT, some of them by Dan Patrick.
  The names and logos themselves belong to the makers of the consoles and only say which console is meant. Without the
  folder `app/src/main/assets/logos` the app shows short names instead.
- Box art: the **libretro thumbnails** collection (https://github.com/libretro-thumbnails), fetched when it is switched on.
  The pictures belong to the games' makers and are not part of the app.
- Box art and gameplay videos: **ScreenScraper** (https://www.screenscraper.fr) and the people who fill it, asked when the user
  starts it. Its texts, pictures and videos are under CC BY-NC-SA 4.0 or belong to the games' makers; none are part of the app.

## The music

Belongs to those who made it. The app plays what is in the user's own games. It contains no music and no part of any game;
its list of games holds fingerprints, places, lengths and song names only.
