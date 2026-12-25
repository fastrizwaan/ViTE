#include "document.h"
#include <glib/gi18n.h>
#include "compact-matches.h"
#include <string.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/stat.h>

#include "resource-check.h"
#include <ctype.h>
#include <sys/statvfs.h>

/* Forward declarations */
static int document_snapshot_to_fd(Document *doc);
static char *resolve_save_target(const char *path);

/* Which version of a file is on disk. Size and full-precision time tell versions apart;
 * the inode does not help, as it is not stable on every file system. */
typedef struct {
    gboolean exists;
    off_t size;
    struct timespec mtime;
} FileStamp;

#define DISK_CHECK_DELAY_MS 200
#define DISK_POLL_SECONDS 2
#define DISK_SETTLE_MAX_US (2 * G_TIME_SPAN_SECOND)

static FileStamp
file_stamp_from_stat(const struct stat *st)
{
    return (FileStamp){ TRUE, st->st_size, st->st_mtim };
}

static gboolean
file_monitor_event_may_change_content(GFileMonitorEvent event_type)
{
    switch (event_type) {
        case G_FILE_MONITOR_EVENT_CHANGED:
        case G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT:
        case G_FILE_MONITOR_EVENT_ATTRIBUTE_CHANGED:
        case G_FILE_MONITOR_EVENT_CREATED:
        case G_FILE_MONITOR_EVENT_DELETED:
        case G_FILE_MONITOR_EVENT_RENAMED:
        case G_FILE_MONITOR_EVENT_MOVED_IN:
        case G_FILE_MONITOR_EVENT_MOVED_OUT:
            return TRUE;
        default:
            return FALSE;
    }
}

static gboolean
check_disk_space(const char *dir, size_t required_bytes)
{
    struct statvfs stat;
    if (statvfs(dir, &stat) != 0) {
        g_warning("Failed to check disk space for %s: %s", dir, strerror(errno));
        return TRUE; /* Assume yes on error to avoid blocking benign cases */
    }
    
    unsigned long long available = (unsigned long long)stat.f_bavail * stat.f_frsize;
    if (available < required_bytes) {
        g_warning("Insufficient disk space in %s. Required: %zu, Available: %llu", 
                  dir, required_bytes, available);
        return FALSE;
    }
    
    return TRUE;
}

static const char *
document_temp_dir(void)
{
    return resource_get_vite_cache_dir();
}

struct _Document {
    PieceTable *pt;
    UndoStack *undo_stack;
    char *file_path;
    char *pending_file_path;
    
    /* Modification State */
    /* Modification State Listeners */
    uint64_t saved_serial; /* undo_stack_state_serial() at the last save */
    gboolean is_modified;
    GList *mod_callbacks; /* List of struct { func, user_data } */

    /* Content Observation Listeners */
    GList *content_callbacks; /* List of struct { func, user_data } */
    GList *update_callbacks;
    GList *edit_callbacks; /* List of struct { func, user_data } */
    gboolean callbacks_suspended;

    /* Async Loading */
    DocumentProgressCallback progress_cb;
    void *progress_user_data;
    
    /* External File Monitoring */
    GFileMonitor *file_monitor;
    FileStamp disk_base;    /* the version our text comes from */
    FileStamp disk_seen;    /* the version the views were last told about */
    FileStamp disk_pending; /* the version being loaded */
    FileStamp disk_polled;  /* the version found by the last look at a changing file */
    gint64 disk_check_start;
    guint disk_check_id;
    guint disk_poll_id;     /* only for files whose changes are not reported */
    FileStamp save_checked; /* the version that document_check_save_conflict() judged */
    gboolean has_save_checked;
    GList *ext_mod_callbacks; /* List of struct { func, user_data } */

    int busy; /* running tasks that rewrite the document, see document_is_busy() */
    int ref_count;
};

typedef struct {
    void (*func)(Document *doc, gboolean modified, void *user_data);
    void *user_data;
} ModCallbackData;

typedef struct {
    void (*func)(Document *doc, void *user_data);
    void *user_data;
} ContentCallbackData;

typedef struct {
    void (*func)(Document *doc, size_t start_line, int line_delta, void *user_data);
    void *user_data;
} UpdateCallbackData;

typedef struct {
    void (*func)(Document *doc, void *user_data);
    void *user_data;
} ExtModCallbackData;

typedef struct {
    void (*func)(Document *doc, size_t offset, int64_t delta, void *user_data);
    void *user_data;
} EditCallbackNode;

/* An unlinked temp file in the cache directory, or -1 */
static int
create_temp_file(const char *prefix)
{
    char *path = g_strdup_printf("%s/%s_XXXXXX", document_temp_dir(), prefix);
    int fd = mkstemp(path);
    if (fd >= 0) unlink(path);
    else g_warning("Failed to create temp file: %s", strerror(errno));
    g_free(path);
    return fd;
}

/* Copies the document content, byte for byte, to an unlinked temp file */
typedef struct {
    int fd;
    PieceTableIter iter;
    size_t written;
    gboolean failed;
} SnapshotWriter;

static gboolean
snapshot_begin(SnapshotWriter *w, Document *doc)
{
    memset(w, 0, sizeof *w);
    w->fd = create_temp_file("vite_snapshot");
    if (w->fd < 0) return FALSE;
    piece_table_iter_init(doc->pt, &w->iter);
    return TRUE;
}

/* Returns TRUE when done (see failed) */
static gboolean
snapshot_step(SnapshotWriter *w, gint64 budget_us)
{
    gint64 start_time = g_get_monotonic_time();
    const char *chunk;
    size_t len;
    while ((chunk = piece_table_iter_get_chunk(&w->iter, &len)) != NULL) {
        ssize_t n = write(w->fd, chunk, MIN(len, (size_t)1024 * 1024));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            g_warning("Failed to write snapshot: %s", strerror(errno));
            w->failed = TRUE;
            return TRUE;
        }
        piece_table_iter_advance(&w->iter, (size_t)n);
        w->written += (size_t)n;
        if (g_get_monotonic_time() - start_time > budget_us) return FALSE;
    }
    return TRUE;
}

/* Returns the FD (owned by the caller) or -1 */
static int
document_snapshot_to_fd(Document *doc)
{
    SnapshotWriter w;
    if (!snapshot_begin(&w, doc)) return -1;
    while (!snapshot_step(&w, G_MAXINT64)) {}
    if (w.failed) {
        close(w.fd);
        return -1;
    }
    return w.fd;
}

/* The state of the file on disk now. Links are followed. */
static FileStamp
file_stamp_read(const char *path)
{
    FileStamp stamp = {0};
    struct stat st;
    if (path && stat(path, &st) == 0) stamp = file_stamp_from_stat(&st);
    return stamp;
}

static gboolean
file_stamp_equal(const FileStamp *a, const FileStamp *b)
{
    if (a->exists != b->exists) return FALSE;
    return !a->exists || (a->size == b->size &&
                          a->mtime.tv_sec == b->mtime.tv_sec &&
                          a->mtime.tv_nsec == b->mtime.tv_nsec);
}

/* Modified = the undo stack top differs from the state recorded at save time.
 * If undo history had to be dropped (undo log full), that comparison is meaningless,
 * so the document stays modified until it is saved or reloaded. */
static gboolean
document_compute_modified(Document *doc)
{
    if (!doc->undo_stack) return FALSE;
    if (doc->undo_stack->history_discarded) return TRUE;
    return undo_stack_state_serial(doc->undo_stack) != doc->saved_serial;
}

static void
check_modification_state(Document *doc)
{
    if (doc->callbacks_suspended) return;

    gboolean modified = document_compute_modified(doc);
    if (doc->is_modified == modified) return;
    doc->is_modified = modified;

    for (GList *l = doc->mod_callbacks; l != NULL; l = l->next) {
        ModCallbackData *cb = l->data;
        cb->func(doc, modified, cb->user_data);
    }
}



uint64_t
document_get_version(Document *doc)
{
    if (!doc || !doc->pt) return 0;
    return doc->pt->change_count;
}

Document *
document_new(const char *filename)
{
    Document *doc = g_new0(Document, 1);
    doc->pt = piece_table_new(filename);
    doc->undo_stack = undo_stack_new();
    doc->ref_count = 1;
    document_set_file_path(doc, filename);
    return doc;
}

Document *
document_new_empty(void)
{
    Document *doc = g_new0(Document, 1);
    doc->pt = piece_table_new_empty();
    doc->undo_stack = undo_stack_new();
    doc->ref_count = 1;
    return doc;
}


Document *
document_ref(Document *doc)
{
    if (doc) {
        __atomic_add_fetch(&doc->ref_count, 1, __ATOMIC_SEQ_CST);
    }
    return doc;
}

/* A task that rewrites the document in steps holds a reference and blocks editing */
Document *
document_begin_task(Document *doc)
{
    doc->busy++;
    return document_ref(doc);
}

void
document_end_task(Document *doc)
{
    doc->busy--;
    document_free(doc);
}

gboolean
document_is_busy(Document *doc)
{
    return doc && doc->busy > 0;
}

void
document_free(Document *doc)
{
    if (!doc) return;
    
    if (__atomic_sub_fetch(&doc->ref_count, 1, __ATOMIC_SEQ_CST) > 0) {
        return;
    }


    if (doc->file_monitor) {
        g_file_monitor_cancel(doc->file_monitor);
        g_object_unref(doc->file_monitor);
    }
    if (doc->disk_check_id) g_source_remove(doc->disk_check_id);
    if (doc->disk_poll_id) g_source_remove(doc->disk_poll_id);

    piece_table_free(doc->pt);
    undo_stack_free(doc->undo_stack);
    g_free(doc->file_path);
    g_free(doc->pending_file_path);
    /* Free callback lists */
    g_list_free_full(doc->mod_callbacks, g_free);
    g_list_free_full(doc->content_callbacks, g_free);
    g_list_free_full(doc->update_callbacks, g_free);
    g_list_free_full(doc->edit_callbacks, g_free);
    g_list_free_full(doc->ext_mod_callbacks, g_free);
    g_free(doc);
}

const char *
document_get_file_path(Document *doc)
{
    return doc->file_path;
}

/* Tell the views if the file is now a version that they have not been told about */
static gboolean
disk_check_cb(gpointer user_data)
{
    Document *doc = user_data;

    /* A load compares with the file itself when it ends; tasks must not be disturbed */
    if (doc->pending_file_path || document_is_busy(doc)) return G_SOURCE_CONTINUE;

    /* Half-written files would lose the user's place, so wait until the file stays the same.
       An empty one is most likely about to be written. A log never rests: do not wait long. */
    FileStamp now = file_stamp_read(doc->file_path);
    gboolean settled = file_stamp_equal(&now, &doc->disk_polled) &&
                       !(now.exists && now.size == 0 && doc->disk_base.size > 0);
    doc->disk_polled = now;
    if (!settled && g_get_monotonic_time() - doc->disk_check_start < DISK_SETTLE_MAX_US) return G_SOURCE_CONTINUE;
    doc->disk_check_id = 0;

    if (!now.exists || file_stamp_equal(&now, &doc->disk_seen)) return G_SOURCE_REMOVE;
    doc->disk_seen = now;
    if (file_stamp_equal(&now, &doc->disk_base)) return G_SOURCE_REMOVE;

    document_ref(doc); /* a callback may let go of it */
    for (GList *l = doc->ext_mod_callbacks, *next; l != NULL; l = next) {
        next = l->next;
        ExtModCallbackData *cb = l->data;
        cb->func(doc, cb->user_data);
    }
    document_free(doc);
    return G_SOURCE_REMOVE;
}

