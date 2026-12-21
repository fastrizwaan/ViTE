#include "editor-internal.h"
#include <math.h>

#ifndef MAX_PANGO_LINE_LEN
#define MAX_PANGO_LINE_LEN 10485760
#endif

/* Max line width calculation helper */
typedef struct {
    size_t max_len_bytes;
} MaxWidthCalcState;

static void
calculate_max_line_len_cb(size_t len, void *user_data)
{
    MaxWidthCalcState *state = (MaxWidthCalcState*)user_data;
    if (len > state->max_len_bytes) {
        state->max_len_bytes = len;
    }
}


static double
calculate_total_content_height(EditorWidget *self, int widget_width, int widget_height G_GNUC_UNUSED)
{
    size_t total_lines = get_visual_line_count(self);
    double content_height = 0;

    if (!self->wrap_lines || total_lines == 0 || widget_width <= 0) {
        /* Simple calculation for no-wrap mode, empty doc, or unallocated width */
        content_height = (double)total_lines * self->line_height + self->padding_top * 2;
        
        if (self->line_y_offsets) {
             g_array_set_size(self->line_y_offsets, 0);
        }
    } else {
        /* Accurate calculation for wrapped lines */
        double text_start_x = get_effective_gutter_width(self) + self->padding_left;
        
        double minimap_w = 0;
        if (self->minimap_enabled) {
            minimap_w = self->minimap_width;
            if (minimap_w > (double)widget_width / 2.0) minimap_w = (double)widget_width / 2.0;
        }
        
        /* Use active_right_padding instead of hardcoded 20.0 */
        double wrap_width = (double)widget_width - text_start_x - (double)self->active_right_padding - minimap_w;
        
        if (wrap_width < 50.0) wrap_width = 50.0;
        
        /* Estimate chars per line using cached char width */
        double cw = (self->cached_char_width > 1.0) ? self->cached_char_width : 8.0;
        int chars_per_line = (int)(wrap_width / cw);
        if (chars_per_line < 1) chars_per_line = 1;

        g_array_set_size(self->line_y_offsets, 0);
        if (total_lines <= 1500) {
            /* Lightweight O(N) full scan: reuse a single PangoLayout and just swap
             * text per line.  Skips syntax highlighting and per-line object creation.
             * Gives exact Pango-measured wrap heights + per-line y-offsets. */
            PangoContext *pango_ctx = gtk_widget_get_pango_context(GTK_WIDGET(self));
            PangoLayout *measure_layout = pango_layout_new(pango_ctx);
            pango_layout_set_font_description(measure_layout, self->font_desc);
            pango_layout_set_width(measure_layout, (int)(wrap_width * PANGO_SCALE));
            pango_layout_set_wrap(measure_layout, PANGO_WRAP_WORD_CHAR);
            
            if (self->tab_width > 0) {
                PangoFontMetrics *metrics = pango_context_get_metrics(pango_ctx, self->font_desc, NULL);
                int char_w = pango_font_metrics_get_approximate_char_width(metrics);
                pango_font_metrics_unref(metrics);
                PangoTabArray *tabs = pango_tab_array_new(1, FALSE);
                pango_tab_array_set_tab(tabs, 0, PANGO_TAB_LEFT, char_w * self->tab_width);
                pango_layout_set_tabs(measure_layout, tabs);
                pango_tab_array_free(tabs);
            }
            
            double current_y = 0;
            
            for (size_t i = 0; i < total_lines; i++) {
                size_t phys_idx = get_physical_line_index(self, i);
                if (phys_idx == (size_t)-1) {
                    g_array_append_val(self->line_y_offsets, current_y);
                    current_y += self->line_height;
                    continue;
                }
                
                g_array_append_val(self->line_y_offsets, current_y);
                
                size_t line_len_bytes = document_get_line_length(self->doc, phys_idx);
                
                /* Fast path: if the line byte length scaled by max tab expansion cannot exceed chars_per_line,
                 * it is physically impossible for it to wrap. Skip Pango measurement completely! */
                int tab_w = self->tab_width > 0 ? self->tab_width : 4;
                if (chars_per_line > 0 && (size_t)line_len_bytes * (size_t)tab_w <= (size_t)chars_per_line) {
                    current_y += self->line_height;
                    continue;
                }
                
                if (line_len_bytes > 1048576) {
                    size_t visual_lines = 1;
                    if (chars_per_line > 0) {
                        size_t bytes_per_char = 1;
                        /* The buffer is always UTF-8 (other encodings are converted on load),
                           so the file's on-disk encoding does not change the byte width. */
                        size_t bytes_per_line = (size_t)chars_per_line * bytes_per_char;
                        visual_lines = (line_len_bytes + bytes_per_line - 1) / bytes_per_line;
                    }
                    current_y += (double)(visual_lines > 0 ? visual_lines : 1) * self->line_height;
                } else {
                    size_t fetched_len = 0;
                    char *text = document_get_line_truncated(self->doc, phys_idx, &fetched_len, 1048576, NULL);
                    if (text) {
                        if (fetched_len > 0 && !g_utf8_validate(text, fetched_len, NULL)) {
                            char *safe_text = g_utf8_make_valid(text, fetched_len);
                            g_free(text);
                            text = safe_text;
                            fetched_len = strlen(text);
                        }
                        while (fetched_len > 0 && (text[fetched_len-1] == '\n' || text[fetched_len-1] == '\r'))
                            fetched_len--;
                        
                        /* Fast path 2: calculate visual column upper bound with tabs.
                         * If it fits within chars_per_line, it cannot wrap; skip Pango measurement. */
                        size_t max_visual_cols = fetched_len;
                        if (tab_w > 1) {
                            for (size_t k = 0; k < fetched_len; k++) {
                                if (text[k] == '\t') max_visual_cols += (size_t)(tab_w - 1);
                            }
                        }
                        if (chars_per_line > 0 && max_visual_cols <= (size_t)chars_per_line) {
                            current_y += self->line_height;
                            g_free(text);
                            continue;
                        }

                        pango_layout_set_text(measure_layout, text, (int)fetched_len);
                        
                        PangoRectangle logical;
                        pango_layout_get_extents(measure_layout, NULL, &logical);
                        double h = (double)logical.height / PANGO_SCALE;
                        if (h < self->line_height) h = self->line_height;
                        current_y += h;
                        
                        g_free(text);
                    } else {
                        current_y += self->line_height;
                    }
                }
            }
            
            g_object_unref(measure_layout);
            
            g_array_append_val(self->line_y_offsets, current_y);
            self->avg_visual_lines = (total_lines > 0) ? (current_y / ((double)total_lines * self->line_height)) : 1.0;
            content_height = current_y + self->padding_top * 2;
            
        } else {
            /* Large file: sampling approach: Take 1st 500 lines, find longest lines as average */
            PangoContext *pango_ctx = gtk_widget_get_pango_context(GTK_WIDGET(self));
            PangoLayout *measure_layout = pango_layout_new(pango_ctx);
            pango_layout_set_font_description(measure_layout, self->font_desc);
            pango_layout_set_width(measure_layout, (int)(wrap_width * PANGO_SCALE));
            pango_layout_set_wrap(measure_layout, PANGO_WRAP_WORD_CHAR);
            
            /* Sample up to 100 lines evenly spread across the file */
            int sample_target = 100;
            if (sample_target > (int)total_lines) sample_target = (int)total_lines;
            size_t step = (total_lines > (size_t)sample_target) ? (total_lines / (size_t)sample_target) : 1;
            
            double total_sample_height = 0;
            int actual_samples = 0;
            
            for (int i = 0; i < sample_target; i++) {
                size_t phys_idx = (size_t)i * step + (size_t)(i % 7);
                if (phys_idx >= total_lines) phys_idx = total_lines - 1;
                phys_idx = get_physical_line_index(self, phys_idx);
                if (phys_idx == (size_t)-1) continue;
                
                size_t line_len_bytes = document_get_line_length(self->doc, phys_idx);
                
                /* Fast path 1: if line fits within chars_per_line, it cannot wrap */
                if (chars_per_line > 0 && line_len_bytes <= (size_t)chars_per_line) {
                    total_sample_height += self->line_height;
                    actual_samples++;
                    continue;
                }
                
                if (line_len_bytes > 1048576) {
                    size_t visual_lines = 1;
                    if (chars_per_line > 0) {
                        size_t bytes_per_char = 1;
                        /* The buffer is always UTF-8 (other encodings are converted on load),
                           so the file's on-disk encoding does not change the byte width. */
                        size_t bytes_per_line = (size_t)chars_per_line * bytes_per_char;
                        visual_lines = (line_len_bytes + bytes_per_line - 1) / bytes_per_line;
                    }
                    total_sample_height += (double)visual_lines * self->line_height;
                    actual_samples++;
                } else {
                    size_t fetched_len = 0;
                    char *text = document_get_line_truncated(self->doc, phys_idx, &fetched_len, 65536, NULL);
                    if (text) {
                        if (fetched_len > 0 && !g_utf8_validate(text, fetched_len, NULL)) {
                            char *safe_text = g_utf8_make_valid(text, fetched_len);
                            g_free(text);
                            text = safe_text;
                            fetched_len = strlen(text);
                        }
                        while (fetched_len > 0 && (text[fetched_len-1] == '\n' || text[fetched_len-1] == '\r'))
                            fetched_len--;
                        
                        /* Fast path 2: visual column upper bound with tabs */
                        int tab_w = self->tab_width > 0 ? self->tab_width : 4;
                        size_t max_visual_cols = fetched_len;
                        if (tab_w > 1) {
                            for (size_t k = 0; k < fetched_len; k++) {
                                if (text[k] == '\t') max_visual_cols += (size_t)(tab_w - 1);
                            }
                        }
                        if (chars_per_line > 0 && max_visual_cols <= (size_t)chars_per_line) {
                            total_sample_height += self->line_height;
                            actual_samples++;
                            g_free(text);
                            continue;
                        }
                        
                        pango_layout_set_text(measure_layout, text, (int)fetched_len);
                        PangoRectangle logical;
                        pango_layout_get_extents(measure_layout, NULL, &logical);
                        double h = (double)logical.height / PANGO_SCALE;
                        if (h < self->line_height) h = self->line_height;
                        total_sample_height += h;
                        actual_samples++;
                        g_free(text);
                    }
                }
            }
            
            g_object_unref(measure_layout);
            
            double avg_height = (actual_samples > 0) ? (total_sample_height / actual_samples) : self->line_height;
            self->avg_visual_lines = avg_height / self->line_height;

            /* Compute bottom anchor to anchor end-of-file and prevent overscroll blank void */
            double target_h = (double)widget_height - (double)self->padding_top * 2.0;
            if (target_h < self->line_height) target_h = self->line_height;
            double accum_h = 0;
            size_t curr = total_lines - 1;
            size_t b_start = 0;
            double b_partial = 0.0;
            gboolean found = FALSE;

            while (curr > 0 && accum_h < target_h) {
                size_t phys_line = get_physical_line_index(self, curr);
                size_t line_len = (phys_line != (size_t)-1 && self->doc) ? document_get_line_length(self->doc, phys_line) : 0;
                size_t rows = 1;
                if (self->wrap_lines && line_len > (size_t)chars_per_line) {
                    rows = (line_len + chars_per_line - 1) / chars_per_line;
                }
                double lh = (double)rows * self->line_height;
                if (accum_h + lh >= target_h) {
                    b_start = curr;
                    b_partial = (accum_h + lh) - target_h;
                    found = TRUE;
                    break;
                }
                accum_h += lh;
                curr--;
            }
            if (!found) {
                b_start = 0;
                b_partial = 0.0;
            }
            self->bottom_start_line = b_start;
            self->bottom_partial_y = b_partial;

            size_t b_rows = 1;
            if (b_start < total_lines) {
                size_t phys_line = get_physical_line_index(self, b_start);
                if (phys_line != (size_t)-1 && self->doc) {
                    size_t line_len = document_get_line_length(self->doc, phys_line);
                    if (line_len > (size_t)chars_per_line) {
                        b_rows = (line_len + chars_per_line - 1) / chars_per_line;
                    }
                }
            }
            double b_frac = (b_rows > 0) ? (b_partial / ((double)b_rows * self->line_height)) : 0.0;
            if (b_frac > 0.999) b_frac = 0.999;
            double effective_line_h = avg_height;
            double bottom_virtual_y = ((double)b_start + b_frac) * effective_line_h;
            self->bottom_virtual_y = bottom_virtual_y;

            content_height = bottom_virtual_y + (double)widget_height;
        }
    }
    
    return content_height;
}

