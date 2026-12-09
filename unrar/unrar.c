/* Copyright 2015 the unarr project authors (see AUTHORS file).
   License: LGPLv3 */

/* Alternative RAR backend based on the system libunrar library (the classic
 * RAR DLL API described by dll.hpp). It is used instead of the built-in rar/
 * code when the USE_SYSTEM_UNRAR CMake option is enabled. */

#include "unrar.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The library only works on files, so this backend copies the (arbitrary)
 * unarr stream into a temporary file and hands that to libunrar. */
static int unrar_make_tempfile(struct ar_archive_unrar_s *rar)
{
    char path[4096];
    FILE *file;

    rar->tempfile = NULL;
    rar->tempfile_fd = NULL;
#ifdef _WIN32
    rar->tempfilew = NULL;
#endif

#ifdef _WIN32
    wchar_t dir[MAX_PATH];
    wchar_t wide[MAX_PATH];
    if (GetTempPathW(MAX_PATH, dir) == 0)
        return ERAR_ECREATE;
    if (GetTempFileNameW(dir, L"unr", 0, wide) == 0)
        return ERAR_ECREATE;
    if (WideCharToMultiByte(CP_UTF8, 0, wide, -1, path, sizeof(path), NULL, NULL) <= 0) {
        _wremove(wide);
        return ERAR_ECREATE;
    }
    file = _wfopen(wide, L"w+b");
    if (!file) {
        _wremove(wide);
        return ERAR_ECREATE;
    }
    rar->tempfilew = _wcsdup(wide);
#else
    {
        const char *tmpdir = getenv("TMPDIR");
        static unsigned int nonce;
        unsigned int attempt;
        if (!tmpdir || !*tmpdir)
            tmpdir = "/tmp";
        file = NULL;
        for (attempt = 0; attempt < 8 && !file; attempt++) {
            if ((size_t)snprintf(path, sizeof(path), "%s/unarr-%lx-%lx-%u.tmp",
                                 tmpdir, (unsigned long)(uintptr_t)&nonce,
                                 (unsigned long)time(NULL), ++nonce) >= sizeof(path))
                return ERAR_ECREATE;
            /* the "x" flag requests exclusive creation; retry on EEXIST */
            file = fopen(path, "wbx");
            if (!file && errno != EEXIST)
                break; /* real error, or "x" not supported */
        }
        if (!file)
            file = fopen(path, "w+b"); /* fall back to plain creation */
        if (!file)
            return ERAR_ECREATE;
    }
#endif

    {
        size_t path_len = strlen(path);
        rar->tempfile = malloc(path_len + 1);
        if (rar->tempfile)
            memcpy(rar->tempfile, path, path_len + 1);
    }
    if (!rar->tempfile
#ifdef _WIN32
        || !rar->tempfilew
#endif
    ) {
        fclose(file);
#ifdef _WIN32
        _wremove(wide);
        free(rar->tempfilew);
        rar->tempfilew = NULL;
#else
        remove(path);
#endif
        free(rar->tempfile);
        rar->tempfile = NULL;
        return ERAR_NO_MEMORY;
    }
    rar->tempfile_fd = file;
    return ERAR_SUCCESS;
}

static void unrar_free_tempfile(struct ar_archive_unrar_s *rar)
{
    if (rar->tempfile_fd) {
        fclose(rar->tempfile_fd);
        rar->tempfile_fd = NULL;
    }
#ifdef _WIN32
    if (rar->tempfilew)
        _wremove(rar->tempfilew);
#else
    if (rar->tempfile)
        remove(rar->tempfile);
#endif
    free(rar->tempfile);
    rar->tempfile = NULL;
#ifdef _WIN32
    free(rar->tempfilew);
    rar->tempfilew = NULL;
#endif
}

static bool unrar_data_grow(struct ar_archive_unrar_s *rar, size_t needed)
{
    size_t capacity;
    unsigned char *buffer;
    if (needed <= rar->data_capacity)
        return true;
    capacity = rar->data_capacity ? rar->data_capacity : (size_t)64 * 1024;
    while (capacity < needed) {
        if (capacity > SIZE_MAX / 2) {
            capacity = needed;
            break;
        }
        capacity *= 2;
    }
    buffer = realloc(rar->data, capacity);
    if (!buffer)
        return false;
    rar->data = buffer;
    rar->data_capacity = capacity;
    return true;
}

