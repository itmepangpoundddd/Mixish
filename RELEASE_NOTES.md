# Mixish 0.0.4

Released 2026-12-05 · [All changes](CHANGES.md)

Fourth public build of Mixish, a live production switcher built on OBS Studio.
0.0.4 finishes the three Must items carried over from 0.0.3 — gapless playlist
playback, Audio Follow Video and the Title input — adds a vMix-style rundown,
opens OBS's MultiView from the top bar, and fixes the transition column so it
survives Windows display scaling. Instant Replay is included as a preview and is
marked **SOON** in the UI.

## Highlights

### Playlist: gapless playback (media sources A/B)

- Every playlist scene now holds two native media sources. The next item is
  preloaded 800 ms before the current one ends, parked on its first decoded
  frame and started 40 ms early while still hidden and muted, so the hand-off at
  the boundary is a visibility and mute swap instead of a file load.
- Measured over 24 boundaries: min 0.60 ms, median 1.10 ms, **p95 1.70 ms**
  (target p95 < 5 ms), no black frames, clean exit.
- Trade-off: the pre-rolled source is already playing at the boundary, so at
  most about one frame of the incoming clip's head is skipped. Items shorter
  than 1.6 s, streams and items with no known duration keep the direct switch.

### Playlist rundown: drag reorder, item status, Clear Queue

- The queue can be reordered by dragging rows in the List tab and in the
  PlayList window. A drop becomes a full permutation and anything else is
  rejected, so a bad drop can neither duplicate nor lose an item; the item on
  air keeps playing.
- Rows show `▶ PLAYING`, `▷ NEXT` and `(missing)`, and a `Clear` button empties
  the queue after a confirmation. Everything is saved with the scene
  collection automatically.

### Audio Follow Video (AFV)

- A per-input `AFV` toggle in the Audio Mixer. While it is on, the input is
  audible only while it is on air (Program, either side of a running transition
  or an active overlay), and the mute is applied only after the fade finishes.
- The user's own mute is stored separately (`mixish_user_muted`) from the AFV
  mute (`mixish_afv`), so switching AFV never loses a manual mute; both survive
  restarts. The input's properties page shows the live AFV state.

### Title input

- New `Title` input type directly below Text (GDI+): a `text_gdiplus` source in
  its own hidden scene, with headline, subline, font, size, text and background
  colour, safe margin, and three presets (Lower third / Full screen / Ticker).
- Edits apply live, Thai text is supported with a Leelawadee UI → Segoe UI
  fallback, and the font auto-fits so a long title wraps inside the safe area
  instead of overflowing. Values are stored as `mixish_title_*` private settings.

### MultiView (phase A)

- A `MultiView` menu in the top bar opens OBS's existing multiview projector as
  a window or full screen on any monitor, with scene names, layout options,
  click-to-preview and double-click to take a scene on air. The vMix-style
  MultiView window is still phase B.

### Transition column no longer collapses at 125-150%

- CUT, FADE, FTB and the 250 / 500 / 1000 / 2000 duration presets are pinned in
  a block with a fixed minimum height, and only the transition list scrolls.
  With Windows scaling at 125-150% on a 1366x768 screen the old layout squeezed
  the column until only CUT was left; the live controls now stay visible and
  reachable.

### Instant Replay — preview, marked SOON

- New `REPLAY` split control on the bottom bar, built on OBS's own replay
  buffer: the text half saves the last buffer length as a file, the gear menu
  starts/stops the buffer, sets the length (15 / 30 / 60 / 120 s) and opens the
  replay folder. Changing the length restarts a running buffer so it applies
  immediately.
- The button shows `SAVING…` while a save runs, is disabled with an explanation
  while the buffer is stopped, and is highlighted while the buffer is active.
  A `SOON` badge marks the feature as a preview.
- Requires the replay buffer to be enabled in Settings → Output. Not yet
  included: automatic hand-off of a saved replay into the Playlist queue.
  Interactive testing of the save path is still pending.

### Other fixes

- Mixish no longer checks for or offers OBS Studio updates (the OBS updater
  would have installed a plain OBS build over Mixish).
- An audio-only HLS stream is no longer flagged `ERROR`; the post-start check
  also accepts audio timestamps.

## Known limitations