void
editor_widget_update_adjustments(EditorWidget *self, int widget_width, int widget_height)
{
    if (!self->vadjustment || !self->doc) return;
    
    /* If called with -1, use current. Use STABLE width from parent to avoid scrollbar flip-flop. */
    if (widget_width < 0) widget_width = get_stable_width(self);
    if (widget_height < 0) widget_height = gtk_widget_get_height(GTK_WIDGET(self));

    editor_widget_ensure_metrics(self);

    size_t total_lines = get_visual_line_count(self);

    /* Dynamic Margin Pass: If content height without wrapping already exceeds widget_height,
     * scrollbar is guaranteed to be needed. Start with active_right_padding = 20 directly
     * to avoid an expensive redundant Pass 1! */
    if ((double)total_lines * self->line_height > (double)widget_height ||
        (self->wrap_lines && (self->active_right_padding == 20 || (self->vadjustment && gtk_adjustment_get_upper(self->vadjustment) > (double)widget_height)))) {
        self->active_right_padding = 20;
    } else {
        self->active_right_padding = 0;
    }
    double content_height = calculate_total_content_height(self, widget_width, widget_height);
    
    /* Only if we assumed 0 padding and it turned out scrollbar is needed, re-calculate */
    if (self->active_right_padding == 0 && content_height > (double)widget_height) {
        self->active_right_padding = 20;
        content_height = calculate_total_content_height(self, widget_width, widget_height);
    }
    
    /* Remove overscroll to prevent scrollbar from appearing when content fits */
    double upper = MAX(content_height, (double)widget_height);

    gtk_adjustment_configure(self->vadjustment,
                             gtk_adjustment_get_value(self->vadjustment),
                             0,
                             upper,
                             self->line_height,      /* step */
                             (double)widget_height,          /* page */
                             (double)widget_height);         /* page_size */

    /* Horizontal Adjustment */
    double content_width = 0;
    
    if (self->wrap_lines) {
        content_width = (double)widget_width;
    } else {
        size_t total_lines = get_visual_line_count(self);
        if (total_lines < 50000) {
            MaxWidthCalcState mw_state = {0};
            document_foreach_line(self->doc, calculate_max_line_len_cb, &mw_state);
            
            double gutter = get_effective_gutter_width(self);
            content_width = (double)mw_state.max_len_bytes * self->cached_char_width + gutter + self->padding_left * 2 + 50;
        } else {
            content_width = (double)widget_width * 2.0; 
        }
    }
    
    if (content_width < (double)widget_width) content_width = (double)widget_width;

    if (self->hadjustment) {
        gtk_adjustment_configure(self->hadjustment,
                                 gtk_adjustment_get_value(self->hadjustment),
                                 0,
                                 content_width,
                                 self->cached_char_width, /* step */
                                 (double)widget_width,           /* page */
                                 (double)widget_width);          /* page_size */
    }
}

