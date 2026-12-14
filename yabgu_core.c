// yabgu_core.c
// https://github.com/kyzenia
//
// The Yabgu v3.0 engine (see yabgu_core.h). The window is in yabgu_gui.c,
// the Android app in android/.
// NEW FORMAT: files encrypted by Yabgu v2.0 or earlier can't be decrypted by
// this version, and vice versa.
//
// How it works:
//   - The key is a list of numbers separated by dots, like 987.1.242.43.67.
//     Each number is a table: table #987 is a shuffle of the 256 byte values,
//     made from the seed and 987. "2026" is one number (table 2026 for every
//     byte); "2.0.2.6" is four. The key repeats along the whole file.
//   - The seed is a whole number of any length. Every digit counts, leading
//     zeros too, and so does a minus sign. Argon2id stretches the seed and
//     key into a 256-bit state (about half a second and 256 MB, so guessing
//     is slow), splitmix64 mixes that into separate streams, and
//     xoshiro256** shuffles the key tables and 100 second tables.
//   - Every byte goes through two tables, composed as in Yagbu's
//     encrypt_table_gen: first the table of its key number, then one of 100
//     second tables, picked by dice rolls that xoshiro256** draws from the
//     seed and key.
//   - Two-way diffusion, as in Bilge: each round shuffles, chains additions
//     across the bytes both ways, shuffles again, then does the mirror-image
//     subtraction passes. Each pass adds a shuffled version of the neighbour,
//     not the neighbour itself. Every byte gets 15 rounds.
//   - Inside-out layout, so the whole file is tied together but all CPU
//     cores can work at once, and memory use stays small however big the
//     file is. The first 64 bytes are the "head"; the rest is mixed in 4 KB
//     blocks. Encrypting:
//       1. a fingerprint (keyed BLAKE2b) of everything after the head steers
//          15 rounds on the head;
//       2. the mixed head steers 2 "light" rounds on every block;
//       3. a fingerprint of those blocks steers 15 more rounds on the head;
//       4. 13 "heavy" rounds on every block and on the head, steered only by
//          the seed, the key and the block's number.
//     Decrypting undoes this backwards. Changing one byte of the file changes
//     the whole encrypted file, and changing one encrypted byte changes the
//     whole decrypted file. To read even one block, the heavy rounds of every
//     block have to be undone first (Rivest's "all-or-nothing" idea), so
//     checking a guess of the seed and key costs a full decryption of the
//     file, on top of Argon2id. The fingerprints are never stored.
//   - On purpose, no check for a wrong seed or key: decrypting with a wrong one
//     gives garbage, and encrypting that garbage with the same wrong seed and
//     key gives the encrypted file back.
//   - The new file is created fresh (never written through an existing file
//     or link) and saved to the disk before the original is deleted, so a
//     crash or power cut can't lose both. The seed, key and everything made
//     from them are wiped from memory when the engine is done.

#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L    // for fseeko(), ftello(), open(), fdopen() and fsync()
#endif
#define _FILE_OFFSET_BITS 64       // files over 2 GB on 32-bit systems too
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE           // macOS: also show its extras, like the number of cores
#endif

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <sys/stat.h>

#include "yabgu_core.h"
#include "argon2.h"
#include "blake2/blake2.h"   // BLAKE2b, for the fingerprints (comes with Argon2)

#ifdef _WIN32
#include <windows.h>
#include <io.h>

// Windows file names are UTF-16; the engine takes UTF-8.
static wchar_t *toWide(const char *s) {
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t *w = malloc(n * sizeof(wchar_t));
    if (w && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, w, n) <= 0) {
        free(w);
        return NULL;
    }
    return w;
}

// Opens the file to encrypt or decrypt, but not through a symbolic link or
// junction: deleting the "original" afterwards would only delete the link
// and leave the file it points to as it was. (Other reparse points, like
// OneDrive's online-only files, are real files and open as usual.)
static FILE *openInput(const char *name, int *isLink) {
    *isLink = 0;
    wchar_t *w = toWide(name);
    if (!w) { errno = EINVAL; return NULL; }
    WIN32_FIND_DATAW data;
    HANDLE h = FindFirstFileW(w, &data);
    if (h != INVALID_HANDLE_VALUE) {
        FindClose(h);
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
            (data.dwReserved0 == IO_REPARSE_TAG_SYMLINK || data.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT)) {
            free(w);
            *isLink = 1;
            return NULL;
        }
    }
    FILE *f = _wfopen(w, L"rb");
    free(w);
    return f;
}

// Windows can't sync a folder by itself; NTFS keeps the new name in its journal.
#define syncFolderOf(path) ((void)(path))

static int removeFile(const char *name) {
    wchar_t *w = toWide(name);
    if (!w) { errno = EINVAL; return -1; }
    int r = _wremove(w);
    free(w);
    return r;
}

// Creates a file that must not exist yet (not even as a link), for reading
// and writing. See yabgu_crypt_file().
static FILE *createNewFile(const char *name) {
    wchar_t *w = toWide(name);
    if (!w) { errno = EINVAL; return NULL; }
    int fd = _wopen(w, _O_RDWR | _O_CREAT | _O_EXCL | _O_BINARY, _S_IREAD | _S_IWRITE);
    free(w);
    if (fd < 0) return NULL;
    FILE *f = _fdopen(fd, "w+b");
    if (!f) _close(fd);
    return f;
}

static int isRegularFile(FILE *f) {
    struct _stati64 st;
    return _fstati64(_fileno(f), &st) == 0 && (st.st_mode & _S_IFMT) == _S_IFREG;
}

#define syncFile(f) _commit(_fileno(f))
#define seekFile(f, pos, whence) _fseeki64((f), (pos), (whence))
#define tellFile(f) _ftelli64(f)
#else
#include <unistd.h>
#include <pthread.h>

#define removeFile remove

// Opens the file to encrypt or decrypt, but not through a symbolic link:
// deleting the "original" afterwards would only delete the link and leave
// the file it points to as it was.
static FILE *openInput(const char *name, int *isLink) {
    *isLink = 0;
    int fd = open(name, O_RDONLY | O_NOFOLLOW);
    if (fd < 0) {
        if (errno == ELOOP) *isLink = 1;
        return NULL;
    }
    FILE *f = fdopen(fd, "rb");
    if (!f) close(fd);
    return f;
}

// Saves the new file's name in its folder to the disk, so that after a
// crash or power cut the new file is there before the original is gone.
// (Some file systems can't do this; then there's nothing more to do.)
static void syncFolderOf(const char *path) {
    const char *slash = strrchr(path, '/');
    char *dir = NULL;
    if (!slash) dir = strdup(".");
    else if (slash == path) dir = strdup("/");
    else {
        dir = malloc((size_t)(slash - path) + 1);
        if (dir) {
            memcpy(dir, path, (size_t)(slash - path));
            dir[slash - path] = 0;
        }
    }
    if (!dir) return;
    int fd = open(dir, O_RDONLY);
    free(dir);
    if (fd < 0) return;
    fsync(fd);
    close(fd);
}

