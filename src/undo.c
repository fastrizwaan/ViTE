#include "undo.h"
#include "piece-table.h"
#include "resource-check.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/mman.h>

/* Zero-RAM strategy: No RAM threshold, always disk. */

static const char *
undo_temp_dir(void)
{
    return resource_get_vite_cache_dir();
}

static gboolean
undo_stack_open_log_file(UndoStack *s)
{
    if (s->log_file) {
        fclose(s->log_file);
        s->log_file = NULL;
    }
    if (s->log_file_path) {
        g_free(s->log_file_path);
        s->log_file_path = NULL;
    }

    const char *tmp_dir = undo_temp_dir();
#ifdef O_TMPFILE
    int fd = open(tmp_dir, O_TMPFILE | O_RDWR | O_EXCL, 0600);
    if (fd != -1) {
        s->log_file = fdopen(fd, "w+b");
        if (!s->log_file) {
            close(fd);
        }
    } else
#endif
    {
        char *path = g_strdup_printf("%s/vite_undo_log_XXXXXX", tmp_dir);
        int fd = mkstemp(path);
        if (fd != -1) {
            /* Unlink immediately so file is deleted when fd closes (crash safety) */
            unlink(path);
            s->log_file = fdopen(fd, "w+b");
            if (!s->log_file) {
                close(fd);
            }
        }
        g_free(path);
    }

    return (s->log_file != NULL);
}

UndoStack *
undo_stack_new(void)
{
    UndoStack *s = resource_safe_malloc0(sizeof(UndoStack));
    s->undo_stack = NULL;
    s->redo_stack = NULL;
    s->in_undo_redo = FALSE;
    s->current_group = NULL;
    s->group_depth = 0;
    
    /* Create log file for text storage */
    if (!undo_stack_open_log_file(s)) {
        /* Editing still works; undo_log_ready() tries again and drops the
           history if there is no log. */
        g_warning("Failed to open undo log file: %s", strerror(errno));
    }
    
    return s;
}

static void free_command(gpointer data);

static UndoCommand*
undo_command_new(void)
{
    UndoCommand *cmd = resource_safe_malloc0(sizeof(UndoCommand));
    if (cmd) {
        cmd->undo_fd = -1;
        cmd->redo_fd = -1;
    }
    return cmd;
}

static void
free_command(gpointer data)
{
    UndoCommand *cmd = data;
    
    /* cached_text is removed from struct */
 
    if (cmd->undo_fd >= 0) {
        close(cmd->undo_fd);
        cmd->undo_fd = -1;
    }
    if (cmd->redo_fd >= 0) {
        close(cmd->redo_fd);
        cmd->redo_fd = -1;
    }
    if (cmd->type == UNDO_OP_CUSTOM && cmd->custom_free) {
        cmd->custom_free(cmd->custom_data);
    }
    
    if (cmd->group_commands) {
        g_list_free_full(cmd->group_commands, free_command);
    }
    if (cmd->carets_before) g_array_unref(cmd->carets_before);
    if (cmd->carets_after) g_array_unref(cmd->carets_after);
    g_free(cmd);
}

void
undo_stack_free(UndoStack *stack)
{
    if (!stack) return;
    g_list_free_full(stack->undo_stack, free_command);
    g_list_free_full(stack->redo_stack, free_command);
    if (stack->current_group) {
        free_command(stack->current_group);
    }
    
    if (stack->log_file) {
        fclose(stack->log_file);
    }
    if (stack->log_file_path) {
        unlink(stack->log_file_path);
        g_free(stack->log_file_path);
    }
    
    /* map_base removed */
    
    g_free(stack);
}

void
undo_stack_clear(UndoStack *stack)
{
    if (!stack) return;
    
    g_list_free_full(stack->undo_stack, free_command);
    stack->undo_stack = NULL;
    stack->undo_count = 0;
    
    g_list_free_full(stack->redo_stack, free_command);
    stack->redo_stack = NULL;
    
    if (stack->current_group) {
        free_command(stack->current_group);
        stack->current_group = NULL;
    }
    
    stack->group_depth = 0;
    stack->current_group_size = 0;
    stack->history_discarded = FALSE;
    stack->base_serial = ++stack->last_serial;
    
    /* No command references the log any more: start a fresh (unlinked) log file so the
     * disk space of the old one is released instead of growing forever. Pieces that
     * still map the old file keep it alive until they are gone. */
    if (stack->log_file && stack->log_written > 0) {
        if (!undo_stack_open_log_file(stack)) {
            g_warning("undo_stack_clear: Failed to recreate undo log");
        }
    }
    stack->log_written = 0;
}

