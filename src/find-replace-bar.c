#include "find-replace-bar.h"
#include "document.h"
#include <glib/gi18n.h>

struct _ViteFindReplaceBar {
    GtkBox parent_instance;

    EditorWidget *editor; /* owned, so the bar can always clean up after itself */
    Document *doc;        /* owned; the document whose changes are watched */
    
    /* UI Elements */
    GtkWidget *find_entry;
    GtkWidget *replace_entry;
    GtkWidget *matches_label;
    GtkWidget *replace_box;
    GtkWidget *replace_status_label;
    GtkWidget *replace_all_btn;
    GtkWidget *toggle_repl_btn;
    
    GtkWidget *regex_check;
    GtkWidget *case_check;
    GtkWidget *word_check; 
    
    guint search_timeout_id;
    SearchTask *current_search;
    gboolean initial_jump_done;
    gboolean just_replaced;
    
    /* Viewport Search */
    gulong viewport_scroll_handler_id;
    guint viewport_update_timeout_id;
    
    StreamingReplaceTask *current_streaming_replace;
    
    /* Filter Mode State */
    gboolean filter_mode;
    DocumentFilterTask *current_filter_task;
    FilterResult *current_filter_result;
    guint filter_tick_id;

    /* History State */
    GList *find_history;
    GList *replace_history;
    GtkWidget *find_history_btn;
    GtkWidget *replace_history_btn;
    
    char *last_find_text;
    char *last_replace_text;
};

enum {
    SIGNAL_PROGRESS_CHANGED,
    N_SIGNALS
};

static guint signals[N_SIGNALS] = {0};

static void save_history_to_disk(GList *find_history, GList *replace_history);

static const char *get_entry_real_text(GtkEditable *editable, char **cache);
static void set_entry_display_text(GtkEditable *editable, const char *text);

static void add_to_history(GList **history, const char *text) {
    if (!text || !*text) return;
    GList *found = g_list_find_custom(*history, text, (GCompareFunc)g_strcmp0);
    if (found) {
        g_free(found->data);
        *history = g_list_delete_link(*history, found);
    }
    *history = g_list_prepend(*history, g_strdup(text));
    if (g_list_length(*history) > 10) {
        GList *last = g_list_last(*history);
        g_free(last->data);
        *history = g_list_delete_link(*history, last);
    }
}

static char *get_history_file_path(void) {
    const char *state_dir = g_get_user_state_dir();
    char *app_dir = g_build_filename(state_dir, "io.github.fastrizwaan.ViTE", NULL);
    g_mkdir_with_parents(app_dir, 0755);
    char *path = g_build_filename(app_dir, "find-history.ini", NULL);
    g_free(app_dir);
    return path;
}

static void save_history_to_disk(GList *find_history, GList *replace_history) {
    GKeyFile *kf = g_key_file_new();
    
    int i = 0;
    for (GList *l = find_history; l != NULL; l = l->next, i++) {
        char key[32];
        g_snprintf(key, sizeof(key), "entry%d", i);
        g_key_file_set_string(kf, "FindHistory", key, (const char *)l->data);
    }
    g_key_file_set_integer(kf, "FindHistory", "count", i);
    
    i = 0;
    for (GList *l = replace_history; l != NULL; l = l->next, i++) {
        char key[32];
        g_snprintf(key, sizeof(key), "entry%d", i);
        g_key_file_set_string(kf, "ReplaceHistory", key, (const char *)l->data);
    }
    g_key_file_set_integer(kf, "ReplaceHistory", "count", i);
    
    char *path = get_history_file_path();
    g_key_file_save_to_file(kf, path, NULL);
    g_free(path);
    g_key_file_free(kf);
}

static GList *load_history_from_section(GKeyFile *kf, const char *section) {
    GList *history = NULL;
    int count = g_key_file_get_integer(kf, section, "count", NULL);
    if (count <= 0) return NULL;
    if (count > 10) count = 10;
    
    /* Load in reverse order so prepend gives correct order */
    for (int i = count - 1; i >= 0; i--) {
        char key[32];
        g_snprintf(key, sizeof(key), "entry%d", i);
        char *val = g_key_file_get_string(kf, section, key, NULL);
        if (val && *val) {
            history = g_list_prepend(history, val);
        } else {
            g_free(val);
        }
    }
    return history;
}

static void load_history_from_disk(GList **find_history, GList **replace_history) {
    char *path = get_history_file_path();
    GKeyFile *kf = g_key_file_new();
    
    if (g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL)) {
        *find_history = load_history_from_section(kf, "FindHistory");
        *replace_history = load_history_from_section(kf, "ReplaceHistory");
    }
    
    g_key_file_free(kf);
    g_free(path);
}

static void on_history_item_clicked(GtkButton *btn, gpointer user_data) {
    GtkWidget *entry = GTK_WIDGET(user_data);
    const char *text = gtk_button_get_label(btn);
    set_entry_display_text(GTK_EDITABLE(entry), text);
    
    GtkWidget *p = gtk_widget_get_parent(GTK_WIDGET(btn));
    while (p && !GTK_IS_POPOVER(p)) p = gtk_widget_get_parent(p);
    if (p) gtk_popover_popdown(GTK_POPOVER(p));
}

static void populate_history_popover(GtkWidget *popover, GList *history, GtkWidget *target_entry) {
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_margin_start(box, 6);
    gtk_widget_set_margin_end(box, 6);
    gtk_widget_set_margin_top(box, 6);
    gtk_widget_set_margin_bottom(box, 6);
    
    if (!history) {
        GtkWidget *label = gtk_label_new(_("No history"));
        gtk_widget_add_css_class(label, "dim-label");
        gtk_box_append(GTK_BOX(box), label);
    } else {
        for (GList *l = history; l != NULL; l = l->next) {
            GtkWidget *btn = gtk_button_new_with_label((const char *)l->data);
            gtk_widget_add_css_class(btn, "flat");
            gtk_widget_set_halign(btn, GTK_ALIGN_START);
            g_signal_connect(btn, "clicked", G_CALLBACK(on_history_item_clicked), target_entry);
            gtk_box_append(GTK_BOX(box), btn);
        }
    }
    gtk_popover_set_child(GTK_POPOVER(popover), box);
}

static void update_history_popovers(ViteFindReplaceBar *self) {
    if (self->find_history_btn) {
        GtkWidget *pop = GTK_WIDGET(gtk_menu_button_get_popover(GTK_MENU_BUTTON(self->find_history_btn)));
        if (pop) populate_history_popover(pop, self->find_history, self->find_entry);
    }
    if (self->replace_history_btn) {
        GtkWidget *pop = GTK_WIDGET(gtk_menu_button_get_popover(GTK_MENU_BUTTON(self->replace_history_btn)));
        if (pop) populate_history_popover(pop, self->replace_history, self->replace_entry);
    }
}

