#include "editor-print.h"
#include "editor-internal.h"
#include "theme-manager.h"
#include <glib/gi18n.h>
#include <math.h>

/* Longer lines are cut off, a single line could fill thousands of pages */
#define MAX_PRINT_LINE_BYTES (64 * 1024)

/* Where a page starts: a line of the document, and a row of it if it is wrapped */
typedef struct {
    size_t line;
    int row;
} PageStart;

typedef struct {
    EditorWidget *editor;
    PangoFontDescription *font_desc;

    double char_width;
    double line_height;
    int rows_per_page;

    size_t total_lines;
    double number_width; /* 0 without line numbers */
    double content_w;
    double content_h;
    double header_height;
    double footer_height;

    GArray *pages; /* PageStart */
    size_t next_line; /* pagination state */
    int rows_used;
} PrintData;

static void
print_data_free(PrintData *data)
{
    g_array_unref(data->pages);
    pango_font_description_free(data->font_desc);
    g_object_unref(data->editor);
    g_free(data);
}

static PangoLayout *
create_text_layout(PrintData *data, GtkPrintContext *context)
{
    PangoLayout *layout = gtk_print_context_create_pango_layout(context);
    pango_layout_set_font_description(layout, data->font_desc);
    pango_layout_set_width(layout, (int)(MAX(data->content_w - data->number_width, data->char_width) * PANGO_SCALE));
    pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);

    PangoTabArray *tabs = pango_tab_array_new(1, FALSE);
    pango_tab_array_set_tab(tabs, 0, PANGO_TAB_LEFT, (int)(data->editor->tab_width * data->char_width * PANGO_SCALE));
    pango_layout_set_tabs(layout, tabs);
    pango_tab_array_free(tabs);
    return layout;
}

/* The text of a line as valid UTF-8 without line ending */
static char *
get_print_line(PrintData *data, size_t line)
{
    size_t len = 0;
    char *text = document_get_line_truncated(data->editor->doc, line, &len, MAX_PRINT_LINE_BYTES, NULL);
    if (!text) return g_strdup("");

    while (len > 0 && (text[len - 1] == '\r' || text[len - 1] == '\n')) len--;
    char *valid = g_utf8_make_valid(text, len);
    g_free(text);
    return valid;
}

static int
count_rows(PrintData *data, PangoLayout *layout, size_t line)
{
    char *text = get_print_line(data, line);
    size_t len = strlen(text);
    int rows = 1;

    /* Only measure lines that may not fit */
    gboolean simple = len * data->char_width <= data->content_w - data->number_width - data->char_width;
    for (size_t i = 0; i < len && simple; i++) {
        simple = (unsigned char)text[i] < 0x80 && text[i] != '\t';
    }
    if (!simple) {
        pango_layout_set_text(layout, text, -1);
        rows = pango_layout_get_line_count(layout);
    }
    g_free(text);
    return rows;
}

static void
begin_print(GtkPrintOperation *operation G_GNUC_UNUSED, GtkPrintContext *context, gpointer user_data)
{
    PrintData *data = user_data;
    EditorWidget *self = data->editor;

    data->total_lines = document_get_line_count(self->doc);
    data->content_w = gtk_print_context_get_width(context);
    data->content_h = gtk_print_context_get_height(context);

    PangoLayout *layout = gtk_print_context_create_pango_layout(context);
    pango_layout_set_font_description(layout, data->font_desc);
    pango_layout_set_text(layout, "M", 1);
    PangoRectangle logical;
    pango_layout_get_extents(layout, NULL, &logical);
    data->line_height = (double)logical.height / PANGO_SCALE;
    data->char_width = (double)logical.width / PANGO_SCALE;
    g_object_unref(layout);

    data->header_height = data->line_height * 2.0;
    data->footer_height = data->line_height * 2.0;
    double available_h = data->content_h - data->header_height - data->footer_height;
    data->rows_per_page = MAX((int)(available_h / data->line_height), 1);

    if (editor_widget_get_show_line_numbers(self)) {
        int digits = 1;
        for (size_t n = data->total_lines; n >= 10; n /= 10) digits++;
        data->number_width = (digits + 1) * data->char_width;
    }

    PageStart first = { 0, 0 };
    g_array_append_val(data->pages, first);
}

