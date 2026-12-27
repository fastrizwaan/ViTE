# ViTE

**ViTE** (Virtual Text Editor) is a text editor for the Linux desktop that stays quick and light, even with files far too big for most editors. Use it for everyday notes and code, or to open a 10 GB log file on an ordinary laptop.

Version **0.4.2** · [Download](https://github.com/fastrizwaan/ViTE/releases/latest)

![The Meditations of Marcus Aurelius open in ViTE, with the overview map on the right](screenshots/editor.png)

## How fast is it?

Tested on a modest laptop (Intel Core i5-1035G4, 8 GB of memory) with log files of different sizes:

| File | Ready to edit* | Memory ViTE itself uses | Find a word in the whole file |
|---|---|---|---|
| No file | 0.2 seconds | 18 MB | – |
| 1 MB (9 thousand lines) | 0.3 seconds | 19 MB | instant |
| 100 MB (934 thousand lines) | 0.5 seconds | 19 MB | usually 0.2 seconds |
| 1 GB (9 million lines) | about 2 seconds | 20 MB | about 3 seconds |
| 10 GB (93 million lines) | about 30 seconds | 35 MB | about 45 seconds |

\* From starting ViTE until the text is on screen.

- **Scrolling is smooth** (60 frames per second) at every size, 10 GB included.
- **Typing feels immediate.** In the middle of a 10 GB file, letters normally show up on the next screen refresh.
- **Jumping anywhere** in the file, even to the far end, is just as quick.
- **Saving, and Replace All in big files, depend on your disk,** because the whole file is written out again. Saving 1 GB took about 13 seconds here.

**About memory:** a system monitor may show a much higher number for a big file. The rest is mostly the system keeping recently read parts of the file handy, and it takes that memory back when other programs need it. With no file open, that total was about 90 MB, including libraries shared with other apps.

These are results from one computer. Yours will differ, mostly depending on how fast your disk is.

## Why it stays light

Most editors load the whole file into memory. ViTE leaves it on disk and only prepares the part you are looking at. Your changes, undo history and large copies are kept on disk too.

This means big edits need some free disk space. The temporary files disappear when you close ViTE.

## Features

Most of these are in the main menu (☰), under **View** and **Document**, or in Preferences.

### Finding your way in a file

![Only the lines of a book that mention nature, each with its real line number](screenshots/filter.png)

- **Filter lines** (Ctrl+Shift+F) hides every line that doesn't match what you type. Type `error` in a huge log and only the error lines are left, still with their real line numbers. Copying from the filtered view copies only the lines you see, so it is also a quick way to pull a few lines out of a big file. Close the filter and everything is back.
- **Find and replace** (Ctrl+F, Ctrl+H) can match upper and lower case, whole words only, or patterns (regular expressions). It can also look for text that spans several lines. Your earlier searches are remembered.
- **Go to line** (Ctrl+G) takes you straight to a line, for example when an error message says "line 482".
- **Overview map** shows a tiny picture of the file along the side. Drag or click it to move around, and spot long blocks or gaps at a glance.
- **Code folding** lets you tuck away the parts you aren't working on: point at the line numbers and click the small arrow beside a block. Good for seeing the outline of a long program or settings file. It is off until you turn it on, and needs a file type that ViTE recognizes.

### Seeing more at once

![Two parts of the same file side by side, with the terminal below](screenshots/split.png)

- **Split view** (Split Right, Split Down) shows the same file twice, each half scrolling on its own. Read the top of a file while you write at the bottom, and edits appear in both halves at once. Each half can also have its own filter: keep only the errors in one, and the full log around them in the other.
- **Built-in terminal** (Ctrl+`) opens below your text, already in the folder of the file you are editing. Run your script or a command without leaving the window.
- **Tabs** keep many files in one window. Drag them into order, move one to a new window for a second screen, or bring back the one you just closed with Ctrl+Shift+T.
- **Recent files** are listed next to the Open button, with a search box. You can also drop files onto the window to open them.

### Reading comfortably

![Finding a word in Walden, in the Rosé Pine theme](screenshots/dark.png)

- **Word wrap** fits long lines to the window, so you never scroll sideways to read a paragraph. Turn it off to keep tables and logs lined up.
- **Zoom** (Ctrl+Plus, Ctrl+Minus) and your choice of font
- **Fullscreen** (F11) for writing without distractions
- **Line numbers, current line highlight and matching bracket highlight** help you keep your place
- **Right margin** draws a line at the width you choose, to keep your lines from getting too long
- **More than 500 themes**, light and dark. Add your own VS Code themes by putting them in `~/.local/share/vite/themes/`.
- **Colored code** for C, C++, Python, Shell, JavaScript, TypeScript, Rust, JSON, YAML, HTML, XML, Markdown and `.desktop` files. If ViTE guesses wrong, choose the file type yourself. To stay fast, files over 1 MB or 20,000 lines open as plain text.

### Writing and editing

![A small JavaScript program in the Dracula theme](screenshots/code.png)

- **Several cursors** let you type in many places at once. Alt+Click where you want them, or press Alt+Shift+Up/Down to add one above or below. Handy for changing the same thing on ten lines.
- **Move lines** up or down with Alt+Up/Down, to reorder a list without cut and paste. Alt+Left/Right moves the selected text or the word at the cursor.
- **Drag and drop** selected text to move it, or hold Ctrl to copy it
- **Change case** of the selected text to lower case, UPPER CASE, Title Case or inverted (right-click menu)
- **Automatic indentation** starts a new line where the last one started, using tabs or spaces
- **Undo and redo**, even after replacing text throughout a big file

### Looking after your files

- **Text from anywhere.** ViTE recognizes files from other systems and languages (UTF-8, UTF-16, Windows, Chinese, Japanese, Korean, Cyrillic and many more) and saves them back the same way. To convert a file, pick another encoding from the status bar or the Document menu and save.
- **Line endings** for Windows, Linux and old Mac files stay as they were, even in a file that mixes them, or can be converted. Useful when a script from Windows won't run on Linux.
- **A warning before anything is lost**, if some characters can't be saved in the encoding you chose
- **Outside changes noticed.** If another program changes your open file, ViTE shows the new text and keeps your place. If you have edited the file, or it is bigger than 32 MB, ViTE offers to reload it instead. F5 reloads it any time.
- **Nothing overwritten by accident.** If the file on disk is newer than the text you see, saving asks first. Files you may not change are marked Read-Only and stay as they are.
- **Printing** (Ctrl+P) with the file name and page numbers on each page, and line numbers if you have them turned on

ViTE speaks 50 languages, including right-to-left ones such as Arabic, Persian and Hebrew, and four more in part (Abkhaz, Friulian, Interlingue and Kabyle). It follows your system language. Many of the translations were made by machine, so if something reads oddly in your language, please [tell us](https://github.com/fastrizwaan/ViTE/issues) or fix its file in the `po` folder.

## Handy shortcuts

| Keys | What it does |
|---|---|
| Ctrl+O | Open a file |
| Ctrl+T / Ctrl+W | New tab / close tab |
| Ctrl+Shift+T | Reopen a closed tab |
| Ctrl+S / Ctrl+Shift+S | Save / save as |
| Ctrl+F / Ctrl+H | Find / replace |
| Ctrl+Shift+F | Show only matching lines |
| Ctrl+G | Go to line |
| Ctrl+Z / Ctrl+Shift+Z | Undo / redo |
| Ctrl+Plus / Ctrl+Minus / Ctrl+0 | Zoom in / out / back to normal |
| F5 | Reload the file |
| F11 | Fullscreen |
| Ctrl+` | Show or hide the terminal |
| Ctrl+? | Show the shortcuts window |

## Installing

Get ViTE from the [download page](https://github.com/fastrizwaan/ViTE/releases/latest). Most computers need the **x86_64** file; **aarch64** is for ARM.

**AppImage** (nothing to install): allow the file to run, then open it.

```sh
chmod +x ViTE-*.AppImage
./ViTE-*.AppImage
```

**Flatpak** (adds ViTE to your app menu):

```sh
flatpak install --user ./ViTE-*.flatpak
```

The Flatpak is kept apart from the rest of your system. It opens and saves files anywhere through the file chooser, but its terminal only sees your Documents folder and the few programs that come with the Flatpak. For a terminal with all your own programs, use the AppImage.

### Building it yourself

**As a Flatpak** (needs `flatpak-builder`):

```sh
cd flatpak
./install.sh
```

**Directly on your system:**

```sh
./install.sh
```

**Just try it, without installing:**

```sh
meson setup build --buildtype=release
ninja -C build
./build/vite
```

The last two need Meson, Ninja, a C compiler and the development packages for `gtk4`, `libadwaita-1` and `json-glib-1.0`. Two more are optional: `uchardet` recognizes more text encodings, and `vte-2.91-gtk4` adds the terminal.

## What's new in 0.4.2

- Tabs now use the standard GNOME tab bar, also when you drag them into order or to another window

### Earlier, in 0.4.1

- The Flatpak notices when another program changes a file that you opened with the file chooser
- F5 reloads a file right after you open it, not only after saving or switching tabs

### Earlier, in 0.4

- Fixed a crash, with loss of unsaved text, when another program shortened or rewrote an open file
- When another program changes an open file, ViTE shows the new text and keeps your place
- Saving asks before it replaces a newer version of the file
- Files you may not change are marked Read-Only and are no longer replaced
- Files that mix different line endings keep them, until you choose one

### Earlier, in 0.3

- Brackets that close on a later line get the color of their opening bracket, instead of red
- Better colors for Shell and Rust, and for text in quotes in other languages
- The match for the bracket at the cursor is found much farther away
- The overview map matches the page when long lines wrap, also when you drag it

### Earlier, in 0.2

- Starts about four times faster
- Undo is more reliable, including after Replace All and when the disk is full
- Saving is safer: if a save fails while you are closing, the window stays open
- Uses less memory during long editing sessions
- Mouse-wheel scrolling no longer skips parts of long wrapped lines
- Pasting and moving the cursor work better in very large files
- Editing in several places at once works properly with Enter, Tab, paste and undo
- Many more themes, with more readable colors
- The whole app is translated into 50 languages, including the right-click menu and the app menu entry
- Ready-made downloads: an AppImage and a Flatpak
- The terminal is back in the Flatpak, which now asks for fewer permissions
- Many crash fixes

## Made with AI assistance

ViTE is developed with the help of AI: parts of its code and documentation were written with [Claude](https://claude.com/claude-code), Anthropic's AI assistant. If something doesn't work as it should, please [report it](https://github.com/fastrizwaan/ViTE/issues).

## License

GPL-3.0. See [LICENSE](LICENSE).