G_DEFINE_TYPE(ViteFindReplaceBar, vite_find_replace_bar, GTK_TYPE_BOX)

static void on_document_changed(Document *doc, void *user_data);

static void
cancel_current_search(ViteFindReplaceBar *self)
{
    if (self->editor) {
        editor_widget_set_active_search(self->editor, NULL);
    }
    if (self->current_search) {
        document_search_async_cancel(self->current_search);
        self->current_search = NULL;
    }
}

static void
disconnect_viewport_scroll(ViteFindReplaceBar *self)
{
    if (!self->viewport_scroll_handler_id) return;
    GtkAdjustment *vadj = editor_widget_get_vadjustment(self->editor);
    if (vadj && g_signal_handler_is_connected(vadj, self->viewport_scroll_handler_id)) {
        g_signal_handler_disconnect(vadj, self->viewport_scroll_handler_id);
    }
    self->viewport_scroll_handler_id = 0;
}

/* Stop a running filter and drop its result. Does not touch what the editor shows. */
static void
cancel_filter(ViteFindReplaceBar *self)
{
    if (self->filter_tick_id) {
        g_source_remove(self->filter_tick_id);
        self->filter_tick_id = 0;
    }
    if (self->current_filter_task) {
        document_filter_async_cancel(self->current_filter_task);
        self->current_filter_task = NULL;
    }
    if (self->current_filter_result) {
        filter_result_free(self->current_filter_result);
        self->current_filter_result = NULL;
    }
}

static void
cancel_replace(ViteFindReplaceBar *self)
{
    if (!self->current_streaming_replace) return;
    document_replace_streaming_cancel(self->current_streaming_replace);
    self->current_streaming_replace = NULL;
    gtk_button_set_label(GTK_BUTTON(self->replace_all_btn), _("Replace All"));
}

/* Tasks belong to a document, so none may outlive a switch to another one */
static void
watch_document(ViteFindReplaceBar *self, Document *doc)
{
    if (self->doc == doc) return;
    cancel_current_search(self);
    cancel_filter(self);
    cancel_replace(self);
    if (self->doc) {
        document_remove_content_callback(self->doc, on_document_changed, self);
        document_free(self->doc);
    }
    self->doc = doc ? document_ref(doc) : NULL;
    if (self->doc) document_add_content_callback(self->doc, on_document_changed, self);
}

static void
show_status(ViteFindReplaceBar *self, const char *text)
{
    gtk_label_set_text(GTK_LABEL(self->matches_label), text);
    gtk_widget_set_visible(self->matches_label, TRUE);
}

static void vite_find_replace_bar_dispose(GObject *object) {
    ViteFindReplaceBar *self = VITE_FIND_REPLACE_BAR(object);
    if (self->search_timeout_id) {
        g_source_remove(self->search_timeout_id);
        self->search_timeout_id = 0;
    }
    
    if (self->viewport_update_timeout_id) {
        g_source_remove(self->viewport_update_timeout_id);
        self->viewport_update_timeout_id = 0;
    }
    
    if (self->editor) {
        disconnect_viewport_scroll(self);
        watch_document(self, NULL);
        editor_widget_set_search_results(self->editor, NULL);
        g_signal_handlers_disconnect_by_data(self->editor, self);
        g_clear_object(&self->editor);
    }

    g_list_free_full(self->find_history, g_free);
    self->find_history = NULL;
    g_list_free_full(self->replace_history, g_free);
    self->replace_history = NULL;
    
    g_free(self->last_find_text);
    self->last_find_text = NULL;
    g_free(self->last_replace_text);
    self->last_replace_text = NULL;
    
    G_OBJECT_CLASS(vite_find_replace_bar_parent_class)->dispose(object);
}

static const char *get_entry_real_text(GtkEditable *editable, char **cache) {
    if (!editable) return "";
    const char *raw = gtk_editable_get_text(editable);
    if (!raw) return "";
    
    GString *res = g_string_new("");
    const char *p = raw;
    while (*p) {
        if (strncmp(p, "\xE2\x86\xB5", 3) == 0) {
            g_string_append_c(res, '\n');
            p += 3;
        } else {
            g_string_append_c(res, *p);
            p++;
        }
    }
    if (*cache) g_free(*cache);
    *cache = g_string_free(res, FALSE);
    return *cache ? *cache : "";
}

static void set_entry_display_text(GtkEditable *editable, const char *text) {
    if (!editable || !text) return;
    GString *res = g_string_new("");
    const char *p = text;
    while (*p) {
        if (*p == '\n' || *p == '\r') {
            g_string_append(res, "\xE2\x86\xB5");
            if (*p == '\r' && *(p+1) == '\n') p++; /* skip \n of \r\n */
        } else {
            g_string_append_c(res, *p);
        }
        p++;
    }
    gtk_editable_set_text(editable, res->str);
    g_string_free(res, TRUE);
}

static void
update_matches_label(ViteFindReplaceBar *self) {
    if (!self) return;
    
    if (self->filter_mode) {
        /* Filter Mode Label Update */
        if (!self->current_filter_result) {
             /* If task running? */
             if (self->current_filter_task) {
                 gtk_label_set_text(GTK_LABEL(self->matches_label), _("Filtering..."));
                 gtk_widget_set_visible(self->matches_label, TRUE);
             } else {
                 gtk_widget_set_visible(self->matches_label, FALSE);
             }
             return;
        }
        size_t count = self->current_filter_result->count;
        if (count == 0) {
            gtk_label_set_text(GTK_LABEL(self->matches_label), _("No matches"));
        } else {
            int current_idx = editor_widget_get_current_match_index(self->editor);
            char buf[64];
            if (current_idx >= 0) {
                snprintf(buf, sizeof(buf), _("%d of %zu matches"), current_idx + 1, count);
            } else {
                snprintf(buf, sizeof(buf), _("%zu matches"), count);
            }
            gtk_label_set_text(GTK_LABEL(self->matches_label), buf);
        }
        gtk_widget_set_visible(self->matches_label, TRUE);
        return;
    }
    
    /* Find Mode Label Update */
    if (!self->current_search) {
         gtk_widget_set_visible(self->matches_label, FALSE);
         return;
    }
    
    /* Use match count API - doesn't trigger expensive conversion */
    size_t total = document_search_task_get_match_count(self->current_search);
    
    if (total == 0) {
        gtk_label_set_text(GTK_LABEL(self->matches_label), _("No matches"));
    } else {
         int current_idx = editor_widget_get_current_match_index(self->editor);
         char buf[64];
         if (current_idx >= 0) {
             snprintf(buf, sizeof(buf), _("%d of %zu matches"), current_idx + 1, total);
         } else {
             snprintf(buf, sizeof(buf), _("%zu matches"), total);
         }
         gtk_label_set_text(GTK_LABEL(self->matches_label), buf);
    }
    gtk_widget_set_visible(self->matches_label, TRUE);
}