/* Called when a command could not be recorded completely in the undo log (disk full,
 * short write). Keeping such a command would make undo/redo apply the wrong number of
 * bytes and corrupt the document, so the whole history is dropped instead. An open
 * group stays open (its nesting depth is kept); only its recorded commands go. */
void
undo_stack_discard_history(UndoStack *stack, const char *reason)
{
    if (!stack) return;
    g_warning("Undo history discarded: %s", reason ? reason : "undo log write failed");

    g_list_free_full(stack->undo_stack, free_command);
    stack->undo_stack = NULL;
    stack->undo_count = 0;

    g_list_free_full(stack->redo_stack, free_command);
    stack->redo_stack = NULL;

    if (stack->current_group) {
        g_list_free_full(stack->current_group->group_commands, free_command);
        stack->current_group->group_commands = NULL;
    }
    stack->current_group_size = 0;
    stack->history_discarded = TRUE;
    stack->base_serial = ++stack->last_serial;

    if (stack->log_file && !undo_stack_open_log_file(stack)) {
        g_warning("undo_stack_discard_history: Failed to recreate undo log");
    }
    stack->log_written = 0;
}

static void
maybe_prune_undo_history(UndoStack *stack)
{
    /* 1. Check command count limit */
    if (stack->undo_count > UNDO_MAX_COMMANDS) {
        /* Find the tail and prune the last 10% */
        size_t to_prune = stack->undo_count / 10;
        if (to_prune == 0) to_prune = 1;
        
        GList *tail = g_list_last(stack->undo_stack);
        while (tail && to_prune > 0) {
            GList *prev = tail->prev;
            /* Undoing everything now leads back to this state, not to the original */
            stack->base_serial = ((UndoCommand *)tail->data)->serial;
            free_command(tail->data);
            stack->undo_stack = g_list_delete_link(stack->undo_stack, tail);
            stack->undo_count--;
            to_prune--;
            tail = prev;
        }
    }
    
    /* 2. Check log size limit (e.g. 2GB) */
    if (stack->log_file && stack->log_written > UNDO_MAX_LOG_SIZE) {
        g_warning("Undo log exceeded %llu bytes. Truncating history to reclaim disk space.", (unsigned long long)UNDO_MAX_LOG_SIZE);
        
        /* Clear all history to safely truncate log */
        g_list_free_full(stack->undo_stack, free_command);
        stack->undo_stack = NULL;
        stack->undo_count = 0;
        
        g_list_free_full(stack->redo_stack, free_command);
        stack->redo_stack = NULL;
        stack->history_discarded = TRUE; /* saved state can no longer be recognised */
        stack->base_serial = ++stack->last_serial;
        
        /* Truncate log file by unlinking/recreating so we don't corrupt existing mmaps */
        if (!undo_stack_open_log_file(stack)) {
            g_warning("Failed to recreate undo log after truncation");
        }
        stack->log_written = 0;
    }
}

void
undo_stack_push_command(UndoStack *stack, UndoCommand *cmd)
{
    /* A finished group keeps the serial of its last edit */
    if (cmd->serial == 0) cmd->serial = ++stack->last_serial;
    if (stack->current_group) {
        stack->current_group->serial = cmd->serial;
        /* O(1) prepend - list is reversed in undo_stack_end_group() */
        stack->current_group->group_commands = g_list_prepend(stack->current_group->group_commands, cmd);
    } else {
        stack->undo_stack = g_list_prepend(stack->undo_stack, cmd);
        stack->undo_count++;
        /* Clear redo stack */
        g_list_free_full(stack->redo_stack, free_command);
        stack->redo_stack = NULL;
        /* Prune if over limit */
        maybe_prune_undo_history(stack);
    }
}

/* Commands store their text in the log. Without one, a command could not be undone
 * correctly, so the history is dropped instead. */
static gboolean
undo_log_ready(UndoStack *stack)
{
    if (stack->log_file) return TRUE;
    if (undo_stack_open_log_file(stack)) {
        /* Older commands point into the lost log */
        if (stack->undo_stack || stack->redo_stack)
            undo_stack_discard_history(stack, "the undo log was lost");
        return stack->log_file != NULL;
    }
    undo_stack_discard_history(stack, "the undo log is not available");
    return FALSE;
}

