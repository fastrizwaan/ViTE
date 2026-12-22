/*
 * vite-clipboard.h - Disk-backed clipboard for huge selections
 *
 * The copied text is kept in an unlinked temporary file instead of RAM, and
 * pasting maps that file into the document. Only ViTE itself can paste it.
 */

#ifndef VITE_CLIPBOARD_H
#define VITE_CLIPBOARD_H

#include <gtk/gtk.h>
#include "document.h"

typedef struct _ViteClipboard ViteClipboard;

/* Progress callback for copy and paste */
typedef void (*ViteClipboardProgressCallback)(size_t bytes_done, size_t bytes_total, gpointer user_data);

ViteClipboard *vite_clipboard_get_default(void);

/* Drop the content and stop a running copy. A running paste is not affected. */
void vite_clipboard_clear(ViteClipboard *clip);

gboolean vite_clipboard_has_internal_content(ViteClipboard *clip);

/* TRUE while a paste is running; only one can run at a time */
gboolean vite_clipboard_is_pasting(ViteClipboard *clip);

/* Copy [start, end) in the background. The document cannot be edited meanwhile.
 * Returns FALSE if the copy could not start; then cb is never called. Otherwise the
 * last call has bytes_done == bytes_total, or bytes_total == 0 if the copy failed. */
gboolean vite_clipboard_copy_async(ViteClipboard *clip, Document *doc, size_t start, size_t end,
                                   ViteClipboardProgressCallback cb, gpointer user_data);

/* Insert the content at offset in the background, as one undo step.
 * Returns FALSE if the paste could not start; then cb is never called. Otherwise cb
 * is called with bytes_done == bytes_total exactly once, when the paste has ended. */
gboolean vite_clipboard_paste_async(ViteClipboard *clip, Document *target, size_t offset,
                                    ViteClipboardProgressCallback cb, gpointer user_data);

#endif /* VITE_CLIPBOARD_H */
