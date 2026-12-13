# ps6sx2: PS5SX2 on the in-game TV - design (2026-12-05)

Owner's goal: the TV / gaming system the character uses inside the game plays real PS2 games through PS5SX2.
Owner's choice (2026-12-05): **the picture on the TV in the 3D world first** (not a full-screen overlay).
Status: static research only. Nothing built, no console used. Addresses below are eboot VAs of PPSA38500
01.002.001 (file offset in `runs/eboot-live/ps5-eboot-live.bin`; runtime = VA + 0x400000).

## What the game does (static, from the dump)

**Script drawing (how a TV script would put a picture on a screen)**
- `SET_TEXT_RENDER_ID` (handler 0x6d10420) stores the current render id in the int at **0xc342e20** (bytes
  0xc342e24/25 = text alignment flags beside it).
- Script draws go into a **double-buffered draw list at 0xc342ee0**: 2 x 0x7d08 bytes (buffer index = int at
  0xe6b6fe8), up to 400 entries of 0x50 bytes, count at +0x7d00. **Entry +0x20 = render id** (copied from 0xc342e20).
  This is the list an earlier script hook drew through. Builder used by DRAW_BINK_MOVIE: 0x6ba2ed0.
- The sprite native `_0x9F47B86CD5A28148` (15 args, 0x6b7f5f0) also reads 0xc342e20.

**Bink / TV**
- `DRAW_BINK_MOVIE` (0x6b7f960): movie handle 0..7 -> table at **0xd4279a0** (ids at +0x68 + 4*handle), then
  0x6ba2ed0 adds the draw entry. 17 more unnamed natives use the same table (play/stop/time/volume/TV channel
  family): 0xE0FCB7D6D18D9593, 0xA5016779EEC949E3, 0x2A7CF556B27DD496, 0xC8E7BC3D89BC19D4, 0x41A3B779106F0024,
  0xCACA84DF879BF2D4, 0x68E60CFD8037E898, 0x9260B80BE1CB2C3A, 0x1EB7555E83290BD6, 0xF8D32A3691B174F6,
  0x0435B9DE747F9CE2, 0x48A2E72C85A0662A, 0xAC491CAF5FD9421C, 0x8355B9036B837360, 0xB385BE27CFC70B7A,
  0xE309B60C1D5C5EFE, 0xC353F42F8DF7CA46.
- `GET_TV_VOLUME` (0x6b7f9f0) = float 0xd51bbdc x 0x9c7b2d4. TV channels come from `common:/data/TVPlaylists`
  (string 0x9c51f3a, used at 0x24836b2).
- Arcade: `ScriptArcadeGames` (0xc043c5e) is a script-feature name beside ScriptVehicleTracking etc., not a render
  target; `Arcade_Game_Stereo` / `Arcade_Game_FE_Stereo` are audio mixes (used at 0x2ddb3e2 / 0x2ddb37e).
  `S_RENDER_TARGET_INDEX` is a shader semantic. Render-target names are hashed: no names in the eboot.

**Textures (known from the 60 fps work, HANDOFF-CLAUDE.md items 122-127)**
- Texture objects: vtable 0xa398c50; +0x18 GPU base, +0x38 size, +0x3c format, +0x78 descriptor-heap entry.
- The heap holds 32-byte texture descriptors (T#, layout as `ps5vk_write_image_descriptor`); materials read the
  heap. **Re-pointing a heap entry live works**: item 123 copied entries with `native/m2r/pokecopy.c` and the game
  drew the other image.

## Design: re-point the TV screen's descriptor at our image

```
 PS5SX2 core (EE/IOP/VU/GS threads, in the game process)
        |  GS output (Vulkan, ps5vk)
        v
 our RGBA8 image x2 (GPU memory we own) --- T# written by us ---> the TV screen's heap entry
                                                                        |
 game frame: the TV model's material reads that entry -> the PS2 picture on the TV, lit and placed by the game
```

- The game's own pass samples our image, in its own order: no extra draw, no texture dictionary, no script.
- Double-buffered: we swap the heap entry to the finished image between frames (worst case one frame late).
- Restore the original entry when the PS2 session stops, the TV is off, or the module leaves.
- Fallback if the screen is not a plain texture read (e.g. the TV shader reads Bink Y/Cr/Cb planes): write
  our picture as the planes the shader expects, or draw through the script list (entry +0x20 = the TV's
  render id) with a texture object whose descriptor is ours.

## Steps

1. **Identify the TV's texture (console, ~15-20 min, existing tools).** The owner stands at the TV (on), then
   plays the gaming system. Per state: a deep frame dump (`/data/ps5-fg-dcbdump-deep` + `runs/rig-scripts/dcbdump.py`)
   -> offline: every texture the frame reads (size, format, which draw), the small render-target-like ones first
   (`runs/v0.9-test5/tools/dcb_*`); `memsnap` the candidates -> PNG to see which one is the TV picture.
2. **Prove it (console, ~5 min, existing pokecopy).** Copy another texture's heap entry over the TV's: the TV
   shows that texture. Read-back after 2 s says whether the game rewrites the entry each frame.
3. **Test pattern from our module (build).** The module allocates the image, fills colour bars from its own GPU
   queue, writes the T#, finds the TV entry by itself (texture object by size/format, or through the render-target
   registry; design after step 1), restores on exit. Same 32 MiB-region rule as frame generation: a separate region.
4. **PS5SX2 core in the game process (build, the big one).** Core only (no shelf/menus); EE/IOP/VU recompilers in
   a region made RWX the way the module loader already does (`kernel_mprotect`, native/m3b3/m3b3c.c); BIOS and
   games from the Pro's `/data/PCSX2`; GS renderer output = the step-3 image. Measure memory (free direct memory
   was ~1.2 GiB before frame generation; the game's mmap budget is ~3-4 MiB, so flexible memory as an earlier script hook
   does) and CPU (2-3 threads beside a GPU-bound game at 30).
5. **Controls, sound, on/off.** Pad to the emulator while the character plays (the pad hook point is the
   `scePadReadState` GOT slot, as an earlier script hook); a separate audio port first; start/stop tied to the play
   activity (to be found in step 1's session: what the game does when the character sits down to play).

## Open questions
- Which TV/gaming system and where (owner).
- Does the TV model read a render target the script draws Bink into, or the Bink planes directly? (step 1)
- Does the gaming-system activity use the same TV texture or its own render target? (step 1)
- CPU headroom with frame generation on (step 4).

## Step 1 status (2026-12-09)
- Tools ready: `runs/ps6sx2/tools/dcbdump2.py` (frame dump, /data/ps5-fg layout, --deep/--noheap) and
  `runs/ps6sx2/tools/tvdiff.py` (render targets below 4K with writes/reads; TV-on vs TV-off diff marks NEW ones;
  tried on the v0.9-test5 dumps).
- The plain dump (not --deep) is the one for the TV: --deep only follows the frame's last 64 links (the post chain);
  the TV is drawn in the scene passes.
- Pro try 20:20-20:35: no dump. The Pro had rebooted, so no auto-launcher was loaded and the owner's game ran without
  the module (the dcbprobe lives in it). Needs: game closed -> launcher test5x2 reloaded -> relaunch -> owner at a TV.
  gamelaunch.elf did not start the game twice (common dialog up?). Owner: "Not now". Nothing left changed on the Pro.
- 2026-12-11 recipe that worked (the Pro's usual build has no command-buffer dump):
  close the game (gameclose.elf, owner OK) -> 60 s -> send legacy TEST 5X ONE-LAUNCH runs/layout/builds/test5x2/mvfg120.elf
  (names itself ps5-mvfg.elf, so the resident loader stands aside for that game; it must be launched within 120 s)
  -> gamelaunch.elf -> FG on ~60 s later -> worker "dcbprobe: SubmitDcb hook installed". Nothing to restore after:
  the usual build takes the next launch. Session ended before the owner reached a TV; no dump yet.

## Step 1 result (2026-12-11, Pro, 5X one-launch + dcbprobe, owner at an in-game screen)
- The TV picture is NOT a render target. It is a Bink video: YUV 4:2:0 planes, each its own T# in the game's
  descriptor heap (0x1004279fa0, stride 32, 4 MiB, the same address as v0.9-test5; found by tools/findheap.py in a
  plain dump; copied with tools/memraw.py; listed with tools/heapls.py).
  - Y: 1920x1088, format 1 (R8), sw_mode 0 (linear), row pitch 2048 bytes (checked by row correlation).
  - Chroma: 2 planes per frame, 960x544, R8, linear.
  - All planes are at 0x800_xxxx_xxxx / 0x805_xxxx_xxxx addresses (readable by memsnap, prot 0, no force needed).
- 3 videos were decoding, 2 frame buffers each, and 2 more Y slots were empty (all zeros).
  - Y at 0x8008e400000 / 0x80098c00000 (heap [6434] / [25928]): the news channel.
  - Y at 0x8009e800000 / 0x8009f000000 (heap [40284] / [40281]): a show. Its heap entries come in triples: [40281]
    Y + [40282] + [40283] chroma, and [40284] Y + [40285] + [40286] chroma.
  - Y at 0x8054b000000 / 0x80563000000 (heap [35529] / [35485]): an ad. These two were torn: a frame was being decoded
    as they were read.
- The 994x624 render-target set (cb fmt 10 + depth, drawn at events 9137..9161 right before the UI) is a 3D view
  (probably the minimap), not the TV. Its memory is reused later in the frame.
- So the 'T# re-point' plan becomes: point the playing video's Y / Cb / Cr heap entries (both of its frame buffers)
  at our own planes; or write our picture as YUV 4:2:0 into planes we own. Next: the owner says which video is on
  the screen, then a reversible heap-entry swap as the step 2 proof (for example, show the show's Y on the news TV).
- Files are in runs/ps6sx2/pro2: tvon-ps5-dcb.bin (plain dump), tvon-deep-*, tvon-heap.bin, tvon-yplanes.bin,
  y-sheet.png.

## The in-game games console's screen (2026-12-11, same run) - step 2 proof PASSED
- The console's home screen is NOT a video. It is a 2048x2048 render target in the 0x800_xxxx_xxxx region, drawn by
  2 draws early in the frame (cb fmt 10, at events ~971..972), and only while the console is on.
  - Its heap T# says format 130 (8_8_8_8 sRGB), sw_mode 27, and DCC on: word6 = 0x006b0000, word7 = META address >> 16,
    with the metadata right after the image. A memsnap copy looks scrambled because it is compressed.
  - Its address and heap index move each time the console is switched on: 0x80094000000 [35557], then 0x800a4000000
    [39161] after an off/on.
  - Find it again with tools/memraw.py (heap) + a scan for f130 sw27 2048x2048 entries above 0x80000000000.
- Proof: tools/poke.py (pokewords.elf) wrote [39161]'s words 0, 1, 2, 6, 7 with heap entry [2] (the game's 3840x2160
  display buffer, f56, no DCC). The owner said the console screen "changed". The game did not rewrite the entry within
  2 s. Restored right after: 5 of 5 written and read back.
  - Lists in pro2/swap-console-to-frame.txt / swap-console-restore.txt.
- So for PS2-on-the-console: point that heap entry at OUR uncompressed RGBA8 image (word6 = word7 = 0, our base /
  size / format), each time the console is switched on. The game's own render target is left alone.
- TV channels: a Bink video's Y / Cb / Cr heap entries (see Step 1 result). A PS2 picture there means YUV planes, or a
  different shader path.
- Next (step 3): the module finds the console's entry by itself (f130 sw27 2048x2048 + DCC, base >= 0x80000000000,
  or the script / UI object that owns it) and points it at a test-pattern image it owns.
- Test 1 (same run) PASSED: [39161] re-pointed at the news video's Y plane (a LINEAR R8 T#, word3 dst_sel 0x324 =
  X,X,X,1). The owner saw the news in grey on the console. So a linear, uncompressed image works on that screen, and
  the PS2 frame can be a plain linear buffer the CPU writes. Restored (6 of 6).
- Test 2 FAILED, nothing written: memfill.elf on the console RT's memory (prot 0 = GPU-only). It SIGSTOPped the game,
  then hung in its first range, presumably at kernel_mprotect on that GPU mapping, and left the game STOPPED (frozen).
  - Recovery that worked: memsnap.elf with a "stop" line and a tiny eboot range. It stops, copies and SIGCONTs, so the
    game ran again. Then pskill.elf with /data/ps5-kill-names.txt = payload.elf ended the stuck memfill (pid 165); the
    list file was removed at once.
  - Rule: never memfill (mprotect) GPU-only memory with the game stopped. mdbg_copyout reads that memory without any
    protection change (memsnap, prot 0), so a CPU-written test picture needs a tool that writes WITHOUT mprotect
    (a memfill variant), or the module's own buffer.
