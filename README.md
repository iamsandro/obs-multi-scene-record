# multi-scene-record

An OBS Studio plugin that lets you record and clip from multiple scenes simultaneously — independent outputs, independent replay buffers, all running in the background while you stream from just one scene.

> This is a fork of [Toni19944/obs-multi-scene-record](https://github.com/Toni19944/obs-multi-scene-record), based on v0.7.3. See [What this fork adds](#what-this-fork-adds).

![Dock panel](multi_scene_record_dock.png)
![Slot configuration](multi_scene_record_conf.png)

---

## What this fork adds

- **The dock stays where you put it.** It used to come back hidden and floating every time OBS restarted.
- **Redesigned dock.** Each slot is a row with its own record/stop, orientation and size controls. The scene name is the title, with the linked browser and audio track underneath, and the elapsed time while recording.
- **Slot size linked to a browser source.** Resize the browser and the slot follows. No need to type the resolution twice.
- **Horizontal / vertical in one click.** Resizes the linked browser and the slot together. You choose the available sizes and the default for each orientation.
- **Pause and resume per slot.** Optional, off by default.
- **Selection in sync with the preview.** Click a browser in OBS and its slot gets selected, and the other way around. Handy with a "master" scene that contains the browsers of all your other scenes.

The dock is in Spanish. The slot configuration window is still in English.

---
## Support:
> The links and text in this section belong to the original author, Toni19944.

If you feel like supporting the development, you can do so via ko-fi:  
https://ko-fi.com/tonisins -- if you put "github" in the message I know to use the money directly towards my Claude subscription lol. If not, then I'll just use it for... idk, coffee I guess since I don't drink beer anymore.

## Why this exists

You ever been in that situation where you go "man, I wish I could record while streaming without having my overlays on the recording"? Well, source-record already handles that basically, and is a great plugin for it. Then someone with a very specific request appeared on Reddit and no matter what existing plugin combos I'd use, I couldn't achieve the desired result. So here we are; now you can record and clip separately any scene you want with any overlays/cameras/anything you have in there.  
> - "Slots" in this plugin are completely separate from you main stream/recording. 
Shared encoder option does exist in this plugin, but you can only select the encoder of another existing "slot". So if you want to re-use existing encoder it's best to use only the plugin for recording to reduce encoder overhead. Using main obs recording output with this plugin will always result in one unnecessary encoder instance since that main output is fully separated from the plugin and can't be shared. 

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
- Slot size linked to a browser source, with an editable list of sizes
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
3. If the scene has a browser source, choose it in **Match size to browser**. The slot will take its size from it.
4. Record:
   - The **red circle** on a row starts that slot, and the **red square** stops it.
   - **Grabar todo** (record all) starts every slot. When some are already running it becomes **Grabar los demás** (record the rest).
   - **Detener todo** (stop all) asks for confirmation if more than one slot is recording.
5. Enable the replay buffer in a slot's configuration if you want clipping without a continuous file.
6. Assign hotkeys in OBS Settings → Hotkeys — each slot gets its own toggle and save-replay hotkey.

The **⋯** menu on each row has **Configurar** (configure), **Guardar replay** (save replay, only if the slot has a replay buffer), **Desactivar slot** (disable) and **Eliminar** (delete). A disabled slot can't be started from the dock or from a hotkey.

### Recording sizes

The horizontal and vertical icons apply the default size for that orientation. The size button next to them lists all the available sizes.

To add or remove sizes, or change the defaults, open **Ajustes** (settings, the sliders icon at the top right). The built-in sizes are 1920x1080, 810x1080, 720x960 and 540x960.

- With a linked browser, both the browser source and the slot are resized. Without one, only the slot is.
- The size can't be changed while the scene is being recorded by a slot.
- The slot uses the size the browser has **in its scene**. If you scaled it there, the slot gets the scaled size. Odd values are rounded down to even ones.
- Slots record from the top left corner of the scene, so keep the browser at position 0, 0.

### Pausing

Turn it on in **Ajustes → Mostrar el botón de pausa en cada slot** (show the pause button on every slot).

Pausing works on the video encoder, so **each slot needs its own encoder**. If two slots share one and both are recording, the plugin won't let you pause them.

### Master scene

If you monitor everything from one scene, add your browsers there with **Add Existing**, not as copies. Selecting a browser in that scene then selects its slot, and clicking a row selects its browser. You can scale and arrange them freely in the master scene: the recording uses the size from each slot's own scene.

---

## Notes

- Slots share OBS's global audio mix — audio routing is configured via OBS's Advanced Audio Properties as usual
- MP4 replay buffers are not recoverable if OBS crashes before the clip is saved. MKV doesn't have this problem — prefer MKV if you're using replay-buffer-only mode
- Each active slot costs additional encode overhead — plan your encoder choices accordingly. This is also why shared encoder exists.
  - example with 3 slots:  
  - Without shared encoder: 3 encode passes per frame
  - With shared encoder (slots 2+3 depend on slot 1): 1 encode pass per frame, 3 file writers

---
## This plugin was mainly created using Claude Code + Spec-kit. I'm not a prosessional programmer by ANY metrics, I don't know shit about fuck. Plugin is provided as is, as per license, without any implied warranty. I wish I was in a state in life where I could confidently say that I know every line of code in here, but I'm not. I am working towards it tho. Contributions are always welcome, and greatly appreciated. 