static void
schedule_disk_check(Document *doc)
{
    if (doc->disk_check_id) return;
    doc->disk_polled = file_stamp_read(doc->file_path);
    doc->disk_check_start = g_get_monotonic_time();
    doc->disk_check_id = g_timeout_add(DISK_CHECK_DELAY_MS, disk_check_cb, doc);
}

static gboolean
disk_poll_cb(gpointer user_data)
{
    Document *doc = user_data;
    FileStamp now = file_stamp_read(doc->file_path);
    if (now.exists && !file_stamp_equal(&now, &doc->disk_seen)) schedule_disk_check(doc);
    return G_SOURCE_CONTINUE;
}

/* Files that a sandboxed app gets from the file chooser are on the file system of the
 * document portal. The kernel does not report there what programs outside do to them. */
static gboolean
is_portal_path(const char *path)
{
    char *doc_dir = g_build_filename(g_get_user_runtime_dir(), "doc", "", NULL);
    gboolean inside = g_str_has_prefix(path, doc_dir);
    g_free(doc_dir);
    return inside || g_str_has_prefix(path, "/run/flatpak/doc/");
}

static void
on_file_changed (GFileMonitor *monitor G_GNUC_UNUSED,
                 GFile *file G_GNUC_UNUSED,
                 GFile *other_file G_GNUC_UNUSED,
                 GFileMonitorEvent event_type,
                 gpointer user_data)
{
    Document *doc = (Document *)user_data;
    if (!doc || !doc->file_path) return;
    if (file_monitor_event_may_change_content(event_type)) schedule_disk_check(doc);
}

/* The text of the document is the one of this version of the file */
static void
set_disk_base(Document *doc, FileStamp stamp)
{
    doc->disk_base = doc->disk_seen = stamp;
}

void
document_set_file_path(Document *doc, const char *path)
{
    char *new_path = path ? g_strdup(path) : NULL; /* path may be doc->file_path */
    g_free(doc->file_path);
    doc->file_path = new_path;

    if (doc->file_monitor) {
        g_file_monitor_cancel(doc->file_monitor);
        g_object_unref(doc->file_monitor);
        doc->file_monitor = NULL;
    }

    g_clear_handle_id(&doc->disk_poll_id, g_source_remove);

    set_disk_base(doc, file_stamp_read(doc->file_path));

    if (doc->file_path) {
        /* Watch the real file: writing to it does not touch a link that leads there */
        char *target = resolve_save_target(doc->file_path);
        if (is_portal_path(target)) {
            doc->disk_poll_id = g_timeout_add_seconds(DISK_POLL_SECONDS, disk_poll_cb, doc);
        }
        GFile *file = g_file_new_for_path(target);
        GError *error = NULL;
        doc->file_monitor = g_file_monitor_file(file, G_FILE_MONITOR_WATCH_MOVES, NULL, &error);
        
        if (doc->file_monitor) {
            g_signal_connect(doc->file_monitor, "changed", G_CALLBACK(on_file_changed), doc);
        } else if (error) {
            g_warning("Failed to create file monitor for %s: %s", doc->file_path, error->message);
            g_error_free(error);
        }
        g_object_unref(file);
        g_free(target);
    }
}

DocumentSaveConflict
document_check_save_conflict(Document *doc, const char *path)
{
    if (!doc || !path || g_strcmp0(path, doc->file_path) != 0) return DOCUMENT_SAVE_SAFE;

    struct stat st;
    gboolean exists = stat(path, &st) == 0;
    FileStamp now = exists ? file_stamp_from_stat(&st) : (FileStamp){0};
    doc->save_checked = now;
    doc->has_save_checked = TRUE;
    if (!exists) return DOCUMENT_SAVE_SAFE; /* nothing there to lose */
    if (!file_stamp_equal(&now, &doc->disk_base)) return DOCUMENT_SAVE_CHANGED_ON_DISK;
    return st.st_nlink > 1 ? DOCUMENT_SAVE_HARD_LINKED : DOCUMENT_SAVE_SAFE;
}

gboolean
document_shares_file(Document *doc)
{
    return doc && piece_table_maps_file(doc->pt);
}

gboolean
document_is_read_only(Document *doc)
{
    return doc && doc->file_path && access(doc->file_path, F_OK) == 0 && access(doc->file_path, W_OK) != 0;
}

char *
document_get_line(Document *doc, size_t line_index, size_t *len)
{
    return piece_table_get_line(doc->pt, line_index, len);
}

char *
document_get_line_truncated(Document *doc, size_t line_index, size_t *out_len, size_t max_len, size_t *out_full_len)
{
    return piece_table_get_line_truncated(doc->pt, line_index, out_len, max_len, out_full_len);
}

size_t
document_get_line_length(Document *doc, size_t line_index)
{
    if (!doc) return 0;
    return piece_table_get_line_length(doc->pt, line_index);
}

void
document_foreach_line(Document *doc, void (*func)(size_t line_len, void *user_data), void *user_data)
{
    if (!doc) return;
    piece_table_foreach_line(doc->pt, func, user_data);
}

size_t
document_get_line_count(Document *doc)
{
    return piece_table_get_line_count(doc->pt);
}

size_t
document_get_length(Document *doc)
{
    return piece_table_get_length(doc->pt);
}
void
document_add_update_callback(Document *doc, DocumentUpdateCallback callback, void *user_data)
{
    UpdateCallbackData *data = g_new(UpdateCallbackData, 1);
    data->func = callback;
    data->user_data = user_data;
    doc->update_callbacks = g_list_append(doc->update_callbacks, data);
}

void
document_remove_update_callback(Document *doc, DocumentUpdateCallback callback, void *user_data)
{
    for (GList *l = doc->update_callbacks; l != NULL; l = l->next) {
        UpdateCallbackData *data = l->data;
        if (data->func == callback && data->user_data == user_data) {
            doc->update_callbacks = g_list_delete_link(doc->update_callbacks, l);
            g_free(data);
            return;
        }
    }
}

void
document_add_external_change_callback(Document *doc, DocumentExternalChangeCallback callback, void *user_data)
{
    ExtModCallbackData *data = g_new(ExtModCallbackData, 1);
    data->func = callback;
    data->user_data = user_data;
    doc->ext_mod_callbacks = g_list_append(doc->ext_mod_callbacks, data);
}

void
document_remove_external_change_callback(Document *doc, DocumentExternalChangeCallback callback, void *user_data)
{
    for (GList *l = doc->ext_mod_callbacks; l != NULL; l = l->next) {
        ExtModCallbackData *data = l->data;
        if (data->func == callback && data->user_data == user_data) {
            doc->ext_mod_callbacks = g_list_delete_link(doc->ext_mod_callbacks, l);
            g_free(data);
            return;
        }
    }
}

char *
document_get_text_range(Document *doc, size_t offset, size_t len)
{
    return piece_table_get_text_range(doc->pt, offset, len);
}

size_t
document_get_line_of_offset(Document *doc, size_t offset)
{
    return piece_table_get_line_of_offset(doc->pt, offset);
}

size_t
document_get_offset_of_line(Document *doc, size_t line_index)
{
    return piece_table_get_offset_of_line(doc->pt, line_index);
}


static void
document_emit_update(Document *doc, size_t start_line, int line_delta)
{
    if (doc->callbacks_suspended) return;

    for (GList *l = doc->content_callbacks; l != NULL; l = l->next) {
        ContentCallbackData *cb = l->data;
        cb->func(doc, cb->user_data);
    }
    
    for (GList *l = doc->update_callbacks; l != NULL; l = l->next) {
        UpdateCallbackData *cb = l->data;
        cb->func(doc, start_line, line_delta, cb->user_data);
    }
}

static void
document_emit_edit(Document *doc, size_t offset, int64_t delta_len)
{
    if (doc->callbacks_suspended) return;
    
    for (GList *l = doc->edit_callbacks; l != NULL; l = l->next) {
        EditCallbackNode *cb = l->data;
        cb->func(doc, offset, delta_len, cb->user_data);
    }
}

void
document_insert(Document *doc, size_t offset, const char *text, size_t len)
{
    if (len == 0) return;
    size_t start_line = piece_table_get_line_of_offset(doc->pt, offset);
    size_t old_lines = piece_table_get_line_count(doc->pt);
    
    if (!piece_table_insert(doc->pt, offset, text, len)) return;
    undo_stack_push_insert(doc->undo_stack, offset, text, len);
    
    size_t new_lines = piece_table_get_line_count(doc->pt);
    int line_delta = (int)new_lines - (int)old_lines;

    check_modification_state(doc);
    document_emit_edit(doc, offset, (int64_t)len);
    document_emit_update(doc, start_line, line_delta);
}




static void
document_delete_streaming(Document *doc, size_t offset, size_t len)
{
    size_t start_line = piece_table_get_line_of_offset(doc->pt, offset);
    size_t old_lines = piece_table_get_line_count(doc->pt);

    UndoStack *stack = doc->undo_stack;
    
    /* Record the deleted bytes in the undo log straight from the piece table.
       If the log cannot hold them, the undo history is dropped rather than kept
       inconsistent (see undo_stack_discard_history()). */
    undo_stack_push_delete_streaming(stack, offset, doc->pt, offset, len);
    
    piece_table_delete(doc->pt, offset, len);
    
    size_t new_lines = piece_table_get_line_count(doc->pt);
    int line_delta = (int)new_lines - (int)old_lines;

    check_modification_state(doc);
    document_emit_edit(doc, offset, -(int64_t)len);
    document_emit_update(doc, start_line, line_delta);
}

/* Async Insert from FD */
struct _DocumentInsertFromFdTask {
    Document *doc;
    size_t offset;
    int fd;
    size_t len;
    DocumentInsertFromFdProgressCallback callback;
    gpointer user_data;
    guint idle_id;
    UndoInsertFdTask *undo_task;
    uint64_t start_change_count;
};

static void
insert_fd_and_notify(Document *doc, size_t offset, int fd, size_t len)
{
    size_t start_line = piece_table_get_line_of_offset(doc->pt, offset);
    size_t old_lines = piece_table_get_line_count(doc->pt);
    size_t old_len = piece_table_get_length(doc->pt);

    piece_table_insert_from_fd_range(doc->pt, offset, fd, 0, len);
    
    size_t inserted = piece_table_get_length(doc->pt) - old_len;
    if (inserted != len) {
        /* The undo command does not match what was inserted */
        undo_stack_discard_history(doc->undo_stack, "the pasted text could not be read completely");
    }
    int line_delta = (int)piece_table_get_line_count(doc->pt) - (int)old_lines;

    /* The update callback (not only content callbacks) must fire so the editor
       shifts its syntax cache/folds and rebuilds the visible-lines array. */
    check_modification_state(doc);
    if (inserted > 0) document_emit_edit(doc, offset, (int64_t)inserted);
    document_emit_update(doc, start_line, line_delta);
}

void
document_insert_from_fd(Document *doc, size_t offset, int fd, size_t len)
{
    if (!doc || len == 0) return;
    undo_stack_push_insert_from_fd(doc->undo_stack, offset, fd, len);
    insert_fd_and_notify(doc, offset, fd, len);
}

