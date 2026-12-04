<div align="center">

<img src="docs/images/icon.png" width="80" alt="">

# WinHandlesPopup

**Find out what's using a file, and free it.**

Right-click any file or folder in File Explorer and choose **What's using this?**
You see which apps have it open, by name and icon, and the safest way to let it go.
Then it can rename, move or recycle the file the moment it's free.

[![Download](https://img.shields.io/github/v/release/mahatab/WinHandlesPopup?label=Download&color=D97757&style=for-the-badge)](https://github.com/mahatab/WinHandlesPopup/releases/latest)
&nbsp;
[![Website](https://img.shields.io/badge/Website-mahatab.github.io-292524?style=for-the-badge)](https://mahatab.github.io/WinHandlesPopup/)

![Windows 10 and 11](https://img.shields.io/badge/Windows-10%201809%2B%20%C2%B7%2011-0078D4?logo=windows11&logoColor=white)
![Signed](https://img.shields.io/badge/installer-signed-10A37F)
![No admin](https://img.shields.io/badge/install-no%20admin%20needed-10A37F)
![Size](https://img.shields.io/badge/size-under%20600%20KB-78716C)
![License: MIT](https://img.shields.io/badge/license-MIT-78716C)
[![Build](https://github.com/mahatab/WinHandlesPopup/actions/workflows/build.yml/badge.svg)](https://github.com/mahatab/WinHandlesPopup/actions/workflows/build.yml)

<br>

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/popup-in-use-dark.png">
  <img src="docs/images/popup-in-use-light.png" width="420" alt="The What's using this? window: Quarterly report.docx is in use by Atlas Notes, with an Exit Atlas Notes button and choices for what to do when it's free">
</picture>

</div>

---

## Why

*"The action can't be completed because the file is open in another program."*
Windows rarely says which program. WinHandlesPopup does, in a second, and helps you
end it without losing work. It's a standalone C version of System Informer's
**Find Handles or DLLs**, with a friendlier window on top. It needs no driver, no
runtime and no admin rights.

## Highlights

|  |  |
| --- | --- |
| 🔍 **Right-click, then "What's using this?"** | Works on files and folders. A folder also finds everything inside it. |
| 🪪 **Real names and icons** | "Atlas Notes", not `ATLSNT64.EXE`, with the publisher and whether it's signed. |
| 🛟 **The gentlest fix first** | **Exit** asks the app to close normally, so it can offer to save. **Restart** is offered for File Explorer and apps that support it. Force close and closing handles are there, behind **More**. |
| ⏳ **When it's free…** | Choose *just tell me*, *move to Recycle Bin*, *rename* or *move*. It watches and does it the moment nothing is using it, then lets you know. |
| 🧭 **The full window** | Open it from the Start menu. Search every handle and DLL on the system as you type, grouped by app, with a details panel that explains each one in plain words. |
| 🌗 **Looks at home** | Follows Windows' light or dark mode, high contrast themes, and your screen scaling. Every prompt opens with the safe choice selected. |

<table>
<tr>
<td width="50%">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/popup-folder-dark.png">
  <img src="docs/images/popup-folder-light.png" alt="A folder in use by two apps, Atlas Notes and Ledger Sheets">
</picture>
<p align="center"><sub>A folder, used by two apps</sub></p>
</td>
<td width="50%">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/popup-free-dark.png">
  <img src="docs/images/popup-free-light.png" alt="Quarterly report.docx is free">
</picture>
<p align="center"><sub>…and the moment it's free</sub></p>
</td>
</tr>
</table>

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/main-dark.png">
  <img src="docs/images/main-light.png" alt="The full window: results grouped by app, with a details panel showing the publisher, start time, path, command line and access in plain words">
</picture>
<p align="center"><sub>The full window: every handle and DLL, grouped by app, with details in plain words</sub></p>

## Install

1. Download **`WinHandlesPopup-2.0.0-Setup.exe`** from the
   [latest release](https://github.com/mahatab/WinHandlesPopup/releases/latest).
2. Run it and choose **Install**. It installs for you only, in
   `%LOCALAPPDATA%\Programs\WinHandlesPopup`, so Windows doesn't ask for admin rights.
3. Right-click any file or folder and choose **What's using this?** On Windows 11,
   it's under **Show more options**.

<p align="center">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/setup-dark.png">
  <img src="docs/images/setup-light.png" width="400" alt="WinHandlesPopup Setup, with switches for the right-click menu, the Start menu and a desktop shortcut">
</picture>
&nbsp;
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/setup-done-dark.png">
  <img src="docs/images/setup-done-light.png" width="400" alt="Setup is done, with a picture of where to find What's using this? in the right-click menu">
</picture>
</p>

Both the installer and the app are signed by **Mahatab Ur Rashid**, through Azure
Artifact Signing, with a Microsoft timestamp. To check a download:

```powershell
Get-AuthenticodeSignature .\WinHandlesPopup-2.0.0-Setup.exe | Format-List Status, SignerCertificate
Get-FileHash .\WinHandlesPopup-2.0.0-Setup.exe -Algorithm SHA256   # compare with SHA256SUMS.txt
```

**Portable:** `WinHandlesPopup-2.0.0-Portable.exe` is the app on its own. Run it
from anywhere, and add the right-click entry from **Options**.

**Updating:** run the new installer. It finds the copy you have, keeps your choices
and closes the app first if it's running.

**Uninstalling:** *Settings > Apps > Installed apps > WinHandlesPopup > Uninstall*.
It removes the app, its right-click entry and shortcuts, and, unless you keep them,
its settings. Files you renamed, moved or recycled with it stay as they are.

**For IT:** `WinHandlesPopup-2.0.0-Setup.exe /S` installs silently with the defaults,
and `/dir <folder>` installs somewhere else. `Uninstall.exe /uninstall /S` removes
it silently. Setup exits with 0 on success, or a Windows error code.

---

## Two views

- **The pop-up** (`--file`, `--folder`, or **What's using this?** in the shell
  context menu) runs a scoped search for one path and groups the results by
  process, with one remediation per process.
- **The full window** (Start menu, `--window`, or **Show all handles** in the
  pop-up) is the system-wide handle and DLL search, with per-handle details:
  object type and name, handle value, object address, granted access and flags.

**Close handle** releases the file without terminating the owner. It opens the
process with `PROCESS_DUP_HANDLE`, re-validates the target (process creation
time, object type and name), then calls `DuplicateHandle` with
`DUPLICATE_CLOSE_SOURCE`. The process isn't told, so its next call on that handle
fails with `ERROR_INVALID_HANDLE`, or worse, hits a reused handle value. Treat it
as a last resort.

## Free a file or folder that is in use

1. Right-click the file or folder and choose **What's using this?**. Or select it
   in File Explorer and press **Win+Shift+U** while the app is running.
2. The pop-up lists the apps using it, by name and icon, with what each one
   is doing ("Has it open for editing") and the safest way to free it first:
   - **Exit** asks the app to close all its windows normally, so it can offer to
     save. It never turns into a force close.
   - **Restart** (File Explorer, and apps that support it) asks Windows to close
     the app and start it again. Apps that haven't told Windows how to restart
     aren't offered this.
   - **Close handle** releases the file without ending the process (see
     [Two views](#two-views)). It's offered first only for processes with no
     window. Under
     **More** are the other choices, including **Force close**. **Unsaved work is
     lost**, and closing a handle can make an app crash.
3. Choose what happens **when it's free**: just tell you, move it to the
   Recycle Bin, rename it or move it. It keeps watching and does this as soon as
   nothing is using it, then shows a Windows notification if you were elsewhere.

**Show all handles** opens the full window for the same file or folder. **Run
as admin** also shows services and other users' apps. As admin, **Delete at
restart** removes a file that can't be freed the next time Windows starts.

To check whether it's free, it opens the file for a moment, sharing nothing,
about once a second, and searches again now and then. Apps that only read a
file's attributes don't count, as they don't stop it being deleted. Nothing
found doesn't prove that it's free: apps may be hidden, some handles don't
respond, and file permissions can also prevent changes.

## Search

```
WinHandlesPopup.exe [text]
WinHandlesPopup.exe --text <text> [--type <type>] [--match-case]
WinHandlesPopup.exe --file <path> [--window]
WinHandlesPopup.exe --folder <path> [--window]
WinHandlesPopup.exe --register | --unregister
```

`--file` and `--folder` open the pop-up. Add `--window` to open the full window
instead.

- **It searches as you type**, once there are three characters, or when you press
  Enter. Esc stops a search.
- **Results are grouped by app**, with its icon, name, publisher and PID. With
  more than eight apps, the groups start closed: click the arrow, or press Right
  and Left. Turn this off under **Options > Group by app**.
- **The chips** above the results show how many of each type were found, and
  show only that type when clicked.
- **Details**, on the right when the window is wide enough, show the app's
  signature, start time, parent, path and command line, and what the handle can
  do in plain words ("Read and write"). Signatures are checked without going to
  the internet.
- **Hover a row** for Copy, Show in folder and Close handle.
- **Drop** a file or folder on the window to search for it.
- **Columns:** right-click the column headers to show Access, Attributes,
  Original name and Object address. Name takes up the remaining width.
- **Text** matches any part of the friendly or original (native) name. Leave it
  empty and press Enter to list everything.
- **Exact file or folder** (under Options, and `--file` or `--folder`) finds
  only that file, so `test.doc` does not find `test.docx`. It ignores case, and
  resolves short names and symbolic links. It also finds the file's alternate
  data streams. A folder also finds everything inside it, but not a folder that
  only starts with the same name. It does not find a file opened through another
  hard link, and deleted or moved files may not be found.
- **Numbers** also match handle values, object addresses and DLL base addresses,
  except in an exact file search. Use decimal (`420`), hexadecimal (`0x1a4`),
  octal (`0o644`) or binary (`0b110`). Handle values and object addresses match
  whatever the type is.
- **`--type`** limits the search itself. DLLs and mapped files are only included
  for `File`.
- **Objects without a name** are left out, even when searching by number. The
  exceptions are ALPC ports and any object that can be described another way,
  such as by its process, account or size.
- Click a column to sort. The sort, column widths and window size are kept.

**Keyboard:** `Ctrl+F` search box, `Enter` search or details, `Esc` stop or
close, `F5` search again, `Del` close handles, `Ctrl+C` copy, `Ctrl+A` select
all, `Down` from the search box to the results, `Ctrl+L` activity.

**Run as admin** (at the bottom) keeps what you have entered, and lets you see
services and other users' programs. Protected processes stay hidden even then:
System Informer needs its kernel driver for those.

"N handles didn't answer", at the bottom right, counts handles that did not
respond within a second. These are usually pipes that another program is
waiting on. They cannot be found by name, because Windows never returns their
name.

**Activity and report** (`Ctrl+L`) lists what was closed, exited, restarted or
changed in this session. **Copy report** puts it on the clipboard, with the
search and the apps found, to paste into a ticket or chat.

**Keep running in the notification area** (under Options) keeps the app open
when you close its window, so that `Win+Shift+U` works at any time.

## Right-click menu

Setup adds the entry for you. Without setup, choose **Options > Add to
right-click menu** in the app, or run `WinHandlesPopup.exe --register` (and
`--unregister` to remove it).

This only changes the app's own entry, for your Windows account. It does not need
admin rights, and is turned off when running as admin, when it could change a
different account's menu. If User Account Control is off, everything may run as
admin, so the entry cannot be added. The app's path must not contain a `%` sign.

The entries are stored in
`HKEY_CURRENT_USER\Software\Classes\*\shell\WinHandlesPopup.FindUsage` (files)
and `HKEY_CURRENT_USER\Software\Classes\Directory\shell\WinHandlesPopup.FindUsage`
(folders). Settings, such as the window's size and recent searches, are in
`HKEY_CURRENT_USER\Software\WinHandlesPopup`.

## Safety

- **Before closing a handle**, it checks the process start time and the object's
  type and name, in case Windows has reused the PID or handle value since the
  search. A tiny gap remains between the check and the close, and unnamed objects
  can only be checked by type. Handles with `HANDLE_FLAG_PROTECT_FROM_CLOSE` are
  refused.
- **Critical processes** (`IsProcessCritical`, such as csrss, smss, wininit,
  services and winlogon, or any process that can't be queried) are never
  terminated. Closing their handles needs `PROCESS_DUP_HANDLE` on a SYSTEM
  process, which a standard user token doesn't get, so unelevated it fails with
  access denied. Elevated, `SeDebugPrivilege` is enabled at startup, and Close
  handle is allowed behind a warning: a handle pulled out from under a critical
  process can take the system down with `CRITICAL_PROCESS_DIED`. Protected
  processes (PP/PPL, such as csrss, smss and lsass with RunAsPPL) still deny the
  access, even to an elevated token with `SeDebugPrivilege`.
- **Before ending a program**, it checks the process start time, then uses that
  same open process, so another program cannot take its place. These are blocked:
  critical processes, processes that cannot be checked, the desktop and taskbar,
  and this app.
- **Exit app** does nothing if the program has a dialog open, or has no window
  that can be closed safely. Console windows are never closed, because that would
  end every program running in them. Some Microsoft Store apps and apps that only
  have a notification area icon also have no suitable window.
- **Restart** uses Windows Restart Manager, and only for apps registered with
  Windows to be restarted. Otherwise nothing is closed. It is off when running as
  admin, so that apps don't start again with admin rights.
- **When it's free**, files go to the Recycle Bin, and renames and moves go
  through Windows, so they can be undone in File Explorer. Windows warns if
  something can't go to the Recycle Bin. **Delete at restart** deletes
  permanently.

## Look

The app matches Synode: its colors, rounded corners, buttons, switches and
prompts. It follows the light or dark setting in Windows. High contrast themes
use their own colors instead. These are standard Windows controls that are drawn
differently, so the keyboard works as usual.

It uses Synode's fonts, Inter and JetBrains Mono, if they are installed.
Otherwise, it uses Segoe UI, and Cascadia Mono or Consolas. Icons come from
Segoe Fluent Icons or Segoe MDL2 Assets. The progress bar and the pulsing dot
stay still when Windows animations are turned off. In prompts that ask for a
choice, the safe choice (No, Cancel or Stop) is always outlined, and is the
default.

## Build and test

Requires Visual Studio 2022 with the *Desktop development with C++* workload.

```
build.cmd           builds bin\WinHandlesPopup.exe and bin\WinHandlesPopup-Setup.exe
build.cmd test      also runs the tests
release.cmd         builds, tests and signs a release into dist\
release.cmd unsigned  the same, without signing
```

The tests only close handles in, or end, helper processes that they started.
They test the right-click menu in a private registry file, not your registry.

`release.cmd` signs with Azure Artifact Signing through `signtool` and Microsoft's
signing client (the `Microsoft.ArtifactSigning.Client` package). Sign in with
`az login` as an account with the *Artifact Signing Certificate Profile Signer*
role, and set `ARTIFACT_SIGNING_DLIB` to its `bin\x64\Azure.CodeSigning.Dlib.dll`.
The account and certificate profile are named in `signing\metadata.json`. The app
is signed first, then built into setup, and then setup is signed.

| File | Contents |
| --- | --- |
| `src/engine.c`, `src/engine.h` | Searching, closing handles and ending programs |
| `src/shell.c`, `src/shell.h` | Command line and right-click menu |
| `src/main.c`, `src/app.rc` | The full window, and the entry point |
| `src/popup.c`, `src/popup.h` | The small "What's using this?" window |
| `src/apps.c`, `src/apps.h` | App names, icons, signatures, and restarting |
| `src/describe.c`, `src/describe.h` | Plain-language descriptions |
| `src/files.c`, `src/files.h` | Checking that a file is free, and changing it |
| `src/explorer.c`, `src/explorer.h` | What is selected in File Explorer |
| `src/settings.c`, `src/log.c` | Settings, and the activity list |
| `src/ui.c`, `src/ui.h` | Synode look: colors, fonts, buttons, chips, menus and prompts |
| `src/setup.c`, `src/setup.rc` | The installer and uninstaller |
| `src/version.h` | The version, for the app and setup |
| `tests/engine_tests.c` | Tests |

## Compared with System Informer

Searches follow System Informer's rules when its kernel driver is not loaded, so
that both give the same results. The differences are:

- **Exact file** is not in System Informer. It also finds sections by the path of
  their file. Other searches show their size instead, as System Informer often
  does.
- **Path prefixes** must end at a path separator. Otherwise, when a volume has no
  drive letter, `HarddiskVolume1` could be mistaken for part of
  `HarddiskVolume10`, and show the wrong path.
- **Unresponsive handles** can differ between any two searches, as each one has
  a second to respond. So can anything that opens or closes in between.
- **Not included:** regular expressions and fuzzy search, Plug and Play device
  names (off by default in System Informer), handle colors, "Go to process", and
  anything that needs the kernel driver (such as ALPC connection and ETW names).
- **Added:** the right-click pop-up, grouping by app, plain-language access rights,
  folder search, Restart, what to do once a file is free, and the installer.

**Driver addresses may not be real.** Recent versions of Windows hide them unless
you run as admin. Like System Informer, the app then makes up addresses starting
at `0xffffffff80000000`, to tell the drivers apart.

## License

MIT. Based on [System Informer](https://github.com/mahatab/systeminformer),
copyright (c) 2022 Winsider Seminars & Solutions, Inc. See `LICENSE.txt`.
See [CHANGELOG.md](CHANGELOG.md) for what's new.
