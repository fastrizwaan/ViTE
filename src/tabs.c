/*
 * tabs.c - What ViTE keeps for each tab, and what it adds to the AdwTabBar
 */
#include "tabs.h"
#include <glib/gi18n.h>

/* How narrow tabs get before the bar scrolls, without the padding in them. libadwaita stops at 118. */
#define MIN_WIDTH 79
#define LEAST_ROOM 40
/* How far a click on an arrow scrolls */
#define SCROLL_STEP 150.0

/* ---- The state of a tab ---- */

typedef struct {
    AdwTabView *view; /* the last one that it was in, weak */
    char *title;
    char *original_title;
    double progress;
    gboolean modified;
    gboolean loading;
    gboolean close_when_done;
    gboolean removing;
    TabOperation operation;
    GWeakRef active_dialog;
    GtkWidget *last_focused_child; /* the view that was used last, in a split tab, weak */
    GtkWidget *progress_bar;       /* in the tab, weak */
    GCancellable *cancellable;
} TabState;

static void
state_free(gpointer data)
{
    TabState *state = data;

    g_clear_weak_pointer(&state->view);
    g_clear_weak_pointer(&state->last_focused_child);
    g_clear_weak_pointer(&state->progress_bar);
    g_weak_ref_clear(&state->active_dialog);
    g_clear_object(&state->cancellable);
    g_free(state->title);
    g_free(state->original_title);
    g_free(state);
}

static TabState *
state_of(AdwTabPage *tab)
{
    TabState *state = g_object_get_data(G_OBJECT(tab), "tab-state");
    if (!state) {
        state = g_new0(TabState, 1);
        g_weak_ref_init(&state->active_dialog, NULL);
        g_object_set_data_full(G_OBJECT(tab), "tab-state", state, state_free);
    }
    return state;
}

static void
update_title(AdwTabPage *tab)
{
    TabState *state = state_of(tab);
    const char *title = state->title ? state->title : "";
    char *text = state->modified ? g_strdup_printf("● %s", title) : g_strdup(title);
    char *tooltip = g_markup_escape_text(title, -1);

    adw_tab_page_set_title(tab, text);
    adw_tab_page_set_tooltip(tab, tooltip);
    g_free(tooltip);
    g_free(text);
}

static void
update_progress_bar(AdwTabPage *tab)
{
    TabState *state = state_of(tab);
    if (!state->progress_bar) return;
    /* A replace has progress, but is not loading. */
    gtk_widget_set_visible(state->progress_bar, state->loading || (state->progress > 0.0 && state->progress < 1.0));
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(state->progress_bar), state->progress);
}

const char *
tab_get_title(AdwTabPage *tab)
{
    return state_of(tab)->title;
}

void
tab_set_title(AdwTabPage *tab, const char *title)
{
    TabState *state = state_of(tab);
    char *valid = g_utf8_make_valid(title, -1); /* before the free, as it may be the title that it has already */
    g_free(state->title);
    state->title = valid;
    update_title(tab);
}

gboolean
tab_is_active(AdwTabPage *tab)
{
    return adw_tab_page_get_selected(tab);
}

void
tab_set_modified(AdwTabPage *tab, gboolean modified)
{
    state_of(tab)->modified = modified;
    update_title(tab);
}

void
tab_remove(AdwTabPage *tab)
{
    TabState *state = state_of(tab);
    if (!state->view) return;
    state->removing = TRUE;
    adw_tab_view_close_page(state->view, tab);
}

void
tab_set_last_focused_child(AdwTabPage *tab, GtkWidget *child)
{
    g_set_weak_pointer(&state_of(tab)->last_focused_child, child);
}

GtkWidget *
tab_get_last_focused_child(AdwTabPage *tab)
{
    return state_of(tab)->last_focused_child;
}

static void
set_spinning(AdwTabPage *tab, gboolean loading)
{
    state_of(tab)->loading = loading;
    adw_tab_page_set_loading(tab, loading);
    update_progress_bar(tab);
}

void
tab_set_loading(AdwTabPage *tab, gboolean loading)
{
    TabState *state = state_of(tab);
    if (loading) state->progress = 0.0;
    else g_clear_object(&state->cancellable);
    set_spinning(tab, loading);
}

gboolean
tab_is_loading(AdwTabPage *tab)
{
    return state_of(tab)->loading;
}

