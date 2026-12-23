#include "editor-internal.h"
#include <gtk/gtk.h>
#include <math.h>
#include <string.h>
#include "syntax.h"
#include "settings.h"
#include "theme-manager.h"
#include "editor-minimap.h"

void
editor_widget_refresh_syntax(EditorWidget *self)
{
    g_return_if_fail(EDITOR_IS_WIDGET(self));
    if (self->syntax_ctx) {
        syntax_context_invalidate_all(self->syntax_ctx);
        gtk_widget_queue_draw(GTK_WIDGET(self));
    }
}

typedef struct {
    EditorWidget *self;
    GtkSnapshot *snapshot;
    PangoContext *pango_ctx;
    
    int width;
    int height;
    
    double scroll_x;
    double scroll_y;
    
    double gutter_w;
    double text_start_x;
    double minimap_w;
    
    gboolean is_dark;
    GdkRGBA bg_color;
    
    size_t start_line;
    double partial_y;
    size_t count_lines;
    
    size_t *cursor_lines;
    size_t num_cursors;
    size_t current_match_line; /* Line of the active search match, or (size_t)-1 */
    
    PangoTabArray *tab_array;
    PangoLayout *line_layout;
    PangoLayout *lnum_layout;
    PangoLayout *fold_layout;
    PangoLayout *temp_layout;
} SnapshotRenderContext;

static void
render_context_init(SnapshotRenderContext *ctx, EditorWidget *self, GtkSnapshot *snapshot)
{
    ctx->self = self;
    ctx->snapshot = snapshot;
    ctx->pango_ctx = gtk_widget_get_pango_context(GTK_WIDGET(self));
    
    ctx->width = get_stable_width(self);
    ctx->height = gtk_widget_get_height(GTK_WIDGET(self));
    
    ctx->scroll_x = self->hadjustment ? gtk_adjustment_get_value(self->hadjustment) : 0;
    ctx->scroll_y = self->vadjustment ? gtk_adjustment_get_value(self->vadjustment) : 0;
    
    ctx->minimap_w = 0;
    if (self->minimap_enabled) {
        ctx->minimap_w = self->minimap_width;
        if (ctx->minimap_w > ctx->width / 2) ctx->minimap_w = ctx->width / 2;
    }
    
    ctx->gutter_w = get_effective_gutter_width(self);
    ctx->text_start_x = ctx->gutter_w + self->padding_left;
    
    /* Theme-driven colors */
    const ViteTheme *theme = theme_manager_get_current();
    if (theme) {
        ctx->bg_color = theme->editor_bg;
        ctx->is_dark = theme->is_dark;
        self->color_text = theme->editor_fg;
        self->color_cursor = theme->cursor_color;
        self->color_background = theme->editor_bg;
        self->color_gutter_bg = theme->gutter_bg;
        self->color_line_number = theme->gutter_fg;
        self->color_line_number_active = theme->gutter_active_fg;
        self->color_line_highlight = theme->line_highlight;
        self->color_selection = theme->selection;
        self->color_find_match = theme->find_match;
        self->color_find_match_highlight = theme->find_match_highlight;
    } else {
        /* Fallback if theme not initialized yet */
        gtk_widget_get_color(GTK_WIDGET(self), &self->color_text);
        self->color_cursor = self->color_text;
        ctx->bg_color = (GdkRGBA){1, 1, 1, 1};
        ctx->is_dark = FALSE;
        if (self->color_text.red > 0.5 && self->color_text.green > 0.5 && self->color_text.blue > 0.5) {
            ctx->bg_color = (GdkRGBA){0.113725, 0.113725, 0.12549, 1.0};
            ctx->is_dark = TRUE;
        }
        self->color_background = ctx->bg_color;
        self->color_gutter_bg = self->color_background;
        self->color_line_highlight = self->color_text;
        self->color_line_highlight.alpha = ctx->is_dark ? 0.04 : 0.03;
        self->color_line_number = self->color_text;
        self->color_line_number.alpha = 0.5;
        self->color_line_number_active = self->color_text;
        self->color_line_number_active.alpha = 0.9;
        self->color_selection = (GdkRGBA){0.2, 0.4, 0.8, 0.35};
        self->color_find_match = (GdkRGBA){1.0, 0.8, 0.4, 0.2};
        self->color_find_match_highlight = ctx->is_dark ? (GdkRGBA){0.8, 0.8, 0.8, 0.15} : (GdkRGBA){0.6, 0.6, 0.6, 0.2};
    }
    
    guint64 theme_revision = theme_manager_get_revision();
    if (self->last_theme_dark_mode != ctx->is_dark || self->last_theme_revision != theme_revision) {
        if (self->syntax_ctx) syntax_context_invalidate_cache(self->syntax_ctx);
        self->last_theme_dark_mode = ctx->is_dark;
        self->last_theme_revision = theme_revision;
    }
}

static void
draw_editor_background(SnapshotRenderContext *ctx)
{
    gtk_snapshot_append_color(ctx->snapshot, &ctx->bg_color, 
        &GRAPHENE_RECT_INIT(0, 0, (float)ctx->width, (float)ctx->height));
    
    if (ctx->self->show_line_numbers) {
        gtk_snapshot_append_color(ctx->snapshot, &ctx->self->color_gutter_bg, 
            &GRAPHENE_RECT_INIT(0, 0, (float)ctx->gutter_w, (float)ctx->height));
    }
}