static void 
on_caret_moved(EditorWidget *editor, ViteFindReplaceBar *self) {
    (void)editor;
    if (!self || self->current_streaming_replace) return;
    /* Only update if we have an active search or active filter */
    if (self->current_search || self->filter_mode) {
        update_matches_label(self);
    }
}


static void on_search_update(GArray *matches, gboolean finished, void *user_data) {
    ViteFindReplaceBar *self = VITE_FIND_REPLACE_BAR(user_data);
    (void)matches; /* Ignored - we use viewport extraction instead */
    
    if (!self) return;
    if (!self->current_search) return;
    if (!self->editor) return;
    
    /* Verify document is still valid */
    Document *doc = editor_widget_get_document(self->editor);
    if (!doc) {
        /* Document changed - abort this search callback */
        return;
    }
    
    /* Get total match count (works on compact storage without conversion) */
    size_t match_count = document_search_task_get_match_count(self->current_search);
    
    /* Update Label */
    if (!finished) {
        size_t total = document_search_task_get_total_lines(self->current_search);
        size_t searched = document_search_task_get_lines_searched(self->current_search);
        int percent = total > 0 ? (int)((searched * 100) / total) : 0;
        
        char buf[64];
        snprintf(buf, sizeof(buf), _("Finding... %d%% (%zu)"), percent, match_count);
        gtk_label_set_text(GTK_LABEL(self->matches_label), buf);
        gtk_widget_set_visible(self->matches_label, TRUE);
    } else {
        if (match_count == 0) {
            gtk_label_set_text(GTK_LABEL(self->matches_label), _("No matches"));
        } else {
            int current_idx = editor_widget_get_current_match_index(self->editor);
            char buf[64];
            if (current_idx >= 0) {
                snprintf(buf, sizeof(buf), _("%d of %zu matches"), current_idx + 1, match_count);
            } else {
                snprintf(buf, sizeof(buf), _("%zu matches"), match_count);
            }
            gtk_label_set_text(GTK_LABEL(self->matches_label), buf);
        }
        gtk_widget_set_visible(self->matches_label, TRUE);
    }
    
    /* Get viewport range and extract only visible matches using binary search */
    size_t start_offset, end_offset;
    editor_widget_get_visible_offset_range(self->editor, &start_offset, &end_offset);
    
    /* Expand range for smooth scrolling */
    size_t padding = 10000; /* ~10KB buffer */
    start_offset = (start_offset > padding) ? start_offset - padding : 0;
    end_offset += padding;
    
    GArray *viewport_matches = document_search_task_get_viewport_matches(
        self->current_search, start_offset, end_offset);
    
    editor_widget_set_search_results(self->editor, viewport_matches);
    if (viewport_matches) g_array_unref(viewport_matches);
    
    /* Anchor search to current cursor position so Next/Prev work relative to cursor */
    if (match_count > 0) {
        editor_widget_anchor_search(self->editor, self->just_replaced);
        
        if (!self->initial_jump_done) {
            self->initial_jump_done = TRUE;
            editor_widget_jump_to_current_match(self->editor);
        }
        self->just_replaced = FALSE;
    }
}


static void update_viewport_search(ViteFindReplaceBar *self);

static gboolean on_viewport_scroll_timeout(gpointer user_data) {
    ViteFindReplaceBar *self = VITE_FIND_REPLACE_BAR(user_data);
    self->viewport_update_timeout_id = 0;
    update_viewport_search(self);
    return G_SOURCE_REMOVE;
}

static void on_viewport_scroll(GtkAdjustment *adj, gpointer user_data) {
    ViteFindReplaceBar *self = VITE_FIND_REPLACE_BAR(user_data);
    (void)adj;
    
    if (self->viewport_update_timeout_id) {
        g_source_remove(self->viewport_update_timeout_id);
    }
    /* Debounce 100ms */
    self->viewport_update_timeout_id = g_timeout_add(100, on_viewport_scroll_timeout, self);
}

static void update_viewport_search(ViteFindReplaceBar *self) {
    /* Safety checks - must have valid search and editor */
    if (!self) return;
    if (!self->current_search) return;
    if (!self->editor) return;
    
    /* Check if editor still has a document */
    Document *doc = editor_widget_get_document(self->editor);
    if (!doc) {
        /* Document was closed/changed - cancel search */
        cancel_current_search(self);
        editor_widget_set_search_results(self->editor, NULL);
        return;
    }
    
    /* Get viewport range and extract only visible matches using binary search */
    size_t start_offset, end_offset;
    editor_widget_get_visible_offset_range(self->editor, &start_offset, &end_offset);
    
    /* Expand range for smooth scrolling */
    size_t padding = 50000; /* 50KB buffer for smoother scroll */
    start_offset = (start_offset > padding) ? start_offset - padding : 0;
    end_offset += padding;
    
    GArray *viewport_matches = document_search_task_get_viewport_matches(
        self->current_search, start_offset, end_offset);
    
    g_debug("update_viewport: offset %zu-%zu, got %u matches", 
            start_offset, end_offset, viewport_matches ? viewport_matches->len : 0);
    
    editor_widget_set_search_results(self->editor, viewport_matches);
    if (viewport_matches) g_array_unref(viewport_matches);
}