/* Find the page breaks, a part of the document at a time */
static gboolean
paginate(GtkPrintOperation *operation, GtkPrintContext *context, gpointer user_data)
{
    PrintData *data = user_data;
    PangoLayout *layout = create_text_layout(data, context);
    gint64 end = g_get_monotonic_time() + 20 * 1000;

    while (data->next_line < data->total_lines) {
        int rows = count_rows(data, layout, data->next_line);
        for (int row = 0; row < rows; row++) {
            if (data->rows_used == data->rows_per_page) {
                PageStart start = { data->next_line, row };
                g_array_append_val(data->pages, start);
                data->rows_used = 0;
            }
            data->rows_used++;
        }
        data->next_line++;
        if (data->next_line % 64 == 0 && g_get_monotonic_time() > end) break;
    }
    g_object_unref(layout);

    if (data->next_line < data->total_lines) return FALSE;
    gtk_print_operation_set_n_pages(operation, (int)data->pages->len);
    return TRUE;
}

static void
draw_page(GtkPrintOperation *operation G_GNUC_UNUSED, GtkPrintContext *context, gint page_nr, gpointer user_data)
{
    PrintData *data = user_data;
    EditorWidget *self = data->editor;
    cairo_t *cr = gtk_print_context_get_cairo_context(context);
    double width = data->content_w;

    /* 1. Header: file name */
    const char *path = document_get_file_path(self->doc);
    char *filename = path ? g_filename_display_basename(path) : g_strdup(_("Untitled"));
    char *header = g_strdup_printf(_("File: %s"), filename);

    PangoLayout *layout = gtk_print_context_create_pango_layout(context);
    pango_layout_set_font_description(layout, data->font_desc);
    pango_layout_set_text(layout, header, -1);
    pango_layout_set_width(layout, (int)(width * PANGO_SCALE));
    pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_MIDDLE);
    g_free(header);
    g_free(filename);

    cairo_set_source_rgb(cr, 0, 0, 0);
    cairo_move_to(cr, 0, 0);
    pango_cairo_show_layout(cr, layout);
    cairo_move_to(cr, 0, data->line_height * 1.2);
    cairo_line_to(cr, width, data->line_height * 1.2);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    /* 2. Footer: page number */
    char *footer = g_strdup_printf(_("Page %d of %d"), page_nr + 1, (int)data->pages->len);
    pango_layout_set_text(layout, footer, -1);
    pango_layout_set_alignment(layout, PANGO_ALIGN_RIGHT);
    g_free(footer);

    double footer_y = data->content_h - data->line_height;
    cairo_move_to(cr, 0, footer_y);
    pango_cairo_show_layout(cr, layout);
    cairo_move_to(cr, 0, footer_y - data->line_height * 0.2);
    cairo_line_to(cr, width, footer_y - data->line_height * 0.2);
    cairo_stroke(cr);
    g_object_unref(layout);

    /* 3. Content */
    if ((guint)page_nr >= data->pages->len) return;
    PageStart start = g_array_index(data->pages, PageStart, page_nr);

    PangoLayout *number_layout = gtk_print_context_create_pango_layout(context);
    pango_layout_set_font_description(number_layout, data->font_desc);
    layout = create_text_layout(data, context);

    /* Paper is white: the colors of dark themes would be hardly readable. They are only
       replaced while this page is drawn, the window may be redrawn before the next one. */
    const ViteTheme *theme = theme_manager_get_current();
    gboolean replace_colors = theme && theme->is_dark;
    if (replace_colors) {
        theme_manager_set_print_colors(TRUE);
        if (self->syntax_ctx) syntax_context_invalidate_cache(self->syntax_ctx);
    }

    int rows_drawn = 0;
    for (size_t i = start.line; i < data->total_lines && rows_drawn < data->rows_per_page; i++) {
        int skip = (i == start.line) ? start.row : 0;

        if (data->number_width > 0 && skip == 0) {
            char number[32];
            int w;
            snprintf(number, sizeof(number), "%zu", i + 1);
            pango_layout_set_text(number_layout, number, -1);
            pango_layout_get_pixel_size(number_layout, &w, NULL);
            cairo_set_source_rgb(cr, 0.5, 0.5, 0.5);
            cairo_move_to(cr, data->number_width - w - data->char_width / 2, data->header_height + rows_drawn * data->line_height);
            pango_cairo_show_layout(cr, number_layout);
        }

        char *text = get_print_line(data, i);
        pango_layout_set_text(layout, text, -1);
        PangoAttrList *attrs = NULL;
        if (self->syntax_ctx) {
            editor_widget_ensure_syntax_state_up_to(self, i);
            attrs = syntax_highlight_line(self->syntax_ctx, i, document_get_offset_of_line(self->doc, i), text);
        }
        pango_layout_set_attributes(layout, attrs);
        if (attrs) pango_attr_list_unref(attrs);
        g_free(text);

        cairo_set_source_rgb(cr, 0, 0, 0);
        PangoLayoutIter *iter = pango_layout_get_iter(layout);
        int row = 0;
        do {
            if (row++ < skip) continue;
            if (rows_drawn == data->rows_per_page) break;

            PangoRectangle logical;
            pango_layout_iter_get_line_extents(iter, NULL, &logical);
            double ascent = (double)(pango_layout_iter_get_baseline(iter) - logical.y) / PANGO_SCALE;
            cairo_move_to(cr, data->number_width + (double)logical.x / PANGO_SCALE,
                          data->header_height + rows_drawn * data->line_height + ascent);
            pango_cairo_show_layout_line(cr, pango_layout_iter_get_line_readonly(iter));
            rows_drawn++;
        } while (pango_layout_iter_next_line(iter));
        pango_layout_iter_free(iter);
    }

    if (replace_colors) {
        theme_manager_set_print_colors(FALSE);
        if (self->syntax_ctx) syntax_context_invalidate_cache(self->syntax_ctx);
    }

    g_object_unref(layout);
    g_object_unref(number_layout);
}

