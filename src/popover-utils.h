#ifndef POPOVER_UTILS_H
#define POPOVER_UTILS_H

#include <gtk/gtk.h>

/* Unparent (and so destroy) a popover created for a single use once it has closed */
void popover_destroy_on_close(GtkPopover *popover);

#endif