static int CALLBACK unrar_callback(unsigned int msg, LPARAM user_data, LPARAM p1, LPARAM p2)
{
    struct ar_archive_unrar_s *rar = (struct ar_archive_unrar_s *)(intptr_t)user_data;

    switch (msg) {
    case UCM_PROCESSDATA: {
        size_t count = (size_t)p2;
        const unsigned char *data = (const unsigned char *)(intptr_t)p1;
        if (!unrar_data_grow(rar, rar->data_size + count))
            return -1;
        memcpy(rar->data + rar->data_size, data, count);
        rar->data_size += count;
        return 0;
    }
    case UCM_CHANGEVOLUME:
    case UCM_CHANGEVOLUMEW:
    case UCM_NEEDPASSWORD:
    case UCM_NEEDPASSWORDW:
        /* no password/volume support: abort cleanly */
        return -1;
    default:
        return 0;
    }
}

static HANDLE unrar_open_lib(struct ar_archive_unrar_s *rar)
{
    struct RAROpenArchiveDataEx data;
    HANDLE handle;

    memset(&data, 0, sizeof(data));
    data.ArcName = rar->tempfile;
    data.OpenMode = RAR_OM_EXTRACT;
    data.Callback = unrar_callback;
    data.UserData = (LPARAM)(intptr_t)rar;
    handle = RAROpenArchiveEx(&data);
    if (!handle)
        warn("libunrar failed to open archive (result %u)", data.OpenResult);
    return handle;
}

static bool unrar_reopen(struct ar_archive_unrar_s *rar)
{
    if (rar->unrar) {
        RARCloseArchive(rar->unrar);
        rar->unrar = NULL;
    }
    rar->index = 0;
    rar->header_read = false;
    rar->data_ready = false;
    rar->data_size = 0;
    rar->data_offset = 0;
    rar->unrar = unrar_open_lib(rar);
    return rar->unrar != NULL;
}

/* libunrar cannot report real byte offsets, so entry offsets are the (1-based)
 * entry index instead; offset 0 requests a restart from the first entry. */
#define UNRAR_FIRST_ENTRY_OFFSET 0

static bool unrar_parse_entry(ar_archive *ar, off64_t offset)
{
    struct ar_archive_unrar_s *rar = (struct ar_archive_unrar_s *)ar;
    struct RARHeaderDataEx header;
    uint64_t target;
    int status;

    ar->at_eof = false;

    if (offset == ar->entry_offset_next && rar->index > 0) {
        /* Sequential read: a pending, unprocessed entry must be skipped first
         * so the library keeps its (solid) state. */
        if (rar->header_read && !rar->data_ready) {
            status = RARProcessFile(rar->unrar, RAR_SKIP, NULL, NULL);
            rar->data_ready = true;
            if (status != ERAR_SUCCESS) {
                warn("libunrar failed to skip entry %" PRIu64 " (%d)", rar->index, status);
                return false;
            }
        }
        target = rar->index + 1;
    }
    else {
        /* Random access (or first read): restart the library and skip ahead to
         * the requested entry. */
        target = offset > UNRAR_FIRST_ENTRY_OFFSET ? (uint64_t)offset : 1;
        if (!unrar_reopen(rar))
            return false;
        while (rar->index + 1 < target) {
            memset(&header, 0, sizeof(header));
            status = RARReadHeaderEx(rar->unrar, &header);
            if (status == ERAR_SUCCESS) {
                status = RARProcessFile(rar->unrar, RAR_SKIP, NULL, NULL);
                rar->index++;
            }
            if (status != ERAR_SUCCESS) {
                if (status == ERAR_END_ARCHIVE)
                    ar->at_eof = true;
                else
                    warn("libunrar failed to skip to entry %" PRIu64 " (%d)", target, status);
                return false;
            }
        }
    }

    memset(&header, 0, sizeof(header));
    status = RARReadHeaderEx(rar->unrar, &header);
    if (status != ERAR_SUCCESS) {
        if (status == ERAR_END_ARCHIVE)
            ar->at_eof = true;
        else
            warn("libunrar failed to read entry %" PRIu64 " (%d)", target, status);
        return false;
    }

    rar->index = target;
    rar->header_read = true;
    rar->data_ready = false;

    free(rar->entry.name);
    rar->entry.name = NULL;
    free(rar->entry.rawname);
    rar->entry.rawname = NULL;
    free(rar->data);
    rar->data = NULL;
    rar->data_size = 0;
    rar->data_capacity = 0;
    rar->data_offset = 0;

    if (header.FileName[0]) {
        char *name = ar_conv_dos_to_utf8(header.FileName);
        if (name) {
            /* normalize path separators */
            char *p = name;
            while ((p = strchr(p, '\\')) != NULL)
                *p++ = '/';
        }
        rar->entry.name = name;
        size_t rawname_len = strlen(header.FileName);
        rar->entry.rawname = malloc(rawname_len + 1);
        if (rar->entry.rawname)
            memcpy(rar->entry.rawname, header.FileName, rawname_len + 1);
    }

    rar->entry.size = (uint64_t)header.UnpSizeHigh << 32 | header.UnpSize;
    if (rar->entry.size > (uint64_t)SIZE_MAX)
        rar->entry.size = SIZE_MAX;

    ar->entry_size_uncompressed = (size_t)rar->entry.size;
    ar->entry_filetime = (time64_t)((uint64_t)header.MtimeHigh << 32 | header.MtimeLow);
    ar->entry_offset = (off64_t)rar->index;
    ar->entry_offset_next = (off64_t)(rar->index + 1);

    return true;
}