/* Returns FALSE if printing failed */
gboolean
editor_print_run(EditorWidget *self, GtkPrintOperation *op, GtkPrintOperationAction action, GError **error)
{
    PrintData *data = g_new0(PrintData, 1);
    data->editor = g_object_ref(self);
    data->font_desc = pango_font_description_copy(self->font_desc);
    data->pages = g_array_new(FALSE, FALSE, sizeof(PageStart));

    gtk_print_operation_set_job_name(op, _("ViTE Document"));
    g_signal_connect(op, "begin-print", G_CALLBACK(begin_print), data);
    g_signal_connect(op, "paginate", G_CALLBACK(paginate), data);
    g_signal_connect(op, "draw-page", G_CALLBACK(draw_page), data);

    /* Not asynchronous: everything is drawn when this returns. The document must not
       change meanwhile, the page breaks depend on it. */
    Document *doc = document_begin_task(self->doc);
    GtkRoot *root = gtk_widget_get_root(GTK_WIDGET(self));
    GtkPrintOperationResult result =
        gtk_print_operation_run(op, action, root ? GTK_WINDOW(root) : NULL, error);
    document_end_task(doc);

    g_signal_handlers_disconnect_by_data(op, data);
    print_data_free(data);
    return result != GTK_PRINT_OPERATION_RESULT_ERROR;
}

void
editor_print_start(EditorWidget *self)
{
    if (!self->doc || document_is_busy(self->doc)) return;

    GError *error = NULL;
    GtkPrintOperation *op = gtk_print_operation_new();
    if (!editor_print_run(self, op, GTK_PRINT_OPERATION_ACTION_PRINT_DIALOG, &error)) {
        editor_widget_show_error(self, _("Printing Failed"), error ? error->message : "");
        g_clear_error(&error);
    }
    g_object_unref(op);
}
