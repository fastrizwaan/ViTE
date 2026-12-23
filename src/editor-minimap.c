#include "editor-minimap.h"
#include "editor-internal.h"
#include "theme-manager.h"
#include <gtk/gtk.h>
#include <string.h>

#define MINIMAP_CHAR_W 2.0
#define MINIMAP_MIN_LENS_H 5.0
#define MINIMAP_MAX_HIGHLIGHT_LEN 4096 /* the highlighter skips longer lines */

void
editor_minimap_get_geometry(EditorWidget *self, double height, MinimapGeometry *geo)
{
    int block_h = self->minimap_block_height < 1 ? 2 : self->minimap_block_height;
    size_t total_lines = MAX(get_visual_line_count(self), (size_t)1);

    memset(geo, 0, sizeof(*geo));
    geo->row_h = block_h + 1; /* 1px between rows */

    /* With exact offsets, a wrapped line takes as many rows here as in the editor */
    geo->wrapped = self->wrap_lines && self->line_height > 0 &&
                   self->line_y_offsets && self->line_y_offsets->len == total_lines + 1;
    double rows = (double)total_lines;
    if (geo->wrapped)
        rows = g_array_index(self->line_y_offsets, double, total_lines) / self->line_height;
    geo->content_h = rows * geo->row_h;

    double upper = 0, page = 0, value = 0;
    if (self->vadjustment) {
        upper = gtk_adjustment_get_upper(self->vadjustment);
        page = gtk_adjustment_get_page_size(self->vadjustment);
        value = gtk_adjustment_get_value(self->vadjustment);
    }
    geo->max_scroll = MAX(upper - page, 0.0);

    double track = MIN(geo->content_h, height);
    if (geo->max_scroll <= 0) {
        geo->lens_h = track; /* everything is in view */
        return;
    }

    geo->lens_h = MAX(geo->content_h * page / upper, MINIMAP_MIN_LENS_H);
    if (geo->lens_h > track) geo->lens_h = track;

    double ratio = CLAMP(value / geo->max_scroll, 0.0, 1.0);
    double travel = track - geo->lens_h;
    geo->lens_y = ratio * travel;
    geo->scroll_y = ratio * MAX(geo->content_h - height, 0.0);
    if (travel > 0) geo->drag_ratio = geo->max_scroll / travel;
}

double
editor_minimap_scroll_for_y(EditorWidget *self, const MinimapGeometry *geo, double y)
{
    if (!self->vadjustment || geo->content_h <= 0) return 0;
    double upper = gtk_adjustment_get_upper(self->vadjustment);
    double page = gtk_adjustment_get_page_size(self->vadjustment);
    double target = (y + geo->scroll_y) / geo->content_h * upper - page / 2.0;
    return CLAMP(target, 0.0, geo->max_scroll);
}

/* Same width estimate as calculate_total_content_height() */
static int
minimap_chars_per_row(EditorWidget *self, double map_w)
{
    double wrap_w = get_stable_width(self) - (get_effective_gutter_width(self) + self->padding_left)
                    - self->active_right_padding - map_w;
    if (wrap_w < 50.0) wrap_w = 50.0;
    double cw = self->cached_char_width > 1.0 ? self->cached_char_width : 8.0;
    return MAX((int)(wrap_w / cw), 1);
}

static int
minimap_char_cols(EditorWidget *self, char ch)
{
    if (((unsigned char)ch & 0xC0) == 0x80) return 0; /* inside a UTF-8 character */
    return ch == '\t' ? self->tab_width : 1;
}

/* End of the row that starts at 'start', breaking at a space like the editor does */
static size_t
minimap_row_end(EditorWidget *self, const char *text, size_t len, size_t start, int cols)
{
    int col = 0;
    size_t break_at = 0;
    for (size_t i = start; i < len; i++) {
        gboolean space = text[i] == ' ' || text[i] == '\t';
        col += minimap_char_cols(self, text[i]);
        if (col > cols && !space && i > start && ((unsigned char)text[i] & 0xC0) != 0x80)
            return break_at > start ? break_at : i;
        if (space) break_at = i + 1;
    }
    return len;
}