void
scroll_to_cursor(EditorWidget *self)
{
    /* Keep it simple for now, relies on update_adjustments to set ranges */
    /* And we might not have a good way to know exact pixel Y of cursor without layout */
    /* Assuming "ensure visible" logic is needed here */
    
    EditorCursor *cur = editor_widget_get_primary_cursor(self);
    if (!cur || !self->vadjustment) return;
    
    size_t phys_line_idx = document_get_line_of_offset(self->doc, cur->cursor_offset);
    size_t line_start_offset = document_get_offset_of_line(self->doc, phys_line_idx);
    size_t offset_in_line = (cur->cursor_offset >= line_start_offset)
        ? (cur->cursor_offset - line_start_offset)
        : 0;
        
    size_t vis_line_idx = phys_line_idx;
    editor_widget_get_visual_line_for_physical(self, phys_line_idx, &vis_line_idx);
    
    /* Find visual Y */
    double y = 0;
    if (self->line_y_offsets && vis_line_idx < self->line_y_offsets->len) {
        y = g_array_index(self->line_y_offsets, double, vis_line_idx);
    } else {
        /* Fallback for large files where offsets aren't cached: use average */
        if (self->wrap_lines && self->avg_visual_lines > 1.0) {
            y = (double)vis_line_idx * self->avg_visual_lines * self->line_height;
        } else {
            y = (double)vis_line_idx * self->line_height;
        }
    }

    /* If wrapping, adjust y to the cursor's visual row within the line. */
    if (self->wrap_lines) {
        int widget_width = get_stable_width(self);
        double text_start_x = get_effective_gutter_width(self) + self->padding_left;
        double minimap_w = 0;
        if (self->minimap_enabled) {
            minimap_w = self->minimap_width;
            if (minimap_w > (double)widget_width / 2.0) minimap_w = (double)widget_width / 2.0;
        }
        double wrap_width = (double)widget_width - text_start_x - (double)self->active_right_padding - minimap_w;
        if (wrap_width < 50.0) wrap_width = 50.0;
        double cw = (self->cached_char_width > 1.0) ? self->cached_char_width : 8.0;
        int chars_per_line = (int)(wrap_width / cw);
        if (chars_per_line < 1) chars_per_line = 1;
        
        if (offset_in_line >= (size_t)chars_per_line) {
            size_t bytes_per_char = 1;
            /* The buffer is always UTF-8 (other encodings are converted on load),
               so the file's on-disk encoding does not change the byte width. */
            
            size_t bytes_per_line = (size_t)chars_per_line * bytes_per_char;
            size_t row = offset_in_line / bytes_per_line;
            size_t line_len = document_get_line_length(self->doc, phys_line_idx);
            size_t full_rows = (line_len + bytes_per_line - 1) / bytes_per_line;
            if (full_rows > 0 && row >= full_rows) {
                row = full_rows - 1;
            }
            y += (double)row * self->line_height;
        }
    }
    
    double page_size = gtk_adjustment_get_page_size(self->vadjustment);
    double value = gtk_adjustment_get_value(self->vadjustment);
    
    double cursor_top = y + (double)self->padding_top;
    double cursor_bottom = cursor_top + self->line_height;
    
    if (cursor_top + 0.5 < value) {
        double new_val = (cursor_top <= (double)self->padding_top) ? 0 : cursor_top;
        gtk_adjustment_set_value(self->vadjustment, new_val);
    } else if (cursor_bottom > value + page_size + 0.5) {
        double upper = gtk_adjustment_get_upper(self->vadjustment);
        double max_val = upper - page_size;
        if (max_val < 0) max_val = 0;
        double new_val = cursor_bottom - page_size;
        if (new_val > max_val) new_val = max_val;
        gtk_adjustment_set_value(self->vadjustment, new_val);
    }
    /* Else visible */
}

