// yabgu_core.h
// https://github.com/kyzenia
//
// The Yabgu v3.0 engine: everything except the window. It never prints and
// never exits, so any user interface (the desktop window, the Android app,
// the tests) can use it.

#ifndef YABGU_CORE_H
#define YABGU_CORE_H

#include <stdio.h>

#define YABGU_VERSION "3.0.2"   // app version only; the file format stays v3.0 (see YABGU_KDF_SALT)
#define YABGU_SUFFIX ".yabgu"
#define YABGU_MAX_SEED_DIGITS 4000
#define YABGU_MAX_KEY_PARTS 256
#define YABGU_MAX_PART_DIGITS 18

typedef enum {
    YABGU_OK = 0,
    YABGU_BAD_SEED,        // not a whole number: optional + or -, then 1 to 4000 digits
    YABGU_BAD_KEY,         // not 1 to 256 numbers of 1 to 18 digits, separated by single dots
    YABGU_NOT_YABGU,       // decrypting: the file's name doesn't end with ".yabgu"
    YABGU_NO_INPUT,        // couldn't open the file (error says why)
    YABGU_NOT_A_FILE,      // it's a folder, a device or a link, not a file
    YABGU_OUTPUT_EXISTS,   // the new file's name is taken (nothing was changed)
    YABGU_NO_OUTPUT,       // couldn't create the new file (error says why)
    YABGU_READ_FAILED,     // reading the file failed halfway (error says why)
    YABGU_WRITE_FAILED,    // writing the new file failed halfway, e.g. a full disk
    YABGU_NO_MEMORY,       // out of memory (Argon2id alone needs 256 MB)
    YABGU_KDF_FAILED,      // Argon2id failed
    YABGU_CANCELLED        // the progress function asked to stop
} YabguResult;

typedef enum {
    YABGU_STRETCHING,      // Argon2id: about half a second, no fraction (always 0)
    YABGU_MIXING           // fraction goes from 0 to 1
} YabguStage;

// Called now and then from the thread that called the engine (about every
// megabyte). Return nonzero to stop: the engine then returns YABGU_CANCELLED
// soon after. May be NULL.
typedef int (*YabguProgress)(void *user, YabguStage stage, double fraction);

// Check a seed or key with the same rules the engine uses, so a user
// interface can point at a typo before the slow part. Spaces, tabs and
// newlines around them are ignored.
YabguResult yabgu_check_seed(const char *seed);
YabguResult yabgu_check_key(const char *key);

// The name of the new file: encrypting adds ".yabgu"; decrypting needs a name
// that ends with ".yabgu" (and is more than that) and takes it off.
// On YABGU_OK, *out is a new string; give it back with free().
YabguResult yabgu_output_name(const char *path, int decrypt, char **out);

// Encrypts (decrypt = 0) or decrypts (decrypt = 1) the file at inPath into a
// new file at outPath, in the same way as the command-line Yabgu did:
//   - outPath must not exist yet, not even as a link (YABGU_OUTPUT_EXISTS);
//     on Linux and macOS it's created readable only by you;
//   - the new file is saved to the disk (fsync) before the original is
//     deleted, so a crash or power cut can't lose both;
//   - if anything fails or is cancelled, the new file is deleted again and
//     the original is left as it was.
// Paths are UTF-8 (on Windows too). *error gets the system's error number
// (errno) for NO_INPUT, NO_OUTPUT, READ_FAILED and WRITE_FAILED, else 0.
// On YABGU_OK, *deleteError is 0 if the original was deleted, or the error
// number if it couldn't be (then the user has to delete it). Either pointer
// may be NULL.
// None of the results depend on whether the seed or key is right: a wrong
// one gives garbage, and encrypting that garbage with the same wrong seed and
// key gives the encrypted file back.
// Takes about half a second and 256 MB for Argon2id, then 8 MB per core (at
// most 64 MB) however big the file is. Safe to run on a worker thread; it
// starts helper threads of its own, one per core.
YabguResult yabgu_crypt_file(const char *inPath, const char *outPath, const char *seed, const char *key,
                             int decrypt, YabguProgress progress, void *user, int *error, int *deleteError);

// The same, on files the caller opened (the Android app, where files come
// from the system's file picker). in must be readable and seekable, out empty,
// readable, writable and seekable. Both stay open; out is flushed and synced
// on success. On failure, out holds garbage and the caller deletes it.
YabguResult yabgu_crypt_stream(FILE *in, FILE *out, const char *seed, const char *key, int decrypt,
                               YabguProgress progress, void *user, int *error);

// Overwrites memory in a way the compiler can't optimize away.
void yabgu_wipe(void *p, size_t n);

#endif
