# Stealth Focus & Screen-Share Hardening Design

Date: 2026-12-21
Status: Approved

## Goal

Close seven remaining compositor-level side channels by which a native Wayland browser (or screen capture stream) can detect a focus change or an overlay window when `hide_from_screen_share` and `preserve_previous_focus` are enabled in EvilLand.

## Approach

Extend the existing `hide_from_screen_share` and `preserve_previous_focus` window rule semantics without adding new user-facing config flags:

- `hide_from_screen_share = true` additionally hides the window from `ext-foreign-toplevel-list` and `zwlr-foreign-toplevel-management` (including dynamic toggles) and freezes the screenshare overlay cursor position and image while the pointer is over a hidden surface.
- `preserve_previous_focus = true` (with `hide_from_screen_share = true`) additionally preserves `wl_pointer` focus and `PointerLock`, suppresses `zwp_text_input` leave, avoids spurious `wl_data_device` / `zwp_primary_selection` invalidation and re-announcement when selection has not changed (while keeping bidirectional copy/paste working), preserves/restores keyboard layout group and avoids redundant `modifiers` events, and suppresses `ext_idle_notify_v1` activity resets for the preserved client while input targets a hidden window.

## Components

1. **Pointer focus & PointerLock preservation (`src/protocols/core/Seat.*`, `src/managers/SeatManager.*`, `src/desktop/state/FocusState.cpp`)**
   - Add `CWLPointerResource::focusedSurface()` and `CWLPointerResource::releasePressedButtons()`.
   - Track `m_preservedPointerFocus` in `CSeatManager` with a surface-destroy listener and `refreshPreservedPointerFocus()` called from `CFocusState::refreshPreservedFocus()`.
   - When moving pointer focus from a native Wayland window to a `hide_from_screen_share && preserve_previous_focus` window of another client (no DnD, no pointer grab, no session lock), keep the preserved client's `wl_pointer` entered (releasing any pressed buttons cleanly) and keep its pointer constraint (`PointerLock`) active.
   - When returning pointer focus to the preserved surface, skip duplicate `sendEnter` and resume with `sendMotion` + `sendFrame`.
   - When moving to an ordinary third window, `nullptr`, DnD, session lock, or when rules are disabled, release preserved pointer focus with normal `sendLeave` + `sendFrame` and constraint deactivation.

2. **Screenshare cursor freeze (`src/pointer/PointerManager.*`, `src/managers/screenshare/ScreenshareFrame.cpp`)**
   - Cache the last public pointer position (`m_lastPublicPointerPos`) and public cursor image (`m_lastPublicCursorImage` + multi-scale `m_lastPublicCursorImages`) in `CPointerManager`, updated only when the pointer surface is not `Render::surfaceHiddenFromScreenShare(...)`.
   - In `CScreenshareFrame::renderMonitor` and `CScreenshareFrame::renderWindow`, when `m_state.pointerFocus` is hidden from screen share, render the cached public cursor image at the cached public pointer position (and force rendering over filtered monitor frames when software cursors are active).

3. **IME / Text Input (`src/managers/input/InputMethodRelay.cpp`)**
   - Keep `CTextInput` entered for `Desktop::focusState()->preservedSurface()` during `onKeyboardFocus`, avoid duplicate `enter` on return, and route `getFocusedTextInput()` using the real keyboard input surface.

4. **Clipboard & Primary Selection (`src/protocols/core/DataDevice.*`, `src/protocols/PrimarySelection.*`)**
   - Track the last sent selection source and offer per `CWLDataDeviceResource` and `CPrimarySelectionDevice`.
   - Do not mark offers belonging to a preserved client as `m_dead` on focus bounce, and skip re-sending `data_offer` + `selection` when the client already holds a live offer for the current selection (or already received empty selection).
   - Explicitly calling `setSelection` with a new source clears cached state on other devices so copy/paste between browser and hidden window continues to work seamlessly.

5. **Modifiers & Layout Group (`src/protocols/core/Seat.*`, `src/managers/SeatManager.*`)**
   - Track last sent modifier tuple on `CWLKeyboardResource` (`sendModsIfChanged`).
   - Save `m_preservedKeyboardGroup` when entering preserved keyboard focus; restore it via `m_keyboard->updateModifiers(...)` when returning focus to the preserved window; only emit `sendMods` to the preserved client when depressed/latched/locked/group actually changed.

6. **Idle Notify filtering (`src/protocols/IdleNotify.*`, `src/managers/input/InputManager.cpp`, `src/pointer/PointerManager.cpp`)**
   - Extend `CIdleNotifyProtocol::onActivity(wl_client* ignoredClient = nullptr)` to skip updating idle timers owned by `ignoredClient`.
   - Keyboard activity ignores `preservedSurface()->client()`; pointer/touch/tablet activity ignores `preservedPointerFocus()->client()`. System idle daemons continue receiving all activity.

7. **Dynamic `foreign-toplevel` hiding (`src/protocols/ForeignToplevel.*`, `src/protocols/ForeignToplevelWlr.*`, `src/config/shared/actions/ConfigActions.cpp`)**
   - Exclude windows with `hideFromScreenShare().valueOrDefault()` from `windowValidForForeign`.
   - Add `updateWindow(PHLWINDOW)` on both protocols, subscribed to `Event::bus()->m_events.window.updateRules` and invoked from `setprop` when `hide_from_screen_share` changes, dynamically emitting `onUnmap` / `onMap`.

## Verification

- Extend `hyprtester/clients/keyboard-modifiers.cpp` and `hyprtester/src/tests/clients/private-focus.cpp` to cover all 7 behaviors in nested Hyprland.
- Build Hyprland and `hyprtester`, run full `private-focus` test suite (all existing 30 tests + new tests) and unit tests (`ctest`).
- Update `FOCUS_GUARD.md` with the new guarantees and remaining boundaries.