void
undo_stack_push_insert(UndoStack *stack, size_t start, const char *text, size_t len)
{
    if (stack->in_undo_redo) return;
    
    /* Validate size */
    if (!resource_size_valid(len)) {
        g_warning("undo_stack_push_insert: Invalid size %zu (possible overflow)", len);
        return;
    }
    if (!undo_log_ready(stack)) return;
    
    UndoCommand *cmd = undo_command_new();
    cmd->type = UNDO_OP_INSERT;
    cmd->start = start;
    cmd->length = len;
    
    if (stack->current_group) {
        stack->current_group_size += len;
    }
    
    /* Zero-RAM Strategy: Always write to disk log */
    if (stack->log_file && len > 0) {
        fseeko(stack->log_file, 0, SEEK_END);
        cmd->log_offset = ftello(stack->log_file);
        
        /* Check disk space before writing */
        if (!resource_can_write_disk(undo_temp_dir(), len)) {
             free_command(cmd);
             undo_stack_discard_history(stack, "not enough disk space for the undo log");
             return;
        }
        size_t written = fwrite(text, 1, len, stack->log_file);
        if (len >= 4096) fflush(stack->log_file);
        stack->log_written += written;
        if (written != len) {
             free_command(cmd);
             undo_stack_discard_history(stack, "short write to the undo log");
             return;
        }
    }
    
    undo_stack_push_command(stack, cmd);
}

void
undo_stack_push_insert_from_fd(UndoStack *stack, size_t start, int fd, size_t len)
{
    if (stack->in_undo_redo) return;
    
    /* Validate size */
    if (!resource_size_valid(len)) {
        g_warning("undo_stack_push_insert_from_fd: Invalid size %zu", len);
        return;
    }
    if (!undo_log_ready(stack)) return;

    UndoCommand *cmd = undo_command_new();
    cmd->type = UNDO_OP_INSERT;
    cmd->start = start;
    cmd->length = len;

    /* Zero-RAM Strategy: Always write to disk log */
    if (stack->log_file && len > 0 && fd >= 0) {
        fseeko(stack->log_file, 0, SEEK_END);
        cmd->log_offset = ftello(stack->log_file);
        
        /* Check disk space */
        if (!resource_can_write_disk(undo_temp_dir(), len)) {
             free_command(cmd);
             undo_stack_discard_history(stack, "not enough disk space for the undo log");
             return;
        } else {
            /* Copy data loop */
            char buf[65536]; /* 64KB buffer */
            size_t written = 0;
            off_t original_pos = lseek(fd, 0, SEEK_CUR);
            lseek(fd, 0, SEEK_SET);
    
            while (written < len) {
                size_t to_read = len - written;
                if (to_read > sizeof(buf)) to_read = sizeof(buf);
                
                ssize_t r = read(fd, buf, to_read);
                if (r <= 0) break;
                
                size_t w = fwrite(buf, 1, r, stack->log_file);
                written += w;
                if (w != (size_t)r) break;
            }
            fflush(stack->log_file);
            stack->log_written += written;
            lseek(fd, original_pos, SEEK_SET); /* Restore FD pos */
            
            if (written != len) {
                free_command(cmd);
                undo_stack_discard_history(stack, "short write to the undo log");
                return;
            }
        }
    }

    undo_stack_push_command(stack, cmd);
}

struct _UndoInsertFdTask {
    UndoStack *stack;
    size_t start;
    int fd;
    size_t total_len;
    size_t written;
    UndoCommand *cmd;
    gboolean failed; /* log incomplete: discard history instead of pushing cmd */
};

UndoInsertFdTask *
undo_stack_push_insert_from_fd_async(UndoStack *stack, size_t start, int fd, size_t len)
{
    if (stack->in_undo_redo) return NULL;
    if (!resource_size_valid(len)) return NULL;
    
    UndoInsertFdTask *task = resource_safe_malloc0(sizeof(UndoInsertFdTask));
    task->stack = stack;
    task->start = start;
    task->fd = fd;
    task->total_len = len;
    
    task->cmd = undo_command_new();
    task->cmd->type = UNDO_OP_INSERT;
    task->cmd->start = start;
    task->cmd->length = len;
    
    if (stack->current_group) {
        stack->current_group_size += len;
    }
    
    if (undo_log_ready(stack) && len > 0) {
        fseeko(stack->log_file, 0, SEEK_END);
        task->cmd->log_offset = ftello(stack->log_file);
        
        if (!resource_can_write_disk(undo_temp_dir(), len)) {
             task->failed = TRUE;
             task->total_len = 0;
        }
    } else {
        task->failed = (len > 0);
        task->total_len = 0; /* Nothing to write */
    }
    
    return task;
}