static gboolean filter_async_step(gpointer user_data) {
    ViteFindReplaceBar *self = VITE_FIND_REPLACE_BAR(user_data);
    
    if (!self->current_filter_task) {
        self->filter_tick_id = 0;
        return G_SOURCE_REMOVE;
    }
    
    /* Run for up to 2ms */
    gboolean finished = document_filter_async_step(self->current_filter_task, 2000);
    
    if (!finished) {
        /* Update Progress */
        size_t processed = document_filter_task_get_processed(self->current_filter_task);
        size_t total = document_filter_task_get_total(self->current_filter_task);
        size_t matches = document_filter_task_get_match_count(self->current_filter_task);
        
        int percent = (total > 0) ? (int)((processed * 100) / total) : 0;
        char buf[64];
        snprintf(buf, sizeof(buf), _("Filtering... %d%% (%zu)"), percent, matches);
        gtk_label_set_text(GTK_LABEL(self->matches_label), buf);
        gtk_widget_set_visible(self->matches_label, TRUE);
    } else {
        /* Get results */
        FilterResult *res = document_filter_async_finish(self->current_filter_task);
        self->current_filter_task = NULL;
        self->filter_tick_id = 0;
        
        self->current_filter_result = res;
        
        /* Update Editor */
        const char *pattern = get_entry_real_text(GTK_EDITABLE(self->find_entry), &self->last_find_text);
        gboolean regex = gtk_check_button_get_active(GTK_CHECK_BUTTON(self->regex_check));
        gboolean case_sensitive = gtk_check_button_get_active(GTK_CHECK_BUTTON(self->case_check));
        
        if (res && res->count > 0) {
            /* Transfer ownership of matches to editor */
            editor_widget_set_filtered_lines(self->editor, 
                                           res->matches, 
                                           pattern, regex, case_sensitive);
            res->matches = NULL; 
        } else {
            editor_widget_set_filtered_lines(self->editor, NULL, NULL, FALSE, FALSE);
        }
        
        update_matches_label(self);
        return G_SOURCE_REMOVE;
    }
    
    return G_SOURCE_CONTINUE;
}

static void perform_search(ViteFindReplaceBar *self);

static gboolean
on_search_timeout(gpointer user_data)
{
    ViteFindReplaceBar *self = VITE_FIND_REPLACE_BAR(user_data);
    self->search_timeout_id = 0;
    perform_search(self);
    return G_SOURCE_REMOVE;
}

/* (Re)start the delay before searching */
static void
schedule_search(ViteFindReplaceBar *self, guint delay_ms)
{
    if (self->search_timeout_id) g_source_remove(self->search_timeout_id);
    self->search_timeout_id = g_timeout_add(delay_ms, on_search_timeout, self);
}

static const char *
search_error_text(gboolean regex)
{
    return regex ? _("Invalid regular expression") : _("Search failed");
}

static void perform_search(ViteFindReplaceBar *self) {
    if (self->search_timeout_id) {
        g_source_remove(self->search_timeout_id);
        self->search_timeout_id = 0;
    }
    
    Document *doc = editor_widget_get_document(self->editor);
    watch_document(self, doc);
    if (!doc || self->current_streaming_replace) return;
    if (document_is_busy(doc)) {
        /* The result would be stale at once: try again when the task is done */
        schedule_search(self, 300);
        return;
    }

    const char *text = get_entry_real_text(GTK_EDITABLE(self->find_entry), &self->last_find_text);
    
    /* --- FILTER MODE BRANCH --- */
    if (self->filter_mode) {
        cancel_filter(self);
        
        if (!text || !*text) {
             editor_widget_set_filtered_lines(self->editor, NULL, NULL, FALSE, FALSE);
             gtk_widget_set_visible(self->matches_label, FALSE);
             return;
        }
        
        gboolean regex = gtk_check_button_get_active(GTK_CHECK_BUTTON(self->regex_check));
        gboolean case_sensitive = gtk_check_button_get_active(GTK_CHECK_BUTTON(self->case_check));
        gboolean whole_word = gtk_check_button_get_active(GTK_CHECK_BUTTON(self->word_check));
        
        self->current_filter_task = document_filter_async_start(doc, text, regex, case_sensitive, whole_word);
        if (self->current_filter_task) {
            self->filter_tick_id = g_idle_add(filter_async_step, self);
            show_status(self, _("Filtering..."));
        } else {
            editor_widget_set_filtered_lines(self->editor, NULL, NULL, FALSE, FALSE);
            show_status(self, search_error_text(regex));
        }
        return;
    }

    /* --- FIND MODE BRANCH --- */
    
    /* Cancel any previous async search */
    cancel_current_search(self);
    
    if (!text || !*text) {
        editor_widget_set_search_results(self->editor, NULL);
        gtk_widget_set_visible(self->matches_label, FALSE);
        
        /* Disconnect scroll handler when not searching */
        disconnect_viewport_scroll(self);
        return;
    }
    
    gboolean regex = gtk_check_button_get_active(GTK_CHECK_BUTTON(self->regex_check));
    gboolean case_sensitive = gtk_check_button_get_active(GTK_CHECK_BUTTON(self->case_check));
    gboolean whole_word = gtk_check_button_get_active(GTK_CHECK_BUTTON(self->word_check));
    
    /* UNIFIED APPROACH: Use async search for ALL files.
     * Stores matches in mmap'd file (disk-backed).
     * Uses binary search for O(log N) viewport lookup.
     * Highlights only visible matches to keep UI memory low. */
    gtk_label_set_text(GTK_LABEL(self->matches_label), _("Finding..."));
    gtk_widget_set_visible(self->matches_label, TRUE);
    
    self->current_search = document_search_async_start(doc, text, regex, case_sensitive, whole_word, on_search_update, self);
    if (!self->current_search) {
        editor_widget_set_search_results(self->editor, NULL);
        show_status(self, search_error_text(regex));
        return;
    }
    
    /* Set active search on editor for global navigation */
    editor_widget_set_active_search(self->editor, self->current_search);
    
    /* Connect scroll handler to update highlights on scroll */
    if (!self->viewport_scroll_handler_id && self->editor) {
        GtkAdjustment *vadj = editor_widget_get_vadjustment(self->editor);
        if (vadj) {
            self->viewport_scroll_handler_id = g_signal_connect(vadj, "value-changed", 
                G_CALLBACK(on_viewport_scroll), self);
        }
    }
}


static void on_search_changed(GtkWidget *widget G_GNUC_UNUSED, gpointer user_data) {
    ViteFindReplaceBar *self = VITE_FIND_REPLACE_BAR(user_data);
    self->initial_jump_done = FALSE;
    self->just_replaced = FALSE;
    schedule_search(self, 200);
}

/* The content changed: refresh the matches or the filter, but not on every keystroke */
static void on_document_changed(Document *doc G_GNUC_UNUSED, void *user_data) {
    ViteFindReplaceBar *self = VITE_FIND_REPLACE_BAR(user_data);
    
    if (self->current_streaming_replace) return;
    if (!*gtk_editable_get_text(GTK_EDITABLE(self->find_entry))) return;
    if (!gtk_widget_get_visible(GTK_WIDGET(self))) return;

    self->initial_jump_done = TRUE; /* leave the caret where the user is typing */
    schedule_search(self, 300);
}

