# ViTE

**ViTE** (Virtual Text Editor) is a text editor for the Linux desktop that stays quick and light, even with files far too big for most editors. Use it for everyday notes and code, or to open a 10 GB log file on an ordinary laptop.

Version **0.2**

## How fast is it?

Tested on a modest laptop (Intel Core i5-1035G4, 8 GB of memory) with log files of different sizes:

| File | Ready to edit* | Memory ViTE itself uses | Find a word in the whole file |
|---|---|---|---|
| No file | 0.2 seconds | 18 MB | – |
| 1 MB (9 thousand lines) | 0.3 seconds | 19 MB | instant |
| 100 MB (934 thousand lines) | 0.5 seconds | 19 MB | usually 0.2 seconds |
| 1 GB (9 million lines) | about 2 seconds | 20 MB | about 3 seconds |
| 10 GB (93 million lines) | under 30 seconds | 35 MB | about 45 seconds |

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

**Writing and editing**
- Type in several places at once: Alt+Click, or Alt+Shift+Up/Down
- Move lines with Alt+Up/Down
- Drag selected text to move it, or hold Ctrl to copy it
- Undo and redo
- Automatic indentation, using tabs or spaces
- Change text to lower case, UPPER CASE, Title Case or inverted case
- Matching brackets are highlighted

**Finding things**
- Find and replace, with case-sensitive, whole-word and regular expression options
- Search for text that spans several lines
- Filter: show only the lines that match, which is handy for logs
- Go straight to a line number
- Remembers your recent searches

**Your workspace**
- Tabs that you can move to a new window, and reopen if closed by mistake
- See two parts of your work side by side, or one above the other
- Built-in terminal
- Searchable list of recent files
- Line numbers, word wrap, zoom, right margin, overview map, code folding and fullscreen

**Looks**
- Light and dark, with more than 500 themes included
- Add your own VS Code themes by putting them in `~/.local/share/vite/themes/`
- Colored code for C, C++, Python, Shell, JavaScript, TypeScript, Rust, JSON, YAML, HTML, XML, Markdown and `.desktop` files. This is turned off for files over 1 MB or 20,000 lines, to keep them fast.
- Translated, fully or partly, into more than 50 languages

**Looking after your files**
- Recognizes text from other systems and languages (UTF-8, UTF-16, Windows, Chinese, Japanese, Korean, Cyrillic and many more) and saves it back the same way
- Keeps Windows, Linux and old Mac line endings as they were, or converts them if you ask
- Warns you before saving if some characters would be lost
- Tells you when another program has changed the file, and offers to reload it
- Printing

## Handy shortcuts

| Keys | What it does |
|---|---|
| Ctrl+T / Ctrl+W | New tab / close tab |
| Ctrl+Shift+T | Reopen a closed tab |
| Ctrl+S / Ctrl+Shift+S | Save / save as |
| Ctrl+F / Ctrl+H | Find / replace |
| Ctrl+Shift+F | Show only matching lines |
| Ctrl+G | Go to line |
| Ctrl+Z / Ctrl+Shift+Z | Undo / redo |
| Ctrl+` | Show or hide the terminal |
| Ctrl+? | Show the shortcuts window |

## Installing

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

## What's new in 0.2

- Starts about four times faster
- Undo is more reliable, including after Replace All and when the disk is full
- Saving is safer: if a save fails while you are closing, the window stays open
- Uses less memory during long editing sessions
- Mouse-wheel scrolling no longer skips parts of long wrapped lines
- Pasting and moving the cursor work better in very large files
- Editing in several places at once works properly with Enter, Tab, paste and undo
- Many more themes, with more readable colors
- Many crash fixes

## License

GPL-3.0. See [LICENSE](LICENSE).