// Creates a file that must not exist yet (not even as a link), readable only
// by you, for reading and writing. See yabgu_crypt_file().
static FILE *createNewFile(const char *name) {
    int fd = open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd < 0) return NULL;
    FILE *f = fdopen(fd, "w+b");
    if (!f) close(fd);
    return f;
}

static int isRegularFile(FILE *f) {
    struct stat st;
    return fstat(fileno(f), &st) == 0 && S_ISREG(st.st_mode);
}

#ifdef __APPLE__
// On macOS, fsync() only hands the data to the drive, which may still hold it
// in its own cache when the power goes. F_FULLFSYNC makes the drive write it
// out; where a disk can't do that (some network or USB drives), fsync() is
// the best there is.
static int syncFile(FILE *f) {
    int fd = fileno(f);
    return fcntl(fd, F_FULLFSYNC) == 0 ? 0 : fsync(fd);
}
#else
#define syncFile(f) fsync(fileno(f))
#endif
#define seekFile(f, pos, whence) fseeko((f), (off_t)(pos), (whence))
#define tellFile(f) ((long long)ftello(f))
#endif

#ifndef BLOCK_SIZE                   // (overridable with -D, for test builds)
#define BLOCK_SIZE 4096              // after the head, the file is mixed in blocks of this size
#endif
#ifndef SEGMENT_BLOCKS
#define SEGMENT_BLOCKS 256           // fingerprints are taken per segment of 256 blocks (1 MB)
#endif
#ifndef BATCH_PER_CORE
#define BATCH_PER_CORE 8             // segments per core read at a time (8 MB per core,
#endif
#define MAX_BATCH 64                 // but at most 64 MB in all)
#ifndef MAX_THREADS
#define MAX_THREADS 64               // at most this many cores work at once
#endif
#ifndef YABGU_KDF_MEMORY_KIB                 // (overridable with -D, for quick test builds)
#define YABGU_KDF_MEMORY_KIB (256 * 1024)   // 256 MB per run    } about half a second;
#endif                                      //                   } more memory beats more passes
#ifndef YABGU_KDF_PASSES
#define YABGU_KDF_PASSES 2                  // passes over it
#endif
#define YABGU_KDF_SALT "Yabgu v3.0 KDF"     // fixed on purpose, see stretch()
#define MAX_SEED_DIGITS YABGU_MAX_SEED_DIGITS
#define MAX_KEY_PARTS YABGU_MAX_KEY_PARTS     // numbers in a key; each one is a table
#define MAX_PART_DIGITS YABGU_MAX_PART_DIGITS // so each number fits in 64 bits
#define SECOND_TABLES 100      // second tables the dice pick from
#define HEAD 64                // the first 64 bytes, which tie all the blocks together
#define LIGHT_ROUNDS 2         // per block, steered by the mixed head (so by the whole file)
#define HEAVY_ROUNDS 13        // per block, steered only by the seed, the key and the block's number
#define ROUNDS (LIGHT_ROUNDS + HEAVY_ROUNDS)   // 15 per byte, Cey's pick; see "the cipher"

typedef struct SeedText {
    int negative;
    char digits[MAX_SEED_DIGITS + 1];   // exactly as typed, leading zeros included
} SeedText;

typedef struct Seed {
    uint64_t lane[4];       // 256 bits made from the seed and key by Argon2id
} Seed;

typedef struct Key {
    uint64_t parts[MAX_KEY_PARTS];   // the numbers, in order
    size_t len;
} Key;

typedef struct Tables {
    unsigned char key[MAX_KEY_PARTS][256];      // one per key number, in key order
    unsigned char second[SECOND_TABLES][256];   // byte -> byte
    unsigned char chain[4][256];                // one per diffusion pass, never inverted
} Tables;

// Overwrites secrets in memory. A plain memset() right before free() may be
// removed by the compiler, so this writes through a volatile pointer, which
// it has to keep.
void yabgu_wipe(void *p, size_t n) {
    volatile unsigned char *v = p;
    while (n--) *v++ = 0;
}

#define wipe yabgu_wipe

/* ---------- seed and key ---------- */

