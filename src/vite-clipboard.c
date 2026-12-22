/*
 * vite-clipboard.c - Disk-backed clipboard for huge selections
 */

#define _GNU_SOURCE
#include "vite-clipboard.h"
#include "resource-check.h"
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define COPY_CHUNK_SIZE (256 * 1024)
#define STEP_BUDGET_US 10000

typedef struct {
    ViteClipboard *clip;
    Document *doc; /* owned, marked as busy */
    size_t start;
    size_t len;
    size_t written;
    int fd;
    guint idle_id;
    ViteClipboardProgressCallback cb;
    gpointer user_data;
} CopyTask;

typedef struct {
    ViteClipboard *clip;
    Document *target; /* owned */
    size_t total;
    int fd;
    ViteClipboardProgressCallback cb;
    gpointer user_data;
} PasteTask;

struct _ViteClipboard {
    int fd; /* -1: empty */
    size_t len;
    CopyTask *active_copy;
    gboolean pasting;
};

ViteClipboard *
vite_clipboard_get_default(void)
{
    static ViteClipboard *clip = NULL;
    if (!clip) {
        clip = g_new0(ViteClipboard, 1);
        clip->fd = -1;
    }
    return clip;
}

/* write() may transfer less than asked for */
static gboolean
write_all(int fd, const char *data, size_t len)
{
    while (len > 0) {
        ssize_t n = write(fd, data, len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return FALSE;
        data += n;
        len -= (size_t)n;
    }
    return TRUE;
}

/* Ends the copy. Success hands the file over to the clipboard. */
static void
copy_task_finish(CopyTask *task, gboolean success)
{
    ViteClipboard *clip = task->clip;
    if (task->idle_id) g_source_remove(task->idle_id);
    clip->active_copy = NULL;

    if (success) {
        clip->fd = task->fd;
        clip->len = task->len;
    } else {
        close(task->fd);
    }

    document_end_task(task->doc);
    if (task->cb) task->cb(success ? task->len : 0, success ? task->len : 0, task->user_data);
    g_free(task);
}

static gboolean
copy_task_step(gpointer user_data)
{
    CopyTask *task = user_data;
    gint64 start_time = g_get_monotonic_time();

    while (task->written < task->len) {
        size_t n = MIN(task->len - task->written, COPY_CHUNK_SIZE);
        char *chunk = document_get_text_range(task->doc, task->start + task->written, n);
        gboolean ok = chunk && write_all(task->fd, chunk, n);
        g_free(chunk);

        if (!ok) {
            g_warning("Internal copy failed: %s", strerror(errno));
            task->idle_id = 0;
            copy_task_finish(task, FALSE);
            return G_SOURCE_REMOVE;
        }
        task->written += n;

        if (task->written < task->len && g_get_monotonic_time() - start_time >= STEP_BUDGET_US) {
            if (task->cb) task->cb(task->written, task->len, task->user_data);
            return G_SOURCE_CONTINUE;
        }
    }

    task->idle_id = 0;
    copy_task_finish(task, TRUE);
    return G_SOURCE_REMOVE;
}

void
vite_clipboard_clear(ViteClipboard *clip)
{
    if (!clip) return;
    if (clip->active_copy) copy_task_finish(clip->active_copy, FALSE);
    if (clip->fd >= 0) close(clip->fd);
    clip->fd = -1;
    clip->len = 0;
}

gboolean
vite_clipboard_has_internal_content(ViteClipboard *clip)
{
    return clip && clip->fd >= 0;
}

gboolean
vite_clipboard_is_pasting(ViteClipboard *clip)
{
    return clip && clip->pasting;
}

gboolean
vite_clipboard_copy_async(ViteClipboard *clip, Document *doc, size_t start, size_t end,
                          ViteClipboardProgressCallback cb, gpointer user_data)
{
    if (!clip || !doc || start >= end || document_is_busy(doc)) return FALSE;

    const char *dir = resource_get_vite_cache_dir();
    if (!resource_can_write_disk(dir, end - start)) {
        g_warning("Internal copy: insufficient disk space");
        return FALSE;
    }

    char *path = g_build_filename(dir, "vite-clip-XXXXXX", NULL);
    int fd = mkostemp(path, O_CLOEXEC);
    if (fd >= 0) unlink(path);
    else g_warning("Internal copy: cannot create a file: %s", strerror(errno));
    g_free(path);
    if (fd < 0) return FALSE;

    vite_clipboard_clear(clip);

    CopyTask *task = g_new0(CopyTask, 1);
    task->clip = clip;
    task->doc = document_begin_task(doc); /* the range must not move while it is copied */
    task->start = start;
    task->len = end - start;
    task->fd = fd;
    task->cb = cb;
    task->user_data = user_data;
    task->idle_id = g_idle_add(copy_task_step, task);
    clip->active_copy = task;
    return TRUE;
}

static void
on_paste_progress(double progress, gboolean finished, gpointer user_data)
{
    PasteTask *task = user_data;
    /* Rounding must not signal completion early */
    size_t done = finished ? task->total : MIN((size_t)(progress * (double)task->total), task->total - 1);

    if (finished) {
        document_end_undo_group(task->target);
        task->clip->pasting = FALSE;
    }
    if (task->cb) task->cb(done, task->total, task->user_data);
    if (finished) {
        document_free(task->target);
        close(task->fd);
        g_free(task);
    }
}

gboolean
vite_clipboard_paste_async(ViteClipboard *clip, Document *target, size_t offset,
                           ViteClipboardProgressCallback cb, gpointer user_data)
{
    if (!vite_clipboard_has_internal_content(clip) || !target) return FALSE;
    if (clip->pasting || document_is_busy(target)) return FALSE;

    /* Copying something else meanwhile must not affect this paste */
    int fd = fcntl(clip->fd, F_DUPFD_CLOEXEC, 0);
    if (fd < 0) return FALSE;
    lseek(fd, 0, SEEK_SET);

    PasteTask *task = g_new0(PasteTask, 1);
    task->clip = clip;
    task->target = document_ref(target);
    task->total = clip->len;
    task->fd = fd;
    task->cb = cb;
    task->user_data = user_data;
    clip->pasting = TRUE;
    document_begin_undo_group(target);
    document_insert_from_fd_async(target, offset, fd, task->total, on_paste_progress, task);
    return TRUE;
}
