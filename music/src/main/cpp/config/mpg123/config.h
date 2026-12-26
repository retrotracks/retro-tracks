// How libmpg123 (third_party/soundtrack/mpg123, LGPL 2.1) is built here: the plain C decoder, fed from memory, floats
// out. vgmstream uses it for the MPEG sound inside game files (Electronic Arts' EALayer3, FSB banks, Ubisoft …).
#pragma once
#define HAVE_INTTYPES_H 1
#define HAVE_STDINT_H 1
#define HAVE_SIGNAL_H 1
#define HAVE_DIRENT_H 1
#define HAVE_STRINGS_H 1
#define HAVE_STRERROR 1
#define HAVE_SYS_STAT_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_ATOLL 1
#define HAVE_LOCALE_H 1
#ifdef _WIN32
#define HAVE_WINDOWS_H 1
#else
#define HAVE_UNISTD_H 1
#endif
#define IEEE_FLOAT 1
#define INDEX_SIZE 1000
#define FRAME_INDEX 1
#define NO_ERRORMSG 1
#define NO_WARNING 1
#define NO_ICY 1
#define NO_ID3V2 1
#define NO_NTOM 1
#define NO_8BIT 1
#define NO_DOWNSAMPLE 1
#define NO_EQUALIZER 1
#define USE_NEW_HUFFTABLE 1
#define PACKAGE_NAME "mpg123"
#define PACKAGE_VERSION "1"
#define SIZEOF_OFF_T (__SIZEOF_POINTER__ + 0)