gboolean
undo_stack_push_insert_from_fd_step(UndoInsertFdTask *task, gint64 budget_micros, double *progress)
{
    if (!task) return FALSE;
    if (task->written >= task->total_len) return FALSE;
    
    gint64 start_time = g_get_monotonic_time();
    char buf[64 * 1024]; /* 64KB chunk */
    
    while (task->written < task->total_len) {
        size_t to_read = task->total_len - task->written;
        if (to_read > sizeof(buf)) to_read = sizeof(buf);
        
        ssize_t r = read(task->fd, buf, to_read);
        if (r <= 0) {
            task->failed = TRUE;
            task->total_len = task->written;
            break; /* EOF or error */
        }
        
        size_t written = fwrite(buf, 1, r, task->stack->log_file);
        task->written += written;
        task->stack->log_written += written;
        
        if (written != (size_t)r) {
            g_warning("undo_stack_push_insert_from_fd_step: Short write %zu < %zd", written, r);
            task->failed = TRUE;
            task->total_len = task->written;
            break;
        }
        
        if (g_get_monotonic_time() - start_time >= budget_micros) {
            g_debug("undo_stack_push_insert_from_fd_step processed %zu MB in %f seconds", task->written / (1024 * 1024), (g_get_monotonic_time() - start_time) / 1000000.0);
            break; /* Yield */
        }
    }
    
    if (progress && task->total_len > 0) {
        *progress = (double)task->written / task->total_len;
    }
    
    return task->written < task->total_len;
}

void
undo_stack_push_insert_from_fd_finish(UndoInsertFdTask *task)
{
    if (!task) return;
    if (task->stack->log_file) fflush(task->stack->log_file);
    if (task->failed) {
        free_command(task->cmd);
        undo_stack_discard_history(task->stack, "could not record the paste in the undo log");
    } else {
        undo_stack_push_command(task->stack, task->cmd);
    }
    g_free(task);
}

void
undo_stack_push_insert_from_fd_cancel(UndoInsertFdTask *task)
{
    if (!task) return;
    free_command(task->cmd);
    g_free(task);
}

void
undo_stack_push_delete(UndoStack *stack, size_t start, const char *deleted_text, size_t len)
{
    if (stack->in_undo_redo) return;
    
    if (!resource_size_valid(len)) {
         g_warning("undo_stack_push_delete: Invalid size %zu (possible overflow)", len);
         return;
    }
    if (!undo_log_ready(stack)) return;
    
    UndoCommand *cmd = undo_command_new();
    cmd->type = UNDO_OP_DELETE;
    cmd->start = start;
    cmd->length = len;
    
    if (stack->current_group) {
        stack->current_group_size += len;
    }
    
    /* Always write to disk */
    if (stack->log_file && len > 0) {
        fseeko(stack->log_file, 0, SEEK_END);
        cmd->log_offset = ftello(stack->log_file);
        
        if (!resource_can_write_disk(undo_temp_dir(), len)) {
             free_command(cmd);
             undo_stack_discard_history(stack, "not enough disk space for the undo log");
             return;
        }
        size_t written = fwrite(deleted_text, 1, len, stack->log_file);
        if (len >= 4096) fflush(stack->log_file);
        stack->log_written += written;
        if (written != len) {
             free_command(cmd);
             undo_stack_discard_history(stack, "short write to the undo log");
             return;
        }
    }
    
    undo_stack_push_command(stack, cmd);
}