static void
render_context_calculate_visible_range(SnapshotRenderContext *ctx)
{
    editor_widget_calculate_visible_line_info(ctx->self,
                                              ctx->scroll_y,
                                              ctx->width,
                                              ctx->height,
                                              &ctx->start_line,
                                              &ctx->partial_y);

    ctx->count_lines = (size_t)((ctx->height + ctx->partial_y) / ctx->self->line_height) + 15;

    /* Ensure syntax state */
    size_t phys_total_lines = document_get_line_count(ctx->self->doc);
    size_t target_scan_line = ctx->start_line + ctx->count_lines;
    if (target_scan_line >= phys_total_lines) {
        target_scan_line = phys_total_lines > 0 ? phys_total_lines - 1 : 0;
    }
    editor_widget_ensure_syntax_state_up_to(ctx->self, target_scan_line);
}

static void
render_context_prepare_state(SnapshotRenderContext *ctx)
{
    /* Pre-compute cursor lines */
    ctx->num_cursors = ctx->self->cursors->len;
    ctx->cursor_lines = g_new(size_t, ctx->num_cursors);
    for (guint c = 0; c < ctx->num_cursors; c++) {
        EditorCursor *cur = &g_array_index(ctx->self->cursors, EditorCursor, c);
        ctx->cursor_lines[c] = document_get_line_of_offset(ctx->self->doc, cur->cursor_offset);
    }

    ctx->current_match_line = (size_t)-1;
    GArray *matches = ctx->self->search_matches;
    for (guint m = 0; matches && m < matches->len; m++) {
        size_t start = g_array_index(matches, SearchMatch, m).start;
        if (start == ctx->self->current_match_offset) {
            ctx->current_match_line = document_get_line_of_offset(ctx->self->doc, start);
            break;
        }
    }

    /* Tab array */
    ctx->tab_array = NULL;
    if (ctx->self->tab_width > 0) {
        PangoFontMetrics *metrics = pango_context_get_metrics(ctx->pango_ctx, ctx->self->font_desc, NULL);
        int char_width = pango_font_metrics_get_approximate_char_width(metrics);
        pango_font_metrics_unref(metrics);
        int tab_width_pango = char_width * ctx->self->tab_width;
        ctx->tab_array = pango_tab_array_new(1, FALSE);
        pango_tab_array_set_tab(ctx->tab_array, 0, PANGO_TAB_LEFT, tab_width_pango);
    }

    /* Pango layouts */
    ctx->line_layout = pango_layout_new(ctx->pango_ctx);
    ctx->lnum_layout = ctx->self->show_line_numbers ? pango_layout_new(ctx->pango_ctx) : NULL;
    ctx->fold_layout = ctx->self->enable_folding ? pango_layout_new(ctx->pango_ctx) : NULL;
    ctx->temp_layout = pango_layout_new(ctx->pango_ctx);
}

static void
render_context_clear(SnapshotRenderContext *ctx)
{
    g_free(ctx->cursor_lines);
    if (ctx->tab_array) pango_tab_array_free(ctx->tab_array);
    if (ctx->line_layout) g_object_unref(ctx->line_layout);
    if (ctx->lnum_layout) g_object_unref(ctx->lnum_layout);
    if (ctx->fold_layout) g_object_unref(ctx->fold_layout);
    if (ctx->temp_layout) g_object_unref(ctx->temp_layout);
}

/* Fill the background of document range [start, end) where it crosses the current line.
 * `text_len` bytes of the line, from `chunk_padding` on, are in `layout`. */
static void
draw_range_background(SnapshotRenderContext *ctx, PangoLayout *layout,
                      size_t line_start_off, size_t chunk_padding, size_t text_len, size_t line_end_off,
                      size_t start, size_t end,
                      double layout_h, double centering_offset, const GdkRGBA *color)
{
    if (start >= end || start >= line_end_off || end <= line_start_off) return;

    GtkSnapshot *snapshot = ctx->snapshot;
    if (text_len == 0) {
        gtk_snapshot_append_color(snapshot, color, &GRAPHENE_RECT_INIT(0, 0, (float)ctx->width, (float)layout_h));
        return;
    }

    size_t base = line_start_off + chunk_padding;
    if (end <= base) return; /* Range ends before the part of a huge line being drawn */
    size_t si1 = MAX(start, base) - base;
    size_t si2 = MIN(end, base + text_len) - base;
    if (si1 >= si2) return;

    PangoLayoutIter *iter = pango_layout_get_iter(layout);
    int l_idx = 0, l_cnt = pango_layout_get_line_count(layout);
    do {
        PangoLayoutLine *pl = pango_layout_iter_get_line_readonly(iter);
        int ls = pl->start_index, le = ls + pl->length;
        PangoRectangle lr;
        pango_layout_iter_get_line_extents(iter, NULL, &lr);
        double ry = pango_units_to_double(lr.y) + centering_offset, rh = pango_units_to_double(lr.height);
        if (l_idx == 0) { rh += ry; ry = 0; }
        if (l_idx == l_cnt - 1) rh = layout_h - ry;

        if (si2 >= (size_t)ls && si1 <= (size_t)le) {
            int *rs, nrs;
            pango_layout_line_get_x_ranges(pl, (int)MAX(si1, (size_t)ls), (int)MIN(si2, (size_t)le), &rs, &nrs);
            for (int r = 0; r < nrs; r++) {
                double rx = pango_units_to_double(rs[2*r]), rw = pango_units_to_double(rs[2*r+1]-rs[2*r]);
                if (rw > 0) gtk_snapshot_append_color(snapshot, color, &GRAPHENE_RECT_INIT((float)rx, (float)ry, (float)rw, (float)rh));
            }
            g_free(rs);
            /* The range continues past this row: fill to the edge */
            if (end > base + (size_t)le) {
                double ew, ex;
                if (pl->resolved_dir == PANGO_DIRECTION_RTL) {
                    ew = pango_units_to_double(lr.x);
                    ex = 0;
                } else {
                    ex = pango_units_to_double(lr.x + lr.width);
                    ew = (ctx->width + ctx->scroll_x) - ex;
                }
                if (ew > 0) gtk_snapshot_append_color(snapshot, color, &GRAPHENE_RECT_INIT((float)ex, (float)ry, (float)ew, (float)rh));
            }
        }
        l_idx++;
    } while (pango_layout_iter_next_line(iter));
    pango_layout_iter_free(iter);
}