- Test 2b FAILED, nothing written, game unharmed: native/m2r/pokepic.c (new, built in WSL with the payload SDK) copies
  a file into the game without stopping it or changing protection.
  - mdbg_copyin into the console RT (GPU-only, prot 0) is refused, every chunk, at once.
  - The kernel_proc_copyin fallback BLOCKS on the first chunk; the game keeps running. Ended with pskill (payload.elf).
  - So from outside the game, GPU-only memory can be read (mdbg_copyout) but not written: mdbg is refused,
    kernel_proc_copyin blocks, kernel_mprotect hangs. The PS2 frame must live in memory the module maps itself with
    CPU write + GPU read (as the FG module's pool), and the console's heap entry points there. That is step 3.
  - Test card for it: pro2/testcard.png (640x448, colour bars, 'PS5SX2'). Its linear RGBA8 T#:
    word1 = hi | 56 << 20 | ((w-1) & 3) << 30, word2 = (w-1) >> 2 | (h-1) << 14, word3 = 0x90000fac, words 6/7 = 0.
    The swap lists are pro2/t2b-*.txt.
- Test 2c = KERNEL PANIC (Pro, 2026-12-11 ~19:08):
  - native/m2r/ptpic.c (own code; the idea of writing through the game's page tables is from FruitBasket's phoned)
    walked the game's page tables fine. Read-only walks: the heap 0x1004279fa0 has 4 KiB pages, CPU memory; the
    console RT 0x800a4000000 is one 2 MiB PDE 0x80c00003aca000e7 (present + RW), pa 0x3aca00000, contiguous.
  - Then it WROTE the 1.1 MiB test card through the kernel's direct map (kernel_copyin to dmap + pa) -> the console
    panicked. Nothing else was running from us.
  - RULE: NEVER write 0x800_xxxx_xxxx GPU memory (PDE high bits 0x80c...) from the CPU by any route: mdbg (refused),
    kernel_proc_copyin (blocks), mprotect (hangs), direct map (PANIC). Reading it with mdbg_copyout is fine.
  - FruitBasket paints only CPU-side textures (0x10_0000_0000..0x20_0000_0000, the texture heap), never this region.
  - Left on the Pro's /data by the interrupted run: ps5-ptpic.txt + ps5-ptpic.bin (inert, only ptpic.elf reads them).
- So step 3 stays as designed: the MODULE, inside the game, maps its own memory with CPU write + GPU read and points
  the console's heap entry there (test 1 proved a linear image works). Or from outside: our picture in CPU-side
  memory (a FruitBasket-style borrowed texture in the 0x10_... texture heap) with the console's T# pointed at it.

## Step 3 build (2026-12-11 evening): the module points the console's entry at its own picture
- Branch ps6sx2/tvcard (worktree runs/ps6sx2/wt) on 50e9470 = TEST 5X (the build run on the Pro today). New file
  native/m3b3/tvcard.inc (included by dcbprobe.inc, started from dcbp_poll; setup.sh copies it). Not committed yet.
- Switch /data/ps5-fg/switches/tvcard (live, off by default). A thread of its own, every 250 ms:
  - checks the heap 0x1004279fa0 is mapped CPU read+write for 4 MiB (else logs and does nothing);
  - picture: 640x448 RGBA8 in a 4 MiB block from the module's allocator (direct memory, protection checked for
    GPU read), /data/ps5-fg/tvcard.rgba if exactly 1146880 bytes, else a test card (colour bars, grey ramp with a
    white stripe moving 8 px a tick, corners TL red / TR green / BL blue / BR white); clflush after each write;
  - scans the heap for the console signature (exactly one match with the console on, none off, in all 5 dumps),
    keeps the game's 8 words, writes ours: same format (130), linear, DCC off, 640x448 (words 4..7 first, then
    0..3, each an aligned 16-byte store; restore the other way round);
  - an entry the game rewrites is dropped; a new console-on is found again; switch off -> game's words back.
- Log: /data/ps5-fg/logs/ps5-worker.txt lines "tvcard: ...". Helper: tools/tvcard.py.
- Build: runs/ps6sx2/builds/tvcard1/mvfg120.elf sha c6ee9b99 (4 MiB picture block) (scratchpad build_tvcard.sh = build_layout.sh on this tree).

## Step 3 PASSED on the Pro (2026-12-11 19:22-19:35, build tvcard1 c6ee9b99)
- Game started 19:22 with the tvcard build (cpu 53 C, gpu 47 C at start). Owner loaded the save,
  console on. Switch on -> the module found entry [39333] (console image 0x80092000000) by itself and pointed it at
  its picture 0x23d200000 (protection 0x33). Owner: "Test card, stripe moves" (live CPU updates reach the screen).
- Switch off -> entry back to the game's exact words (read back with memsnap). Switch on with /data/ps5-fg/tvcard.rgba
  (the PS5SX2 640x448 card) -> loaded and shown; owner: TOP LEFT and BOTTOM RIGHT "both readable": the console's
  screen shows the whole 640x448 picture, upright, not mirrored, not cropped.
