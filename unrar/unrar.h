/* Copyright 2015 the unarr project authors (see AUTHORS file).
   License: LGPLv3 */

#ifndef unrar_unrar_h
#define unrar_unrar_h

#include "../common/unarr-imp.h"

/* The classic libunrar DLL API header is provided by the system's libunrar
 * installation (no header is copied into this project); CMake adds the
 * directory containing <unrar/dll.hpp> to the include path. On Windows the
 * types it relies on (HANDLE, LPARAM, UINT, CALLBACK, ...) come from
 * <windows.h>, which must therefore be included first.
 */
#ifdef _WIN32
#include <windows.h>
#endif
#include <unrar/dll.hpp>

struct ar_archive_unrar_s {
    ar_archive super;

    HANDLE unrar;

    /* path/name of the temporary file the stream is copied into */
    char *tempfile;
    FILE *tempfile_fd; /* open handle of the temporary file while writing it */
#ifdef _WIN32
    wchar_t *tempfilew;
#endif

    /* current entry index (1-based, 0 before the first entry) */
    uint64_t index;
    bool header_read;
    bool data_ready;

    struct {
        char *name;    /* UTF-8 name */
        char *rawname; /* raw name as reported by the library */
        uint64_t size;
    } entry;

    /* buffer capturing the extracted data of the current entry */
    unsigned char *data;
    size_t data_size;
    size_t data_capacity;
    size_t data_offset;
};

#endif