static void on_next_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data) {
    ViteFindReplaceBar *self = VITE_FIND_REPLACE_BAR(user_data);
    editor_widget_next_match(self->editor);
}

static void on_prev_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data) {
    ViteFindReplaceBar *self = VITE_FIND_REPLACE_BAR(user_data);
    editor_widget_prev_match(self->editor);
}

static void on_replace_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data) {
    ViteFindReplaceBar *self = VITE_FIND_REPLACE_BAR(user_data);
    const char *repl = get_entry_real_text(GTK_EDITABLE(self->replace_entry), &self->last_replace_text);
    
    gboolean regex = gtk_check_button_get_active(GTK_CHECK_BUTTON(self->regex_check));
    /* We need the Pattern text! Find entry has it. */
    const char *pattern_text = get_entry_real_text(GTK_EDITABLE(self->find_entry), &self->last_find_text);
    
    if (!pattern_text || !*pattern_text || self->current_streaming_replace) return;

    /* The matches may be out of date right after an edit */
    if (self->search_timeout_id) perform_search(self);
    gboolean replaced = editor_widget_replace_current(self->editor, pattern_text, repl, regex,
        gtk_check_button_get_active(GTK_CHECK_BUTTON(self->case_check)),
        gtk_check_button_get_active(GTK_CHECK_BUTTON(self->word_check)));
    
    /* Add to history */
    add_to_history(&self->find_history, pattern_text);
    add_to_history(&self->replace_history, repl);
    save_history_to_disk(self->find_history, self->replace_history);
    update_history_popovers(self);

    /* Re-trigger search to update offsets */
    self->initial_jump_done = FALSE; /* We want to jump to the next match after replacement */
    self->just_replaced = replaced;
    perform_search(self);
}


static void on_replace_progress(int processed, int total, gboolean finished, void *user_data) {
    ViteFindReplaceBar *self = VITE_FIND_REPLACE_BAR(user_data);
    
    if (!finished) {
        double pct = (total > 0) ? (double)processed / total * 100.0 : 0.0;
        char *msg = g_strdup_printf(_("Replacing... %.0f%%"), pct);
        show_status(self, msg);
        g_free(msg);
        return;
    }

    self->current_streaming_replace = NULL;
    gtk_button_set_label(GTK_BUTTON(self->replace_all_btn), _("Replace All"));

    if (processed < 0) {
        show_status(self, _("Replacing failed, nothing was changed"));
        return;
    }

    if (processed > 0) {
        editor_widget_reset_cursor_to_start(self->editor);
        /* Force syntax highlight refresh */
        editor_widget_refresh_syntax(self->editor);
    }
    
    char *msg = g_strdup_printf(_("Done (%d replaced)"), processed);
    show_status(self, msg);
    g_free(msg);
}

static void on_replace_all_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data) {
    ViteFindReplaceBar *self = VITE_FIND_REPLACE_BAR(user_data);
    
    /* The button says "Stop" while replacing */
    if (self->current_streaming_replace) {
        cancel_replace(self);
        show_status(self, _("Cancelled"));
        return;
    }

    Document *doc = editor_widget_get_document(self->editor);
    if (!doc || document_is_busy(doc)) return;
    watch_document(self, doc);
    
    const char *query = get_entry_real_text(GTK_EDITABLE(self->find_entry), &self->last_find_text);
    const char *repl = get_entry_real_text(GTK_EDITABLE(self->replace_entry), &self->last_replace_text);
    
    /* Early return if query is empty - prevents UI freeze */
    if (!query || !*query) {
        show_status(self, _("Enter search text"));
        return;
    }
    
    gboolean regex = gtk_check_button_get_active(GTK_CHECK_BUTTON(self->regex_check));
    gboolean case_sensitive = gtk_check_button_get_active(GTK_CHECK_BUTTON(self->case_check));
    gboolean whole_word = gtk_check_button_get_active(GTK_CHECK_BUTTON(self->word_check));
    
    /* Clear any search highlights and cancel active search */
    if (self->search_timeout_id) {
        g_source_remove(self->search_timeout_id);
        self->search_timeout_id = 0;
    }
    cancel_current_search(self);
    editor_widget_set_search_results(self->editor, NULL);
    
    /* Always use streaming replace: it scans the document line by line without keeping
     * all matches in memory, so it works for any file size. */
    self->current_streaming_replace = document_replace_streaming_start(
        doc, query, repl, regex, case_sensitive, whole_word, 
        on_replace_progress, self);
        
    /* Add to history */
    add_to_history(&self->find_history, query);
    add_to_history(&self->replace_history, repl);
    save_history_to_disk(self->find_history, self->replace_history);
    update_history_popovers(self);
    
    if (self->current_streaming_replace) {
        show_status(self, _("Replacing..."));
        gtk_button_set_label(GTK_BUTTON(self->replace_all_btn), _("Stop"));
    } else {
        show_status(self, regex ? _("Invalid regular expression, or not enough disk space")
                                : _("Not enough disk space to replace"));
    }
}

static void on_close_clicked(GtkButton *btn G_GNUC_UNUSED, gpointer user_data) {
    ViteFindReplaceBar *self = VITE_FIND_REPLACE_BAR(user_data);
    vite_find_replace_bar_close(self);
}

static gboolean on_key_pressed(GtkEventControllerKey *controller G_GNUC_UNUSED, guint keyval, guint keycode G_GNUC_UNUSED, GdkModifierType state, gpointer user_data) {
    ViteFindReplaceBar *self = VITE_FIND_REPLACE_BAR(user_data);
    if (keyval == GDK_KEY_Escape) {
        vite_find_replace_bar_close(self);
        return TRUE;
    }
    if (keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter) {
        if ((state & GDK_SHIFT_MASK) != 0) {
            /* Shift+Enter inserts the ↵ symbol */
            GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(gtk_widget_get_root(GTK_WIDGET(self))));
            if (GTK_IS_EDITABLE(focus)) {
                int pos = gtk_editable_get_position(GTK_EDITABLE(focus));
                gtk_editable_insert_text(GTK_EDITABLE(focus), "\xE2\x86\xB5", -1, &pos);
                gtk_editable_set_position(GTK_EDITABLE(focus), pos);
            }
            return TRUE; /* Handled */
        }
        
        /* Add to history on plain Enter */
        const char *find_text = get_entry_real_text(GTK_EDITABLE(self->find_entry), &self->last_find_text);
        add_to_history(&self->find_history, find_text);
        save_history_to_disk(self->find_history, self->replace_history);
        update_history_popovers(self);
        
        editor_widget_next_match(self->editor);
        return TRUE; /* Prevent default newline insertion */
    }
    return FALSE;
}

