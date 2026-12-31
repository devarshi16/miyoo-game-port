# Packaging, updates and release checks

Lessons from shipping and updating a public Onion app over several versions. They apply to a native game or a port; the owner decides whether anything is published.

## App or Port

| | Ports entry | Apps entry |
| --- | --- | --- |
| Folder | `Roms/PORTS/Games/<dir>` plus a `.port` shortcut | `App/<Name>` |
| Metadata | `.port` file | `config.json` with `label`, `icon`, `launch`, `description` |
| After copying to the card | the player may need Onion's "~Refresh roms" | shows up in the Apps menu |
| Data guard, `KillAudioserver`, `PerformanceMode` | handled by Onion's launcher | your `launch.sh` must do it |

Bring-your-own-data games fit Ports. A self-contained game or a launcher with its own library fits Apps. See `templates/onionos/app/` for a minimal Apps entry.

Moving from one to the other needs a migration script that runs once: move saves and player content, never overwrite anything at the destination, keep the old folder if something would clash, and remove the old shortcut together with `Shortcuts_cache6.db` so Onion rebuilds its list.

## Build for the device without a Miyoo sysroot

- A static musl build avoids the glibc 2.28 limit: `RUSTFLAGS="-C target-cpu=cortex-a7 -C target-feature=+neon,+vfp4" cargo zigbuild --release --target armv7-unknown-linux-musleabihf`.
- A small C helper that must link the device's glibc can use `zig cc -target arm-linux-gnueabihf.2.23 -mcpu=cortex_a7`.
- For HTTPS, calling the device's `curl` avoids shipping a TLS library, but bring a CA bundle and pass it explicitly. Do not turn certificate checks off.

## The SD card is FAT, and power can go at any time

- FAT has no Unix permissions or symlinks. A zip copied by a player still works without `chmod`.
- A rename over an existing file is not atomic, and data written since the last `sync` may come back empty or cut short. Do not design an installer around "write temp, rename" alone.
- Copy, `sync`, verify checksums, and only then delete the source. Write each state marker after the data it describes, and `sync` between them.
- With 32 KB clusters many small files take far more room than their size. One 4 MB update needed about 14 MB free. Handle a full card by keeping the old version.

## Updating an installed app safely

A design that survived 1,683 simulated single power cuts and 16,058 double ones without a broken install (the earlier version, which moved files one by one, left 64 of 146 states broken). A real power cut on a device was not tested.

1. Download, then check size, hash and a **signature** against a public key inside the app. Unpack only the app's own folder and refuse paths that leave it. Never unpack into saves or player content.
2. **Freeze the file Onion starts.** `launch.sh` and `config.json` cannot be swapped safely, so make `launch.sh` a tiny script that finds a complete `start.sh` (in the app folder, or in the backup or staged copy) and never replace those two again. All real logic goes in `start.sh`.
3. `start.sh` checks the staged files against a checksum list, copies the old version to a backup, copies the new one in, and checks again.
4. Run the new version on trial. The app writes an "it works" marker after some seconds of frames or a clean exit. Without it, the next start puts the old version back and does not offer the failed one again by itself.
5. A shell script that may be replaced while it runs must be functions plus one call on the last line, so the shell has read all of it first. Checking for that exact last line also shows whether the file is complete.
6. Show what is happening. Copying took 16 to 18 s, and without a message it looked like a hang.

Test it by copying the folder after every file-changing system call, also with unsynced files empty or cut in half, and starting again from each copy. Break the script on purpose (remove a `sync`, swap two markers) and confirm that the test fails.

Updaters on players' devices cannot be fixed afterwards: the first hop always runs the **old** version's updater. Test that hop with the exact public zip. Players on a bad release only get out through a higher version number.

## Checks that caught real release bugs

- **Install the public zip on a clean device state**, with no saves, settings or cached config. One release worked on the developer's device but shipped without its server address; only fresh installs were broken. Put required build settings in the packaging script and make it refuse a build without them.
- **Compare the packaged binary's version** with the version being released. An app that reports an older version offers the same update forever.
- **Scan the strings of every packaged file**, binaries included, for developer paths, names, keys, internal text and third-party trademarks, and refuse to write the zip on a hit.
- **Check the git history as well as the files.** Commit messages, author addresses, tags and deleted files stay public. Use a GitHub noreply address, and run `scripts/check_release.py` before every push. If something did get out, rewriting history is not a full removal: pull request refs, forks and caches keep the old commits, so treat a leaked key as lost and replace it.
- Fix timestamps and file order so that the same source gives the same zip. The practice package and the published one can then be compared by hash.
- Try an old save on the new version, and state which older versions were tested.
- Keep first changelog lines short if a small update window shows them, and check how much fits.
- If games or content are made by a newer version, store the engine level they need. An older app can then say "please update" instead of failing in the middle of a script.