void
undo_stack_push_delete_streaming(UndoStack *stack, size_t start, PieceTable *pt, size_t offset, size_t len)
{
    if (stack->in_undo_redo) return;
    
    if (!resource_size_valid(len)) {
        g_warning("undo_stack_push_delete_streaming: Invalid size %zu", len);
        return;
    }
    if (!undo_log_ready(stack)) return;
    
    UndoCommand *cmd = undo_command_new();
    cmd->type = UNDO_OP_DELETE;
    cmd->start = start;
    cmd->length = len;
    
    if (stack->current_group) {
        stack->current_group_size += len;
    }
    
    /* Zero-copy streaming: read directly from piece table mmap'd data into log */
    if (stack->log_file && len > 0) {
        if (!resource_can_write_disk(undo_temp_dir(), len)) {
            free_command(cmd);
            undo_stack_discard_history(stack, "not enough disk space for the undo log");
            return;
        } else {
            fseeko(stack->log_file, 0, SEEK_END);
            cmd->log_offset = ftello(stack->log_file);
            
            PieceTableIter iter;
            piece_table_iter_init_at_offset(pt, &iter, offset);
            
            size_t written = 0;
            while (written < len) {
                size_t chunk_len = 0;
                const char *chunk = piece_table_iter_get_chunk(&iter, &chunk_len);
                if (!chunk || chunk_len == 0) break;
                
                /* Clamp to remaining bytes needed */
                size_t to_write = len - written;
                if (chunk_len > to_write) chunk_len = to_write;
                
                size_t w = fwrite(chunk, 1, chunk_len, stack->log_file);
                written += w;
                if (w != chunk_len) {
                    g_warning("undo_stack_push_delete_streaming: Short write %zu < %zu", w, chunk_len);
                    break;
                }
                
                piece_table_iter_advance(&iter, chunk_len);
            }
            fflush(stack->log_file);
            stack->log_written += written;
            
            if (written != len) {
                free_command(cmd);
                undo_stack_discard_history(stack, "short write to the undo log");
                return;
            }
        }
    }
    
    undo_stack_push_command(stack, cmd);
}

void
undo_stack_push_restore_fd(UndoStack *stack, int undo_fd, int redo_fd)
{
    if (stack->in_undo_redo) return;

    UndoCommand *cmd = undo_command_new();
    cmd->type = UNDO_OP_RESTORE_FROM_PATH;
    cmd->undo_fd = undo_fd;
    cmd->redo_fd = redo_fd;
    
    undo_stack_push_command(stack, cmd);
}

void
undo_stack_push_custom(UndoStack *stack, void *data, void (*exec_func)(void *, gboolean), void (*free_func)(void *))
{
    if (stack->in_undo_redo) return;

    UndoCommand *cmd = undo_command_new();
    cmd->type = UNDO_OP_CUSTOM;
    cmd->custom_data = data;
    cmd->custom_execute = exec_func;
    cmd->custom_free = free_func;
    
    undo_stack_push_command(stack, cmd);
}

void
undo_stack_begin_group(UndoStack *stack)
{
    stack->group_depth++;
    if (stack->group_depth > 1) return;
    
    /* If for some reason current_group is already set (should differ from depth > 1 check), abort */
    if (stack->current_group) return; 
    
    UndoCommand *group = undo_command_new();
    group->type = UNDO_OP_GROUP;
    stack->current_group = group;
    stack->current_group_size = 0; /* Reset accumulator */
}

void
undo_stack_end_group(UndoStack *stack)
{
    if (stack->group_depth > 0) stack->group_depth--;
    
    if (stack->group_depth > 0) return; /* Still nested */
    
    if (!stack->current_group) return;
    
    UndoCommand *group = stack->current_group;
    stack->current_group = NULL;
    
    if (group->group_commands == NULL) {
        free_command(group);
    } else {
        /* Reverse the list since we used g_list_prepend for O(1) building */
        group->group_commands = g_list_reverse(group->group_commands);
        undo_stack_push_command(stack, group);
    }
    if (stack->log_file) {
        fflush(stack->log_file);
    }
}

void
undo_stack_set_group_selection(UndoStack *stack, size_t start, size_t end)
{
    if (stack->current_group) {
        stack->current_group->has_selection = TRUE;
        stack->current_group->selection_start = start;
        stack->current_group->selection_end = end;
    }
}

void
undo_stack_set_group_selection_after(UndoStack *stack, size_t start, size_t end)
{
    if (stack->current_group) {
        stack->current_group->has_redo_selection = TRUE;
        stack->current_group->redo_selection_start = start;
        stack->current_group->redo_selection_end = end;
    }
}

void
undo_stack_set_group_carets_before(UndoStack *stack, GArray *carets)
{
    UndoCommand *group = stack->current_group;
    if (!group || group->carets_before || group->group_commands) {
        g_array_unref(carets);
        return;
    }
    group->carets_before = carets;
}

