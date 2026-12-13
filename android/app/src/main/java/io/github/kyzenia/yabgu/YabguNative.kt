package io.github.kyzenia.yabgu

/** Yabgu's engine (yabgu_core.c at the root of the repo), built into the app. */
object YabguNative {
    init {
        System.loadLibrary("yabgu")
    }

    // The same numbers as YabguResult in yabgu_core.h.
    const val OK = 0
    const val BAD_SEED = 1
    const val BAD_KEY = 2
    const val NOT_YABGU = 3
    const val NO_INPUT = 4
    const val NOT_A_FILE = 5
    const val OUTPUT_EXISTS = 6
    const val NO_OUTPUT = 7
    const val READ_FAILED = 8
    const val WRITE_FAILED = 9
    const val NO_MEMORY = 10
    const val KDF_FAILED = 11
    const val CANCELLED = 12
    /** One of the files can't be moved around in (a stream): copy it first. */
    const val NOT_SEEKABLE = 100

    // YabguStage
    const val STRETCHING = 0
    const val MIXING = 1

    /** Hears how far along a run is; returns true to stop it. Called on the run's thread. */
    fun interface Progress {
        fun onProgress(stage: Int, permille: Int): Boolean
    }

    /** The same rules the engine uses (spaces around are ignored); returns [OK], [BAD_SEED] or [BAD_KEY]. */
    external fun checkSeed(seed: ByteArray): Int
    external fun checkKey(key: ByteArray): Int

    /**
     * Encrypts or decrypts the file open as [inFd] into the empty file open
     * for reading and writing as [outFd], exactly like the desktop version.
     * Returns one of the codes above; [error] (1 int) gets the system's error
     * number. The new file is saved to the disk (fsync) on success. On any
     * failure the caller deletes the new file. Takes about a second, plus
     * about as long as the desktop version per megabyte.
     */
    external fun crypt(
        inFd: Int,
        outFd: Int,
        seed: ByteArray,
        key: ByteArray,
        decrypt: Boolean,
        progress: Progress,
        error: IntArray,
    ): Int
}