void
tab_set_progress(AdwTabPage *tab, double progress)
{
    state_of(tab)->progress = CLAMP(progress, 0.0, 1.0);
    update_progress_bar(tab);
}

void
tab_set_cancellable(AdwTabPage *tab, GCancellable *cancellable)
{
    g_set_object(&state_of(tab)->cancellable, cancellable);
}

GCancellable *
tab_get_cancellable(AdwTabPage *tab)
{
    TabState *state = state_of(tab);
    if (!state->cancellable) state->cancellable = g_cancellable_new();
    return state->cancellable;
}

void
tab_cancel_load(AdwTabPage *tab)
{
    TabState *state = state_of(tab);
    if (state->cancellable) g_cancellable_cancel(state->cancellable);
}

void
tab_set_close_when_done(AdwTabPage *tab, gboolean close)
{
    state_of(tab)->close_when_done = close;
}

gboolean
tab_get_close_when_done(AdwTabPage *tab)
{
    return state_of(tab)->close_when_done;
}

void
tab_set_operation_type(AdwTabPage *tab, TabOperation type)
{
    TabState *state = state_of(tab);

    /* The title changes to that of the file, and back if it can't be loaded. */
    if (type == TAB_OP_LOADING && state->operation != TAB_OP_LOADING) {
        g_free(state->original_title);
        state->original_title = g_strdup(state->title);
    }
    if (type == TAB_OP_NONE) g_clear_pointer(&state->original_title, g_free);
    state->operation = type;
    set_spinning(tab, type != TAB_OP_NONE);
}

TabOperation
tab_get_operation_type(AdwTabPage *tab)
{
    return state_of(tab)->operation;
}

void
tab_set_active_dialog(AdwTabPage *tab, AdwAlertDialog *dialog)
{
    g_weak_ref_set(&state_of(tab)->active_dialog, dialog);
}

void
tab_close_active_dialog(AdwTabPage *tab)
{
    AdwAlertDialog *dialog = g_weak_ref_get(&state_of(tab)->active_dialog);
    if (dialog) {
        adw_dialog_close(ADW_DIALOG(dialog));
        g_object_unref(dialog);
    }
    tab_set_active_dialog(tab, NULL);
}

void
tab_restore_original_title(AdwTabPage *tab)
{
    TabState *state = state_of(tab);
    if (state->original_title) tab_set_title(tab, state->original_title);
}

GList *
tabs_list(AdwTabView *view)
{
    GList *tabs = NULL;
    for (int i = adw_tab_view_get_n_pages(view) - 1; i >= 0; i--) {
        tabs = g_list_prepend(tabs, adw_tab_view_get_nth_page(view, i));
    }
    return tabs;
}

/* ---- Closing, and moving to another window ---- */

static void return_focus_later(AdwTabView *view);

/* Gives the focus to the document of the selected tab, once there is no dialog */
static gboolean
return_focus(gpointer user_data)
{
    AdwTabView *view = ADW_TAB_VIEW(user_data);
    GtkRoot *root = gtk_widget_get_root(GTK_WIDGET(view));
    AdwTabPage *tab = adw_tab_view_get_selected_page(view);

    if (!root || !tab) return G_SOURCE_REMOVE;
    AdwDialog *dialog = ADW_IS_APPLICATION_WINDOW(root) ? adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(root)) : NULL;
    if (dialog) {
        g_signal_connect_object(dialog, "closed", G_CALLBACK(return_focus_later), view, G_CONNECT_SWAPPED);
        return G_SOURCE_REMOVE;
    }

    GtkWidget *child = adw_tab_page_get_child(tab);
    GtkWidget *focus = gtk_root_get_focus(root);
    if (!focus || !gtk_widget_is_ancestor(focus, child)) {
        GtkWidget *last = tab_get_last_focused_child(tab);
        gtk_widget_child_focus(last ? last : child, GTK_DIR_TAB_FORWARD);
    }
    return G_SOURCE_REMOVE;
}

static void
return_focus_later(AdwTabView *view)
{
    g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, return_focus, g_object_ref(view), g_object_unref);
}

static const TabFuncs *tab_funcs = NULL;