void
undo_stack_set_group_carets_after(UndoStack *stack, GArray *carets)
{
    UndoCommand *group = stack->current_group;
    if (!group || !group->carets_before) {
        g_array_unref(carets);
        return;
    }
    if (group->carets_after) g_array_unref(group->carets_after);
    group->carets_after = carets;
}

static void
execute_command(UndoStack *stack, UndoCommand *cmd, PieceTable *pt, gboolean undo)
{
    if (cmd->type == UNDO_OP_INSERT) {
        if (undo) {
             /* Delete what was inserted */
             piece_table_delete(pt, cmd->start, cmd->length);
        } else {
             /* Redo Insert: Zero-copy insert directly from undo log file */
             if (stack->log_file && cmd->length > 0) {
                 fflush(stack->log_file); /* Ensure all writes are on disk */
                 piece_table_insert_from_fd_range(pt, cmd->start, fileno(stack->log_file), cmd->log_offset, cmd->length);
             } else {
                 g_warning("execute_command: Undo log unavailable");
             }
        }
    } else if (cmd->type == UNDO_OP_DELETE) {
        if (undo) {
             /* Undo Delete -> Zero-copy insert directly from undo log file */
             if (stack->log_file && cmd->length > 0) {
                 fflush(stack->log_file); /* Ensure all writes are on disk */
                 piece_table_insert_from_fd_range(pt, cmd->start, fileno(stack->log_file), cmd->log_offset, cmd->length);
             } else {
                 g_warning("execute_command: Undo log unavailable");
             }
        } else {
             /* Redo Delete */
             piece_table_delete(pt, cmd->start, cmd->length);
        }
    } else if (cmd->type == UNDO_OP_RESTORE_FROM_PATH) {
        int fd = undo ? cmd->undo_fd : cmd->redo_fd;
        
        if (fd >= 0) {
            struct stat st;
            fstat(fd, &st);
            size_t sz = st.st_size;
            lseek(fd, 0, SEEK_SET);
            piece_table_replace_from_fd(pt, fd, sz, 0);
        } else if (!undo && cmd->undo_fd >= 0 && cmd->redo_fd == -1) {
            /* Redo for whole-document deletion: clear the piece table */
            piece_table_replace_all(pt, "", 0, 0);
        }
        
    } else if (cmd->type == UNDO_OP_GROUP) {
        if (undo) {
            /* Undo in reverse order */
            for (GList *l = g_list_last(cmd->group_commands); l; l = l->prev) {
                execute_command(stack, l->data, pt, TRUE);
            }
        } else {
            /* Redo in forward order */
            for (GList *l = cmd->group_commands; l; l = l->next) {
                execute_command(stack, l->data, pt, FALSE);
            }
        }
    } else if (cmd->type == UNDO_OP_CUSTOM) {
        if (cmd->custom_execute) {
            cmd->custom_execute(cmd->custom_data, undo);
        }
    }
}

/* Helper to extract info from a command (or the relevant sub-command in a group) */
static void
get_command_info(UndoCommand *cmd, gboolean undo, UndoInfo *info)
{
    info->success = TRUE;
    
    if (cmd->type == UNDO_OP_GROUP) {
        /* If the group has explicit selection info, prioritize it */
        gboolean group_has_sel = (undo && cmd->has_selection) || (!undo && cmd->has_redo_selection);
        
        if (group_has_sel) {
            info->success = TRUE; /* implicit */
            info->has_selection = TRUE;
            if (undo) {
                info->selection_start = cmd->selection_start;
                info->selection_end = cmd->selection_end;
            } else {
                info->selection_start = cmd->redo_selection_start;
                info->selection_end = cmd->redo_selection_end;
            }
        }
        
        /* Check sub-commands for other metadata, but prioritize group selection. */
        UndoInfo child_info = {0};
        if (undo) {
             GList *first = cmd->group_commands;
             if (first) get_command_info((UndoCommand*)first->data, undo, &child_info);
        } else {
             GList *last = g_list_last(cmd->group_commands);
             if (last) get_command_info((UndoCommand*)last->data, undo, &child_info);
        }
        
        if (!group_has_sel) {
            *info = child_info;
        } else {
            /* Merge non-selection info (start, length, type) from child */
            info->start = child_info.start;
            info->length = child_info.length;
            info->is_insert = child_info.is_insert;
        }
        info->carets = undo ? cmd->carets_before : cmd->carets_after;
        return;
    }
    
    /* Single Command */
    info->start = cmd->start;
    info->length = cmd->length;
    
    if (cmd->type == UNDO_OP_INSERT) {
        info->is_insert = !undo;
    } else if (cmd->type == UNDO_OP_DELETE) {
        info->is_insert = undo;
    } else if (cmd->type == UNDO_OP_RESTORE_FROM_PATH) {
        info->is_insert = FALSE; /* Full reload */
    } else if (cmd->type == UNDO_OP_CUSTOM) {
        info->is_insert = FALSE; /* Metadata change */
    }
}

