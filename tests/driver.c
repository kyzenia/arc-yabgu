// tests/driver.c
// A small test-only program around the Yabgu engine, so the tests can run
// without the window:
//   driver e FILE SEED KEY [OUT]   encrypt FILE into FILE.yabgu (or OUT), like the apps
//   driver d FILE SEED KEY [OUT]   decrypt FILE.yabgu into FILE (or OUT)
//   driver se IN OUT SEED KEY      the same through yabgu_crypt_stream() (OUT must not
//   driver sd IN OUT SEED KEY      exist; nothing is deleted)
//   driver seed SEED               check a seed
//   driver key KEY                 check a key
//   driver scan FILE               encrypt FILE with a seed and key read from stdin,
//                                  then wait for enter (for tests/memscan.py)
// Prints "ok" (plus "original-kept err=N" if the original couldn't be
// deleted), or one error line such as "NO_OUTPUT err=13", and exits with 0
// or 2. With PROGRESS=1 it also prints "stretching" and "N%" lines; with
// CANCEL_AT=F it cancels once the fraction reaches F (CANCEL_AT=s: while
// stretching).

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "yabgu_core.h"

static const char *NAMES[] = {
    "OK", "BAD_SEED", "BAD_KEY", "NOT_YABGU", "NO_INPUT", "NOT_A_FILE", "OUTPUT_EXISTS",
    "NO_OUTPUT", "READ_FAILED", "WRITE_FAILED", "NO_MEMORY", "KDF_FAILED", "CANCELLED"
};

static int report(YabguResult r, int error, int deleteError) {
    if (r == YABGU_OK) {
        if (deleteError) printf("ok original-kept err=%d\n", deleteError);
        else printf("ok\n");
        return 0;
    }
    printf("%s", NAMES[r]);
    if (error) printf(" err=%d", error);
    printf("\n");
    return 2;
}

typedef struct {
    int show, shown, calls;
    double cancelAt;      // > 1: never
    int cancelStretch;
    double last;
} Watch;

static int onProgress(void *user, YabguStage stage, double fraction) {
    Watch *w = user;
    w->calls++;
    if (fraction < w->last) {
        printf("progress went backwards\n");
        exit(3);
    }
    w->last = fraction;
    if (stage == YABGU_STRETCHING) {
        if (w->show) printf("stretching\n");
        return w->cancelStretch;
    }
    int percent = (int)(fraction * 100);
    if (w->show && percent != w->shown) {
        w->shown = percent;
        printf("%d%%\n", percent);
    }
    return fraction >= w->cancelAt;
}

static void initWatch(Watch *w) {
    const char *show = getenv("PROGRESS"), *cancel = getenv("CANCEL_AT");
    memset(w, 0, sizeof(*w));
    w->show = show && strcmp(show, "1") == 0;
    w->shown = -1;
    w->cancelAt = 2;
    if (cancel && strcmp(cancel, "s") == 0) w->cancelStretch = 1;
    else if (cancel) w->cancelAt = atof(cancel);
}

int main(int argc, char **argv) {
    Watch w;
    initWatch(&w);
    if (argc == 3 && strcmp(argv[1], "seed") == 0) return report(yabgu_check_seed(argv[2]), 0, 0);
    if (argc == 3 && strcmp(argv[1], "key") == 0) return report(yabgu_check_key(argv[2]), 0, 0);

    if ((argc == 5 || argc == 6) && (strcmp(argv[1], "e") == 0 || strcmp(argv[1], "d") == 0)) {
        int decrypt = argv[1][0] == 'd';
        char *out = NULL;
        YabguResult r = YABGU_OK;
        if (argc == 6) {
            out = malloc(strlen(argv[5]) + 1);
            if (out) strcpy(out, argv[5]);
        }
        else r = yabgu_output_name(argv[2], decrypt, &out);
        if (r != YABGU_OK) return report(r, 0, 0);
        int error, deleteError;
        r = yabgu_crypt_file(argv[2], out, argv[3], argv[4], decrypt, onProgress, &w, &error, &deleteError);
        free(out);
        return report(r, error, deleteError);
    }

    if (argc == 6 && (strcmp(argv[1], "se") == 0 || strcmp(argv[1], "sd") == 0)) {
        FILE *in = fopen(argv[2], "rb");
        FILE *out = fopen(argv[3], "wb+x");     // "x": must not exist yet
        if (!in || !out) {
            fprintf(stderr, "can't open %s or %s\n", argv[2], argv[3]);
            return 1;
        }
        int error;
        YabguResult r = yabgu_crypt_stream(in, out, argv[4], argv[5], argv[1][1] == 'd', onProgress, &w, &error);
        fclose(in);
        fclose(out);
        if (r != YABGU_OK) remove(argv[3]);
        return report(r, error, 0);
    }

    if (argc == 3 && strcmp(argv[1], "scan") == 0) {
        static char seed[YABGU_MAX_SEED_DIGITS + 8], key[8192];
        setvbuf(stdin, NULL, _IONBF, 0);   // so no hidden copy of the seed and key stays in stdin's buffer
        if (!fgets(seed, sizeof(seed), stdin) || !fgets(key, sizeof(key), stdin)) return 1;
        char *out = NULL;
        if (yabgu_output_name(argv[2], 0, &out) != YABGU_OK) return 1;
        int error, deleteError;
        YabguResult r = yabgu_crypt_file(argv[2], out, seed, key, 0, NULL, NULL, &error, &deleteError);
        free(out);
        yabgu_wipe(seed, sizeof(seed));
        yabgu_wipe(key, sizeof(key));
        report(r, error, deleteError);
        printf("Please press enter to exit...\n");
        fflush(stdout);
        int c;
        while ((c = getchar()) != '\n' && c != EOF);
        return 0;
    }

    fprintf(stderr, "usage: see the top of tests/driver.c\n");
    return 1;
}