static void
on_close_response(AdwAlertDialog *dialog G_GNUC_UNUSED, const char *response, gpointer user_data)
{
    AdwTabPage *tab = ADW_TAB_PAGE(user_data);

    tab_set_active_dialog(tab, NULL);
    if (g_strcmp0(response, "cancel-close") == 0) {
        tab_set_close_when_done(tab, TRUE);
        tab_cancel_load(tab);
    } else if (g_strcmp0(response, "wait-close") == 0) {
        tab_set_close_when_done(tab, TRUE);
    } else if (g_strcmp0(response, "cancel-save") == 0 || g_strcmp0(response, "cancel-load") == 0) {
        tab_set_close_when_done(tab, FALSE);
        tab_cancel_load(tab);
    } else if (g_strcmp0(response, "continue") == 0) {
        tab_set_close_when_done(tab, FALSE);
    }
}

/* The user wants to close the tab: ask first while it is being loaded or saved */
static void
request_close(AdwTabPage *tab)
{
    TabState *state = state_of(tab);
    GtkRoot *root = gtk_widget_get_root(adw_tab_page_get_child(tab));

    if (!state->loading || !root) {
        tab_funcs->close(tab);
        return;
    }

    AdwAlertDialog *dialog;
    if (state->operation == TAB_OP_LOADING) {
        dialog = ADW_ALERT_DIALOG(adw_alert_dialog_new(_("Load in Progress"),
                                                       _("Choose how to proceed with the active operation.")));
        adw_alert_dialog_add_response(dialog, "cancel-close", _("Cancel & Close"));
        adw_alert_dialog_add_response(dialog, "cancel-load", _("Cancel Loading"));
        adw_alert_dialog_add_response(dialog, "continue", _("Continue Loading"));
    } else {
        dialog = ADW_ALERT_DIALOG(adw_alert_dialog_new(_("Save in Progress"),
                                                       _("Choose how to proceed with the active operation.")));
        adw_alert_dialog_add_response(dialog, "cancel-close", _("Cancel & Close"));
        adw_alert_dialog_add_response(dialog, "wait-close", _("Close after Save"));
        adw_alert_dialog_add_response(dialog, "cancel-save", _("Cancel Saving"));
        adw_alert_dialog_add_response(dialog, "continue", _("Continue Saving"));
    }
    adw_alert_dialog_set_response_appearance(dialog, "cancel-close", ADW_RESPONSE_DESTRUCTIVE);
    adw_alert_dialog_set_default_response(dialog, "continue");

    tab_set_active_dialog(tab, dialog); /* it closes when the operation ends */
    g_signal_connect_object(dialog, "response", G_CALLBACK(on_close_response), tab, 0);
    adw_alert_dialog_choose(dialog, GTK_WIDGET(root), NULL, NULL, NULL);
}

static gboolean
on_close_page(AdwTabView *view, AdwTabPage *tab, gpointer user_data G_GNUC_UNUSED)
{
    gboolean removing = state_of(tab)->removing;

    /* If not, then it is up to the user, and tab_remove follows. */
    adw_tab_view_close_page_finish(view, tab, removing);
    if (!removing) request_close(tab);
    return GDK_EVENT_STOP;
}

static void
on_page_attached(AdwTabView *view, AdwTabPage *tab, int position G_GNUC_UNUSED, gpointer user_data G_GNUC_UNUSED)
{
    TabState *state = state_of(tab);
    AdwTabView *before = state->view ? g_object_ref(state->view) : NULL;

    g_set_weak_pointer(&state->view, view);
    if (before && before != view) {
        tab_funcs->moved(tab, before, view);
        return_focus_later(view); /* a new window starts with it on a button */
    }
    g_clear_object(&before);
}

/* ---- The context menu ---- */

static void
on_setup_menu(AdwTabView *view, AdwTabPage *tab, GActionMap *actions)
{
    if (!tab) {
        /* The menu has closed, and leaves the focus on the bar. */
        return_focus_later(view);
        return;
    }

    int position = adw_tab_view_get_page_position(view, tab);
    int last = adw_tab_view_get_n_pages(view) - 1;
    const struct { const char *name; gboolean enabled; } states[] = {
        { "move-left", position > 0 }, { "close-left", position > 0 },
        { "move-right", position < last }, { "close-right", position < last },
        { "close-other", last > 0 },
    };
    for (guint i = 0; i < G_N_ELEMENTS(states); i++) {
        g_simple_action_set_enabled(G_SIMPLE_ACTION(g_action_map_lookup_action(actions, states[i].name)), states[i].enabled);
    }
    g_object_set_data_full(G_OBJECT(view), "menu-tab", g_object_ref(tab), g_object_unref);
}