UndoInfo
undo_stack_undo(UndoStack *stack, PieceTable *pt)
{
    UndoInfo info = {0};
    if (!stack->undo_stack) return info;
    
    UndoCommand *cmd = stack->undo_stack->data;
    stack->undo_stack = g_list_remove(stack->undo_stack, cmd);
    stack->redo_stack = g_list_prepend(stack->redo_stack, cmd);
    if (stack->undo_count > 0) stack->undo_count--;
    
    stack->in_undo_redo = TRUE;
    execute_command(stack, cmd, pt, TRUE);
    stack->in_undo_redo = FALSE;
    
    get_command_info(cmd, TRUE, &info);
    return info;
}

UndoInfo
undo_stack_redo(UndoStack *stack, PieceTable *pt)
{
    UndoInfo info = {0};
    if (!stack->redo_stack) return info;
    
    UndoCommand *cmd = stack->redo_stack->data;
    stack->redo_stack = g_list_remove(stack->redo_stack, cmd);
    stack->undo_stack = g_list_prepend(stack->undo_stack, cmd);
    stack->undo_count++;
    
    stack->in_undo_redo = TRUE;
    execute_command(stack, cmd, pt, FALSE);
    stack->in_undo_redo = FALSE;
    
    get_command_info(cmd, FALSE, &info);
    return info;
}

void *
undo_stack_peek(UndoStack *stack)
{
    if (!stack) return NULL;
    if (stack->current_group && stack->current_group->group_commands) {
        return stack->current_group;
    }
    if (!stack->undo_stack) return NULL;
    return stack->undo_stack->data;
}

uint64_t
undo_stack_state_serial(UndoStack *stack)
{
    UndoCommand *cmd = undo_stack_peek(stack);
    return cmd ? cmd->serial : stack->base_serial;
}

void *
undo_stack_peek_redo(UndoStack *stack)
{
    if (!stack || !stack->redo_stack) return NULL;
    return stack->redo_stack->data;
}

UndoInfo
undo_stack_undo_skip_execute(UndoStack *stack)
{
    UndoInfo info = {0};
    if (!stack || !stack->undo_stack) return info;
    
    UndoCommand *cmd = stack->undo_stack->data;
    stack->undo_stack = g_list_remove(stack->undo_stack, cmd);
    stack->redo_stack = g_list_prepend(stack->redo_stack, cmd);
    if (stack->undo_count > 0) stack->undo_count--;
    
    get_command_info(cmd, TRUE, &info);
    return info;
}

UndoInfo
undo_stack_redo_skip_execute(UndoStack *stack)
{
    UndoInfo info = {0};
    if (!stack || !stack->redo_stack) return info;
    
    UndoCommand *cmd = stack->redo_stack->data;
    stack->redo_stack = g_list_remove(stack->redo_stack, cmd);
    stack->undo_stack = g_list_prepend(stack->undo_stack, cmd);
    stack->undo_count++;
    
    get_command_info(cmd, FALSE, &info);
    return info;
}

/* Incremental Undo Executor */
struct _UndoExecutor {
    UndoStack *stack;
    PieceTable *pt;
    UndoCommand *cmd;
    gboolean is_undo;
    GList *current_node;
    size_t processed;
    size_t total;
    UndoInfo info;
    UndoExecutorCallback callback;
    gpointer user_data;
};