static gboolean
document_insert_from_fd_idle_step(gpointer user_data)
{
    DocumentInsertFromFdTask *task = user_data;
    
    if (task->doc->pt->change_count != task->start_change_count) {
        /* The offset is stale */
        g_warning("Paste aborted: Document modified concurrently.");
        if (task->callback) task->callback(1.0, TRUE, task->user_data);
        task->idle_id = 0;
        document_insert_from_fd_cancel(task);
        return G_SOURCE_REMOVE;
    }
    
    if (task->undo_task) {
        double progress = 0;
        if (undo_stack_push_insert_from_fd_step(task->undo_task, 10000, &progress)) {
            if (task->callback) task->callback(progress, FALSE, task->user_data);
            return G_SOURCE_CONTINUE;
        }
        
        undo_stack_push_insert_from_fd_finish(task->undo_task);
        task->undo_task = NULL;
    }
    
    /* Undo log is ready. Perform the fast in-memory insertion */
    insert_fd_and_notify(task->doc, task->offset, task->fd, task->len);
    
    if (task->callback) task->callback(1.0, TRUE, task->user_data);
    
    task->idle_id = 0;
    document_insert_from_fd_cancel(task);
    return G_SOURCE_REMOVE;
}

DocumentInsertFromFdTask *
document_insert_from_fd_async(Document *doc, size_t offset, int fd, size_t len, DocumentInsertFromFdProgressCallback cb, gpointer user_data)
{
    if (!doc || len == 0) return NULL;
    
    DocumentInsertFromFdTask *task = g_new0(DocumentInsertFromFdTask, 1);
    task->doc = document_begin_task(doc);
    task->start_change_count = doc->pt->change_count;
    task->offset = offset;
    task->fd = fd;
    task->len = len;
    task->callback = cb;
    task->user_data = user_data;
    
    if (doc->undo_stack) {
        task->undo_task = undo_stack_push_insert_from_fd_async(doc->undo_stack, offset, fd, len);
    }
    
    task->idle_id = g_idle_add(document_insert_from_fd_idle_step, task);
    return task;
}

void
document_insert_from_fd_cancel(DocumentInsertFromFdTask *task)
{
    if (!task) return;
    if (task->idle_id) g_source_remove(task->idle_id);
    if (task->undo_task) undo_stack_push_insert_from_fd_cancel(task->undo_task);
    document_end_task(task->doc);
    g_free(task);
}

/* Empty the document. undo_fd: snapshot of the content (ownership is taken), or -1
 * if there is none, in which case the text is recorded in the undo log. */
static void
delete_entire_with_snapshot(Document *doc, int undo_fd)
{
    size_t total = piece_table_get_length(doc->pt);
    if (undo_fd < 0) {
        document_delete_streaming(doc, 0, total);
        return;
    }
    
    /* Undo restores from the snapshot, redo has no fd (empty doc) */
    undo_stack_push_restore_fd(doc->undo_stack, undo_fd, -1);
    
    int line_delta = 1 - (int)piece_table_get_line_count(doc->pt);
    piece_table_replace_all(doc->pt, "", 0, 0);
    
    check_modification_state(doc);
    document_emit_edit(doc, 0, -(int64_t)total);
    document_emit_update(doc, 0, line_delta);
}

void
document_delete_entire(Document *doc)
{
    if (!doc || !doc->pt || piece_table_get_length(doc->pt) == 0) return;
    
    /* Snapshot-based delete: O(file_size) I/O but O(1) RAM */
    delete_entire_with_snapshot(doc, document_snapshot_to_fd(doc));
}

/* Async Delete Entire */
struct _DocumentDeleteEntireTask {
    Document *doc;
    DocumentDeleteEntireProgressCallback callback;
    gpointer user_data;
    guint idle_id;
    SnapshotWriter snapshot;
    size_t total;
    uint64_t start_change_count;
};

static gboolean
document_delete_entire_idle_step(gpointer user_data)
{
    DocumentDeleteEntireTask *task = user_data;
    Document *doc = task->doc;
    
    if (doc->pt->change_count == task->start_change_count) {
        if (task->snapshot.fd >= 0 && !snapshot_step(&task->snapshot, 10000)) {
            if (task->callback) task->callback((double)task->snapshot.written / task->total, FALSE, task->user_data);
            return G_SOURCE_CONTINUE;
        }
        int fd = task->snapshot.fd;
        task->snapshot.fd = -1;
        if (fd >= 0 && task->snapshot.failed) {
            close(fd);
            fd = -1;
        }
        delete_entire_with_snapshot(doc, fd);
    } else {
        g_warning("Delete aborted: Document modified concurrently.");
    }
    
    if (task->callback) task->callback(1.0, TRUE, task->user_data);
    
    task->idle_id = 0;
    document_delete_entire_cancel(task);
    return G_SOURCE_REMOVE;
}

DocumentDeleteEntireTask *
document_delete_entire_async(Document *doc, DocumentDeleteEntireProgressCallback cb, gpointer user_data)
{
    if (!doc || !doc->pt || piece_table_get_length(doc->pt) == 0) return NULL;
    
    DocumentDeleteEntireTask *task = g_new0(DocumentDeleteEntireTask, 1);
    task->doc = document_begin_task(doc);
    task->callback = cb;
    task->user_data = user_data;
    task->total = piece_table_get_length(doc->pt);
    task->start_change_count = doc->pt->change_count;
    snapshot_begin(&task->snapshot, doc);
    
    task->idle_id = g_idle_add(document_delete_entire_idle_step, task);
    return task;
}

void
document_delete_entire_cancel(DocumentDeleteEntireTask *task)
{
    if (!task) return;
    if (task->idle_id) g_source_remove(task->idle_id);
    if (task->snapshot.fd >= 0) close(task->snapshot.fd);
    document_end_task(task->doc);
    g_free(task);
}

void
document_transfer_range(Document *dest, Document *src, size_t src_offset, size_t len, size_t dest_offset)
{
    if (!dest || !src || len == 0) return;

    /* Chunk size for transfer (1MB) */
    size_t chunk_size = 1024 * 1024;
    size_t processed = 0;
    
    /* We group this entire operation as one undo step */
    document_begin_undo_group(dest);

    while (processed < len) {
        size_t current_chunk = chunk_size;
        if (processed + current_chunk > len) current_chunk = len - processed;

        /* internal low-level read (allocates chunk) */
        char *text = document_get_text_range(src, src_offset + processed, current_chunk);
        if (text) {
             document_insert(dest, dest_offset + processed, text, current_chunk);
             g_free(text);
        } else {
             g_warning("document_transfer_range: Failed to read chunk at %zu", src_offset + processed);
             break; 
        }
        processed += current_chunk;
    }

    document_end_undo_group(dest);
}

void
document_delete(Document *doc, size_t offset, size_t len)
{
    if (!doc || len == 0 || !resource_size_valid(len)) return;

    size_t total = document_get_length(doc);
    /* Ignore out-of-range deletes and clamp at EOF without overflowing. */
    if (offset >= total) return;
    if (len > total - offset) len = total - offset;
    if (len == 0) return;
    
    /* 50MB threshold for streaming */
    #define UNDO_RAM_THRESHOLD (50 * 1024 * 1024)
    
    /* For huge deletions, use disk-backed undo directly */
    if (len >= UNDO_RAM_THRESHOLD || !resource_can_allocate(len + 1)) {
        document_delete_streaming(doc, offset, len);
        return;
    }

    size_t start_line = piece_table_get_line_of_offset(doc->pt, offset);
    size_t old_lines = piece_table_get_line_count(doc->pt);

    char *deleted = piece_table_get_text_range(doc->pt, offset, len);
    undo_stack_push_delete(doc->undo_stack, offset, deleted, len);
    g_free(deleted);
    
    piece_table_delete(doc->pt, offset, len);
    
    size_t new_lines = piece_table_get_line_count(doc->pt);
    int line_delta = (int)new_lines - (int)old_lines;

    check_modification_state(doc);
    document_emit_edit(doc, offset, -(int64_t)len);
    document_emit_update(doc, start_line, line_delta);
}

void
document_suspend_callbacks(Document *doc)
{
    if (doc) doc->callbacks_suspended = TRUE;
}

void
document_resume_callbacks(Document *doc)
{
    if (doc) {
        doc->callbacks_suspended = FALSE;
        /* Trigger one update for content */
        for (GList *l = doc->content_callbacks; l != NULL; l = l->next) {
            ContentCallbackData *cb = l->data;
            cb->func(doc, cb->user_data);
        }
        /* Trigger one update for modification state */
        check_modification_state(doc);
    }
}

/* Proxy UndoInfo type manually to avoid cyclic dep header hell if needed, 
   but we can include undo.h in document.h or forward declare. 
   For now, strictly include undo.h in document.h */

UndoInfo
document_undo(Document *doc)
{
    size_t old_lines = piece_table_get_line_count(doc->pt);
    UndoInfo info = undo_stack_undo(doc->undo_stack, doc->pt);
    size_t new_lines = piece_table_get_line_count(doc->pt);
    int line_delta = (int)new_lines - (int)old_lines;

    size_t start_line = piece_table_get_line_of_offset(doc->pt, info.start);

    check_modification_state(doc);
    
    /* Calculate byte delta from UndoInfo for edit callback */
    int64_t byte_delta = 0;
    if (info.is_insert) {
        /* is_insert means positive delta */
        byte_delta = (int64_t)info.length;
    } else {
         /* !is_insert means delete (negative delta) */
         byte_delta = -(int64_t)info.length;
    }
    if (byte_delta != 0) {
        document_emit_edit(doc, info.start, byte_delta);
    }
    
    document_emit_update(doc, start_line, line_delta);
    return info;
}

gboolean
document_can_undo(Document *doc)
{
    if (!doc || !doc->undo_stack) return FALSE;
    return undo_stack_peek(doc->undo_stack) != NULL;
}

gboolean
document_can_redo(Document *doc)
{
    if (!doc || !doc->undo_stack) return FALSE;
    return undo_stack_peek_redo(doc->undo_stack) != NULL;
}

UndoInfo
document_redo(Document *doc)
{
    size_t old_lines = piece_table_get_line_count(doc->pt);
    UndoInfo info = undo_stack_redo(doc->undo_stack, doc->pt);
    size_t new_lines = piece_table_get_line_count(doc->pt);
    int line_delta = (int)new_lines - (int)old_lines;

    size_t start_line = piece_table_get_line_of_offset(doc->pt, info.start);

    check_modification_state(doc);

    /* Calculate byte delta from UndoInfo for edit callback */
    int64_t byte_delta = 0;
    if (info.is_insert) {
        /* Redo Insert = Insert. Delta = +length */
        byte_delta = (int64_t)info.length;
    } else {
         /* Redo Delete = Delete. Delta = -length */
         byte_delta = -(int64_t)info.length;
    }
    if (byte_delta != 0) {
        document_emit_edit(doc, info.start, byte_delta);
    }

    document_emit_update(doc, start_line, line_delta);
    return info;
}

void
document_begin_undo_group(Document *doc)
{
    undo_stack_begin_group(doc->undo_stack);
}

void
document_end_undo_group(Document *doc)
{
    undo_stack_end_group(doc->undo_stack);
    check_modification_state(doc);
}

void
document_set_undo_group_selection(Document *doc, size_t start, size_t end)
{
    undo_stack_set_group_selection(doc->undo_stack, start, end);
}

void
document_set_redo_group_selection(Document *doc, size_t start, size_t end)
{
    undo_stack_set_group_selection_after(doc->undo_stack, start, end);
}

void
document_set_undo_group_carets(Document *doc, GArray *carets)
{
    undo_stack_set_group_carets_before(doc->undo_stack, carets);
}

void
document_set_redo_group_carets(Document *doc, GArray *carets)
{
    undo_stack_set_group_carets_after(doc->undo_stack, carets);
}

void
document_push_custom_undo(Document *doc, void *data, void (*exec_func)(void *, gboolean), void (*free_func)(void *))
{
    undo_stack_push_custom(doc->undo_stack, data, exec_func, free_func);
}