/* Draw text[start, end) as one row of blocks. 'iter' only moves forward. */
static void
minimap_draw_row(EditorWidget *self, GtkSnapshot *snapshot, const char *text, size_t start, size_t end,
                 PangoAttrIterator *iter, double y, double w, double block_h)
{
    double x = MINIMAP_CHAR_W;
    int range_end = -1;
    GdkRGBA fg = self->color_text;
    fg.alpha = 0.6;

    for (size_t i = start; i < end && x < w; i++) {
        double char_w = minimap_char_cols(self, text[i]) * MINIMAP_CHAR_W;
        if (char_w > 0 && text[i] != ' ' && text[i] != '\t') {
            if (iter && (int)i >= range_end) {
                int range_start;
                pango_attr_iterator_range(iter, &range_start, &range_end);
                while ((int)i >= range_end && pango_attr_iterator_next(iter))
                    pango_attr_iterator_range(iter, &range_start, &range_end);

                PangoAttribute *attr = pango_attr_iterator_get(iter, PANGO_ATTR_FOREGROUND);
                fg = self->color_text;
                if (attr) {
                    PangoColor *pc = &((PangoAttrColor *)attr)->color;
                    fg.red = pc->red / 65535.f;
                    fg.green = pc->green / 65535.f;
                    fg.blue = pc->blue / 65535.f;
                }
                fg.alpha = 0.6;
            }
            gtk_snapshot_append_color(snapshot, &fg,
                &GRAPHENE_RECT_INIT((float)x, (float)y, (float)MINIMAP_CHAR_W, (float)block_h));
        }
        x += char_w;
    }
}

/* Draw a line that takes 'rows' rows and fills the map from y to y + span */
static void
minimap_draw_line(EditorWidget *self, GtkSnapshot *snapshot, size_t phys_line, size_t rows, double y,
                  double span, double w, double h, int cols, const MinimapGeometry *geo)
{
    double block_h = geo->row_h - 1;
    size_t full_len = document_get_line_length(self->doc, phys_line);
    size_t line_off = document_get_offset_of_line(self->doc, phys_line);

    if (full_len > MINIMAP_MAX_HIGHLIGHT_LEN) {
        /* Not highlighted: read just the part of each row that fits in the map */
        double pitch = span / (double)rows;
        size_t first = y < 0 ? (size_t)(-y / pitch) : 0;
        for (size_t r = first; r < rows; r++) {
            double row_y = y + (double)r * pitch;
            if (row_y >= h) break;
            size_t from = (size_t)((double)full_len * (double)r / (double)rows);
            size_t n = MIN((size_t)(w / MINIMAP_CHAR_W) * 4, full_len - from);
            if (rows > 1) n = MIN(n, full_len / rows + 1);
            char *text = document_get_text_range(self->doc, line_off + from, n);
            if (!text) continue;
            size_t end = 0;
            while (end < n && text[end] != '\n' && text[end] != '\r') end++;
            minimap_draw_row(self, snapshot, text, 0, end, NULL, row_y, w, block_h);
            g_free(text);
        }
        return;
    }

    size_t len = 0;
    char *text = document_get_line_truncated(self->doc, phys_line, &len, MINIMAP_MAX_HIGHLIGHT_LEN + 1, NULL);
    if (!text) return;
    /* Same text as the editor highlights, so both share the cached result */
    while (len > 0 && (text[len-1] == '\n' || text[len-1] == '\r')) text[--len] = '\0';

    if (len > 0) {
        PangoAttrList *attrs = syntax_highlight_line(self->syntax_ctx, phys_line, line_off, text);
        PangoAttrIterator *iter = attrs ? pango_attr_list_get_iterator(attrs) : NULL;
        /* These breaks are close to the editor's but not always equal: spread the rows over
           the line's real height so that its end is never cut off */
        size_t n = 0;
        if (rows > 1) {
            for (size_t p = 0; p < len; n++) p = minimap_row_end(self, text, len, p, cols);
        }
        double pitch = n > 0 ? span / (double)n : span;
        size_t start = 0;
        for (size_t r = 0; start < len; r++) {
            size_t end = rows > 1 ? minimap_row_end(self, text, len, start, cols) : len;
            double row_y = y + (double)r * pitch;
            if (row_y >= h) break;
            if (row_y + pitch > 0)
                minimap_draw_row(self, snapshot, text, start, end, iter, row_y, w, block_h);
            start = end;
        }
        if (iter) pango_attr_iterator_destroy(iter);
        if (attrs) pango_attr_list_unref(attrs);
    }
    g_free(text);
}