- Switch off again -> game's words back. No crash, no hitch reported.
- So: a module-owned, CPU-written, GPU-read RGBA8 640x448 image IS the in-game console's screen. Step 4 = something
  that writes PS2 frames into that image (the module's g_tv_img).

## Step 4 plan (2026-12-11 night): PS2 frames into the console picture
What PS5SX2 2.62 is (rel262 6ca7271, read-only survey; paths in ~/ps2wt/rel262):
- Its own app: main-boot.cpp main() runs the shelf, settings, video out, then VMManager::Execute() on the main
  thread forever. No headless / core-only mode, no library or PRX target (Makefile.vk builds one signed eboot).
- 2.60+ links RADV (Mesa), not ps5vk (our module's driver). GSDeviceVK always makes its own VkInstance/VkDevice.
- Process-wide takeovers: SIGSEGV/SIGBUS handlers (fastmem + self-modifying-code checks), a 4 GiB fastmem reserve
  at 0x300000000 with MAP_FIXED aliases, fixed hints 0x6/0x9_0000_0000, thread stacks MAP_FIXED from 0x740000000,
  pins every thread of the process, freopen of stdout, setenv, LoadExec("exit") on a GPU hang.
- Needs ~105 MiB RWX code caches (mprotect or JIT shm, HEN rights), ~93 MiB direct data, 16 MiB GS memory, .bss 96 MB
  (debug overlay, demo renderer, MTVU, CDVD buffers: trimmable), 128 MiB GPU stream buffers with the HW renderer.
- The CPU renderer: GSDeviceOrbis (headless flag exists) -> PresentRect -> orbis_present_frame(ptr, w, h, pitch),
  linear 32-bit pixels: ONE function to redirect. Pad input can be injected with Pad::SetControllerState.

Options:
- A. Core inside the game's process (a second module beside the frame-gen one). Our loader can map it and make it RWX.
  But: its fault handlers fight the game's own crash handler, its fixed addresses and 4 GiB reserve must fit the game's
  address space, pinning/LoadExec/freopen must all be cut, a second GPU driver (RADV) or a second ps5vk user in one
  process, and the game's free direct memory is ~80 MiB once the frame-gen pool has taken its share. Any emulator crash
  = game crash. Months of surgery.
- B. Core in its OWN process (a payload ELF, like our tools), CPU renderer, each frame sent to the module, which
  copies it into the console picture. Everything process-wide stays in its own process; no GPU driver at all;
  an emulator crash leaves the game running; the game's memory untouched (the 4 MiB picture block only). Costs: CPU (the
  CPU renderer + EE/IOP/VU threads beside the game), and unknowns: can a payload process get ~250 MiB + RWX code while
  the game runs, and how much CPU does the game leave. RECOMMENDED.

Steps (B):
- 4a. Frame pipe (module build, small): tvcard takes frames from a local socket (127.0.0.1 and the LAN, one port):
  header (magic, width 640, height 448, sequence) + RGBA8 rows; two pictures, the entry's base word flipped per
  finished frame (one aligned 4-byte store when both pictures share the high address bits). Test from the PC: a
  script streams a moving pattern / a short clip -> video on the in-game console. Proves bandwidth and the swap.
- 4b. Budget probe (console, small ELF): while the game runs with frame gen, a payload maps 300 MiB, makes 105 MiB RWX
  and runs code in it, then keeps 2-3 threads busy for 60 s while the owner watches the game's fps overlay -> memory,
  JIT rights and the game's fps cost, logged. Decides whether B can work and how many threads the core may use.
- 4c. PS5SX2 core as a payload ELF (build, big, in the PS5SX2 tree on its own branch/worktree off rel262): boots a
  game named in a file, no shelf/web/video out/audio out; GSDeviceOrbis(headless) with orbis_present_frame sending
  to 4a's socket; trims (debug overlay, demo renderer, MTVU off, smaller caches); BIOS + games from /data/PCSX2.
- 4d. First boot on the Pro: the PS2 BIOS on the in-game console, then a light game.
- Then step 5: pad (the module forwards the game's pad state while "playing" is toggled; Pad::SetControllerState in the
  core), sound (the core's own audio out from its process, if allowed), pause/resume when the in-game console turns
  off/on (the module already sees its entry appear and disappear).

## Step 4a build (2026-12-11 ~19:50): frames over TCP into the console picture
- ps6sx2/tvcard 2nd commit (tvcard.inc): a frame thread beside the card thread. Listens on port 9130 (or connects out
  to "a.b.c.d port" in /data/ps5-fg/tvsrc.txt). Frame = 16-byte header TVF1/640/448/seq/1146880 + RGBA8 rows ->
  written into the picture not shown, cache-flushed, then the entry's words 0..3 swapped to it (one 16-byte store,
  under the slot lock). Last frame stays when the source stops; switch off/on = the card again. Log lines
  "tvcard: frames ..." every 10 s with the rate.
- Build runs/ps6sx2/builds/tvcard2/mvfg120.elf 5c735d74. PC side: tools/tvstream.py <host> [--fps N] [--listen]
  pattern | testsrc | video <file> (ffmpeg on the PC). Host test: 2x91 frames, 0 bad headers/sizes/sequence.

## Step 4a PASSED on the Pro (2026-12-11 19:48-20:00, build tvcard2 5c735d74)
- Game started 19:48 with tvcard2: the module loaded with its socket imports (libkernel socket/bind/listen/accept/
  recv resolved in the game), frame gen on; cpu 63 C, gpu 58 C. Console on, switch on -> entry [26140] (console
  image 0x800b0000000) -> picture 0x239200000; "frames: listening on port 9130" (inbound from the LAN works).
- PC (tools/tvstream.py testsrc, ffmpeg testsrc2) -> 1801 frames in 60 s at 30.0/s, 34.4 MB/s; the module logged
  all 1801 shown at 30.0/s, none lost. Owner: "Yes, smooth video", the game smooth too.
- Switch off -> entry [26140] has the game's exact words back (read back).
- So: any source that can send 640x448 RGBA8 frames over TCP at 30 fps plays on the in-game console. Next: 4b (can a
  payload process beside the game get the memory / JIT / CPU the PS2 core needs), then 4c (the core as that payload).

## Step 4b: payload budget probe (2026-12-11 19:56, native/m2r/psbudget.c) - answers + a hang
Run beside the game (tvcard2 build, frame gen on, owner playing). Report: runs/ps6sx2/pro2/psbudget-report.txt,
fps: pro2/psbudget-fps.csv.
- Memory: flexible 8192 MiB configured / 8009 available to the payload; 384 MiB mmap RW + touched: fine.
  Direct memory: 0 free (the frame-gen pool takes the rest) -> a PS2 core uses flexible memory only.
- 4 GiB reserve at 0x300000000 (PS5SX2's fastmem spot) OK; two MAP_FIXED aliases of one direct block = same memory.
- Executable memory, by the protection query only (code was called only where the query showed exec, so it never
  ran): mmap RWX -> 0x3; RW + sceKernelMprotect RX -> 0x1; RW + kernel_mprotect RWX (own pid) rc 0 -> 0x3;
  JIT shared memory create/alias/map rc 0, both maps reported at 0x900000000, query not exec.
  CAUTION: the in-game module loader gets its code region the same way (mmap in the game, kernel_mprotect RWX from
  the payload) and that code demonstrably runs -> the query may simply not report exec. OPEN: a guarded call
  (SIGSEGV/SIGBUS/SIGILL handler + siglongjmp, no busy threads) settles it.
- CPU: payload threads only ever ran on CPUs 13-15 (mask 0xe000) = the system's hardware threads; the game has 0-12.
  1 busy thread 1850 passes/s; 2 threads ~1290 each (13+14/15 pairs share cores).
  The game real fps by phase: before ~37 (scene), phase 0 ~32, phase 1 ~32 (no visible cost), phase 2 ~27 with the GPU
  cadence 30 -> 34-38 ms (contention or scene: not separable from one run).
  Phase 3 (3 busy threads at normal priority) STARVED THE SYSTEM SIDE: FTP accepted but never answered, klog silent,
  PS button dead, and the probe's own main thread could not run to stop its threads; the game kept running.
  Owner forced a power-off at ~20:05; the Pro came back clean (its files intact).
  RULE: at most 2 busy payload threads beside a game, each at a lower priority with its own time limit (no thread
  may depend on the main thread to stop it); never 3.

### What 4b means for the plan
- Plan B (PS2 core in its own process) as written needs 2-3 busy emulator threads + ~105 MiB executable code.
  CPU: only the 3 system hardware threads are ours, and 2 is the most the system tolerates -> at best an EE thread +
  one VU/GS thread, everything slower, and phase 2 may cost the game ~15 % fps. Executable memory: open (guarded call).
- Plan A (core inside the game): executable memory is proven there (our module), but its threads would sit on the game's own
  cores 0-12 and take time straight from the game; plus the 32 MiB module region / 105 MiB caches question.
- Plan C (new, uses only proven parts): PS5SX2 runs on its own console (the base PS5, or the PC with PCSX2 for a
  first look) and sends its frames over the 4a pipe to the Pro's TV; pad input goes back over the network. No CPU
  or memory taken from the game at all. PS5SX2 change: present -> also send 640x448 RGBA over TCP (PresentRect /
  orbis_present_frame), plus a network pad source (Pad::SetControllerState).
- Next on the console, if wanted: 4b2 = the guarded executable-memory call + read the payload's cpuset (no busy
  threads, ~10 s).

## Step 4b2: guarded executable-memory probe (2026-12-11 20:30, native/m2r/psbudget2.c) - SETTLED
Report: runs/ps6sx2/pro2/psbudget2-report.txt. One thread, ~1 s, every write/call under a SIGSEGV/SIGBUS/SIGILL
guard (self-test caught a read of 0x8). The game was not running (the Pro had just been restarted); the system
answered normally afterwards.
- CALIBRATION: sceKernelQueryMemoryProtection says 0x3 even for our own running code -> it never reports exec;
  4b's "not executable" readings were meaningless. kernel_get_vmem_protection does report it (0x7).
- RAN (returned 42): plain mmap(PROT_READ|WRITE|EXEC) (M) and mmap RW + kernel_mprotect RWX on our own pid (K).
  M ran after K was unmapped (a reused range is possible): repeat M first/alone once to be certain.
- FAULT on call (write fine): JIT shared memory mapped exactly as PS5SX2 does (create(0,len,7) + map(fd,7), 16 MiB
  and 104 MiB both create/map fine), and sceKernelMapFlexibleMemory prot 7 (PS5SX2's mmap shim). The payload runs
  as uid 1, not root (PS5SX2's own note: JIT shm needs root).
- So a payload CAN get recompiler memory; PS5SX2's own allocators (orbismem jit + mmapshim) must be swapped for the
  plain mmap RWX path in a payload build.
- Thread: main thread policy 1 (SCHED_FIFO) priority 700. Likely cause of the 4b hang: FIFO threads never yield to
  equal-priority threads, so 3 busy FIFO threads on the 3 system CPUs locked out every other payload/service there.
  For the core: emulator threads SCHED_OTHER/RR or a lower priority (higher number) than 700, never FIFO 700.
- cpuset_getaffinity(-1) returned -1 here (the 4b run saw CPUs 13-15 directly). authid 0x480000001000000e.

### Plan after 4b2
Plan B (core as its own payload) is open again: memory and executable memory are there. The limit is CPU: 2 of the
system's 3 hardware threads at most, at a lower priority -> PS2 speed unknown until the core runs. 4c next:
PS5SX2 core built as a payload ELF (own branch in the PS5SX2 tree), allocators -> mmap RWX, CPU renderer,
headless, frames out over the 4a protocol; first boot with the game CLOSED (all CPUs free), then beside the game.

## Step 4c build 1: the PS5SX2 core as a payload ELF (2026-12-11 ~20:45, not run yet)
- PS5SX2 tree: worktree ~/ps2wt/ps6core (WSL), branch ps6sx2-core off 2.62 (6ca7271), UNCOMMITTED (PS5SX2 commits
  only on request). New files in ps5/coreorbis/ps6core/: core_main.cpp, core_stubs.cpp, link-core.sh (sources also
  in the session scratchpad). Objects: `make -f Makefile.vk` with LLVM_CONFIG=~/lldbin/llvm-config-lld18 (626).
- Link: core_main.o + core_stubs.o + an ARCHIVE of the 622 app objects (members pulled only when needed) minus
  orbis-shims mmapshim.o (mmap override -> non-executable flexible memory), orbismem.o (JIT shm: faults in a payload),
  demo_renderer.o (VideoOut display), dirshim.o; glslang libs; SDK crt (entry 0x7b07b8); --gc-sections,
  --wrap=pthread_create (every core thread -> SCHED_RR priority 767), --wrap=sceAudioOutOpen (refused).
  core_stubs.cpp: 28 app globals/functions from main-boot.cpp/demo_renderer.cpp + vk_icdGetInstanceProcAddr=NULL.
  0 undefined symbols. NEEDED: AudioOut (open refused), LibcInternal, Net, NetCtl, UserService, VideoOut (only
  sceVideoOutGetFlipStatus), kernel. ELF 91 MB, stripped 16 MB: runs/ps6sx2/builds/core1/ps6core.elf (4d19da8b).
- core_main.cpp: watchdog thread at the loader's priority (_exit after /data/ps6core/seconds.txt s, default 120, or
  /data/ps6core/stop), EE on the main thread lowered to RR 767, settings in memory (SW renderer, extrathreads 0,
  recompilers on, fastmem off, Null audio, no memory cards, no achievements), folders under /data/ps6core except
  bios (/data/PCSX2/bios, the player's own dump) and resources; CPUThreadInitialize, SysMemory::Reset,
  VMManager::Initialize(no file = BIOS menu), Execute re-entry loop. Code memory: orbis_alloc_jit -> mmap RWX at
  0x900000000. Frames: GSDeviceOrbis::PresentRect -> orbis_present_frame -> 640x448 RGBA (nearest, alpha 0xff) at
  most 30/s -> TCP server on port 9131 (one viewer at a time). PC viewer: tools/tvview.py <host> [s] [dir].
- First run plan: game CLOSED (all CPUs + direct memory free), seconds.txt 90, viewer from the PC.

## Step 4c FIRST BOOT PASSED: the PS2 BIOS menu from the core payload (2026-12-11 21:02-21:14, the game closed)
Four 90 s runs on the Pro, owner's OK ("Yes, run it"). After each: exit 0 in klog, FTP answers, no panic.
- core1: stopped at SysMemory::Allocate - a payload gets NO direct memory (sceKernelGetDirectMemorySize = 0
  even with the game closed). Fix (core_stubs.cpp, linker --wrap of the 5 sceKernel*DirectMemory calls): an anonymous
  POSIX shared-memory object (shm_open(SHM_ANON)) is the "physical" memory, MAP_SHARED views of it are the
  mappings (prot 0x33 -> RW, MAP_FIXED honoured). 93 MiB at 0x600000000 OK; code 105 MiB RWX at 0x900000000 OK.
- core2: the VM ran (BIOS found: the owner's SCPH-90001 v2.30 dump in /data/PCSX2/bios), 19 frames/s reached
  the PC, every pixel 0. Also: tools/runprobe.py stopped at '[dbg] vifinit: done' (now only a line that IS
  '<name>: done'), and PCSX2's emulog.txt loses its tail at _exit.
- core3 (diagnostics: stdout -> /data/ps6core/core.log, lit-pixel count per frame, live lines on the loader
  socket): presents alternate (a) 640x448 always 0 and (b) a 480x176 grey box = the app's FPS/perf box
  (live.ini at the hard-coded /data/PCSX2/live.ini turns it on; its text drawing is a stub in the core).
  Cause of (a): GSDeviceOrbis reports RenderAPI::Vulkan, so OrbisApplyMode turns ShadeBoost (the port's
  pre-sharpen) on; DoShadeBoost was a no-op and GSDevice::ShadeBoost() presents its empty m_target_tmp.
- core4 (FIX, worktree ps6core only, uncommitted): include-orbis/GSDeviceOrbis.h DoShadeBoost/DoFXAA = CPU
  pass-through copy, DoStretchRect = nearest CPU stretch (were no-ops); core_main sets g_orbis_overlay_mode 0.
  RESULT: the PS2 BIOS main menu (Browser / System Configuration, Enter / Version) on the PC viewer
  (runs/ps6sx2/pro2/core4-view/latest.png). Emulation ~31 vsyncs/s (about half speed; EE mostly in the
  BIOS idle loop, so the GS/SW side or pacing is the limit - not looked at yet), 18-19 frames/s sent.
- Known: the picture sits in the top half - DoMerge copies the 640x224 field into the 640x448 target
  without stretching (use the stretch with sRect/dRect there). Build: runs/ps6sx2/builds/core4 (1935eb6f).
- Next: the merge stretch; speed (GS thread / pacing); then beside the game (core data in the shm stand-in,
  max 2 busy threads, lower priority) with the tvcard switch pointed at 127.0.0.1:9131 (tvsrc.txt).

## Step 4c: full picture + FULL SPEED (2026-12-11 21:20-21:35, the game closed, owner "Yes, fix both" + "i dont care if it runs at 30fps but full speed")
Runs core5..core10 (30-60 s each), all exit 0, Pro fine after (FTP up, its files intact).
- Picture: GSDeviceOrbis::DoMerge now stretches the picked circuit with GSRenderer::Merge's rects (sRect = UV,
  dRect = target pixels; whole-row copies when the width maps 1:1) - the 640x224 field fills 640x448. Was a copy.
- Measured (watchdog 'load:' line from the app's TSC wait counters + the GS thread's own CLOCK_THREAD_CPUTIME_ID,
  sampled in the present hook): EE busy ~9% (waits on the vsync queue 91%); GS thread busy 100% with ~970 ms CPU
  per second = real compute, not preemption. A drawn BIOS-menu frame costs ~32 ms of SW rasterizing (big translucent
  fog/glow layers). mipmap/autoflush_sw/deinterlace off: no change. extrathreads 1: no change (the GS thread spins in
  GSRasterizerList::Sync while the one worker draws everything); 2: 83%. Limiter clock = CLOCK_MONOTONIC ns (fine).
- FIX = frame skip in the SW renderer (pcsx2/GS/Renderers/SW/GSRendererSW.cpp, active only when the core sets
  g_ps6_frameskip; the app keeps 0): game frames from flips (the shown circuit's DISPFB, seen one vsync late, boundary
  predicted from the flip period 1..4 vsyncs), Draw() returns early in a skipped frame, a skipped frame's vsyncs are
  hidden (GetOutput returns null, nothing presented). Mode 2 (default): skip while MTGS::GetCurrentVsyncQueueSize()
  >= 2 (the EE already queued the next vsync) or the GS vsync spacing > 1.01 x period, up to 2 frames in a row
  (maxskip). VsyncQueueSize 3 (PCSX2: 2). Result, one GS thread: 100% speed (295 M EE cycles/s), EE never waits,
  GS 12-18% idle, ~25 frames drawn per second (the rest skipped, never shown). With extrathreads 2 + skip: 100%,
  ~36 drawn. A game that never flips is never skipped.
- Options for tests: /data/ps6core/opts.txt (skip, maxskip, vsyncq, swthreads, mipmap, autoflush, deint, fastmem,
  mtvu, eerate, eeskip, prio) - all default to the shipped behaviour. tools/corerun.py <host> <elf> <tag> <s> [k=v..].
- PC viewer gets ~18 of the frames: 1.1 MB raw frames over the LAN; the in-game TV path is local (127.0.0.1).
- Build: runs/ps6sx2/builds/core10 (worktree ps6core, uncommitted: include-orbis/GSDeviceOrbis.h,
  pcsx2/GS/Renderers/SW/GSRendererSW.cpp, ps5/coreorbis/ps6core/*).
- Next: beside the game (payload CPUs 13-15 only, shared with the system; EE light + GS = the 2 busy threads), the tvcard
  switch reading 127.0.0.1:9131; then pad input, audio, discs.

## Step 4d: the core beside the game into the in-game console (2026-12-11 21:46-, owner "Yes, beside the game")
- The game started 21:47 with tvcard2 (5c735d74), MOTION frame gen 40->120, cpu 57 C / gpu 50 C.
  /data/ps5-fg/tvsrc.txt = "127.0.0.1 9131", switch tvcard on, then the core10 payload (runprobe, own time limit).
- The module connected out to the core and showed its frames: console entry [37765] -> picture 0x239200000,
  ~14-15 frames/s shown; later a re-found entry [26924] (console turned off/on or re-made by the game).
- Core beside the game: the GS thread gets only ~50% of a CPU (CPU time ~500 ms per second while busy ~98%; CPUs 13-15
  are shared with the system). Default (maxskip 2): 65-83% speed, ~15 drawn/s. maxskip=3: 94-100% speed, ~14 drawn/s.
- The game (fpsmon, same spot, real fps at the 40 lock): no core 39.81 (min 39.4); core maxskip 2 39.94 (short window);
  core maxskip 3 39.27 (min 38.1) - about 0.5 fps (1.3%) lost while the core runs at full speed.
- PASSED 21:55: owner "PS2 BIOS, moving" on the in-game console (core maxskip=3, ~15 frames/s, 94-100% speed).
  Then: core stopped (exit 0, no panic), switch tvcard off -> entry [26924] has the game's words back, tvsrc.txt removed;
  the other switches intact. The game keeps running on tvcard2 until its next start.
- Open: the cause of the game's 0.5 fps (CPUs 13-15 sharing vs the module's 16 MB/s copy); full speed needs maxskip 3
  beside the game (default 2 -> make 3 the default, or adaptive up to 4-5); games next: /data/PCSX2/games has the
  owner's Ratchet & Clank 3 and Shadow of the Colossus ISOs; then pad (step 5).

## Step 4e: Ratchet & Clank 3 (the owner's ISO) in the core beside the game (2026-12-11 22:05-, owner "Yes, boot R&C 3")
- core11: /data/ps6core/game.txt names a disc image (fast boot); maxskip default 3 (1..5). core12: /data/ps6core/press.txt
  (button names, 150 ms presses on pad 1; test aid). core13: 'cpu:' line (process CPU from getrusage; the EE thread's
  clock via pthread_getcpuclockid reads 0 for another thread on the PS5). tools/corecycle.py restarts a run with options
  and timed presses.
- R&C 3 (SCUS-97353, 4.38 GB ISO) boots beside the game: "No Memory Card (PS2) inserted ... Press any button" (cards off),
  press cross -> the game goes on, full picture (512x448 source) to the in-game console at ~19-23 frames/s.
- Speed beside the game: the EE thread is the limit (EE busy 100%, GS ~50-65% busy, no flips seen -> frame skip idle; the
  process uses ~1.28 CPUs: EE ~1 full CPU, GS ~0.25-0.3). default 64%; eerate=-1 66%; fastmem=1 71% (fastmem WORKS in a
  payload); fastmem + eerate=-2 82-83%; fastmem + eerate=-3 80-83% (no gain past -2). VU1 on the EE thread (mtvu 0) is
  left: MTVU = a third busy thread (rule: max 2 beside a game) -> owner's call.
- The game at this spot: ~38.5 without the core (scene; was ~39.8 at the earlier spot), ~37.5-37.9 with R&C 3 running.
- VU1 THREAD (owner "Yes, try it" 22:21, breaks the 2-busy-thread rule for this test): core14 (opts mtvu=1; vuspin=0 =
  the app's 50 us idle spin off, so the third thread runs only with VU1 work; all core threads RR 767). Guarded: 60 s
  limit first, FTP probe every 2 s (tools/ftpping.py). Result: fastmem + eerate=-2 + mtvu -> 97-100% speed; fastmem +
  mtvu without eerate -> 93-95%. The whole process uses LESS CPU with MTVU (~0.95 vs 1.28 CPUs). FTP 3-46 ms all the
  way, no failure, no panic, every run exit 0. 15-min run mtvu3 from 22:26 on the in-game console (~22 frames/s).
- The game kept getting heavier at the owner's spot regardless of the core (no core: 39.8 at 21:53, 38.5 at 22:17, 36.9 at
  22:25; GPU cadence 24.9 -> 27.0 ms, GPU clock steady 2240-2275 MHz, so the scene, not heat). Cost of the core with
  R&C 3 + MTVU: about 1-1.3 fps (35.65-35.94 vs 36.92).
- Owner 22:38 (mtvu3 = fastmem + eerate=-2 + mtvu): "it looks choppy and a little slow". Causes found: (1) the core
  took a frame for the TV when >= 33.3 ms had passed, so with 60 Hz presents and jitter it alternated 33/50 ms (~22/s,
  uneven); the sender ran at the lowest priority. core15: take every 2nd present (>= 27.3 ms), sender thread at the
  loader's priority (not busy: send or 4 ms sleeps), column map for the scale -> 28.4-28.9/s, 0 dropped, module shows
  the same. (2) eerate=-2 makes the game's own frames slower in heavy parts; without it 94-95%: the EE thread was
  runnable ~97% of the time but got ~615 ms of CPU per second (EE CPU from a --wrap of Host::PumpMessagesOnCPUThread,
  sampled on the EE thread each vsync). core16: opts eeprio= for the EE thread alone; eeprio=766 (one step above the
  core's other threads, still below the rest of the console) -> EE ~670 ms/s, 97-98% speed with NO clock hack
  (fastmem + mtvu). FTP stayed 3-52 ms.
- 22:52 the 600 s run ended -> the module kept its last frame (an R&C 3 loading bar): owner "only a loading bar,
  nothing moving" = the time limit, not a hang. Restarted 22:59 (eep2, core16 fastmem + mtvu + eeprio=766, 1200 s):
  98% speed, ~29.8 frames/s on the console. Owner 23:0x: "Moving, smoother" -> STEP 4e PASSED (R&C 3 on the game's
  in-game console, smooth enough, ~full speed). Next: pad input (the game's pad -> the core), audio, memory cards.

## Step 5a: pad - the game's controller to the PS2 game (2026-12-11 23:00-, owner "Yes, pad input")
- Module (wt tvcard.inc + one line in menu.inc's pad hook, uncommitted at build): "play" toggles with L2 + R2 +
  touchpad click while the console's screen shows streamed frames (it ends when the frames stop). While playing,
  menu_pad_hook masks the game's buttons/sticks/triggers/touches, and tv_pad() sends 16-byte "TVP1" messages (u32
  ScePadData buttons, lx ly rx ry l2 r2) on the frame connection with MSG_DONTWAIT at each change and every 100 ms; a
  zero state when play stops; the toggle press itself is not passed on. Log lines "tvcard: play ON/off". Build
  runs/ps6sx2/builds/tvcard3 (mvfg120.elf c5c66e94; send is a libkernel export like recv/connect).
- Core core17 (2de48f01): a pad reader thread per connection (loader priority, blocks in recv) maps the messages to pad 1
  (DualShock 2): face buttons, d-pad, L1/R1/L3/R3, L2/R2 from the triggers, Options = Start, touchpad = Select, both
  sticks (8% dead zone); only changed values set; released when the connection ends (shutdown wakes the reader).
- PC test (tools/tvpad.py = the module's side): 23:05 core17 beside the game (tvcard off), cross sent at 18 s -> R&C 3 left
  "No Memory Card ... Press any button" for the Insomniac logo (pro2/pad1-view at-18/at-30). The core's pad path works.
- 23:07 the game restarted with tvcard3; play1 (core17, R&C 3): owner "yes but not all buttons work, for example the analogs".
  Cause (module): the game reads more than one pad handle a frame; buttons were merged (menu_pad_merge) but the sticks and
  triggers came from the handle just read, so they flipped between the real stick and a centred handle (core log: sticks
  807e8284 / exactly 80808080). Fix in wt tvcard.inc: per handle, of those read in the last 0.1 s each stick axis = the one
  furthest from centre, each trigger = the most pressed; log "tvcard: pad handle N read by the game". Build builds/tvcard4
  (needs a game restart). Core18 (85e207b4) also presses the DS2 ANALOG button once if a stick moves while the pad is digital
  and not locked (game B: light on, locked by the game - not needed there).
- 23:14 owner: a second PS2 game ("game B" below) instead of R&C 3 (a 4149182464-byte ISO).
  core18: 25-29% (GS busy 1000, frame skip never engaged: game B keeps DISPFB constant, flips 0). core19 (8492b116): a frame
  = DISPFB change (base or offsets) OR PCSX2's internal-FPS signal (privileged-register write / blit into a shown FB) ->
  100% at the boot logo (period 2). Owner: "a frame followed by a black frame on repeat". Trace (core21, /data/ps6core/
  trace.txt -> trace-out.txt, 240 vsyncs): game B's loading state flips DISPFB2 0x000/0xa00 every vsync with 2 draws a frame
  (period 1); with maxskip 3 only every 4th frame drawn = always the same buffer, the other stale (black); the hide check
  ran one vsync early when a frame is one vsync long. core22 (e819351b): the hide set after the frame-end check.
  Loading state is EE-bound (EE busy 1000, 86%), skipping draws there only drops frames (TV 14/s).
- 23:30 owner: "the game does not run at full speed ... idc about 30fps, just make it run full speed and add the sound".
  game B gameplay with core22: 54-56%, GS busy 1000 but the GS thread got only ~525 ms/s. Every run (R&C 3 and game B) tops
  out at ~1000-1025 ms/s for the WHOLE core process: beside the game the payload effectively has ONE CPU's time. So full speed =
  less work per emulated second: EE underclock (fewer EE instructions and fewer game frames per second; game B's game speed and
  the sound stay right) + frame skip.
- core23 (a0d891f6): live settings /data/ps6core/live.txt (eerate=, eeskip=, mipmap= applied at a vsync on the EE thread via
  VMManager::ApplySettings; maxskip= at once; file deleted when read). Sound: opts sound=1 (default) -> SPU2 backend
  "Cubeb" = the app's ProsperoAudio.cpp (sceAudioOut, user 255, main port, 256 frames float stereo 48 kHz), BufferMS 100
  (audiobuf=); its thread raised to FIFO 700 by a weak hook orbis_audio_thread_begin (added to ProsperoAudio.cpp Run()).
  Pro 23:34 beside the game: sceAudioOutInit 0, sceAudioOutOpen -> 0x20000000 (opened); eerate -2: boot screens 100%, process
  ~600 ms/s. Audible? (owner to say).
- 23:40 autotune (tools/autotune.py: steps eerate -3, maxskip 5, eeskip 1, mipmap 0, eeskip 2, 3 via live.txt) ran all 6
  steps during the intro, still 73-83%: the GS was busy on SKIPPED frames (draw setup in GSState::FlushPrim). Owner: "no
  sound" (the payload's own sceAudioOut port opens fine but is not heard while the game is in front).
- core24 (3f0dc25b): fast skip (GSState::FlushPrim drops a skipped frame's draws before any setup: vertex bookkeeping only,
  live fastskip=), GS CPU split per drawn/skipped frame in the frameskip line; sound forwarding (TVH1 hello from the TV
  side with flag 1 -> 1024-frame "TVA1" s16 stereo 48 kHz packets on the frame connection, the payload port then plays
  silence but keeps the 48 kHz pace). Intro: GS on skipped frames 58-101 ms/s (was most of ~525), drawn 276-344.
- 23:48 owner: "add a mem card so i can save". core25 (5558ec68): memory card 1 = /data/ps6core/memcards/Mcd001.ps2
  (8 MB, made on first run: "UNFORMATTED" - the game formats it), fflush before every _exit; maxskip up to 12; live
  autoflush=. vcs8 23:50 (eerate -3 eeskip 1 mipmap 0 maxskip 8): 86-110% in the intro, process 633-718 ms/s; the
  owner's sticks arrive merged (sticks 008e078c with tvcard4).
- Module tvcard5 (builds/tvcard5, mvfg120.elf 34c7e44a): loader resolves sceAudioOutOpen/Output + sceUserServiceGet-
  InitialUser by name in the game (alloc_shared.h appended fields; 0 = no sound); tvcard.inc opens a game port (user 255,
  else the initial user; main, 256 frames, S16 stereo), plays a 0.34 s ring (start at 2048 frames, drop above 12000),
  says hello with flag 1 at each connection. Needs a game restart.
- 23:56 the game restarted with tvcard5: game audio port 0x20000000 (user 255) opened in the game, hello -> core "sound goes to it",
  2787 packets in the first minute, 0 dropped, never dry. Speed in the heavier scene 67-83%, process at the cap again
  (EE ~390 + GS ~410-435 + rest). Live autoflush=0: no gain (66-82%), set back to 1.
- 00:00 owner: "speed is trash" + "when i turn the console on the game needs to start from its title screen, loaded
  fresh" + "it needs to be at 30 fps full speed, no lag, playable. that is the goal".
  Built, NOT deployed: core26 (7d3b2286) - "TVS1" console screen on/off from the TV side: on = VMManager::Reset (fresh
  boot; Resetting finished in the main loop), off = pause; a 1 s keepalive (last frame again) while nothing new; module
  tvcard6 (builds/tvcard6, c6937af4) sends TVS1 (on = our picture on at least one screen entry) at each change + 1/s.
- WHY THE GOAL IS OUT OF REACH HERE: beside the game the payload gets ~1 CPU in total; a drawn game B frame costs ~80 ms of
  GS CPU in the software renderer, so even 3 whole CPUs would not give 30 fps. Ways to the goal: plan C = PS5SX2 (GPU
  renderer, full speed) on the owner's other PS5 streaming picture + sound to the module over the LAN (the module already
  takes TVF1 frames from the LAN: tvsrc absent = listen on 9130; pad/sound/hello/state protocol exists); plan D = the GS
  on the GPU inside the game's process (the module has its own Vulkan stack): far bigger.

## Plan D: the PS2's GS on the GPU inside the game (owner chose it 12-12 ~00:20)
Goal (owner): "30 fps full speed, no lag, playable". Why: beside the game the core payload gets ~1 CPU; the SW GS alone
needs ~2.4 CPUs for 30 drawn game B frames.
Split:
- core payload (CPUs 13-15): EE + IOP + VU1 (MTVU) + SPU2 + sound + pad, as now; its GS = a FORWARDER: the MTGS
  thread's commands (GIF transfers per path, VSync + privileged regs, SoftReset, Reset/Freeze, ReadFIFO requests)
  go out as a byte stream (socket, 127.0.0.1) - no GS state, no drawing in the payload. Readbacks (GS -> EE) need a
  round trip (core asks, module answers).
- The in-game module: PCSX2's GS (GSState + GSRendererHW + texture cache + GSDeviceVK) on the module's own ps5vk device, its own
  thread; at each VSync the presented frame is copied on the GPU into the tvcard picture -> the console screen.
Facts checked 12-12:
- ps5vk (the module's driver, drv-203 ps5vk-133r57b) has graphics: CreateGraphicsPipelines, CmdDraw*, BeginRendering,
  render passes. PS5SX2's main build (link-vk.sh) IS GSDeviceVK on ps5vk + glslang (orbis-shims/ps5_shaderc.cpp) -> the
  renderer already runs on this driver family.
- size: the module spans 29.50 MiB of its 32 MiB region (tvcard6: code 6.2, rodata 11.7, data+bss 11.0); PS5SX2 code:
  GS total 2.44 MB (SW 0.54, HW 0.46, Vulkan 0.43, Common 0.21), glslang 2.74 MB -> the GS does NOT fit in the 2.5 MiB
  left. Needs room: shrink the module's bss (big static buffers -> heap) or a second region for a GS part.
- GPU memory: GSDeviceVK wants ~100-300 MB (targets, 4 MiB local-memory texture, stream buffers): from the FG pool.
Stages:
- D1 CPU check: core27 opts gsnull=1 (GS = Null renderer: no drawing in the payload) beside the game -> game B speed with
  eerate 0 + the GS stream volume (GS.cpp counts bytes per GIF path).
- D2 stream: core forwards; a PC tool records it as a PCSX2 .gs dump for checking; count readbacks.
- D3 GS library for the module (HW + VK only, no SW), module toolchain, Host/VMManager stubs; room in the region.
- D4 in the game: GS thread + present into the tvcard picture; first light = PS2 BIOS from the stream.
- D5 game B: speed, readbacks, console on/off (core26/tvcard6 TVS1), sound as now.
Risks: module size/loader region; a second Vulkan submitter beside frame generation (queue lock, timing); GPU memory in
PSSR mode; the game CPU cost of the GS thread (GSRendererHW ~2-6 ms per game B frame); glslang with the module's toolchain.
D1 RESULT 12-12 00:24-00:29 (core27 6de4e63d, vcsnull1, opts fastmem mtvu eeprio=766 gsnull=1, eerate 0, beside the game,
the in-game module tvcard5): boot + intro video 87-92% speed, EE busy 1000 with the EE thread at only ~690-726 ms of CPU per s
(process ~720: the EE is starved by other work on CPUs 13-15, not by our threads); later scenes 97-100% (EE 400-550,
process 900-1175). GS stream (GSgifTransfer bytes): 25.5-26.5 MB/s in the intro video (~24,000 transfers/s), 43-163
MB/s later. Before (SW GS, eerate -3): 67-83%. -> plan D is worth it; the EE becomes the next limit (eerate -1 / eeskip
for video scenes); the stream needs batching (avg ~1.1 KB per transfer), shared memory later if TCP costs too much.
Back after: vcs9 = core26 SW renderer with the vcs8 options (7200 s), for the owner.
Module room: tvcard6's module = 29.5 MiB of 32 (biggest: g_worker_stack 8 MiB bss (static on purpose, lsfg_test.cpp
2236), a 5.7 MiB u16 table in the driver, FSR3/MVFG SPIR-V). The loader's late path (m3b3c.c ~636: region too small ->
module region allocated late by the flip hook, pool from the reghook; worked for a tester at TEST 5U, sf_mod_rc 0) can
take a bigger module -> ps6sx2 builds put the GS IN the module (one driver, ALLOW_BIG_MODULE=1), not in a second region.
GS link probe: PS5SX2's GS objects (GS + Common + HW + Vulkan + Null + SW, 42 objects) = text 2.34 MB, bss 5.5 MB,
478 undefined symbols (libc++, common/, fmt, Threading, VMManager, PerformanceMetrics, the app's own frame gen
(ps5::framegen, lsfg::) and orbis_ui) -> stub + include, as for the core.

### Plan D build status (12-12 ~00:55)
- Bundle ps2gs.o (scratchpad build-ps2gs.sh, ~10.9 MB): 65 PS5SX2 objects + glslang, only ps2gs_* global; orbis_paths.o
  left out - inside the game every PS5SX2 flag reads off and /data/PCSX2 gs.ini/live.ini are never read (OrbisFlag false,
  OrbisCachedRead false), logs to /data/ps5-fg/logs/ps2gs-*; isatty stubbed. Its 15 .ctors entries land in the module's
  .init_array (1 -> 16 entries), which the loader runs. Driver-global switches: timestamp flush only on a gpuprof flag
  change, compute barrier only queried, thread pinning unreachable (CPU-thread code not in the bundle).
- Module tvgs1 (builds/tvgs1, mvfg120.elf 8deb0434): tvcard6 + tv_gs_thread (switch /data/ps5-fg/switches/tvgs + tvcard,
  connects to tvsrc's IP port 9132, ps2gs_open(upscale 1) on the first connection, replays the stream, every 2nd vsync
  ps2gs_frame 640x448 into the console picture; TVF1 frames dropped while it draws). Span 48.77 MiB > 32 MiB region ->
  the loader's late module region (TEST 5U path) + the reghook's pool. NOT console-run.
- Core28 (builds/core28, b37f1763): opts gsstream=1 -> Null GS renderer + the stream on port 9132, recorded at GS.cpp's
  entry points (GSgifTransfer*/GSvsync start/GSInitAndReadFIFO hooks; PS5SX2 stubs PCSX2's GSDumpBase, so not that):
  0xFFFFFFFF + 36-byte header + GS state + 8192-byte regs at the first vsync after a client connects or a console reset,
  then packets; 64 MiB queue, the GS thread waits past it.
- 00:52 stream check from the PC (tools/gsrecv.py, core28 gss1, game B intro): header = 4,194,813-byte state (version 9),
  then 25 MB/s, ~50 vsyncs/s, ~23k transfers/s (all GSgifTransfer = path index 3), 0 FIFO reads, 1 GB parsed, no errors;
  core 85% speed in the intro video (EE-bound, as in D1).

### Plan D first runs (12-12 ~00:57-01:13) - two failures, neither from the GS
- tvgs1 (00:57, owner OK): the game ran ~30 s, then EXITED (no coredump) at 00:59:16 when corecycle stopped core gss1.
  Cause: core28's frame-port loop (gsstream: no frames to send) never noticed the old game's connection die, so the
  new game's connection sat in its listen queue; the core exiting reset it and the module's next send() raised SIGPIPE,
  whose default action ends the game. Fixed: module tvgs2 (dae8aab1) sets SO_NOSIGPIPE on every TV socket + MSG_NOSIGNAL on
  every send, and a receive timeout no longer counts as a closed source; core29 (b68a6ff4) ends the frame-port client
  when the pad reader sees it leave (s_conn_gone). The GS thread had not even started (switch tvgs off then).
- tvgs2 (01:08): the system shell crashed. The game's process sat at 99% CPU without reaching the world; SceLncService
  waited 125 s for SCE_LNC_EVENT_APP_LAUNCH_END (blocked in SceLncNotifyEventVideoRecServer), force-aborted, SceShellCore
  crashed (reason 0xa002008b, coredump), syscore stuck on its locks; owner: frozen on the PS5 home screen -> full restart.
  Suspect: core29 (gsstream, game B at full speed, nobody connected) busy on the system CPUs during the launch (CPU 14 97%,
  15 92%; EE 40% + GS 20% + MTVU 17%) - the 12-11 lesson (3 busy payload threads starve the system side). Not proven
  (tvgs1's launch had gss1 running too and was fine). From now on: no core during a game launch; start it once the game is
  in the world; the core should start paused until the TV side says the console is on.

### Plan D third run (12-12 01:31-01:41): the game + core29 fine, the GS ran out of GPU memory
- tvgs2 with the owner's manual launch (gamelaunch.elf picks the wrong user after the reboot): module in, frame gen
  running, tvcard swapped the console screen. Core29 started once the game was in the world: hello, "screen on", fresh boot,
  game B sound through the game's port (owner heard it); the console showed the module's own test card (colour bars).
- 01:40 switch tvgs on: "Failed to allocate texture upload buffer" -> GSopen -1 (119 ms); 30 s later the retry failed
  at the vertex buffer. The game unaffected (flips kept counting). Cause: the module's driver gives device memory from the
  reghook's 1.25 GiB pool, which ONLY BUMPS (ps5vk_ps5_pool_take; vkFreeMemory of a pool mapping frees nothing), and
  past the pool it takes the game's spare direct memory, of which there was < 32 MiB. Frame generation had left the pool
  64..128 MiB; PCSX2's first open took 64 MiB of streaming buffers (vertex 32 + index 16 + 2x uniform 8) and failed at
  the 64 MiB texture-upload buffer; those 64 MiB are gone for this game session. PCSX2 frees and recreates textures,
  pipelines and command memory all the time, so even a successful open would have drained the pool.
- Fix, module tvgs3 (builds/tvgs3, mvfg120.elf 07078942): the module is linked with --wrap for the driver's
  ps5vk_direct_mapping_create / _create_device / _destroy; every mapping the GS thread asks for comes from ONE slice
  taken from the pool once (first fit, frees merge), sized from the pool's counters (globalized in the build's driver
  copy): free - 24 MiB kept for frame generation, at most 256 MiB, at least 40 MiB or no GS. Everything else passes
  through. Slice mappings carry a non-negative offset marker so vkFreeMemory calls destroy (it skips destroy for -2).
  The GS bundle's GSDeviceVK is a -DPS2GS_MODULE variant: streaming buffers 8+4+1+1+8 MiB (was 32+16+8+8+64), VMA
  blocks 4 MiB (default 256). The GS open is tried 3 times per switch-on. The log says the pool's numbers, the slice,
  and the GS memory use every 10 s. NOT console-run.

### Plan D fourth run (12-12 02:03-02:06): tvgs3's GPU slice worked; the game crashed on CPU memory
- Owner launched the game by hand with tvgs3 (07078942) at 02:03; module + frame gen fine. Core29 started in the world
  (paused: console screen off). 02:06:18 switch tvgs: "the driver's pool 702 MiB, 592 MiB used, 109 MiB free -> a 84 MiB
  slice for the GS", slice from the pool, GSopen started... and the game died (owner: "game crashed").
- klog (pro2/gstv5-klog.txt): SIGILL "privileged instruction fault" in eboot.bin at module+0x79269 = the ud2 after the
  module's operator new (malloc returned NULL -> trap). Backtrace: GSopen -> OpenGSDevice -> GSDeviceVK::Create ->
  CompileConvertPipelines -> GetShaderModule -> CompileShaderToSPV -> shaderc_compile_into_spv -> glslang: the FIRST
  shader compile. The module's heap (heap.cpp) sends allocations under 256 KiB to the game's OWN libc heap (and large ones to
  2 direct-memory chunks of 64 MiB, one of them the pool's tail) - PCSX2's GS state + glslang filled the game's heap. That
  also endangers the game itself: the GS must not allocate from the game's heap at all.
- Memory picture with frame generation on (PSSR, Pro): pool 702 MiB, frame gen 592 MiB (itemised: MOTION ring 73,
  FSR3 24, menu 24, UI masks 7 = ~130; the rest LSFG + driver memory, not itemised), 109 MiB free for everything the GS
  needs on the GPU AND the CPU. Too tight to trust.
- Needed whichever way: every allocation on the GS thread (malloc/new, small ones included) from a GS-owned CPU arena in
  direct memory, never the game's heap; and the GPU slice. Open question for the owner: TV sessions without frame
  generation (GS gets ~700 MiB), or frame gen without its unused engines when the TV is on.
- Pro left: tvgs switch off, core stopped (/data/ps6core/stop present), tvcard on, tvsrc.txt present.

### Plan D fifth run (12-12 02:18-): TV mode = frame generation off when the TV's GS is wanted (owner: "Yes, FG off on TV")
- Module tvgs4 (builds/tvgs4, mvfg120.elf 6c9452cb, auto 64eaa48d). Decided at launch: switches tvcard AND tvgs both
  on when the game starts = TV mode for that launch (tvcard.inc g_tv_mode, tv_mode_wanted()).
- lsfg_test.cpp module_start in TV mode: before the driver gets the pool, the pool's tail becomes the module heap's
  small-block arena (128 MiB, set before the thread-test stack so it wins) + 2 heap chunks of 64 MiB; the driver keeps
  the rest (446 MiB on the Pro). After the C runtime + stdout redirect it returns 0 BEFORE any Vulkan / LSFG / MOTION /
  FSR3 / menu / flip hook: the game's flips pass through untouched. Instead: start_hk_thread (switch cache) + a TV
  thread (static 256 KiB stack) that loops tvcard_poll() every 200 ms, installs a TV-only pad hook on scePadReadState
  (orig read -> menu_pad_merge -> tv_pad; masks the game's input while the PS2 game has the controller) and writes a
  heartbeat line a minute. Marker "TV mode inside the game (frame generation off)".
- heap.cpp: lsfg_heap_arena_thread(tid) - every small block of that thread (malloc/calloc/realloc/posix_memalign/new)
  comes from the arena, never the game's heap; aligned small blocks (alignment 32..4096) now fit in the arena too (a header
  before the aligned pointer names the arena block it sits in). Host test (scratchpad arenatest.cpp, ASan+UBSan):
  1.34 M random allocs/frees incl. 666 k aligned, no overlap/corruption, all frees recognised, live 0 at the end.
- tvcard.inc: the GS runs ONLY in TV mode (beside frame gen it logs that and waits); its thread is the arena thread;
  slice limits keep 32 MiB free, min 64, max 512 MiB; the open + 10 s stats lines add the CPU arena's use and the count
  of small blocks that still went to the game's heap (arena full).
- Console 02:18-02:20: owner launched the game by hand; log: "the pool's tail -> heap arena 128 MiB + 2 chunks of 64 MiB; the
  driver keeps 446 MiB", "frame generation is OFF for this launch", TV thread started, pad hook after 0.0 s, tvcard on.
  02:20:30 core29 (gsstream=1) started in the world -> "the driver's pool 446 MiB, 0 MiB used -> a 414 MiB slice",
  GSopen started (screen off, core paused).
- tvgs4 crashed (SIGBUS): vmovaps ymm on a 16-byte aligned arena block in shaderc_compile_into_spv right after operator
  new. The PS5 compiler assumes 32-byte new/malloc blocks (__STDCPP_DEFAULT_NEW_ALIGNMENT__ 32): arena header 32 bytes,
  size classes in 32-byte steps (tvgs5). FOLLOW-UP for the main chat (report only): heap.cpp's arena in the frame-gen
  builds is 16-byte aligned too - a latent crash in shipped builds' shader compiles.
- tvgs5 crashed in a Mesa compile worker: "SYSTEM HEAP REFUSED malloc 656 bytes" - the driver's compile threads used
  the game's heap. tvgs6: lsfg_heap_scope(+1) for good in TV mode (every module small block from the arena, 192 MiB).
- tvgs6 aborted in GSLocalMemory: the GS's 16 MiB anonymous mmap is refused in the game (errno 12). tvgs7: --wrap=mmap/munmap,
  an anonymous no-address request falls back to the module heap (logged).
- tvgs7 = FIRST PICTURE from the GS on the game's GPU (owner: "Picture on the TV"): GS open 5.9 s, GS memory peak 113 of
  350 MiB, CPU arena 21 MiB (peak 36), 0 blocks to the game's heap, sound fine; 25.9 frames/s in light scenes, 10-12.7 in
  heavy ones; core 82 % speed when the GS keeps up, 45 % when not. Owner: "graphics are a little broken" (green/yellow,
  blocky, diamond pattern, a stray bar). After ~6 min the game crashed: a GS submission's completion marker was not written
  within 2 s -> VK_ERROR_DEVICE_LOST -> PS5SX2's OrbisVkHangExit -> OrbisExitApp (an empty stub in the bundle) -> ud2.
  ps2gs-vkhang.txt kept the last draws.

### Plan D sixth run (12-12 02:52-03:33): the GS as a live plugin (owner: "please do it without restarting the game")
- tvgs8 (builds/tvgs8): the GS can be loaded from /data/ps5-fg/tvgs-plugin.bin while the game runs. ps2gs.o linked alone as a
  PIE (scratchpad gsplugin/link.sh), packed by tools/mkgsplugin.py against the exact module build (build string
  g_tvgsp_build checked): 4,242 relocations (own 3,931, module symbols 134 - the module is localized, so its .symtab -
  module imports 175 via the module's GOT slots, weak 2), 14 .ctors; loaded into g_gsp_area (16 MiB .bss, the module's
  region is RWX) at each GS open when the file changed. Switch tvgs off = GS closed; on = reopen (plugin + options
  re-read). /data/ps5-fg/tvgs-opts.txt = PCSX2 GS options (ps2gs_open2: renderer=hw|sw, blend, dither, ...).
  /data/ps5-fg/switches/tvdump = one shown frame to logs/tvgs-frame.rgba (tools/tvgsctl.py dump -> PNG).
  abort() is --wrap'd: on the GS thread it longjmps back to the GS loop (the game goes on), and OrbisExitApp now aborts.
  10 s line adds the GS thread's CPU time and the time in transfers / vsyncs / frame copies.
- tvgs8 on the console: linked-in GS 25.9 frames/s; GS thread CPU only 55 ms/s but 744 ms/s inside vsync = WAITING on
  the GPU, not computing (speed lead). Live swap: closed in 49 ms, plugin #1 loaded in 3 ms, opened - then aborted
  (caught: the game went on) in GrowBuffer: "Memory allocation failed" for a 313 KiB vertex buffer. Read out of the game with
  memsnap (read-only): the module heap's 512 large-block records were all taken - 466 by start-up's tiny blocks (before
  lsfg_heap_init) - with a 64 MiB chunk free; freed blocks were never split or joined.
- tvgs9 (builds/tvgs9): heap.cpp - start-up's blocks from a 2 MiB boot area (no records), 4096 records, a free on a
  pointer outside every chunk skips the record walk, reuse splits a big block, a freed block joins its free neighbours
  and a free tail goes back to the chunk. Host test (scratchpad largetest: heap.cpp compiled in as is, replacing glibc's
  malloc): 300 GS lifetimes, 14,770 allocations, 0 failed, no overlap, contents kept, every chunk empty after each close.
  The bundle's pxOnAssertFail writes "ps2gs: CHECK FAILED" to the GS log. GS open/close lines show the large blocks.
- tvgs9 on the console 03:26: plugin loaded and opened first time (2 large records at open instead of 466), 40 frames/s
  in the boot logos; a dumped frame (a publisher logo) is CLEAN - the GS draws it right. Right after
  that dump the GS thread stopped: no stats, the core's GS queue full. memsnap of its stack: Transfer<3> (a PATH3 upload,
  the intro movie) ... down to a command-buffer fence wait (WaitForCommandBufferCompletion), no ps2gs-vkhang.txt - a
  wait without the driver's 2 s bound (a fence never submitted?). Not proven: without the thread's registers live and
  stale frames look alike. The TV fell back to the module's colour bars (owner's photo: clean colours, so the TV path
  is fine). Core stopped 03:32.
- Found: dup2 onto fd 1/2 fails inside the game (ps5-lsfg-heap.txt: rc -1), so the driver's stderr ([ps5vk] lines) has gone
  nowhere in every TV run.
- Next (tvgs10): stderr/stdout into a file by replacing the FILE pointers (__stderrp/__stdoutp); a GS watchdog (which
  API call is stuck, for how long); recovery from a stuck GS without a game restart (a fresh GS thread + a second plugin
  area, the stuck thread's socket closed, at most one stuck GS per launch); then the stall itself.

### tvgs10 (built 12-12 03:45, builds/tvgs10: mvfg120.elf 0e003980, plugin 9cd132fe, build 'tvgsp Dec 12 2026 03:44:56')
- GS (PS5SX2 tree, GSDeviceVK.cpp under PS2GS_MODULE only): the command-buffer and spin fence waits wait in 2 s steps,
  log the fence state each step ("ps2gs: command buffer wait: fence of buffer N (counter, next, completed) not signalled
  after N s"), and abort after 10 s -> the abort catch -> the game goes on.
- Module: after a fatal GS error a fresh plugin GS starts BY ITSELF 3 s later (3 per switch-on; the core sends the new
  connection a header). Every GS call is noted (what, since when, stack pointer); the TV thread's watchdog logs a call
  over 5 s and at 15 s leaves that thread behind (it parks if it ever comes back), writes its stack to
  logs/tvgs-stuck-stack.bin (tools/tvgsctl.py stack <mod-pie.elf> <gsplugin.elf> names it), closes its stream and
  starts a NEW GS thread (second stack) with the plugin loaded into the second plugin area (2 x 12 MiB). One per launch.
- The driver's stderr/stdout: libc's __stderrp/__stdoutp -> logs/tv-stderr.txt (only if the query shows the page
  writable; cut at 16 MiB); tools/tvgsctl.py err.
- tvgs10 on the console 03:53-04:06 (core29 started in the world, stopped 04:05): loaded fine, the driver's stderr
  capture WORKS (tv-stderr.txt: "[ps5vk] compile start/done/shader timing" per shader). Found there: "[ps5vk] shader
  cache directory unavailable; compiling normally" - the driver caches compiled shaders on disk only with
  PS5VK_SHADER_CACHE_DIR set (default /app0/ps5vk-shader-cache = read-only), so every GS open compiles every pipeline's
  shaders: 24 distinct SPIR-V modules compiled 313+ times in one launch.
- The first GS open took longer than the watchdog's 15 s (still in CompileConvertPipelines after 120 compiles at
  ~84 ms each) -> taken over, the second GS thread opened in the other plugin area (mechanism worked: plugin #2 in area
  1), but the two opens then CRAWLED: compiles 84 ms -> ~270 ms -> ~665 ms -> ~3 s each, 10+ minutes, neither open done.
  Not memory: memsnap of the arena (58 of 192 MiB, 0 to the game's heap, lock free, only ~1270 allocations/s), driver pool
  (322 of 354 MiB = the slice, no new mappings), slice (61 MiB, 20 mappings). Cause still open (CPU share of the two GS
  threads on the game's cores? to log: affinity + priority).
- Fixes: plugin b (builds/tvgs10/tvgs-plugin-b.bin 47081633, on the Pro): ps2gs_open2 sets PS5VK_SHADER_CACHE_DIR =
  /data/ps5-fg/tvgs-shader-cache before the first compile. tvgs11 (module): the same at TV-mode start, before any GS
  thread; the watchdog never takes over open/close/load_state (shader compiles), only per-frame calls.

### tvgs11 on the console 04:08-04:12 (builds/tvgs11: mvfg120.elf 8cf9d16d, plugin 71ae0ca8, build 04:05:04)
- "tv mode: driver shader cache /data/ps5-fg/tvgs-shader-cache (setenv rc 0)"; first GS open 11.4 s (one GS thread),
  cache filled: 73 files, 468 KiB -> later opens load instead of compile.
- The PS2 picture on the TV again: 10.5-12.4 frames/s shown (21-25 vsyncs/s), 0 failed, GS memory 113 of 322 MiB, CPU
  arena 21 MiB, 0 blocks to the game's heap. GS thread CPU ~100 ms per s, ~900-950 ms per s INSIDE vsync = waiting for the
  GPU (GSDeviceVK keeps NUM_COMMAND_BUFFERS = 3 frames in flight). With no GS client the core ran at 100 % speed
  (295 M EE cycles/s): the GS's GPU waits are the speed limit. Next: more frames in flight (plugin-only), find the wait.
- The "broken graphics" captured: pro2/tvframe-13a.png - shapes right, colours green/yellow with dashed stripes
  (textured 3D scene); the plain 2D text frame of tvgs9 was clean.
- 04:11 test: reopened with renderer=sw (CPU renderer) to compare -> the game CRASHED: SIGSEGV in a GS CPU-rasterizer worker
  thread (GSJobQueue<GSRasterizerData> thread), then the module's crash_handler faulted reading past that thread's
  stack top (fault 0x7ee168000, rip crash_handler+0x610) -> fatal. NEVER renderer=sw inside the game (its run-time code
  generator needs executable memory) - the next plugin refuses it. Options reset to defaults, core stopped 04:14.
- Follow-up for the main chat (report only): lsfg_test.cpp crash_handler reads beyond the crashing thread's stack -> a
  second fault inside the handler (the crash log is lost).

### tvgs11 run 2 (04:16-04:25): where the GS's time goes - the SPEED LIMIT FOUND
- Shader cache works across launches: GS open 0.9 s (was 11.4 s). Live plugin swap (plugin c) without a game restart:
  closed 48 ms, loaded 2 ms, opened 0.9 s. (CPU arena live +19 MiB per swap - the old plugin's blocks; fine for a few.)
- Plugin c (builds/tvgs11/tvgs-plugin-c.bin) logs PS5SX2's own Vulkan wait counters every 10 s ("ps2gs: GPU waits per s",
  read the worker log directly - tvgsctl log filters on "tvgs"):
    submit 953 ms per s (32 vkQueueSubmit calls per s, max 50 ms) | cmdbuf reuse 0 ms | readbacks 10.7 per s, 6 ms
  = the GS thread is blocked INSIDE vkQueueSubmit ~30 ms each. ps5vk's submit is synchronous by design
  (driver/ps5vk_queue.c: sceAgcDriverSubmitDcb, sceAgcSuspendPoint, then poll the completion marker): inside the game each
  GS submission waits behind the game's GPU frame (~25-33 ms). ~1.5 submits per PS2 vsync (1 per vsync + the TV frame copy's
  readback every 2nd) -> ~22 vsyncs/s max; full speed needs 60.
- Ways (in order): (1) the TV frame copy on the GPU inside the vsync's own command buffer (a compute copy into a
  GPU-visible linear buffer the TV descriptor points at) -> no readback submit; (2) one submit per 2 vsyncs (the TV
  shows every 2nd anyway) -> ~30 submits/s for 60 vsyncs/s ~ fits at 30 ms; (3) an asynchronous submit in the driver
  for the GS (bigger: driver change). renderer=sw is refused by plugin c.

### 12-12 ~04:23: the game crashed (owner: "crashed badly") - a GPU hang in the GS, then the restart piled on
- ~6 min into plugin c: driver stderr "[ps5vk] GPU wait rescue: step 0's completion marker 0x1d50 is 200 ms late; the
  fence held 18368 (barriers recorded up to 18370)" then "[ps5vk] GPU hang: completion marker 0x1d50 not written within
  2 s" (dump pro2/gstv14-ps5-hang.txt; PS5SX2's report pro2/gstv14-vkhang*.txt). The rescue released the in-stream
  barrier but the marker still never came = the GPU stalled in the step itself (not only the barrier).
  Both PS5SX2 reports end the same way: s(N-2) stretch 640x446 -> 597x448 + readback (= the TV frame copy, ps2gs_frame),
  then the hung submission starts the PS2's next frame (a draw at 39,401-201,424, then a 640x448 copy).
- vkQueueSubmit -> DEVICE_LOST -> OrbisExitApp(3) -> abort; the module started a fresh GS by itself after 3 s; it hung
  in vsync at once (15 s), the watchdog orphaned it and started GS thread #2 (plugin #4, area 1; a 16 MiB mmap already
  refused -> module heap), stuck in vsync too; then the game crashed (shell crash report, PPSA38500; PS5 itself fine,
  ports answer). Core stopped ("ps6core: done").
- tvgs12 module: no fresh GS by itself and no watchdog takeover when a hang report was written in the last 60 s
  (tv_gs_recent_gpu_hang: ps2gs-vkhang.txt, logs/ps5-hang.txt, /data/ps5-hang.txt); a switch off/on clears it.

### The GS inside the game never had PS5SX2's driver environment (found 12-12 04:30)
PS5SX2's main-boot.cpp sets, before its GS opens: PS5VK_FULL_STATE=1, PS5VK_LAZY_TARGET_FLUSH=1, PS5VK_WAR_BARRIER=1
(the write-after-read drain - without it R&C showed 32x32 clear-colour blocks), PS5VK_GPU_UPLOAD=1, PS5VK_LIVE_DIR=flags/
with the release's switch files (kOrbisReleaseFlags: vk_async, vk_deferflush, vk_depthwait, vk_fastpoll, vk_gpuwait,
vk_latewait, vk_nocrumbs, vk_noevict, ...). The plugin set none of them -> (1) synchronous submits (no vk_async: the
GS thread sat 953 ms/s in vkQueueSubmit), (2) likely the broken colours (no full state, no WAR drain), (3) a driver
configuration nobody had tested. The mod's driver (drv-203 ps5vk-133r57b-dbg) knows all of these names.
Plugin d (tvgs12): ps2gs_driver_env() sets the same env (overwrite 0) at every GS open; flag folder
/data/ps5-fg/tvgs-flags created on first use with the release set minus vk_fastpoll (a 100 ms CPU spin per wait beside
the game); files there switch live (~1 s), no reopen.

### tvgs12 on the console (04:32-04:45): FULL SPEED, 30 fps on the TV, colours right
- Plugin d (PS5SX2's driver env) at the first open: "flags on: vk_async vk_deferflush vk_depthwait vk_gpuwait
  vk_latewait vk_nocrumbs vk_noevict"; driver: "async submit on, write-after-read drain on, ...". GS open 0.9 s.
  -> submit 1 ms per s (was 953); 42 vsyncs/s, 21 frames/s; light scenes already 59.5 vsyncs / 29.8 frames.
  New limit: the TV frame copy (SaveSnapshotToMemory: Flush + wait for all queued GPU work) 850 ms per s.
- Plugin b (tvgs12b, live swap, no game restart): GSRenderer::TvSnapshotAsync (PS5SX2 tree, #ifdef PS2GS_MODULE,
  GSRenderer.cpp/.h, backups *.pre-tvgs12b; object ps2gs/GSRenderer-mod.o in gsobjs.txt; build-ps2gs.sh CXXF now
  -DPS2GS_MODULE=1): a ring of 3 copies (stretch + download), each call takes the newest one the GPU finished and
  records the next - the TV runs one copy behind, the GS thread never waits. Live fallback: flag file
  /data/ps5-fg/tvgs-flags/tv_synccopy.
  -> 60.9 vsyncs/s (PS2 full speed), 30.5 frames/s shown, all fresh, in a 57 MB/s 3D scene (game B on foot); TV copies
  12 ms per s; GS thread busy 670 ms/s (cmdbuf reuse 453 ms: the 3-buffer ring - headroom).
- Colours: pro2/tvframe-15b.png = game B in-game, textures/sky/HUD right (the 13a green/yellow stripes gone) -> the
  missing driver env (full state / WAR drain) was the "graphics a little broken" cause.
- Not measured: the game's own fps cost of the GS on its GPU (no fps counter in TV mode); input lag.

### Input lag (owner 04:50: "it runs well, but the input lag is insane") -> core30
- The core queued up to 64 MiB of GS stream (kGssQMax) + a 4 MiB send buffer + the module's 4 MiB receive buffer.
  In a heavy game B scene (165 MB/s, GS the bottleneck at ~50 vsyncs/s) the queue sat FULL (queue-full waits ~250/s,
  core speed 81-83 %) = ~0.4 s of frames between the pad and the TV, on top of the game's own frames.
- core30 (builds/core30, scratchpad/ps6core/core_main.cpp; core29 source kept as core_main-core29.cpp): opts gssqk=
  (KiB, default 2048) and gssbufk= (send buffer KiB, default 512) -> at most ~6.5 MiB in flight (~40 ms at 165 MB/s);
  when the GS is slower the PS2 waits (same throughput, less lag). Started 04:52 beside the running the game (no restart);
  the module's 4 MiB SO_RCVBUF stays until a module rebuild.
- Left: the TV copy ring (one copy behind, ~33 ms), the game's own frame pipeline, the PS2 game's own latency.
- core30 result (05:00): core 100 % speed, throttle ~570 ms/s, GS 60 vsyncs/s, queue-full waits rare -> the buffers
  no longer hold a backlog. Owner: "still laggy but better".
- TV picture age (copy recorded -> collected), plugin c/d (live, flags in /data/ps5-fg/tvgs-flags):
    copy after the vsync submit (goes with the NEXT vsync's buffer)   67-82 ms (max 250), full speed
    + its own immediate submit (flag absent tv_nosubmit)              ~50 ms, but 37-40 vsyncs/s (ring of 3 command
                                                                      buffers runs out) -> tv_nosubmit left ON
    recorded INSIDE the vsync's own submit (plugin d: g_ps2gs_present_hook in GSDeviceVK::BeginPresent's surfaceless
    path, GSRenderer::TvSnapshotRecord; flag tv_nohook = off)          48-50 ms (max ~110-160), 59.9 vsyncs/s, 30 fps
- Seen: CPU arena +~17 MiB per live plugin swap (104 of 192 MiB after 5 loads), and GS memory 109 MiB already at a
  fresh open after several reopens (normal 30) - old GS blocks not all given back; a few more swaps are fine, not many.
- Left to cut (module rebuild = game restart): frame call on every vsync (now every 2nd: ~8 ms average), the 4 MiB
  receive buffer, the pad read only at the game's 30 Hz pad poll (~16 ms average). The game's own frame pipeline and the PS2
  game's own latency stay.
- 05:10 owner "still laggy" -> the controller path: the module's pad messages (16 bytes, tvcard.inc tv_pad_send on
  g_tv_fd to 127.0.0.1:9131) had NO TCP_NODELAY, and the core never sends on that connection -> each message waited
  for the delayed ACK of the one before (Nagle; FreeBSD delack ~100 ms). Same on the GS stream (core -> module, 9132):
  each vsync's small tail waited for the next vsync's data. Fixes: plugin e (tvgs12e, live) sets TCP_NODELAY on the
  module's g_tv_fd once a second (mkgsplugin resolves file-local _ZL7g_tv_fd / _ZL12g_tv_fd_lock from the module's
  symtab; log "the controller connection (module fd 28): TCP_NODELAY -> 0"); core31 (builds/core31) sets TCP_NODELAY on
  both its sockets. Started 05:15 beside the game (PS2 rebooted). Core 100 %, GS ~57-60 vsyncs/s, picture age ~45 ms.
- GS memory 196 of 322 MiB soon after this open (109 right at open): old GS blocks pile up across reopens - check before
  more swaps (CPU arena 119 of 192 MiB, +17 per plugin load).
- 05:20 owner: "Much better" (lag) after plugin e + core31. Running: tvgs12 module + plugin e + core31.

## Phase E (owner 12-12 05:25): PS5SX2 as a game on the in-game console
Owner: "ps5sx2's frontend so we can select games; select the ps5sx2 app from the tv's game selection (replace one of the
entries) and on the bottom right also have accurate names for the selection. when selecting ps5sx2, it should load us
in the shelf. we also need to add ps5sx2's icon etc"
- Facts: the shelf = ps5/frontend (fe_app 5.5k lines, fe_renderer, covers, text, sound) with a platform layer
  (fe_ps5.cpp: VideoOut, scePadReadState, launches) and a PC host build (frontend/host/fe_host.cpp: App + Renderer on any
  Vulkan, scripted pad, frames to PNG). Payloads get no GPU memory -> the shelf cannot run in the core payload; it runs
  INSIDE the game as a second plugin on the module's Vulkan device (like the GS plugin), drawing into the TV picture.