/* Async Undo/Redo Implementation */

struct _UndoRedoTask {
    Document *doc;
    size_t start_lines; /* line count before the operation */
    gboolean is_undo;
    UndoRedoProgressCallback callback;
    gpointer user_data;
    guint idle_id;
    
    /* Incremental restoration */
    PieceTableReplaceTask *pt_task;
    UndoExecutor *exec;
};

static void
undo_redo_task_free(UndoRedoTask *task)
{
    if (!task) return;
    
    if (task->idle_id) {
        g_source_remove(task->idle_id);
    }
    
    if (task->pt_task) {
        piece_table_replace_async_cancel(task->pt_task);
    }
    
    if (task->exec) {
        undo_executor_finish(task->exec);
    }
    
    document_end_task(task->doc);
    g_free(task);
}

static void
undo_redo_exec_cb(UndoOpType type G_GNUC_UNUSED, size_t offset, int64_t byte_delta, gpointer user_data)
{
    Document *doc = user_data;
    document_emit_edit(doc, offset, byte_delta);
}

static gboolean
undo_redo_idle_step(gpointer user_data)
{
    UndoRedoTask *task = user_data;
    Document *doc = task->doc;
    
    UndoInfo info = {0};
    gboolean operation_done = FALSE;

    /* If we have an active piece table replacement (massive file restore), continue it */
    if (task->pt_task) {
        double progress = 0;
        if (!piece_table_replace_async_step(task->pt_task, 10000, &progress)) {
            /* Still processing chunks, yield */
            if (task->callback) {
                task->callback(progress, FALSE, NULL, task->user_data);
            }
            return G_SOURCE_CONTINUE;
        }
        
        /* Finished counting newlines, now swap the document content */
        piece_table_replace_async_finalize(task->pt_task);
        task->pt_task = NULL;
        
        if (task->is_undo) {
            info = undo_stack_undo_skip_execute(doc->undo_stack);
        } else {
            info = undo_stack_redo_skip_execute(doc->undo_stack);
        }
        
        check_modification_state(doc);
        document_emit_update(doc, 0, (int)piece_table_get_line_count(doc->pt) - (int)task->start_lines);
        operation_done = TRUE;
    } else if (task->exec) {
        double progress = 0;
        
        if (undo_executor_step(task->exec, 10000, &progress)) {
            if (task->callback) {
                task->callback(progress, FALSE, NULL, task->user_data);
            }
            return G_SOURCE_CONTINUE;
        }
        
        info = undo_executor_finish(task->exec);
        task->exec = NULL;
        
        if (info.success) {
            size_t new_lines = piece_table_get_line_count(doc->pt);
            int line_delta = (int)new_lines - (int)task->start_lines;
            
            size_t start_line = 0;
            if (info.length > 0) {
                start_line = piece_table_get_line_of_offset(doc->pt, info.start);
            }
            
            check_modification_state(doc);
            
            /* Emitting edit was done incrementally by callbacks! */
            
            document_emit_update(doc, start_line, line_delta);
        }
        operation_done = TRUE;
    } else {
        /* Standard operation (INSERT/DELETE) or small restore */
        size_t old_lines = piece_table_get_line_count(doc->pt);
        
        if (task->is_undo) {
            info = undo_stack_undo(doc->undo_stack, doc->pt);
        } else {
            info = undo_stack_redo(doc->undo_stack, doc->pt);
        }
        
        if (info.success) {
            size_t new_lines = piece_table_get_line_count(doc->pt);
            int line_delta = (int)new_lines - (int)old_lines;
            
            size_t start_line = 0;
            if (info.length > 0) {
                start_line = piece_table_get_line_of_offset(doc->pt, info.start);
            }
            
            check_modification_state(doc);
            
            int64_t byte_delta = info.is_insert ? (int64_t)info.length : -(int64_t)info.length;
            if (byte_delta != 0) {
                document_emit_edit(doc, info.start, byte_delta);
            }
            
            document_emit_update(doc, start_line, line_delta);
        }
        operation_done = TRUE;
    }
    
    /* Operation complete */
    if (task->callback) {
        task->callback(1.0, TRUE, operation_done ? &info : NULL, task->user_data);
    }
    
    task->idle_id = 0;
    undo_redo_task_free(task);
    return G_SOURCE_REMOVE;
}

UndoRedoTask *
document_undo_async(Document *doc, UndoRedoProgressCallback callback, gpointer user_data)
{
    if (doc->busy || !doc->undo_stack || !undo_stack_peek(doc->undo_stack)) {
        if (callback) callback(1.0, TRUE, NULL, user_data);
        return NULL;
    }
    
    UndoRedoTask *task = g_new0(UndoRedoTask, 1);
    task->doc = document_begin_task(doc);
    task->start_lines = piece_table_get_line_count(doc->pt);
    task->is_undo = TRUE;
    task->callback = callback;
    task->user_data = user_data;
    
    /* Check if this is a massive restoration */
    UndoCommand *cmd = undo_stack_peek(doc->undo_stack);
    if (cmd && cmd->type == UNDO_OP_RESTORE_FROM_PATH && cmd->undo_fd >= 0) {
        int fd = dup(cmd->undo_fd);
        if (fd >= 0) {
            struct stat st;
            fstat(fd, &st);
            if (st.st_size > 10 * 1024 * 1024) { /* > 10MB, process async */
                lseek(fd, 0, SEEK_SET);
                task->pt_task = piece_table_replace_async_start(doc->pt, fd, st.st_size);
            }
            close(fd); /* task will re-open or piece_table uses mmap */
            /* Wait, piece_table_replace_async_start needs the fd open or it mmaps. 
               It mmaps immediately, so we can close. */
        }
    }
    
    if (!task->pt_task) {
        task->exec = undo_executor_start_undo(doc->undo_stack, doc->pt, undo_redo_exec_cb, doc);
    }
    
    task->idle_id = g_idle_add(undo_redo_idle_step, task);
    return task;
}

UndoRedoTask *
document_redo_async(Document *doc, UndoRedoProgressCallback callback, gpointer user_data)
{
    if (doc->busy || !doc->undo_stack || !undo_stack_peek_redo(doc->undo_stack)) {
        if (callback) callback(1.0, TRUE, NULL, user_data);
        return NULL;
    }
    
    UndoRedoTask *task = g_new0(UndoRedoTask, 1);
    task->doc = document_begin_task(doc);
    task->start_lines = piece_table_get_line_count(doc->pt);
    task->is_undo = FALSE;
    task->callback = callback;
    task->user_data = user_data;
    
    /* Check if this is a massive restoration */
    UndoCommand *cmd = undo_stack_peek_redo(doc->undo_stack);
    if (cmd && cmd->type == UNDO_OP_RESTORE_FROM_PATH && cmd->redo_fd >= 0) {
        int fd = dup(cmd->redo_fd);
        if (fd >= 0) {
            struct stat st;
            fstat(fd, &st);
            if (st.st_size > 10 * 1024 * 1024) { /* > 10MB, process async */
                lseek(fd, 0, SEEK_SET);
                task->pt_task = piece_table_replace_async_start(doc->pt, fd, st.st_size);
            }
            close(fd);
        }
    }
    
    if (!task->pt_task) {
        task->exec = undo_executor_start_redo(doc->undo_stack, doc->pt, undo_redo_exec_cb, doc);
    }
    
    task->idle_id = g_idle_add(undo_redo_idle_step, task);
    return task;
}

void
document_undo_redo_cancel(UndoRedoTask *task)
{
    if (!task) return;
    /* A group must not stay half undone: the document may still be open in another
       view. Finish it, just without telling the caller. */
    task->callback = NULL;
    if (task->exec) {
        g_source_remove(task->idle_id);
        task->idle_id = 0;
        while (undo_redo_idle_step(task) == G_SOURCE_CONTINUE) {}
        return;
    }
    undo_redo_task_free(task);
}


gboolean
document_is_modified(Document *doc)
{
    return document_compute_modified(doc);
}

void
document_mark_saved(Document *doc)
{
    if (doc->undo_stack) doc->undo_stack->history_discarded = FALSE;
    doc->saved_serial = undo_stack_state_serial(doc->undo_stack);
    check_modification_state(doc);
}

void
document_set_newline_type(Document *doc, NewlineType type)
{
    if (doc) piece_table_set_newline_type(doc->pt, type);
    /* Notify observers? Maybe not considered a "content" change but a property change. 
       We don't trigger modified/content callbacks for this usually, as it only affects save. */
}

NewlineType
document_get_newline_type(Document *doc)
{
    return doc ? piece_table_get_newline_type(doc->pt) : NEWLINE_LF;
}

void
document_convert_newlines(Document *doc, NewlineType type)
{
    if (!doc) return;
    piece_table_set_newline_type(doc->pt, type);
    piece_table_set_mixed_newlines(doc->pt, FALSE);
}

void
document_set_encoding(Document *doc, FileEncoding enc)
{
    if (doc) piece_table_set_encoding(doc->pt, enc);
}

FileEncoding
document_get_encoding(Document *doc)
{
    return doc ? piece_table_get_encoding(doc->pt) : ENCODING_UTF8;
}

void
document_add_modification_callback(Document *doc, void (*func)(Document *doc, gboolean modified, void *user_data), void *user_data)
{
    ModCallbackData *cb = g_new(ModCallbackData, 1);
    cb->func = func;
    cb->user_data = user_data;
    doc->mod_callbacks = g_list_append(doc->mod_callbacks, cb);
}

void
document_remove_modification_callback(Document *doc, void (*func)(Document *doc, gboolean modified, void *user_data), void *user_data)
{
    for (GList *l = doc->mod_callbacks; l != NULL; l = l->next) {
        ModCallbackData *cb = l->data;
        if (cb->func == func && cb->user_data == user_data) {
            doc->mod_callbacks = g_list_delete_link(doc->mod_callbacks, l);
            g_free(cb);
            return;
        }
    }
}

void
document_add_content_callback(Document *doc, DocumentContentCallback callback, void *user_data)
{
    ContentCallbackData *cb = g_new(ContentCallbackData, 1);
    cb->func = callback;
    cb->user_data = user_data;
    doc->content_callbacks = g_list_append(doc->content_callbacks, cb);
}

void
document_remove_content_callback(Document *doc, DocumentContentCallback callback, void *user_data)
{
    for (GList *l = doc->content_callbacks; l != NULL; l = l->next) {
        ContentCallbackData *cb = l->data;
        if (cb->func == callback && cb->user_data == user_data) {
            doc->content_callbacks = g_list_delete_link(doc->content_callbacks, l);
            g_free(cb);
            return;
        }
    }
}


void
document_add_edit_callback(Document *doc, DocumentEditCallback callback, void *user_data)
{
    EditCallbackNode *cb = g_new(EditCallbackNode, 1);
    cb->func = callback;
    cb->user_data = user_data;
    doc->edit_callbacks = g_list_append(doc->edit_callbacks, cb);
}

void
document_remove_edit_callback(Document *doc, DocumentEditCallback callback, void *user_data)
{
    for (GList *l = doc->edit_callbacks; l != NULL; l = l->next) {
        EditCallbackNode *cb = l->data;
        if (cb->func == callback && cb->user_data == user_data) {
            doc->edit_callbacks = g_list_delete_link(doc->edit_callbacks, l);
            g_free(cb);
            return;
        }
    }
}


/* --- Search Implementation --- */