/* An undo or a similar task has begun: stop scanning a document that is changing.
 * The content callback starts the search again afterwards. */
static void
on_editor_undo_redo_progress(EditorWidget *editor, double progress, gboolean active, gpointer user_data)
{
    ViteFindReplaceBar *self = VITE_FIND_REPLACE_BAR(user_data);
    if (!active || progress != 0.0) return;

    cancel_current_search(self);
    editor_widget_set_search_results(editor, NULL);
    if (self->current_filter_task) cancel_filter(self);
}


static void on_insert_text(GtkEditable *editable, const gchar *text, gint length, gint *position, gpointer data G_GNUC_UNUSED) {
    if (!text || length == 0) return;
    
    gboolean has_newline = FALSE;
    for (int i = 0; i < length && text[i] != '\0'; i++) {
        if (text[i] == '\n' || text[i] == '\r') {
            has_newline = TRUE;
            break;
        }
    }
    
    if (has_newline) {
        g_signal_handlers_block_by_func(editable, G_CALLBACK(on_insert_text), data);
        GString *res = g_string_new("");
        for (int i = 0; i < length && text[i] != '\0'; i++) {
            if (text[i] == '\n' || text[i] == '\r') {
                g_string_append(res, "\xE2\x86\xB5");
                if (text[i] == '\r' && text[i+1] == '\n') i++;
            } else {
                g_string_append_c(res, text[i]);
            }
        }
        gtk_editable_insert_text(editable, res->str, res->len, position);
        g_string_free(res, TRUE);
        g_signal_handlers_unblock_by_func(editable, G_CALLBACK(on_insert_text), data);
        g_signal_stop_emission_by_name(editable, "insert-text");
    }
}

static void vite_find_replace_bar_class_init(ViteFindReplaceBarClass *klass) {
    GObjectClass *object_class = G_OBJECT_CLASS(klass);
    GtkWidgetClass *widget_class = GTK_WIDGET_CLASS(klass);
    
    object_class->dispose = vite_find_replace_bar_dispose;
    
    signals[SIGNAL_PROGRESS_CHANGED] = g_signal_new("progress-changed",
        G_TYPE_FROM_CLASS(klass),
        G_SIGNAL_RUN_LAST,
        0, NULL, NULL, NULL,
        G_TYPE_NONE, 2, G_TYPE_DOUBLE, G_TYPE_BOOLEAN);
    
    gtk_widget_class_set_css_name(widget_class, "findbar");
}

static void vite_find_replace_bar_init(ViteFindReplaceBar *self G_GNUC_UNUSED) {
    /* Constructed in new */
}