void
scroll_to_cursor_centered(EditorWidget *self)
{
    EditorCursor *cur = editor_widget_get_primary_cursor(self);
    if (!cur || !self->vadjustment) return;
    
    size_t phys_line_idx = document_get_line_of_offset(self->doc, cur->cursor_offset);
    size_t line_start_offset = document_get_offset_of_line(self->doc, phys_line_idx);
    size_t offset_in_line = (cur->cursor_offset >= line_start_offset)
        ? (cur->cursor_offset - line_start_offset)
        : 0;
        
    size_t vis_line_idx = phys_line_idx;
    editor_widget_get_visual_line_for_physical(self, phys_line_idx, &vis_line_idx);
    
    double y = 0;
    if (self->line_y_offsets && vis_line_idx < self->line_y_offsets->len) {
        y = g_array_index(self->line_y_offsets, double, vis_line_idx);
    } else {
        /* Fallback for large files where offsets aren't cached: use average */
        if (self->wrap_lines && self->avg_visual_lines > 1.0) {
            y = (double)vis_line_idx * self->avg_visual_lines * self->line_height;
        } else {
            y = (double)vis_line_idx * self->line_height;
        }
    }

    /* If wrapping, adjust y to the cursor's visual row within the line. */
    if (self->wrap_lines) {
        int widget_width = get_stable_width(self);
        double text_start_x = get_effective_gutter_width(self) + self->padding_left;
        double minimap_w = 0;
        if (self->minimap_enabled) {
            minimap_w = self->minimap_width;
            if (minimap_w > (double)widget_width / 2.0) minimap_w = (double)widget_width / 2.0;
        }
        double wrap_width = (double)widget_width - text_start_x - (double)self->active_right_padding - minimap_w;
        if (wrap_width < 50.0) wrap_width = 50.0;
        double cw = (self->cached_char_width > 1.0) ? self->cached_char_width : 8.0;
        int chars_per_line = (int)(wrap_width / cw);
        if (chars_per_line < 1) chars_per_line = 1;
        
        if (offset_in_line >= (size_t)chars_per_line) {
            size_t bytes_per_char = 1;
            /* The buffer is always UTF-8 (other encodings are converted on load),
               so the file's on-disk encoding does not change the byte width. */
            
            size_t bytes_per_line = (size_t)chars_per_line * bytes_per_char;
            size_t row = offset_in_line / bytes_per_line;
            size_t line_len = document_get_line_length(self->doc, phys_line_idx);
            size_t full_rows = (line_len + bytes_per_line - 1) / bytes_per_line;
            if (full_rows > 0 && row >= full_rows) {
                row = full_rows - 1;
            }
            y += (double)row * self->line_height;
        }
    }
    
    double page_size = gtk_adjustment_get_page_size(self->vadjustment);
    
    double centered_y = y + (double)self->padding_top - (page_size / 2.0) + (self->line_height / 2.0);
    double upper = gtk_adjustment_get_upper(self->vadjustment) - page_size;
    if (upper < 0) upper = 0;
    
    centered_y = CLAMP(centered_y, 0, upper);
    gtk_adjustment_set_value(self->vadjustment, centered_y);
}

