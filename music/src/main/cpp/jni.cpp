// The app's way in: app.retrotracks.music.MusicNative.
#include <jni.h>

#ifdef __ANDROID__
#include <android/log.h>
#endif

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <exception>
#include <fstream>
#include <iterator>
#include <vector>

#include <lame.h>

#include "packs/packs.h"
#include "readers/readers.h"
#include "readers/answers.h"
#include "readers/solutions.h"

using namespace gamemusic;

namespace {

struct Album {
  std::shared_ptr<Container> container;
};

struct Playing {
  std::shared_ptr<Container> container;  // outlives the album it came from
  std::unique_ptr<Player> player;
};

std::string text(JNIEnv* env, jstring from) {
  if (!from) return {};
  // Through bytes: the string type of JNI spells some characters its own way.
  jclass type = env->GetObjectClass(from);
#ifdef _WIN32
  // A desktop JVM's default charset may be the ANSI code page (Java 17, or file.encoding=COMPAT): ask for UTF-8 by name.
  jstring utf8 = env->NewStringUTF("UTF-8");
  auto bytes = static_cast<jbyteArray>(env->CallObjectMethod(from, env->GetMethodID(type, "getBytes", "(Ljava/lang/String;)[B"), utf8));
  env->DeleteLocalRef(utf8);
#else
  auto bytes = static_cast<jbyteArray>(env->CallObjectMethod(from, env->GetMethodID(type, "getBytes", "()[B")));
#endif
  if (!bytes) {
    env->ExceptionClear();
    env->DeleteLocalRef(type);
    return {};
  }
  std::string out(size_t(env->GetArrayLength(bytes)), '\0');
  env->GetByteArrayRegion(bytes, 0, jsize(out.size()), reinterpret_cast<jbyte*>(out.data()));
  env->DeleteLocalRef(bytes);
  env->DeleteLocalRef(type);
  return out;
}

// Names in games are not always UTF-8 (Shift JIS is common): every byte outside plain ASCII travels as %xx.
std::string raw(const std::string& safe) {
  auto digit = [](char c) { return c <= '9' ? c - '0' : (c | 32) - 'a' + 10; };
  std::string out;
  for (size_t i = 0; i < safe.size(); ++i) {
    if (safe[i] == '%' && i + 2 < safe.size()) out += char(digit(safe[i + 1]) << 4 | digit(safe[i + 2])), i += 2;
    else out += safe[i];
  }
  return out;
}

} // namespace

// Whatever goes wrong in here (a damaged file that asks for more memory than there is) is noted, and the app told "it did
// not work": thrown on into Java's world, it would end the app.
static void wentWrong(const char* where, const char* what) {
#ifdef __ANDROID__
  __android_log_print(ANDROID_LOG_WARN, "Soundtracks", "%s: %s", where, what);
#else
  std::fprintf(stderr, "%s: %s\n", where, what);
#endif
}
#define CAUGHT(...)                                                                   \
  catch (const std::exception& e) { wentWrong(__func__, e.what()); return __VA_ARGS__; } \
  catch (...) { wentWrong(__func__, "?"); return __VA_ARGS__; }

#define API(type, name) extern "C" JNIEXPORT type JNICALL Java_app_retrotracks_music_MusicNative_##name

API(void, setup)(JNIEnv* env, jobject, jstring cache) try { setCacheFolder(text(env, cache)); } CAUGHT()

API(void, switchKeys)(JNIEnv* env, jobject, jstring path) try {
  std::ifstream in(text(env, path), std::ios::binary);
  if (in) setSwitchKeys(std::string((std::istreambuf_iterator<char>(in)), {}));
} CAUGHT()

// Harmonix's song keys (Rock Band), from the player's own key file.
API(void, harmonixKeys)(JNIEnv* env, jobject, jstring path) try {
  std::ifstream in(text(env, path), std::ios::binary);
  if (in) setHarmonixKeys(std::string((std::istreambuf_iterator<char>(in)), {}));
} CAUGHT()

