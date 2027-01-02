cmake_minimum_required(VERSION 3.22)
project(retrotracks_music C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
add_compile_options(-O2 -fvisibility=hidden -ffunction-sections -fdata-sections)

set(LIBS "${CMAKE_CURRENT_SOURCE_DIR}/../../../libs")
set(FF "${CMAKE_CURRENT_SOURCE_DIR}/../../../ffmpeg/${ANDROID_ABI}")

# --- Ogg, Vorbis (for the odd Vorbis games use; plain Ogg files go through it too) ---
file(GLOB vorbis "${LIBS}/vorbis/lib/*.c")
list(FILTER vorbis EXCLUDE REGEX "/(barkmel|psytune|tone|vorbisenc)\\.c$")
add_library(ms_vorbis STATIC ${vorbis} "${LIBS}/ogg/src/bitwise.c" "${LIBS}/ogg/src/framing.c")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/ogg/ogg/config_types.h" "#include <stdint.h>\ntypedef int16_t ogg_int16_t;\ntypedef uint16_t ogg_uint16_t;\ntypedef int32_t ogg_int32_t;\ntypedef uint32_t ogg_uint32_t;\ntypedef int64_t ogg_int64_t;\ntypedef uint64_t ogg_uint64_t;\n")
target_include_directories(ms_vorbis PUBLIC "${LIBS}/vorbis/include" "${LIBS}/ogg/include" "${CMAKE_CURRENT_BINARY_DIR}/ogg" PRIVATE "${LIBS}/vorbis/lib")
target_compile_options(ms_vorbis PRIVATE -w)

# --- FFmpeg, built beforehand by music/ffmpeg/build.sh ---
foreach(lib avformat avcodec swresample avutil)
  add_library(ms_${lib} STATIC IMPORTED)
  set_target_properties(ms_${lib} PROPERTIES IMPORTED_LOCATION "${FF}/lib/lib${lib}.a" INTERFACE_INCLUDE_DIRECTORIES "${FF}/include")
endforeach()

# --- mpg123: MPEG sound inside game files (Electronic Arts' own kind, FSB banks, Ubisoft …), for vgmstream ---
set(mpg "${LIBS}/mpg123/src")
set(mpg_sources "${mpg}/compat/compat.c" "${mpg}/compat/compat_str.c")
foreach(f parse frame format dct64 equalizer id3 optimize readers tabinit libmpg123 index layer1 layer2 layer3 synth synth_s32 synth_real stringbuf feature lfs_wrap)
  list(APPEND mpg_sources "${mpg}/libmpg123/${f}.c")
endforeach()
add_library(ms_mpg123 STATIC ${mpg_sources})
target_include_directories(ms_mpg123 PUBLIC "${mpg}/include" PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/config/mpg123" "${mpg}" "${mpg}/compat" "${mpg}/libmpg123")
target_compile_definitions(ms_mpg123 PRIVATE HAVE_CONFIG_H OPT_GENERIC REAL_IS_FLOAT BUILDING_MPG123)
target_compile_options(ms_mpg123 PRIVATE -w -O3)

# --- vgmstream: the sound formats games use ---
set(vgm "${LIBS}/vgmstream/src")
file(GLOB vgm_sources "${vgm}/*.c" "${vgm}/base/*.c" "${vgm}/coding/*.c" "${vgm}/coding/libs/*.c" "${vgm}/layout/*.c" "${vgm}/meta/*.c" "${vgm}/util/*.c")
# Declarations right after case labels are C23, which the NDK's Clang refuses: an empty statement after each label.
file(READ "${vgm}/base/codec_info.c" codec_info)
string(REGEX REPLACE "(case [A-Za-z0-9_]+:)" "\\1 ;" codec_info "${codec_info}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/codec_info.c" "${codec_info}")
list(REMOVE_ITEM vgm_sources "${vgm}/base/codec_info.c")
# Banks of hundreds of sounds: the format that fitted the first is tried first for the others (there are some 500).
file(READ "${vgm}/vgmstream_init.c" vgm_init)
string(REPLACE "VGMSTREAM* detect_vgmstream_format(STREAMFILE* sf) {" "static _Thread_local int first_format, last_format;
void vgmstream_prefer(int format) { first_format = format; }
int vgmstream_matched(void) { return last_format; }

VGMSTREAM* detect_vgmstream_format(STREAMFILE* sf) {
    const int hint = first_format;
    first_format = 0;
    if (sf && hint > 0 && hint <= init_vgmstream_count) {
        VGMSTREAM* vgmstream = init_vgmstream_functions[hint - 1](sf);
        if (vgmstream) {
            vgmstream->format_id = hint;
            if (prepare_vgmstream(vgmstream, sf)) return last_format = hint, vgmstream;
            close_vgmstream(vgmstream);
        }
    }" vgm_init "${vgm_init}")
string(REPLACE "        return vgmstream;" "        last_format = i + 1;
        return vgmstream;" vgm_init "${vgm_init}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/vgmstream_init.c" "${vgm_init}")
list(REMOVE_ITEM vgm_sources "${vgm}/vgmstream_init.c")
# Surf's Up (PlayStation 2): as TMNT's.
file(READ "${vgm}/meta/ubi_sb.c" ubi_sb)
string(REPLACE "if (sb->version == 0x00190002 && sb->platform == UBI_PS2) {" "if ((sb->version == 0x00190002 || sb->version == 0x00190005) && sb->platform == UBI_PS2) {" ubi_sb "${ubi_sb}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/ubi_sb.c" "${ubi_sb}")
list(REMOVE_ITEM vgm_sources "${vgm}/meta/ubi_sb.c")
# Eurocom's streams (Ice Age 3, Quantum of Solace): one side only when the samples they name are as many as all their bytes hold.
file(READ "${vgm}/meta/musx.c" musx)
string(REPLACE "    if (musx->channels == 0)
        musx->channels = default_channels;" "    if (musx->channels == 0 && musx->version == 10 && (musx->codec == DAT || musx->codec == PSX) && musx->loops_offset == 0x30 && read_u32le(0x3c, sf) > 0 &&
            ((uint64_t)read_u32le(0x40, sf) * 32 == (uint64_t)read_u32le(0x3c, sf) * 56 || (uint64_t)read_u32le(0x40, sf) * 32 == (uint64_t)read_u32le(0x48, sf) * 56))
        musx->channels = 1;
    if (musx->channels == 0)
        musx->channels = default_channels;" musx "${musx}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/musx.c" "${musx}")
list(REMOVE_ITEM vgm_sources "${vgm}/meta/musx.c")
add_library(ms_vgmstream STATIC ${vgm_sources} "${CMAKE_CURRENT_BINARY_DIR}/musx.c" "${CMAKE_CURRENT_BINARY_DIR}/ubi_sb.c" "${CMAKE_CURRENT_BINARY_DIR}/codec_info.c" "${CMAKE_CURRENT_BINARY_DIR}/vgmstream_init.c")
target_include_directories(ms_vgmstream PUBLIC "${vgm}" PRIVATE "${vgm}/base" "${vgm}/coding" "${vgm}/layout" "${vgm}/meta" "${vgm}/util" "${LIBS}/vgmstream")
target_compile_definitions(ms_vgmstream PRIVATE VGM_USE_VORBIS VGM_USE_MPEG VGM_USE_FFMPEG VGM_USE_G7221 VGM_USE_G719 VGM_USE_ATRAC9 USE_ALLOCA)
target_compile_options(ms_vgmstream PRIVATE -w)
target_link_libraries(ms_vgmstream PUBLIC ms_vorbis ms_mpg123 ms_avformat ms_avcodec ms_swresample ms_avutil m z)

# --- Game Music Emu: NES, SNES, Game Boy, PC Engine, MSX packs ---
file(GLOB gme "${LIBS}/gme/gme/*.cpp")
list(FILTER gme EXCLUDE REGEX "/(Vgm|Gym|Ym2612)_")
add_library(ms_gme STATIC ${gme} "${LIBS}/gme/gme/ext/emu2413.c")
target_include_directories(ms_gme PUBLIC "${LIBS}/gme" PRIVATE "${LIBS}/gme/gme")
target_compile_definitions(ms_gme PRIVATE "GME_TYPE_LIST=gme_ay_type,gme_gbs_type,gme_hes_type,gme_kss_type,gme_nsf_type,gme_nsfe_type,gme_sap_type,gme_spc_type,gme_sp2_type" HAVE_ZLIB_H HAVE_STDINT_H BLARGG_LITTLE_ENDIAN=1 NDEBUG)
target_compile_options(ms_gme PRIVATE -w)

# --- libvgm: VGM packs, arcade boards included ---
set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
set(BUILD_LIBAUDIO OFF)
set(BUILD_PLAYER OFF)
set(BUILD_VGM2WAV OFF)
set(BUILD_TESTS OFF)
set(USE_SANITIZERS OFF)
set(LIBRARY_TYPE STATIC)
set(BUILD_SHARED_LIBS OFF)
add_subdirectory("${LIBS}/libvgm" libvgm EXCLUDE_FROM_ALL)

# --- LazyUSF and psflib: Nintendo 64 packs ---
file(GLOB usf "${LIBS}/lazyusf2/ai/*.c" "${LIBS}/lazyusf2/api/*.c" "${LIBS}/lazyusf2/debugger/dbg_decoder.c" "${LIBS}/lazyusf2/main/*.c" "${LIBS}/lazyusf2/memory/*.c"
  "${LIBS}/lazyusf2/pi/*.c" "${LIBS}/lazyusf2/r4300/*.c" "${LIBS}/lazyusf2/rdp/*.c" "${LIBS}/lazyusf2/ri/*.c" "${LIBS}/lazyusf2/rsp/*.c" "${LIBS}/lazyusf2/rsp_hle/*.c"
  "${LIBS}/lazyusf2/rsp_lle/rsp.c" "${LIBS}/lazyusf2/si/*.c" "${LIBS}/lazyusf2/usf/*.c" "${LIBS}/lazyusf2/vi/*.c")
add_library(ms_usf STATIC ${usf} "${LIBS}/psflib/psflib.c")
target_include_directories(ms_usf PUBLIC "${LIBS}/lazyusf2" "${LIBS}/psflib")
target_compile_options(ms_usf PRIVATE -w)
if(ANDROID_ABI STREQUAL "x86_64")
  target_compile_definitions(ms_usf PRIVATE ARCH_MIN_SSE2)
endif()

# --- CHD discs; its zstd and LZMA also serve the other readers ---
set(CHDR_WANT_TESTS OFF)
set(INSTALL_STATIC_LIBS OFF)
set(CHDR_VERIFY_BLOCK_CRC OFF)
add_subdirectory("${LIBS}/libchdr" libchdr EXCLUDE_FROM_ALL)

# --- The Saturn's sound CPU (Musashi 68000) and sound chip (MAME's SCSP), for the Saturn music player ---
add_library(ms_saturn STATIC "${LIBS}/saturn/scsp.c" "${LIBS}/saturn/scspdsp.c" "${LIBS}/musashi/m68kcpu.c" "${LIBS}/musashi/m68kops.c")
target_include_directories(ms_saturn PUBLIC "${LIBS}/saturn" "${LIBS}/musashi" PRIVATE "${LIBS}/libvgm")
target_compile_options(ms_saturn PRIVATE -w)

# --- Ours, on top of emufii's gamemusic ---
# The finished song lists of known games (tools/soundtracks/answers.py makes the file; without it they are scanned).
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/readers/answers.bin")
  set_source_files_properties(readers/answers.cpp PROPERTIES COMPILE_DEFINITIONS "ANSWERS_FILE=\"${CMAKE_CURRENT_SOURCE_DIR}/readers/answers.bin\"" OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/readers/answers.bin")
endif()
add_library(ms_reader STATIC album.cpp chips/gb.cpp chips/nes.cpp chips/sms.cpp chips/vb.cpp chips/coleco.cpp chips/atari.cpp chips/atarist.cpp chips/amiga500.cpp chips/lynx.cpp chips/commodore.cpp chips/vic20.cpp chips/wswan.cpp chips/ngp.cpp chips/msx.cpp chips/pce.cpp chips/board.cpp chips/arcade.cpp chips/genesis.cpp chips/mars.cpp chips/snes.cpp chips/snes_songs.cpp chips/gba.cpp chips/gba_songs.cpp chips/watch.cpp
  gamemusic/aes.cpp gamemusic/chd.cpp gamemusic/containers.cpp gamemusic/disc.cpp gamemusic/gba_mp2k.cpp gamemusic/n64_music.cpp gamemusic/syn_seq.cpp gamemusic/xm.cpp gamemusic/dse.cpp gamemusic/ps2_music.cpp gamemusic/nds_sseq.cpp gamemusic/nds_tracker.cpp gamemusic/nds_packs.cpp gamemusic/it.cpp gamemusic/nw_seq.cpp gamemusic/jai_seq.cpp gamemusic/musyx.cpp gamemusic/nintendo.cpp
  gamemusic/sha256.cpp gamemusic/source.cpp gamemusic/wii_keys.cpp gamemusic/wiiu.cpp gamemusic/saturn_music.cpp gamemusic/dc_msb.cpp gamemusic/dc_dtpk.cpp gamemusic/dos_opl.cpp gamemusic/dos_notes.cpp gamemusic/dos_modules.cpp gamemusic/med_modules.cpp gamemusic/amiga_songs.cpp gamemusic/paula_song.cpp
  readers/answers.cpp readers/archives.cpp readers/arduboy.cpp readers/blocks.cpp readers/carve.cpp readers/chips.cpp readers/common.cpp readers/dsp_find.cpp readers/sega_streams.cpp readers/segacd.cpp readers/ea.cpp readers/harmonix.cpp readers/identity.cpp readers/keep.cpp readers/lists.cpp readers/notes.cpp readers/nx_bgm.cpp readers/lzma2.c readers/nintendo_discs.cpp readers/open.cpp readers/dos.cpp readers/dos_sierra.cpp readers/dos_adlib.cpp readers/dos_packed.cpp readers/pico8.cpp readers/amiga.cpp readers/boards.cpp readers/ps2.cpp readers/ps_twins.cpp readers/psadpcm.cpp readers/psx.cpp readers/raw.cpp readers/side_mix.cpp readers/solutions.cpp readers/solutions_data.cpp readers/switch.cpp readers/tracks.cpp readers/xbox.cpp readers/zip.cpp
  packs/packs.cpp packs/tags.cpp)
target_include_directories(ms_reader PUBLIC . gamemusic "${LIBS}/libchdr/deps/zstd-1.6.0" "${LIBS}/libchdr/deps/lzma-26.02/include" "${LIBS}/lzma2" "${LIBS}/libvgm")
target_compile_options(ms_reader PRIVATE -Wall -Wno-unused-parameter)
target_link_libraries(ms_reader PUBLIC ms_vgmstream ms_gme vgm-player vgm-emu vgm-utils ms_usf ms_saturn chdr-static chdr-lzma zstd z)

# --- LAME: songs saved as MP3 files ---
file(GLOB lame "${LIBS}/lame/libmp3lame/*.c")
list(FILTER lame EXCLUDE REGEX "/mpglib_interface\\.c$")
add_library(ms_lame STATIC ${lame})
target_include_directories(ms_lame PUBLIC "${LIBS}/lame/include" PRIVATE "${LIBS}/lame" "${LIBS}/lame/libmp3lame")
target_compile_definitions(ms_lame PRIVATE HAVE_CONFIG_H)
target_compile_options(ms_lame PRIVATE -w -O3)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/jni.cpp")
  add_library(retrotracks_music SHARED jni.cpp)
  target_link_libraries(retrotracks_music PRIVATE ms_reader ms_lame log)
  target_link_options(retrotracks_music PRIVATE -Wl,--gc-sections -Wl,--exclude-libs,ALL -Wl,-z,max-page-size=16384)
endif()