static void
on_menu_action(GSimpleAction *action, GVariant *parameter G_GNUC_UNUSED, gpointer user_data)
{
    AdwTabView *view = ADW_TAB_VIEW(user_data);
    const char *name = g_action_get_name(G_ACTION(action));
    AdwTabPage *tab = g_object_steal_data(G_OBJECT(view), "menu-tab");
    if (!tab) return;

    GList *tabs = tabs_list(view);
    int position = g_list_index(tabs, tab), i = 0;
    if (position < 0) {
        /* It has closed meanwhile. */
    } else if (g_str_equal(name, "move-left")) {
        adw_tab_view_reorder_backward(view, tab);
    } else if (g_str_equal(name, "move-right")) {
        adw_tab_view_reorder_forward(view, tab);
    } else if (g_str_equal(name, "new-window")) {
        tab_funcs->move_to_new_window(tab);
    } else if (g_str_equal(name, "close")) {
        request_close(tab);
    } else {
        g_list_foreach(tabs, (GFunc)(void (*)(void))g_object_ref, NULL);
        for (GList *l = tabs; l != NULL; l = l->next, i++) {
            if (i == position) continue;
            if (g_str_equal(name, "close-left") && i > position) continue;
            if (g_str_equal(name, "close-right") && i < position) continue;
            tab_funcs->close(l->data);
        }
        g_list_foreach(tabs, (GFunc)(void (*)(void))g_object_unref, NULL);
    }
    g_list_free(tabs);
    g_object_unref(tab);
}

static void
add_menu(AdwTabBar *bar, AdwTabView *view)
{
    static const GActionEntry entries[] = {
        { .name = "move-left", .activate = on_menu_action }, { .name = "move-right", .activate = on_menu_action },
        { .name = "new-window", .activate = on_menu_action }, { .name = "close-left", .activate = on_menu_action },
        { .name = "close-right", .activate = on_menu_action }, { .name = "close-other", .activate = on_menu_action },
        { .name = "close", .activate = on_menu_action },
    };
    GSimpleActionGroup *actions = g_simple_action_group_new();
    g_action_map_add_action_entries(G_ACTION_MAP(actions), entries, G_N_ELEMENTS(entries), view);
    gtk_widget_insert_action_group(GTK_WIDGET(bar), "tab", G_ACTION_GROUP(actions));
    g_signal_connect_object(view, "setup-menu", G_CALLBACK(on_setup_menu), actions, 0);
    g_object_unref(actions);

    GMenu *menu = g_menu_new();
    GMenu *move = g_menu_new();
    g_menu_append(move, _("Move Left"), "tab.move-left");
    g_menu_append(move, _("Move Right"), "tab.move-right");
    g_menu_append_section(menu, NULL, G_MENU_MODEL(move));
    g_object_unref(move);

    GMenu *window = g_menu_new();
    g_menu_append(window, _("Move to New Window"), "tab.new-window");
    g_menu_append_section(menu, NULL, G_MENU_MODEL(window));
    g_object_unref(window);

    GMenu *close = g_menu_new();
    g_menu_append(close, _("Close Tabs to Left"), "tab.close-left");
    g_menu_append(close, _("Close Tabs to Right"), "tab.close-right");
    g_menu_append(close, _("Close Other Tabs"), "tab.close-other");
    g_menu_append(close, _("Close"), "tab.close");
    g_menu_append_section(menu, NULL, G_MENU_MODEL(close));
    g_object_unref(close);

    adw_tab_view_set_menu_model(view, G_MENU_MODEL(menu));
    g_object_unref(menu);
}

/* ---- The width of the tabs, and their progress bar ----
 *
 * libadwaita has no setting for how far tabs shrink: that is the natural width that they report, which is fixed. But a
 * layout manager comes before a widget's own layout, so they get one that reports less, and leaves the rest to them.
 * Should a later libadwaita build its tab bar in another way, then the tabs are not found and keep their usual width. */

#define TYPE_TAB_LAYOUT (tab_layout_get_type())
G_DECLARE_FINAL_TYPE(TabLayout, tab_layout, TAB, LAYOUT, GtkLayoutManager)
struct _TabLayout { GtkLayoutManager parent_instance; };
G_DEFINE_FINAL_TYPE(TabLayout, tab_layout, GTK_TYPE_LAYOUT_MANAGER)