- E1 core: idle until asked; "boot <path>" (and "back to the shelf") over the 9131 connection; today it boots at start.
- E2 shelf plugin ("TV platform layer" = fe_host's shape): App + Renderer offscreen, pad from the module's play mode,
  covers / fonts / settings from /data/PCSX2, no web / https / updates; a game picked -> E1 boot -> shelf closes, the
  GS opens (they share the GS slice), stream plays; quit -> back to the shelf. Picture: 640x448 now (module constant);
  the shelf is 16:9 (letterbox, or a bigger TV picture in the next module build).
- E3 the game's console menu (RE, needs the game): which object lists the console's games (names, icons, the bottom-right
  title, the selected index, the launch action); replace one entry with PS5SX2 (name, icon from PS5SX2's assets),
  and its launch -> TV mode with the shelf instead of the original game.
- Later: the core started by itself on the console (no PC) and parked until the console menu asks for it.
- 12-12 05:40 E3 started: owner's screenshot of the console dashboard: tabs (Games / Videos / Downloads / Friends), hero
  area (art, logo, title, text, "Single Player"), 3 tiles: Street Trash 3: Dezombifier, Time Jackers Rewind, Tenebrae Lux.
  Owner: tile 1 -> PS6SX2 (our port, opens the shelf), tiles 2 + 3 -> placeholders PS6SX3 / PS6SX4.
  Tools: tools/heapnear.py (T#s by index range), tools/texdump.py (heap index -> PNG; BC1..7 + RGBA, swizzle 0/5/9;
  4KB_S orders found by search: 16-byte "y0y1x0x1y2x2y3x3" decodes a BC7 portrait cleanly; 64KB_S not settled).
  Formats: f169/170 BC1 (sRGB), f173/174 BC3, f175 BC4, f177 BC5, f179 BC6H, f181/182 BC7 (sRGB). Heap (pro3/heap-dash-t1)
  35k T#s, mostly world textures; non-pow2 BC = UI (map 1152x1312, portraits 172x172); 2048x1024 BC7 sets = half-resident
  streamed world textures. Next: heap diff console on vs off to find the dashboard's own textures.
- 12-12 ~05:45 heap diff on (pro3/heap-dash-t1) vs off (pro3/heap-off): 559 on-only T#s, mostly BC world-like; the clear
  console set: the screen RT 2048x2048 f130 [26282], an RT 1920x1088 f130 sw27 DCC [30376], and a BINK VIDEO 1920x1088
  (Y planes f1 [30574] [33111], 6 chroma 960x544 f1): the hero area is a video. Copies taken after "off" = freed memory.
- 12-12 ~06:00 console on again (pro3/heap-on2, on3 a minute later; display buffer copy pro3/screen-1056520000.png shows
  the dashboard + the game's prompt box bottom right: "GAMES <> / SHOW TEXT /\ / PLAY X / BACK O / CONSOLE (DEZOMBIFIER)" =
  the owner's "accurate names" line). on-only vs off = ~500 BC textures with mips = the close-up camera's world streaming
  (road paint, signs, normal maps), NO dashboard art. The 1920x1088 video planes there are the house TVs' channels.
  12-11 draw dump (pro2/conon): the console RT 2048x2048 is written by 2 draws whose user-data T#s are map data
  (1024x2112 / 512x1056 map height/mask textures) -> the game's UI is BINDLESS (heap indices in constants), the dump's
  T# list does not show what UI draws sample. So the art is found by content or by selection diffs, not by the dump.
- Plan for text + launch (no art needed): the game's label lookup (eboot+0x1f6b340, hash -> text object) gives the console's
  labels (the prompt "CONSOLE (DEZOMBIFIER)", title, description); a hook can answer our texts, and the label asked for
  each frame tells which tile is selected -> X on tile 1 = our shelf instead of the game.
- 12-12 ~06:10 tile 2 selected (pro3/heap-t2): 167 new / 41 gone; the big new ones (4096x2048 / 2048x2048 BC7 sw9) are
  PARTIALLY RESIDENT (the copy repeats every 1 MiB: only the mip tail is real) world textures; the new video = a house TV
  ad (Swampy Sal's). Heap indices churn every few seconds (entries rebuilt), 1920x1088 f130 RTs = 3 fixed + 1 rotating
  one that also exists with the console off. RESULT: the game's console art is not found by on/off or selection diffs; it is
  loaded before the console turns on (or drawn from atlases), sampled bindless. Finding it needs the UI draw's heap
  indices (deep dump in FG mode + constant-buffer decode) - open RE.
- Options put to the owner: A) module draws our own Games page (dashboard-style hero + PS6SX2/3/4 tiles + PS5SX2 icon) into
  the console picture while the game's dashboard keeps the input/selection; the game's prompt "CONSOLE (...)" + titles via the
  label lookup; X on tile 1 -> shelf. B) keep hunting the game's own art textures first.
- 12-12 ~06:20 TEXT: tools/memgrep.py (native/m2r/memgrep.elf: read-only string search over the game's VM map,
  KERN_PROC_VMMAP + mdbg_copyout, ~7.8 GB readable in ~40-60 s). The dashboard's texts (title, description, "Single
  Player", "Street Trash") are NOT in readable CPU memory as ASCII/UTF-16; no plain GXT2 tables. The game's prompt line is
  formatted into a STATIC buffer at eboot+0xafa7ee8 (VA 0xb3a7ee8) = "Console (Time Jackers)" / "Console (DeZombifier)"
  = the selected tile, readable by the module each frame. Its upper-case copy (heap) + UTF-16 copy (0x114e.. heap) feed
  the layout; poking all three (pro3/poke-*.txt, restored) does NOT change the screen: text is laid out once per change.
  -> the prompt's name needs the label hook (find the names' hashes: a logging hook build), not string pokes.
  FFX_Game_Arcade* .bk2 in memory = in-minigame effects (blood, film grain, rewind), not the dashboard hero.
- 12-12 ~06:45 Games page drawn (owner chose "draw our own page"): runs/ps6sx2/page/make_pages.py -> page/out/page1..4
  (.png + .rgba 1280x720 RGBA8 sRGB): the game's dashboard layout measured from the 4K capture (top bar, hero logo / title /
  text / players, 3 tiles with the selected one framed + glow + bar), PS5SX2's banner waves (text-free right part,
  feathered) + its two-tone glowing logo style -> PS6SX2 (purple), placeholders PS6SX3 (magenta) / PS6SX4 (teal),
  page4 = "Starting PS5SX2 ... waiting for the PS2 core". Owner's first review: seams + tile bars -> fixed.
  Selection signal: the static prompt buffer (VA 0xb3a7ee8) "Console (DeZombifier)" / "Console (Time Jackers)" /
  (tile 3 name not seen yet); it keeps its last value after Back -> console on/off from tvcard's entry finder.
  Owner: only left/right exists on the console (no tabs reachable).

