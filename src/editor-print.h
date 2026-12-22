#pragma once

#include "editor-widget.h"

G_BEGIN_DECLS

gboolean editor_print_run(EditorWidget *self, GtkPrintOperation *op, GtkPrintOperationAction action, GError **error);
void editor_print_start(EditorWidget *self);

G_END_DECLS