static void
render_single_line(SnapshotRenderContext *ctx, size_t phys_line, double current_y_pos, double *advance_h)
{
    EditorWidget *self = ctx->self;
    GtkSnapshot *snapshot = ctx->snapshot;
    int width = ctx->width;
    int height = ctx->height;
    double text_start_x = ctx->text_start_x;
    double scroll_x = ctx->scroll_x;
    double scroll_y = ctx->scroll_y;
    double minimap_w = ctx->minimap_w;
    double gutter_w = ctx->gutter_w;

    size_t len;
    char *text = NULL;
    gboolean is_virtualized = FALSE;
    size_t chunk_padding = 0;
    double render_x_offset = 0;
    double render_y_offset = 0;
    double virtual_full_height = 0;

    size_t fetched_len = 0;
    size_t full_len = document_get_line_length(self->doc, phys_line);
    
    if (full_len <= 1048576) {
        char *pre_fetched_text = document_get_line_truncated(self->doc, phys_line, &fetched_len, 1048576, NULL);
        text = pre_fetched_text;
        len = fetched_len;
    } else {
        is_virtualized = TRUE;
        double cw = self->cached_char_width > 1.0 ? self->cached_char_width : 8.0; 
        
        if (self->wrap_lines) {
            double line_doc_y = current_y_pos + scroll_y;
            if (self->line_y_offsets && phys_line < self->line_y_offsets->len) {
                line_doc_y = g_array_index(self->line_y_offsets, double, phys_line);
            }
            double relative_start = scroll_y - line_doc_y;
            size_t start_row = (relative_start > 0) ? (size_t)(relative_start / self->line_height) : 0;
            int avail = (int)((double)width - text_start_x - (double)self->active_right_padding - minimap_w); 
            if (avail < 50) avail = 50;
            int chars_per_line = (int)((double)avail / cw);
            if (chars_per_line < 1) chars_per_line = 1;
            
            size_t bytes_per_char = 1;
            /* The buffer is always UTF-8 (other encodings are converted on load),
               so the file's on-disk encoding does not change the byte width. */
            
            size_t bytes_per_line = chars_per_line * bytes_per_char;
            
            size_t full_rows = (full_len + bytes_per_line - 1) / bytes_per_line;
            virtual_full_height = (double)(full_rows > 0 ? full_rows : 1) * self->line_height;
            size_t start_char_idx = start_row * bytes_per_line;
            if (start_char_idx > full_len) start_char_idx = full_len;
            
            size_t line_start = document_get_offset_of_line(self->doc, phys_line);
            size_t start_off = line_start + start_char_idx;
            if (start_off > line_start) {
                start_off = utf8_prev_grapheme(self, start_off);
            }
            start_char_idx = start_off - line_start;
            
            size_t visible_rows = (size_t)(height / self->line_height) + 2; 
            size_t safe_len = visible_rows * bytes_per_line + (100 * bytes_per_char);
            if (start_char_idx + safe_len > full_len) safe_len = full_len - start_char_idx;
            
            text = document_get_text_range(self->doc, start_off, safe_len);
            len = safe_len;
            chunk_padding = start_char_idx;
            render_y_offset = (double)start_row * self->line_height;
        } else {
            double start_char_visual = (scroll_x / cw) - 100.0;
            size_t start_byte_approx = (start_char_visual > 0) ? (size_t)start_char_visual : 0;
            if (start_byte_approx > full_len) start_byte_approx = full_len;
            
            size_t line_start = document_get_offset_of_line(self->doc, phys_line);
            size_t start_off = line_start + start_byte_approx;
            if (start_off > line_start) {
                start_off = utf8_prev_grapheme(self, start_off);
            }
            start_byte_approx = start_off - line_start;
            size_t visible_chars = (size_t)(width / cw) + 300; 
            size_t safe_len = visible_chars;
            if (start_byte_approx + safe_len > full_len) safe_len = full_len - start_byte_approx;
            text = document_get_text_range(self->doc, start_off, safe_len);
            len = safe_len;
            chunk_padding = start_byte_approx;
            render_x_offset = start_byte_approx * cw;
        }
    }

    if (!text) { text = g_strdup(""); len = 0; }
    if (len > 0 && !g_utf8_validate(text, len, NULL)) {
         char *safe_text = g_utf8_make_valid(text, len);
         g_free(text); text = safe_text; len = strlen(text);
    }
    while (len > 0 && (text[len-1] == '\n' || text[len-1] == '\r')) { text[len-1] = '\0'; len--; }

    PangoLayout *layout = ctx->line_layout;
    pango_layout_set_attributes(layout, NULL);
    pango_layout_set_width(layout, -1);
    pango_layout_set_indent(layout, 0);
    pango_layout_set_font_description(layout, self->font_desc);
    pango_layout_set_text(layout, text, (len > MAX_PANGO_LINE_LEN) ? MAX_PANGO_LINE_LEN : (int)len);
    if (ctx->tab_array) pango_layout_set_tabs(layout, ctx->tab_array);
    
    if (self->wrap_lines) {
        int avail = width - text_start_x - self->active_right_padding - (int)minimap_w;
        pango_layout_set_width(layout, (avail < 50 ? 50 : avail) * PANGO_SCALE);

        pango_layout_set_wrap(layout, is_virtualized ? PANGO_WRAP_CHAR : PANGO_WRAP_WORD_CHAR);
    }

    size_t phys_line_start_off = document_get_offset_of_line(self->doc, phys_line);
    PangoAttrList *cached_attrs = is_virtualized ? NULL : syntax_highlight_line(self->syntax_ctx, phys_line, phys_line_start_off, text);
    PangoAttrList *attrs = cached_attrs ? pango_attr_list_copy(cached_attrs) : pango_attr_list_new();
    pango_layout_set_attributes(layout, attrs);
    if (cached_attrs) pango_attr_list_unref(cached_attrs);

    int pixel_h_int;
    pango_layout_get_pixel_size(layout, NULL, &pixel_h_int);
    double pixel_h = (double)pixel_h_int;
    double layout_h = MAX(pixel_h, self->line_height);
    *advance_h = (is_virtualized && self->wrap_lines) ? virtual_full_height : layout_h;
    double centering_offset = floor((layout_h - pixel_h) / 2.0);

    gboolean is_current_filter_match = FALSE;
    if (self->filtered_lines && self->cursors && self->cursors->len > 0) {
        EditorCursor *primary = &g_array_index(self->cursors, EditorCursor, 0);
        if (phys_line == document_get_line_of_offset(self->doc, primary->cursor_offset)) {
            is_current_filter_match = TRUE;
        }
    }

    /* Line Highlights */
    gboolean is_highlighted = FALSE;
    if (self->highlight_current_line) {
         for (guint c = 0; c < ctx->num_cursors; c++) {
             EditorCursor *cur = &g_array_index(self->cursors, EditorCursor, c);
             if (ctx->cursor_lines[c] == phys_line && cur->cursor_offset == cur->selection_anchor) { is_highlighted = TRUE; break; }
         }
         if (is_highlighted) {
             /* Highlight full width including gutter */
             gtk_snapshot_append_color(snapshot, &self->color_line_highlight, &GRAPHENE_RECT_INIT(0, (float)(current_y_pos + self->padding_top), (float)(width), (float)layout_h));
         }
    }

    if (self->show_line_numbers) {
        gboolean is_match_line = (phys_line == ctx->current_match_line);
        char lnum[32]; snprintf(lnum, sizeof(lnum), "%zu", phys_line + 1);
        
        PangoFontDescription *desc = pango_font_description_copy(self->font_desc);
        if (is_highlighted || is_current_filter_match || is_match_line) {
            pango_font_description_set_weight(desc, PANGO_WEIGHT_BOLD);
        }
        pango_layout_set_font_description(ctx->lnum_layout, desc);
        pango_font_description_free(desc);
        
        pango_layout_set_text(ctx->lnum_layout, lnum, -1);
        pango_layout_set_alignment(ctx->lnum_layout, PANGO_ALIGN_RIGHT);
        double fold_w = editor_widget_get_fold_gutter_width(self);
        double lnum_w = gutter_w - fold_w - 8.0;
        pango_layout_set_width(ctx->lnum_layout, (int)(MAX(lnum_w, 1.0) * PANGO_SCALE));
        GdkRGBA gfg = self->color_line_number; /* Use distinct color (alpha handled in init) */
        
        if (is_highlighted) gfg = self->color_line_number_active;
        /* Active search match: color the number like the match outline so its line is easy
           to find (darker on light themes to stay readable) */
        if (is_match_line) gfg = ctx->is_dark ? (GdkRGBA){1.0, 0.6, 0.0, 1.0} : (GdkRGBA){0.72, 0.36, 0.0, 1.0};
        
        gtk_snapshot_save(snapshot);
        gtk_snapshot_translate(snapshot, &GRAPHENE_POINT_INIT(4, (float)(current_y_pos + self->padding_top + centering_offset)));
        gtk_snapshot_append_layout(snapshot, ctx->lnum_layout, &gfg);
        gtk_snapshot_restore(snapshot);

        if (self->enable_folding && self->fold_ranges) {
            FoldRange fr;
            if (editor_widget_get_fold_range(self, phys_line, &fr)) {
                gboolean collapsed = editor_widget_is_fold_collapsed(self, phys_line);
                if (collapsed || self->mouse_in_gutter) {
                    pango_layout_set_font_description(ctx->fold_layout, self->font_desc);
                    pango_layout_set_text(ctx->fold_layout, collapsed ? "▶" : "▼", -1);
                    pango_layout_set_alignment(ctx->fold_layout, PANGO_ALIGN_CENTER);
                    pango_layout_set_width(ctx->fold_layout, (int)((fold_w - 4.0) * PANGO_SCALE));
                    GdkRGBA ffg = self->color_text; ffg.alpha = 0.7;
                    gtk_snapshot_save(snapshot);
                    gtk_snapshot_translate(snapshot, &GRAPHENE_POINT_INIT((float)(gutter_w - fold_w + 2), (float)(current_y_pos + self->padding_top + centering_offset)));
                    gtk_snapshot_append_layout(snapshot, ctx->fold_layout, &ffg);
                    gtk_snapshot_restore(snapshot);
                }
            }
        }
    }

    gtk_snapshot_save(snapshot);
    gtk_snapshot_push_clip(snapshot, &GRAPHENE_RECT_INIT((float)gutter_w, 0, (float)(width - gutter_w - minimap_w), (float)height));
    gtk_snapshot_translate(snapshot, &GRAPHENE_POINT_INIT((float)(text_start_x - scroll_x + render_x_offset), (float)(current_y_pos + self->padding_top + render_y_offset)));
    
    size_t line_start_off = document_get_offset_of_line(self->doc, phys_line);
    size_t line_end_off = (phys_line + 1 < document_get_line_count(self->doc)) ? 
        document_get_offset_of_line(self->doc, phys_line + 1) : document_get_length(self->doc);

    /* Search Highlights */
    if (self->search_matches && self->search_matches->len > 0) {
        int low = 0, high = (int)self->search_matches->len - 1, first = -1;
        while (low <= high) {
            int mid = (low + high) / 2;
            SearchMatch *m = &g_array_index(self->search_matches, SearchMatch, mid);
            if (m->end > line_start_off + chunk_padding) { first = mid; high = mid - 1; }
            else { low = mid + 1; }
        }
        if (first >= 0) {
            for (int m = first; m < (int)self->search_matches->len; m++) {
                SearchMatch match = g_array_index(self->search_matches, SearchMatch, m);
                if (match.start >= line_start_off + chunk_padding + len) break;
                int i_start = (int)(MAX(match.start, line_start_off + chunk_padding) - (line_start_off + chunk_padding));
                int i_end = (int)(MIN(match.end, line_start_off + chunk_padding + len) - (line_start_off + chunk_padding));
                if (i_start < i_end) {
                    PangoLayoutIter *iter = pango_layout_get_iter(layout);
                    int l_idx = 0, l_cnt = pango_layout_get_line_count(layout);
                    do {
                        PangoLayoutLine *pl = pango_layout_iter_get_line_readonly(iter);
                        int ls = pl->start_index, le = ls + pl->length;
                        PangoRectangle lr; pango_layout_iter_get_line_extents(iter, NULL, &lr);
                        double ry = pango_units_to_double(lr.y) + centering_offset;
                        double rh = pango_units_to_double(lr.height);
                        if (l_idx == 0) { rh += ry; ry = 0; }
                        if (l_idx == l_cnt - 1) rh = layout_h - ry;
                        if (i_end >= ls && i_start <= le) {
                            int *rs, nrs; pango_layout_line_get_x_ranges(pl, MAX(i_start, ls), MIN(i_end, le), &rs, &nrs);
                            if (rs && nrs > 0) {
                                double min_x = pango_units_to_double(rs[0]);
                                double max_x = pango_units_to_double(rs[1]);
                                for (int r = 1; r < nrs; r++) {
                                    double x0 = pango_units_to_double(rs[2*r]);
                                    double x1 = pango_units_to_double(rs[2*r+1]);
                                    if (x0 < min_x) min_x = x0;
                                    if (x1 > max_x) max_x = x1;
                                }
                                g_free(rs);
                                
                                size_t abs_ls = line_start_off + chunk_padding + ls;
                                size_t abs_le = line_start_off + chunk_padding + le;
                                double screen_w = width + scroll_x;
                                
                                if (match.end > abs_le) {
                                    max_x = screen_w;
                                }
                                
                                double rx = min_x;
                                double rw = max_x - min_x;
                                
                                if (rw > 0) {
                                    if (match.start == self->current_match_offset) {
                                        gtk_snapshot_append_color(snapshot, &self->color_find_match, &GRAPHENE_RECT_INIT((float)rx, (float)ry, (float)rw, (float)rh));
                                        
                                        float top_b = (match.start >= abs_ls) ? 1.0f : 0.0f;
                                        float bot_b = (match.end <= abs_le) ? 1.0f : 0.0f;
                                        
                                        float b_widths[4] = { top_b, 1.0f, bot_b, 1.0f };
                                        GdkRGBA b = {1.0, 0.6, 0.0, 1.0};
                                        GdkRGBA bc[4] = {b, b, b, b};
                                        
                                        gtk_snapshot_append_border(snapshot, &GSK_ROUNDED_RECT_INIT((float)rx, (float)ry, (float)rw, (float)rh), b_widths, bc);
                                        
                                        /* Connectors for perfect polygon tracing */
                                        if (match.end > abs_le && rx > 0) {
                                            /* Bottom-left horizontal connector */
                                            gtk_snapshot_append_color(snapshot, &b, &GRAPHENE_RECT_INIT(0, (float)(ry + rh - 1.0), (float)rx, 1.0f));
                                        }
                                        if (match.start < abs_ls && screen_w > rx + rw) {
                                            /* Top-right horizontal connector */
                                            gtk_snapshot_append_color(snapshot, &b, &GRAPHENE_RECT_INIT((float)(rx + rw), (float)ry, (float)(screen_w - (rx + rw)), 1.0f));
                                        }
                                    } else {
                                        gtk_snapshot_append_color(snapshot, &self->color_find_match_highlight, &GRAPHENE_RECT_INIT((float)rx, (float)ry, (float)rw, (float)rh));
                                        
                                        if (match.end <= abs_le) {
                                            GdkRGBA u = ctx->is_dark ? (GdkRGBA){0.7, 0.7, 0.7, 0.4} : (GdkRGBA){0.5, 0.5, 0.5, 0.5};
                                            gtk_snapshot_append_color(snapshot, &u, &GRAPHENE_RECT_INIT((float)rx, (float)(ry+rh-1), (float)rw, 1.0f));
                                        }
                                    }
                                }
                            }
                        }
                        l_idx++;
                    } while (pango_layout_iter_next_line(iter));
                    pango_layout_iter_free(iter);
                }
            }
        }
    }

    /* Filter Highlights */
    if (self->filtered_lines && self->filter_pattern && *self->filter_pattern) {
        GArray *fr = NULL;
        if (self->filter_is_regex && self->filter_regex_pattern) {
            GMatchInfo *mi;
            if (g_regex_match(self->filter_regex_pattern, text, 0, &mi)) {
                while (g_match_info_matches(mi)) {
                    int s, e; g_match_info_fetch_pos(mi, 0, &s, &e);
                    if (s >= 0 && e > s) {
                        if (!fr) fr = g_array_new(FALSE, FALSE, sizeof(int)*2);
                        int r[2] = {s, e}; g_array_append_vals(fr, r, 1);
                    }
                    g_match_info_next(mi, NULL);
                }
                g_match_info_free(mi);
            }
        } else {
            const char *needle = self->filter_pattern; size_t nlen = strlen(needle);
            if (nlen > 0) {
                char *h_low = self->filter_case_sensitive ? NULL : g_utf8_strdown(text, -1);
                char *n_low = self->filter_case_sensitive ? NULL : g_utf8_strdown(needle, -1);
                const char *haystack = h_low ? h_low : text, *sn = n_low ? n_low : needle, *c = haystack, *p;
                while ((p = strstr(c, sn)) != NULL) {
                    int off = (int)(p - haystack);
                    if (!fr) fr = g_array_new(FALSE, FALSE, sizeof(int)*2);
                    int r[2] = {off, off + (int)nlen}; g_array_append_vals(fr, r, 1);
                    c = p + nlen;
                }
                g_free(h_low); g_free(n_low);
            }
        }
        if (fr) {
            PangoAttrIterator *ai = pango_attr_list_get_iterator(attrs);
            do {
                int as, ae; pango_attr_iterator_range(ai, &as, &ae);
                GdkRGBA rc = self->color_text;
                PangoAttribute *fg = pango_attr_iterator_get(ai, PANGO_ATTR_FOREGROUND);
                if (fg) {
                    PangoColor *pc = &((PangoAttrColor*)fg)->color;
                    rc.red = pc->red / 65535.0f; rc.green = pc->green / 65535.0f; rc.blue = pc->blue / 65535.0f; rc.alpha = 1.0;
                }
                for (guint i = 0; i < fr->len; i++) {
                    int *r = &g_array_index(fr, int, i*2);
                    int is = MAX(as, r[0]), ie = MIN(ae, r[1]);
                    if (is < ie) {
                        PangoLayoutIter *li = pango_layout_get_iter(layout);
                        do {
                            PangoLayoutLine *l = pango_layout_iter_get_line_readonly(li);
                            int ls = l->start_index, le = ls + l->length;
                            int lis = MAX(is, ls), lie = MIN(ie, le);
                            if (lis < lie) {
                                double uy = floor((double)pango_layout_iter_get_baseline(li)/PANGO_SCALE + centering_offset + 3.5);
                                int *rs, nrs; pango_layout_line_get_x_ranges(l, lis, lie, &rs, &nrs);
                                if (rs) {
                                    for (int j = 0; j < nrs; j++) {
                                        double x0 = floor((double)rs[2*j]/PANGO_SCALE + 0.5), x1 = floor((double)rs[2*j+1]/PANGO_SCALE + 0.5);
                                        float thickness = is_current_filter_match ? 3.0f : 1.0f;
                                        if (x1 - x0 >= 1.0) gtk_snapshot_append_color(snapshot, &rc, &GRAPHENE_RECT_INIT((float)x0, (float)uy, (float)(x1-x0), thickness));
                                    }
                                    g_free(rs);
                                }
                            }
                        } while (pango_layout_iter_next_line(li));
                        pango_layout_iter_free(li);
                    }
                }
            } while (pango_attr_iterator_next(ai));
            pango_attr_iterator_destroy(ai);
            g_array_free(fr, TRUE);
        }
    }
    
    /* Bracket Match Highlight */
    if (self->has_bracket_match && settings_get()->highlight_matching_brackets) {
        size_t b_start = self->bracket_match_start;
        size_t b_end = self->bracket_match_end;
        
        if (b_start >= line_start_off + chunk_padding && b_start < line_start_off + chunk_padding + len) {
            int p = (int)(b_start - (line_start_off + chunk_padding));
            PangoRectangle pr; pango_layout_index_to_pos(layout, p, &pr);
            double py = pango_units_to_double(pr.y) + centering_offset;
            double ph = pango_units_to_double(pr.height);
            if (ph < self->line_height) ph = self->line_height;
            double px = pango_units_to_double(pr.x);
            double pw = pango_units_to_double(pr.width);
            if (pw <= 0) pw = self->cached_char_width;
            
            GdkRGBA bc = self->color_text; bc.alpha = 0.2;
            gtk_snapshot_append_border(snapshot, &GSK_ROUNDED_RECT_INIT((float)px - 1, (float)py, (float)pw + 2, (float)ph), (float[4]){1,1,1,1}, (GdkRGBA[4]){bc,bc,bc,bc});
        }
        if (b_end >= line_start_off + chunk_padding && b_end < line_start_off + chunk_padding + len) {
            int p = (int)(b_end - (line_start_off + chunk_padding));
            PangoRectangle pr; pango_layout_index_to_pos(layout, p, &pr);
            double py = pango_units_to_double(pr.y) + centering_offset;
            double ph = pango_units_to_double(pr.height);
            if (ph < self->line_height) ph = self->line_height;
            double px = pango_units_to_double(pr.x);
            double pw = pango_units_to_double(pr.width);
            if (pw <= 0) pw = self->cached_char_width;
            
            GdkRGBA bc = self->color_text; bc.alpha = 0.2;
            gtk_snapshot_append_border(snapshot, &GSK_ROUNDED_RECT_INIT((float)px - 1, (float)py, (float)pw + 2, (float)ph), (float[4]){1,1,1,1}, (GdkRGBA[4]){bc,bc,bc,bc});
        }
    }

    /* Just-pasted text, fading out */
    if (self->paste_flash_ranges && self->paste_flash_alpha > 0) {
        GdkRGBA flash = self->color_selection;
        flash.alpha *= (float)self->paste_flash_alpha;
        for (guint i = 0; i < self->paste_flash_ranges->len; i++) {
            SearchMatch *range = &g_array_index(self->paste_flash_ranges, SearchMatch, i);
            draw_range_background(ctx, layout, line_start_off, chunk_padding, len, line_end_off,
                                  range->start, range->end, layout_h, centering_offset, &flash);
        }
    }

    /* Selection */
    for (guint c = 0; c < ctx->num_cursors; c++) {
        EditorCursor *cur = &g_array_index(self->cursors, EditorCursor, c);
        size_t s1 = MIN(cur->cursor_offset, cur->selection_anchor), s2 = MAX(cur->cursor_offset, cur->selection_anchor);
        draw_range_background(ctx, layout, line_start_off, chunk_padding, len, line_end_off,
                              s1, s2, layout_h, centering_offset, &self->color_selection);
    }

    /* Text */
    gtk_snapshot_save(snapshot);
    gtk_snapshot_translate(snapshot, &GRAPHENE_POINT_INIT(0, (float)centering_offset));
    gtk_snapshot_append_layout(snapshot, layout, &self->color_text);
    gtk_snapshot_restore(snapshot);

    /* Cursors */
    float cursor_w = 0.4f; int scale = gtk_widget_get_scale_factor(GTK_WIDGET(self));
    for (guint c = 0; c < self->cursors->len; c++) {
        EditorCursor *cur = &g_array_index(self->cursors, EditorCursor, c);
        gboolean cursor_in_this_line = (cur->cursor_offset >= line_start_off && 
            (cur->cursor_offset < line_end_off || cur->cursor_offset == document_get_length(self->doc)));
        if (cursor_in_this_line && cur->cursor_offset >= line_start_off + chunk_padding && cur->cursor_offset <= (line_start_off + chunk_padding + len)) {
            if (gtk_widget_has_focus(GTK_WIDGET(self)) && self->cursor_alpha > 0.01 && cur->cursor_offset == cur->selection_anchor && !self->is_dragging_selection) {
                int idx = (int)MIN(cur->cursor_offset - (line_start_off + chunk_padding), len);
                PangoRectangle sp; pango_layout_get_cursor_pos(layout, idx, &sp, NULL);
                GdkRGBA cc = self->color_cursor; cc.alpha = self->cursor_alpha;
                double xp = pango_units_to_double(sp.x);
                float cx = (float)floor(xp * scale + 0.5) / scale;
                double ph = pango_units_to_double(sp.height), py = pango_units_to_double(sp.y) + centering_offset;
                double ch = MAX(ph, self->line_height), cy = py - (ch - ph) / 2.0;
                if (self->insert_mode) {
                    for (int p = 0; p < 4; p++) gtk_snapshot_append_color(snapshot, &cc, &GRAPHENE_RECT_INIT(cx, (float)((int)(cy + 0.5)), cursor_w, (float)((int)ch)));
                } else {
                    double bw = 0; int cl = 0; const char *ct = NULL;
                    if ((size_t)idx < len) {
                        const char *s = text + idx; const char *e = g_utf8_next_char(s);
                        cl = (int)(e - s); ct = s; bw = pango_units_to_double(sp.width);
                    }
                    if (bw <= 0.1) {
                        PangoFontMetrics *m = pango_context_get_metrics(ctx->pango_ctx, self->font_desc, NULL);
                        bw = pango_units_to_double(pango_font_metrics_get_approximate_char_width(m));
                        pango_font_metrics_unref(m);
                    }
                    gtk_snapshot_append_color(snapshot, &cc, &GRAPHENE_RECT_INIT(cx, (float)((int)(cy + 0.5)), (float)bw, (float)((int)ch)));
                    if (cl > 0 && ct) {
                        pango_layout_set_attributes(ctx->temp_layout, NULL); pango_layout_set_width(ctx->temp_layout, -1);
                        pango_layout_set_font_description(ctx->temp_layout, self->font_desc);
                        pango_layout_set_text(ctx->temp_layout, ct, cl);
                        GdkRGBA itc = ctx->bg_color; itc.alpha = cc.alpha;
                        gtk_snapshot_save(snapshot);
                        gtk_snapshot_translate(snapshot, &GRAPHENE_POINT_INIT(cx, (float)py));
                        gtk_snapshot_append_layout(snapshot, ctx->temp_layout, &itc);
                        gtk_snapshot_restore(snapshot);
                    }
                }
            }
        }
    }

    /* DnD drop caret */
    if (self->is_dragging_selection && self->drag_drop_offset != (size_t)-1) {
        size_t dl = document_get_line_of_offset(self->doc, self->drag_drop_offset);
        if (phys_line == dl) {
            int di = (int)MIN(self->drag_drop_offset - (line_start_off + chunk_padding), len);
            PangoRectangle sp; pango_layout_get_cursor_pos(layout, di, &sp, NULL);
            GdkRGBA dc = self->drag_copy_mode ? (GdkRGBA){0.18, 0.76, 0.49, 1.0} : (GdkRGBA){1.0, 0.647, 0.0, 1.0};
            
            double ch = pango_units_to_double(sp.height);
            if (ch < self->line_height) ch = self->line_height;
            
            gtk_snapshot_append_color(snapshot, &dc, &GRAPHENE_RECT_INIT((float)pango_units_to_double(sp.x), (float)(pango_units_to_double(sp.y) + centering_offset), 2.0f, (float)ch));
        }
    }

    gtk_snapshot_pop(snapshot);
    gtk_snapshot_restore(snapshot);
    pango_attr_list_unref(attrs);
    g_free(text);
}