void
editor_widget_scroll_to_cursor(EditorWidget *self)
{
    scroll_to_cursor(self);
}

/* Estimated number of wrapped rows of a visual line, used when exact per-line
 * offsets are not available (large files). Must match the estimate used by
 * editor_widget_calculate_visible_line_info(). */
#define MEASURED_ROWS_MAX_LINE_LEN (256 * 1024)

static size_t
estimated_rows_for_line(EditorWidget *self, size_t vis_line, int widget_width)
{
    if (!self->wrap_lines || !self->doc || vis_line >= get_visual_line_count(self)) return 1;
    size_t phys_line = get_physical_line_index(self, vis_line);
    if (phys_line == (size_t)-1) return 1;
    size_t line_len = document_get_line_length(self->doc, phys_line);
    int avail = widget_width - (int)(get_effective_gutter_width(self) + self->padding_left) - self->active_right_padding - (int)(self->minimap_enabled ? self->minimap_width : 0);
    double cw = (self->cached_char_width > 1.0) ? self->cached_char_width : 8.0;
    int chars_per_line = (avail > 50 && cw > 0) ? (int)((double)avail / cw) : 80;
    if (chars_per_line < 1) chars_per_line = 1;
    if (line_len <= (size_t)chars_per_line) return 1;

    /* For normal-sized lines the renderer wraps with Pango (word wrap, real glyph
       widths), so measure the same way; a bytes/width estimate is off for word-wrapped
       text (too few rows) and for multi-byte text (too many). Small cache so one
       scroll step or frame does not lay out the same line repeatedly. */
    if (line_len <= MEASURED_ROWS_MAX_LINE_LEN) {
        static struct { EditorWidget *w; Document *doc; size_t line; uint64_t version; int width; size_t rows; } cache[8];
        static guint next_slot = 0;
        uint64_t version = document_get_version(self->doc);
        for (guint i = 0; i < G_N_ELEMENTS(cache); i++) {
            if (cache[i].w == self && cache[i].doc == self->doc && cache[i].line == phys_line && cache[i].version == version && cache[i].width == widget_width) {
                return cache[i].rows;
            }
        }
        char *text = NULL; size_t len = 0;
        PangoLayout *layout = create_pango_layout_for_line(self, phys_line, &text, &len);
        if (layout) {
            int n = pango_layout_get_line_count(layout);
            g_object_unref(layout);
            g_free(text);
            size_t rows = (n > 0) ? (size_t)n : 1;
            guint slot = next_slot++ % G_N_ELEMENTS(cache);
            cache[slot].w = self;
            cache[slot].doc = self->doc;
            cache[slot].line = phys_line;
            cache[slot].version = version;
            cache[slot].width = widget_width;
            cache[slot].rows = rows;
            return rows;
        }
    }
    return (line_len + chars_per_line - 1) / chars_per_line;
}

