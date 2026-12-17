# Monitor Sleep

English | [한국어](README.ko.md)

A small Windows tray tool that turns off **just the monitors** while the computer keeps running.
Turn them off with a hotkey, the tray icon or the command line, or have them turn off whenever you lock the computer; move the mouse or press a key to turn them back on.

- Native C, a single ~69 KB executable, no runtime needed
- Two global hotkeys (`Hotkey`, default `Win+Shift+Z`, and an optional `Hotkey2`), tray menu and `--off` command line
- Turns the monitors off whenever the computer is locked (`Win+L` and any other way of locking); on by default
- Optionally locks the computer before the monitors turn off
- Waits until the hotkey is released, so the monitors stay off
- Pressing the hotkey while the monitors are off turns them on, and they stay on
- If another program is using a hotkey, Monitor Sleep starts using it once it is free
- Run at startup (follows Task Manager's startup setting)
- Tray icon that matches a light or dark taskbar

## Installation

There is no installer. Monitor Sleep runs from wherever `monitor-sleep.exe` is.

1. Put `monitor-sleep.exe` in a folder where it can stay, for example `%LOCALAPPDATA%\Programs\MonitorSleep\`.
2. Run it from there.
3. To start it when you sign in to Windows, choose "Run at startup" in the tray menu.

"Run at startup" registers the full path of the exe that is running. If that file is later deleted or moved, Monitor Sleep does not start at sign-in, and no error is shown. Once it runs from its own folder, the downloaded zip or the copy in Downloads can be deleted.

If you move the exe, run it from the new location and choose "Run at startup" again. The item is checked only when the registered path is the exe that is running.

Settings are stored separately in `%APPDATA%\MonitorSleep\monitor-sleep.ini`, so moving or replacing the exe keeps them.

## Usage

```
monitor-sleep.exe                                  run in the tray with the global hotkeys
monitor-sleep.exe --off [ms] [--lock|--no-lock]    turn the monitors off once and exit
```

`--off` is meant for shortcuts and Task Scheduler. It uses the settings file unless overridden for that run:
`ms` replaces `DelayMs` (0-60000), and `--lock` / `--no-lock` replace `LockOnSleep`.

Add `--config <file>` to either form to use a specific settings file instead of the default one. The file is created with the default settings if it does not exist.

Tray icon:

- Double-click: turn off the monitors
- Right-click: open the menu

| Menu item | Action |
|---|---|
| Turn off monitors | Turn off the monitors |
| Also lock the computer | When checked, lock the computer before turning the monitors off |
| Turn off monitors when locked | When checked, turn the monitors off whenever the computer is locked |
| Run at startup | Start Monitor Sleep when you sign in to Windows |
| Edit settings... | Open the settings file in Notepad |
| Reload settings | Apply the settings file again |
| Exit | Quit Monitor Sleep |

Only one tray instance runs at a time. Starting it again shows "Already running in the notification area."

## Settings

Settings are stored in `%APPDATA%\MonitorSleep\monitor-sleep.ini`, created on first run:

```ini
; Monitor Sleep settings. After editing, choose "Reload settings" in the tray menu.
;
; Hotkey, Hotkey2  each turns the monitors off. Modifiers Ctrl, Alt, Shift, Win and one key,
;   joined with '+'. Keys: A-Z, 0-9, F1-F24, Pause, ScrollLock, Insert, Home, End, PageUp,
;   PageDown, Num0-Num9, Space, ...   Leave empty to disable.
;   Win+L cannot be a hotkey (Windows reserves it); use OffOnLock for that.
; DelayMs  wait in milliseconds before the monitors turn off (0-60000).
; LockOnSleep  1 = lock the computer before turning the monitors off, 0 = do not lock.
; OffOnLock  1 = turn the monitors off whenever the computer is locked (Win+L, etc.), 0 = do not.
[Settings]
Hotkey=Win+Shift+Z
Hotkey2=
DelayMs=500
LockOnSleep=0
OffOnLock=1
```

| Key | Default | Meaning |
|---|---|---|
| `Hotkey` | `Win+Shift+Z` | Turns the monitors off. Modifiers and one key, joined with `+`. Leave empty to disable. |
| `Hotkey2` | empty | A second hotkey that does the same. Leave empty to disable. |
| `DelayMs` | `500` | Wait in milliseconds before the monitors turn off (0-60000). |
| `LockOnSleep` | `0` | `1` locks the computer before the monitors turn off. Same as "Also lock the computer" in the menu. |
| `OffOnLock` | `1` | `1` turns the monitors off whenever the computer is locked. Same as "Turn off monitors when locked" in the menu. |

After editing the file, choose "Reload settings" in the tray menu. A key that is missing from the file uses its default.

Hotkeys:

- Both hotkeys do the same thing: they turn the monitors off, locking the computer first if `LockOnSleep=1`.
- If `Hotkey2` is the same as `Hotkey`, it is ignored.
- If a hotkey is in use by another program, a notification says so. Monitor Sleep checks again every 5 seconds and starts using the hotkey once it is free. Until then, use the tray menu or change the hotkey in the settings file.
- `Win+L` cannot be a hotkey because Windows uses it to lock the computer. If it is set as `Hotkey` or `Hotkey2`, it is skipped. To turn off the monitors when you press it, turn on "Turn off monitors when locked".

Turn off monitors when locked:

- With `OffOnLock=1`, the monitors turn off whenever the computer is locked, however it is locked: `Win+L`, Ctrl+Alt+Del > Lock, the Start menu or an automatic lock.
- Monitor Sleep must be running in the tray for this. `--off` does not use this setting.

## How it works

Monitor Sleep creates a message-only window of its own and passes `WM_SYSCOMMAND` / `SC_MONITORPOWER` to `DefWindowProc` for that window.
In the tray application this runs on a worker thread, separate from the thread that handles the tray icon and hotkeys.

Each turn-off goes through these steps:

1. Wait until every key and mouse button is released (up to 5 s). A key released after the monitors are off would turn them back on. This step is skipped when the turn-off was started by the computer being locked (`OffOnLock`), because key state cannot be read reliably on the lock screen.
2. Wait `DelayMs`.
3. If locking is enabled, lock the computer, wait until the lock screen is showing (up to 5 s), then wait 1 s more. The lock screen appearing would otherwise turn the monitors back on. With `OffOnLock`, the computer is already locked, so this step only waits.
4. Turn off the monitors.

Other details:

- The display state is tracked through `GUID_CONSOLE_DISPLAY_STATE`. A hotkey press while the display is off, or within 2 s of it turning on, does not turn the monitors off.
- Locking is detected through session notifications (`WTSRegisterSessionNotification`, `WTS_SESSION_LOCK`).
- A request made while another turn-off is in progress is ignored.
- If the tray icon cannot be added, for example right after sign-in, adding it is retried every 2 s.

> Note: on PCs with Modern Standby (S0 low power idle), such as many laptops, Windows may put the whole system into standby when the display turns off.
> Run `powercfg /a` to see which sleep states are available. On desktops that only support S3, only the monitors turn off.

## Build

Requires MinGW-w64 (`gcc` and `windres`) on PATH.

```powershell
.\build.ps1        # builds dist\monitor-sleep.exe and the tools in dist\
```

The build does not need Python. To change the application icon, regenerate `src/app.ico` with `python tools/make_icon.py` (requires Pillow), then build.

## Test

```powershell
dist\selftest.exe "$PWD\dist\monitor-sleep.exe" 3   # really turns the monitors off and on
```

Exit Monitor Sleep before running `selftest`; it stops with a failure if Monitor Sleep is already running.
`selftest` starts Monitor Sleep with `--config` and its own settings file, `%TEMP%\monitor-sleep-selftest.ini` (hotkey `Ctrl+Shift+M`, `OffOnLock=0`), so your settings are not read or changed.
It watches the display state through `GUID_CONSOLE_DISPLAY_STATE` and checks that:

1. `--off 0` exits on its own with code 0 and the monitors turn off
2. With the hotkey held for 300 ms (sent with `SendInput`), the monitors turn off only after the keys are released, and stay off
3. Mouse input turns them back on, and the tray window then answers a message within 1 s
4. Pressing the hotkey while they are off turns them on, and they stay on

Steps 2 and 3 repeat the given number of times (3 by default).

Do not touch the keyboard or mouse during the test. Real input can turn the monitors on early and show up as a failure.
The lock options are not tested, because that would lock your computer.

Diagnostic tools:

- `dist\probe.exe self-msgonly|self-hidden|bcast-send` logs the display state and how long the turn-off call takes for the chosen way of sending it
- `dist\hungscan.exe` lists top-level windows that do not answer a message within 1 s

## Project layout

```
src/main.c          tray application
src/app.rc          version info, icon and manifest resources
src/app.ico         application icon
src/app.manifest    DPI awareness, asInvoker
tools/selftest.c    end-to-end test
tools/probe.c       turn-off call timing
tools/hungscan.c    unresponsive window scan
tools/make_icon.py  generates src/app.ico
build.ps1           build script
```

## License

[MIT](LICENSE)
