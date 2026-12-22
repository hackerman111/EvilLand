# Stealth Focus & Screen-Share Hardening Implementation Plan

> **For Antigravity:** REQUIRED SUB-SKILL: Load executing-plans to implement this plan task-by-task.

**Goal:** Close all seven compositor-level focus/visibility side channels (`wl_pointer`/PointerLock, screenshare cursor, IME `text_input`, clipboard/primary selection, keyboard modifiers/layout, `ext_idle_notify_v1`, and `foreign-toplevel`) in EvilLand with integration tests.

**Architecture:** Extend `CSeatManager`, `CPointerManager`, `CScreenshareFrame`, `CInputMethodRelay`, `CWLDataDeviceProtocol`, `CPrimarySelectionProtocol`, `CIdleNotifyProtocol`, and `CForeignToplevel*Protocol` using EvilLand's existing `hide_from_screen_share` and `preserve_previous_focus` rules as the single source of truth.

**Tech Stack:** C++26, Wayland server/client protocols, Hyprland/EvilLand, CMake/Ninja, `hyprtester`.

---

### Task 1: Preserve `wl_pointer` focus and `PointerLock`
- **Files:** `src/protocols/core/Seat.hpp`, `src/protocols/core/Seat.cpp`, `src/managers/SeatManager.hpp`, `src/managers/SeatManager.cpp`, `src/desktop/state/FocusState.cpp`
- Add `focusedSurface()` and `releasePressedButtons()` to `CWLPointerResource`.
- Add `m_preservedPointerFocus`, `preservedPointerFocus()`, `releasePreservedPointerFocus()`, and `refreshPreservedPointerFocus()` to `CSeatManager`.
- Update `CSeatManager::setPointerFocus` and `CWLPointerResource` constructor to preserve pointer enter and pointer constraints across hidden private windows.
- Call `g_pSeatManager->refreshPreservedPointerFocus()` from `CFocusState::refreshPreservedFocus()`.

### Task 2: Freeze screenshare cursor position and image over hidden surfaces
- **Files:** `src/pointer/PointerManager.hpp`, `src/pointer/PointerManager.cpp`, `src/managers/screenshare/ScreenshareFrame.cpp`, `src/managers/SeatManager.cpp`
- Track `m_lastPublicPointerPos`, `m_lastPublicCursorImage`, and `m_lastPublicCursorImages` in `CPointerManager`, updated only when the pointer is not over `Render::surfaceHiddenFromScreenShare(...)`.
- Add `syncPublicPointerPosition()` and `publicPointerPosition()` on `CPointerManager` and `usePublicImage` option to `renderSoftwareCursorsFor`.
- Update `CScreenshareFrame::renderMonitor` and `CScreenshareFrame::renderWindow` to draw the frozen public cursor when real pointer focus is on a hidden surface.

### Task 3: Preserve IME (`zwp_text_input`) focus
- **Files:** `src/managers/input/InputMethodRelay.cpp`
- Skip `ti->leave()` for `Desktop::focusState()->preservedSurface()` and skip duplicate `ti->enter()` on return in `CInputMethodRelay::onKeyboardFocus`.
- Ensure `getFocusedTextInput()` uses the active input surface (`g_pSeatManager->m_state.keyboardFocus.lock()` with fallback to `Desktop::focusState()->surface()`).

### Task 4: Prevent redundant clipboard & primary-selection churn on focus bounce
- **Files:** `src/protocols/core/DataDevice.hpp`, `src/protocols/core/DataDevice.cpp`, `src/protocols/PrimarySelection.hpp`, `src/protocols/PrimarySelection.cpp`
- Track `m_lastSentSelection`, `m_lastSentOffer`, and `m_hasSentSelection` on `CWLDataDeviceResource` and `CPrimarySelectionDevice`.
- Keep offers alive for preserved keyboard/pointer clients during focus bounces; skip redundant `data_offer` + `selection` when selection did not change; still deliver genuinely new selections on `setSelection`.

### Task 5: Preserve keyboard layout group and avoid spurious modifier events
- **Files:** `src/protocols/core/Seat.hpp`, `src/protocols/core/Seat.cpp`, `src/managers/SeatManager.hpp`, `src/managers/SeatManager.cpp`
- Add last-sent modifier tracking and `sendModsIfChanged(...)` to `CWLKeyboardResource`.
- Save/restore `m_preservedKeyboardGroup` in `CSeatManager::setKeyboardFocus` and sync mods cleanly on return without redundant events.

### Task 6: Filter `ext_idle_notify_v1` activity for preserved clients
- **Files:** `src/protocols/IdleNotify.hpp`, `src/protocols/IdleNotify.cpp`, `src/managers/input/InputManager.cpp`, `src/pointer/PointerManager.cpp`
- Add `wl_client* ignoredClient = nullptr` to `CIdleNotifyProtocol::onActivity`.
- Pass preserved keyboard client from keyboard activity sites in `InputManager.cpp` and preserved pointer client from pointer/touch/tablet activity sites in `PointerManager.cpp`.

### Task 7: Dynamically hide `hide_from_screen_share` windows from `foreign-toplevel`
- **Files:** `src/protocols/ForeignToplevel.hpp`, `src/protocols/ForeignToplevel.cpp`, `src/protocols/ForeignToplevelWlr.hpp`, `src/protocols/ForeignToplevelWlr.cpp`, `src/config/shared/actions/ConfigActions.cpp`
- Exclude `hideFromScreenShare().valueOrDefault()` in `windowValidForForeign`.
- Add `updateWindow(PHLWINDOW)` subscribed to `Event::bus()->m_events.window.updateRules` and invoked from `setprop` on `hide_from_screen_share` changes.

### Task 8: Build, write integration tests in `hyprtester`, verify, and update `FOCUS_GUARD.md`
- Build `Hyprland` (`cmake --build build --parallel`).
- Build `hyprtester` and extend `hyprtester/clients/keyboard-modifiers.cpp` + `hyprtester/src/tests/clients/private-focus.cpp` with tests for pointer preservation, clipboard stability & cross-window copy/paste, idle notify filtering, foreign-toplevel dynamic hiding, layout/modifier restoration, and screenshare cursor freeze.
- Run all unit tests (`ctest`) and all `hyprtester` `private-focus` + `toplevel-capture` tests.
- Update `FOCUS_GUARD.md`.