/* Wheel scrolling in wrapped mode without exact offsets: the adjustment maps to
 * logical lines (scaled by the average wrap factor), so a fixed pixel step
 * skipped long wrapped lines entirely. Step by visual rows instead. */
static gboolean
scroll_by_visual_rows(EditorWidget *self, double rows_delta)
{
    int width = gtk_widget_get_width(GTK_WIDGET(self));
    size_t max_lines = get_visual_line_count(self);
    if (max_lines == 0 || self->line_height <= 0) return FALSE;

    double total = rows_delta + self->scroll_row_remainder;
    long whole = (long)total; /* truncates toward zero */
    self->scroll_row_remainder = total - (double)whole;
    if (whole == 0) return TRUE;

    double current = gtk_adjustment_get_value(self->vadjustment);
    double upper = gtk_adjustment_get_upper(self->vadjustment);
    double page = gtk_adjustment_get_page_size(self->vadjustment);
    double max_scroll = MAX(0.0, upper - page);

    size_t line = 0;
    double partial_y = 0.0;
    editor_widget_calculate_visible_line_info(self, current, width, gtk_widget_get_height(GTK_WIDGET(self)), &line, &partial_y);
    long row = (long)(partial_y / self->line_height + 0.5);

    row += whole;
    while (row < 0) {
        if (line == 0) { row = 0; break; }
        line--;
        row += (long)estimated_rows_for_line(self, line, width);
    }
    for (;;) {
        long rows = (long)estimated_rows_for_line(self, line, width);
        if (row < rows) break;
        if (line + 1 >= max_lines) { row = rows - 1; break; }
        row -= rows;
        line++;
    }

    double effective_line_h = self->line_height;
    if (self->avg_visual_lines > 1.0) effective_line_h = self->line_height * self->avg_visual_lines;

    double new_val;
    if (line == 0 && row == 0) {
        new_val = 0.0;
    } else {
        size_t rows = estimated_rows_for_line(self, line, width);
        double line_pos = (double)line + ((double)row + 0.5) / (double)rows;
        new_val = (double)self->padding_top + line_pos * effective_line_h;
    }
    new_val = CLAMP(new_val, 0, max_scroll);
    /* The row mapping is an estimate (the bottom of the document is anchored
       separately). If it would not move in the wheel's direction, fall back to the
       plain pixel step so the view can never get stuck. */
    if ((whole > 0 && new_val <= current) || (whole < 0 && new_val >= current)) {
        new_val = CLAMP(current + (double)whole * self->line_height, 0, max_scroll);
    }

    gtk_adjustment_set_value(self->vadjustment, new_val);
    gtk_widget_queue_draw(GTK_WIDGET(self));
    return TRUE;
}

gboolean
editor_on_scroll(GtkEventControllerScroll *controller G_GNUC_UNUSED, double dx G_GNUC_UNUSED, double dy, gpointer user_data)
{
    EditorWidget *self = EDITOR_WIDGET(user_data);
    
    if (!self->vadjustment) return GDK_EVENT_PROPAGATE;
    
    double current = gtk_adjustment_get_value(self->vadjustment);
    double upper = gtk_adjustment_get_upper(self->vadjustment);
    double page = gtk_adjustment_get_page_size(self->vadjustment);
    
    if (self->wrap_lines && !(self->line_y_offsets && self->line_y_offsets->len > 0)) {
        if (scroll_by_visual_rows(self, dy * 4)) return GDK_EVENT_STOP;
    }

    double step = self->line_height * 4; /* Scroll 4 lines per wheel tick */
    
    double new_val = current + (dy * step);
    new_val = CLAMP(new_val, 0, upper - page);
    
    gtk_adjustment_set_value(self->vadjustment, new_val);
    gtk_widget_queue_draw(GTK_WIDGET(self));
    
    return GDK_EVENT_STOP; 
}

gboolean
editor_resize_idle_cb(gpointer user_data)
{
    EditorWidget *self = EDITOR_WIDGET(user_data);
    self->idle_resize_id = 0;
    
    /* Pass -1, -1 to use current size */
    editor_widget_update_adjustments(self, -1, -1);
    
    return G_SOURCE_REMOVE;
}