static void
tab_layout_measure(GtkLayoutManager *manager G_GNUC_UNUSED, GtkWidget *widget, GtkOrientation orientation, int for_size,
                   int *minimum, int *natural, int *minimum_baseline, int *natural_baseline)
{
    /* What the widget does without a layout manager */
    GTK_WIDGET_GET_CLASS(widget)->measure(widget, orientation, for_size, minimum, natural, minimum_baseline, natural_baseline);
    if (orientation == GTK_ORIENTATION_HORIZONTAL && g_strcmp0(gtk_widget_get_css_name(widget), "tab") == 0) {
        *natural = MIN(*natural, MIN_WIDTH);
        *minimum = MIN(*minimum, *natural);
    }
}

static void
tab_layout_allocate(GtkLayoutManager *manager G_GNUC_UNUSED, GtkWidget *widget, int width, int height, int baseline)
{
    GtkWidget *progress = gtk_widget_get_last_child(widget);
    /* A tab that opens or closes is narrower for a moment, and its title would get a negative width. */
    gboolean is_tab = g_strcmp0(gtk_widget_get_css_name(widget), "tab") == 0;

    GTK_WIDGET_GET_CLASS(widget)->size_allocate(widget, is_tab ? MAX(width, LEAST_ROOM) : width, height, baseline);
    if (GTK_IS_PROGRESS_BAR(progress) && gtk_widget_should_layout(progress)) {
        int least_width, least_height;
        gtk_widget_measure(progress, GTK_ORIENTATION_HORIZONTAL, -1, &least_width, NULL, NULL, NULL);
        gtk_widget_measure(progress, GTK_ORIENTATION_VERTICAL, -1, &least_height, NULL, NULL, NULL);
        gtk_widget_size_allocate(progress,
                                 &(GtkAllocation) { 0, height - least_height, MAX(width, least_width), least_height }, -1);
    }
}

static void
tab_layout_class_init(TabLayoutClass *class)
{
    GTK_LAYOUT_MANAGER_CLASS(class)->measure = tab_layout_measure;
    GTK_LAYOUT_MANAGER_CLASS(class)->allocate = tab_layout_allocate;
}

static void
tab_layout_init(TabLayout *self G_GNUC_UNUSED)
{
}

static void
adopt_tab(GtkWidget *box)
{
    GtkWidget *widget = gtk_widget_get_first_child(box);
    AdwTabPage *tab = NULL;

    if (!widget || gtk_widget_get_layout_manager(widget)) return;
    gtk_widget_set_layout_manager(widget, g_object_new(TYPE_TAB_LAYOUT, NULL));
    /* A click on the selected tab would take the focus from the document, and what is typed next would be lost. */
    gtk_widget_set_can_focus(box, FALSE);

    if (g_object_class_find_property(G_OBJECT_GET_CLASS(widget), "page")) g_object_get(widget, "page", &tab, NULL);
    if (tab) {
        GtkWidget *progress = gtk_progress_bar_new();
        gtk_widget_add_css_class(progress, "tab-progress");
        gtk_widget_set_can_target(progress, FALSE);
        gtk_widget_insert_after(progress, box, widget);
        gtk_widget_set_layout_manager(box, g_object_new(TYPE_TAB_LAYOUT, NULL));
        g_set_weak_pointer(&state_of(tab)->progress_bar, progress);
        update_progress_bar(tab);
        g_object_unref(tab);
    }
}

/* The box of the tabs does not let the arrow keys through to its menu: the focus would leave the menu. */
static gboolean
on_menu_key_pressed(GtkEventControllerKey *controller, guint keyval, guint keycode G_GNUC_UNUSED,
                    GdkModifierType state G_GNUC_UNUSED, gpointer user_data G_GNUC_UNUSED)
{
    GtkWidget *menu = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(controller));

    if (keyval == GDK_KEY_Down || keyval == GDK_KEY_KP_Down) gtk_widget_child_focus(menu, GTK_DIR_DOWN);
    else if (keyval == GDK_KEY_Up || keyval == GDK_KEY_KP_Up) gtk_widget_child_focus(menu, GTK_DIR_UP);
    else return GDK_EVENT_PROPAGATE;
    return GDK_EVENT_STOP;
}