static int isTrimSpace(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

// Finds the text between surrounding spaces: sets *start and returns the length.
static size_t trimmed(const char *s, const char **start) {
    while (isTrimSpace(*s)) s++;
    size_t len = strlen(s);
    while (len > 0 && isTrimSpace(s[len - 1])) len--;
    *start = s;
    return len;
}

// A whole number of any length (up to MAX_SEED_DIGITS digits), with an
// optional + or - in front. Every digit counts, leading zeros too ("0007"
// and "7" are different seeds), and so does the sign (-5 and 5 differ; "+5"
// is the same as "5").
static YabguResult parseSeed(const char *text, SeedText *seed) {
    if (!text) return YABGU_BAD_SEED;
    const char *s;
    size_t len = trimmed(text, &s), i = 0;
    int negative = 0;
    if (i < len && (s[i] == '-' || s[i] == '+')) negative = (s[i++] == '-');
    size_t start = i;
    while (i < len && s[i] >= '0' && s[i] <= '9') i++;
    size_t digits = i - start;
    if (digits == 0 || i != len || digits > MAX_SEED_DIGITS) return YABGU_BAD_SEED;
    seed->negative = negative;
    memcpy(seed->digits, s + start, digits);
    seed->digits[digits] = '\0';
    return YABGU_OK;
}

// Numbers separated by dots: "987.1.242.43.67". No empty parts, at most
// MAX_KEY_PARTS numbers of up to MAX_PART_DIGITS digits each.
// Each part is a number, so "07" and "7" are the same table.
static YabguResult parseKey(const char *text, Key *key) {
    key->len = 0;
    if (!text) return YABGU_BAD_KEY;
    const char *s;
    size_t len = trimmed(text, &s), i = 0;
    if (len == 0) return YABGU_BAD_KEY;
    while (1) {
        uint64_t value = 0;
        int digits = 0;
        while (i < len && s[i] >= '0' && s[i] <= '9' && digits < MAX_PART_DIGITS) {
            value = value * 10 + (uint64_t)(s[i] - '0');
            digits++;
            i++;
        }
        if (digits == 0 || key->len == MAX_KEY_PARTS) return YABGU_BAD_KEY;
        key->parts[key->len++] = value;
        if (i == len) return YABGU_OK;
        if (s[i] != '.') return YABGU_BAD_KEY;   // a letter, or a 19th digit
        i++;
    }
}

YabguResult yabgu_check_seed(const char *seed) {
    SeedText t;
    YabguResult r = parseSeed(seed, &t);
    wipe(&t, sizeof(t));
    return r;
}

YabguResult yabgu_check_key(const char *key) {
    Key k;
    YabguResult r = parseKey(key, &k);
    wipe(&k, sizeof(k));
    return r;
}

YabguResult yabgu_output_name(const char *path, int decrypt, char **out) {
    size_t len = strlen(path), sfx = strlen(YABGU_SUFFIX);
    *out = NULL;
    if (decrypt && (len <= sfx || strcmp(path + len - sfx, YABGU_SUFFIX) != 0)) return YABGU_NOT_YABGU;
    size_t outLen = decrypt ? len - sfx : len + sfx;
    char *name = malloc(outLen + 1);
    if (!name) return YABGU_NO_MEMORY;
    memcpy(name, path, decrypt ? outLen : len);
    if (!decrypt) memcpy(name + len, YABGU_SUFFIX, sfx);
    name[outLen] = '\0';
    *out = name;
    return YABGU_OK;
}

/* ---------- random numbers ---------- */

// splitmix64, as in Yabgu v2.0. Now it mixes the seed and key into the
// starting state of xoshiro256**.
static uint64_t splitmix64(uint64_t *state) {
    uint64_t z = (*state += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

// xoshiro256** (Blackman and Vigna): 256 bits of state, so a long seed
// isn't squeezed down to 64 bits. It does all the shuffling and dice rolls.
typedef struct Rng {
    uint64_t s[4];
} Rng;

static uint64_t rotl(uint64_t x, int k) {
    return (x << k) | (x >> (64 - k));
}

static uint64_t xoshiro256(Rng *r) {
    uint64_t *s = r->s;
    uint64_t result = rotl(s[1] * 5, 7) * 9;
    uint64_t t = s[1] << 17;
    s[2] ^= s[0];
    s[3] ^= s[1];
    s[1] ^= s[2];
    s[0] ^= s[3];
    s[2] ^= t;
    s[3] = rotl(s[3], 45);
    return result;
}

static uint32_t randBelow(Rng *r, uint32_t n) {
    uint64_t limit = UINT64_MAX - (UINT64_MAX % n);
    uint64_t x;
    do {
        x = xoshiro256(r);
    } while (x >= limit);
    return (uint32_t)(x % n);
}

// Feeds one number into all four 64-bit lanes of a 256-bit seed state.
static void absorb(Seed *seed, uint64_t value) {
    for (int j = 0; j < 4; j++) {
        seed->lane[j] ^= value;
        seed->lane[j] = splitmix64(&seed->lane[j]);
    }
}

// Starts a xoshiro256** stream from the seed state, a purpose tag and a number,
// so key tables, second tables and the dice rolls never share a stream.
static void rngFrom(Rng *r, const Seed *seed, uint64_t tag, uint64_t n) {
    for (int j = 0; j < 4; j++) {
        uint64_t x = seed->lane[j] ^ tag;
        x += n;
        r->s[j] = splitmix64(&x);
    }
    if (!(r->s[0] | r->s[1] | r->s[2] | r->s[3])) r->s[0] = 1;   // xoshiro can't start at all zeros
}

#define TAG_KEY_TABLE    0xD1B54A32D192ED03ULL   // any fixed constants work (part of the format)
#define TAG_SECOND_TABLE 0x8CB92BA72F3D8DD7ULL
#define TAG_DICE         0x6A09E667F3BCC909ULL
#define TAG_CHAIN_TABLE  0x3C6EF372FE94F82BULL


/* ---------- key stretching (Argon2id) ---------- */

// Turns the seed and key into the 256-bit starting state with Argon2id, the
// winner of the Password Hashing Competition, designed by Biryukov, Dinu and
// Khovratovich (reference code in argon2/ by Dinu, Khovratovich, Aumasson and
// Neves, CC0 or Apache 2.0). It deliberately takes about half a second and
// 256 MB, so every guess a brute-forcer makes costs the same. Everything
// after this (tables, dice) grows from its output.
//
// Input: "-" or "+", the seed digits exactly as typed, ":", then the key
// numbers in plain decimal joined by "." (so "07" and "7" are the same key,
// "0007" and "7" different seeds). The salt is fixed: a random salt would
// have to be stored in the file, and a fresh one on re-encrypting would
// break the revive trick.
static YabguResult stretch(Seed *out, const SeedText *seedText, const Key *key) {
    size_t cap = strlen(seedText->digits) + 2 + key->len * (MAX_PART_DIGITS + 1) + 1;
    char *password = malloc(cap);
    if (!password) return YABGU_NO_MEMORY;
    size_t len = (size_t)sprintf(password, "%c%s:", seedText->negative ? '-' : '+', seedText->digits);
    for (size_t i = 0; i < key->len; i++) {
        len += (size_t)sprintf(password + len, i ? ".%llu" : "%llu", (unsigned long long)key->parts[i]);
    }

    unsigned char hash[32];
    int rc = argon2id_hash_raw(YABGU_KDF_PASSES, YABGU_KDF_MEMORY_KIB, 1, password, len,
                               YABGU_KDF_SALT, sizeof(YABGU_KDF_SALT) - 1, hash, sizeof(hash));
    wipe(password, cap);
    free(password);
    if (rc != ARGON2_OK) {
        wipe(hash, sizeof(hash));
        return rc == ARGON2_MEMORY_ALLOCATION_ERROR ? YABGU_NO_MEMORY : YABGU_KDF_FAILED;
    }
    for (int j = 0; j < 4; j++) {
        uint64_t v = 0;
        for (int b = 7; b >= 0; b--) v = (v << 8) | hash[8 * j + b];   // little-endian
        out->lane[j] = v;
    }
    wipe(hash, sizeof(hash));
    return YABGU_OK;
}

/* ---------- tables ---------- */

static void shuffle(unsigned char chars[], int len, Rng *r) {
    for (int j = len - 1; j > 0; j--) {
        int k = (int)randBelow(r, (uint32_t)(j + 1));
        unsigned char temp = chars[j];
        chars[j] = chars[k];
        chars[k] = temp;
    }
}

// Shuffles one table from the stream; stores it as is (encrypting) or
// inverted (decrypting).
static void makeTable(unsigned char table[256], Rng *r, int decrypt) {
    unsigned char perm[256];
    for (int j = 0; j < 256; j++) perm[j] = (unsigned char)j;
    shuffle(perm, 256, r);
    for (int j = 0; j < 256; j++) {
        if (decrypt) table[perm[j]] = (unsigned char)j;
        else         table[j] = perm[j];
    }
    wipe(perm, sizeof(perm));
}

// Key table #n has its own stream, started from the seed and n, so only the
// tables the key uses are ever built. The 100 second tables come one after
// another from a single stream started from the seed.
static void tableGen(Tables *t, const Seed *seed, const Key *key, int decrypt) {
    Rng r;
    for (size_t i = 0; i < key->len; i++) {
        rngFrom(&r, seed, TAG_KEY_TABLE, key->parts[i]);
        makeTable(t->key[i], &r, decrypt);
    }

    rngFrom(&r, seed, TAG_SECOND_TABLE, 0);
    for (int i = 0; i < SECOND_TABLES; i++) makeTable(t->second[i], &r, decrypt);

    // The diffusion passes look up their neighbour in these, in both directions.
    for (int i = 0; i < 4; i++) {
        rngFrom(&r, seed, TAG_CHAIN_TABLE, (uint64_t)i);
        makeTable(t->chain[i], &r, 0);
    }
    wipe(&r, sizeof(r));
}

// The state behind the dice rolls (second-table picks and the diffusion start
// values). It depends on the seed and on every number of the key, so a
// different key gives different rolls even with the same seed.
static void diceSeedFor(Seed *out, const Seed *seed, const Key *key) {
    *out = *seed;
    for (size_t i = 0; i < key->len; i++) absorb(out, key->parts[i] + 1);
    absorb(out, key->len);      // "1.2" and "1.2.1.2" stay different keys
}

/* ---------- the cipher ---------- */

// One round, encrypting, on the bytes x[0..n-1] of one block, all mod 256:
//   1. shuffle:        x[i] = second[dice](keytable[i](x[i]))   (your tables)
//   2. add forward:    x[i] += C1[x[i-1]], left to right (x[-1] = a start value)
//   3. add backward:   x[i] += C2[x[i+1]], right to left (x[n] = a start value)
//   4. shuffle again, with new dice
//   5. subtract forward:  x[i] -= C3[x[i-1]] (the old x[i-1])
//   6. subtract backward: x[i] -= C4[x[i+1]] (the old x[i+1])
// C1-C4 are four more shuffled tables from the seed ("nonlinear chaining"):
// adding a scrambled neighbour instead of the neighbour itself keeps the math
// from being plain, predictable addition.
// The add passes spread a change across the whole block when encrypting. Their
// undo is a subtraction, which only reaches neighbours, so on their own the
// mixing would be one-way. The subtract passes are the mirror image: their
// undo is an add-chain, so decrypting spreads a change across the whole block
// too. The shuffles in between keep the passes from cancelling out.
// Each round has three dice streams (from the block's dice seed): one for
// the four start values and one for each shuffle, so decrypting can replay
// any round on its own, in reverse order.

static void shuffleRound(const Tables *t, const Key *key, size_t keyPos, unsigned char x[], size_t n,
                         Rng *dice, int decrypt) {
    for (size_t i = 0; i < n; i++) {
        const unsigned char *keyTable = t->key[keyPos];
        const unsigned char *secondTable = t->second[randBelow(dice, SECOND_TABLES)];
        if (++keyPos == key->len) keyPos = 0;
        x[i] = decrypt ? keyTable[secondTable[x[i]]] : secondTable[keyTable[x[i]]];
    }
}

// undo = 0 adds chain[previous byte, as changed], undo = 1 subtracts
// chain[previous byte, as it was]. Each is the other's exact opposite.
static void forwardPass(unsigned char x[], size_t n, unsigned char start, const unsigned char chain[], int undo) {
    unsigned char prev = start;
    if (undo) {
        for (size_t i = 0; i < n; i++) {
            unsigned char cur = x[i];
            x[i] = (unsigned char)(cur - chain[prev]);
            prev = cur;
        }
    } else {
        for (size_t i = 0; i < n; i++) {
            x[i] = (unsigned char)(x[i] + chain[prev]);
            prev = x[i];
        }
    }
}

static void backwardPass(unsigned char x[], size_t n, unsigned char start, const unsigned char chain[], int undo) {
    unsigned char prev = start;
    if (undo) {
        for (size_t i = n; i-- > 0;) {
            unsigned char cur = x[i];
            x[i] = (unsigned char)(cur - chain[prev]);
            prev = cur;
        }
    } else {
        for (size_t i = n; i-- > 0;) {
            x[i] = (unsigned char)(x[i] + chain[prev]);
            prev = x[i];
        }
    }
}

// The dice of one round: four start values and the two shuffle streams.
static void roundDice(const Seed *blockSeed, int round, unsigned char s[4], Rng *diceA, Rng *diceB) {
    Rng starts;
    rngFrom(&starts, blockSeed, TAG_DICE, 3 * (uint64_t)round);
    rngFrom(diceA, blockSeed, TAG_DICE, 3 * (uint64_t)round + 1);
    rngFrom(diceB, blockSeed, TAG_DICE, 3 * (uint64_t)round + 2);
    for (int j = 0; j < 4; j++) s[j] = (unsigned char)randBelow(&starts, 256);
    wipe(&starts, sizeof(starts));
}

// Rounds 1 to `rounds` on one block that starts at byte `pos` of the file,
// with dice from blockSeed. Decrypting runs them backwards, each one undone.
static void mixBlock(const Tables *t, const Key *key, const Seed *blockSeed, unsigned char x[], size_t n,
                     uint64_t pos, int rounds, int decrypt) {
    size_t keyPos = (size_t)(pos % key->len);     // the key carries on along the whole file
    for (int k = 0; k < rounds; k++) {
        int round = decrypt ? rounds - 1 - k : k;
        Rng diceA, diceB;
        unsigned char s[4];
        roundDice(blockSeed, round, s, &diceA, &diceB);

        // forwardPass/backwardPass with undo = 0 add, with undo = 1 subtract.
        if (!decrypt) {
            shuffleRound(t, key, keyPos, x, n, &diceA, 0);
            forwardPass(x, n, s[0], t->chain[0], 0);
            backwardPass(x, n, s[1], t->chain[1], 0);
            shuffleRound(t, key, keyPos, x, n, &diceB, 0);
            forwardPass(x, n, s[2], t->chain[2], 1);
            backwardPass(x, n, s[3], t->chain[3], 1);
        } else {
            backwardPass(x, n, s[3], t->chain[3], 0);
            forwardPass(x, n, s[2], t->chain[2], 0);
            shuffleRound(t, key, keyPos, x, n, &diceB, 1);
            backwardPass(x, n, s[1], t->chain[1], 1);
            forwardPass(x, n, s[0], t->chain[0], 1);
            shuffleRound(t, key, keyPos, x, n, &diceA, 1);
        }
        wipe(&diceA, sizeof(diceA));
        wipe(&diceB, sizeof(diceB));
        wipe(s, sizeof(s));
    }
}

// The same rounds on four whole blocks side by side. The bytes come out
// exactly as from four mixBlock() calls; it's only faster, because each
// chain pass has to wait for the byte before it, and with four blocks the
// CPU always has other work to do while it waits.
typedef unsigned char *restrict Bytes;

static void shuffle4(const Tables *t, size_t keyLen, const size_t keyPos[4], unsigned char *x[4], size_t n,
                     Rng dice[4], int decrypt) {
    size_t k0 = keyPos[0], k1 = keyPos[1], k2 = keyPos[2], k3 = keyPos[3];
    Bytes x0 = x[0]; Bytes x1 = x[1]; Bytes x2 = x[2]; Bytes x3 = x[3];
    if (!decrypt) {
        for (size_t i = 0; i < n; i++) {
            const unsigned char *s0 = t->second[randBelow(&dice[0], SECOND_TABLES)];
            const unsigned char *s1 = t->second[randBelow(&dice[1], SECOND_TABLES)];
            const unsigned char *s2 = t->second[randBelow(&dice[2], SECOND_TABLES)];
            const unsigned char *s3 = t->second[randBelow(&dice[3], SECOND_TABLES)];
            x0[i] = s0[t->key[k0][x0[i]]]; x1[i] = s1[t->key[k1][x1[i]]];
            x2[i] = s2[t->key[k2][x2[i]]]; x3[i] = s3[t->key[k3][x3[i]]];
            if (++k0 == keyLen) k0 = 0;
            if (++k1 == keyLen) k1 = 0;
            if (++k2 == keyLen) k2 = 0;
            if (++k3 == keyLen) k3 = 0;
        }
    } else {
        for (size_t i = 0; i < n; i++) {
            const unsigned char *s0 = t->second[randBelow(&dice[0], SECOND_TABLES)];
            const unsigned char *s1 = t->second[randBelow(&dice[1], SECOND_TABLES)];
            const unsigned char *s2 = t->second[randBelow(&dice[2], SECOND_TABLES)];
            const unsigned char *s3 = t->second[randBelow(&dice[3], SECOND_TABLES)];
            x0[i] = t->key[k0][s0[x0[i]]]; x1[i] = t->key[k1][s1[x1[i]]];
            x2[i] = t->key[k2][s2[x2[i]]]; x3[i] = t->key[k3][s3[x3[i]]];
            if (++k0 == keyLen) k0 = 0;
            if (++k1 == keyLen) k1 = 0;
            if (++k2 == keyLen) k2 = 0;
            if (++k3 == keyLen) k3 = 0;
        }
    }
}

static void forward4(unsigned char *x[4], size_t n, unsigned char s[4][4], int which,
                     const unsigned char chain[], int undo) {
    Bytes x0 = x[0]; Bytes x1 = x[1]; Bytes x2 = x[2]; Bytes x3 = x[3];
    unsigned char p0 = s[0][which], p1 = s[1][which], p2 = s[2][which], p3 = s[3][which];
    if (undo) {
        for (size_t i = 0; i < n; i++) {
            unsigned char c0 = x0[i], c1 = x1[i], c2 = x2[i], c3 = x3[i];
            x0[i] = (unsigned char)(c0 - chain[p0]); x1[i] = (unsigned char)(c1 - chain[p1]);
            x2[i] = (unsigned char)(c2 - chain[p2]); x3[i] = (unsigned char)(c3 - chain[p3]);
            p0 = c0; p1 = c1; p2 = c2; p3 = c3;
        }
    } else {
        for (size_t i = 0; i < n; i++) {
            p0 = x0[i] = (unsigned char)(x0[i] + chain[p0]); p1 = x1[i] = (unsigned char)(x1[i] + chain[p1]);
            p2 = x2[i] = (unsigned char)(x2[i] + chain[p2]); p3 = x3[i] = (unsigned char)(x3[i] + chain[p3]);
        }
    }
}

static void backward4(unsigned char *x[4], size_t n, unsigned char s[4][4], int which,
                      const unsigned char chain[], int undo) {
    Bytes x0 = x[0]; Bytes x1 = x[1]; Bytes x2 = x[2]; Bytes x3 = x[3];
    unsigned char p0 = s[0][which], p1 = s[1][which], p2 = s[2][which], p3 = s[3][which];
    if (undo) {
        for (size_t i = n; i-- > 0;) {
            unsigned char c0 = x0[i], c1 = x1[i], c2 = x2[i], c3 = x3[i];
            x0[i] = (unsigned char)(c0 - chain[p0]); x1[i] = (unsigned char)(c1 - chain[p1]);
            x2[i] = (unsigned char)(c2 - chain[p2]); x3[i] = (unsigned char)(c3 - chain[p3]);
            p0 = c0; p1 = c1; p2 = c2; p3 = c3;
        }
    } else {
        for (size_t i = n; i-- > 0;) {
            p0 = x0[i] = (unsigned char)(x0[i] + chain[p0]); p1 = x1[i] = (unsigned char)(x1[i] + chain[p1]);
            p2 = x2[i] = (unsigned char)(x2[i] + chain[p2]); p3 = x3[i] = (unsigned char)(x3[i] + chain[p3]);
        }
    }
}

static void mix4(const Tables *t, const Key *key, const Seed blockSeed[4], unsigned char *x[4], size_t n,
                 const uint64_t pos[4], int rounds, int decrypt) {
    size_t keyPos[4];
    for (int j = 0; j < 4; j++) keyPos[j] = (size_t)(pos[j] % key->len);
    for (int k = 0; k < rounds; k++) {
        int round = decrypt ? rounds - 1 - k : k;
        Rng diceA[4], diceB[4];
        unsigned char s[4][4];
        for (int j = 0; j < 4; j++) roundDice(&blockSeed[j], round, s[j], &diceA[j], &diceB[j]);

        if (!decrypt) {
            shuffle4(t, key->len, keyPos, x, n, diceA, 0);
            forward4(x, n, s, 0, t->chain[0], 0);
            backward4(x, n, s, 1, t->chain[1], 0);
            shuffle4(t, key->len, keyPos, x, n, diceB, 0);
            forward4(x, n, s, 2, t->chain[2], 1);
            backward4(x, n, s, 3, t->chain[3], 1);
        } else {
            backward4(x, n, s, 3, t->chain[3], 0);
            forward4(x, n, s, 2, t->chain[2], 0);
            shuffle4(t, key->len, keyPos, x, n, diceB, 1);
            backward4(x, n, s, 1, t->chain[1], 1);
            forward4(x, n, s, 0, t->chain[0], 1);
            shuffle4(t, key->len, keyPos, x, n, diceA, 1);
        }
        wipe(diceA, sizeof(diceA));
        wipe(diceB, sizeof(diceB));
        wipe(s, sizeof(s));
    }
}

/* ---------- the layout: head, blocks and fingerprints ---------- */

#define TAG_SINGLE      0xCBBB9D5DC1059ED8ULL   // more fixed constants (part of the format)
#define TAG_HEAD1       0x9B05688C2B3E6C1FULL
#define TAG_HEAD2       0x1F83D9ABFB41BD6BULL
#define TAG_LIGHT       0xA54FF53A5F1D36F1ULL
#define TAG_HEAVY       0x510E527FADE682D1ULL
#define TAG_FINGERPRINT 0x5BE0CD19137E2179ULL

#define SEGMENT_BYTES ((uint64_t)BLOCK_SIZE * SEGMENT_BLOCKS)
#define HEAD_NUMBER UINT64_MAX   // the head's "block number" for its heavy rounds

// What a pass does to each segment (SEGMENT_BLOCKS blocks) after the head.
typedef enum {
    STEP_PRINT,         // encrypting, first: fingerprint the plain segment
    STEP_ENCRYPT,       // light rounds, fingerprint, heavy rounds
    STEP_UNDO_HEAVY,    // decrypting, first: undo the heavy rounds, fingerprint
    STEP_UNDO_LIGHT     // undo the light rounds, fingerprint the plain segment
} Step;

typedef struct Job {
    const Tables *t;
    const Key *key;
    Step step;
    uint64_t rest;                  // bytes after the head
    unsigned char *buf;             // the segments of one batch, back to back
    uint64_t firstSegment;          // the number of buf's first segment
    size_t segments;                // how many segments buf holds
    unsigned char (*prints)[32];    // one fingerprint per segment of the batch
    Seed lightBase, heavyBase;      // dice of the light rounds (from the mixed head) and heavy rounds
    unsigned char printKey[2][32];  // keys of the two fingerprints (plain side, light side)
    atomic_size_t next;             // the next segment of the batch to take
    atomic_ullong doneBytes;        // bytes of the batch finished so far
    atomic_int stop;                // set when the user cancels: take no more segments
    struct Progress *progress;      // how far along, for the calling thread to report
} Job;

// Mixes the blocks of one segment (x, len bytes, starting with block number
// `first`), four at a time while there are four whole blocks left.
static void mixSegment(const Job *job, const Seed *base, uint64_t first, unsigned char *x, size_t len,
                       int rounds, int decrypt) {
    size_t blocks = (len + BLOCK_SIZE - 1) / BLOCK_SIZE;
    size_t b = 0;
    Seed seeds[4];
    for (; b + 4 <= blocks && (b + 4) * BLOCK_SIZE <= len; b += 4) {
        unsigned char *p[4];
        uint64_t pos[4];
        for (int j = 0; j < 4; j++) {
            seeds[j] = *base;
            absorb(&seeds[j], first + b + j);
            p[j] = x + (b + j) * BLOCK_SIZE;
            pos[j] = HEAD + (first + b + j) * BLOCK_SIZE;
        }
        mix4(job->t, job->key, seeds, p, BLOCK_SIZE, pos, rounds, decrypt);
    }
    for (; b < blocks; b++) {
        size_t n = (len - b * BLOCK_SIZE < BLOCK_SIZE) ? len - b * BLOCK_SIZE : BLOCK_SIZE;
        seeds[0] = *base;
        absorb(&seeds[0], first + b);
        mixBlock(job->t, job->key, &seeds[0], x + b * BLOCK_SIZE, n, HEAD + (first + b) * BLOCK_SIZE,
                 rounds, decrypt);
    }
    wipe(seeds, sizeof(seeds));
}

// The fingerprint of one segment: keyed BLAKE2b of its number and bytes.
static void fingerprint(const unsigned char key[32], uint64_t segment, const unsigned char *x, size_t n,
                        unsigned char out[32]) {
    blake2b_state S;
    unsigned char number[8];
    for (int i = 0; i < 8; i++) number[i] = (unsigned char)(segment >> (8 * i));
    blake2b_init_key(&S, 32, key, 32);
    blake2b_update(&S, number, 8);
    blake2b_update(&S, x, n);
    blake2b_final(&S, out, 32);
    wipe(&S, sizeof(S));
}


// How far along a file is, for the user interface.
typedef struct Progress {
    YabguProgress fn;
    void *user;
    uint64_t base;      // weighted bytes done in earlier batches and passes
    uint64_t total;     // weighted bytes in all (each byte counts once per round)
    int weight;         // rounds of the current pass (fingerprinting counts as 1)
} Progress;

// Tells the user interface how far along the job is. Nonzero: stop.
static int report(Job *job) {
    Progress *p = job->progress;
    if (!p->fn) return 0;
    double fraction = 0;
    if (p->total) {
        fraction = (double)(p->base + (uint64_t)atomic_load(&job->doneBytes) * (uint64_t)p->weight) /
                   (double)p->total;
        if (fraction > 1) fraction = 1;
    }
    return p->fn(p->user, YABGU_MIXING, fraction);
}

// Each core takes segments of the batch one at a time until none are left.
// The calling thread (caller = 1) also reports progress after each one.
static void work(Job *job, int caller) {
    for (;;) {
        if (atomic_load(&job->stop)) break;
        size_t s = atomic_fetch_add(&job->next, 1);
        if (s >= job->segments) break;
        uint64_t segment = job->firstSegment + s;
        uint64_t off = segment * SEGMENT_BYTES;
        size_t len = (size_t)((job->rest - off < SEGMENT_BYTES) ? job->rest - off : SEGMENT_BYTES);
        unsigned char *x = job->buf + (size_t)s * SEGMENT_BYTES;
        uint64_t first = segment * SEGMENT_BLOCKS;
        switch (job->step) {
        case STEP_PRINT:
            fingerprint(job->printKey[0], segment, x, len, job->prints[s]);
            break;
        case STEP_ENCRYPT:
            mixSegment(job, &job->lightBase, first, x, len, LIGHT_ROUNDS, 0);
            fingerprint(job->printKey[1], segment, x, len, job->prints[s]);
            mixSegment(job, &job->heavyBase, first, x, len, HEAVY_ROUNDS, 0);
            break;
        case STEP_UNDO_HEAVY:
            mixSegment(job, &job->heavyBase, first, x, len, HEAVY_ROUNDS, 1);
            fingerprint(job->printKey[1], segment, x, len, job->prints[s]);
            break;
        case STEP_UNDO_LIGHT:
            mixSegment(job, &job->lightBase, first, x, len, LIGHT_ROUNDS, 1);
            fingerprint(job->printKey[0], segment, x, len, job->prints[s]);
            break;
        }
        atomic_fetch_add(&job->doneBytes, (unsigned long long)len);
        if (caller && report(job)) atomic_store(&job->stop, 1);
    }
}

#ifdef _WIN32
static DWORD WINAPI helper(LPVOID job) {
    work(job, 0);
    return 0;
}

static int cpuCount(void) {
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    return (int)info.dwNumberOfProcessors;
}
#else
static void *helper(void *job) {
    work(job, 0);
    return NULL;
}

static int cpuCount(void) {
#ifdef _SC_NPROCESSORS_ONLN
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int)n : 1;
#else
    return 4;
#endif
}
#endif

// Runs the job's step on every segment of the batch, with up to `cores`
// threads (this one included). If a thread can't be started, the others do
// its share. The result never depends on how many cores there are.
static void runBatch(Job *job, int cores) {
    atomic_store(&job->next, 0);
    atomic_store(&job->doneBytes, 0);
#ifdef _WIN32
    HANDLE h[MAX_THREADS];
    int started = 0;
    for (int i = 1; i < cores; i++) {
        h[started] = CreateThread(NULL, 0, helper, job, 0, NULL);
        if (h[started]) started++;
    }
    work(job, 1);
    for (int i = 0; i < started; i++) {
        WaitForSingleObject(h[i], INFINITE);
        CloseHandle(h[i]);
    }
#else
    pthread_t h[MAX_THREADS];
    int started = 0;
    for (int i = 1; i < cores; i++) {
        if (pthread_create(&h[started], NULL, helper, job) == 0) started++;
    }
    work(job, 1);
    for (int i = 0; i < started; i++) pthread_join(h[i], NULL);
#endif
}

static int readAt(FILE *f, uint64_t pos, unsigned char *p, size_t n) {
    return seekFile(f, pos, SEEK_SET) == 0 && fread(p, 1, n, f) == n;
}

static int writeAt(FILE *f, uint64_t pos, const unsigned char *p, size_t n) {
    return seekFile(f, pos, SEEK_SET) == 0 && fwrite(p, 1, n, f) == n;
}

// Records why reading or writing failed (a short read, when the file
// changed size, sets no errno) and returns r.
static YabguResult failed(YabguResult r, int *error) {
    *error = errno ? errno : EIO;
    return r;
}

// One pass over everything after the head: reads it from src a batch at a
// time, runs `step` on it with all cores, feeds the segment fingerprints, in
// order, into the file's fingerprint, and writes the batch to dst (if any).
// srcFail says which error a failed read is (src may be the new file).
static YabguResult pass(Job *job, Step step, FILE *src, YabguResult srcFail, FILE *dst,
                        blake2b_state *filePrint, int cores, size_t batch, int weight, int *error) {
    uint64_t segments = (job->rest + SEGMENT_BYTES - 1) / SEGMENT_BYTES;
    job->step = step;
    job->progress->weight = weight;
    for (uint64_t first = 0; first < segments; first += batch) {
        size_t n = (size_t)((segments - first < batch) ? segments - first : batch);
        uint64_t off = first * SEGMENT_BYTES;
        size_t len = (size_t)((job->rest - off < n * SEGMENT_BYTES) ? job->rest - off : n * SEGMENT_BYTES);
        errno = 0;
        if (!readAt(src, HEAD + off, job->buf, len)) return failed(srcFail, error);
        job->firstSegment = first;
        job->segments = n;
        runBatch(job, cores);
        if (!atomic_load(&job->stop) && report(job)) atomic_store(&job->stop, 1);
        if (atomic_load(&job->stop)) return YABGU_CANCELLED;
        blake2b_update(filePrint, job->prints, n * 32);
        errno = 0;
        if (dst && !writeAt(dst, HEAD + off, job->buf, len)) return failed(YABGU_WRITE_FAILED, error);
        job->progress->base += (uint64_t)len * (uint64_t)weight;
    }
    return YABGU_OK;
}

// The file's fingerprint starts with its key and the file size, then takes
// the segment fingerprints in order.
static void printStart(blake2b_state *S, const unsigned char key[32], uint64_t size) {
    unsigned char number[8];
    for (int i = 0; i < 8; i++) number[i] = (unsigned char)(size >> (8 * i));
    blake2b_init_key(S, 32, key, 32);
    blake2b_update(S, number, 8);
}

// The dice seed of the head's rounds: the seed, the key and a fingerprint.
static void headSeedFor(Seed *out, const Seed *diceSeed, uint64_t tag, blake2b_state *filePrint) {
    unsigned char h[32];
    blake2b_final(filePrint, h, 32);
    *out = *diceSeed;
    absorb(out, tag);
    for (int j = 0; j < 4; j++) {
        uint64_t v = 0;
        for (int b = 7; b >= 0; b--) v = (v << 8) | h[8 * j + b];   // little-endian
        absorb(out, v);
    }
    wipe(h, sizeof(h));
}

// The light rounds' dice depend on the mixed head, so on the whole file.
static void lightBaseFor(Seed *out, const Seed *diceSeed, const unsigned char head[HEAD]) {
    *out = *diceSeed;
    absorb(out, TAG_LIGHT);
    for (int j = 0; j < HEAD / 8; j++) {
        uint64_t v = 0;
        for (int b = 7; b >= 0; b--) v = (v << 8) | head[8 * j + b];
        absorb(out, v);
    }
}

static void printKeyFor(unsigned char key[32], const Seed *diceSeed, uint64_t n) {
    Rng r;
    rngFrom(&r, diceSeed, TAG_FINGERPRINT, n);
    for (int j = 0; j < 4; j++) {
        uint64_t v = xoshiro256(&r);
        for (int b = 0; b < 8; b++) key[8 * j + b] = (unsigned char)(v >> (8 * b));
    }
    wipe(&r, sizeof(r));
}


// Encrypting (see the top of the file):
//   pass 1 reads the input and fingerprints it; the head is mixed;
//   pass 2 reads the input again, mixes it and writes the new file;
//   the head is mixed again and written.
// Decrypting:
//   pass 1 reads the input, undoes the heavy rounds and writes the new file;
//   the head is unmixed;
//   pass 2 undoes the light rounds in place in the new file;
//   the head is unmixed and written.
// Memory use is 8 MB per core (at most 64 MB), however big the file is. A
// file of up to 64 bytes is all head and is mixed on its own.
// On success the new file is flushed and saved to the disk (fsync).
static YabguResult cryptOpen(FILE *in, FILE *out, const SeedText *seedText, const Key *key, int decrypt,
                             YabguProgress fn, void *user, int *error) {
    errno = 0;
    long long size = -1;
    if (seekFile(in, 0, SEEK_END) == 0) size = tellFile(in);
    if (size < 0) return failed(YABGU_READ_FAILED, error);

    if (fn && fn(user, YABGU_STRETCHING, 0)) return YABGU_CANCELLED;
    Seed seed;
    YabguResult r = stretch(&seed, seedText, key);
    if (r != YABGU_OK) {
        wipe(&seed, sizeof(seed));
        return r;
    }

    int cores = cpuCount();
    if (cores < 1) cores = 1;
    if (cores > MAX_THREADS) cores = MAX_THREADS;
    uint64_t rest = ((uint64_t)size > HEAD) ? (uint64_t)size - HEAD : 0;
    uint64_t segments = (rest + SEGMENT_BYTES - 1) / SEGMENT_BYTES;
    size_t batch = BATCH_PER_CORE * (size_t)cores;     // segments read at a time
    if (batch > MAX_BATCH) batch = MAX_BATCH;
    if (batch > segments) batch = segments ? (size_t)segments : 1;
    size_t bufSize = (size_t)((rest < batch * SEGMENT_BYTES) ? rest : batch * SEGMENT_BYTES);
    if (!bufSize) bufSize = 1;

    Tables *t = malloc(sizeof(Tables));
    unsigned char *buf = malloc(bufSize);
    unsigned char (*prints)[32] = malloc(batch * 32);
    Progress progress = { fn, user, 0, rest * (uint64_t)(decrypt ? ROUNDS : ROUNDS + 1), 1 };
    Job job;
    memset(&job, 0, sizeof(job));
    atomic_init(&job.next, 0);
    atomic_init(&job.doneBytes, 0);
    atomic_init(&job.stop, 0);
    Seed diceSeed, s, headHeavy;
    memset(&s, 0, sizeof(s));
    memset(&headHeavy, 0, sizeof(headHeavy));
    unsigned char head[HEAD];
    blake2b_state filePrint;
    memset(&filePrint, 0, sizeof(filePrint));

    if (!t || !buf || !prints) {
        r = YABGU_NO_MEMORY;
        goto done;
    }
    tableGen(t, &seed, key, decrypt);
    diceSeedFor(&diceSeed, &seed, key);
    job.t = t;
    job.key = key;
    job.rest = rest;
    job.buf = buf;
    job.prints = prints;
    job.progress = &progress;
    if (fn && fn(user, YABGU_MIXING, 0)) {
        r = YABGU_CANCELLED;
        goto done;
    }

    size_t headLen = ((uint64_t)size < HEAD) ? (size_t)size : HEAD;
    errno = 0;
    if (!readAt(in, 0, head, headLen)) {
        r = failed(YABGU_READ_FAILED, error);
    } else if (rest == 0) {
        s = diceSeed;
        absorb(&s, TAG_SINGLE);
        mixBlock(t, key, &s, head, headLen, 0, ROUNDS, decrypt);
        errno = 0;
        if (!writeAt(out, 0, head, headLen)) r = failed(YABGU_WRITE_FAILED, error);
    } else {
        printKeyFor(job.printKey[0], &diceSeed, 1);
        printKeyFor(job.printKey[1], &diceSeed, 2);
        job.heavyBase = diceSeed;
        absorb(&job.heavyBase, TAG_HEAVY);
        headHeavy = job.heavyBase;
        absorb(&headHeavy, HEAD_NUMBER);
        if (!decrypt) {
            printStart(&filePrint, job.printKey[0], (uint64_t)size);
            r = pass(&job, STEP_PRINT, in, YABGU_READ_FAILED, NULL, &filePrint, cores, batch, 1, error);
            if (r == YABGU_OK) {
                headSeedFor(&s, &diceSeed, TAG_HEAD1, &filePrint);       // steered by the plain rest
                mixBlock(t, key, &s, head, HEAD, 0, ROUNDS, 0);
                lightBaseFor(&job.lightBase, &diceSeed, head);
                printStart(&filePrint, job.printKey[1], (uint64_t)size);
                r = pass(&job, STEP_ENCRYPT, in, YABGU_READ_FAILED, out, &filePrint, cores, batch, ROUNDS, error);
            }
            if (r == YABGU_OK) {
                headSeedFor(&s, &diceSeed, TAG_HEAD2, &filePrint);       // steered by the light blocks
                mixBlock(t, key, &s, head, HEAD, 0, ROUNDS, 0);
                mixBlock(t, key, &headHeavy, head, HEAD, 0, HEAVY_ROUNDS, 0);
                errno = 0;
                if (!writeAt(out, 0, head, HEAD)) r = failed(YABGU_WRITE_FAILED, error);
            }
        } else {
            printStart(&filePrint, job.printKey[1], (uint64_t)size);
            r = pass(&job, STEP_UNDO_HEAVY, in, YABGU_READ_FAILED, out, &filePrint, cores, batch,
                     HEAVY_ROUNDS, error);
            if (r == YABGU_OK) {
                mixBlock(t, key, &headHeavy, head, HEAD, 0, HEAVY_ROUNDS, 1);
                headSeedFor(&s, &diceSeed, TAG_HEAD2, &filePrint);
                mixBlock(t, key, &s, head, HEAD, 0, ROUNDS, 1);
                lightBaseFor(&job.lightBase, &diceSeed, head);
                printStart(&filePrint, job.printKey[0], (uint64_t)size);
                r = pass(&job, STEP_UNDO_LIGHT, out, YABGU_WRITE_FAILED, out, &filePrint, cores, batch,
                         LIGHT_ROUNDS, error);
            }
            if (r == YABGU_OK) {
                headSeedFor(&s, &diceSeed, TAG_HEAD1, &filePrint);
                mixBlock(t, key, &s, head, HEAD, 0, ROUNDS, 1);
                errno = 0;
                if (!writeAt(out, 0, head, HEAD)) r = failed(YABGU_WRITE_FAILED, error);
            }
        }
    }
    if (r == YABGU_OK) {
        errno = 0;
        if (fflush(out) != 0 || syncFile(out) != 0) r = failed(YABGU_WRITE_FAILED, error);
    }
    if (r == YABGU_OK && fn) fn(user, YABGU_MIXING, 1);   // done: too late to stop

done:
    wipe(&seed, sizeof(seed));
    wipe(&job, sizeof(job));
    wipe(&diceSeed, sizeof(diceSeed));
    wipe(&s, sizeof(s));
    wipe(&headHeavy, sizeof(headHeavy));
    wipe(head, sizeof(head));
    wipe(&filePrint, sizeof(filePrint));
    if (t) wipe(t, sizeof(Tables));
    if (buf) wipe(buf, bufSize);
    if (prints) wipe(prints, batch * 32);
    free(t);
    free(buf);
    free(prints);
    return r;
}

YabguResult yabgu_crypt_stream(FILE *in, FILE *out, const char *seedText, const char *keyText, int decrypt,
                               YabguProgress progress, void *user, int *error) {
    int ignored;
    if (!error) error = &ignored;
    *error = 0;
    SeedText seed;
    Key key;
    YabguResult r = parseSeed(seedText, &seed);
    if (r == YABGU_OK) r = parseKey(keyText, &key);
    if (r == YABGU_OK) r = cryptOpen(in, out, &seed, &key, decrypt, progress, user, error);
    wipe(&seed, sizeof(seed));
    wipe(&key, sizeof(key));
    return r;
}

// The new file must not exist yet, not even as a link, so nothing else is
// ever written through. It's saved to the disk before the original is
// deleted. If anything fails after it was created, it's deleted again and
// the original is left as it was.
YabguResult yabgu_crypt_file(const char *inPath, const char *outPath, const char *seedText, const char *keyText,
                             int decrypt, YabguProgress progress, void *user, int *error, int *deleteError) {
    int ignored1, ignored2;
    if (!error) error = &ignored1;
    if (!deleteError) deleteError = &ignored2;
    *error = 0;
    *deleteError = 0;
    SeedText seed;
    Key key;
    FILE *in = NULL, *out = NULL;
    YabguResult r = parseSeed(seedText, &seed);
    if (r == YABGU_OK) r = parseKey(keyText, &key);
    if (r != YABGU_OK) goto done;

    errno = 0;
    int isLink = 0;
    in = openInput(inPath, &isLink);
    if (!in) {
        r = isLink ? YABGU_NOT_A_FILE : failed(YABGU_NO_INPUT, error);
        goto done;
    }
    if (!isRegularFile(in)) {
        r = YABGU_NOT_A_FILE;
        goto done;
    }
    errno = 0;
    out = createNewFile(outPath);
    if (!out) {
        r = (errno == EEXIST) ? YABGU_OUTPUT_EXISTS : failed(YABGU_NO_OUTPUT, error);
        goto done;
    }

    r = cryptOpen(in, out, &seed, &key, decrypt, progress, user, error);
    fclose(in);
    in = NULL;
    errno = 0;
    if (fclose(out) != 0 && r == YABGU_OK) r = failed(YABGU_WRITE_FAILED, error);
    if (r != YABGU_OK) {
        removeFile(outPath);
    } else {
        // The new file is safely on the disk by now, so the original can go.
        syncFolderOf(outPath);
        errno = 0;
        if (removeFile(inPath) != 0) *deleteError = errno ? errno : EIO;
    }

done:
    if (in) fclose(in);
    wipe(&seed, sizeof(seed));
    wipe(&key, sizeof(key));
    return r;
}