GtkWidget *vite_find_replace_bar_new(EditorWidget *editor) {
    ViteFindReplaceBar *self = g_object_new(VITE_TYPE_FIND_REPLACE_BAR, NULL);
    self->editor = g_object_ref(editor);
    
    /* Load persisted history */
    load_history_from_disk(&self->find_history, &self->replace_history);
    
    g_signal_connect(editor, "caret-moved", G_CALLBACK(on_caret_moved), self);

    
    gtk_widget_add_css_class(GTK_WIDGET(self), "find-bar");
    gtk_orientable_set_orientation(GTK_ORIENTABLE(self), GTK_ORIENTATION_VERTICAL);
    gtk_box_set_spacing(GTK_BOX(self), 0);
    
    /* Row 1: Find + Nav + Toggle + Options + Close */
    GtkWidget *row1 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_append(GTK_BOX(self), row1);
    
    /* Composite Find Entry Box */
    /* Find Entry Overlay */
    GtkWidget *overlay = gtk_overlay_new();
    gtk_widget_set_hexpand(overlay, TRUE);
    gtk_box_append(GTK_BOX(row1), overlay);

    /* Search Entry */
    self->find_entry = gtk_search_entry_new();
    gtk_widget_set_size_request(self->find_entry, 10, -1);
    gtk_widget_set_hexpand(self->find_entry, TRUE);
    gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(self->find_entry), _("Find"));
    gtk_widget_set_tooltip_text(self->find_entry, _("Find (Shift+Enter for newline)"));
    
    g_signal_connect(self->find_entry, "search-changed", G_CALLBACK(on_search_changed), self);
    g_signal_connect(self->find_entry, "insert-text", G_CALLBACK(on_insert_text), self);
    
    GtkEventController *key_ctrl = gtk_event_controller_key_new();
    g_signal_connect(key_ctrl, "key-pressed", G_CALLBACK(on_key_pressed), self);
    gtk_widget_add_controller(self->find_entry, key_ctrl);
    gtk_overlay_set_child(GTK_OVERLAY(overlay), self->find_entry);

    /* Matches Label (Overlay) */
    self->matches_label = gtk_label_new("");
    gtk_widget_add_css_class(self->matches_label, "dim-label");
    gtk_widget_add_css_class(self->matches_label, "caption"); /* small font */
    gtk_widget_set_halign(self->matches_label, GTK_ALIGN_END);
    gtk_widget_set_valign(self->matches_label, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_end(self->matches_label, 30); /* Avoid clear icon overlap */
    gtk_widget_set_can_target(self->matches_label, FALSE); /* Click-through */
    gtk_widget_set_visible(self->matches_label, FALSE);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), self->matches_label);

    /* Navigation (Up/Down) */
    GtkWidget *row1_controls = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_append(GTK_BOX(row1), row1_controls);

    GtkWidget *nav_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(nav_box, "linked");
    GtkWidget *prev_btn = gtk_button_new_from_icon_name("go-up-symbolic");
    gtk_widget_set_tooltip_text(prev_btn, _("Previous Match"));
    g_signal_connect(prev_btn, "clicked", G_CALLBACK(on_prev_clicked), self);
    gtk_box_append(GTK_BOX(nav_box), prev_btn);
    GtkWidget *next_btn = gtk_button_new_from_icon_name("go-down-symbolic");
    gtk_widget_set_tooltip_text(next_btn, _("Next Match"));
    g_signal_connect(next_btn, "clicked", G_CALLBACK(on_next_clicked), self);
    gtk_box_append(GTK_BOX(nav_box), next_btn);
    gtk_widget_set_valign(nav_box, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(row1_controls), nav_box);

    /* Toggle Replace Button (After Nav) */
    GtkWidget *toggle_repl_btn = gtk_button_new_from_icon_name("edit-find-replace-symbolic");
    gtk_widget_set_tooltip_text(toggle_repl_btn, _("Toggle Replace"));
    gtk_widget_add_css_class(toggle_repl_btn, "flat");
    gtk_widget_set_valign(toggle_repl_btn, GTK_ALIGN_CENTER);
    g_signal_connect_swapped(toggle_repl_btn, "clicked", G_CALLBACK(vite_find_replace_bar_toggle_replace), self);
    gtk_box_append(GTK_BOX(row1_controls), toggle_repl_btn);
    self->toggle_repl_btn = toggle_repl_btn;

    /* History Button for Find */
    self->find_history_btn = gtk_menu_button_new();
    gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(self->find_history_btn), "view-list-symbolic");
    gtk_widget_add_css_class(self->find_history_btn, "flat");
    gtk_widget_set_valign(self->find_history_btn, GTK_ALIGN_CENTER);
    GtkWidget *find_popover = gtk_popover_new();
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(self->find_history_btn), find_popover);
    gtk_box_append(GTK_BOX(row1_controls), self->find_history_btn);

    /* Options Menu */
    GtkWidget *options_btn = gtk_menu_button_new();
    gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(options_btn), "system-run-symbolic");
    gtk_widget_add_css_class(options_btn, "flat");
    gtk_widget_set_valign(options_btn, GTK_ALIGN_CENTER);
    
    GtkWidget *popover = gtk_popover_new();
    GtkWidget *pop_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_margin_top(pop_box, 12);
    gtk_widget_set_margin_bottom(pop_box, 12);
    gtk_widget_set_margin_start(pop_box, 12);
    gtk_widget_set_margin_end(pop_box, 12);
    
    self->regex_check = gtk_check_button_new_with_label(_("Regular expression"));
    g_signal_connect(self->regex_check, "toggled", G_CALLBACK(on_search_changed), self);
    gtk_box_append(GTK_BOX(pop_box), self->regex_check);
    
    self->case_check = gtk_check_button_new_with_label(_("Case sensitive"));
    g_signal_connect(self->case_check, "toggled", G_CALLBACK(on_search_changed), self);
    gtk_box_append(GTK_BOX(pop_box), self->case_check);

    self->word_check = gtk_check_button_new_with_label(_("Match whole word only"));
    g_signal_connect(self->word_check, "toggled", G_CALLBACK(on_search_changed), self);
    gtk_box_append(GTK_BOX(pop_box), self->word_check);
    
    gtk_popover_set_child(GTK_POPOVER(popover), pop_box);
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(options_btn), popover);
    gtk_box_append(GTK_BOX(row1_controls), options_btn);
    
    /* Matches Label (Removed from here, moved to find_wrapper) */
    /* self->matches_label handled above */

    /* Close Button */
    GtkWidget *spacer1 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(spacer1, TRUE);
    gtk_box_append(GTK_BOX(row1_controls), spacer1);

    GtkWidget *close_btn = gtk_button_new_from_icon_name("window-close-symbolic");
    gtk_widget_add_css_class(close_btn, "flat");
    gtk_widget_set_valign(close_btn, GTK_ALIGN_CENTER);
    g_signal_connect(close_btn, "clicked", G_CALLBACK(on_close_clicked), self);
    gtk_box_append(GTK_BOX(row1_controls), close_btn);
    
    /* Row 2: Replace */
    self->replace_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_margin_top(self->replace_box, 6);
    gtk_widget_set_visible(self->replace_box, FALSE);
    gtk_box_append(GTK_BOX(self), self->replace_box);
    
    /* Replace Entry */
    self->replace_entry = gtk_entry_new();
    gtk_widget_set_size_request(self->replace_entry, 10, -1);
    gtk_widget_set_hexpand(self->replace_entry, TRUE);
    gtk_entry_set_placeholder_text(GTK_ENTRY(self->replace_entry), _("Replace"));
    gtk_entry_set_icon_from_icon_name(GTK_ENTRY(self->replace_entry), GTK_ENTRY_ICON_PRIMARY, "edit-find-replace-symbolic");
    gtk_widget_set_tooltip_text(self->replace_entry, _("Replace (Shift+Enter for newline)"));
    g_signal_connect(self->replace_entry, "insert-text", G_CALLBACK(on_insert_text), self);
    
    GtkEventController *repl_key_ctrl = gtk_event_controller_key_new();
    g_signal_connect(repl_key_ctrl, "key-pressed", G_CALLBACK(on_key_pressed), self);
    gtk_widget_add_controller(self->replace_entry, repl_key_ctrl);
    
    gtk_box_append(GTK_BOX(self->replace_box), self->replace_entry);
    
    GtkWidget *row2_controls = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_append(GTK_BOX(self->replace_box), row2_controls);
    
    /* Replace Status Label */
    self->replace_status_label = gtk_label_new("");
    gtk_widget_add_css_class(self->replace_status_label, "dim-label");
    gtk_widget_add_css_class(self->replace_status_label, "caption");
    gtk_widget_set_margin_end(self->replace_status_label, 6);
    gtk_widget_set_visible(self->replace_status_label, FALSE);
    gtk_box_append(GTK_BOX(row2_controls), self->replace_status_label);
    
    GtkWidget *do_repl_btn = gtk_button_new_with_label(_("Replace"));
    g_signal_connect(do_repl_btn, "clicked", G_CALLBACK(on_replace_clicked), self);
    gtk_widget_set_valign(do_repl_btn, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(row2_controls), do_repl_btn);
    
    self->replace_all_btn = gtk_button_new_with_label(_("Replace All"));
    g_signal_connect(self->replace_all_btn, "clicked", G_CALLBACK(on_replace_all_clicked), self);
    gtk_widget_set_valign(self->replace_all_btn, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(row2_controls), self->replace_all_btn);
    
    /* History Button for Replace */
    GtkWidget *spacer2 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(spacer2, TRUE);
    gtk_box_append(GTK_BOX(row2_controls), spacer2);

    self->replace_history_btn = gtk_menu_button_new();
    gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(self->replace_history_btn), "view-list-symbolic");
    gtk_widget_add_css_class(self->replace_history_btn, "flat");
    gtk_widget_set_valign(self->replace_history_btn, GTK_ALIGN_CENTER);
    GtkWidget *replace_popover = gtk_popover_new();
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(self->replace_history_btn), replace_popover);
    gtk_box_append(GTK_BOX(row2_controls), self->replace_history_btn);
    
    gtk_widget_set_hexpand(row1_controls, FALSE);
    gtk_widget_set_hexpand_set(row1_controls, TRUE);
    gtk_widget_set_hexpand(row2_controls, FALSE);
    gtk_widget_set_hexpand_set(row2_controls, TRUE);

    GtkSizeGroup *sg = gtk_size_group_new(GTK_SIZE_GROUP_HORIZONTAL);
    gtk_size_group_add_widget(sg, row1_controls);
    gtk_size_group_add_widget(sg, row2_controls);
    g_object_unref(sg);

    GtkSizeGroup *btn_sg = gtk_size_group_new(GTK_SIZE_GROUP_BOTH);
    gtk_size_group_add_widget(btn_sg, prev_btn);
    gtk_size_group_add_widget(btn_sg, next_btn);
    gtk_size_group_add_widget(btn_sg, toggle_repl_btn);
    gtk_size_group_add_widget(btn_sg, self->find_history_btn);
    gtk_size_group_add_widget(btn_sg, options_btn);
    gtk_size_group_add_widget(btn_sg, close_btn);
    gtk_size_group_add_widget(btn_sg, self->replace_history_btn);
    g_object_unref(btn_sg);
    
    /* Listen for document changes */
    watch_document(self, editor_widget_get_document(editor));
    
    /* Listen for undo/redo on the editor to cancel search if needed */
    g_signal_connect(editor, "undo-redo-progress", G_CALLBACK(on_editor_undo_redo_progress), self);
    
    /* Populate history popovers with initially loaded history */
    update_history_popovers(self);
    
    return GTK_WIDGET(self);
}

