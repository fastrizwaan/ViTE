# ViTE

**ViTE** (Virtual Text Editor) is a GTK4 / Libadwaita text editor built to open and edit very large files — logs, dumps, dictionaries — without loading them into memory.

Version **0.2**

## How it handles huge files

- **Memory-mapped files.** The file you open is mapped with `mmap`, not read into RAM.
- **Disk-backed piece table.** Edits are stored as pieces in a splay tree that point at the original file or at an append-only buffer on disk, so inserting or deleting anywhere is cheap regardless of file size.
- **Disk-backed undo and clipboard.** Undo/redo history and large copies are written to temporary files instead of being held in memory. If the disk fills up, undo history is dropped safely instead of being left inconsistent, and the document stays marked as modified.
- **Encoding conversion on disk.** Files in UTF-16, UTF-32 and other encodings are converted to UTF-8 into a temporary file on load and converted back on save.
- **Virtualized rendering.** Only the visible part of the document is laid out; very long lines (over 1 MB) are drawn in chunks.

Temporary files are kept in the user cache directory, not `/tmp` (which is often RAM-backed tmpfs): `~/.cache/vite/` for a local install, `~/.var/app/io.github.fastrizwaan.ViTE/cache/vite/` for the Flatpak. They are unlinked as soon as they are created, so they disappear when ViTE exits, and leftovers are cleaned at startup.

## Features

**Editing**
- Multiple cursors (Alt+Shift+Up/Down), move lines (Alt+Up/Down)
- Auto-indent, insert/overwrite mode, change case (lower, upper, title, invert)
- Matching-bracket highlight
- Undo/redo (Ctrl+Z, Ctrl+Shift+Z / Ctrl+Y), grouped per operation

**Viewing**
- Tabs; tabs can be moved to a new window
- Split view, side by side or stacked
- Embedded terminal (when built with VTE)
- Line numbers, current-line highlight, right margin, minimap, code folding
- Word wrap, zoom
- Syntax highlighting: C, Python, Shell, JavaScript, Rust, YAML, XML, Markdown, `.desktop`

**Search**
- Find and replace: regex, case-sensitive, whole word, multi-line queries
- Find/replace history
- Filter mode: show only the lines that match
- Go to Line (Ctrl+G)

**Files**
- Encodings detected automatically (uchardet): UTF-8, UTF-16/32 LE/BE, ISO-8859-*, Windows-125x, KOI8-R/U, DOS code pages, Shift_JIS, EUC-JP, ISO-2022-JP, GB18030, GBK, Big5, EUC-KR, TIS-620
- Line endings (LF, CRLF, CR) detected and preserved; changeable from the status bar or the Save dialog
- Warns before saving characters the target encoding cannot represent
- Detects changes made by other programs and offers to reload
- Printing

**Appearance**
- Light and dark themes; VS Code themes can be converted with `vscode2vite-yaml-theme.py`

## Building

Dependencies: `gtk4`, `libadwaita-1`, `json-glib-1.0`, plus optionally `uchardet` (encoding detection) and `vte-2.91-gtk4` (embedded terminal).

```sh
meson setup build
ninja -C build
./build/vite [FILE...]
```

### Installing

System-wide (installs to `/usr/local`):

```sh
./install.sh
```

As a Flatpak:

```sh
cd flatpak
./install.sh
```

## Changes in 0.2

- Undo no longer corrupts the document when the undo log cannot be written (disk full) or after Replace All; Replace All can now be undone and redone exactly
- Undo/redo no longer opens a new file handle and memory map per step (long editing sessions could run out of them)
- Temporary conversion and snapshot files moved from `/tmp` to `~/.cache/vite`, so they no longer consume RAM on systems where `/tmp` is tmpfs
- Mouse-wheel scrolling moves through wrapped lines instead of skipping them in large files
- Line endings are detected correctly when the first line is very long
- Line numbering stays correct when an edit separates a `\r` from its `\n`
- Large pastes update syntax highlighting, folds and the visible-line index; internal (zero-RAM) paste replaces the selection and moves the cursor
- Up/Down across very long lines keeps the column and never lands inside a multi-byte character
- Save As for an untitled tab no longer uses text containing `/` as the file name
- Debug output is only shown with `G_MESSAGES_DEBUG=all`

## License

GPL-3.0 — see [LICENSE](LICENSE).
