# The engine calls Progress.onProgress() by name from C (yabgu_jni.c), so the
# release build must not rename it.
-keep interface io.github.kyzenia.yabgu.YabguNative$Progress { *; }
