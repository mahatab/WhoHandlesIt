# Changelog

## 2.1.1 — 2026-12-05

### Changed

- **The brand, everywhere.** The "It" in WhoHandlesIt is in the accent color
  in the Setup window and the About box, as on the website and in the video.

## 2.1.0 — 2026-12-05

### Changed

- **Renamed to WhoHandlesIt** (formerly WinHandlesPopup). The app, the
  installer, the settings key (`HKCU\Software\WhoHandlesIt`), the right-click
  entries and the install folder all use the new name. Settings from
  WinHandlesPopup are not carried over: uninstall WinHandlesPopup 2.0 from
  Installed apps before installing.

### New

- **About WhoHandlesIt**, under Options: the version, copyright and a link to
  the website.
- **The license comes with the app.** Setup installs `LICENSE.txt`, with
  System Informer's copyright notice, next to the app, and both exes carry it
  inside.

### Fixed

- A search could freeze for good, in two ways:
  - On a busy PC, when a handle's name took too long to read, the helper
    thread reading it could be stopped while it was still starting, which
    left a lock in Windows held forever. It is now only stopped once it has
    started.
  - Names of objects other than files were read with no time limit, and one
    could block forever. Every name now gets the same 1-second limit.

- The pop-up could crash after you confirmed **Close handles**, **Exit** or
  **Force close** if its background re-check finished while the confirmation
  was open. It now waits until the confirmation or menu closes.
- An app with no window was offered **Exit**, which can't work. It is now
  offered **Close its handle**, as intended. The full window no longer offers
  **Exit app** for it either.
- Right after an app was asked to exit, the pop-up could show an out-of-date
  check, briefly offering to close the handle of the app that was exiting.

## 2.0.0 — 2026-12-04

The "What's using this?" release. WinHandlesPopup now explains what's holding a
file in plain words, helps you free it safely, and finishes the job for you.

### New

- **The "What's using this?" pop-up.** Right-click any file or folder. A small
  pop-up opens next to it and lists each app using it, with its real name, icon
  and what it's doing, and the gentlest way to free it first: Exit, Restart or
  Close handle (releases the file without ending the process). Force close and
  the rest are under **More**.
- **Real app names, icons and publishers.** From the service name, the file's
  description or the exe name, with "File Explorer" for explorer.exe. Signatures
  are checked offline, in the background.
- **Restart** for File Explorer and apps registered with Windows Restart Manager.
- **When it's free…** just tell me, move to Recycle Bin, rename or move. It
  watches the file and does it the moment nothing is using it, then flashes the
  window and shows a notification if you were elsewhere. As admin, **Delete at
  restart** is there for files that can't be freed.
- **Folders.** A new right-click entry for folders, which finds everything
  inside the folder. Entries added by version 1 get it automatically.
- **Results grouped by app**, which start closed when there are many.
- **Details panel**: signature, start time, parent app, path, command line, and
  what each handle can do, in plain words ("Read and write").
- **Search as you type**, with type chips that show the counts and filter by type.
- **Drop a file** on the window, **Win+Shift+U** for the file selected in File
  Explorer, and an optional notification area icon.
- **Activity list and Copy report** (Ctrl+L), to paste into a ticket or chat.
- **A signed installer** that needs no admin rights: right-click entry, Start
  menu and desktop shortcuts, Installed apps entry, updates in place, and an
  uninstaller that cleans up after itself. Silent install with `/S`.

### Improved

- A status bar at the bottom replaces "timed out" in the title, with a tooltip
  that explains handles that didn't answer.
- Settings moved into an **Options** menu. Columns are chosen by right-clicking
  the header, and the Name column fills the window, so there's no sideways scroll.
- Hover a row for Copy, Show in folder and Close handle.
- A progress bar while searching, and a starting screen with recent searches.
- The window's size and position, columns and sort order are remembered.
- Critical processes (`IsProcessCritical`) are labelled. Closing their handles
  shows a stronger warning, and unelevated the pop-up disables it, since Windows
  denies `PROCESS_DUP_HANDLE` on them anyway.

### Fixed

- The pop-up could stay on "Checking" if a search finished at the same
  moment it was started again.

## 1.0.0

The first version: a standalone C version of System Informer's **Find Handles or
DLLs**, with exact file search, closing handles and ending apps safely, a
right-click entry for files, and the Synode look in light and dark mode.