gboolean
autoscroll_tick(gpointer user_data)
{
    EditorWidget *self = EDITOR_WIDGET(user_data);
    
    if (!self->vadjustment || self->autoscroll_direction == 0) {
        self->autoscroll_timer_id = 0;
        return G_SOURCE_REMOVE;
    }
    
    self->autoscroll_tick_count++;
    
    double current_val = gtk_adjustment_get_value(self->vadjustment);
    double upper = gtk_adjustment_get_upper(self->vadjustment);
    double page_size = gtk_adjustment_get_page_size(self->vadjustment);
    
    double scale = 1.0;
    size_t top_line = (size_t)(current_val / self->line_height);
    size_t phys_top = get_physical_line_index(self, top_line);
    if (phys_top != (size_t)-1 && phys_top < document_get_line_count(self->doc)) {
        char *text = NULL;
        size_t len;
        PangoLayout *layout = create_pango_layout_for_line(self, phys_top, &text, &len);
        if (layout) {
            int h;
            pango_layout_get_pixel_size(layout, NULL, &h);
            double real_h = (double)h;
            if (real_h > self->line_height) {
                scale = self->line_height / real_h;
            }
            g_object_unref(layout);
            g_free(text);
        }
    }
    
    double new_val = current_val + (self->autoscroll_direction * self->autoscroll_speed * scale);
    new_val = CLAMP(new_val, 0, upper - page_size);
    
    if (new_val != current_val) {
        gtk_adjustment_set_value(self->vadjustment, new_val);
    } else {
        stop_autoscroll(self);
        return G_SOURCE_REMOVE;
    }
    
    if (self->autoscroll_tick_count % 15 == 0) {
        if (self->is_dnd_active) {
            /* Update drop offset based on new scroll position */
            size_t drop_off;
            editor_widget_get_offset_at_point(self, self->drag_x, self->drag_y, &drop_off);
            
            EditorCursor *primary = editor_widget_get_primary_cursor(self);
            size_t sel_start = MIN(primary->cursor_offset, primary->selection_anchor);
            size_t sel_end = MAX(primary->cursor_offset, primary->selection_anchor);
            
            if (drop_off >= sel_start && drop_off < sel_end) {
                self->drag_drop_offset = (size_t)-1;
            } else {
                self->drag_drop_offset = drop_off;
            }
        } else {
             size_t off;
             editor_widget_get_offset_at_point(self, self->drag_x, self->drag_y, &off);
             update_selection_extension(self, off);
        }
    }
    
    gtk_widget_queue_draw(GTK_WIDGET(self));
    
    return G_SOURCE_CONTINUE;
}

void
stop_autoscroll(EditorWidget *self)
{
    if (self->autoscroll_timer_id) {
        g_source_remove(self->autoscroll_timer_id);
        self->autoscroll_timer_id = 0;
    }
    self->autoscroll_direction = 0;
    self->autoscroll_speed = 0;
}

void
start_autoscroll(EditorWidget *self, int direction, double speed)
{
    self->autoscroll_direction = direction;
    self->autoscroll_speed = speed;
    self->autoscroll_tick_count = 0;
    
    if (!self->autoscroll_timer_id) {
        self->autoscroll_timer_id = g_timeout_add(16, autoscroll_tick, self);
    }
}

void
editor_widget_scrollable_init(GtkScrollableInterface *iface G_GNUC_UNUSED)
{
}

GtkAdjustment *
editor_widget_get_vadjustment(EditorWidget *self)
{
    g_return_val_if_fail(EDITOR_IS_WIDGET(self), NULL);
    return self->vadjustment;
}

void
editor_widget_scroll_to_line(EditorWidget *self, size_t line)
{
    if (!self->doc) return;

    size_t total_lines = document_get_line_count(self->doc);
    if (line >= total_lines) {
        if (total_lines > 0) line = total_lines - 1;
        else line = 0;
    }

    double target_y = 0;
    editor_widget_ensure_metrics(self);

    size_t vis_line_idx = line;
    editor_widget_get_visual_line_for_physical(self, line, &vis_line_idx);

    if (self->wrap_lines && total_lines > 50000) {
        target_y = (double)vis_line_idx * self->avg_visual_lines * self->line_height;
    } else {
        editor_widget_update_adjustments(self, -1, -1);

        if (self->line_y_offsets && vis_line_idx < self->line_y_offsets->len) {
            target_y = g_array_index(self->line_y_offsets, double, vis_line_idx);
        } else {
            target_y = (double)vis_line_idx * self->line_height;
        }
    }

    /* Ensure the line is visible in the viewport with proper positioning */
    if (self->vadjustment) {
        double page_size = gtk_adjustment_get_page_size(self->vadjustment);
        
        /* Calculate the ideal position to center the line in the viewport */
        double centered_y = target_y - (page_size / 2.0) + (self->line_height / 2.0);
        
        /* Clamp to valid range */
        double upper = gtk_adjustment_get_upper(self->vadjustment) - page_size;
        if (upper < 0) upper = 0;
        
        centered_y = CLAMP(centered_y, 0, upper);
        
        gtk_adjustment_set_value(self->vadjustment, centered_y);
    }

    /* Move cursor to start of line */
    size_t line_start_offset = document_get_offset_of_line(self->doc, line);

    if (self->cursors) {
        g_array_set_size(self->cursors, 0);
        EditorCursor c;
        c.cursor_offset = line_start_offset;
        c.selection_anchor = line_start_offset;
        c.target_x = -1;
        g_array_append_val(self->cursors, c);
    }

    gtk_widget_queue_draw(GTK_WIDGET(self));
}