/**
 * Normalize a user-typed replacement string.
 *
 * Literal mode: only \n, \r, \t and \\ are interpreted.
 *
 * Regex mode: additionally converts $1, ${1} and \1 to GLib's \g<1>, and escapes
 * everything GLib would not accept, so that expanding it cannot fail halfway
 * through a replacement:
 *   "$1-$2" -> "\\g<1>-\\g<2>"
 *   "\\$1"  -> "$1" (escaped dollar, literal)
 *   "x\\"   -> "x\\\\" (trailing backslash, literal)
 */
char *
normalize_replacement_string(const char *replacement, gboolean for_regex)
{
    if (!replacement) return NULL;
    
    const char *backslash = for_regex ? "\\\\" : "\\";
    GString *out = g_string_new("");
    const char *p = replacement;
    
    while (*p) {
        const char *digits = NULL;
        gboolean braced = FALSE;

        if (*p == '\\') {
            char c = p[1];
            if (for_regex && c >= '1' && c <= '9') {
                digits = p + 1;
            } else if (for_regex && c && strchr("afvxgluLUE", c)) {
                /* Understood by GLib: \g<name>, \x{41}, \U...\E */
                g_string_append_len(out, p, 2);
                p += 2;
                continue;
            } else {
                p += c ? 2 : 1;
                switch (c) {
                    case 'n': g_string_append_c(out, '\n'); break;
                    case 'r': g_string_append_c(out, '\r'); break;
                    case 't': g_string_append_c(out, '\t'); break;
                    case '$': g_string_append_c(out, '$'); break;
                    case '\\':
                    case '\0': g_string_append(out, backslash); break;
                    default:
                        /* Not an escape: keep both characters */
                        g_string_append(out, backslash);
                        p--;
                        break;
                }
                continue;
            }
        } else if (for_regex && *p == '$') {
            if (p[1] >= '1' && p[1] <= '9') {
                digits = p + 1;
            } else if (p[1] == '{' && g_ascii_isdigit(p[2])) {
                const char *q = p + 2;
                while (g_ascii_isdigit(*q)) q++;
                if (*q == '}') {
                    digits = p + 2;
                    braced = TRUE;
                }
            }
        }

        if (digits) {
            p = digits;
            while (g_ascii_isdigit(*p)) p++;
            g_string_append_printf(out, "\\g<%.*s>", (int)(p - digits), digits);
            if (braced) p++;
        } else {
            g_string_append_c(out, *p++);
        }
    }
    
    if (for_regex && !g_regex_check_replacement(out->str, NULL, NULL)) {
        /* e.g. an unfinished \g<: use the text as it was typed */
        g_string_truncate(out, 0);
        for (p = replacement; *p; p++) {
            if (*p == '\\') g_string_append(out, backslash);
            else g_string_append_c(out, *p);
        }
    }
    return g_string_free(out, FALSE);
}

/* One query, compiled the same way for searching, filtering and replacing, so
 * that all of them agree about what matches. */
typedef struct {
    char *literal; /* fast path; NULL if regex is used */
    size_t literal_len;
    gboolean case_sensitive;
    GRegex *regex;
    gboolean multiline; /* can match line breaks: needs the whole text at once */
} Matcher;

static void
matcher_clear(Matcher *m)
{
    g_clear_pointer(&m->literal, g_free);
    g_clear_pointer(&m->regex, g_regex_unref);
}

static gboolean
matcher_init(Matcher *m, Document *doc, const char *raw_query, gboolean regex,
             gboolean case_sensitive, gboolean whole_word)
{
    memset(m, 0, sizeof *m);
    m->case_sensitive = case_sensitive;
    m->multiline = strpbrk(raw_query, "\r\n") != NULL ||
                   (regex && (strstr(raw_query, "\\n") || strstr(raw_query, "\\r") || strstr(raw_query, "\\R")));

    /* The search entry holds line breaks as '\n' whatever the file uses */
    GString *query = g_string_new(NULL);
    NewlineType nl = document_get_newline_type(doc);
    for (const char *p = raw_query; *p; p++) {
        if (*p == '\n' && (p == raw_query || p[-1] != '\r')) {
            if (regex) g_string_append(query, "\\R");
            else g_string_append(query, nl == NEWLINE_CRLF ? "\r\n" : nl == NEWLINE_CR ? "\r" : "\n");
        } else {
            g_string_append_c(query, *p);
        }
    }

    /* strcasestr() only folds ASCII */
    if (!regex && !whole_word && (case_sensitive || g_str_is_ascii(query->str))) {
        m->literal_len = query->len;
        m->literal = g_string_free(query, FALSE);
        return TRUE;
    }

    char *body = regex ? g_strdup(query->str) : g_regex_escape_string(query->str, (int)query->len);
    g_string_free(query, TRUE);
    if (whole_word) {
        /* Not \b: a query that starts or ends with punctuation would never match */
        char *tmp = g_strdup_printf("(?<!\\w)(?:%s)(?!\\w)", body);
        g_free(body);
        body = tmp;
    }
    GRegexCompileFlags flags = G_REGEX_OPTIMIZE;
    if (!case_sensitive) flags |= G_REGEX_CASELESS;
    if (m->multiline) flags |= G_REGEX_MULTILINE;
    m->regex = g_regex_new(body, flags, 0, NULL);
    g_free(body);
    return m->regex != NULL;
}

static const char *
find_literal(const Matcher *m, const char *text, size_t len)
{
    if (len < m->literal_len) return NULL;
    if (m->case_sensitive) return memmem(text, len, m->literal, m->literal_len);

    /* strcasestr() stops at NUL bytes, which the text may contain. The caller
       guarantees a NUL after the text. */
    const char *end = text + len;
    while (text < end) {
        const char *found = strcasestr(text, m->literal);
        if (found) return found;
        text += strlen(text) + 1;
    }
    return NULL;
}

/* info is NULL for literal matches */
typedef void (*MatchFunc)(size_t start, size_t end, GMatchInfo *info, gpointer user_data);

/* Call func for every non-overlapping match. text[len] must be NUL. */
static void
matcher_foreach(const Matcher *m, const char *text, size_t len, MatchFunc func, gpointer user_data)
{
    if (m->literal) {
        const char *p = text, *end = text + len, *found;
        while ((found = find_literal(m, p, end - p)) != NULL) {
            func(found - text, found - text + m->literal_len, NULL, user_data);
            p = found + m->literal_len;
        }
        return;
    }
    GMatchInfo *info = NULL;
    g_regex_match_full(m->regex, text, (gssize)len, 0, 0, &info, NULL);
    while (info && g_match_info_matches(info)) {
        gint s = -1, e = -1;
        g_match_info_fetch_pos(info, 0, &s, &e);
        /* \K or a lookbehind can make s > e */
        if (s >= 0 && e >= s) func((size_t)s, (size_t)e, info, user_data);
        if (!g_match_info_next(info, NULL)) break;
    }
    g_match_info_free(info);
}

static gboolean
matcher_matches(const Matcher *m, const char *text, size_t len)
{
    if (m->literal) return find_literal(m, text, len) != NULL;
    return g_regex_match_full(m->regex, text, (gssize)len, 0, 0, NULL, NULL);
}

/* Length without the line break: "\s+$" must not join lines */
static size_t
line_content_length(const char *line, size_t len)
{
    if (len > 0 && line[len - 1] == '\n') len--;
    if (len > 0 && line[len - 1] == '\r') len--;
    return len;
}

/* The whole document, for multi-line patterns. NULL if it does not fit. */
static char *
get_full_text(Document *doc, size_t *len)
{
    *len = document_get_length(doc);
    if (*len > G_MAXINT) return NULL; /* GRegex offsets are ints */
    return document_get_text_range(doc, 0, *len);
}

size_t
document_replace(Document *doc, SearchMatch match, const char *replacement)
{
    if (!doc) return 0;
    
    size_t len = match.end - match.start;
    document_delete(doc, match.start, len);
    
    size_t repl_len = replacement ? strlen(replacement) : 0;
    if (repl_len > 0) {
        document_insert(doc, match.start, replacement, repl_len);
    }
    return match.start + repl_len;
}

typedef struct {
    size_t start, end;
    const char *replacement;
    char *result;
} ExpandData;

static void
expand_match(size_t start, size_t end, GMatchInfo *info, gpointer user_data)
{
    ExpandData *data = user_data;
    if (start != data->start || end != data->end || data->result) return;
    data->result = info ? g_match_info_expand_references(info, data->replacement, NULL) : NULL;
}

char *
document_expand_replacement(Document *doc, SearchMatch match, const char *raw_query, const char *replacement,
                            gboolean regex, gboolean case_sensitive, gboolean whole_word)
{
    if (!doc || match.end < match.start || match.end > document_get_length(doc)) return NULL;

    char *norm = normalize_replacement_string(replacement ? replacement : "", regex);
    if (!regex) return norm;

    Matcher m;
    char *result = NULL;
    if (raw_query && *raw_query && matcher_init(&m, doc, raw_query, regex, case_sensitive, whole_word)) {
        /* Match again with the surrounding lines, so anchors and lookarounds work */
        size_t first = 0, len = 0;
        char *text;
        if (m.multiline) {
            text = get_full_text(doc, &len);
        } else {
            size_t line = document_get_line_of_offset(doc, match.start);
            first = document_get_offset_of_line(doc, line);
            text = document_get_line(doc, line, &len);
            if (text) {
                len = line_content_length(text, len);
                text[len] = '\0';
            }
        }
        if (text) {
            ExpandData data = { match.start - first, match.end - first, norm, NULL };
            matcher_foreach(&m, text, len, expand_match, &data);
            result = data.result;
            g_free(text);
        }
    }
    matcher_clear(&m);
    g_free(norm);
    return result;
}

/* --- Async Search Implementation --- */

struct _SearchTask {
    Document *doc;
    Matcher matcher;
    char *full_text; /* multi-line patterns only */
    size_t full_text_len;
    
    PieceTableIter iter;
    GString *line_buf;
    uint64_t start_change_count;
    
    size_t current_offset; /* Cumulative offset tracker */
    size_t total_lines;
    size_t lines_searched;
    
    /* Literal matches all have the same length: compact delta+varint storage.
       Regex matches go to the array. */
    CompactMatches *compact_matches;
    GArray *matches;
    
    SearchCallback callback;
    void *user_data;
    
    guint idle_id;
};

static void
search_add_match(size_t start, size_t end, GMatchInfo *info G_GNUC_UNUSED, gpointer user_data)
{
    SearchTask *task = user_data;
    if (task->compact_matches) {
        compact_matches_append(task->compact_matches, task->current_offset + start);
    } else {
        SearchMatch m = { task->current_offset + start, task->current_offset + end };
        g_array_append_val(task->matches, m);
    }
}

static gboolean
search_idle_step(gpointer user_data)
{
    SearchTask *task = (SearchTask *)user_data;
    
    /* Stop if the document changed; the iterator is not valid any more */
    if (task->doc->pt->change_count == task->start_change_count) {
        if (task->full_text) {
            matcher_foreach(&task->matcher, task->full_text, task->full_text_len, search_add_match, task);
        } else {
            gint64 start_time = g_get_monotonic_time();
            const gint64 budget = 12000; /* 12ms per idle iteration */
            
            for (size_t n = 1;; n++) {
                g_string_truncate(task->line_buf, 0);
                size_t len = piece_table_iter_get_next_line_string(&task->iter, task->line_buf);
                if (len == 0) break; /* EOF */
                
                g_string_truncate(task->line_buf, line_content_length(task->line_buf->str, len));
                matcher_foreach(&task->matcher, task->line_buf->str, task->line_buf->len, search_add_match, task);
                
                task->current_offset += len;
                task->lines_searched++;
                
                if ((n & 31) == 0 && g_get_monotonic_time() - start_time > budget) {
                    if (task->callback) task->callback(task->matches, FALSE, task->user_data);
                    return G_SOURCE_CONTINUE;
                }
            }
        }
    }

    task->idle_id = 0; /* the callback may free the task */
    if (task->callback) task->callback(task->matches, TRUE, task->user_data);
    return G_SOURCE_REMOVE;
}

