<div align="center">

<img src="./assets/evilland-header.png" width="540" alt="EvilLand">

<br>

**A Hyprland fork with stealth screen-share exclusion, focus preservation, and hidden-cursor controls.**

Dynamic tiling · Wayland · Lua config · Custom capture & focus primitives

[![Hyprland Fork](https://img.shields.io/badge/Hyprland-0.56.0_fork-ff2a5f?style=for-the-badge)](https://github.com/hyprwm/Hyprland)
![Wayland](https://img.shields.io/badge/Display-Wayland-9b4dff?style=for-the-badge)
![C++26](https://img.shields.io/badge/C%2B%2B-26-ff2a5f?style=for-the-badge)
[![License](https://img.shields.io/badge/License-BSD--3--Clause-9b4dff?style=for-the-badge)](./LICENSE)

**[What EvilLand adds](#what-evilland-adds) · [Configuration](#configuration) · [Build](#build-from-source) · [Testing](#testing) · [Upstream](https://github.com/hyprwm/Hyprland)**

</div>

---

## Overview

**EvilLand** is a fork of **[Hyprland](https://github.com/hyprwm/Hyprland)**, the independent dynamic tiling Wayland compositor. It keeps Hyprland's rendering pipeline, layouts, animations, Lua configuration, plugins, and `hyprctl` IPC intact while adding opt-in compositor primitives for private screen sharing and strict focus control.

The compositor binary remains **`Hyprland`**, configuration uses **`hyprland.lua`**, and **`hyprctl`** remains the control interface.

---

## What EvilLand adds

All fork-specific behaviors are **opt-in and disabled by default**.

| Feature | Behavior | Reference |
| --- | --- | --- |
| `hide_from_screen_share` | Excludes windows or layer surfaces from compositor screen capture and dynamically hides them from `ext-foreign-toplevel-list` and `zwlr-foreign-toplevel-management`. Freezes the captured cursor state over hidden surfaces and keeps the previous active window, IPC title, Socket2 events, and focus history unchanged when interacting on the same workspace and monitor. | [FOCUS_GUARD.md](./FOCUS_GUARD.md) |
| `preserve_previous_focus` | Keeps the previous native Wayland client's `wl_keyboard` focus, `wl_pointer` focus (including `PointerLock`), `zwp_text_input` (IME), and XDG `activated` state while delivering input to a hidden window. Preserves clipboard offers when unchanged, restores keyboard layout on return, and filters `ext_idle_notify_v1` for the protected client. Requires `hide_from_screen_share`. | [SeatManager.cpp](./src/managers/SeatManager.cpp) |
| `focus_guard` | Locks active focus, geometry, and fullscreen/floating state to the protected native Wayland window. Blocks workspace/monitor switches and external keyboard grabs while allowing input delegation only to eligible private floating windows on the same workspace and monitor. Session locks always take priority. | [FOCUS_GUARD.md](./FOCUS_GUARD.md) |
| `hl.dsp.cursor.toggle_hidden()` | Teleports cursor and input into the hidden window while freezing the cursor position on screen capture at its pre-teleport point. Hides the local cursor and suppresses pass-through input outside the hidden window; toggling again restores cursor and input to the original location. | [HiddenCursorController.cpp](./src/pointer/HiddenCursorController.cpp) |

> [!NOTE]
> `preserve_previous_focus` and `focus_guard` require **native Wayland** clients (XWayland is not supported for focus preservation). These features control compositor input and window state — they are **not** an OS-level security boundary (`hyprctl clients`, processes, and compositor logs still reflect real windows). See [FOCUS_GUARD.md](./FOCUS_GUARD.md) for exact scope and limitations.

---

## Configuration

EvilLand uses Hyprland's native **Lua** configuration (`hyprland.lua`). Start from [example/hyprland.lua](./example/hyprland.lua) or the [Hyprland Wiki](https://wiki.hypr.land/configuring/).

### Example: private floating window with preserved focus

```lua
hl.window_rule({
    name = "private-terminal",
    match = { class = "^private-terminal$" },
    float = true,
    hide_from_screen_share = true,
    preserve_previous_focus = true,
})
```

Launch a matching client (for example `kitty --class private-terminal`) and bind the hidden-cursor toggle in `hyprland.lua`:

```lua
hl.bind("SUPER CTRL", "V", hl.dsp.cursor.toggle_hidden())
```

For full keybind workflows (including toggling `focus_guard` and returning input to the protected window), see [FOCUS_GUARD.md](./FOCUS_GUARD.md).

---

## Build from source

Install the build dependencies listed in the [Hyprland installation guide](https://wiki.hypr.land/getting-started/installation/). This repository requires a **C++26**-capable compiler; full dependency definitions are in [CMakeLists.txt](./CMakeLists.txt).

```sh
git clone --recurse-submodules https://github.com/hackerman111/EvilLand.git
cd EvilLand
cmake -S . -B build/evilland -DCMAKE_BUILD_TYPE=Release
cmake --build build/evilland --parallel
```

If you already cloned the repository without submodules:

```sh
git submodule update --init --recursive
```

The resulting compositor binary is `build/evilland/Hyprland`.

> [!IMPORTANT]
> Fork-specific properties require running this fork's `Hyprland` binary. After installing a new build, **restart your compositor session** — `hyprctl reload` only reloads configuration.

---

## Testing

Fork-specific behavior is covered by both unit and nested-compositor integration tests:

- **Screen-share rule unit tests:** [tests/desktop/rule/ScreenShare.cpp](./tests/desktop/rule/ScreenShare.cpp)
- **Private focus & capture integration suite:** [hyprtester/src/tests/clients/private-focus.cpp](./hyprtester/src/tests/clients/private-focus.cpp) — covers keyboard delivery, Wayland focus/activation counters, `wl_pointer` & `PointerLock`, clipboard (`wl_data_device`), layout restoration, `ext_idle_notify_v1` filtering, `foreign-toplevel` hiding, captured cursor freezing, IPC state, and `focus_guard` invariants.

---

## The Hyprland Desktop

Everything from upstream Hyprland remains available:

| Windows & Workspaces | Appearance & Integration |
| --- | --- |
| Tiling, floating, pseudotiling, and fullscreen windows | Gradient borders, blur, shadows, and animations |
| Dwindle, Master, Scrolling, and Monocle layouts | Custom bezier and spring animation curves |
| Dynamic & special workspaces, window groups | Instant config reload on save |
| Window, monitor, and layer rules | Plugin ecosystem & built-in `hyprpm` manager |
| Per-workspace and custom layouts | Socket-based IPC, global shortcuts, and native IME |

---

## Credits & License

Hyprland is created by **vaxerski** and the **[Hyprland contributors](https://github.com/hyprwm/Hyprland/graphs/contributors)**. EvilLand builds on their work and retains the **[BSD 3-Clause License](./LICENSE)**.

Upstream acknowledgements: [wlroots](https://gitlab.freedesktop.org/wlroots/wlroots), [tinywl](https://gitlab.freedesktop.org/wlroots/wlroots/-/blob/master/tinywl/tinywl.c), [Sway](https://github.com/swaywm/sway), [Vivarium](https://github.com/inclement/vivarium), [dwl](https://codeberg.org/dwl/dwl), and [Wayfire](https://github.com/WayfireWM/wayfire).

For any upstream contributions, follow Hyprland's [AI Policy](https://github.com/hyprwm/.github/blob/main/policies/AI_USAGE.md) and [Issue Guidelines](https://wiki.hypr.land/contributing-and-debugging/issue-guidelines/).
