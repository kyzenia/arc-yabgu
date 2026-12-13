# Yabgu: Custom File Encryption Tool

A small app that encrypts and decrypts files with a seed and a key, on Linux, Windows, macOS and Android. At its heart is a pen-and-paper idea: shuffle the 256 byte values into tables, and let the key pick the table for each byte. Version 3 keeps that idea and wraps it in modern protection. Written in C.

> [!WARNING]
> **Yabgu is a hobby cipher.** It hasn't been reviewed by cryptographers, so don't rely on it for anything your safety depends on. See [Security](#security) for details.

## Read this before you use it

- **Yabgu deletes the original file after a successful run.** Encrypting `notes.txt` leaves only `notes.txt.yabgu`, and decrypting `notes.txt.yabgu` leaves only `notes.txt`. Work on a copy until you're used to how it works.
- **There is no password recovery.** You need the exact **seed and key** you used. If you forget either one, the data cannot be recovered.
- **A wrong seed or key does not produce an error.** Decryption "succeeds" and gives you a garbage file, and the `.yabgu` file is deleted. If this happens, you can undo it: encrypt the garbage file again using the *same wrong* seed and key, and you get the original `.yabgu` file back. Yabgu keeps the seed and key in their fields and picks the new file for you, so pressing Encrypt right away does it. This only works if you haven't changed what you typed.
- **Existing files are never overwritten.** If the new file's name is already taken, Yabgu says so and changes nothing.
- **Cancelling is safe.** The half-made new file is removed and the original stays as it was. The original is only deleted once the new file is safely on the disk.
- **Big files take a little while.** Every byte is mixed 15 times, using all your CPU cores at once. On a 4-core computer Yabgu does about 20 MB per second (under a minute per GB), slower with fewer cores. A progress bar shows how far it is.
- **Files are not compatible** with v2.0 or earlier, or with the Python version.

## Download

Everything is on this repository's [Releases](https://github.com/kyzenia/arc-yabgu/releases) page.

- **Windows (10 or 11):** `yabgu-windows-x86_64.exe`. It's a single file: save it anywhere and run it. Nothing gets installed and it needs no other files. Windows may show a SmartScreen or antivirus warning, because the program is unsigned and it encrypts and deletes files: choose "More info", then "Run anyway".
- **Linux:** `yabgu-linux-x86_64`. It needs GTK 4, which most desktops already have (otherwise: `sudo apt install libgtk-4-1` or `sudo dnf install gtk4`). Make it executable with `chmod +x yabgu-linux-x86_64`, then run it. To add Yabgu to your app menu (with its icon in the dock), open its menu (☰) and choose **Add to App Menu**, or run `./yabgu-linux-x86_64 --install`. That copies it to `~/.local/bin/yabgu` and adds a menu entry and icons in `~/.local/share`, for you only; afterwards you can delete the downloaded file. **Remove from App Menu** (or `yabgu --uninstall`) takes it all away again. It also makes `.yabgu` files a file type of their own, with the Y as icon, that opens in Yabgu. It was built on Ubuntu 24.04, so on older systems, build it from source instead.
- **macOS:** `yabgu-macos.zip`. Open it to get `Yabgu.app`, and move that to your Applications folder. It runs on macOS 11 (Big Sur) or newer, on Apple silicon and Intel Macs. See [Opening Yabgu on a Mac](#opening-yabgu-on-a-mac) below: macOS asks you to allow it once.
- **Android:** `yabgu-android.apk`. See [android/README.md](android/README.md).

Every file is built from this source by GitHub Actions, with an attestation you can check: `gh attestation verify <file> --repo kyzenia/arc-yabgu`.

### Opening Yabgu on a Mac

Yabgu isn't signed with a paid Apple developer account, so the first time you open it, macOS says it can't check it for malware. To open it anyway, once:

1. Double-click `Yabgu.app`. When macOS says it can't verify Yabgu, click **Done** (not "Move to Trash").
2. Open **System Settings** > **Privacy & Security**, scroll down to **Security**, and click **Open Anyway** next to the line about Yabgu. (The button is there for about an hour after step 1.)
3. Enter your Mac's password and click **Open**.

From then on Yabgu opens like any other app. A new version needs the same steps again. If you'd rather check what you're running, build it yourself (below): an app you build on your own Mac opens without these steps.

The first time Yabgu works on a file in your Desktop, Documents or Downloads folder (or on an external or network drive), macOS asks whether Yabgu may use that folder. It needs to, because it saves the new file next to the original and then deletes the original.

## Build from source

On Linux you need a C compiler and GTK 4; on Windows, only a C compiler. The Argon2 and BLAKE2b code Yabgu uses is included in `argon2/`.

```sh
# Linux (Debian, Ubuntu)
sudo apt install gcc pkg-config libgtk-4-dev
sh build.sh                     # makes ./yabgu

# Linux (Fedora)
sudo dnf install gcc pkgconf gtk4-devel
sh build.sh
```

On Windows, install [MSYS2](https://www.msys2.org) and use its "MSYS2 UCRT64" shell. Or build the Windows version on Linux with MinGW-w64, as the release does:

```sh
# Windows, in the MSYS2 UCRT64 shell
pacman -S mingw-w64-ucrt-x86_64-gcc
sh build.sh                     # makes yabgu.exe, a single file that runs on its own

# Linux (Debian, Ubuntu), for Windows
sudo apt install gcc-mingw-w64-x86-64
CC=x86_64-w64-mingw32-gcc sh build.sh
```

On a Mac you only need Apple's command line tools (`xcode-select --install`), not GTK:

```sh
sh build-mac.sh                 # makes build/Yabgu.app and dist/yabgu-macos.zip
```

## Usage

1. Drop a file on the window, or press **Choose File**. You can also start Yabgu with a file's path, like `./yabgu-linux-x86_64 notes.txt`, or on Windows drop a file onto the .exe. On a Mac you can also drop a file on Yabgu in the Dock, or right-click it in the Finder and choose **Open With** > **Yabgu**.
2. Enter your seed and key:
   - **The seed** is a whole number of any length, up to 4000 digits, optionally with a minus sign. Every digit counts, leading zeros too, so `0007` and `7` are different seeds.
   - **The key** is numbers separated by dots, like `987.1.242.43.67`: up to 256 numbers of up to 18 digits each. Each number picks a table, so `2026` is a single table and `2.0.2.6` is four. Here leading zeros don't count, so `07` is the same as `7`.
3. Press **Encrypt** or **Decrypt**. Yabgu first stretches your seed and key (about half a second), then mixes the file. You can press **Cancel** at any time.
4. The new file is saved next to the original, and the original is deleted.

Use **at least 20 random digits** across the seed and key. Short or predictable ones (birthdays, years, `1234`) can be found by trying them all.

On Android you choose where the new file goes; see [android/README.md](android/README.md).

### Files

- Encrypting `name` creates `name.yabgu`.
- Decrypting only accepts files ending in `.yabgu`, and removes that suffix for the output name.
- Any file type and any size works. Yabgu reads the file a few MB at a time, so it needs about 350 MB of memory whatever the file's size.
- On Linux and macOS, new files are readable only by you. On a Mac, `.yabgu` files show Yabgu's icon in the Finder, and the new file is flushed all the way to the disk (`F_FULLFSYNC`) before the original is deleted.
- You can encrypt a file several times, with different seeds and keys (`name.yabgu.yabgu` and so on), then decrypt in reverse order.
- Linux, Windows, macOS and Android all give the same encrypted file, so you can encrypt on one and decrypt on another.

### Privacy

- Yabgu never uses the internet and never saves your seed or key. It has no saved settings.
- The seed and key fields hide what you type (the eye button shows it), and hidden text can't be copied out of them. A seed or key you copy after showing it is removed from the clipboard after 30 seconds, and when you close Yabgu, unless you have copied something else since. On a Mac it also stays on that Mac (no Universal Clipboard) and carries the "concealed" and "transient" marks that many Mac clipboard managers (Maccy, for one) use to skip passwords.
- Yabgu wipes its own copies of the seed, the key, everything made from them and the pieces of your file it held from memory after every run.

## How it works

1. **Stretching:** Argon2id turns the seed and key into 256 bits. It takes about half a second and 256 MB of memory on purpose, so every guess costs the same.
2. **Shuffle (the original idea):** each byte goes through the table of its key number, then through a second table (out of 100) picked by dice rolls drawn from the seed and key. The key keeps going along the whole file. All tables are shuffled by xoshiro256**, seeded through splitmix64.
3. **Diffusion:** rounds of shuffling and chaining every byte to its neighbours in both directions, through scrambled lookup tables. Every byte gets 15 rounds.
4. **Inside-out layout:** the first 64 bytes are the *head*, and the rest of the file is mixed in 4 KB blocks, so all your CPU cores can work at once and memory use stays small however big the file is. Encrypting goes like this:
   1. A fingerprint of everything after the head steers the mixing of the head.
   2. The mixed head steers 2 light rounds on every block.
   3. A fingerprint of those blocks steers another mixing of the head.
   4. 13 heavy rounds run on every block and on the head, steered only by the seed, the key and the block's number.

   Decrypting runs this backwards. Changing one byte anywhere changes the whole encrypted file, and changing one encrypted byte changes the whole decrypted file. To read even one block, the heavy rounds of every block have to be undone first, so checking a single guess of the seed and key costs a full decryption of the file (Rivest's "all-or-nothing" idea). The fingerprints are keyed BLAKE2b hashes and are never stored in the file.

Because everything comes from Yabgu's own code, the same seed and key give the same result on every platform and compiler, whatever the number of cores.

## Security

Yabgu is a hobby cipher. It hasn't been reviewed by cryptographers. Known limits:

- **It's only as strong as your seed and key.** Each guess costs Argon2id's half second, plus a full decryption of the file. On small files that extra part is tiny, so a long random seed and key are what really protect you.
- **The same file with the same seed and key always gives the same encrypted file,** and the size of the file shows.
- **The Argon2id salt is fixed** (a random one would break the undo trick above), so an attacker can precompute guesses for common seeds and keys once, for everyone.
- **No check value, on purpose.** Nothing detects a wrong key or a modified file: either one just decrypts to garbage, so a guesser gets no "wrong key" message.
- **Deleting the original doesn't erase it.** Its bytes can stay on the disk (especially on SSDs), in backups or in cloud sync. Keep sensitive files on an encrypted disk.
- **Yabgu can't hide from malware** running on your computer or phone.

If you need protection you can count on, use a vetted tool such as [age](https://age-encryption.org), GnuPG, or a library like libsodium.

## Tests

`tests/run_tests.sh` builds a small test program around the engine (`tests/driver.c`), runs about 460 checks against it, and compares it with `tests/reference.py`, a separate Python model of the whole format. You need GCC and Python 3 with `pip install argon2-cffi`.

```sh
bash tests/run_tests.sh
```

`android/tests/run_engine_tests.sh` runs the same suite on the engine exactly as the Android app builds it, for each phone chip (see [android/README.md](android/README.md)).

## What's where

- `yabgu_core.c`, `yabgu_core.h`: the engine (everything except the window), shared by every version.
- `yabgu_gui.c`: the window on Linux, made with GTK 4.
- `yabgu_win.c`, `yabgu_win.rc`, `yabgu_win.manifest`: the window on Windows, made with Windows' own controls, so Yabgu for Windows is a single .exe.
- `yabgu_mac.m`: the window on macOS, made with AppKit (Objective-C). `build-mac.sh` builds `Yabgu.app`.
- `icons/`: the app icon (the same Y as the Android app) and `make_icons.py`, which draws it.
- `android/`: the Android app.
- `argon2/`: the Argon2 and BLAKE2b reference code.
- `tests/`: the tests. `.github/workflows/macos.yml` also runs them on a Mac, and has the Mac app encrypt and decrypt a file and check it against `tests/reference.py`.

## Credits

- [Argon2](https://github.com/P-H-C/phc-winner-argon2) reference implementation (`argon2/`) by Daniel Dinu, Dmitry Khovratovich, Jean-Philippe Aumasson and Samuel Neves, under CC0 1.0 or Apache 2.0. Argon2 was designed by Alex Biryukov, Daniel Dinu and Dmitry Khovratovich.
- [BLAKE2b](https://www.blake2.net/) by Jean-Philippe Aumasson, Samuel Neves, Zooko Wilcox-O'Hearn and Christian Winnerlein, from the same reference code (`argon2/blake2/`).
- [xoshiro256**](https://prng.di.unimi.it/) by David Blackman and Sebastiano Vigna, and splitmix64 by Sebastiano Vigna, both public domain.
- The inside-out layout borrows Ron Rivest's all-or-nothing idea (1997) and the hash-encrypt-hash shape of wide-block modes such as HCTR2 and Adiantum.
- The Y in the icon is drawn from [Liberation Serif](https://github.com/liberationfonts/liberation-fonts) (SIL Open Font License).
- The Linux window uses [GTK](https://gtk.org) (LGPL).

## License

Released under the [MIT License](LICENSE). The `argon2/` folder keeps its own license.

Copyright (c) 2026 [kyzenia](https://github.com/kyzenia)
