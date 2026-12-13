# Yabgu for Android

Yabgu v3 on a phone: one screen where you choose a file, enter your seed and
key, and tap Encrypt or Decrypt. It speaks exactly the same format as the PC
version, so a file encrypted on the phone decrypts on the PC and the other way
around. Chaining and the revive trick work the same way too.

It runs the same C engine as the PC version (`yabgu_core.c` at the top of this
repository), built with the Android NDK, so the two can't drift apart.

## Using it

1. Tap **Choose file** and pick the file.
2. Enter your seed and key, with the same rules as the PC version.
3. Tap Encrypt or Decrypt, then choose where to save the new file. Yabgu
   suggests the right name (`name.yabgu` when encrypting, the name without
   `.yabgu` when decrypting).
4. A progress bar shows how far it is, and Cancel stops it. Once the new file
   is safely saved, Yabgu deletes the original and picks the new file, so you
   can go on with it.

If you save the new file to a cloud drive (or anywhere Android can't write
to directly), Yabgu works on a private copy and keeps the original, because
the cloud app may still be uploading the new file. Delete the original
yourself once the new file is safe.

Like the PC version, it never says whether a seed or key is wrong. Decrypting
with a wrong one gives a garbage file, and encrypting that file again with
the same wrong seed and key gives back the encrypted file. The seed and key
stay in their fields and the new file is picked for you, so tapping Encrypt
right away does it.

The screen uses Google's Material 3 design in steel gray, with light and dark
modes, like Bilge.

**Privacy:** the app asks for no permissions, so it can't use the internet,
and it can only reach the files you pick. It hides its screen from
screenshots and the recent apps view, and asks the keyboard not to learn what
you type in the seed and key fields. The seed and key are never put in
Android's saved app state, and the C core wipes them, everything made from
them and the pieces of your file it held from memory after every run. It
needs about 350 MB of free memory while it works, for Argon2id and the file.

Known limits:

- The seed and key fields keep what you typed until you close the app, and
  Android's text fields and strings can't be wiped reliably.
- A keyboard may ignore the "don't learn" request, and it can always see
  what you type. Use one you trust.
- Deleting a file doesn't erase it from the phone's storage, and a cloud
  drive may keep old versions.
- Stay in the app while it works on a big file (it keeps the screen on):
  Android may stop apps in the background. If that happens, the original is
  kept, and the half-made new file stays behind for you to delete.
- Test builds are debug builds. For everyday use, install the signed APK
  from the Releases page.

## Building

The app builds Yabgu's engine from the top of this repository
(`../yabgu_core.c` and `../argon2/`), so keep the `android` folder where it
is, inside the repository.

- **Android Studio:** open the `android` folder, let it install what it asks
  for (the NDK and CMake), then Build > Generate App Bundles or APKs >
  Generate APKs.
- **Command line**, with the Android SDK installed: `sh gradlew assembleDebug`
  in the `android` folder (Windows: `gradlew.bat assembleDebug`). The APK ends
  up in `app/build/outputs/apk/debug/`.

It needs Android 7.0 or newer, and builds for 64-bit and 32-bit ARM phones and
the x86_64 emulator.

## Tests

The app and the PC version share one engine, so Yabgu's own test suite
(`../tests/run_tests.sh`) covers the cipher. To run that suite on the engine
exactly as the app builds it, for each phone chip, without a phone:

```
bash android/tests/run_engine_tests.sh
```

It needs Linux, the Android NDK, `qemu-user-static` and the suite's own needs
(Python 3 with `argon2-cffi`). The 32-bit ARM run is slow under qemu; add
`arm64`, `armv7` or `x86_64` to run one chip only.

## How it's put together

- `app/src/main/cpp/yabgu_jni.c` connects the engine (`../yabgu_core.h`) to
  the app.
- `app/src/main/java/.../YabguNative.kt` is the app's side of that.
- `app/src/main/java/.../MainActivity.kt` is the screen.

## Credits

- Yabgu's own credits (Argon2, BLAKE2b, xoshiro256**, splitmix64): see the main [README](../README.md).
- [Material Components for Android](https://github.com/material-components/material-components-android)
  and AndroidX by Google, under Apache 2.0.
- Button icons from [Material Icons](https://github.com/google/material-design-icons)
  by Google, under Apache 2.0.
- The Y in the app icon is drawn from Liberation Serif (SIL Open Font
  License), the free metric twin of Times New Roman.

## License

MIT, like the rest of Yabgu. See [LICENSE](../LICENSE). Argon2 keeps its own
license (`../argon2/LICENSE`).
