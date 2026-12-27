#pragma once

#include <adwaita.h>

G_BEGIN_DECLS

/* A tab is an AdwTabPage, and its child has the views of the document. This is what ViTE keeps for each of them, and what
   it adds to the AdwTabBar. */

typedef enum {
    TAB_OP_NONE,
    TAB_OP_LOADING,
    TAB_OP_SAVING
} TabOperation;

typedef struct {
    void (*close)(AdwTabPage *tab);              /* asks about unsaved changes first */
    void (*move_to_new_window)(AdwTabPage *tab);
    void (*moved)(AdwTabPage *tab, AdwTabView *from, AdwTabView *to); /* to another window */
} TabFuncs;

/* tabs_button is shown while there are more tabs than fit. */
void tabs_setup(AdwTabBar *bar, AdwTabView *view, GtkWidget *tabs_button, const TabFuncs *funcs);
/* In their order. Free the list with g_list_free. */
GList *tabs_list(AdwTabView *view);

const char *tab_get_title(AdwTabPage *tab);
void tab_set_title(AdwTabPage *tab, const char *title);
gboolean tab_is_active(AdwTabPage *tab);
void tab_set_modified(AdwTabPage *tab, gboolean modified);
/* Closes the tab without asking. */
void tab_remove(AdwTabPage *tab);

void tab_set_last_focused_child(AdwTabPage *tab, GtkWidget *child);
GtkWidget *tab_get_last_focused_child(AdwTabPage *tab);

void tab_set_loading(AdwTabPage *tab, gboolean loading);
gboolean tab_is_loading(AdwTabPage *tab);
void tab_set_progress(AdwTabPage *tab, double progress);
void tab_set_cancellable(AdwTabPage *tab, GCancellable *cancellable);
GCancellable *tab_get_cancellable(AdwTabPage *tab);
void tab_cancel_load(AdwTabPage *tab);
void tab_set_close_when_done(AdwTabPage *tab, gboolean close);
gboolean tab_get_close_when_done(AdwTabPage *tab);
void tab_set_operation_type(AdwTabPage *tab, TabOperation type);
TabOperation tab_get_operation_type(AdwTabPage *tab);

void tab_set_active_dialog(AdwTabPage *tab, AdwAlertDialog *dialog);
void tab_close_active_dialog(AdwTabPage *tab);
void tab_restore_original_title(AdwTabPage *tab);

G_END_DECLS
