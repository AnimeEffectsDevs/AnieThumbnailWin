# AnimeEffects Shell Thumbnailer

A dependency-free Windows shell thumbnail provider for
AnimeEffects project files (`.anie`). It shows the first frame of the project deduced from the keys and the embedded assets, 
the`.anie` format has historically never had a thumbnail in the format itself, and instead of adding one and having only new project versions show their thumbnails this DLL takes the
original imported PSD/ORA layer artwork, together with each layer's canvas
rectangle, plus the object tree that says which layers the project actually
shows. This provider reads both: it selects the visible object-tree layers,
applies their first-frame transforms, depth, opacity, per-layer/folder HSV
filter, PSD blend mode, and PSD clipping masks, etc.,
and composites the result into a 32-bit HBITMAP.

That makes the thumbnails faster to generate and the DLL lightweight, while also making it so we don't need to add more size to the project files themselves:

- No Qt, OpenGL, AnimeEffects install, external image files or traditional renderer, a thumbnail is a fancy file read.
- ~194 KB DLL, static C runtime, no redistributable.
- Bounds-checked parsing against untrusted files (512 MiB file cap, 64 Mpx
  layer cap, node/depth/string limits).
- Implements `IThumbnailProvider` plus `IInitializeWithStream`,
  `IInitializeWithFile`, and `IInitializeWithItem`, which is the normal
  initialization set for Explorer thumbnails.

## Installation
Simply run the [provided installer](https://github.com/AnimeEffectsDevs/AnieThumbnailWin/releases/latest) and sign out of your pc or reboot explorer.
Yes that's it.

## Build

Requires Visual Studio 2022 (MSVC x64) and CMake.

```bat
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

Outputs:

- `build\Release\AnieThumbnail.dll` - the shell thumbnail provider
- `build\Release\anie_thumb_cli.exe` - standalone renderer for testing

## Install

### Installer (system-wide)

Build the installer with Inno Setup 6 (it bundles the Release DLL):

```bat
cmake --build build --config Release
"%ProgramFiles(x86)%\Inno Setup 6\ISCC.exe" installer\AnieThumbnail.iss
```

Run `installer\Output\AnieThumbnail-1.0.0-setup.exe`. Setup copies the DLL to
`%ProgramFiles%\AnieThumbnail`, calls `regsvr32` to register the thumbnail
handler for all users, and notifies the shell. Uninstalling runs
`regsvr32 /u` before removing the files, so no stale CLSID entries remain.

### Per-user (recommended for development, no administrator)

```bat
register-user.bat
```

This writes:

- `HKCU\Software\Classes\CLSID\{D9D580C7-BAE4-47F2-85CC-FFC3DF900F84}`
- `HKCU\Software\Classes\.anie\ShellEx\{e357fccd-a995-4576-b01f-234630154e96}`

No file association is changed; only the thumbnail handler is added.

### System-wide (administrator)

```bat
regsvr32 /s build\Release\AnieThumbnail.dll
```

or per-user through the standard COM path:

```bat
regsvr32 /s /i:user build\Release\AnieThumbnail.dll
```

### Reload Explorer

After registering or rebuilding the DLL, restart Explorer while keeping the
currently open folders:

```bat
powershell -NoProfile -ExecutionPolicy Bypass -File .\reload-explorer.ps1
```

The script captures every open filesystem folder, deletes the per-user
thumbnail databases (`%LOCALAPPDATA%\Microsoft\Windows\Explorer\thumbcache_*.db`),
restarts `explorer.exe`, and reopens one window per folder.

Windows stores thumbnails in shared `.db` databases, not per extension, so this
clears **all** cached thumbnails; `.anie` thumbnails rebuild along with the rest.
Non-filesystem locations (This PC, Quick Access, libraries) are skipped. It
closes all open Explorer windows, so save documents first.

### Uninstall

```bat
unregister-user.bat
```

or `regsvr32 /u build\Release\AnieThumbnail.dll`.

If Explorer keeps showing old icons, restart `explorer.exe` or sign out and
back in. Explorer caches thumbnails per file; changing the handler does not
invalidate existing entries.

## Test

Render any project directly, without the shell:

```bat
build\Release\anie_thumb_cli.exe "C:\path\to\project.anie" out.bmp 256
```

`256` is the longest edge; the aspect ratio follows the project canvas.

The implementation was checked against every project in
`AE ForTesting` (formats 0.5, 0.6, and 0.7), the 0.26 fixtures in the
AnimeEffects source tree, a 0.26 file with an inserted `AUDI` block, and
randomly corrupted project files.

## How it works

`src/anie_format.cpp` implements the minimal read path:

1. `ANIMFX` header, `GLBL` canvas block, optional `AUDI` block.
2. `Resource` block and its `ResNode_` tree (the embedded PSD/ORA layers).
3. For formats before 0.23, the `ObjTree_` block: visible layers, the first
   frame's move/rotate/scale/depth and opacity, per-layer/folder HSV values,
   each ImageKey's mesh origin and blend mode, and clipping relationships
   between siblings.
4. Each selected layer's PackBits RGBA image and its first-frame affine
   transform, including inherited folder transforms and ImageKey offsets.
5. Depth-sorted, clipping-aware blending onto a target canvas scaled to the
   requested thumbnail size (bilinear sampling). The result keeps its alpha;
   projects without a background layer therefore stay transparent and the
   shell composites them over its own surface.

The result is premultiplied BGRA, top-down, matching the `WTSAT_ARGB` HBITMAP
contract.

## Limitations

- The thumbnail is the project's first frame (the stored range start, or 0 in
  older files), never an arbitrary later frame.
- Move/rotate/scale/depth, opacity, image, and HSV keys are selected using
  AnimeEffects' first-frame rules.
- Bone and Pose keys are applied: skinned layers are deformed with the stored
  GridMesh, the serialized bone influence map, and a linear-blend skinning pass,
  so rigged poses are reproduced instead of drawn in the rest pose.
- Still not simulated: MeshKey/FFD vertex animation, layer masks, Blur/Wave
  filters, and folder-level compositing. Clip masks are evaluated in screen
  space after deformation, which matches the viewport for rigid and skinned
  clippers but not for nested group compositing.
- Folder HSV filters are propagated to their child layers and folder clipping
  is approximated per layer (group compositing is not reproduced).
- Object-tree reading covers the legacy key layout used by the reported
  projects (formats 0.4-0.22). Files at 0.23+ use channel tracks; they fall
  back to the embedded artwork with Normal blending.
- Tested on x64 Windows 10/11. Build for x86 separately if a 32-bit Explorer is
  needed (rare on current Windows).

## Files

```
src/anie_format.h/.cpp   .anie parser + compositor
src/provider.cpp         COM IThumbnailProvider, class factory, registration
src/cli.cpp              command-line renderer
res/AnieThumbnail.def    DLL exports
```