static void
adopt_menu(GtkWidget *menu)
{
    GtkEventController *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-pressed", G_CALLBACK(on_menu_key_pressed), NULL);
    gtk_widget_add_controller(menu, keys);
}

static void
on_tabs_changed(GListModel *tabs, guint position, guint removed G_GNUC_UNUSED, guint added, gpointer user_data G_GNUC_UNUSED)
{
    for (guint i = position; i < position + added; i++) {
        GtkWidget *child = g_list_model_get_item(tabs, i);
        if (!child) continue;
        if (g_strcmp0(gtk_widget_get_css_name(child), "tabboxchild") == 0) adopt_tab(child);
        else if (GTK_IS_POPOVER_MENU(child)) adopt_menu(child);
        g_object_unref(child);
    }
}

/* ---- The arrows, and the button for the list of tabs ---- */

typedef struct {
    AdwTabView *view;
    GtkAdjustment *position; /* how far the bar has scrolled */
    GtkWidget *previous, *next, *tabs_button;
} BarParts;

static void
parts_free(gpointer data)
{
    BarParts *parts = data;
    g_clear_object(&parts->view);
    g_clear_object(&parts->position);
    g_clear_object(&parts->previous);
    g_clear_object(&parts->next);
    g_clear_object(&parts->tabs_button);
    g_free(parts);
}

/* Finds the tabs and how far they are scrolled, which libadwaita keeps to itself. There is one box for those that are pinned, and one for the others. */
static void
find_tabs(GtkWidget *widget, BarParts *parts)
{
    if (GTK_IS_SCROLLED_WINDOW(widget) && !gtk_widget_has_css_class(widget, "pinned")) {
        g_set_object(&parts->position, gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(widget)));
    }
    if (g_strcmp0(gtk_widget_get_css_name(widget), "tabbox") == 0) {
        GListModel *tabs = gtk_widget_observe_children(widget);
        g_signal_connect(tabs, "items-changed", G_CALLBACK(on_tabs_changed), NULL);
        /* It reports changes for as long as someone has it. */
        g_object_set_data_full(G_OBJECT(widget), "tabs", tabs, g_object_unref);
        return;
    }
    for (GtkWidget *child = gtk_widget_get_first_child(widget); child; child = gtk_widget_get_next_sibling(child)) {
        find_tabs(child, parts);
    }
}

static gboolean
show_parts(gpointer user_data)
{
    AdwTabBar *bar = ADW_TAB_BAR(user_data);
    BarParts *parts = g_object_get_data(G_OBJECT(bar), "parts");
    if (!parts) return G_SOURCE_REMOVE;

    /* While it is hidden, the bar does not notice that the tabs fit again. */
    gboolean overflowing = adw_tab_view_get_n_pages(parts->view) > 1 && adw_tab_bar_get_is_overflowing(bar);
    gtk_widget_set_visible(parts->tabs_button, overflowing);
    gtk_widget_set_visible(parts->previous, overflowing);
    gtk_widget_set_visible(parts->next, overflowing);
    return G_SOURCE_REMOVE;
}

/* The bar reports this in the middle of a layout, when nothing may be shown or hidden. */
static void
on_overflow_changed(AdwTabBar *bar)
{
    g_idle_add_full(GTK_PRIORITY_RESIZE + 1, show_parts, g_object_ref(bar), g_object_unref);
}

static void
on_position_changed(GtkAdjustment *position, AdwTabBar *bar)
{
    BarParts *parts = g_object_get_data(G_OBJECT(bar), "parts");
    if (!parts) return;
    double value = gtk_adjustment_get_value(position);
    double last = gtk_adjustment_get_upper(position) - gtk_adjustment_get_page_size(position);
    gtk_widget_set_sensitive(parts->previous, value > gtk_adjustment_get_lower(position) + 0.5);
    gtk_widget_set_sensitive(parts->next, value < last - 0.5);
}

static void
on_arrow_clicked(GtkButton *button, AdwTabBar *bar)
{
    BarParts *parts = g_object_get_data(G_OBJECT(bar), "parts");
    double step = GTK_WIDGET(button) == parts->previous ? -SCROLL_STEP : SCROLL_STEP;
    if (parts->position) gtk_adjustment_set_value(parts->position, gtk_adjustment_get_value(parts->position) + step);
}

