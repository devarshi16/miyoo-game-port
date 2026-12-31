# Frame pacing, two-core rendering and on-device benchmarks

Findings from a native software-rendered game app (Rust, 360x280 scaled to 640x480) that shipped several public releases on Onion. All numbers come from one Miyoo Mini Plus on Linux 4.9.84, mostly at 1500 MHz with MainUI paused. They describe that workload; repeat the measurement on yours.

## Pace frames against the screen, not with sleeps

**Sleeps end on 10 ms ticks.** The kernel's timer resolution is 10 ms, so `sleep(3 ms)` took 3 to 13 ms (mean 8.2) and `sleep(13 ms)` took 13 to 23 ms (mean 18.2). A loop that sleeps out the rest of each frame by itself therefore turns 33 ms frames into 40 (25 FPS) and 17 ms frames into 20 (50 FPS), whatever the renderer costs. A game that sits at exactly 25 or 50 FPS with time to spare probably has this problem.

Three ways to end a frame, by what they gave:

| Method | Average | Gap between frames, 5th to 95th percentile |
| --- | --- | --- |
| Sleep out each frame | 25 FPS, wanted 30 | steady 40 ms |
| Count from when the frame was due, so the next one makes up a late wake-up | 30.3 FPS | 25 to 40 ms |
| Wait for the screen's refresh, every second one | 29.8 FPS | 33.3 to 33.8 ms |

- `FBIOPAN_DISPLAY` and `FBIO_WAITFORVSYNC` both wait for the real refresh: 300 calls came 16.758 ms apart, at about 0.1% CPU. Time a few pans at start-up and use this only when each takes roughly 12 to 21 ms; otherwise fall back to the schedule.
- The driver serves one waiter per refresh. Two threads that both pan or wait get every second refresh each (33.4 ms). If a presenter thread pans and the game loop also wants the refresh, let the second one share the first one's wait.
- A late frame should start the next one at once. Waiting for another refresh drops a game that needs 25 ms from 40 to 30 FPS.
- Work that never fits two refreshes looks better on every third one (even 20 FPS) than alternating between two and three.
- Test per game. Refresh waits made fixed 30 FPS animations even, but gave a 60 FPS racer no steadier frames and cost it 2 FPS, so that one kept the schedule.
- If a loop caps its time step (40 ms here), everything slower than 25 FPS plays in slow motion as well as choppy. Raise the cap for things that are only watched; for a simulation, use substeps or accept and document the slowdown.

## Use the second core on purpose

Linux 4.9 tends to wake a worker on the core that woke it, and the 100 Hz tick balances too slowly to fix that within a frame. The same code took 64.3 ms on one core, **60.6 ms on two threads without pinning and 40.1 ms with them pinned** to CPU 0 and CPU 1.

- Keep one persistent worker and pin both threads with `sched_setaffinity`. Do not start threads every frame.
- Split a pass into several stripes and hand them out alternately (four stripes for two cores), because the upper and lower half of a picture rarely cost the same.
- Pin the thread that copies to the framebuffer and waits for the refresh to core 1. Before that the kernel woke it on the game's core and every frame lost about 5 ms.
- Keep switches for "single core" and "unpinned", so a regression can be traced to scheduling.

## Present cheaply

- Do scaling, 180° rotation and the RGBA to BGRA swap in one pass into a cached buffer, with rotation folded into precomputed x and y tables. Then copy that buffer to the uncached framebuffer in one contiguous write.
- When scaling up vertically, output rows that repeat a source row can be copied from the row above.
- Hand frames to the presenter through a one-slot mailbox with a recycled buffer: a newer frame replaces an unshown one and nothing is allocated per frame.
- Check colours on the device's framebuffer. Text and panels drawn by a separate path had red and blue swapped while the rest of the picture was right.
- With Rust or another FFI on musl, `off_t` is 64-bit even on 32-bit ARM. Declaring `mmap`'s offset as pointer-sized leaves half of it undefined, and `mmap` then fails depending on the caller.

## Make it faster without changing the picture

Look for work that is repeated although its input did not change. These kept output identical, checked by comparing frames byte for byte before and after:

- Redo lighting and grading only in 4x4 or 8x8 tiles that differ from the last frame: 40.2 to 24.7 ms in one scene.
- When the camera scrolls, move last frame's shadow and light results along and recompute only the tiles that came into view or changed.
- Precompute what depends only on the map (water cell coordinates, projected points, light ray paths) during loading.
- Reject by depth before expensive shading, compare squared distances, and skip buffers no later pass reads.
- Pack per-pixel structures (16 to 12 bytes helped) and keep small lookup tables inside the L1 cache.
- Update slow ambient motion such as wind in grass 8 times a second instead of every frame. This one does change the picture slightly; compare it by eye.

Run a control scene the change should not affect. One fix sped up its target but slowed the control by 3.4 ms, which only the control showed. Record experiments that gave nothing and take them out.

## Keep the content, make the extras optional

Do not cut enemies, levels or rules to reach a frame rate. Put costly visual extras behind named graphics settings that are off by default on the Miyoo and that the player can turn on. In a tower-defence game this meant drawing swaying scenery, water and clouds into the map once at load, and leaving out idle breathing, ground marks and evening light. Together with same-picture speed-ups it took the later waves from 40-59 ms to 19-42 ms with the same content; with every extra switched on they stayed at 36-55 ms. An upgrade from an older settings file must also get the device's defaults for the new switches.

Watch memory when switching scenes. With 1 to 3 MB free, loading a scene while the old one was still held made the device swap to the SD card: 4.5 s. Freeing the old scene first, building only the views it uses and speeding up the map build brought that to 1.1 s. Log `VmHWM` and `VmSwap` from `/proc/<pid>/status` with every benchmark.

## Benchmark protocol

1. **Measure on the device.** Desktop times were 12 to 45 times lower and the ratio differed by workload. A script-cost estimate based on assumptions was about 5 times too low.
2. **Control the clock and the menu.** Runs over SSH with MainUI active and the `ondemand` governor at 400 MHz showed 17 to 48 FPS for games that ran at 50 with MainUI paused and a fixed clock. Record governor, clock and MainUI state next to every number, and report the stock clock too.
3. **Compare old and new builds in the same session**, at least two rounds, with fixed input and seed. Report average, 95th percentile, worst frame, loading time and peak memory. Treat differences smaller than the spread between rounds as noise.
4. **Measure the late game.** Wave 1 looked unchanged against the old release while most later waves had grown to 40-59 ms.
5. **Then measure the real app on the screen with sound on.** An offline benchmark leaves out the framebuffer copy, the refresh and audio.
6. **Leave nothing behind.** Use [`scripts/device_run.sh`](../scripts/device_run.sh), which pauses the menu, sets a clock, runs detached and always restores. Compare checksums of the installed app and saves before and after.

`device_run.sh` is new and generic: it follows the procedure used for the results above, and was tested on a simulated device tree and tried on one Miyoo Mini Plus with Onion 4.3.1-1 (normal run, detached run after disconnecting, failing command, `TERM`). Try it with a harmless command first on any other device or version. It logs the clock that `cpuclock` reports, because `scaling_cur_freq` stays at 1200000 when overclocked.