void vite_find_replace_bar_toggle_replace(ViteFindReplaceBar *bar) {
    gboolean vis = gtk_widget_get_visible(bar->replace_box);
    gtk_widget_set_visible(bar->replace_entry, !vis);
    gtk_widget_set_visible(bar->replace_box, !vis);
    if (!vis) gtk_widget_grab_focus(bar->replace_entry);
    else gtk_widget_grab_focus(bar->find_entry);
}

static void set_filter_mode(ViteFindReplaceBar *bar, gboolean enabled) {
    if (bar->filter_mode == enabled) return;
    
    bar->filter_mode = enabled;
    
    /* Clean up previous state */
    /* If switching FROM Filter Mode -> Clear Filter results */
    if (!enabled) {
         cancel_filter(bar);
         /* Clear Editor Filter State */
         editor_widget_set_filtered_lines(bar->editor, NULL, NULL, FALSE, FALSE);
         
         /* Restore UI for Find */
         gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(bar->find_entry), _("Find"));
         gtk_widget_set_visible(bar->toggle_repl_btn, TRUE);
         
    } else {
        /* Switching TO Filter Mode */
        /* Clear Find State */
        cancel_current_search(bar);
        editor_widget_clear_search(bar->editor);
        gtk_widget_set_visible(bar->replace_box, FALSE);
        
        /* Update UI for Filter */
        gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(bar->find_entry), _("Filter lines (Ctrl+Shift+F)"));
        gtk_widget_set_visible(bar->toggle_repl_btn, FALSE);
    }
    
    /* Re-evaluate with empty/current text */
    /* Clear label */
    gtk_widget_set_visible(bar->matches_label, FALSE);
    
    /* Trigger search/filter if text exists */
    const char *text = gtk_editable_get_text(GTK_EDITABLE(bar->find_entry));
    if (text && *text) {
        perform_search(bar);
    }
}

void vite_find_replace_bar_show(ViteFindReplaceBar *bar) {
    set_filter_mode(bar, FALSE);
    gtk_widget_set_visible(GTK_WIDGET(bar), TRUE);
    gtk_widget_set_visible(bar->replace_entry, FALSE);
    gtk_widget_set_visible(bar->replace_box, FALSE);
    gtk_widget_grab_focus(bar->find_entry);
    gtk_editable_select_region(GTK_EDITABLE(bar->find_entry), 0, -1);
}



void vite_find_replace_bar_show_filter(ViteFindReplaceBar *bar) {
    set_filter_mode(bar, TRUE);
    gtk_widget_set_visible(GTK_WIDGET(bar), TRUE);
    gtk_widget_grab_focus(bar->find_entry);
    gtk_editable_select_region(GTK_EDITABLE(bar->find_entry), 0, -1);
}

void vite_find_replace_bar_close(ViteFindReplaceBar *bar) {
    gtk_widget_set_visible(GTK_WIDGET(bar), FALSE);
    gtk_editable_set_text(GTK_EDITABLE(bar->find_entry), "");
    
    /* Cancel any pending debounced searches */
    if (bar->search_timeout_id) {
        g_source_remove(bar->search_timeout_id);
        bar->search_timeout_id = 0;
    }
    
    if (bar->viewport_update_timeout_id) {
        g_source_remove(bar->viewport_update_timeout_id);
        bar->viewport_update_timeout_id = 0;
    }
    
    cancel_replace(bar);
    
    if (bar->filter_mode) {
         /* Clear filter results */
         editor_widget_set_filtered_lines(bar->editor, NULL, NULL, FALSE, FALSE);
         cancel_filter(bar);
         editor_widget_scroll_to_cursor(bar->editor);
    } else {
         cancel_current_search(bar);
         disconnect_viewport_scroll(bar);
    }
    
    /* Hide replace status label and reset any replace buttons */
    gtk_widget_set_visible(bar->replace_status_label, FALSE);
    
    /* Always clear any search state to avoid stale/dangling pointers */
    editor_widget_clear_search(bar->editor);
    
    gtk_widget_grab_focus(GTK_WIDGET(bar->editor));
}

void vite_find_replace_bar_set_search_text(ViteFindReplaceBar *bar, const char *text) {
    if (!bar || !text) return;
    set_entry_display_text(GTK_EDITABLE(bar->find_entry), text);
}

void vite_find_replace_bar_show_replace(ViteFindReplaceBar *bar, gboolean has_search_text) {
    if (!bar) return;
    set_filter_mode(bar, FALSE);
    gtk_widget_set_visible(GTK_WIDGET(bar), TRUE);
    gtk_widget_set_visible(bar->replace_entry, TRUE);
    gtk_widget_set_visible(bar->replace_box, TRUE);
    
    /* Focus replace entry only if there's search text, otherwise focus find entry */
    if (has_search_text) {
        gtk_widget_grab_focus(bar->replace_entry);
        gtk_editable_select_region(GTK_EDITABLE(bar->replace_entry), 0, -1);
    } else {
        gtk_widget_grab_focus(bar->find_entry);
        gtk_editable_select_region(GTK_EDITABLE(bar->find_entry), 0, -1);
    }
}