SearchTask *
document_search_async_start(Document *doc, const char *raw_query, gboolean regex, gboolean case_sensitive, gboolean whole_word, SearchCallback callback, void *user_data)
{
    if (!doc || !raw_query || !*raw_query) return NULL;
    
    SearchTask *task = g_new0(SearchTask, 1);
    task->doc = document_ref(doc);
    task->callback = callback;
    task->user_data = user_data;
    
    if (!matcher_init(&task->matcher, doc, raw_query, regex, case_sensitive, whole_word)) {
        document_search_async_cancel(task);
        return NULL;
    }
    if (task->matcher.multiline) {
        task->full_text = get_full_text(doc, &task->full_text_len);
        if (!task->full_text) {
            document_search_async_cancel(task);
            return NULL;
        }
    }
    if (task->matcher.literal) task->compact_matches = compact_matches_new(task->matcher.literal_len);
    if (!task->compact_matches) task->matches = g_array_new(FALSE, FALSE, sizeof(SearchMatch));
    
    piece_table_iter_init(doc->pt, &task->iter);
    task->line_buf = resource_safe_g_string_sized_new(4096);
    task->start_change_count = doc->pt->change_count;
    task->total_lines = document_get_line_count(doc);
    
    task->idle_id = g_idle_add(search_idle_step, task);
    return task;
}

void
document_search_async_cancel(SearchTask *task)
{
    if (!task) return;
    
    if (task->idle_id) g_source_remove(task->idle_id);
    if (task->matches) g_array_unref(task->matches);
    if (task->compact_matches) compact_matches_free(task->compact_matches);
    if (task->line_buf) g_string_free(task->line_buf, TRUE);
    matcher_clear(&task->matcher);
    g_free(task->full_text);
    document_free(task->doc);
    g_free(task);
}

size_t
document_search_task_get_total_lines(SearchTask *task)
{
    return task ? task->total_lines : 0;
}

size_t
document_search_task_get_lines_searched(SearchTask *task)
{
    return task ? task->lines_searched : 0;
}

/* Get total match count without converting to GArray */
size_t document_search_task_get_match_count(SearchTask *task) {
    if (!task) return 0;
    if (task->compact_matches) {
        return compact_matches_count(task->compact_matches);
    }
    return task->matches ? task->matches->len : 0;
}

/* Get only viewport matches using binary search - O(log N) instead of O(N) */
GArray *document_search_task_get_viewport_matches(SearchTask *task, size_t start_offset, size_t end_offset) {
    if (!task) return NULL;
    
    if (task->compact_matches) {
        /* Use binary search to find matches in range */
        size_t first_idx, last_idx;
        compact_matches_find_range(task->compact_matches, start_offset, end_offset, &first_idx, &last_idx);
        return compact_matches_range_to_array(task->compact_matches, first_idx, last_idx);
    }
    
    /* Fallback for regex search (uses GArray) - linear search */
    if (!task->matches || task->matches->len == 0) return NULL;
    
    GArray *viewport = g_array_new(FALSE, FALSE, sizeof(SearchMatch));
    for (guint i = 0; i < task->matches->len; i++) {
        SearchMatch m = g_array_index(task->matches, SearchMatch, i);
        if (m.start >= start_offset && m.start < end_offset) {
            g_array_append_val(viewport, m);
        }
        if (m.start >= end_offset) break;  /* Sorted, can stop early */
    }
    return viewport;
}

/* Get a single match by global index - O(1) for regex, O(n) worst case for compact */
gboolean document_search_task_get_match_at(SearchTask *task, size_t idx, SearchMatch *out) {
    if (!task || !out) return FALSE;
    
    if (task->compact_matches) {
        size_t count = compact_matches_count(task->compact_matches);
        if (idx >= count) return FALSE;
        
        /* Extract single match from compact storage */
        size_t start, end;
        if (!compact_matches_get(task->compact_matches, idx, &start, &end))
            return FALSE;
        out->start = start;
        out->end = end;
        return TRUE;
    }
    
    /* Regex search - direct array access */
    if (task->matches && idx < task->matches->len) {
        *out = g_array_index(task->matches, SearchMatch, idx);
        return TRUE;
    }
    
    return FALSE;
}

void document_search_task_apply_edit(SearchTask *task, size_t offset, int64_t delta_len) {
    if (!task) return;
    
    if (task->compact_matches) {
        compact_matches_shift(task->compact_matches, offset, delta_len);
    }
    
    /* If regex matches are used (GArray), we also shift them */
    if (task->matches) {
        if (delta_len > 0) {
            for (guint i = 0; i < task->matches->len; i++) {
                SearchMatch *m = &g_array_index(task->matches, SearchMatch, i);
                if (m->start >= offset) {
                    m->start += delta_len;
                    m->end += delta_len;
                } else if (m->end > offset) {
                    g_array_remove_index(task->matches, i);
                    i--; 
                }
            }
        } else {
            size_t abs_delta = (size_t)(-delta_len);
            size_t del_end = offset + abs_delta;
            for (guint i = 0; i < task->matches->len; i++) {
                SearchMatch *m = &g_array_index(task->matches, SearchMatch, i);
                if (m->end <= offset) continue;
                if (m->start >= del_end) {
                    m->start -= abs_delta;
                    m->end -= abs_delta;
                } else {
                    g_array_remove_index(task->matches, i);
                    i--;
                }
            }
        }
    }
}


/* --- Streaming Replace Implementation (File-Backed, Buffered) --- */

struct _StreamingReplaceTask {
    Document *doc;
    Matcher matcher;
    char *replacement;     /* Normalized replacement string */
    size_t replacement_len;
    
    PieceTableIter iter;
    GString *line_buf;
    size_t current_line;
    size_t total_lines;
    int replace_count;
    
    /* The text being processed and how much of it has been written */
    const char *text;
    size_t text_pos;
    
    /* Temp file for output (buffered I/O) */
    FILE *output_file;
    size_t output_size;
    
    guint idle_id;
    ReplaceProgressCallback callback;
    void *user_data;
    
    uint64_t start_change_count;
};

static void streaming_replace_task_free(StreamingReplaceTask *task) {
    if (!task) return;
    if (task->idle_id) g_source_remove(task->idle_id);
    matcher_clear(&task->matcher);
    g_free(task->replacement);
    if (task->line_buf) g_string_free(task->line_buf, TRUE);
    if (task->output_file) fclose(task->output_file);
    document_end_task(task->doc);
    g_free(task);
}

/* Errors are sticky in the FILE and checked once at the end */
static void
replace_write(StreamingReplaceTask *task, const char *data, size_t len)
{
    fwrite(data, 1, len, task->output_file);
    task->output_size += len;
}

static void
replace_one_match(size_t start, size_t end, GMatchInfo *info, gpointer user_data)
{
    StreamingReplaceTask *task = user_data;
    replace_write(task, task->text + task->text_pos, start - task->text_pos);
    if (info) {
        char *expanded = g_match_info_expand_references(info, task->replacement, NULL);
        if (expanded) {
            replace_write(task, expanded, strlen(expanded));
            task->replace_count++;
            g_free(expanded);
        } else {
            replace_write(task, task->text + start, end - start); /* keep the match */
        }
    } else {
        replace_write(task, task->replacement, task->replacement_len);
        task->replace_count++;
    }
    task->text_pos = end;
}

/* Replace in the first match_len bytes of text and write all len bytes */
static void
replace_in_text(StreamingReplaceTask *task, const char *text, size_t match_len, size_t len)
{
    task->text = text;
    task->text_pos = 0;
    matcher_foreach(&task->matcher, text, match_len, replace_one_match, task);
    replace_write(task, text + task->text_pos, len - task->text_pos);
}

/* Replace the document content with the finished output file, as one undo step.
 * Returns FALSE, with the document untouched, if the output is incomplete. */
static gboolean
commit_output_file(Document *doc, FILE *output, size_t size)
{
    struct stat st;
    int fd = fileno(output);
    if (fflush(output) != 0 || ferror(output) || fstat(fd, &st) != 0 || (size_t)st.st_size != size) {
        g_warning("Failed to write the new content: %s", strerror(errno));
        return FALSE;
    }

    int undo_fd = document_snapshot_to_fd(doc);
    int redo_fd = (undo_fd >= 0) ? dup(fd) : -1;
    if (undo_fd >= 0 && redo_fd >= 0) {
        undo_stack_push_restore_fd(doc->undo_stack, undo_fd, redo_fd);
    } else {
        if (undo_fd >= 0) close(undo_fd);
        undo_stack_discard_history(doc->undo_stack, "could not snapshot the document");
    }
    
    size_t old_lines = piece_table_get_line_count(doc->pt);
    piece_table_replace_from_fd(doc->pt, fd, size, 0);
    size_t new_lines = piece_table_get_line_count(doc->pt);
    
    check_modification_state(doc);
    document_emit_update(doc, 0, (int)new_lines - (int)old_lines);
    return TRUE;
}

static gboolean streaming_replace_idle_step(gpointer user_data) {
    StreamingReplaceTask *task = (StreamingReplaceTask *)user_data;
    Document *doc = task->doc;
    gboolean ok = FALSE;
    
    if (doc->pt->change_count != task->start_change_count) {
        g_warning("Streaming replace aborted: Document modified concurrently.");
    } else if (task->matcher.multiline) {
        size_t len = 0;
        char *text = get_full_text(doc, &len);
        if (text) {
            replace_in_text(task, text, len, len);
            g_free(text);
            ok = TRUE;
        }
    } else {
        gint64 start_time = g_get_monotonic_time();
        const gint64 budget_micros = 50000;
        for (size_t n = 1;; n++) {
            g_string_truncate(task->line_buf, 0);
            size_t len = piece_table_iter_get_next_line_string(&task->iter, task->line_buf);
            if (len == 0) break; /* EOF */
            
            /* The matcher needs a NUL where the content ends */
            char *line = task->line_buf->str;
            size_t content = line_content_length(line, len);
            char eol[2] = { line[content], content < len ? line[content + 1] : 0 };
            line[content] = '\0';
            replace_in_text(task, line, content, content);
            replace_write(task, eol, len - content);
            task->current_line++;
            
            if ((n & 255) == 0 && g_get_monotonic_time() - start_time > budget_micros) {
                if (task->callback) {
                    int shift = task->total_lines > G_MAXINT ? 16 : 0;
                    task->callback((int)(task->current_line >> shift), (int)(task->total_lines >> shift),
                                   FALSE, task->user_data);
                }
                return G_SOURCE_CONTINUE;
            }
        }
        ok = TRUE;
    }
    
    task->idle_id = 0;
    int count = task->replace_count;
    /* Without a match there is nothing to change (and nothing to undo) */
    if (ok && count > 0) ok = commit_output_file(doc, task->output_file, task->output_size);
    
    ReplaceProgressCallback callback = task->callback;
    void *callback_data = task->user_data;
    streaming_replace_task_free(task);
    if (callback) callback(ok ? count : -1, ok ? count : 0, TRUE, callback_data);
    return G_SOURCE_REMOVE;
}

