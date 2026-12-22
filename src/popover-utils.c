#include "popover-utils.h"

static gboolean
unparent_idle(gpointer user_data)
{
    GtkWidget *popover = user_data;
    if (gtk_widget_get_parent(popover)) gtk_widget_unparent(popover);
    return G_SOURCE_REMOVE;
}

static void
on_popover_closed(GtkPopover *popover, gpointer user_data G_GNUC_UNUSED)
{
    /* A menu closes before it activates the chosen action, so wait a moment */
    g_idle_add_full(G_PRIORITY_LOW, unparent_idle, g_object_ref(popover), g_object_unref);
}

void
popover_destroy_on_close(GtkPopover *popover)
{
    g_signal_connect(popover, "closed", G_CALLBACK(on_popover_closed), NULL);
}
