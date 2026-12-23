#ifndef EDITOR_MINIMAP_H
#define EDITOR_MINIMAP_H

#include "editor-widget.h"
#include <gtk/gtk.h>

void editor_minimap_draw(EditorWidget *self, GtkSnapshot *snapshot, double x, double y, double w, double h);

/* Where everything in the map is, in pixels from the top of the widget. Drawing, clicking
 * and dragging all use this, so they cannot disagree. */
typedef struct {
    double row_h;      /* height of one text row in the map */
    double content_h;  /* height of the whole map */
    double scroll_y;   /* how far the map itself is scrolled */
    double lens_y;     /* the lens marks the part of the file in view */
    double lens_h;
    double max_scroll; /* largest value of the editor's vertical adjustment */
    double drag_ratio; /* editor pixels to scroll per pixel the lens moves */
    gboolean wrapped;  /* map rows are wrapped rows, placed by line_y_offsets */
} MinimapGeometry;

void editor_minimap_get_geometry(EditorWidget *self, double height, MinimapGeometry *geo);

/* Editor scroll value that centers the text shown at map position y */
double editor_minimap_scroll_for_y(EditorWidget *self, const MinimapGeometry *geo, double y);

#endif