UndoExecutor *
undo_executor_start_undo(UndoStack *stack, PieceTable *pt, UndoExecutorCallback cb, gpointer user_data)
{
    if (!stack->undo_stack) return NULL;
    
    UndoCommand *cmd = stack->undo_stack->data;
    stack->undo_stack = g_list_remove(stack->undo_stack, cmd);
    stack->redo_stack = g_list_prepend(stack->redo_stack, cmd);
    if (stack->undo_count > 0) stack->undo_count--;
    
    UndoExecutor *exec = resource_safe_malloc0(sizeof(UndoExecutor));
    exec->stack = stack;
    exec->pt = pt;
    exec->cmd = cmd;
    exec->is_undo = TRUE;
    exec->callback = cb;
    exec->user_data = user_data;
    
    if (cmd->type == UNDO_OP_GROUP) {
        exec->current_node = g_list_last(cmd->group_commands);
        exec->total = g_list_length(cmd->group_commands);
    } else {
        exec->total = 1;
    }
    
    return exec;
}

UndoExecutor *
undo_executor_start_redo(UndoStack *stack, PieceTable *pt, UndoExecutorCallback cb, gpointer user_data)
{
    if (!stack->redo_stack) return NULL;
    
    UndoCommand *cmd = stack->redo_stack->data;
    stack->redo_stack = g_list_remove(stack->redo_stack, cmd);
    stack->undo_stack = g_list_prepend(stack->undo_stack, cmd);
    stack->undo_count++;
    
    UndoExecutor *exec = resource_safe_malloc0(sizeof(UndoExecutor));
    exec->stack = stack;
    exec->pt = pt;
    exec->cmd = cmd;
    exec->is_undo = FALSE;
    exec->callback = cb;
    exec->user_data = user_data;
    
    if (cmd->type == UNDO_OP_GROUP) {
        exec->current_node = cmd->group_commands;
        exec->total = g_list_length(cmd->group_commands);
    } else {
        exec->total = 1;
    }
    
    return exec;
}

gboolean
undo_executor_step(UndoExecutor *exec, gint64 budget_micros, double *progress)
{
    if (!exec) return FALSE;
    
    gint64 start_time = g_get_monotonic_time();
    exec->stack->in_undo_redo = TRUE;
    
    if (exec->cmd->type == UNDO_OP_GROUP) {
        while (exec->current_node) {
            UndoCommand *subcmd = exec->current_node->data;
            execute_command(exec->stack, subcmd, exec->pt, exec->is_undo);
            
            if (exec->callback) {
                int64_t delta = 0;
                if (subcmd->type == UNDO_OP_INSERT) {
                    delta = exec->is_undo ? -(int64_t)subcmd->length : (int64_t)subcmd->length;
                } else if (subcmd->type == UNDO_OP_DELETE) {
                    delta = exec->is_undo ? (int64_t)subcmd->length : -(int64_t)subcmd->length;
                }
                if (delta != 0) {
                    exec->callback(subcmd->type, subcmd->start, delta, exec->user_data);
                }
            }
            
            exec->processed++;
            
            if (exec->is_undo) {
                exec->current_node = exec->current_node->prev;
            } else {
                exec->current_node = exec->current_node->next;
            }
            
            if (exec->processed % 32 == 0) {
                if (g_get_monotonic_time() - start_time >= budget_micros) {
                    g_debug("undo_executor_step processed %zu commands in %f seconds", exec->processed, (g_get_monotonic_time() - start_time) / 1000000.0);
                    break; /* Yield */
                }
            }
        }
    } else {
        if (exec->processed == 0) {
            execute_command(exec->stack, exec->cmd, exec->pt, exec->is_undo);
            if (exec->callback) {
                int64_t delta = 0;
                if (exec->cmd->type == UNDO_OP_INSERT) {
                    delta = exec->is_undo ? -(int64_t)exec->cmd->length : (int64_t)exec->cmd->length;
                } else if (exec->cmd->type == UNDO_OP_DELETE) {
                    delta = exec->is_undo ? (int64_t)exec->cmd->length : -(int64_t)exec->cmd->length;
                }
                if (delta != 0) {
                    exec->callback(exec->cmd->type, exec->cmd->start, delta, exec->user_data);
                }
            }
            exec->processed = 1;
        }
    }
    
    exec->stack->in_undo_redo = FALSE;
    
    if (progress && exec->total > 0) {
        *progress = (double)exec->processed / exec->total;
    }
    
    return exec->processed < exec->total; /* return TRUE if still working */
}

UndoInfo
undo_executor_finish(UndoExecutor *exec)
{
    UndoInfo info = {0};
    if (exec) {
        get_command_info(exec->cmd, exec->is_undo, &info);
        g_free(exec);
    }
    return info;
}