static void
draw_overlays(SnapshotRenderContext *ctx)
{
    EditorWidget *self = ctx->self;
    if (self->is_dnd_active) {
        if (self->drag_ghost_layout) {
            gtk_snapshot_save(ctx->snapshot);
            gtk_snapshot_translate(ctx->snapshot, &GRAPHENE_POINT_INIT((float)self->drag_x, (float)self->drag_y));
            GdkRGBA gc = self->color_text; gc.alpha = 0.5;
            gtk_snapshot_append_layout(ctx->snapshot, self->drag_ghost_layout, &gc);
            gtk_snapshot_restore(ctx->snapshot);
        }
        GdkRGBA bc = self->drag_copy_mode ? (GdkRGBA){0.18, 0.76, 0.49, 1.0} : (GdkRGBA){1.0, 0.647, 0.0, 1.0};
        gtk_snapshot_append_border(ctx->snapshot, &GSK_ROUNDED_RECT_INIT(0, 0, (float)ctx->width, (float)ctx->height), (float[4]){1,1,1,1}, (GdkRGBA[4]){bc,bc,bc,bc});
    }

    if (self->show_right_margin) {
        PangoFontMetrics *m = pango_context_get_metrics(ctx->pango_ctx, self->font_desc, NULL);
        int cw = pango_font_metrics_get_approximate_char_width(m);
        pango_font_metrics_unref(m);
        double mx = ctx->text_start_x + (self->right_margin_position * pango_units_to_double(cw));
        GdkRGBA mc = self->color_text; mc.alpha = 0.03;
        float mw = (float)ctx->width - (float)mx;
        if (mw > 0) gtk_snapshot_append_color(ctx->snapshot, &mc, &GRAPHENE_RECT_INIT((float)mx, 0, mw, (float)ctx->height));
        GdkRGBA lc = self->color_text; lc.alpha = 0.06;
        gtk_snapshot_append_color(ctx->snapshot, &lc, &GRAPHENE_RECT_INIT((float)mx, 0, 1.0f, (float)ctx->height));
    }

    if (self->minimap_enabled) {
        editor_minimap_draw(self, ctx->snapshot, ctx->width - ctx->minimap_w, 0, ctx->minimap_w, ctx->height);
    }
}