StreamingReplaceTask *
document_replace_streaming_start(Document *doc, const char *raw_query, const char *replacement,
                                  gboolean regex, gboolean case_sensitive, gboolean whole_word,
                                  ReplaceProgressCallback callback, void *user_data)
{
    if (!doc || !raw_query || !*raw_query) return NULL;
    
    size_t total_size = document_get_length(doc);
    if (!check_disk_space(document_temp_dir(), total_size + (total_size / 20) + (10 * 1024 * 1024))) {
        return NULL;
    }
    
    StreamingReplaceTask *task = g_new0(StreamingReplaceTask, 1);
    task->doc = document_begin_task(doc);
    task->callback = callback;
    task->user_data = user_data;
    task->replacement = normalize_replacement_string(replacement ? replacement : "", regex);
    task->replacement_len = strlen(task->replacement);
    
    int fd = -1;
    if (!matcher_init(&task->matcher, doc, raw_query, regex, case_sensitive, whole_word) ||
        (fd = create_temp_file("vite_replace")) < 0 ||
        !(task->output_file = fdopen(fd, "w+"))) {
        if (fd >= 0) close(fd);
        streaming_replace_task_free(task);
        return NULL;
    }
    
    if (!regex && !task->matcher.literal) {
        /* A literal replacement that goes through the regex engine */
        GString *escaped = g_string_new(task->replacement);
        g_string_replace(escaped, "\\", "\\\\", 0);
        g_free(task->replacement);
        task->replacement = g_string_free(escaped, FALSE);
    }
    
    piece_table_iter_init(doc->pt, &task->iter);
    task->line_buf = resource_safe_g_string_sized_new(4096);
    task->total_lines = document_get_line_count(doc);
    task->start_change_count = doc->pt->change_count;
    
    task->idle_id = g_idle_add(streaming_replace_idle_step, task);
    return task;
}

void document_replace_streaming_cancel(StreamingReplaceTask *task) {
    streaming_replace_task_free(task);
}


/* Async Loading Wrapper */

static void
on_pt_progress(double progress, FileEncoding encoding, NewlineType newline, gpointer user_data)
{
    Document *doc = user_data;
    if (doc->progress_cb) {
        doc->progress_cb(progress, encoding, newline, doc->progress_user_data);
    }
}

typedef struct {
    Document *doc;
    GAsyncReadyCallback callback;
    gpointer user_data;
    char *filename;
} DocLoadCtx;

static void
on_pt_loaded(GObject *source G_GNUC_UNUSED, GAsyncResult *res, gpointer user_data)
{
    DocLoadCtx *ctx = user_data;
    
    /* CRITICAL FIX: Clear the progress callback from the document.
       This prevents any late-arriving progress idles from calling 
       into stale callbacks or using unreferenced document pointers. 
       This is a second layer of safety in addition to the cleanup in main.c.
    */
    if (ctx->doc) {
        document_set_progress_callback(ctx->doc, NULL, NULL);
    }

    /* We don't finish here, we let document_load_file_finish do it given the res */
    
    /* We need to pass 'res' to the user callback, but the user callback expects 
       source to be Document, not PieceTable?
       Standard GAsync pattern: The finish function takes the source object.
       So document_load_file_finish(doc, res, error).
       But 'res' is from PieceTable.
       So document_load_file_finish will call piece_table_load_finish.
    */
    
    if (ctx->callback) {
        /* Pass NULL as source object if Document is not a GObject, or cast appropriately if expected. 
           But callback signature is (GObject *source, ...).
           Since Document is NOT a GObject, we should ideally pass NULL or change the callback signature.
           However, main.c expects 'source' to be 'Document*'.
           In C, pointer casting is just a value. G_OBJECT() macro performs a runtime check which FAILS.
           So we should just pass (GObject*)ctx->doc but WITHOUT the checking macro.
        */
        ctx->callback((GObject*)ctx->doc, res, ctx->user_data);
    }
    
    /* Update document state if successful? 
       Actually standard pattern is specific finish function handles result extraction.
       But we need to update doc state (undo stack, etc) upon success.
       We can do that inside document_load_file_finish.
    */
    
    document_free(ctx->doc);
    g_free(ctx->filename);
    g_free(ctx);
}

void
document_load_file_async(Document *doc, const char *filename, GCancellable *cancellable, GAsyncReadyCallback callback, gpointer user_data)
{
    if (!doc) return;

    g_free(doc->pending_file_path);
    doc->pending_file_path = filename ? g_strdup(filename) : NULL;
    /* Before reading: whatever is written from now on counts as a change */
    doc->disk_pending = file_stamp_read(filename);
    
    DocLoadCtx *ctx = g_new0(DocLoadCtx, 1);
    ctx->doc = document_ref(doc);
    ctx->callback = callback;
    ctx->user_data = user_data;
    ctx->filename = g_strdup(filename);
    
    /* We pass our own callback to piece_table_load_async */
    piece_table_load_async(doc->pt, filename, cancellable, 
                           on_pt_progress, doc,
                           on_pt_loaded, ctx);
}

gboolean
document_load_file_finish(Document *doc, GAsyncResult *res, GError **error)
{
    /* res comes from piece_table_load_async (GTask) */
    gboolean success = piece_table_load_finish(doc->pt, res, error);
    
    if (success) {
        /* Reset document state */
        undo_stack_free(doc->undo_stack);
        doc->undo_stack = undo_stack_new();

        if (doc->pending_file_path) {
            char *loaded_path = g_steal_pointer(&doc->pending_file_path);
            document_set_file_path(doc, loaded_path);
            g_free(loaded_path);
            set_disk_base(doc, doc->disk_pending);
            schedule_disk_check(doc); /* it may have changed while loading */
        }
        
        doc->saved_serial = undo_stack_state_serial(doc->undo_stack);
        doc->callbacks_suspended = FALSE;
        
        /* Notify change */
        check_modification_state(doc);
        for (GList *l = doc->content_callbacks; l != NULL; l = l->next) {
            ContentCallbackData *cb = l->data;
            cb->func(doc, cb->user_data);
        }
    } else {
        g_clear_pointer(&doc->pending_file_path, g_free);
    }
    return success;
}

void
document_set_progress_callback(Document *doc, DocumentProgressCallback callback, void *user_data)
{
    if (doc) {
        doc->progress_cb = callback;
        doc->progress_user_data = user_data;
    }
}

/* Filter Implementation */
void filter_result_free(FilterResult *res) {
    if (!res) return;
    if (res->matches) compact_matches_free(res->matches);
    g_free(res);
}

struct _DocumentFilterTask {
    Document *doc;
    PieceTableIter iter;
    uint64_t start_change_count;
    Matcher matcher;
    GString *line_buf;
    
    size_t total_lines;
    size_t processed_lines;
    
    CompactMatches *matches_storage;
};

DocumentFilterTask *document_filter_async_start(Document *doc, const char *pattern, gboolean regex, gboolean case_sensitive, gboolean whole_word) {
    if (!doc || !pattern || !*pattern) return NULL;
    
    DocumentFilterTask *task = g_new0(DocumentFilterTask, 1);
    task->doc = document_ref(doc);
    if (!matcher_init(&task->matcher, doc, pattern, regex, case_sensitive, whole_word)) {
        document_filter_async_cancel(task);
        return NULL;
    }
    task->line_buf = g_string_sized_new(4096);
    task->total_lines = document_get_line_count(doc);
    task->start_change_count = doc->pt->change_count;
    /* Initialize with match_length=0 since we store line indices */
    task->matches_storage = compact_matches_new(0);
    piece_table_iter_init(doc->pt, &task->iter);
    
    return task;
}

gboolean document_filter_async_step(DocumentFilterTask *task, gint64 time_budget_us) {
    if (!task) return TRUE;
    
    /* The iterator is not valid any more after an edit: stop with what was found */
    if (task->doc->pt->change_count != task->start_change_count) return TRUE;
    
    gint64 start_time = g_get_monotonic_time();
    
    while (task->processed_lines < task->total_lines) {
        if ((g_get_monotonic_time() - start_time) > time_budget_us) {
            return FALSE; /* Yield */
        }
        
        g_string_truncate(task->line_buf, 0);
        size_t len = piece_table_iter_get_next_line_string(&task->iter, task->line_buf);
        g_string_truncate(task->line_buf, line_content_length(task->line_buf->str, len));
        
        if (matcher_matches(&task->matcher, task->line_buf->str, task->line_buf->len)) {
            compact_matches_append(task->matches_storage, task->processed_lines);
        }
        task->processed_lines++;
    }
    
    return TRUE; /* Finished */
}

FilterResult *document_filter_async_finish(DocumentFilterTask *task) {
    if (!task) return NULL;
    
    FilterResult *res = g_new0(FilterResult, 1);
    res->matches = task->matches_storage;
    res->count = compact_matches_count(res->matches);
    task->matches_storage = NULL; /* Transfer ownership */
    
    /* Cleanup task */
    document_filter_async_cancel(task);
    
    return res;
}

void document_filter_async_cancel(DocumentFilterTask *task) {
    if (!task) return;
    
    matcher_clear(&task->matcher);
    if (task->line_buf) g_string_free(task->line_buf, TRUE);
    if (task->matches_storage) compact_matches_free(task->matches_storage);
    document_free(task->doc);
    g_free(task);
}

size_t document_filter_task_get_processed(DocumentFilterTask *task) {
    if (!task) return 0;
    return task->processed_lines;
}

size_t document_filter_task_get_total(DocumentFilterTask *task) {
    if (!task) return 0;
    return task->total_lines;
}

size_t document_filter_task_get_match_count(DocumentFilterTask *task) {
    if (!task || !task->matches_storage) return 0;
    return compact_matches_count(task->matches_storage);
}
/* --- Streaming Change Case Implementation --- */

struct _StreamingChangeCaseTask {
    Document *doc;
    size_t start;
    size_t end;
    CharTransformFunc simple_func;
    int type; /* 0=simple, 1=title, 2=invert */
    ReplaceProgressCallback callback;
    void *user_data;
    
    FILE *output_file;
    
    PieceTableIter iter;
    uint64_t start_change_count;
    size_t current_offset;
    size_t total_size;
    
    guint idle_id;
    
    /* State for title case */
    gboolean new_word;
};

static void
streaming_change_case_task_free(StreamingChangeCaseTask *task)
{
    if (!task) return;
    
    if (task->idle_id) g_source_remove(task->idle_id);
    if (task->output_file) fclose(task->output_file);
    document_end_task(task->doc);
    g_free(task);
}

