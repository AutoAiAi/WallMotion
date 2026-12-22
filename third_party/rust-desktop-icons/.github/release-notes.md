## What's new in Rust Desktop Icons 1.6.0

### New

- **Option to open with a single click (#8):** icons open with one click, a double click or as in File Explorer, your choice.
- **Option to lock a fence's icons (#9):** its icons can no longer be moved, deleted or renamed by mistake; new files still come in.
- **New short context menu (#10):** right-clicking an icon opens a short, instant menu where you pin your Windows commands; Shift+right-click opens the full menu.
- **Customize one fence from its right-click menu:** Customize… sets its look and behavior without touching the others.
- **Change an item's icon from its right-click menu:** Change icon… gives a file, folder or shortcut the icon you choose; Restore icon brings its own back.
- **Insert empty spaces and separators from the right-click menu:** Insert ▸ Empty space or Separator gives a fence some air, and they move like icons.
- **Move tabs from a fence's right-click menu:** Move tab left or right (up or down on a side bar).
- **Setting for each corner's radius:** each corner of the fences has its own radius, from square to 16 px.
- **Option to search as you type:** in Behavior ▸ Opening, typing a letter filters the fence.
- **Bar shown outside a fence without a title area:** the bar appears above the fence when there is room, without covering the icons.
- **Rename with a slow click:** a second click on the name of a selected icon renames it, as in File Explorer.
- **Detection of a Desktop synced by OneDrive:** the app offers once to keep the files on the desktop.

### Improvements

- **New default, files kept on the desktop:** on a new install, a fence only hides their icons, so File Explorer, OneDrive and your scripts still find them; your current setting does not change.
- **New soft visual style:** settings, menus, messages, the update window and search share one style, with rounded cards and tinted icons.
- **Settings window reorganized:** General, Appearance, Behavior, Keyboard shortcuts and Privacy, with drop-down lists, keyboard scrolling and a link to reset each changed setting.
- **Fence menu reorganized:** right-clicking groups the actions by intent in a compact menu with instant submenus.
- **Filter window redesigned:** Filter files explains how filters work and lists the active ones, each removable with ✕.
- **Live icon reordering:** while you drag, the other icons glide to their new place.
- **More natural icon selection:** it clears when an icon opens or you click elsewhere, and Ctrl + rubber band extends it instead of replacing it.
- **Better performance:** text draws faster, thumbnails are reused, the configuration is only written when it changes and keep-on-desktop mode no longer works for nothing.

### Fixes

- **Crashes fixed:** Sort now on a shortcut that is not a game, a click on a name in a very narrow fence or a selection in a small note no longer close the app.
- **Network freezes fixed:** a portal, shortcut or drop from an offline share no longer waits for the network.
- **Faster right-click:** on shortcuts and programs, it is as fast as in File Explorer (it took up to 0.3 s longer with an NVIDIA graphics card).
- **Better protected configuration:** a locked backup no longer blocks saving nor gets replaced by an empty one, a lost configuration is reported, and imports no longer pin old files.
- **More reliable keep-on-desktop mode:** turning it on just before a logoff finishes at the next start, and Public desktop shortcuts no longer move while the mode is off.
- **Automatic sorting fixed:** a file arriving during a pass is sorted next, a folder still being copied waits for the end, and a file taken out of a fence to the desktop stays there.
- **Undo (Ctrl+Z) fixed:** it no longer undoes an older action after a move Windows made or an automatic sort, keeps the tab shown and gives a name its right case back.
- **Better protected files:** a read-only or customized folder keeps its settings across drives, a name ending in a dot targets the right file, and interrupted copies are cleaned up.
- **Keyboard shortcuts fixed:** AltGr no longer triggers shortcuts, and Shift+F10 or the Menu key open the selected icon's menu, else the fence's.
- **Privacy mode fixed:** names stay masked after a peek, and so do the drag image and the rename box.
- **More reliable Hide all:** desktop icons come back after a crash, and Hide all survives an Explorer restart, a logoff or an update.
- **Fence position fixed:** a fence off every screen comes back, a fence opened by hovering rolls up under a window, and a fence without a title at the top of the screen no longer leaves a gap.
- **Cut texts fixed (125 to 175 %):** messages and settings show their texts whole, and a long list of errors keeps its buttons on screen.
- **Folder opened inside a fence fixed:** Open folder opens that folder, and a drop on the bar lands in it.
- **Other fixes:** Open file location and Change icon follow shortcuts with arguments, a system icon dropped on a note no longer disappears, closing the update window during the download cancels the install, names Windows reserves are refused, and search ignores more accents.