// A Switch game's update and DLC in files of their own: read with it whenever [game] is opened (an empty list forgets them).
API(void, switchCompanions)(JNIEnv* env, jobject, jstring game, jobjectArray files) try {
  std::vector<std::string> list;
  for (jsize i = 0, n = files ? env->GetArrayLength(files) : 0; i < n; ++i) {
    auto s = static_cast<jstring>(env->GetObjectArrayElement(files, i));
    list.push_back(text(env, s));
    env->DeleteLocalRef(s);
  }
  setSwitchCompanions(text(env, game), list);
} CAUGHT()

API(void, fdsBios)(JNIEnv* env, jobject, jstring path) try {
  std::ifstream in(text(env, path), std::ios::binary);
  if (in) setFdsBios(std::string((std::istreambuf_iterator<char>(in)), {}));
} CAUGHT()

API(jboolean, wiiKeyFrom)(JNIEnv* env, jobject, jstring path) try {
  std::ifstream in(text(env, path), std::ios::binary);
  const std::string bytes((std::istreambuf_iterator<char>(in)), {});
  return findWiiKey(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
} CAUGHT(false)

// 0 when it cannot be opened; `why` (one long) then says "missing", "archive", "packing", "locked" or nothing.
API(jlong, open)(JNIEnv* env, jobject, jstring path, jobjectArray why) try {
  std::string reason;
  std::shared_ptr<Container> container = openAnything(text(env, path), reason);
  if (!container) {
    env->SetObjectArrayElement(why, 0, env->NewStringUTF(reason.c_str()));
    return 0;
  }
  return reinterpret_cast<jlong>(new Album{std::move(container)});
} CAUGHT(0)

API(void, close)(JNIEnv*, jobject, jlong album) try { delete reinterpret_cast<Album*>(album); } CAUGHT()

// Stop (or the app's own watchdog) from another thread: the scan in hand gives up within a moment.
static std::atomic<bool> gCancelled{false};
API(void, cancel)(JNIEnv*, jobject, jboolean stop) try {
  gCancelled.store(stop);
  scanCancel(stop);
} CAUGHT()

// How many files the last scan on this thread left for taking too long.
API(jint, cutShort)(JNIEnv*, jobject) try { return scanCutShort(); } CAUGHT(0)
// This thread looks through games: Stop and the watch end its file reading anywhere, while a game is opened too.
API(void, scanThread)(JNIEnv*, jobject, jboolean on) try { scanThread(on); } CAUGHT()
// Several games at once: each look has a stop of its own. The one who made it frees it; the look keeps it as long as it runs.
using Stop = std::shared_ptr<std::atomic<bool>>;
API(jlong, lookNew)(JNIEnv*, jobject) try { return reinterpret_cast<jlong>(new Stop(std::make_shared<std::atomic<bool>>(false))); } CAUGHT(0)
API(void, lookBegin)(JNIEnv*, jobject, jlong look) try { scanThread(true, *reinterpret_cast<Stop*>(look)); } CAUGHT()
API(void, lookStop)(JNIEnv*, jobject, jlong look) try { (*reinterpret_cast<Stop*>(look))->store(true); } CAUGHT()
API(void, lookFree)(JNIEnv*, jobject, jlong look) try { delete reinterpret_cast<Stop*>(look); } CAUGHT()
// What the database knows of the open game: 3 its finished list, 2 where its music lies, 1 the same of another release, 0 nothing.
API(jint, known)(JNIEnv*, jobject, jlong album) try { return gameKnown(*reinterpret_cast<Album*>(album)->container); } CAUGHT(0)
// Every look running now is given up for good (a reader that did not stop when told): its reads fail from here on.
API(void, abandon)(JNIEnv*, jobject) try { scanAbandon(); } CAUGHT()
// The app is out of sight: songs are made only a little ahead.
API(void, unseen)(JNIEnv*, jobject, jboolean on) try { setUnseen(on); } CAUGHT()
API(void, bar)(JNIEnv*, jobject, jboolean on) try { setBar(on); } CAUGHT()

// One line a track, its values apart by tabs; null when it was stopped. Throws when the reader itself went wrong.
API(jobjectArray, scan)(JNIEnv* env, jobject, jlong album, jboolean ready, jobject step) try {
  const jmethodID heard = env->GetMethodID(env->GetObjectClass(step), "step", "(I)Z");
  bool stopped = false;
  const auto tracks = scanAlbum(*reinterpret_cast<Album*>(album)->container, ready, [&](int done, int total) {
    stopped = stopped || gCancelled.load() || scanStopped() || !env->CallBooleanMethod(step, heard, jint(int64_t(done) * 1000 / std::max(1, total))) || env->ExceptionCheck();
    return !stopped;
  });
  if (stopped || gCancelled.load() || scanStopped()) return nullptr;
  jobjectArray lines = env->NewObjectArray(jsize(tracks.size()), env->FindClass("java/lang/String"), nullptr);
  if (!lines) return nullptr;
  for (size_t i = 0; i < tracks.size(); ++i) {
    const std::string line = trackLine(tracks[i]);
    jstring value = env->NewStringUTF(line.c_str());
    env->SetObjectArrayElement(lines, jsize(i), value);
    env->DeleteLocalRef(value);
  }
  return lines;
} catch (const std::exception& e) {
  wentWrong(__func__, e.what());
  if (!env->ExceptionCheck()) env->ThrowNew(env->FindClass("java/lang/IllegalStateException"), e.what());
  return nullptr;
}

// What the open game is known by in the database (a number made from its list of files).
API(jstring, gamePrint)(JNIEnv* env, jobject, jlong album) try {
  return env->NewStringUTF(knownPrint(*reinterpret_cast<Album*>(album)->container).c_str());
} CAUGHT(nullptr)

// Which game it is, for lists that show a game once (see releaseLine).
API(jbyteArray, release)(JNIEnv* env, jobject, jlong album) try {
  const std::string line = releaseLine(*reinterpret_cast<Album*>(album)->container);
  jbyteArray bytes = env->NewByteArray(jsize(line.size()));
  env->SetByteArrayRegion(bytes, 0, jsize(line.size()), reinterpret_cast<const jbyte*>(line.data()));
  return bytes;
} CAUGHT(nullptr)

// What the database says now of games looked through before, by their prints and codes (see releaseOf): one line for all, UTF-8.
API(jbyteArray, releases)(JNIEnv* env, jobject, jobjectArray prints, jobjectArray codes) try {
  std::string all;
  for (jsize i = 0, n = std::min(env->GetArrayLength(prints), env->GetArrayLength(codes)); i < n; ++i) {
    auto p = static_cast<jstring>(env->GetObjectArrayElement(prints, i));
    auto c = static_cast<jstring>(env->GetObjectArrayElement(codes, i));
    all += (i ? "\n" : "") + releaseOf(text(env, p), text(env, c));
    env->DeleteLocalRef(p), env->DeleteLocalRef(c);
  }
  jbyteArray bytes = env->NewByteArray(jsize(all.size()));
  env->SetByteArrayRegion(bytes, 0, jsize(all.size()), reinterpret_cast<const jbyte*>(all.data()));
  return bytes;
} CAUGHT(nullptr)

// The finished lists of those games as numbers that change with them (0: the database has none).
API(jintArray, signs)(JNIEnv* env, jobject, jobjectArray prints) try {
  std::vector<jint> all;
  for (jsize i = 0, n = env->GetArrayLength(prints); i < n; ++i) {
    auto s = static_cast<jstring>(env->GetObjectArrayElement(prints, i));
    all.push_back(jint(answerSign(text(env, s))));
    env->DeleteLocalRef(s);
  }
  jintArray out = env->NewIntArray(jsize(all.size()));
  env->SetIntArrayRegion(out, 0, jsize(all.size()), all.data());
  return out;
} CAUGHT(nullptr)

// The finished list itself, without the game: a line a track, as scan gives them. Null: the database has none.
API(jobjectArray, answer)(JNIEnv* env, jobject, jstring print) try {
  std::vector<Track> tracks;
  if (!answerOf(text(env, print), tracks)) return nullptr;
  jobjectArray lines = env->NewObjectArray(jsize(tracks.size()), env->FindClass("java/lang/String"), nullptr);
  for (size_t i = 0; lines && i < tracks.size(); ++i) {
    jstring value = env->NewStringUTF(trackLine(tracks[i]).c_str());
    env->SetObjectArrayElement(lines, jsize(i), value);
    env->DeleteLocalRef(value);
  }
  return lines;
} CAUGHT(nullptr)

// A newer database than the one built in, from a file. False: it is none, or not newer, or for a newer reader.
API(jboolean, useDatabase)(JNIEnv* env, jobject, jstring path) try { return useDatabase(text(env, path)); } CAUGHT(false)
// The database in use: its version, games, games with music, songs, names, and what a database may need of this reader.
API(jintArray, databaseInfo)(JNIEnv* env, jobject) try {
  const DatabaseInfo d = databaseInfo();
  const jint all[6] = {d.version, d.games, d.music, d.songs, d.names, kWays};
  jintArray out = env->NewIntArray(6);
  env->SetIntArrayRegion(out, 0, 6, all);
  return out;
} CAUGHT(nullptr)

// Real names of that game's songs, a line each: seconds, the reader's name, the real one. Null: none are known.
API(jbyteArray, knownNames)(JNIEnv* env, jobject, jstring print) try {
  const std::string lines = knownNames(text(env, print));
  if (lines.empty()) return nullptr;
  jbyteArray bytes = env->NewByteArray(jsize(lines.size()));
  env->SetByteArrayRegion(bytes, 0, jsize(lines.size()), reinterpret_cast<const jbyte*>(lines.data()));
  return bytes;
} CAUGHT(nullptr)

// What the last look at this game found, as a line for the database of games' music; null when the database knew it.

API(jbyteArray, solution)(JNIEnv* env, jobject, jlong album) try {
  auto& container = *reinterpret_cast<Album*>(album)->container;
  std::lock_guard lock(container.noteLock);
  const auto found = container.notes.find("solution line");
  if (found == container.notes.end() || !found->second) return nullptr;
  const std::string& line = *static_cast<const std::string*>(found->second.get());
  jbyteArray bytes = env->NewByteArray(jsize(line.size()));
  env->SetByteArrayRegion(bytes, 0, jsize(line.size()), reinterpret_cast<const jbyte*>(line.data()));
  return bytes;
} CAUGHT(nullptr)

// More lines for that database: how many games they tell something new about. Lines that make no sense are left out.
API(jint, addSolutions)(JNIEnv* env, jobject, jbyteArray lines) try {
  std::string text(size_t(env->GetArrayLength(lines)), '\0');
  env->GetByteArrayRegion(lines, 0, jsize(text.size()), reinterpret_cast<jbyte*>(text.data()));
  return addSolutions(text);
} CAUGHT(0)

// How many games are known: in this build, and added.
API(jintArray, solutionCounts)(JNIEnv* env, jobject) try {
  int both[2] = {0, 0};
  countSolutions(both[0], both[1]);
  jintArray out = env->NewIntArray(2);
  env->SetIntArrayRegion(out, 0, 2, reinterpret_cast<const jint*>(both));
  return out;
} CAUGHT(nullptr)

// Everything that was added goes again; what this build brought stays.
API(void, forgetSolutions)(JNIEnv*, jobject) try { forgetSolutions(); } CAUGHT()

API(jlong, play)(JNIEnv* env, jobject, jlong album, jstring file, jint subsong, jboolean forever) try {
  Track track;
  track.file = raw(text(env, file));
  track.subsong = subsong;
  auto container = reinterpret_cast<Album*>(album)->container;
  auto player = std::make_unique<Player>(*container, track, forever);
  if (player->ok()) player->playAhead();
  return player->ok() ? reinterpret_cast<jlong>(new Playing{std::move(container), std::move(player)}) : 0;
} CAUGHT(0)

API(jint, rate)(JNIEnv*, jobject, jlong playing) try { return reinterpret_cast<Playing*>(playing)->player->sampleRate(); } CAUGHT(0)

// Frames (a left and a right value each) written to `out`; 0 at the end.
API(jint, render)(JNIEnv* env, jobject, jlong playing, jshortArray out, jint frames) try {
  const jint most = std::min<jint>(frames, env->GetArrayLength(out) / 2);
  std::vector<int16_t> block(size_t(std::max<jint>(0, most)) * 2);
  const int done = reinterpret_cast<Playing*>(playing)->player->render(block.data(), most);
  if (done > 0) env->SetShortArrayRegion(out, 0, done * 2, block.data());
  return done;
} CAUGHT(0)

API(void, seek)(JNIEnv*, jobject, jlong playing, jlong sample) try { reinterpret_cast<Playing*>(playing)->player->seek(sample); } CAUGHT()
API(jboolean, ready)(JNIEnv*, jobject, jlong playing, jint ms) try { return reinterpret_cast<Playing*>(playing)->player->ready(ms); } CAUGHT(true)
API(jlong, position)(JNIEnv*, jobject, jlong playing) try { return reinterpret_cast<Playing*>(playing)->player->position(); } CAUGHT(0)
API(void, stop)(JNIEnv*, jobject, jlong playing) try { delete reinterpret_cast<Playing*>(playing); } CAUGHT()

// The picture inside a music file (an MP3's cover), or null.
API(jbyteArray, cover)(JNIEnv* env, jobject, jlong album, jstring file) try {
  auto& container = *reinterpret_cast<Album*>(album)->container;
  const Entry* entry = container.find(raw(text(env, file)));
  MediaTags tags;
  if (!entry || !musicFile(entry->path) || !mediaTags(container.open(*entry), tags, true) || tags.cover.empty()) return nullptr;
  jbyteArray out = env->NewByteArray(jsize(tags.cover.size()));
  env->SetByteArrayRegion(out, 0, jsize(tags.cover.size()), reinterpret_cast<const jbyte*>(tags.cover.data()));
  return out;
} CAUGHT(nullptr)

// --- a game's music without the game (readers/keep.cpp) ---

// The songs `files` / `subs` of this game into the file `to`, small enough to stay when the game goes; `about` (UTF-8) is
// given back by keptAbout. How many of them sound the same from there; -1 stopped, -2 could not be written.
API(jint, keep)(JNIEnv* env, jobject, jlong album, jobjectArray files, jintArray subs, jdoubleArray plays, jbyteArray about, jstring to, jobject step) try {
  const jmethodID heard = env->GetMethodID(env->GetObjectClass(step), "step", "(I)Z");
  std::vector<Track> tracks(size_t(env->GetArrayLength(files)));
  std::vector<jint> numbers(tracks.size());
  std::vector<jdouble> lengths(tracks.size());
  env->GetIntArrayRegion(subs, 0, jsize(numbers.size()), numbers.data());
  env->GetDoubleArrayRegion(plays, 0, jsize(lengths.size()), lengths.data());
  if (env->ExceptionCheck()) return -2;
  for (size_t i = 0; i < tracks.size(); ++i) {
    auto name = static_cast<jstring>(env->GetObjectArrayElement(files, jsize(i)));
    tracks[i].file = raw(text(env, name)), tracks[i].subsong = numbers[i], tracks[i].play = lengths[i];
    env->DeleteLocalRef(name);
  }
  std::string note(size_t(env->GetArrayLength(about)), '\0');
  env->GetByteArrayRegion(about, 0, jsize(note.size()), reinterpret_cast<jbyte*>(note.data()));
  bool stopped = false;
  return keepMusic(reinterpret_cast<Album*>(album)->container, tracks, note, text(env, to), [&](int done, int total) {
    stopped = stopped || !env->CallBooleanMethod(step, heard, jint(int64_t(done) * 1000 / std::max(1, total))) || env->ExceptionCheck();
    return !stopped;
  });
} CAUGHT(-2)

// What was written down with such a file; null when this is none.
API(jbyteArray, keptAbout)(JNIEnv* env, jobject, jlong album) try {
  const std::string note = keptAbout(*reinterpret_cast<Album*>(album)->container);
  if (note.empty()) return nullptr;
  jbyteArray out = env->NewByteArray(jsize(note.size()));
  env->SetByteArrayRegion(out, 0, jsize(note.size()), reinterpret_cast<const jbyte*>(note.data()));
  return out;
} CAUGHT(nullptr)

// One file of the game (a song recorded as .vgm or .spc) as it is, into `to`.
API(jboolean, copyFile)(JNIEnv* env, jobject, jlong album, jstring file, jstring to) try {
  auto& container = *reinterpret_cast<Album*>(album)->container;
  const Entry* entry = container.find(raw(text(env, file)));
  const auto source = entry ? container.open(*entry) : nullptr;
  if (!source) return false;
  std::ofstream out(text(env, to), std::ios::binary);
  std::vector<char> block(size_t(1) << 18);
  for (int64_t at = 0; at < source->size() && out; at += int64_t(block.size())) {
    const size_t n = size_t(std::min<int64_t>(int64_t(block.size()), source->size() - at));
    if (!source->read(at, block.data(), n)) return false;
    out.write(block.data(), std::streamsize(n));
  }
  return bool(out);
} CAUGHT(false)

// --- MP3 files (LAME): start, then a block of sound at a time, then end; each gives the bytes to write ---

namespace {
jbyteArray bytesOf(JNIEnv* env, const unsigned char* data, int size) {
  jbyteArray out = env->NewByteArray(std::max(0, size));
  if (size > 0) env->SetByteArrayRegion(out, 0, size, reinterpret_cast<const jbyte*>(data));
  return out;
}
}  // namespace

API(jlong, mp3Start)(JNIEnv*, jobject, jint rate) try {
  lame_t lame = lame_init();
  if (!lame) return 0;
  lame_set_in_samplerate(lame, rate);
  lame_set_num_channels(lame, 2);
  lame_set_VBR(lame, vbr_mtrh);
  lame_set_VBR_quality(lame, 0);  // the best of the variable rates (about 245 kbit/s)
  lame_set_quality(lame, 2);
  lame_set_bWriteVbrTag(lame, 1);
  lame_set_write_id3tag_automatic(lame, 0);  // the app writes its own, with the cover
  if (lame_init_params(lame) < 0) {
    lame_close(lame);
    return 0;
  }
  return reinterpret_cast<jlong>(lame);
} CAUGHT(0)

API(jbyteArray, mp3Add)(JNIEnv* env, jobject, jlong mp3, jshortArray sound, jint frames) try {
  frames = std::clamp<jint>(frames, 0, env->GetArrayLength(sound) / 2);
  std::vector<jshort> in(size_t(std::max<jint>(0, frames)) * 2);
  env->GetShortArrayRegion(sound, 0, jsize(in.size()), in.data());
  std::vector<unsigned char> out(size_t(frames) * 5 / 4 + 7200 + size_t(frames));
  return bytesOf(env, out.data(), lame_encode_buffer_interleaved(reinterpret_cast<lame_t>(mp3), in.data(), frames, out.data(), int(out.size())));
} CAUGHT(nullptr)

// The last bytes; `info` (4096 long) gets the frame to put over the first one, which holds the length. Its size is returned in `infoSize`.
API(jbyteArray, mp3End)(JNIEnv* env, jobject, jlong mp3, jbyteArray info, jintArray infoSize) try {
  auto lame = reinterpret_cast<lame_t>(mp3);
  std::vector<unsigned char> out(16384);
  const int last = lame_encode_flush(lame, out.data(), int(out.size()));
  jbyteArray bytes = bytesOf(env, out.data(), last);
  std::vector<unsigned char> head(size_t(env->GetArrayLength(info)));
  const jint size = jint(lame_get_lametag_frame(lame, head.data(), head.size()));
  if (size > 0 && size <= jint(head.size())) env->SetByteArrayRegion(info, 0, size, reinterpret_cast<const jbyte*>(head.data()));
  const jint fits = size <= jint(head.size()) ? size : 0;
  env->SetIntArrayRegion(infoSize, 0, 1, &fits);
  lame_close(lame);
  return bytes;
} CAUGHT(nullptr)