static gboolean
streaming_change_case_idle_step(gpointer user_data)
{
    StreamingChangeCaseTask *task = user_data;
    Document *doc = task->doc;
    
    gboolean aborted = (doc->pt->change_count != task->start_change_count);
    if (aborted) g_warning("Change case aborted: Document modified concurrently.");
    
    gint64 start_time = g_get_monotonic_time();
    char buf[4096];
    
    while (!aborted && g_get_monotonic_time() - start_time < 10000) {
        size_t available = 0;
        const char *ptr = piece_table_iter_get_chunk(&task->iter, &available);
        
        if (!ptr || available == 0) {
            aborted = (task->current_offset < task->total_size); /* could not read everything */
            break;
        }
        
        size_t chunk_len = MIN(available, sizeof(buf));
        
        /* Copy to mutable buffer */
        memcpy(buf, ptr, chunk_len);
        
        piece_table_iter_advance(&task->iter, chunk_len);
        
        /* Apply transform if in range */
        size_t chunk_start = task->current_offset;
        size_t chunk_end = task->current_offset + chunk_len;
        
        /* Check intersection with selection [start, end) */
        size_t intersect_start = MAX(chunk_start, task->start);
        size_t intersect_end = MIN(chunk_end, task->end);
        
        if (intersect_start < intersect_end) {
            /* There is overlap */
            size_t buf_off_start = intersect_start - chunk_start;
            size_t len = intersect_end - intersect_start;
            
            for (size_t i = 0; i < len; i++) {
                char c = buf[buf_off_start + i];
                char r = c;
                
                if (task->type == CHANGE_CASE_TITLE) {
                    if (g_ascii_isalpha(c)) {
                        r = task->new_word ? g_ascii_toupper(c) : g_ascii_tolower(c);
                        task->new_word = FALSE;
                    } else if (g_ascii_isspace(c) || g_ascii_ispunct(c)) {
                        task->new_word = TRUE;
                    }
                } else if (task->type == CHANGE_CASE_INVERT) {
                    if (g_ascii_isupper(c)) r = g_ascii_tolower(c);
                    else if (g_ascii_islower(c)) r = g_ascii_toupper(c);
                } else if (task->simple_func) {
                    r = task->simple_func(c);
                }
                
                buf[buf_off_start + i] = r;
            }
        } else {
             /* Outside selection */
             if (task->type == CHANGE_CASE_TITLE) {
                 if (chunk_end <= task->start) {
                     for (size_t i = 0; i < chunk_len; i++) {
                         char c = buf[i];
                         if (g_ascii_isalpha(c)) task->new_word = FALSE;
                         else if (g_ascii_isspace(c) || g_ascii_ispunct(c)) task->new_word = TRUE;
                     }
                 }
             }
        }
        
        /* Write to output */
        fwrite(buf, 1, chunk_len, task->output_file);
        task->current_offset += chunk_len;
    }
    
    if (aborted || task->current_offset >= task->total_size) {
        gboolean ok = !aborted && commit_output_file(doc, task->output_file, task->total_size);
        ReplaceProgressCallback callback = task->callback;
        void *callback_data = task->user_data;
        task->idle_id = 0;
        streaming_change_case_task_free(task);
        if (callback) callback(ok ? 1000 : -1, 1000, TRUE, callback_data);
        return G_SOURCE_REMOVE;
    }
    
    /* Per mille: the offsets may not fit into the int parameters */
    if (task->callback) {
        task->callback((int)((double)task->current_offset / task->total_size * 1000), 1000, FALSE, task->user_data);
    }
    return G_SOURCE_CONTINUE;
}

StreamingChangeCaseTask *
document_change_case_streaming_start(Document *doc, 
                                     size_t start, size_t end,
                                     CharTransformFunc simple_func,
                                     int type,
                                     ReplaceProgressCallback callback, void *user_data)
{
    if (!doc) return NULL;
    
    /* Disk Space Check: Ensure we have enough space for the temp file copy */
    size_t total_size = document_get_length(doc);
    /* Require 5% margin or at least 10MB extra */
    size_t required = total_size + (total_size / 20) + (10 * 1024 * 1024);
    
    if (!check_disk_space(document_temp_dir(), required)) {
        return NULL;
    }
    
    StreamingChangeCaseTask *task = g_new0(StreamingChangeCaseTask, 1);
    task->doc = document_begin_task(doc);
    task->start_change_count = doc->pt->change_count;
    task->start = MIN(start, end);
    task->end = MAX(start, end);
    task->simple_func = simple_func;
    task->type = type;
    task->callback = callback;
    task->user_data = user_data;
    task->new_word = TRUE; /* Default start state */
    
    int fd = create_temp_file("vite_case");
    if (fd < 0 || !(task->output_file = fdopen(fd, "w+"))) {
        if (fd >= 0) close(fd);
        streaming_change_case_task_free(task);
        return NULL;
    }
    
    piece_table_iter_init(doc->pt, &task->iter);

    task->total_size = document_get_length(doc);
    task->current_offset = 0;
    
    task->idle_id = g_idle_add(streaming_change_case_idle_step, task);
    return task;
}

void
document_change_case_streaming_cancel(StreamingChangeCaseTask *task)
{
    streaming_change_case_task_free(task);
}

/* ============================================================================
 * Save Implementation - Atomic file saving with temp file + rename
 * ============================================================================ */

gboolean
document_check_encoding_lossy(Document *doc)
{
    if (!doc) return FALSE;
    return piece_table_check_encoding_lossy(doc->pt);
}

/* Async Save Task */
struct _DocumentSaveTask {
    Document *doc;
    char *path;        /* as the user knows it; may be a symlink */
    char *target_path; /* the real file that gets replaced */
    char *temp_path;
    FileStamp replaces; /* the version of target_path that may be replaced */
    int fd;
    PieceTableSaveTask *pt_task;
};

/* Saving replaces the file with rename(). For a symlink that has to happen to the
 * file it points to, or the link would turn into a regular file. */
static char *
resolve_save_target(const char *path)
{
    char *real = realpath(path, NULL);
    if (real) {
        char *copy = g_strdup(real);
        free(real);
        return copy;
    }
    char *link = g_file_read_link(path, NULL);
    if (link) {
        /* Dangling link: create what it points to */
        char *dir = g_path_get_dirname(path);
        char *target = g_canonicalize_filename(link, dir);
        g_free(dir);
        g_free(link);
        return target;
    }
    return g_strdup(path);
}

static void
document_save_task_free(DocumentSaveTask *task)
{
    if (!task) return;
    if (task->pt_task) piece_table_save_async_finalize(task->pt_task);
    if (task->fd >= 0) close(task->fd);
    if (task->temp_path) unlink(task->temp_path); /* no-op after the rename */
    g_free(task->temp_path);
    g_free(task->target_path);
    g_free(task->path);
    document_free(task->doc);
    g_free(task);
}

static void
set_changed_during_save_error(GError **error)
{
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG,
                        _("Another program changed the file during the save, so it was left as it is. Your text is still open."));
}

DocumentSaveTask *
document_save_async_start(Document *doc, const char *path, GError **error)
{
    if (!doc || !path || !*path) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Invalid path");
        return NULL;
    }
    
    DocumentSaveTask *task = g_new0(DocumentSaveTask, 1);
    task->doc = document_ref(doc); /* Keep doc alive during async save */
    task->path = g_strdup(path);
    task->target_path = resolve_save_target(path);
    task->fd = -1;
    task->replaces = file_stamp_read(task->target_path);
    
    /* The user has agreed to replace the version that was checked, not a later one */
    if (doc->has_save_checked && g_strcmp0(path, doc->file_path) == 0) {
        doc->has_save_checked = FALSE;
        if (task->replaces.exists && !file_stamp_equal(&task->replaces, &doc->save_checked)) {
            set_changed_during_save_error(error);
            document_save_task_free(task);
            return NULL;
        }
    }
    
    /* rename() only asks the folder for permission, not the file */
    if (task->replaces.exists && access(task->target_path, W_OK) != 0) {
        int err = errno;
        char *name = g_path_get_basename(task->target_path);
        g_set_error(error, G_IO_ERROR, g_io_error_from_errno(err),
                    _("You do not have permission to change %s. Use Save As to keep your text in another file."), name);
        g_free(name);
        document_save_task_free(task);
        return NULL;
    }
    
    char *dir = g_path_get_dirname(task->target_path);
    size_t total_size = document_get_length(doc);
    if (!check_disk_space(dir, total_size + (total_size / 20) + (1024 * 1024))) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, _("Not enough disk space in %s"), dir);
        g_free(dir);
        document_save_task_free(task);
        return NULL;
    }
    
    /* Temp file in the same directory, for an atomic rename */
    char *temp_path = g_strdup_printf("%s/.vite_save_XXXXXX", dir);
    task->fd = mkstemp(temp_path);
    if (task->fd < 0) {
        int err = errno;
        g_set_error(error, G_IO_ERROR, g_io_error_from_errno(err),
                    _("Cannot write to the folder %s: %s"), dir, strerror(err));
        g_free(temp_path);
        g_free(dir);
        document_save_task_free(task);
        return NULL;
    }
    g_free(dir);
    task->temp_path = temp_path;
    
    struct stat st;
    if (stat(task->target_path, &st) == 0) {
        /* Keep owner and mode. chown() clears setuid bits, so it goes first; the
           owner can only be kept by root, but the group often can. */
        if (fchown(task->fd, st.st_uid, st.st_gid) != 0 &&
            fchown(task->fd, (uid_t)-1, st.st_gid) != 0) {
            g_debug("Could not keep the owner of %s", task->target_path);
        }
        fchmod(task->fd, st.st_mode & 07777);
    } else {
        mode_t mask = umask(0);
        umask(mask);
        fchmod(task->fd, 0666 & ~mask);
    }
    
    task->pt_task = piece_table_save_async_start(doc->pt, task->fd);
    return task;
}

gboolean
document_save_async_step(DocumentSaveTask *task, gint64 budget_us, double *progress_out)
{
    if (!task) {
        if (progress_out) *progress_out = 1.0;
        return TRUE;
    }
    
    return piece_table_save_async_step(task->pt_task, budget_us, progress_out);
}

/* Make the rename itself survive a power cut. Not every file system can do this. */
static void
sync_folder_of(const char *path)
{
    char *dir = g_path_get_dirname(path);
    int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd >= 0) {
        if (fsync(fd) != 0) g_debug("Could not sync %s: %s", dir, strerror(errno));
        close(fd);
    }
    g_free(dir);
}

void
document_save_async_finish(DocumentSaveTask *task, GError **error)
{
    if (!task) return;
    
    struct stat written, installed;
    GError *write_err = piece_table_save_async_get_error(task->pt_task);
    FileStamp now = file_stamp_read(task->target_path);
    if (write_err) {
        g_propagate_error(error, write_err);
    } else if (now.exists && !file_stamp_equal(&now, &task->replaces)) {
        set_changed_during_save_error(error);
    } else if (fstat(task->fd, &written) != 0 || rename(task->temp_path, task->target_path) < 0) {
        int err = errno;
        g_set_error(error, G_IO_ERROR, g_io_error_from_errno(err),
                    _("The file could not be replaced: %s"), strerror(err));
    } else {
        g_clear_pointer(&task->temp_path, g_free);
        sync_folder_of(task->target_path);
        close(task->fd);
        task->fd = -1;
        document_set_file_path(task->doc, task->path);
        /* Network file systems may adjust the time when the file is closed. A different
           inode means that someone already replaced our version: that is a change. */
        if (stat(task->target_path, &installed) == 0 &&
            installed.st_dev == written.st_dev && installed.st_ino == written.st_ino &&
            installed.st_size == written.st_size) {
            written = installed;
        }
        set_disk_base(task->doc, file_stamp_from_stat(&written));
        schedule_disk_check(task->doc);
        document_mark_saved(task->doc);
    }
    document_save_task_free(task);
}

void
document_save_async_cancel(DocumentSaveTask *task)
{
    document_save_task_free(task);
}

gboolean
document_save_async_had_lossy(DocumentSaveTask *task)
{
    if (!task || !task->pt_task) return FALSE;
    return piece_table_save_async_had_lossy(task->pt_task);
}

size_t
document_get_line_into(Document *doc, size_t line_index, char *buf, size_t buf_len)
{
    return piece_table_get_line_into(doc->pt, line_index, buf, buf_len);
}

void
document_iter_init(Document *doc, DocumentIter *iter, size_t line_index)
{
    if (line_index == 0) {
        piece_table_iter_init(doc->pt, &iter->iter);
    } else {
        piece_table_iter_init_at_line(doc->pt, &iter->iter, line_index);
    }
}

size_t
document_iter_next_line(DocumentIter *iter, char *buf, size_t buf_len)
{
    return piece_table_iter_get_next_line(&iter->iter, buf, buf_len);
}