static const char *unrar_get_name(ar_archive *ar, bool raw)
{
    struct ar_archive_unrar_s *rar = (struct ar_archive_unrar_s *)ar;
    return raw ? rar->entry.rawname : rar->entry.name;
}

static bool unrar_entry_uncompress(ar_archive *ar, void *buffer, size_t count)
{
    struct ar_archive_unrar_s *rar = (struct ar_archive_unrar_s *)ar;
    int status;

    if (!rar->header_read)
        return false;
    if (count > rar->entry.size - rar->data_offset) {
        warn("Requesting too much data (%" PRIuPTR " < %" PRIuPTR ")", ar->entry_size_uncompressed - rar->data_offset, count);
        return false;
    }

    if (!rar->data_ready) {
        status = RARProcessFile(rar->unrar, RAR_TEST, NULL, NULL);
        rar->data_ready = true;
        if (status != ERAR_SUCCESS) {
            warn("libunrar failed to extract \"%s\" (%d)", rar->entry.name ? rar->entry.name : "", status);
            return false;
        }
    }

    if (count > rar->data_size - rar->data_offset)
        return false;
    memcpy(buffer, rar->data + rar->data_offset, count);
    rar->data_offset += count;
    return true;
}

static void unrar_close(ar_archive *ar)
{
    struct ar_archive_unrar_s *rar = (struct ar_archive_unrar_s *)ar;
    if (rar->unrar)
        RARCloseArchive(rar->unrar);
    unrar_free_tempfile(rar);
    free(rar->entry.name);
    free(rar->entry.rawname);
    free(rar->data);
}

ar_archive *ar_open_rar_archive(ar_stream *stream)
{
    struct ar_archive_unrar_s *rar;
    FILE *file;
    int status;

    rar = (struct ar_archive_unrar_s *)ar_open_archive(stream, sizeof(struct ar_archive_unrar_s),
                                                       unrar_close, unrar_parse_entry, unrar_get_name,
                                                       unrar_entry_uncompress, NULL, UNRAR_FIRST_ENTRY_OFFSET);
    if (!rar)
        return NULL;

    status = unrar_make_tempfile(rar);
    if (status != ERAR_SUCCESS) {
        if (status != ERAR_NO_MEMORY)
            warn("Couldn't create temporary file for libunrar");
        ar_close_archive((ar_archive *)rar);
        return NULL;
    }

    /* copy the stream into the temporary file */
    if (!ar_seek(stream, 0, SEEK_SET)) {
        ar_close_archive((ar_archive *)rar);
        return NULL;
    }
    file = rar->tempfile_fd;
    for (;;) {
        unsigned char buffer[16 * 1024];
        size_t count = ar_read(stream, buffer, sizeof(buffer));
        if (count == 0)
            break;
        if (fwrite(buffer, 1, count, file) != count)
            break;
    }
    if (fflush(file) != 0 || ferror(file)) {
        ar_close_archive((ar_archive *)rar);
        return NULL;
    }
    fclose(file);
    rar->tempfile_fd = NULL;

    rar->unrar = unrar_open_lib(rar);
    if (!rar->unrar) {
        ar_close_archive((ar_archive *)rar);
        return NULL;
    }

    return (ar_archive *)rar;
}