- Instant Replay is a preview (`SOON`): no automatic queue hand-off, and the
  save path has not been exercised against a running buffer.
- MultiView phase B (the vMix-style Output + Preview + 8-tile window) is not in
  this build.
- At 150% Windows scaling the Mixish window needs 911 px of height, taller than
  a 1366x768 screen; use 100-125% on such a display.
- Gapless playback skips up to about one frame of the head of the incoming clip.
- AFV mute timing, mouse drag reorder and the Add Input → Title dialog were
  verified in code paths and automated checks, but not with real clicks.
- The installer is not code-signed, so Windows SmartScreen may show
  "Unknown publisher".
- Settings still live in OBS's `%APPDATA%\obs-studio` folder.

## Install

Download `Mixish-Setup-0.0.4-x64.exe` below and run it. A SHA-256 file for the
installer is published next to it. Uninstalling leaves user data in place.
Installing over 0.0.3 keeps the existing scene collections and settings.

## Verification

- Build: RelWithDebInfo x64, `obs-studio.vcxproj`, clean (no errors). The
  release build is configured with `OBS_VERSION_OVERRIDE=0.0.4`, and the
  binaries, splash and installer report `0.0.4`.
- Close test: **50/50 clean open/close cycles** (`WM_CLOSE` only, no mouse or
  keyboard automation), 0 new crash files, 0 crash or unclean-shutdown dialogs.
- Performance: 10-minute Playlist run (six 4 s clips, loop + auto next) —
  CPU avg **1.94%** / p95 2.49% / max 3.74% of 8 logical CPUs, working set
  312.9 → 273.9 MB, 157 gapless hand-offs, clean exit.
- Playlist gapless: 24 boundaries, p95 1.70 ms. Playlist drag reorder self-test:
  p95 6.33 ms. Title live edit: p95 8.91 ms.
- DPI/layout: measured at 1366x768 @100/110/115/125/150% and 1920 width
  @100/125/150%; screenshots in `screenshots/dpi-n5/`. 1920x1080 at true 1080
  height is not testable on the 1366x768 test machine.

## License

Mixish is based on OBS Studio and is licensed under GPL-2.0-or-later. All
original OBS Studio copyright and license notices are kept; see `COPYING`.

---

## สรุปภาษาไทย

- **Playlist ไร้รอยต่อ**: ใช้มีเดียซอร์ส A/B preload ล่วงหน้า 800 ms — วัด 24
  รอยต่อได้ p95 **1.70 ms** (เป้า < 5 ms) เสียหัวคลิปใหม่ไม่เกิน ~1 เฟรม
- **คิวแบบ rundown**: ลากเรียงลำดับได้, ป้าย `PLAYING` / `NEXT` / `(missing)`,
  ปุ่ม Clear Queue พร้อมยืนยัน — บันทึกอัตโนมัติกับ scene collection
- **AFV**: ปุ่มต่อช่องใน Audio Mixer, ตัดเสียงหลัง fade จบ, mute ของผู้ใช้ไม่หาย
- **Title input**: ข้อความ/lower-third แก้สด รองรับไทย + 3 preset + auto-fit
- **MultiView ระยะ A**: เมนูบนท็อปบาร์เปิด multiview ของ OBS (หน้าต่าง/เต็มจอ)
- **แก้ transition column**: ที่ Windows scaling 125–150% ปุ่ม CUT/FADE/FTB และ
  250/500/1000/2000 ไม่ถูกบีบหายแล้ว — มีเฉพาะ list ที่เลื่อน
- **Instant Replay (preview, ป้าย SOON)**: ปุ่ม REPLAY บนแถบล่าง เซฟ replay
  buffer ของ OBS (15/30/60/120 วิ) ยังไม่มี auto-queue เข้า Playlist และยังไม่ได้
  ทดสอบกดจริง
- **ความเสถียร/ประสิทธิภาพ**: ปิด-เปิด 50/50 รอบสะอาด, เล่น Playlist 10 นาที
  CPU เฉลี่ย 1.94% (p95 2.49%), RAM 313 → 274 MB
- ข้อจำกัด: Instant Replay ยังเป็น preview, MultiView ระยะ B ยังไม่ทำ, จอ
  1366×768 ที่ scaling 150% หน้าต่างสูงเกินจอ, ตัวติดตั้งยังไม่เซ็นชื่อ
