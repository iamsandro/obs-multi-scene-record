# multi-scene-record

An OBS Studio plugin that lets you record and clip from multiple scenes simultaneously — independent outputs, independent replay buffers, all running in the background while you stream from just one scene.

> This is a fork of [Toni19944/obs-multi-scene-record](https://github.com/Toni19944/obs-multi-scene-record), based on v0.7.3. See [What this fork adds](#what-this-fork-adds).

![Dock panel](dock_it.png)

![Slot configuration](vista_multiple.png)

---

## What this fork adds

- **The dock stays where you put it.** It used to come back hidden and floating every time OBS restarted.
- **Redesigned dock.** Each slot is a row with its own record/stop, orientation and size controls. The scene name is the title, with the linked source and audio track underneath, and the elapsed time while recording.
- **Slot size linked to a source.** Match the OBS canvas, a browser, a window, a camera or any other source with a picture. When it changes size, the slot follows.
- **Horizontal / vertical in one click.** Resizes the linked browser and the slot together. You choose the available sizes and the default for each orientation.
- **Multiview.** A window with a live picture of every slot and its controls: record, stop, orientation and size.
- **Audio from every scene at once.** Scenes that are not on air keep their sound. Optional, off by default.
- **Pause and resume per slot.** Optional, off by default.
- **Selection in sync with the preview.** Click a source in OBS and its slot gets selected, and the other way around. Handy with a "master" scene that contains the sources of all your other scenes.

The dock is in Spanish. The slot configuration window is still in English.

---

## Features

- Independent per-slot recording output — each slot gets its own video pipeline, fully isolated from the stream and from each other
- Independent per-slot replay buffer — save clips from any slot via hotkey or button, not just the active scene
- Replay-buffer-only mode — run a slot with no continuous recording file, clips on demand only
- Background scene rendering — inactive scenes stay rendered and captured without being the active OBS scene
- Per-slot resolution and FPS — each slot can output at a different resolution and frame rate
- Per-slot video encoder selection — picks up all encoders available on your machine (NVENC, AMF, QSV, x264, etc.)
  - You can also use existing slots encoder to reduce encoder overhead.
- Advanced encoder settings (min/max-QP, Dynamic Bitrate, AQ, +more...)
   - These are set to encoder-defaults unless deliberately set by the user. Advanced settings are only enabled when "advanced encoder settings" checkbox is checked.
- Per-slot rate control — introspects the selected encoder's actual supported modes (CBR, CQP, CRF, VBR, etc.), not a hardcoded list
- Per-slot audio encoder selection — choose per slot (AAC, Opus, etc.)
- Per-slot audio track selection — select any combination of OBS's 6 audio mixer tracks per slot
- Per-slot audio bitrate
- Per-slot output directory
- Per-slot container format (MKV, MP4, MOV, FLV, TS)
- Per-slot replay buffer duration
- Per-slot hotkeys — toggle recording and save replay independently for each slot
  - From the dock, use the round red button on the slot's row
- Per-slot pause and resume, saved as a single file without the paused part (optional)
- Slot size linked to the canvas or to a source, plus an editable list of sizes
- Stats — hover a row to see frames, dropped frames and live bitrate; dropped frames also show up on the row itself
- Full persistence — slot configs saved and restored per scene collection; dock settings are shared by all of them
- Dockable UI panel

---

## Installation

### Option 1 — Download the build from GitHub Actions

You need to be signed in to GitHub.

1. Open the [Actions](../../actions) tab and pick the latest successful **main push run**.
2. Under **Artifacts**, download the one with **windows-x64** in its name and extract it.
3. Close OBS.
4. Copy `multi-scene-record.dll` over the one you already have. It is in one of these folders:
   - `C:\Program Files\obs-studio\obs-plugins\64bit\`
   - `C:\ProgramData\obs-studio\plugins\multi-scene-record\bin\64bit\`
5. Open OBS. The plugin shows up as a dockable panel under **Docks**.

Keep the DLL in only one of those folders, otherwise the plugin may load twice. If this is your first install, copy the whole extracted `multi-scene-record` folder to `C:\ProgramData\obs-studio\plugins\`.

The [original releases](https://github.com/Toni19944/obs-multi-scene-record/releases) don't include the changes of this fork.

> **Platform note:** This plugin has only been tested on Windows. Linux and macOS are untested — it may or may not work, and there's no guarantee of support for those platforms at this time.

### Option 2 — Build from source

See [BUILD.md](BUILD.md) for full instructions.

---

## Usage

1. Open the dock via **Docks → Multi-Scene Record** and place it where you want it.
2. Click **+ Agregar** (add) to create a slot — pick your scene, encoder, output path, audio track, etc.
3. In **Match size to**, choose where the slot takes its size from: the OBS canvas, or any visible source of the scene. Leave it in **(manual)** to type the size yourself.
4. Record:
   - The **red circle** on a row starts that slot, and the **red square** stops it.
   - **Grabar todo** (record all) starts every slot. When some are already running it becomes **Grabar los demás** (record the rest).
   - **Detener todo** (stop all) asks for confirmation if more than one slot is recording.
5. Enable the replay buffer in a slot's configuration if you want clipping without a continuous file.
6. Assign hotkeys in OBS Settings → Hotkeys — each slot gets its own toggle and save-replay hotkey.

If the scene has a browser source, its row shows a **pointer** button that opens OBS's **Interact** window, so you can click, type and scroll in the page. In the multiview, double-clicking the picture does the same. Whatever you do in the page shows up in the recording.

The **⋯** menu on each row has **Configurar** (configure), **Guardar replay** (save replay, only if the slot has a replay buffer), **Desactivar slot** (disable) and **Eliminar** (delete). A disabled slot can't be started from the dock or from a hotkey.

### Recording sizes

The horizontal and vertical icons apply the default size for that orientation. The size button next to them lists all the available sizes.

To add or remove sizes, or change the defaults, open **Ajustes** (settings, the sliders icon at the top right). The built-in sizes are 1920x1080, 810x1080, 720x960 and 540x960.

- With a linked browser, both the browser source and the slot are resized. In **(manual)**, only the slot is.
- They don't apply to a slot linked to the canvas, a window or any other source, because the plugin can't resize those.
- A slot records its whole scene, with every visible source in it. The linked source only sets the size, and the other sources don't move.
- If a linked window is closed or minimized, the slot keeps its last size.
- The size can't be changed while the scene is being recorded by a slot.
- The slot uses the size the linked source has **in its scene**. If you scaled it there, the slot gets the scaled size. Odd values are rounded down to even ones.
- Slots record from the top left corner of the scene, so keep the linked source at position 0, 0.

### Multiview

Click the four-tiles icon at the top of the dock. The window shows one tile per slot, with exactly the area that slot records and the same controls as its row in the dock. The border is red while recording, amber while paused and blue when selected.

Above each picture there is an audio bar:

- **Speaker.** Green while sound reaches the slot's own audio tracks, which is what gets recorded. Grey and crossed out after three seconds without any. Hover over it to see why.
- **Volume.** The same control as in OBS's audio mixer, so it changes the recording too. If the scene has several sources with audio, it controls the one chosen in **Match size to**, or else the first one.
- **Headphones.** Click to listen to that scene, even if it is not on air, and click again to stop. It replaces the one you were listening to; **Ctrl+click** adds or removes it without changing the others. It plays on the device set in OBS under **Settings → Audio → Monitoring Device** and doesn't change the slot's recording. If OBS also captures that device as desktop audio, what you listen to gets recorded there too. Closing the multiview stops it.

- **Corners icon**, next to the headphones: shows that scene alone in full screen, with its controls. Click the picture to hide or show them. **Esc** or the same icon goes back to all the scenes.
Below it there is a line for the slot's main source, the one chosen in **Match size to** or else its first browser:

- **Browser:** its address. Type another one and press **Enter** to open it, or press Enter on the same one to reload the page.
- **Window capture:** the captured window. Click to choose another one.
- **Gear:** opens the properties of the source.

- **F11** or **Pantalla completa** switches to full screen, and **Esc** leaves it.
- Only scenes that have a slot are shown.
- Closing the window doesn't stop any recording. It uses some GPU while open, so close or minimize it if OBS starts to lag.

### Audio of scenes that are not on air

OBS only mixes the audio of the scene on air, so a slot recording another scene gets no sound. To change that, turn on **Ajustes → Mantener activo el audio de todas las escenas con slot** (keep the audio of every scene with a slot active).

- All slots share OBS's 6 audio tracks. In **Edit → Advanced Audio Properties**, leave each source only on the track of its own slot. When you turn the option on, the plugin lists the sources that would be heard in another slot's video.
- The audio also goes into OBS's own stream and recording, on those same tracks.
- It works best on OBS 32 or later. On older versions the audio can dip for a moment when you switch scenes with a fade; use the **Cut** transition to avoid it.

### Pausing

Turn it on in **Ajustes → Mostrar el botón de pausa en cada slot** (show the pause button on every slot).

Pausing works on the video encoder, so **each slot needs its own encoder**. If two slots share one and both are recording, the plugin won't let you pause them.

### Master scene

If you monitor everything from one scene, add your sources there with **Add Existing**, not as copies. Selecting a source in that scene then selects its slot, and clicking a row selects its linked source. You can scale and arrange them freely in the master scene: the recording uses the size from each slot's own scene.

---

## Notes

- Slots share OBS's global audio mix — audio routing is configured via OBS's Advanced Audio Properties as usual
- MP4 replay buffers are not recoverable if OBS crashes before the clip is saved. MKV doesn't have this problem — prefer MKV if you're using replay-buffer-only mode
- Slots are completely separate from OBS's main stream and recording. A slot can only share the encoder of another slot, not OBS's main one, so recording with both at once always uses an extra encoder
- Each active slot costs additional encode overhead — plan your encoder choices accordingly. This is also why shared encoder exists.
  - example with 3 slots:  
  - Without shared encoder: 3 encode passes per frame
  - With shared encoder (slots 2+3 depend on slot 1): 1 encode pass per frame, 3 file writers

---

## Support this fork

If the changes in this fork are useful to you, you can support my work on Ko-fi:
https://ko-fi.com/iamsandro

To support the original plugin, visit [Toni19944's repository](https://github.com/Toni19944/obs-multi-scene-record).

---

## Credits and license

Original plugin by [Toni19944](https://github.com/Toni19944/obs-multi-scene-record), created mainly with Claude Code and Spec Kit. This fork builds on that work.

Licensed under the GNU General Public License v2. See [LICENSE](LICENSE). Provided as is, without any warranty.