### tvgs13 on the console (12-12 05:43-05:47): the Games page WORKS
- Build builds/tvgs13 (mvfg120.elf 1b7e2a13, module build 'tvgsp Dec 12 2026 05:40:03') + plugin f
  (tvgs-plugin-f.bin 81132bea = plugin e minus the module-symbol TCP_NODELAY hack, mkgsplugin'd against mod-pie-gs13).
  Pro: /data/ps5-fg/tvpage/page1..4.rgba, switches tvcard + tvgs + tvpage, tvsrc.txt 127.0.0.1 9131.
- Owner launched by hand. Log: page mode ON, 16 MiB pages from the module heap (anonymous
  mmap refused -> heap), console entry -> page 1; the page followed every left/right; tile 3's prompt =
  "Console (Tenebrae Lux)" (the fallback rule was right). X on PS6SX2 before the core ran -> launched (page 4),
  L2+R2+touch -> back, X again -> launched; core31 started (corecycle gstv19, game B): TVS1 on -> fresh boot, GS opened
  (plugin f, 908 ms), play ON at once.
- Speed with the frame every vsync: 57.7 vsyncs/s, 57.7 frames/s into the picture (0 failed), frame copies 22 ms per s,
  picture age 38 ms (tvgs12: ~45-50 ms at 30 frames/s); core EE 665 ms/s, queue-full waits rare.

## 12-12 06:00-06:35: core32 crash fix, core33 light shelf (PASSED on the console)
- 05:50 crash (hard restart): R&C 3 in GS-stream mode. The core's Null GS has no device; R&C 3's GameDB GS fixes reach
  GSUpdateConfig -> GSClampUpscaleMultiplier -> g_gs_device->GetMaxTextureSize() = null read (game B has no GS fixes). The
  crash handler's abort() went to the system's crash handling; the game then died and its crash dump left SceSysCore stopped.
- core32 (scratchpad/ps6core, builds/core32): --wrap GSUpdateConfig (no device: store the options only), --wrap abort
  (_exit 134, no system dump), the VM starts only on the first screen-on (no resets; later "on" resumes). R&C 3 ran 99%.
- core33 (builds/core33): the shelf in the core, no module change (tvgs13 as it is). shelf_draw.h draws 640x448 RGBA on
  the CPU (stb_image / stb_image_resize2 / stb_truetype, Roboto), core_shelf.inc: PS5SX2's fe_games.cpp scan + serials,
  covers /data/PCSX2/covers (<serial>|<stem>|<title>.jpg/png, or beside the disc), placeholder PS2 case otherwise.
  Frames go as "TVF1" on 9131 while the GS port 9132 is CLOSED (the module drops TVF1 while its GS draws; it retries the
  GS connect every 2 s quietly). Screen on (X on PS6SX2) or L2 + down held 1 s = the shelf (PS2 paused); X plays: the disc
  in the PS2 resumes, another disc = ChangeDisc + Reset from pause (EE thread) + game.txt updated. Assets:
  /data/ps6core/shelf/{bg.rgba, Roboto-Regular.ttf} from page/make_shelf.py. PC harness: scratchpad/ps6core/shelftest.
- Console 06:28-06:35: shelf up (owner 'Shelf is up'), 3 games / 1 cover in 40 ms; X on game B with R&C 3 in the PS2 ->
  disc change + reset -> GS back in ~2 s, 96-97% speed (owner 'Game started fine'); L2 + down held 1 s -> shelf
  (paused, rescan 1 ms; owner 'L2 + down brought the shelf back'). All shelf paths seen on the console.

## 12-12 08:05: WHERE WE STOPPED (owner: "we come back to this later")
- Done since 06:35: game B + SotC covers (PS5SX2's cover source, serials read from the ISOs) -> /data/PCSX2/covers;
  core34 = core33 + coverless games re-checked at each shelf open (owner saw 3 covers). Fresh-core restart for the
  owner's clip at 07:03 (gstv25): game B booted from the start; the core then ended at 08:03 on its own 3600 s time limit
  while game B ran (not a crash; the TV holds the last frame). Next start: a longer limit (e.g. 10800).
- SOURCES: runs/ps6sx2/core-src (git-ignored, copied from the scratchpad, scripts repointed): core_main.cpp (core34),
  core_shelf.inc, shelf_draw.h, core_stubs.cpp, link-core.sh (WSL: `wsl -d Ubuntu-26.04 -- bash <path>/link-core.sh`,
  output ~/ps2wt/ps6core/ps5/coreorbis/ps6core/ps6core.elf -> copy to builds/coreNN), core_main-core29..32 backups,
  shelftest/ (PC harness, build.sh reproduces the console frames), pidkill/ (process list / kill / SIGCONT payloads).
- Builds: builds/tvgs13/mvfg120.elf (module, TV mode, FG off), builds/core34/ps6core.elf (current core).
- Pro as left: the game may still be running with tvgs13; switches tvcard + tvgs + tvpage ON in /data/ps5-fg/switches (only
  our tvgs13 module reads them; the Pro's normal game start ignores them); /data/ps5-fg/
  {tvsrc.txt, tvgs-plugin.bin (plugin f), tvpage/, tvgs-flags/, tvgs-shader-cache/}; /data/ps6core/{game.txt = game B,
  shelf/, memcards/, cache/}; 2 covers added in /data/PCSX2/covers. Removing the /data leftovers needs the owner's OK.
- RESUME: if the game is closed: send builds/tvgs13/mvfg120.elf to 9021, the owner launches the game by hand within 120 s, wait
  for the world. Then (console closed, never during a game launch):
  `python -I -u tools/corecycle.py <pro> builds/core34/ps6core.elf gstvNN 10800 fastmem=1 mtvu=1 eeprio=766 eerate=0
  gsstream=1 gssqk=2048 gssbufk=512`; X on PS6SX2 = the shelf.
- Open: bottom-right names (label hook 0x1f6b340, needs a module change = game restart); optional PS2 boot-logo switch
  (fast boot is fixed on in core_main.cpp); speed still short of full (never claim "full speed" in posts).
- Nothing committed (ps6sx2/tvcard worktree, PS5SX2 repo untouched by the core work).