void
editor_widget_snapshot(GtkWidget *widget, GtkSnapshot *snapshot)
{
    EditorWidget *self = EDITOR_WIDGET(widget);
    if (!self->doc || self->line_height <= 0) return;
    editor_widget_ensure_metrics(self);
    
    SnapshotRenderContext ctx;
    render_context_init(&ctx, self, snapshot);
    gtk_snapshot_push_clip(snapshot, &GRAPHENE_RECT_INIT(0, 0, (float)ctx.width, (float)ctx.height));
    
    draw_editor_background(&ctx);
    render_context_calculate_visible_range(&ctx);
    render_context_prepare_state(&ctx);

    double current_y_pos = -ctx.partial_y;
    size_t max_lines = get_visual_line_count(self);

    for (size_t visual_line_idx = ctx.start_line; visual_line_idx < max_lines && current_y_pos < ctx.height; ++visual_line_idx) {
        size_t phys_line = get_physical_line_index(self, visual_line_idx);
        if (phys_line == (size_t)-1) continue;

        double advance_h = 0;
        render_single_line(&ctx, phys_line, current_y_pos, &advance_h);
        current_y_pos += advance_h;
    }

    draw_overlays(&ctx);
    gtk_snapshot_pop(snapshot);
    render_context_clear(&ctx);
}