static GtkWidget *
create_arrow(AdwTabBar *bar, const char *icon_name, const char *tooltip)
{
    GtkWidget *button = gtk_button_new_from_icon_name(icon_name);
    gtk_widget_add_css_class(button, "tab-arrow");
    gtk_widget_set_tooltip_text(button, tooltip);
    gtk_widget_set_focus_on_click(button, FALSE);
    g_signal_connect_object(button, "clicked", G_CALLBACK(on_arrow_clicked), bar, 0);
    return g_object_ref_sink(button);
}

static void
on_pressed(GtkGestureClick *gesture, int n_press, double x, double y, gpointer user_data G_GNUC_UNUSED)
{
    GtkWidget *bar = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(gesture));
    GtkWidget *widget = gtk_widget_pick(bar, x, y, GTK_PICK_DEFAULT);

    /* A double click maximizes the window, but only next to the tabs. */
    while (n_press > 1 && widget && widget != bar) {
        if (GTK_IS_BUTTON(widget) || g_strcmp0(gtk_widget_get_css_name(widget), "tab") == 0) {
            gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
            return;
        }
        widget = gtk_widget_get_parent(widget);
    }
}

static void
load_css(void)
{
    static gboolean loaded = FALSE;
    if (loaded) return;
    loaded = TRUE;

    GtkCssProvider *provider = gtk_css_provider_new();
    gtk_css_provider_load_from_string(provider,
        ".tab-progress, .tab-progress trough, .tab-progress progress { min-width: 0; min-height: 2px; }"
        ".tab-progress trough { background: transparent; }"
        /* Lower than libadwaita has it, to leave more room for the document. */
        "tabbar tabbox { padding-top: 0; padding-bottom: 0; min-height: 32px; }"
        "tabbar tab { min-height: 24px; }"
        "tabbar tabbox > separator { margin-top: 8px; margin-bottom: 8px; }"
        /* The arrows are narrow, and up to the edge of the window. */
        "tabbar .start-action, tabbar .end-action { padding: 0; }"
        ".tab-arrow { min-width: 26px; min-height: 32px; padding: 0; margin: 0; border-radius: 4px; background: none; opacity: 0.7; }"
        ".tab-arrow:hover { background: alpha(currentColor, 0.1); opacity: 1; }"
        ".tab-arrow:active { background: alpha(currentColor, 0.16); }"
        ".tab-arrow:disabled { opacity: 0.3; }");
    gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(provider),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(provider);
}

void
tabs_setup(AdwTabBar *bar, AdwTabView *view, GtkWidget *tabs_button, const TabFuncs *funcs)
{
    BarParts *parts = g_new0(BarParts, 1);

    tab_funcs = funcs;
    load_css();
    adw_tab_view_set_shortcuts(view, ADW_TAB_VIEW_SHORTCUT_NONE); /* those of the window are enough */
    g_signal_connect(view, "close-page", G_CALLBACK(on_close_page), NULL);
    g_signal_connect(view, "page-attached", G_CALLBACK(on_page_attached), NULL);
    add_menu(bar, view);

    adw_tab_bar_set_view(bar, view);
    find_tabs(GTK_WIDGET(bar), parts);
    parts->view = g_object_ref(view);
    parts->tabs_button = g_object_ref(tabs_button);
    parts->previous = create_arrow(bar, "go-previous-symbolic", _("Scroll Left"));
    parts->next = create_arrow(bar, "go-next-symbolic", _("Scroll Right"));
    g_object_set_data_full(G_OBJECT(bar), "parts", parts, parts_free);
    adw_tab_bar_set_start_action_widget(bar, parts->previous);
    adw_tab_bar_set_end_action_widget(bar, parts->next);
    if (parts->position) {
        g_signal_connect_object(parts->position, "changed", G_CALLBACK(on_position_changed), bar, 0);
        g_signal_connect_object(parts->position, "value-changed", G_CALLBACK(on_position_changed), bar, 0);
    }
    show_parts(bar);
    g_signal_connect(bar, "notify::is-overflowing", G_CALLBACK(on_overflow_changed), NULL);
    g_signal_connect_object(view, "notify::n-pages", G_CALLBACK(on_overflow_changed), bar, G_CONNECT_SWAPPED);

    GtkGesture *click = gtk_gesture_click_new();
    g_signal_connect(click, "pressed", G_CALLBACK(on_pressed), NULL);
    gtk_widget_add_controller(GTK_WIDGET(bar), GTK_EVENT_CONTROLLER(click));
}
