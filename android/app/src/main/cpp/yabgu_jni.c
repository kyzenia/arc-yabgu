// yabgu_jni.c
// Connects the Android app (YabguNative.kt) to Yabgu's engine (yabgu_core.h
// at the root of the repo). The app opens the files through Android's file
// picker and hands their file descriptors over.

#include <jni.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "yabgu_core.h"

#define NOT_SEEKABLE 100     // the app copies the file to its own storage first

// One run at a time: each one takes about 350 MB.
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

// Copies a Java byte array into memory that can be wiped afterwards, with a
// NUL after it so the seed and key can be read as C strings.
static char *copyIn(JNIEnv *env, jbyteArray a, size_t *len) {
    *len = (size_t)(*env)->GetArrayLength(env, a);
    char *p = malloc(*len + 1);
    if (p) {
        (*env)->GetByteArrayRegion(env, a, 0, (jsize)*len, (jbyte *)p);
        p[*len] = '\0';
    }
    return p;
}

static void freeWiped(char *p, size_t len) {
    if (!p) return;
    yabgu_wipe(p, len + 1);
    free(p);
}

static jint check(JNIEnv *env, jbyteArray text, int key) {
    size_t len;
    char *s = copyIn(env, text, &len);
    jint r;
    if (!s) r = YABGU_NO_MEMORY;
    else if (strlen(s) != len) r = key ? YABGU_BAD_KEY : YABGU_BAD_SEED;   // a NUL inside
    else r = key ? yabgu_check_key(s) : yabgu_check_seed(s);
    freeWiped(s, len);
    return r;
}

JNIEXPORT jint JNICALL
Java_io_github_kyzenia_yabgu_YabguNative_checkSeed(JNIEnv *env, jobject self, jbyteArray seed) {
    (void)self;
    return check(env, seed, 0);
}

JNIEXPORT jint JNICALL
Java_io_github_kyzenia_yabgu_YabguNative_checkKey(JNIEnv *env, jobject self, jbyteArray key) {
    (void)self;
    return check(env, key, 1);
}

// The engine can only work on a regular file it can move around in.
static int seekable(int fd) {
    struct stat st;
    return fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && lseek(fd, 0, SEEK_CUR) >= 0;
}

typedef struct {
    JNIEnv *env;
    jobject listener;
    jmethodID onProgress;
} Listener;

// Called by the engine on this same thread: hands the progress to Kotlin,
// which answers whether to stop.
static int onProgress(void *user, YabguStage stage, double fraction) {
    Listener *l = user;
    JNIEnv *env = l->env;
    jboolean stop = (*env)->CallBooleanMethod(env, l->listener, l->onProgress, (jint)stage,
                                              (jint)(fraction * 1000));
    if ((*env)->ExceptionCheck(env)) {      // no other JNI call may run while one is pending
        (*env)->ExceptionClear(env);
        return 1;
    }
    return stop ? 1 : 0;
}

// Encrypts or decrypts the file open as inFd into the empty file open (for
// reading and writing) as outFd. Returns YabguResult's code, or NOT_SEEKABLE;
// error[0] gets the system's error number. The caller closes both and, on
// failure, deletes the new file.
JNIEXPORT jint JNICALL
Java_io_github_kyzenia_yabgu_YabguNative_crypt(JNIEnv *env, jobject self, jint inFd, jint outFd,
                                               jbyteArray seed, jbyteArray key, jboolean decrypt,
                                               jobject listener, jintArray error) {
    (void)self;
    int err = 0;
    jint r;
    size_t seedLen, keyLen;
    char *s = copyIn(env, seed, &seedLen);
    char *k = copyIn(env, key, &keyLen);
    FILE *in = NULL, *out = NULL;
    Listener l = { env, listener, NULL };
    jclass type = (*env)->GetObjectClass(env, listener);
    if (type) l.onProgress = (*env)->GetMethodID(env, type, "onProgress", "(II)Z");

    if (!s || !k) {
        r = YABGU_NO_MEMORY;
    } else if (strlen(s) != seedLen || strlen(k) != keyLen) {
        r = (strlen(s) != seedLen) ? YABGU_BAD_SEED : YABGU_BAD_KEY;   // a NUL inside
    } else if (!l.onProgress) {
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
        r = YABGU_NO_MEMORY;
    } else if (!seekable(inFd) || !seekable(outFd)) {
        r = NOT_SEEKABLE;
    } else {
        // The engine works on its own copies of the descriptors, so closing
        // them never closes the app's.
        int inCopy = dup(inFd), outCopy = dup(outFd);
        if (inCopy >= 0) in = fdopen(inCopy, "rb");
        if (outCopy >= 0) out = fdopen(outCopy, "r+b");
        if (!in || !out) {
            err = errno;
            r = !in ? YABGU_READ_FAILED : YABGU_WRITE_FAILED;
            if (!in && inCopy >= 0) close(inCopy);
            if (!out && outCopy >= 0) close(outCopy);
        } else {
            pthread_mutex_lock(&lock);
            r = yabgu_crypt_stream(in, out, s, k, decrypt ? 1 : 0, onProgress, &l, &err);
            pthread_mutex_unlock(&lock);
        }
        if (in) fclose(in);
        if (out && fclose(out) != 0 && r == YABGU_OK) {
            err = errno;
            r = YABGU_WRITE_FAILED;
        }
    }

    freeWiped(s, seedLen);
    freeWiped(k, keyLen);
    if ((*env)->GetArrayLength(env, error) > 0) {
        jint e = err;
        (*env)->SetIntArrayRegion(env, error, 0, 1, &e);
    }
    return r;
}