void
editor_minimap_draw(EditorWidget *self, GtkSnapshot *snapshot, double x, double y, double w, double h)
{
    if (!self->doc || !self->minimap_enabled) return;

    /* Draw Background */
    GdkRGBA bg_color = self->color_background;
    const ViteTheme *theme = theme_manager_get_current();
    gboolean is_dark = theme ? theme->is_dark : self->color_text.red > 0.5;
    gtk_snapshot_append_color(snapshot, &bg_color, &GRAPHENE_RECT_INIT(x, y, w, h));

    /* Clip to minimap area */
    gtk_snapshot_push_clip(snapshot, &GRAPHENE_RECT_INIT(x, y, w, h));
    gtk_snapshot_translate(snapshot, &GRAPHENE_POINT_INIT(x, y));

    /* Draw 1px Left Border */
    GdkRGBA border_color = {0, 0, 0, 0.1};
    if (is_dark) {
        border_color = (GdkRGBA){1, 1, 1, 0.08}; /* Subtle light border for dark mode */
    } else {
        border_color = (GdkRGBA){0, 0, 0, 0.08}; /* Subtle dark border for light mode */
    }
    gtk_snapshot_append_color(snapshot, &border_color, &GRAPHENE_RECT_INIT(0, 0, 1, h));

    MinimapGeometry geo;
    editor_minimap_get_geometry(self, h, &geo);

    if (geo.lens_h > 0) {
        /* "Lens is a little dark" -> Dark overlay */
        GdkRGBA lens_col = {0, 0, 0, 0.05}; /* Default for light mode */
        
        if (is_dark) {
             /* In dark mode (bg ~0.11), black overlay is invisible. Use white overlay to make it "grey/lighter" */
             lens_col = (GdkRGBA){1, 1, 1, 0.08};
        } else {
             /* Light mode: black overlay */
             lens_col = (GdkRGBA){0, 0, 0, 0.05};
        }
        
        if (self->minimap_active) lens_col.alpha += 0.1; /* Darker when dragging */
        
        gtk_snapshot_append_color(snapshot, &lens_col, &GRAPHENE_RECT_INIT(0, (float)geo.lens_y, w, (float)geo.lens_h));
    }

    size_t total_lines = get_visual_line_count(self);
    int cols = minimap_chars_per_row(self, w);
    const double *offsets = geo.wrapped ? (const double *)self->line_y_offsets->data : NULL;
    double scale = geo.row_h / self->line_height; /* editor pixels to map pixels */

    /* First line that reaches into the visible part of the map */
    size_t first = 0;
    if (offsets) {
        size_t high = total_lines;
        while (first < high) {
            size_t mid = first + (high - first) / 2;
            if (offsets[mid + 1] * scale <= geo.scroll_y) first = mid + 1;
            else high = mid;
        }
    } else {
        first = (size_t)(geo.scroll_y / geo.row_h);
    }

    for (size_t i = first; i < total_lines; i++) {
        double line_y = (offsets ? offsets[i] * scale : (double)i * geo.row_h) - geo.scroll_y;
        if (line_y >= h) break;
        size_t phys_line = get_physical_line_index(self, i);
        if (phys_line == (size_t)-1) continue;
        double span = offsets ? (offsets[i + 1] - offsets[i]) * scale : geo.row_h;
        size_t rows = MAX((size_t)(span / geo.row_h + 0.5), (size_t)1);
        minimap_draw_line(self, snapshot, phys_line, rows, line_y, span, w, h, cols, &geo);
    }

    gtk_snapshot_pop(snapshot);
}