void
editor_widget_calculate_visible_line_info(EditorWidget *self,
                                          double scroll_y,
                                          int widget_width,
                                          int widget_height G_GNUC_UNUSED,
                                          size_t *out_start_line,
                                          double *out_partial_y)
{
    size_t max_lines = get_visual_line_count(self);
    size_t start_line = 0;
    double partial_y = 0.0;
    
    if (max_lines == 0) {
        if (out_start_line) *out_start_line = 0;
        if (out_partial_y) *out_partial_y = 0.0;
        return;
    }
    
    if (self->line_y_offsets && self->line_y_offsets->len > 0) {
        double *offsets = (double*)self->line_y_offsets->data;
        size_t low = 0;
        size_t high = self->line_y_offsets->len - 1;
        
        while (low < high) {
            size_t mid = low + (high - low + 1) / 2;
            if (offsets[mid] <= scroll_y) {
                low = mid;
            } else {
                high = mid - 1;
            }
        }
        start_line = low;
        if (start_line >= max_lines && max_lines > 0) start_line = max_lines - 1;
        partial_y = scroll_y - offsets[start_line];
    } else {
        double max_scroll = 0;
        if (self->vadjustment) {
            double upper = gtk_adjustment_get_upper(self->vadjustment);
            double page = gtk_adjustment_get_page_size(self->vadjustment);
            max_scroll = upper - page;
        }
        
        double effective_line_h = self->line_height;
        if (self->wrap_lines && self->avg_visual_lines > 1.0) {
            effective_line_h = self->line_height * self->avg_visual_lines;
        }
        if (effective_line_h < 1.0) effective_line_h = (self->line_height > 1.0) ? self->line_height : 20.0;
        
        /* If at or near the very bottom of the document, anchor the view to the end */
        if (max_scroll > 0 && scroll_y >= max_scroll - 0.5 && self->bottom_start_line > 0) {
            start_line = self->bottom_start_line;
            partial_y = self->bottom_partial_y;
        } else {
            double line_pos = (scroll_y <= (double)self->padding_top) 
                ? 0.0 
                : (scroll_y - (double)self->padding_top) / effective_line_h;
                
            start_line = (size_t)line_pos;
            if (start_line >= max_lines) start_line = max_lines - 1;
            
            double frac = line_pos - (double)start_line;
            if (frac < 0.0) frac = 0.0;
            else if (frac >= 1.0) frac = 0.999;
            
            /* Sub-line scrolling within start_line according to its actual rows */
            size_t rows = estimated_rows_for_line(self, start_line, widget_width);
            size_t row_idx = (size_t)(frac * (double)rows);
            if (row_idx >= rows) row_idx = rows - 1;
            partial_y = (double)row_idx * self->line_height;

            /* Safety clamp against scrolling past bottom anchor */
            if (self->bottom_start_line > 0 && max_lines > 1) {
                if (start_line > self->bottom_start_line ||
                    (start_line == self->bottom_start_line && partial_y > self->bottom_partial_y)) {
                    start_line = self->bottom_start_line;
                    partial_y = self->bottom_partial_y;
                }
            }
        }
    }
    
    if (out_start_line) *out_start_line = start_line;
    if (out_partial_y) *out_partial_y = partial_y;
}

void
editor_widget_get_visible_line_range(EditorWidget *self, size_t *start, size_t *end)
{
    g_return_if_fail(EDITOR_IS_WIDGET(self));
    
    if (!self->vadjustment || self->line_height <= 0) {
        if (start) *start = 0;
        if (end) *end = 0;
        return;
    }
    
    double val = gtk_adjustment_get_value(self->vadjustment);
    double page_size = gtk_adjustment_get_page_size(self->vadjustment);
    int width = get_stable_width(self);
    int height = gtk_widget_get_height(GTK_WIDGET(self));
    
    size_t s = 0;
    double partial_y = 0;
    editor_widget_calculate_visible_line_info(self, val, width, height, &s, &partial_y);
    
    size_t lines_visible = (size_t)(page_size / self->line_height) + 15;
    size_t e = s + lines_visible;
    size_t total = get_visual_line_count(self);
    if (s > total) s = total;
    if (e > total) e = total;
    
    if (start) *start = s;
    if (end) *end = e;
}

void
editor_widget_get_visible_offset_range(EditorWidget *self, size_t *start_offset, size_t *end_offset)
{
    g_return_if_fail(EDITOR_IS_WIDGET(self));
    
    size_t start_line, end_line;
    editor_widget_get_visible_line_range(self, &start_line, &end_line);
    
    if (!self->doc) {
        if (start_offset) *start_offset = 0;
        if (end_offset) *end_offset = 0;
        return;
    }
    
    if (start_offset) {
        size_t phys_start = get_physical_line_index(self, start_line);
        if (phys_start == (size_t)-1) phys_start = 0;
        *start_offset = document_get_offset_of_line(self->doc, phys_start);
    }
    if (end_offset) {
        size_t phys_end = get_physical_line_index(self, end_line);
        if (phys_end == (size_t)-1) phys_end = document_get_line_count(self->doc);
        *end_offset = document_get_offset_of_line(self->doc, phys_end);
    }
}
