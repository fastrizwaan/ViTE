#include "theme-manager.h"
#include <glib/gi18n.h>
#include <adwaita.h>
#include <json-glib/json-glib.h>
#include <glib/gstdio.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "editor-widget.h"

/* --- Static State --- */
static GPtrArray *all_themes = NULL;  /* ViteTheme*; complete only if all_themes_loaded */
static gboolean all_themes_loaded = FALSE;
static ViteTheme *current_theme = NULL;
static ViteTheme *override_theme = NULL; /* replaces current_theme while printing */
static GtkCssProvider *current_css_provider = NULL;
static guint64 theme_revision = 0;

typedef struct {
    gulong id;
    ThemeManagerChangedCallback callback;
    gpointer user_data;
    GDestroyNotify destroy;
} ThemeChangedListener;

static GPtrArray *theme_changed_listeners = NULL; /* ThemeChangedListener* */
static gulong next_theme_listener_id = 1;

static void
theme_changed_listener_free(gpointer data)
{
    ThemeChangedListener *listener = data;
    if (!listener) return;
    if (listener->destroy) listener->destroy(listener->user_data);
    g_free(listener);
}

static void
notify_theme_changed_listeners(void)
{
    if (!theme_changed_listeners) return;

    /* Backwards, because a listener may remove itself */
    for (guint i = theme_changed_listeners->len; i-- > 0; ) {
        ThemeChangedListener *listener = g_ptr_array_index(theme_changed_listeners, i);
        if (listener && listener->callback) {
            listener->callback(current_theme, listener->user_data);
        }
    }
}

/* Check if a theme is a built-in default that should use native Adwaita colors */
static gboolean
is_default_theme(const char *name)
{
    return (g_strcmp0(name, "Default Dark") == 0 ||
            g_strcmp0(name, "Default Light") == 0 ||
            g_strcmp0(name, "Default") == 0);
}

/* --- Built-in Default Palettes --- */

/* Prepare a palette for being filled (again): optional UI colors are marked as unset
 * and syntax colors cleared, so nothing of a previous palette is left over */
static void
reset_palette(ViteTheme *theme)
{
    GdkRGBA *optional[] = {
        &theme->window_bg, &theme->window_fg,
        &theme->popover_bg, &theme->popover_fg,
        &theme->border_color, &theme->hover_bg, &theme->dim_fg, &theme->accent_bg,
        &theme->card_bg, &theme->card_fg,
        &theme->dialog_bg, &theme->dialog_fg,
        &theme->dialog_titlebar_bg, &theme->dialog_titlebar_fg,
        &theme->entry_bg, &theme->entry_fg, &theme->entry_border,
        &theme->entry_active_bg, &theme->entry_active_fg, &theme->entry_active_border,
    };
    for (guint i = 0; i < G_N_ELEMENTS(optional); i++) {
        *optional[i] = (GdkRGBA){0, 0, 0, -1.0};
    }

    memset(theme->syntax, 0, sizeof(theme->syntax));
    memset(theme->syntax_style, 0, sizeof(theme->syntax_style));
    memset(theme->has_style_set, 0, sizeof(theme->has_style_set));
}

static void
set_default_dark_theme(ViteTheme *theme)
{
    reset_palette(theme);

    /* Default Adwaita Dark */
    gdk_rgba_parse(&theme->editor_bg, "#1e1e1e");
    gdk_rgba_parse(&theme->editor_fg, "#ffffff");
    gdk_rgba_parse(&theme->gutter_bg, "#1e1e1e");
    gdk_rgba_parse(&theme->gutter_fg, "#77767b");
    gdk_rgba_parse(&theme->gutter_active_fg, "#ffffff");
    gdk_rgba_parse(&theme->line_highlight, "#ffffff10"); /* Use some alpha for highlight */
    gdk_rgba_parse(&theme->selection, "#3584e450");
    gdk_rgba_parse(&theme->cursor_color, "#ffffff");
    gdk_rgba_parse(&theme->find_match, "#e5a50a4d");
    gdk_rgba_parse(&theme->find_match_highlight, "#e5a50a80");

    gdk_rgba_parse(&theme->tab_active_bg, "#23272e");
    gdk_rgba_parse(&theme->tab_active_fg, "#abb2bf");
    gdk_rgba_parse(&theme->tab_inactive_bg, "#16191d");
    gdk_rgba_parse(&theme->tab_inactive_fg, "#667187");
    gdk_rgba_parse(&theme->tab_border, "#101216");

    gdk_rgba_parse(&theme->titlebar_bg, "#16191d");
    gdk_rgba_parse(&theme->titlebar_fg, "#abb2bf");
    gdk_rgba_parse(&theme->statusbar_bg, "#16191d");
    gdk_rgba_parse(&theme->statusbar_fg, "#abb2bf");

    gdk_rgba_parse(&theme->scrollbar_bg, "#4e566680");
    gdk_rgba_parse(&theme->scrollbar_hover, "#5a637580");
    gdk_rgba_parse(&theme->scrollbar_active, "#747d9180");

    /* Syntax Colors */
    pango_color_parse(&theme->syntax[COLOR_KEYWORD], "#c678dd");
    pango_color_parse(&theme->syntax[COLOR_BUILTIN], "#56b6c2");
    pango_color_parse(&theme->syntax[COLOR_STRING], "#98c379");
    pango_color_parse(&theme->syntax[COLOR_COMMENT], "#5c6370");
    pango_color_parse(&theme->syntax[COLOR_NUMBER], "#d19a66");
    pango_color_parse(&theme->syntax[COLOR_FUNCTION], "#61afef");
    pango_color_parse(&theme->syntax[COLOR_TYPE], "#e5c07b");
    pango_color_parse(&theme->syntax[COLOR_DECORATOR], "#56b6c2");
    pango_color_parse(&theme->syntax[COLOR_VARIABLE], "#e06c75");
    pango_color_parse(&theme->syntax[COLOR_MEMBER], "#abb2bf");
    pango_color_parse(&theme->syntax[COLOR_CONSTANT], "#d19a66");
    pango_color_parse(&theme->syntax[COLOR_TAG], "#e06c75");
    pango_color_parse(&theme->syntax[COLOR_OPERATOR], "#56b6c2");
    pango_color_parse(&theme->syntax[COLOR_PUNCTUATION], "#abb2bf");
    pango_color_parse(&theme->syntax[COLOR_ATTRIBUTE], "#d19a66");
    pango_color_parse(&theme->syntax[COLOR_PARAM], "#d19a66");
    pango_color_parse(&theme->syntax[COLOR_PROPERTY], "#e06c75");
    pango_color_parse(&theme->syntax[COLOR_PREPROC], "#c678dd");
    pango_color_parse(&theme->syntax[COLOR_LOGICAL], "#56b6c2");

    pango_color_parse(&theme->syntax[COLOR_BRACKET_1], "#ffd700");
    pango_color_parse(&theme->syntax[COLOR_BRACKET_2], "#da70d6");
    pango_color_parse(&theme->syntax[COLOR_BRACKET_3], "#87cefa");
    pango_color_parse(&theme->syntax[COLOR_BRACKET_4], "#ffd700");
    pango_color_parse(&theme->syntax[COLOR_BRACKET_5], "#da70d6");
    pango_color_parse(&theme->syntax[COLOR_BRACKET_6], "#87cefa");
    pango_color_parse(&theme->syntax[COLOR_BRACKET_UNMATCHED], "#ff1111");

    theme->is_dark = TRUE;
}

static PangoColor
rgba_to_pango(const GdkRGBA *c)
{
    return (PangoColor){ (guint16)lround(c->red * 65535), (guint16)lround(c->green * 65535), (guint16)lround(c->blue * 65535) };
}

static double
relative_luminance(const GdkRGBA *c)
{
    double v[3] = { c->red, c->green, c->blue };
    for (int i = 0; i < 3; i++) {
        v[i] = v[i] <= 0.04045 ? v[i] / 12.92 : pow((v[i] + 0.055) / 1.055, 2.4);
    }
    return 0.2126 * v[0] + 0.7152 * v[1] + 0.0722 * v[2];
}

/* WCAG contrast ratio, from 1 to 21 */
static double
contrast_ratio(const GdkRGBA *a, const GdkRGBA *b)
{
    double la = relative_luminance(a), lb = relative_luminance(b);
    return (MAX(la, lb) + 0.05) / (MIN(la, lb) + 0.05);
}

/* Shift a color towards fg until it is readable as text on bg */
static GdkRGBA
ensure_readable(GdkRGBA color, const GdkRGBA *bg, const GdkRGBA *fg)
{
    for (int i = 0; i < 10 && contrast_ratio(&color, bg) < 3.0; i++) {
        color.red   += (fg->red   - color.red)   * 0.2f;
        color.green += (fg->green - color.green) * 0.2f;
        color.blue  += (fg->blue  - color.blue)  * 0.2f;
    }
    return color;
}

/* The foreground of some themes can hardly be told from the background. Everything is
 * written in it, so it is corrected, and with it the syntax colors that are the same.
 * Other colors are left alone, faint comments for example may be intended. */
static void
fix_unreadable_foreground(ViteTheme *theme)
{
    const GdkRGBA white = {1, 1, 1, 1}, black = {0, 0, 0, 1};
    const GdkRGBA *bg = &theme->editor_bg;
    if (contrast_ratio(&theme->editor_fg, bg) >= 3.0) return;

    GdkRGBA old_fg = theme->editor_fg;
    gboolean to_white = contrast_ratio(&white, bg) > contrast_ratio(&black, bg);
    theme->editor_fg = ensure_readable(old_fg, bg, to_white ? &white : &black);
    if (gdk_rgba_equal(&theme->gutter_active_fg, &old_fg)) theme->gutter_active_fg = theme->editor_fg;

    PangoColor from = rgba_to_pango(&old_fg);
    PangoColor to = rgba_to_pango(&theme->editor_fg);
    for (int i = 0; i < COLOR_SLOT_COUNT; i++) {
        if (memcmp(&theme->syntax[i], &from, sizeof(from)) == 0) theme->syntax[i] = to;
        for (int lang = 0; lang < VITE_LANG_COUNT; lang++) {
            if (memcmp(&theme->syntax_lang[lang][i], &from, sizeof(from)) == 0) theme->syntax_lang[lang][i] = to;
        }
    }
}

/* --- Scope Matching Helpers --- */

typedef enum {
    SCOPE_PRIMARY,  /* the scope the slot stands for */
    SCOPE_ALIAS,    /* a related scope, only used if there is no rule for a primary one */
    SCOPE_MARKDOWN, /* only applies to Markdown */
    SCOPE_JSON      /* only applies to JSON */
} ScopeKind;

typedef struct {
    const char *scope;
    ViteColorSlot slot;
    ScopeKind kind;
} ScopeMapping;

/* Every rule is tried on all of these; the best match for a slot wins */
static const ScopeMapping scope_map[] = {
    { "keyword.operator.logical",        COLOR_LOGICAL,         SCOPE_PRIMARY },
    { "keyword.operator.comparison",     COLOR_LOGICAL,         SCOPE_PRIMARY },
    { "keyword.operator",                COLOR_OPERATOR,        SCOPE_PRIMARY },
    { "keyword.control.directive",       COLOR_PREPROC,         SCOPE_PRIMARY },
    { "keyword.control.import",          COLOR_PREPROC,         SCOPE_PRIMARY },
    { "keyword.control.from",            COLOR_PREPROC,         SCOPE_PRIMARY },
    { "keyword.control.as",              COLOR_PREPROC,         SCOPE_PRIMARY },
    { "keyword.control.flow",            COLOR_KEYWORD_CONTROL, SCOPE_PRIMARY },
    { "keyword.control",                 COLOR_KEYWORD_CONTROL, SCOPE_PRIMARY },
    { "keyword.function",                COLOR_KEYWORD_CONTROL, SCOPE_ALIAS },
    { "keyword.other.unit",              COLOR_NUMBER,          SCOPE_ALIAS },
    { "keyword",                         COLOR_KEYWORD,         SCOPE_PRIMARY },
    { "storage.type.function",           COLOR_KEYWORD_CONTROL, SCOPE_ALIAS },
    { "storage.type.class",              COLOR_KEYWORD_CONTROL, SCOPE_ALIAS },
    { "storage.type",                    COLOR_STORAGE,         SCOPE_PRIMARY },
    { "storage.modifier",                COLOR_STORAGE,         SCOPE_PRIMARY },
    { "storage",                         COLOR_STORAGE,         SCOPE_PRIMARY },
    { "constant.numeric",                COLOR_NUMBER,          SCOPE_PRIMARY },
    { "constant.language",               COLOR_CONSTANT_LANG,   SCOPE_PRIMARY },
    { "constant.character.escape",       COLOR_BUILTIN,         SCOPE_PRIMARY },
    { "constant.other.color",            COLOR_BUILTIN,         SCOPE_ALIAS },
    { "constant.other.symbol",           COLOR_BUILTIN,         SCOPE_ALIAS },
    { "constant.variable",               COLOR_NUMBER,          SCOPE_ALIAS },
    { "constant",                        COLOR_CONSTANT,        SCOPE_PRIMARY },
    { "variable.parameter",              COLOR_PARAM,           SCOPE_PRIMARY },
    { "variable.interpolation",          COLOR_VARIABLE,        SCOPE_ALIAS },
    { "variable.other.readwrite.alias",  COLOR_VARIABLE,        SCOPE_PRIMARY },
    { "variable.other.readwrite",        COLOR_VARIABLE,        SCOPE_PRIMARY },
    { "variable.other.property",         COLOR_PROPERTY,        SCOPE_PRIMARY },
    { "variable.other.member",           COLOR_MEMBER,          SCOPE_PRIMARY },
    { "variable",                        COLOR_VARIABLE,        SCOPE_PRIMARY },
    { "string.regexp",                   COLOR_BUILTIN,         SCOPE_ALIAS },
    { "string",                          COLOR_STRING,          SCOPE_PRIMARY },
    { "comment",                         COLOR_COMMENT,         SCOPE_PRIMARY },
    { "entity.name.function",            COLOR_FUNCTION,        SCOPE_PRIMARY },
    { "entity.name.type",                COLOR_TYPE,            SCOPE_PRIMARY },
    { "entity.name.class",               COLOR_TYPE,            SCOPE_PRIMARY },
    { "entity.name.tag",                 COLOR_TAG,             SCOPE_PRIMARY },
    { "entity.name.section",             COLOR_FUNCTION,        SCOPE_ALIAS },
    { "entity.other.attribute-name",     COLOR_ATTRIBUTE,       SCOPE_PRIMARY },
    { "entity.other.inherited-class",    COLOR_TYPE,            SCOPE_ALIAS },
    { "support.class",                   COLOR_TYPE,            SCOPE_PRIMARY },
    { "support.type.property-name",      COLOR_VARIABLE,        SCOPE_JSON }, /* keys */
    { "support.type",                    COLOR_BUILTIN,         SCOPE_ALIAS },
    { "support.function.any-method",     COLOR_FUNCTION,        SCOPE_PRIMARY },
    { "support.function.builtin",        COLOR_BUILTIN,         SCOPE_PRIMARY },
    { "support.function.magic",          COLOR_BUILTIN,         SCOPE_PRIMARY },
    { "support.function",                COLOR_BUILTIN,         SCOPE_PRIMARY },
    { "meta.preprocessor",               COLOR_PREPROC,         SCOPE_PRIMARY },
    { "meta.class",                      COLOR_TYPE,            SCOPE_ALIAS },
    { "markup.heading",                  COLOR_KEYWORD,         SCOPE_MARKDOWN },
    { "markup.bold",                     COLOR_TYPE,            SCOPE_MARKDOWN },
    /* Not mapped: punctuation.definition.comment and .string color the delimiters of comments
     * and strings like their content, that must not spread to all punctuation */
    { "punctuation.separator",           COLOR_PUNCTUATION,     SCOPE_PRIMARY },
    { "punctuation.definition",          COLOR_PUNCTUATION,     SCOPE_PRIMARY },
    { "punctuation.terminator",          COLOR_PUNCTUATION,     SCOPE_PRIMARY },
    { "punctuation.accessor",            COLOR_PUNCTUATION,     SCOPE_PRIMARY },
    { "punctuation.section",             COLOR_PUNCTUATION,     SCOPE_PRIMARY },
    { "punctuation",                     COLOR_PUNCTUATION,     SCOPE_PRIMARY },
    { NULL, 0, SCOPE_PRIMARY }
};

/* An accent has to stand out: selections and the buttons of many themes are just a
 * slightly different gray, a switch in that color looks as if it was off */
static gboolean
is_vivid(const GdkRGBA *c, const GdkRGBA *bg)
{
    float max = MAX(c->red, MAX(c->green, c->blue));
    float min = MIN(c->red, MIN(c->green, c->blue));
    return c->alpha > 0.5 && max - min >= 0.25 && contrast_ratio(c, bg) >= 2.0;
}

/* The accent color of a theme that does not name one: the first vivid color of its
 * widgets or else of its syntax colors. Grayscale themes get their foreground. */
static GdkRGBA
pick_accent(const ViteTheme *theme, const GdkRGBA *candidates, int n_candidates)
{
    for (int i = 0; i < n_candidates; i++) {
        if (is_vivid(&candidates[i], &theme->editor_bg)) return candidates[i];
    }
    static const ViteColorSlot slots[] = { COLOR_FUNCTION, COLOR_KEYWORD, COLOR_TYPE, COLOR_STRING, COLOR_NUMBER };
    for (guint i = 0; i < G_N_ELEMENTS(slots); i++) {
        const PangoColor *p = &theme->syntax[slots[i]];
        GdkRGBA c = { p->red / 65535.f, p->green / 65535.f, p->blue / 65535.f, 1.f };
        if (is_vivid(&c, &theme->editor_bg)) return c;
    }
    return theme->editor_fg;
}

/* What the rules say about one mapped scope. Colors and font styles are independent,
 * a rule may set only one of them; the most specific rule wins for each.
 * A score is 0 if there was no rule. */
typedef struct {
    PangoColor color;
    guint8 style;
    int color_score;
    int style_score;
    int color_order; /* which rule it was, the last one wins if the scores are equal */
    int style_order;
    int color_specificity; /* to compare common rules with those of a language */
    int style_specificity;
} ScopeResult;

typedef struct {
    ScopeResult results[VITE_LANG_COUNT][G_N_ELEMENTS(scope_map)]; /* LANG_NONE: common rules */
    int n_rules;
} RuleSet;

/* The scope that decides about a slot: the one with the best color rule, or if there is
 * none, with the best style rule. The style is taken from the same scope, otherwise
 * numbers would get the font style of "keyword" by way of "keyword.other.unit". */
static const ScopeResult *
find_best_scope(const RuleSet *rules, SyntaxLanguage lang, ViteColorSlot slot)
{
    const ScopeResult *best = NULL;
    for (int i = 0; scope_map[i].scope != NULL; i++) {
        const ScopeResult *r = &rules->results[lang][i];
        if (scope_map[i].slot != slot || (r->color_score == 0 && r->style_score == 0)) continue;

        if (!best) best = r;
        else if (r->color_score != best->color_score) {
            if (r->color_score > best->color_score) best = r;
        } else if (r->color_score > 0) {
            if (r->color_order > best->color_order) best = r;
        } else if (r->style_score > best->style_score ||
                   (r->style_score == best->style_score && r->style_order > best->style_order)) {
            best = r;
        }
    }
    return best;
}

typedef struct {
    gboolean color[COLOR_SLOT_COUNT];
    gboolean style[COLOR_SLOT_COUNT];
} SlotsSet;

static void
inherit_slot(ViteTheme *theme, SlotsSet *set, ViteColorSlot child, ViteColorSlot parent)
{
    /* Marked as set, so that it can be passed on to further slots */
    if (!set->color[child] && set->color[parent]) {
        theme->syntax[child] = theme->syntax[parent];
        set->color[child] = TRUE;

        if (!set->style[child] && set->style[parent]) {
            theme->syntax_style[child] = theme->syntax_style[parent];
            theme->has_style_set[child] = TRUE;
            set->style[child] = TRUE;
        }
    }
}

/* rules is NULL for built-in palettes, where every non-black color counts as set */
static void
resolve_syntax_colors(ViteTheme *theme, const RuleSet *rules)
{
    SlotsSet set;
    memset(&set, 0, sizeof(set));

    for (int i = 0; i < COLOR_SLOT_COUNT; i++) {
        if (!rules) {
            const PangoColor *c = &theme->syntax[i];
            set.color[i] = c->red || c->green || c->blue;
            continue;
        }

        const ScopeResult *common = find_best_scope(rules, LANG_NONE, i);
        if (common && common->color_score > 0) {
            theme->syntax[i] = common->color;
            set.color[i] = TRUE;
        }
        if (common && common->style_score > 0) {
            theme->syntax_style[i] = common->style;
            theme->has_style_set[i] = TRUE;
            set.style[i] = TRUE;
        }

        for (int lang = LANG_NONE + 1; lang < VITE_LANG_COUNT; lang++) {
            const ScopeResult *r = find_best_scope(rules, lang, i);
            if (!r) continue;

            /* A more specific common rule beats a broader rule of a language: "keyword" in
             * the python section must not replace the common "keyword.operator" */
            const ScopeResult *same = &rules->results[LANG_NONE][r - rules->results[lang]];
            int common_color = same->color_specificity;
            int common_any = MAX(same->color_specificity, same->style_specificity);
            /* Without a specificity (see apply_rule_to_scopes) it is just better than nothing */
            if (common) {
                common_color = MAX(common_color, 1);
                common_any = MAX(common_any, 1);
            }

            if (r->color_score > 0 && r->color_specificity >= common_color) {
                theme->syntax_lang[lang][i] = r->color;
                theme->has_lang_syntax[lang][i] = TRUE;
            }
            if (r->style_score > 0 && r->style_specificity >= common_any) {
                theme->syntax_lang_style[lang][i] = r->style;
                theme->has_lang_style_set[lang][i] = TRUE;
            }
        }
    }

    /* Unset slots inherit from parent scope colors and styles.
     * This matches how VSCode inherits styles from broader scopes.
     * Parents come before the slots that inherit from them. */
    inherit_slot(theme, &set, COLOR_KEYWORD,         COLOR_KEYWORD_CONTROL);
    inherit_slot(theme, &set, COLOR_KEYWORD_CONTROL, COLOR_KEYWORD);
    inherit_slot(theme, &set, COLOR_STORAGE,         COLOR_KEYWORD); /* primitive types */
    inherit_slot(theme, &set, COLOR_PREPROC,         COLOR_KEYWORD);
    inherit_slot(theme, &set, COLOR_OPERATOR,        COLOR_KEYWORD);
    inherit_slot(theme, &set, COLOR_LOGICAL,         COLOR_OPERATOR);
    inherit_slot(theme, &set, COLOR_MEMBER,          COLOR_VARIABLE);
    inherit_slot(theme, &set, COLOR_PROPERTY,        COLOR_VARIABLE);
    inherit_slot(theme, &set, COLOR_CONSTANT,        COLOR_NUMBER);
    inherit_slot(theme, &set, COLOR_CONSTANT_LANG,   COLOR_CONSTANT); /* true/false */
    inherit_slot(theme, &set, COLOR_DECORATOR,       COLOR_FUNCTION);
    inherit_slot(theme, &set, COLOR_BUILTIN,         COLOR_FUNCTION);

    /* For any completely unset slots (even after inheritance), fall back to editor foreground */
    PangoColor fg_pango = rgba_to_pango(&theme->editor_fg);

    for (int i = 0; i < COLOR_SLOT_COUNT; i++) {
        if (i >= COLOR_BRACKET_1 && i <= COLOR_BRACKET_UNMATCHED) continue;
        if (!set.color[i]) theme->syntax[i] = fg_pango;
    }
}

static void
set_default_light_theme(ViteTheme *theme)
{
    reset_palette(theme);

    /* Default Adwaita Light */
    gdk_rgba_parse(&theme->editor_bg, "#ffffff");
    gdk_rgba_parse(&theme->editor_fg, "#000000");
    gdk_rgba_parse(&theme->gutter_bg, "#ffffff");
    gdk_rgba_parse(&theme->gutter_fg, "#9a9996");
    gdk_rgba_parse(&theme->gutter_active_fg, "#000000");
    gdk_rgba_parse(&theme->line_highlight, "#0000000a");
    gdk_rgba_parse(&theme->selection, "#3584e450");
    gdk_rgba_parse(&theme->cursor_color, "#000000");
    gdk_rgba_parse(&theme->find_match, "#f6d32d4d");
    gdk_rgba_parse(&theme->find_match_highlight, "#f6d32d80");

    gdk_rgba_parse(&theme->tab_active_bg, "#F2F2F2");
    gdk_rgba_parse(&theme->tab_active_fg, "#2f363d");
    gdk_rgba_parse(&theme->tab_inactive_bg, "#E8E8E8");
    gdk_rgba_parse(&theme->tab_inactive_fg, "#6a737d");
    gdk_rgba_parse(&theme->tab_border, "#CFCFCF");

    gdk_rgba_parse(&theme->titlebar_bg, "#F2F2F2");
    gdk_rgba_parse(&theme->titlebar_fg, "#2f363d");
    gdk_rgba_parse(&theme->statusbar_bg, "#F2F2F2");
    gdk_rgba_parse(&theme->statusbar_fg, "#586069");

    gdk_rgba_parse(&theme->scrollbar_bg, "#d2d2d4");
    gdk_rgba_parse(&theme->scrollbar_hover, "#b5b5b7");
    gdk_rgba_parse(&theme->scrollbar_active, "#909090");

    pango_color_parse(&theme->syntax[COLOR_KEYWORD], "#A626A4");
    pango_color_parse(&theme->syntax[COLOR_BUILTIN], "#0184BC");
    pango_color_parse(&theme->syntax[COLOR_STRING], "#50A14F");
    pango_color_parse(&theme->syntax[COLOR_COMMENT], "#A0A1A7");
    pango_color_parse(&theme->syntax[COLOR_NUMBER], "#986801");
    pango_color_parse(&theme->syntax[COLOR_FUNCTION], "#4078F2");
    pango_color_parse(&theme->syntax[COLOR_TYPE], "#C18401");
    pango_color_parse(&theme->syntax[COLOR_DECORATOR], "#A626A4");
    pango_color_parse(&theme->syntax[COLOR_VARIABLE], "#E45649");
    pango_color_parse(&theme->syntax[COLOR_MEMBER], "#383A42");
    pango_color_parse(&theme->syntax[COLOR_CONSTANT], "#986801");
    pango_color_parse(&theme->syntax[COLOR_TAG], "#E45649");
    pango_color_parse(&theme->syntax[COLOR_OPERATOR], "#383A42");
    pango_color_parse(&theme->syntax[COLOR_PUNCTUATION], "#383A42");
    pango_color_parse(&theme->syntax[COLOR_ATTRIBUTE], "#986801");
    pango_color_parse(&theme->syntax[COLOR_PARAM], "#383A42");
    pango_color_parse(&theme->syntax[COLOR_PROPERTY], "#696C77");
    pango_color_parse(&theme->syntax[COLOR_PREPROC], "#A626A4");
    pango_color_parse(&theme->syntax[COLOR_LOGICAL], "#383A42");

    pango_color_parse(&theme->syntax[COLOR_BRACKET_1], "#005cc5");
    pango_color_parse(&theme->syntax[COLOR_BRACKET_2], "#e36209");
    pango_color_parse(&theme->syntax[COLOR_BRACKET_3], "#5a32a3");
    pango_color_parse(&theme->syntax[COLOR_BRACKET_4], "#005cc5");
    pango_color_parse(&theme->syntax[COLOR_BRACKET_5], "#e36209");
    pango_color_parse(&theme->syntax[COLOR_BRACKET_6], "#5a32a3");
    pango_color_parse(&theme->syntax[COLOR_BRACKET_UNMATCHED], "#FF1111");

    theme->is_dark = FALSE;
}

static gboolean
scope_starts_with(const char *scope, const char *prefix)
{
    if (!g_str_has_prefix(scope, prefix)) return FALSE;
    /* Must be exact match or followed by '.' (sub-scope) */
    size_t plen = strlen(prefix);
    char next = scope[plen];
    return (next == '\0' || next == '.');
}

/* Language of a scope part ("python" in "keyword.python") or of a YAML section ("C/C++") */
static SyntaxLanguage
language_from_name(const char *name)
{
    static const struct { const char *name; SyntaxLanguage lang; } languages[] = {
        { "c", LANG_C }, { "c/c++", LANG_C }, { "c++", LANG_C }, { "cpp", LANG_C }, { "h", LANG_C },
        { "python", LANG_PYTHON }, { "py", LANG_PYTHON },
        { "bash", LANG_BASH }, { "shell", LANG_BASH }, { "sh", LANG_BASH }, { "zsh", LANG_BASH },
        { "javascript", LANG_JAVASCRIPT }, { "js", LANG_JAVASCRIPT }, { "jsx", LANG_JAVASCRIPT },
        { "typescript", LANG_JAVASCRIPT }, { "ts", LANG_JAVASCRIPT }, { "tsx", LANG_JAVASCRIPT },
        { "json", LANG_JSON },
        { "yaml", LANG_YAML }, { "yml", LANG_YAML },
        { "xml", LANG_XML }, { "html", LANG_XML },
        { "desktop", LANG_DESKTOP },
        { "rust", LANG_RUST }, { "rs", LANG_RUST },
        { "markdown", LANG_MARKDOWN }, { "md", LANG_MARKDOWN },
    };
    for (guint i = 0; i < G_N_ELEMENTS(languages); i++) {
        if (g_ascii_strcasecmp(name, languages[i].name) == 0) return languages[i].lang;
    }
    return LANG_NONE;
}

/* Finds the language in one part of a selector, like "source.python" or "keyword.python".
 * Sets *foreign for the root scope of a language that is not supported ("source.css"). */
static SyntaxLanguage
detect_language_from_scope(const char *scope, gboolean *foreign)
{
    gboolean is_root = g_str_has_prefix(scope, "source.") || g_str_has_prefix(scope, "text.");
    SyntaxLanguage lang = LANG_NONE;

    if (is_root) {
        /* The last known name is the most specific: text.html.markdown, source.json.comments */
        char **names = g_strsplit(scope, ".", -1);
        for (int i = 1; names[i]; i++) {
            SyntaxLanguage l = language_from_name(names[i]);
            if (l != LANG_NONE) lang = l;
        }
        g_strfreev(names);
        if (lang == LANG_NONE) *foreign = TRUE;
    } else {
        const char *dot = strrchr(scope, '.');
        if (dot) lang = language_from_name(dot + 1);
    }
    return lang;
}

static void
set_scope(RuleSet *rules, SyntaxLanguage lang, int index, int score, int specificity,
          const PangoColor *color, gboolean has_style, guint8 style_mask)
{
    ScopeResult *r = &rules->results[lang][index];
    if (color && score >= r->color_score) {
        r->color = *color;
        r->color_score = score;
        r->color_specificity = specificity;
        r->color_order = rules->n_rules;
    }
    if (has_style && score >= r->style_score) {
        r->style = style_mask;
        r->style_score = score;
        r->style_specificity = specificity;
        r->style_order = rules->n_rules;
    }
}

/* Apply a single JSON/YAML rule to all mapped scopes that subclass it.
 * E.g. json rule "keyword" applies to "keyword.control" because
 * "keyword.control" starts with "keyword".
 * lang is LANG_NONE unless the rule is in the section of a language. */
static void
apply_rule_to_scopes(const char *selector, SyntaxLanguage lang, const PangoColor *color, guint8 style_mask, gboolean has_style, RuleSet *rules)
{
    char **parts = g_strsplit_set(selector, " \t", -1);
    const char *target = NULL;
    gboolean has_context = FALSE; /* only colored within another scope */
    gboolean foreign = FALSE;

    /* The last part of a compound scope like "source.c keyword.operator" is what gets colored */
    for (int p = 0; parts[p]; p++) {
        if (parts[p][0] == '\0' || strcmp(parts[p], ">") == 0) continue;
        if (strcmp(parts[p], "-") == 0) break; /* followed by excluded scopes */

        SyntaxLanguage part_lang = detect_language_from_scope(parts[p], &foreign);
        if (part_lang != LANG_NONE) lang = part_lang;
        if (target && !g_str_has_prefix(target, "source.") && !g_str_has_prefix(target, "text.")) has_context = TRUE;
        target = parts[p];
    }

    if (!target || foreign) {
        g_strfreev(parts);
        return;
    }

    char *rule = g_strdup(target);
    char *dot = strrchr(rule, '.');
    if (dot && language_from_name(dot + 1) != LANG_NONE) *dot = '\0';

    rules->n_rules++;

    /* We penalize compound matches so generic definitions will win. A language is not
     * a context: "source.c keyword" is for all keywords in C. */
    int penalty = has_context ? 4 : 1;
    int length = (int)strlen(rule);

    for (int i = 0; scope_map[i].scope != NULL; i++) {
        const ScopeMapping *map = &scope_map[i];
        /* Does our mapped scope start with the rule? */
        if (!scope_starts_with(map->scope, rule)) continue;

        if (map->kind == SCOPE_MARKDOWN || map->kind == SCOPE_JSON) {
            SyntaxLanguage only = map->kind == SCOPE_JSON ? LANG_JSON : LANG_MARKDOWN;
            if (lang == LANG_NONE || lang == only) {
                set_scope(rules, only, i, length * 1000 / (int)strlen(map->scope) / penalty, length, color, has_style, style_mask);
            }
            continue;
        }

        int score = length * 1000 / (int)strlen(map->scope) / penalty;
        if (map->kind == SCOPE_ALIAS) score /= 10;
        /* 0: only a hint for the color, not about the scope itself */
        int specificity = (has_context || map->kind == SCOPE_ALIAS) ? 0 : length;
        set_scope(rules, lang, i, MAX(score, 1), specificity, color, has_style, style_mask);
    }

    g_free(rule);
    g_strfreev(parts);
}

/* --- JSON Parsing --- */

static gboolean
parse_hex_color_to_rgba(const char *hex, GdkRGBA *color)
{
    if (!hex || hex[0] != '#') return FALSE;
    GdkRGBA parsed;
    if (!gdk_rgba_parse(&parsed, hex)) return FALSE;
    *color = parsed;
    return TRUE;
}

/* Text colors have no alpha: #RRGGBBAA is blended with the editor background */
static gboolean
parse_hex_color_to_pango(const char *hex, const GdkRGBA *bg, PangoColor *color)
{
    GdkRGBA c;
    if (!parse_hex_color_to_rgba(hex, &c) || c.alpha <= 0.0) return FALSE;

    color->red   = (guint16)lround((c.red   * c.alpha + bg->red   * (1.0 - c.alpha)) * 65535);
    color->green = (guint16)lround((c.green * c.alpha + bg->green * (1.0 - c.alpha)) * 65535);
    color->blue  = (guint16)lround((c.blue  * c.alpha + bg->blue  * (1.0 - c.alpha)) * 65535);
    return TRUE;
}

static const char *
json_object_get_string_safe(JsonObject *obj, const char *member)
{
    if (!obj || !json_object_has_member(obj, member)) return NULL;
    JsonNode *node = json_object_get_member(obj, member);
    if (!JSON_NODE_HOLDS_VALUE(node)) return NULL;
    return json_node_get_string(node);
}

static void
parse_editor_colors(JsonObject *colors, ViteTheme *theme)
{
    const char *val;

    /* Editor */
    if ((val = json_object_get_string_safe(colors, "editor.background")))
        parse_hex_color_to_rgba(val, &theme->editor_bg);
    if ((val = json_object_get_string_safe(colors, "editor.foreground")))
        parse_hex_color_to_rgba(val, &theme->editor_fg);
    if ((val = json_object_get_string_safe(colors, "editor.lineHighlightBackground")))
        parse_hex_color_to_rgba(val, &theme->line_highlight);
    if ((val = json_object_get_string_safe(colors, "editor.selectionBackground")))
        parse_hex_color_to_rgba(val, &theme->selection);
    if ((val = json_object_get_string_safe(colors, "editorCursor.foreground")))
        parse_hex_color_to_rgba(val, &theme->cursor_color);
    if ((val = json_object_get_string_safe(colors, "editor.findMatchHighlightBackground")))
        parse_hex_color_to_rgba(val, &theme->find_match_highlight);
    if ((val = json_object_get_string_safe(colors, "editor.findMatchBackground")))
        parse_hex_color_to_rgba(val, &theme->find_match);

    /* Line numbers */
    if ((val = json_object_get_string_safe(colors, "editorLineNumber.foreground")))
        parse_hex_color_to_rgba(val, &theme->gutter_fg);
    if ((val = json_object_get_string_safe(colors, "editorLineNumber.activeForeground")))
        parse_hex_color_to_rgba(val, &theme->gutter_active_fg);
    else
        theme->gutter_active_fg = theme->editor_fg;

    /* Tab bar */
    if ((val = json_object_get_string_safe(colors, "tab.activeBackground")))
        parse_hex_color_to_rgba(val, &theme->tab_active_bg);
    if ((val = json_object_get_string_safe(colors, "tab.activeForeground")))
        parse_hex_color_to_rgba(val, &theme->tab_active_fg);
    if ((val = json_object_get_string_safe(colors, "tab.inactiveBackground")))
        parse_hex_color_to_rgba(val, &theme->tab_inactive_bg);
    if ((val = json_object_get_string_safe(colors, "tab.inactiveForeground")))
        parse_hex_color_to_rgba(val, &theme->tab_inactive_fg);
    if ((val = json_object_get_string_safe(colors, "tab.border")))
        parse_hex_color_to_rgba(val, &theme->tab_border);

    /* Title bar */
    if ((val = json_object_get_string_safe(colors, "titleBar.activeBackground")))
        parse_hex_color_to_rgba(val, &theme->titlebar_bg);
    if ((val = json_object_get_string_safe(colors, "titleBar.activeForeground")))
        parse_hex_color_to_rgba(val, &theme->titlebar_fg);

    /* Status bar */
    if ((val = json_object_get_string_safe(colors, "statusBar.background")))
        parse_hex_color_to_rgba(val, &theme->statusbar_bg);
    if ((val = json_object_get_string_safe(colors, "statusBar.foreground")))
        parse_hex_color_to_rgba(val, &theme->statusbar_fg);

    /* Scrollbar */
    if ((val = json_object_get_string_safe(colors, "scrollbarSlider.background")))
        parse_hex_color_to_rgba(val, &theme->scrollbar_bg);
    if ((val = json_object_get_string_safe(colors, "scrollbarSlider.hoverBackground")))
        parse_hex_color_to_rgba(val, &theme->scrollbar_hover);
    if ((val = json_object_get_string_safe(colors, "scrollbarSlider.activeBackground")))
        parse_hex_color_to_rgba(val, &theme->scrollbar_active);

    /* Gutter BG same as editor bg by default */
    theme->gutter_bg = theme->editor_bg;
    if ((val = json_object_get_string_safe(colors, "editorGutter.background")))
        parse_hex_color_to_rgba(val, &theme->gutter_bg);

    /* Bracket Pair Customizations. A theme that sets only some of the six colors
     * gets those repeated for the deeper levels. */
    int n_brackets = 0;
    for (int i = 0; i < 6; i++) {
        char key[64];
        g_snprintf(key, sizeof(key), "editorBracketHighlight.foreground%d", i + 1);
        if (parse_hex_color_to_pango(json_object_get_string_safe(colors, key), &theme->editor_bg,
                                     &theme->syntax[COLOR_BRACKET_1 + n_brackets])) {
            n_brackets++;
        }
    }
    for (int i = n_brackets; n_brackets > 0 && i < 6; i++) {
        theme->syntax[COLOR_BRACKET_1 + i] = theme->syntax[COLOR_BRACKET_1 + i - n_brackets];
    }
    parse_hex_color_to_pango(json_object_get_string_safe(colors, "editorBracketHighlight.unexpectedBracket.foreground"),
                             &theme->editor_bg, &theme->syntax[COLOR_BRACKET_UNMATCHED]);
}

static void
add_scopes(GPtrArray *scopes, const char *list)
{
    char **parts = g_strsplit(list, ",", -1); /* Could be comma-separated */
    for (int i = 0; parts[i]; i++) {
        g_ptr_array_add(scopes, g_strdup(g_strstrip(parts[i])));
    }
    g_strfreev(parts);
}

static void
parse_token_colors(JsonArray *token_colors, const GdkRGBA *editor_bg, RuleSet *rules)
{
    guint n = json_array_get_length(token_colors);
    for (guint i = 0; i < n; i++) {
        JsonNode *elem = json_array_get_element(token_colors, i);
        if (!JSON_NODE_HOLDS_OBJECT(elem)) continue;
        JsonObject *rule = json_node_get_object(elem);

        /* Get settings */
        JsonNode *settings_node = json_object_get_member(rule, "settings");
        if (!settings_node || !JSON_NODE_HOLDS_OBJECT(settings_node)) continue;
        JsonObject *settings = json_node_get_object(settings_node);
        
        const char *fg = json_object_get_string_safe(settings, "foreground");
        PangoColor color;
        PangoColor *color_ptr = NULL;
        if (fg && parse_hex_color_to_pango(fg, editor_bg, &color)) {
            color_ptr = &color;
        }

        const char *fs = json_object_get_string_safe(settings, "fontStyle");
        guint8 style_mask = 0;
        gboolean has_style = FALSE;
        if (fs) {
            has_style = TRUE;
            if (strstr(fs, "bold")) style_mask |= VITE_FONT_STYLE_BOLD;
            if (strstr(fs, "italic")) style_mask |= VITE_FONT_STYLE_ITALIC;
            if (strstr(fs, "underline")) style_mask |= VITE_FONT_STYLE_UNDERLINE;
        }

        if (!color_ptr && !has_style) continue;

        /* Get scope — can be string or array */
        JsonNode *scope_node = json_object_has_member(rule, "scope") ?
            json_object_get_member(rule, "scope") : NULL;
        if (!scope_node) continue;

        GPtrArray *scopes = g_ptr_array_new_with_free_func(g_free);
        if (JSON_NODE_HOLDS_ARRAY(scope_node)) {
            JsonArray *arr = json_node_get_array(scope_node);
            guint sn = json_array_get_length(arr);
            for (guint si = 0; si < sn; si++) {
                JsonNode *element = json_array_get_element(arr, si);
                const char *s = JSON_NODE_HOLDS_VALUE(element) ? json_node_get_string(element) : NULL;
                if (s) add_scopes(scopes, s);
            }
        } else if (JSON_NODE_HOLDS_VALUE(scope_node)) {
            const char *s = json_node_get_string(scope_node);
            if (s) add_scopes(scopes, s);
        }

        for (guint si = 0; si < scopes->len; si++) {
            const char *scope_str = g_ptr_array_index(scopes, si);
            apply_rule_to_scopes(scope_str, LANG_NONE, color_ptr, style_mask, has_style, rules);
        }
        g_ptr_array_free(scopes, TRUE);
    }

}

static gboolean
detect_is_dark(const GdkRGBA *bg)
{
    double lum = bg->red * 0.299 + bg->green * 0.587 + bg->blue * 0.114;
    return lum < 0.5;
}

/* Removes JSON comments (single/multi) and trailing commas to allow json-glib to parse VSCode Themes */
static char *
clean_json_string(const char *input)
{
    size_t len = strlen(input);
    char *out = g_malloc(len + 1);
    size_t j = 0;
    gboolean in_string = FALSE;
    gboolean in_single_line_comment = FALSE;
    gboolean in_multi_line_comment = FALSE;
    
    for (size_t i = 0; i < len; i++) {
        if (in_single_line_comment) {
            if (input[i] == '\n') {
                in_single_line_comment = FALSE;
                out[j++] = input[i]; /* preserve line numbers */
            }
            continue;
        }
        if (in_multi_line_comment) {
            if (input[i] == '*' && i + 1 < len && input[i+1] == '/') {
                in_multi_line_comment = FALSE;
                i++;
            } else if (input[i] == '\n') {
                out[j++] = input[i]; /* preserve line numbers */
            }
            continue;
        }
        if (!in_string) {
            if (input[i] == '/' && i + 1 < len) {
                if (input[i+1] == '/') {
                    in_single_line_comment = TRUE;
                    i++;
                    continue;
                } else if (input[i+1] == '*') {
                    in_multi_line_comment = TRUE;
                    i++;
                    continue;
                }
            }
        }
        if (in_string && input[i] == '\\' && i + 1 < len) {
            out[j++] = input[i++]; /* escaped character: copied below */
        } else if (input[i] == '"') {
            in_string = !in_string;
        }
        out[j++] = input[i];
    }
    out[j] = '\0';
    
    /* Second pass: Remove trailing commas before } or ] */
    for (size_t i = 0; i < j; i++) {
        if (out[i] == ',') {
            /* Look ahead for } or ] */
            size_t k = i + 1;
            while (k < j && g_ascii_isspace(out[k])) k++;
            if (k < j && (out[k] == '}' || out[k] == ']')) {
                out[i] = ' '; /* Erase trailing comma */
            }
        }
    }
    return out;
}

static ViteTheme *
load_theme_from_json(const char *path)
{
    GError *error = NULL;
    char *contents = NULL;
    gsize length = 0;

    if (!g_file_get_contents(path, &contents, &length, &error)) {
        g_warning("Could not read theme file '%s': %s", path, error->message);
        g_error_free(error);
        return NULL;
    }

    char *cleaned_json = clean_json_string(g_str_has_prefix(contents, "\xEF\xBB\xBF") ? contents + 3 : contents);
    g_free(contents);

    JsonParser *parser = json_parser_new();
    if (!json_parser_load_from_data(parser, cleaned_json, -1, &error)) {
        g_warning("Could not parse theme '%s': %s", path, error->message);
        g_error_free(error);
        g_free(cleaned_json);
        g_object_unref(parser);
        return NULL;
    }
    g_free(cleaned_json);

    JsonNode *root = json_parser_get_root(parser);
    if (!root || !JSON_NODE_HOLDS_OBJECT(root)) {
        g_object_unref(parser);
        return NULL;
    }

    JsonObject *obj = json_node_get_object(root);
    char *name = g_strdup(json_object_get_string_safe(obj, "name"));
    if (!name) {
        /* Derive name from filename */
        char *basename = g_path_get_basename(path);
        char *dotpos = strrchr(basename, '.');
        if (dotpos) *dotpos = '\0';
        name = basename;
    }

    ViteTheme *theme = g_new0(ViteTheme, 1);
    theme->name = name;
    theme->file_path = g_strdup(path);

    JsonNode *colors_node = json_object_get_member(obj, "colors");
    JsonObject *colors = (colors_node && JSON_NODE_HOLDS_OBJECT(colors_node)) ? json_node_get_object(colors_node) : NULL;

    /* Colors the theme does not set come from the matching built-in palette. What the theme
     * is drawn on decides, then its type; names say little ("Twilight" is dark). */
    const char *type = json_object_get_string_safe(obj, "type");
    GdkRGBA bg;
    gboolean is_dark;
    if (parse_hex_color_to_rgba(json_object_get_string_safe(colors, "editor.background"), &bg)) {
        is_dark = detect_is_dark(&bg);
    } else if (type) {
        is_dark = !(strcmp(type, "light") == 0 || strcmp(type, "vs") == 0 || strcmp(type, "hc-light") == 0);
    } else {
        is_dark = !(strstr(name, "Light") || strstr(name, "light"));
    }
    if (is_dark) set_default_dark_theme(theme);
    else set_default_light_theme(theme);

    /* Parse editor colors */
    if (colors) parse_editor_colors(colors, theme);

    /* Parse token colors for syntax. Slots without a rule do not keep the colors of the
     * built-in palette, see resolve_syntax_colors. */
    RuleSet *rules = g_new0(RuleSet, 1);
    JsonNode *tokens_node = json_object_get_member(obj, "tokenColors");
    if (tokens_node && JSON_NODE_HOLDS_ARRAY(tokens_node)) {
        parse_token_colors(json_node_get_array(tokens_node), &theme->editor_bg, rules);
    }

    resolve_syntax_colors(theme, rules);
    g_free(rules);
    fix_unreadable_foreground(theme);

    static const char *accent_keys[] = {
        "button.background", "activityBarBadge.background", "badge.background",
        "progressBar.background", "textLink.foreground", "focusBorder",
    };
    GdkRGBA candidates[G_N_ELEMENTS(accent_keys)];
    int n_candidates = 0;
    for (guint i = 0; i < G_N_ELEMENTS(accent_keys); i++) {
        if (parse_hex_color_to_rgba(json_object_get_string_safe(colors, accent_keys[i]), &candidates[n_candidates])) n_candidates++;
    }
    theme->accent_bg = pick_accent(theme, candidates, n_candidates);

    /* Detect dark/light from actual background color */
    theme->is_dark = detect_is_dark(&theme->editor_bg);

    g_object_unref(parser);
    return theme;
}

static void
theme_free(ViteTheme *theme)
{
    if (!theme) return;
    g_free(theme->name);
    g_free(theme->file_path);
    g_free(theme);
}

/* Keys of the "ui" section; a key may set several colors */
static const struct { const char *key; size_t offset; } ui_keys[] = {
    { "editor_bg",           offsetof(ViteTheme, editor_bg) },
    { "background",          offsetof(ViteTheme, editor_bg) },
    { "editor_fg",           offsetof(ViteTheme, editor_fg) },
    { "foreground",          offsetof(ViteTheme, editor_fg) },
    { "gutter_bg",           offsetof(ViteTheme, gutter_bg) },
    { "gutter_fg",           offsetof(ViteTheme, gutter_fg) },
    { "gutter_active_fg",    offsetof(ViteTheme, gutter_active_fg) },
    { "line_highlight",      offsetof(ViteTheme, line_highlight) },
    { "selection",           offsetof(ViteTheme, selection) },
    { "cursor_color",        offsetof(ViteTheme, cursor_color) },
    { "find_match",          offsetof(ViteTheme, find_match) },
    { "find_match_highlight", offsetof(ViteTheme, find_match_highlight) },
    { "tab_active_bg",       offsetof(ViteTheme, tab_active_bg) },
    { "tab",                 offsetof(ViteTheme, tab_active_bg) },
    { "tab_active_fg",       offsetof(ViteTheme, tab_active_fg) },
    { "tab_inactive_bg",     offsetof(ViteTheme, tab_inactive_bg) },
    { "tab_inactive_fg",     offsetof(ViteTheme, tab_inactive_fg) },
    { "tab_border",          offsetof(ViteTheme, tab_border) },
    { "tab close button",    offsetof(ViteTheme, tab_border) },
    { "titlebar_bg",         offsetof(ViteTheme, titlebar_bg) },
    { "titlebar_fg",         offsetof(ViteTheme, titlebar_fg) },
    { "statusbar_bg",        offsetof(ViteTheme, statusbar_bg) },
    { "statusbar_fg",        offsetof(ViteTheme, statusbar_fg) },
    { "scrollbar_bg",        offsetof(ViteTheme, scrollbar_bg) },
    { "scrollbar_hover",     offsetof(ViteTheme, scrollbar_hover) },
    { "hover tab",           offsetof(ViteTheme, scrollbar_hover) },
    { "scrollbar_active",    offsetof(ViteTheme, scrollbar_active) },
    { "window_bg",           offsetof(ViteTheme, window_bg) },
    { "window",              offsetof(ViteTheme, window_bg) },
    { "window_fg",           offsetof(ViteTheme, window_fg) },
    { "surface_bg",          offsetof(ViteTheme, dialog_bg) },
    { "surface_bg",          offsetof(ViteTheme, popover_bg) },
    { "surface",             offsetof(ViteTheme, dialog_bg) },
    { "surface",             offsetof(ViteTheme, popover_bg) },
    { "surface_fg",          offsetof(ViteTheme, dialog_fg) },
    { "surface_fg",          offsetof(ViteTheme, popover_fg) },
    { "popover_bg",          offsetof(ViteTheme, popover_bg) },
    { "popover",             offsetof(ViteTheme, popover_bg) },
    { "popover_fg",          offsetof(ViteTheme, popover_fg) },
    { "border_color",        offsetof(ViteTheme, border_color) },
    { "border",              offsetof(ViteTheme, border_color) },
    { "card_bg",             offsetof(ViteTheme, card_bg) },
    { "card_fg",             offsetof(ViteTheme, card_fg) },
    { "dialog_bg",           offsetof(ViteTheme, dialog_bg) },
    { "dialog",              offsetof(ViteTheme, dialog_bg) },
    { "dialog_fg",           offsetof(ViteTheme, dialog_fg) },
    { "dialog_titlebar_bg",  offsetof(ViteTheme, dialog_titlebar_bg) },
    { "dialog_header_bg",    offsetof(ViteTheme, dialog_titlebar_bg) },
    { "dialog_titlebar_fg",  offsetof(ViteTheme, dialog_titlebar_fg) },
    { "dialog_header_fg",    offsetof(ViteTheme, dialog_titlebar_fg) },
    { "hover_bg",            offsetof(ViteTheme, hover_bg) },
    { "hover",               offsetof(ViteTheme, hover_bg) },
    { "dim_fg",              offsetof(ViteTheme, dim_fg) },
    { "dim",                 offsetof(ViteTheme, dim_fg) },
    { "accent_bg",           offsetof(ViteTheme, accent_bg) },
    { "accent",              offsetof(ViteTheme, accent_bg) },
    { "entry_bg",            offsetof(ViteTheme, entry_bg) },
    { "entry",               offsetof(ViteTheme, entry_bg) },
    { "entry_fg",            offsetof(ViteTheme, entry_fg) },
    { "entry_border",        offsetof(ViteTheme, entry_border) },
    { "entry_active_bg",     offsetof(ViteTheme, entry_active_bg) },
    { "entry_active",        offsetof(ViteTheme, entry_active_bg) },
    { "entry_active_fg",     offsetof(ViteTheme, entry_active_fg) },
    { "entry_active_border", offsetof(ViteTheme, entry_active_border) },
};

/* Cuts off a comment: '#' at the start or after a space, but not within quotes */
static void
strip_yaml_comment(char *line)
{
    char quote = '\0';
    for (char *c = line; *c; c++) {
        if (quote) {
            if (*c == quote) quote = '\0';
        } else if (*c == '"' || *c == '\'') {
            /* An apostrophe within a word does not start a quoted value */
            if (c == line || g_ascii_isspace(c[-1]) || c[-1] == ':') quote = *c;
        } else if (*c == '#' && (c == line || g_ascii_isspace(c[-1]))) {
            *c = '\0';
            return;
        }
    }
}

/* Splits "key: value" in place. The value is NULL if there is none. */
static void
split_yaml_line(char *line, char **key, char **value)
{
    *value = NULL;
    *key = line;

    char *colon;
    if (*line == '"' || *line == '\'') {
        char *end = strchr(line + 1, *line);
        if (!end) return;
        *end = '\0';
        *key = line + 1;
        colon = strchr(end + 1, ':');
    } else {
        colon = strchr(line, ':');
    }
    if (!colon) return;
    *colon = '\0';
    g_strstrip(*key);

    char *val = g_strstrip(colon + 1);
    if (*val == '"' || *val == '\'') {
        char *end = strchr(val + 1, *val);
        if (end) *end = '\0';
        val++;
    }
    if (*val) *value = val;
}

static gboolean
find_yaml_background(char **lines, GdkRGBA *bg)
{
    gboolean in_ui = FALSE;
    gboolean found = FALSE;
    for (int i = 0; lines[i] != NULL; i++) {
        char *copy = g_strdup(lines[i]);
        strip_yaml_comment(copy);
        gboolean indented = (*copy == ' ');
        char *line = g_strstrip(copy);
        if (*line) {
            char *key, *val;
            split_yaml_line(line, &key, &val);
            if (!indented) in_ui = (!val && strcmp(key, "ui") == 0);
            else if (in_ui && val && (strcmp(key, "editor_bg") == 0 || strcmp(key, "background") == 0)) {
                if (parse_hex_color_to_rgba(val, bg)) found = TRUE;
            }
        }
        g_free(copy);
    }
    return found;
}

static ViteTheme *
load_theme_from_yaml(const char *path)
{
    GError *error = NULL;
    char *contents = NULL;

    if (!g_file_get_contents(path, &contents, NULL, &error)) {
        g_warning("Could not read yaml theme file '%s': %s", path, error->message);
        g_error_free(error);
        return NULL;
    }

    ViteTheme *theme = g_new0(ViteTheme, 1);
    theme->file_path = g_strdup(path);
    set_default_dark_theme(theme);

    /* Very simple line-by-line parser */
    char **lines = g_strsplit(g_str_has_prefix(contents, "\xEF\xBB\xBF") ? contents + 3 : contents, "\n", -1);
    g_free(contents);

    RuleSet *rules = g_new0(RuleSet, 1);
    gboolean has_is_dark = FALSE;
    gboolean has_gutter_bg = FALSE;
    gboolean has_gutter_active_fg = FALSE;

    /* One pass per section, the order in the file does not matter: is_dark selects the
     * palette that "ui" changes, and syntax colors are blended with the background */
    enum { SECTION_ROOT, SECTION_UI, SECTION_SYNTAX, SECTION_OTHER };
    for (int pass = SECTION_ROOT; pass <= SECTION_SYNTAX; pass++) {
        int section = SECTION_ROOT;
        SyntaxLanguage lang = LANG_NONE;
        gboolean skip_group = FALSE; /* in the section of an unknown language */
        int group_indent = 0;

        if (pass == SECTION_UI && !has_is_dark) {
            /* The palette has to match the background, which is only known after a look at it */
            GdkRGBA bg;
            if (find_yaml_background(lines, &bg) && !detect_is_dark(&bg)) set_default_light_theme(theme);
        }

        for (int i = 0; lines[i] != NULL; i++) {
            char *copy = g_strdup(lines[i]);
            strip_yaml_comment(copy);
            int indent = (int)strspn(copy, " ");
            char *line = g_strstrip(copy);
            if (*line == '\0') {
                g_free(copy);
                continue;
            }

            char *key, *val;
            split_yaml_line(line, &key, &val);

            if (indent == 0) {
                section = SECTION_ROOT;
                lang = LANG_NONE;
                skip_group = FALSE;
                group_indent = 0;
                if (!val) {
                    if (strcmp(key, "ui") == 0) section = SECTION_UI;
                    else if (strcmp(key, "syntax") == 0) section = SECTION_SYNTAX;
                    else section = SECTION_OTHER;
                }
            } else if (section == SECTION_SYNTAX) {
                if (group_indent == 0) group_indent = indent;
                if (indent <= group_indent) {
                    /* "common", a language, or a rule without a group */
                    lang = val ? LANG_NONE : language_from_name(key);
                    skip_group = !val && lang == LANG_NONE && strcmp(key, "common") != 0;
                    if (skip_group && pass == SECTION_SYNTAX) {
                        g_warning("Unknown language '%s' in theme '%s'", key, path);
                    }
                }
            }

            if (!val || section != pass) {
                g_free(copy);
                continue;
            }

            if (section == SECTION_ROOT) {
                if (strcmp(key, "name") == 0) {
                    g_free(theme->name);
                    theme->name = g_strdup(val);
                } else if (strcmp(key, "is_dark") == 0) {
                    has_is_dark = TRUE;
                    if (g_ascii_strcasecmp(val, "true") == 0) set_default_dark_theme(theme);
                    else if (g_ascii_strcasecmp(val, "false") == 0) set_default_light_theme(theme);
                }
            } else if (section == SECTION_UI) {
                for (guint k = 0; k < G_N_ELEMENTS(ui_keys); k++) {
                    if (strcmp(key, ui_keys[k].key) != 0) continue;
                    if (parse_hex_color_to_rgba(val, G_STRUCT_MEMBER_P(theme, ui_keys[k].offset))) {
                        if (strcmp(key, "gutter_bg") == 0) has_gutter_bg = TRUE;
                        else if (strcmp(key, "gutter_active_fg") == 0) has_gutter_active_fg = TRUE;
                    }
                }
            } else if (!skip_group) {
                PangoColor color;
                gboolean has_color = FALSE;
                gboolean has_style = FALSE;
                guint8 style_mask = 0;

                char **tokens = g_strsplit_set(val, " \t", -1);
                for (int t = 0; tokens[t]; t++) {
                    if (tokens[t][0] == '#') {
                        if (parse_hex_color_to_pango(tokens[t], &theme->editor_bg, &color)) has_color = TRUE;
                    } else if (g_ascii_strcasecmp(tokens[t], "bold") == 0) {
                        style_mask |= VITE_FONT_STYLE_BOLD;
                        has_style = TRUE;
                    } else if (g_ascii_strcasecmp(tokens[t], "italic") == 0) {
                        style_mask |= VITE_FONT_STYLE_ITALIC;
                        has_style = TRUE;
                    } else if (g_ascii_strcasecmp(tokens[t], "underline") == 0) {
                        style_mask |= VITE_FONT_STYLE_UNDERLINE;
                        has_style = TRUE;
                    } else if (g_ascii_strcasecmp(tokens[t], "normal") == 0) {
                        has_style = TRUE; /* reset an inherited style */
                    }
                }
                g_strfreev(tokens);

                if (has_color || has_style) {
                    apply_rule_to_scopes(key, lang, has_color ? &color : NULL, style_mask, has_style, rules);
                }
            }
            g_free(copy);
        }
    }
    g_strfreev(lines);

    if (!theme->name) {
        char *basename = g_path_get_basename(path);
        char *dotpos = strrchr(basename, '.');
        if (dotpos) *dotpos = '\0';
        theme->name = basename;
    }

    if (!has_gutter_bg) theme->gutter_bg = theme->editor_bg;
    if (!has_gutter_active_fg) theme->gutter_active_fg = theme->editor_fg;
    resolve_syntax_colors(theme, rules);
    g_free(rules);
    fix_unreadable_foreground(theme);
    if (theme->accent_bg.alpha < 0.0) theme->accent_bg = pick_accent(theme, NULL, 0);
    theme->is_dark = detect_is_dark(&theme->editor_bg);

    return theme;
}

/* --- Theme Directory Discovery --- */

static ViteTheme *
find_theme(const char *name)
{
    for (guint i = 0; i < all_themes->len; i++) {
        ViteTheme *t = g_ptr_array_index(all_themes, i);
        if (g_strcmp0(t->name, name) == 0) return t;
    }
    return NULL;
}

static int
compare_filenames(gconstpointer a, gconstpointer b)
{
    return strcmp(*(const char * const *)a, *(const char * const *)b);
}

static ViteTheme *
load_theme_file(const char *path)
{
    if (g_str_has_suffix(path, ".json")) return load_theme_from_json(path);
    if (g_str_has_suffix(path, ".yaml") || g_str_has_suffix(path, ".yml")) return load_theme_from_yaml(path);
    return NULL;
}

/* Appends the theme files below dir_path to files.
 * scanned holds the real paths of all directories read so far: the same one can be
 * found in several ways, and symlinks could form a loop. */
static void
collect_theme_files(const char *dir_path, GHashTable *scanned, GPtrArray *files)
{
    char *real_path = realpath(dir_path, NULL);
    if (!real_path) return;
    gboolean is_new = g_hash_table_add(scanned, g_strdup(real_path));
    free(real_path);
    if (!is_new) return;

    GDir *dir = g_dir_open(dir_path, 0, NULL);
    if (!dir) return;

    /* Sorted, so that the same theme wins every time if names are not unique */
    GPtrArray *filenames = g_ptr_array_new_with_free_func(g_free);
    const char *entry;
    while ((entry = g_dir_read_name(dir)) != NULL) {
        g_ptr_array_add(filenames, g_strdup(entry));
    }
    g_dir_close(dir);
    g_ptr_array_sort(filenames, compare_filenames);

    for (guint i = 0; i < filenames->len; i++) {
        const char *filename = g_ptr_array_index(filenames, i);
        char *full_path = g_build_filename(dir_path, filename, NULL);

        if (g_file_test(full_path, G_FILE_TEST_IS_DIR)) {
            collect_theme_files(full_path, scanned, files);
        } else if (g_str_has_suffix(filename, ".json") || g_str_has_suffix(filename, ".yaml") ||
                   g_str_has_suffix(filename, ".yml")) {
            g_ptr_array_add(files, g_steal_pointer(&full_path));
        }
        g_free(full_path);
    }
    g_ptr_array_unref(filenames);
}

typedef struct {
    const char *path;
    ViteTheme *theme;
} ThemeLoadJob;

static void
theme_load_worker(gpointer data, gpointer user_data G_GNUC_UNUSED)
{
    ThemeLoadJob *job = data;
    job->theme = load_theme_file(job->path);
}

/* Loads the files on all CPU cores (the parsers share no state), then adds the themes in
 * the order of the files. Themes whose name is taken already are skipped. */
static void
load_theme_files(GPtrArray *files)
{
    if (files->len == 0) return;

    ThemeLoadJob *jobs = g_new0(ThemeLoadJob, files->len);
    GThreadPool *pool = files->len > 1
        ? g_thread_pool_new(theme_load_worker, NULL, (int)g_get_num_processors(), FALSE, NULL) : NULL;
    for (guint i = 0; i < files->len; i++) {
        jobs[i].path = g_ptr_array_index(files, i);
        if (pool) g_thread_pool_push(pool, &jobs[i], NULL);
        else theme_load_worker(&jobs[i], NULL);
    }
    if (pool) g_thread_pool_free(pool, FALSE, TRUE); /* waits for all jobs */

    for (guint i = 0; i < files->len; i++) {
        ViteTheme *theme = jobs[i].theme;
        if (!theme) continue;
        if (find_theme(theme->name)) theme_free(theme);
        else g_ptr_array_add(all_themes, theme);
    }
    g_free(jobs);
}

/* Theme directories. The first theme with a name wins, so users can replace a theme by
 * one of their own: their directory is always the first. */
static GPtrArray *
get_theme_directories(void)
{
    GPtrArray *dirs = g_ptr_array_new_with_free_func(g_free);

    /* 1. User themes: ~/.local/share/vite/themes/ */
    g_ptr_array_add(dirs, g_build_filename(g_get_user_data_dir(), "vite", "themes", NULL));

    /* 2. Current directory (for development) */
    g_ptr_array_add(dirs, g_strdup("vscode-themes"));

    /* 3. Where the package was unpacked, when that isn't its build prefix */
    const char *prefix = g_getenv("VITE_PREFIX");
    if (prefix && *prefix) g_ptr_array_add(dirs, g_build_filename(prefix, "share", "vite", "themes", NULL));

    /* 4. Relative to the executable */
    char *exe_path = g_file_read_link("/proc/self/exe", NULL);
    if (exe_path) {
        char *bin_dir = g_path_get_dirname(exe_path);
        /* Development: ../vscode-themes/ relative to binary */
        g_ptr_array_add(dirs, g_build_filename(bin_dir, "..", "vscode-themes", NULL));
        /* Installed location: $prefix/share/vite/themes/ */
        g_ptr_array_add(dirs, g_build_filename(bin_dir, "..", "share", "vite", "themes", NULL));
        g_free(bin_dir);
        g_free(exe_path);
    }
    return dirs;
}

/* Helper: shift a color channel towards dark or light for chrome surfaces */
static inline double
shift_color(double val, double amount, gboolean darken)
{
    if (darken)
        return CLAMP(val - amount, 0.0, 1.0);
    else
        return CLAMP(val + amount, 0.0, 1.0);
}

static void
rgba_to_css(const GdkRGBA *c, char *buf, size_t size)
{
    /* Always with a decimal point: with "0,50" from the locale the CSS is invalid */
    char alpha[G_ASCII_DTOSTR_BUF_SIZE];
    g_ascii_formatd(alpha, sizeof(alpha), "%.3f", CLAMP(c->alpha, 0.0, 1.0));
    g_snprintf(buf, size, "rgba(%d,%d,%d,%s)",
               (int)lround(c->red * 255), (int)lround(c->green * 255),
               (int)lround(c->blue * 255), alpha);
}

/* bg may be NULL to keep the default color */
static void
append_scrollbar_css(GString *css, const char *bg, const char *hover, const char *active)
{
    if (bg) g_string_append_printf(css, "scrollbar slider { background-color: %s; }\n", bg);
    g_string_append_printf(css,
        "scrollbar slider:hover, scrollbar trough:hover > slider, scrollbar:hover slider {\n"
        "  background-color: %s;\n"
        "}\n"
        "scrollbar slider:active, scrollbar trough > slider:active, scrollbar:active slider {\n"
        "  background-color: %s;\n"
        "}\n", hover, active);
}

static char *
generate_css(const ViteTheme *theme)
{
    GString *css = g_string_new("");

    /* Base colors: derive chrome from editor background */
    GdkRGBA bg = theme->editor_bg;
    GdkRGBA fg = theme->editor_fg;

    /* Chrome bg: slightly darker for dark themes, slightly lighter for light */
    double shift = 0.02;
    GdkRGBA chrome_bg = theme->window_bg.alpha >= 0.0 ? theme->window_bg : (GdkRGBA){
        shift_color(bg.red,   shift, !theme->is_dark),
        shift_color(bg.green, shift, !theme->is_dark),
        shift_color(bg.blue,  shift, !theme->is_dark),
        1.0
    };

    /* Surface bg: between chrome and editor (for popovers, dialogs) */
    double shift2 = 0.04;
    GdkRGBA surface_bg = theme->popover_bg.alpha >= 0.0 ? theme->popover_bg : (GdkRGBA){
        shift_color(bg.red,   shift2, !theme->is_dark),
        shift_color(bg.green, shift2, !theme->is_dark),
        shift_color(bg.blue,  shift2, !theme->is_dark),
        1.0
    };

    /* Border: subtle separator */
    GdkRGBA border = theme->border_color.alpha >= 0.0 ? theme->border_color : (GdkRGBA){
        shift_color(bg.red,   0.10, !theme->is_dark),
        shift_color(bg.green, 0.10, !theme->is_dark),
        shift_color(bg.blue,  0.10, !theme->is_dark),
        0.5
    };

    /* Hover: slight brightness change */
    GdkRGBA hover_bg = theme->hover_bg.alpha >= 0.0 ? theme->hover_bg : (GdkRGBA){
        shift_color(bg.red,   0.10, !theme->is_dark),
        shift_color(bg.green, 0.10, !theme->is_dark),
        shift_color(bg.blue,  0.10, !theme->is_dark),
        1.0
    };

    /* Dim foreground for secondary text */
    GdkRGBA dim_fg = theme->dim_fg.alpha >= 0.0 ? theme->dim_fg : fg;
    if (theme->dim_fg.alpha < 0.0) dim_fg.alpha = 0.9;

    char c_chrome[64], c_surface[64], c_bg[64], c_fg[64], c_border[64], c_hover[64], c_dim[64];
    rgba_to_css(&chrome_bg, c_chrome, sizeof(c_chrome));
    rgba_to_css(&surface_bg, c_surface, sizeof(c_surface));
    rgba_to_css(&bg, c_bg, sizeof(c_bg));
    rgba_to_css(&fg, c_fg, sizeof(c_fg));
    rgba_to_css(&border, c_border, sizeof(c_border));
    rgba_to_css(&hover_bg, c_hover, sizeof(c_hover));
    rgba_to_css(&dim_fg, c_dim, sizeof(c_dim));

    /* Accent Color: Use theme's selection color or explicit accent if provided */
    GdkRGBA accent_bg = theme->accent_bg.alpha >= 0.0 ? theme->accent_bg : theme->selection;
    accent_bg.alpha = 1.0;
    /* Selections are often close to the background: what is drawn in or on the accent
     * color (links, icons, text of suggested buttons) has to stay readable */
    const GdkRGBA white = {1, 1, 1, 1}, black = {0, 0, 0, 1};
    GdkRGBA accent_fg = contrast_ratio(&accent_bg, &white) >= 3.0 ? white : black;
    GdkRGBA accent_text = ensure_readable(accent_bg, &chrome_bg, &fg);
    char c_accent[64], c_accent_fg[64], c_accent_text[64];
    rgba_to_css(&accent_bg, c_accent, sizeof(c_accent));
    rgba_to_css(&accent_fg, c_accent_fg, sizeof(c_accent_fg));
    rgba_to_css(&accent_text, c_accent_text, sizeof(c_accent_text));

    /* Dialog colors */
    char c_dialog_bg[64], c_dialog_fg[64];
    GdkRGBA dialog_bg_rgba = theme->dialog_bg.alpha >= 0.0 ? theme->dialog_bg : surface_bg;
    GdkRGBA dialog_fg_rgba = theme->dialog_fg.alpha >= 0.0 ? theme->dialog_fg : (theme->popover_fg.alpha >= 0.0 ? theme->popover_fg : fg);
    rgba_to_css(&dialog_bg_rgba, c_dialog_bg, sizeof(c_dialog_bg));
    rgba_to_css(&dialog_fg_rgba, c_dialog_fg, sizeof(c_dialog_fg));

    char c_dialog_tbg[64], c_dialog_tfg[64];
    GdkRGBA dialog_tbg_rgba = theme->dialog_titlebar_bg.alpha >= 0.0 ? theme->dialog_titlebar_bg : dialog_bg_rgba;
    GdkRGBA dialog_tfg_rgba = theme->dialog_titlebar_fg.alpha >= 0.0 ? theme->dialog_titlebar_fg : (theme->titlebar_fg.alpha >= 0.0 ? theme->titlebar_fg : fg);
    rgba_to_css(&dialog_tbg_rgba, c_dialog_tbg, sizeof(c_dialog_tbg));
    rgba_to_css(&dialog_tfg_rgba, c_dialog_tfg, sizeof(c_dialog_tfg));

    /* Entry colors */
    GdkRGBA e_bg = theme->entry_bg.alpha >= 0.0 ? theme->entry_bg : bg;
    GdkRGBA e_fg = theme->entry_fg.alpha >= 0.0 ? theme->entry_fg : fg;
    GdkRGBA e_border = theme->entry_border.alpha >= 0.0 ? theme->entry_border : border;
    GdkRGBA e_a_bg = theme->entry_active_bg.alpha >= 0.0 ? theme->entry_active_bg : e_bg;
    GdkRGBA e_a_fg = theme->entry_active_fg.alpha >= 0.0 ? theme->entry_active_fg : e_fg;
    GdkRGBA e_a_border = theme->entry_active_border.alpha >= 0.0 ? theme->entry_active_border : accent_bg;

    char c_ebg[64], c_efg[64], c_eb[64], c_eabg[64], c_eafg[64], c_eab[64];
    rgba_to_css(&e_bg, c_ebg, sizeof(c_ebg));
    rgba_to_css(&e_fg, c_efg, sizeof(c_efg));
    rgba_to_css(&e_border, c_eb, sizeof(c_eb));
    rgba_to_css(&e_a_bg, c_eabg, sizeof(c_eabg));
    rgba_to_css(&e_a_fg, c_eafg, sizeof(c_eafg));
    rgba_to_css(&e_a_border, c_eab, sizeof(c_eab));

    /* Window / Popover explicit overrides if needed, else we rely on GTK defines */
    char c_wfg[64], c_pfg[64];
    rgba_to_css(theme->window_fg.alpha >= 0.0 ? &theme->window_fg : &fg, c_wfg, sizeof(c_wfg));
    rgba_to_css(theme->popover_fg.alpha >= 0.0 ? &theme->popover_fg : &fg, c_pfg, sizeof(c_pfg));

    /* Backdrop colors for unfocused windows */
    GdkRGBA bd_chrome = chrome_bg;
    bd_chrome.red = shift_color(bd_chrome.red, 0.03, theme->is_dark);
    bd_chrome.green = shift_color(bd_chrome.green, 0.03, theme->is_dark);
    bd_chrome.blue = shift_color(bd_chrome.blue, 0.03, theme->is_dark);

    GdkRGBA bd_ebg = e_bg;
    bd_ebg.red = shift_color(bd_ebg.red, 0.03, theme->is_dark);
    bd_ebg.green = shift_color(bd_ebg.green, 0.03, theme->is_dark);
    bd_ebg.blue = shift_color(bd_ebg.blue, 0.03, theme->is_dark);

    GdkRGBA bd_wfg = theme->window_fg.alpha >= 0.0 ? theme->window_fg : fg;
    bd_wfg.alpha = 0.45; /* Dim text for backdrop */

    GdkRGBA bd_fg = fg;
    bd_fg.alpha = 0.45;

    GdkRGBA bd_border = border;
    bd_border.alpha = 0.25;
    
    GdkRGBA bd_dialog_bg = dialog_bg_rgba;
    bd_dialog_bg.red = shift_color(bd_dialog_bg.red, 0.03, theme->is_dark);
    bd_dialog_bg.green = shift_color(bd_dialog_bg.green, 0.03, theme->is_dark);
    bd_dialog_bg.blue = shift_color(bd_dialog_bg.blue, 0.03, theme->is_dark);

    GdkRGBA bd_dialog_fg = dialog_fg_rgba;
    bd_dialog_fg.alpha = 0.45;

    GdkRGBA bd_dialog_tbg = dialog_tbg_rgba;
    bd_dialog_tbg.red = shift_color(bd_dialog_tbg.red, 0.03, theme->is_dark);
    bd_dialog_tbg.green = shift_color(bd_dialog_tbg.green, 0.03, theme->is_dark);
    bd_dialog_tbg.blue = shift_color(bd_dialog_tbg.blue, 0.03, theme->is_dark);

    GdkRGBA bd_dialog_tfg = dialog_tfg_rgba;
    bd_dialog_tfg.alpha = 0.45;

    char c_bd_chrome[64], c_bd_ebg[64], c_bd_wfg[64], c_bd_fg[64], c_bd_border[64], c_bd_dialog_bg[64], c_bd_dialog_fg[64], c_bd_dialog_tbg[64], c_bd_dialog_tfg[64];
    rgba_to_css(&bd_chrome, c_bd_chrome, sizeof(c_bd_chrome));
    rgba_to_css(&bd_ebg, c_bd_ebg, sizeof(c_bd_ebg));
    rgba_to_css(&bd_wfg, c_bd_wfg, sizeof(c_bd_wfg));
    rgba_to_css(&bd_fg, c_bd_fg, sizeof(c_bd_fg));
    rgba_to_css(&bd_border, c_bd_border, sizeof(c_bd_border));
    rgba_to_css(&bd_dialog_bg, c_bd_dialog_bg, sizeof(c_bd_dialog_bg));
    rgba_to_css(&bd_dialog_fg, c_bd_dialog_fg, sizeof(c_bd_dialog_fg));
    rgba_to_css(&bd_dialog_tbg, c_bd_dialog_tbg, sizeof(c_bd_dialog_tbg));
    rgba_to_css(&bd_dialog_tfg, c_bd_dialog_tfg, sizeof(c_bd_dialog_tfg));

    /* Card colors */
    char c_card_bg[64], c_card_fg[64];
    GdkRGBA card_bg_rgba = theme->card_bg;
    if (card_bg_rgba.alpha < 0.0) {
        /* Cards are raised above the dialog, like in Adwaita */
        float lift = theme->is_dark ? 0.08f : 0.8f;
        card_bg_rgba = dialog_bg_rgba;
        card_bg_rgba.red   += (1.f - card_bg_rgba.red)   * lift;
        card_bg_rgba.green += (1.f - card_bg_rgba.green) * lift;
        card_bg_rgba.blue  += (1.f - card_bg_rgba.blue)  * lift;
    }
    GdkRGBA card_fg_rgba = theme->card_fg.alpha >= 0.0 ? theme->card_fg : (theme->window_fg.alpha >= 0.0 ? theme->window_fg : fg);
    if (theme->card_fg.alpha < 0.0) {
        card_fg_rgba = ensure_readable(card_fg_rgba, &card_bg_rgba, theme->is_dark ? &white : &black);
    }
    rgba_to_css(&card_bg_rgba, c_card_bg, sizeof(c_card_bg));
    rgba_to_css(&card_fg_rgba, c_card_fg, sizeof(c_card_fg));

    /* (Dialog colors moved earlier to resolve compilation order) */

    /* --- If it's a default theme, only generate custom status-bar popover, editor text styles, and scrollbar! --- */
    if (is_default_theme(theme->name)) {
        char c_selection[64], c_cursor[64];
        rgba_to_css(&theme->selection, c_selection, sizeof(c_selection));
        rgba_to_css(&theme->cursor_color, c_cursor, sizeof(c_cursor));

        /* Text view highlights */
        g_string_append_printf(css,
            "textview text selection {\n"
            "  background-color: %s;\n"
            "  color: %s;\n"
            "}\n"
            "textview text {\n"
            "  caret-color: %s;\n"
            "}\n", c_selection, c_fg, c_cursor);

        append_scrollbar_css(css, NULL, "rgb(73, 152, 248)", "rgb(53, 132, 228)");

        return g_string_free(css, FALSE);
    }

    /* --- Override GTK named colors so tab/tabbar CSS picks them up --- */
    g_string_append_printf(css,
        "@define-color headerbar_bg_color %s;\n"
        "@define-color headerbar_fg_color %s;\n"
        "@define-color window_bg_color %s;\n"
        "@define-color window_fg_color %s;\n"
        "@define-color view_bg_color %s;\n"
        "@define-color view_fg_color %s;\n"
        "@define-color dialog_bg_color %s;\n"
        "@define-color dialog_fg_color %s;\n"
        "@define-color popover_bg_color %s;\n"
        "@define-color popover_fg_color %s;\n"
        "@define-color card_bg_color %s;\n"
        "@define-color card_fg_color %s;\n"
        "@define-color accent_color %s;\n"
        "@define-color accent_bg_color %s;\n"
        "@define-color accent_fg_color %s;\n",
        c_chrome, c_wfg, c_chrome, c_wfg, c_bg, c_fg,
        c_dialog_bg, c_dialog_fg, c_surface, c_pfg,
        c_card_bg, c_card_fg,
        c_accent_text, c_accent, c_accent_fg);

    /* --- Window / Root --- */
    g_string_append_printf(css,
        "window.vite-main-window, window.vite-main-window.background { background-color: %s; color: %s; }\n"
        "window.vite-main-window:backdrop, window.vite-main-window.background:backdrop { background-color: %s; color: %s; }\n",
        c_chrome, c_wfg, c_bd_chrome, c_bd_wfg);
    
    /* --- Dialog --- */
    g_string_append_printf(css,
        "dialog, .vite-preferences-dialog, .vite-about-dialog {\n"
        "    --dialog-bg-color: %s;\n"
        "    --dialog-fg-color: %s;\n"
        "    --window-bg-color: %s;\n"
        "    --window-fg-color: %s;\n"
        "}\n"
        "dialog:backdrop, .vite-preferences-dialog:backdrop, .vite-about-dialog:backdrop {\n"
        "    --dialog-bg-color: %s;\n"
        "    --dialog-fg-color: %s;\n"
        "    --window-bg-color: %s;\n"
        "    --window-fg-color: %s;\n"
        "}\n"
        "dialog headerbar, dialog .titlebar, dialog headerbar.titlebar, dialog .titlebar-box {\n"
        "    background-color: %s;\n"
        "    background: %s;\n"
        "    color: %s;\n"
        "}\n"
        "dialog:backdrop headerbar, dialog:backdrop .titlebar, dialog:backdrop headerbar.titlebar, dialog:backdrop .titlebar-box {\n"
        "    background-color: %s;\n"
        "    background: %s;\n"
        "    color: %s;\n"
        "}\n",
        c_dialog_bg, c_dialog_fg, c_dialog_bg, c_dialog_fg,
        c_bd_dialog_bg, c_bd_dialog_fg, c_bd_dialog_bg, c_bd_dialog_fg,
        c_dialog_tbg, c_dialog_tbg, c_dialog_tfg,
        c_bd_dialog_tbg, c_bd_dialog_tbg, c_bd_dialog_tfg);
    /* --- Tab bar container: use chrome bg for consistency --- */
    g_string_append_printf(css,
        ".vite-tab-bar-container { background-color: %s; }\n"
        ".vite-tab-bar-container:backdrop { background-color: transparent; }\n",
        c_chrome);

    /* --- Headerbar --- */
    g_string_append_printf(css,
        "headerbar, headerbar.titlebar {"
        "  background-color: %s; color: %s;"
        "  border-bottom: none;"
        "  box-shadow: none;"
        "}\n"
        "headerbar:backdrop, headerbar.titlebar:backdrop {"
        "  background-color: %s; color: %s;"
        "}\n", c_chrome, c_fg, c_bd_chrome, c_bd_fg);

    /* --- Find / Replace bar --- */
    g_string_append_printf(css,
        ".find-bar {"
        "  background-color: %s; color: %s;"
        "  border-top: none;"
        "}\n"
        ".find-bar:backdrop {"
        "  background-color: %s; color: %s;"
        "  border-top: none;"
        "}\n", c_chrome, c_fg, c_bd_chrome, c_bd_fg);



    /* List row hover (file list, language selector, etc.) */
    g_string_append_printf(css,
        "list row:hover, "
        "listview row:hover, "
        ".navigation-sidebar row:hover {"
        "  background-color: alpha(%s, 0.08);"
        "}\n", c_fg);

    /* --- Buttons: flat buttons in header, etc. --- */
    g_string_append_printf(css,
        "headerbar button.flat { color: %s; }\n"
        "headerbar button.flat:hover { background-color: %s; }\n"
        "headerbar button:not(.flat) { color: %s; }\n",
        c_fg, c_hover, c_fg);

    /* --- Text entries (search, find bar) --- */
    g_string_append_printf(css,
        "entry, searchentry, .find-bar entry {"
        "  background-color: %s; color: %s;"
        "  border: none;"
        "  box-shadow: none;"
        "}\n"
        "entry:backdrop, searchentry:backdrop, .find-bar entry:backdrop {"
        "  background-color: %s; color: %s;"
        "  border: none;"
        "  box-shadow: none;"
        "}\n"
        "entry:focus, searchentry:focus, .find-bar entry:focus {"
        "  background-color: %s; color: %s;"
        "  border: none;"
        "  box-shadow: 0 0 0 1px %s;"
        "}\n", c_ebg, c_efg, c_bd_ebg, c_bd_fg, c_eabg, c_eafg, c_eab);

    /* --- Dim labels --- */
    g_string_append_printf(css,
        ".dim-label { color: %s; }\n", c_dim);



    /* --- Scrollbar --- */
    char c_sb_bg[64], c_sb_hover[64], c_sb_active[64];
    rgba_to_css(&theme->scrollbar_bg, c_sb_bg, sizeof(c_sb_bg));
    rgba_to_css(&theme->scrollbar_hover, c_sb_hover, sizeof(c_sb_hover));
    rgba_to_css(&theme->scrollbar_active, c_sb_active, sizeof(c_sb_active));

    append_scrollbar_css(css, c_sb_bg, c_sb_hover, c_sb_active);

    return g_string_free(css, FALSE);
}

/* --- Public API --- */

static void
invalidate_editors_recursive(GtkWidget *widget)
{
    if (!widget) return;
    if (EDITOR_IS_WIDGET(widget)) {
        EditorWidget *ed = EDITOR_WIDGET(widget);
        SyntaxContext *ctx = editor_widget_get_syntax_context(ed);
        if (ctx) syntax_context_invalidate_cache(ctx);
        gtk_widget_queue_draw(widget);
        return;
    }

    GtkWidget *child = gtk_widget_get_first_child(widget);
    while (child) {
        invalidate_editors_recursive(child);
        child = gtk_widget_get_next_sibling(child);
    }
}

static void
invalidate_all_editors(void)
{
    GListModel *toplevels = gtk_window_get_toplevels();
    guint n_windows = g_list_model_get_n_items(toplevels);
    for (guint i = 0; i < n_windows; i++) {
        GtkWidget *win = g_list_model_get_item(toplevels, i);
        invalidate_editors_recursive(win);
        gtk_widget_queue_draw(win);
        g_object_unref(win);
    }
}

static void
on_system_theme_changed(AdwStyleManager *style_mgr G_GNUC_UNUSED, GParamSpec *pspec G_GNUC_UNUSED, gpointer user_data G_GNUC_UNUSED)
{
    /* Only auto-switch if we are specifically using the Auto theme */
    if (current_theme && g_strcmp0(current_theme->name, "Default") == 0) {
        /* Re-apply the Auto theme. theme_manager_apply_theme will check system
         * state and copy the correct Light/Dark values into the target Auto theme struct */
        theme_manager_apply_theme("Default");
    }
}

/* --- Theme Sorting --- */

/* Sort order:
 * 1. Default
 * 2. Default Dark
 * 3. Default Light
 * 4. Alphabetical (case-insensitive)
 */
static int
theme_sort_rank(const char *name)
{
    if (g_strcmp0(name, "Default") == 0) return 0;
    if (g_strcmp0(name, "Default Dark") == 0) return 1;
    if (g_strcmp0(name, "Default Light") == 0) return 2;
    return 3;
}

static int
theme_compare(const void *a, const void *b)
{
    const ViteTheme *theme_a = *(ViteTheme * const *)a;
    const ViteTheme *theme_b = *(ViteTheme * const *)b;

    int rank_a = theme_sort_rank(theme_a->name);
    int rank_b = theme_sort_rank(theme_b->name);
    if (rank_a != rank_b) return rank_a - rank_b;

    int result = g_ascii_strcasecmp(theme_a->name, theme_b->name);
    return result ? result : strcmp(theme_a->name, theme_b->name);
}

/* Parsing hundreds of themes takes most of the startup time, so it is put off until the
 * list of themes is needed. Themes loaded before keep their address. */
static void
ensure_all_themes_loaded(void)
{
    if (!all_themes || all_themes_loaded) return;
    all_themes_loaded = TRUE;

    GPtrArray *dirs = get_theme_directories();
    GPtrArray *files = g_ptr_array_new_with_free_func(g_free);
    GHashTable *scanned = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    for (guint i = 0; i < dirs->len; i++) {
        collect_theme_files(g_ptr_array_index(dirs, i), scanned, files);
    }
    load_theme_files(files);
    g_hash_table_unref(scanned);
    g_ptr_array_unref(files);
    g_ptr_array_unref(dirs);

    /* Print a warning ONLY if no external themes were loaded (we check for 3 built-ins) */
    if (all_themes->len <= 3) {
        g_warning("No external theme files found; using only built-in themes");
    }

    /* Sort themes: built-ins first, then alphabetical */
    g_ptr_array_sort(all_themes, (GCompareFunc)theme_compare);
}

/* Loads just the selected theme. file is its path inside a theme directory, see
 * theme_manager_save_selection. If this fails, apply_theme searches all themes. */
static void
load_selected_theme(const char *name, const char *file)
{
    if (find_theme(name)) return; /* built-in */

    GPtrArray *dirs = get_theme_directories();

    /* Themes of the user take precedence, whatever their file is called */
    GPtrArray *files = g_ptr_array_new_with_free_func(g_free);
    GHashTable *scanned = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    collect_theme_files(g_ptr_array_index(dirs, 0), scanned, files);
    load_theme_files(files);
    g_hash_table_unref(scanned);
    g_ptr_array_unref(files);

    for (guint i = 1; file && i < dirs->len && !find_theme(name); i++) {
        char *path = g_build_filename(g_ptr_array_index(dirs, i), file, NULL);
        ViteTheme *theme = g_file_test(path, G_FILE_TEST_IS_REGULAR) ? load_theme_file(path) : NULL;
        if (theme && g_strcmp0(theme->name, name) == 0) g_ptr_array_add(all_themes, theme);
        else theme_free(theme);
        g_free(path);
    }
    g_ptr_array_unref(dirs);
}

void
theme_manager_init(void)
{
    if (all_themes) return;
    all_themes = g_ptr_array_new_with_free_func((GDestroyNotify)theme_free);

    /* ALWAYS set up initial built-in themes first */
    ViteTheme *fallback_auto = g_new0(ViteTheme, 1);
    fallback_auto->name = g_strdup(N_("Default"));
    fallback_auto->file_path = NULL;
    /* Start with dark as dummy, will be overridden upon apply */
    set_default_dark_theme(fallback_auto);
    resolve_syntax_colors(fallback_auto, NULL);
    g_ptr_array_add(all_themes, fallback_auto);

    ViteTheme *fallback_dark = g_new0(ViteTheme, 1);
    fallback_dark->name = g_strdup(N_("Default Dark"));
    fallback_dark->file_path = NULL;
    set_default_dark_theme(fallback_dark);
    resolve_syntax_colors(fallback_dark, NULL);
    g_ptr_array_add(all_themes, fallback_dark);
    
    ViteTheme *fallback_light = g_new0(ViteTheme, 1);
    fallback_light->name = g_strdup(N_("Default Light"));
    fallback_light->file_path = NULL;
    set_default_light_theme(fallback_light);
    resolve_syntax_colors(fallback_light, NULL);
    g_ptr_array_add(all_themes, fallback_light);

    AdwStyleManager *style_mgr = adw_style_manager_get_default();

    /* Apply saved theme or default */
    char *file = NULL;
    char *saved = theme_manager_load_selection(&file);
    if (saved) {
        load_selected_theme(saved, file);
        theme_manager_apply_theme(saved);
        /* Settings of older versions have no file: add it, so that the next start is fast */
        if (!file && current_theme->file_path && g_strcmp0(current_theme->name, saved) == 0) {
            theme_manager_save_selection(saved);
        }
    } else {
        theme_manager_apply_theme("Default");
    }
    g_free(saved);
    g_free(file);
    
    /* Auto-sync with system theme if using built-ins */
    g_signal_connect(style_mgr, "notify::dark", G_CALLBACK(on_system_theme_changed), NULL);
}

void
theme_manager_cleanup(void)
{
    if (!all_themes) return; /* never initialized: another instance did the work */

    g_signal_handlers_disconnect_by_func(adw_style_manager_get_default(), on_system_theme_changed, NULL);

    if (current_css_provider) {
        gtk_style_context_remove_provider_for_display(
            gdk_display_get_default(),
            GTK_STYLE_PROVIDER(current_css_provider));
        g_object_unref(current_css_provider);
        current_css_provider = NULL;
    }

    if (all_themes) {
        g_ptr_array_unref(all_themes);
        all_themes = NULL;
        all_themes_loaded = FALSE;
    }

    if (theme_changed_listeners) {
        g_ptr_array_unref(theme_changed_listeners);
        theme_changed_listeners = NULL;
    }

    current_theme = NULL;
    override_theme = NULL;
}

int
theme_manager_get_count(void)
{
    ensure_all_themes_loaded();
    return all_themes ? (int)all_themes->len : 0;
}

const char *
theme_manager_get_name(int index)
{
    ensure_all_themes_loaded();
    if (!all_themes || index < 0 || (guint)index >= all_themes->len) return NULL;
    ViteTheme *t = g_ptr_array_index(all_themes, index);
    return t->name;
}

void
theme_manager_apply_theme(const char *theme_name)
{
    if (!all_themes || !theme_name) return;

    ViteTheme *target = find_theme(theme_name);
    if (!target) {
        ensure_all_themes_loaded();
        target = find_theme(theme_name);
    }

    if (!target) {
        g_warning("Theme '%s' not found, falling back to 'Default'", theme_name);
        if (g_strcmp0(theme_name, "Default") != 0) {
            theme_manager_apply_theme("Default");
        }
        return;
    }

    AdwStyleManager *style_mgr = adw_style_manager_get_default();

    /* Intercept "Default" and dynamically update its payload
     * to mirror Either One Dark or One Light based on system dark mode. */
    if (g_strcmp0(target->name, "Default") == 0) {
        if (adw_style_manager_get_color_scheme(style_mgr) != ADW_COLOR_SCHEME_DEFAULT) {
            adw_style_manager_set_color_scheme(style_mgr, ADW_COLOR_SCHEME_DEFAULT);
        }
        gboolean is_dark = adw_style_manager_get_dark(style_mgr);
        if (is_dark) {
            set_default_dark_theme(target);
        } else {
            set_default_light_theme(target);
        }
        resolve_syntax_colors(target, NULL);
    }

    theme_revision++;
    current_theme = target;

    /* One provider for all themes, so that its place in the cascade never changes.
     * It has to be below the CSS of the application, which is built on the named colors
     * set here and refines generic rules like "entry" for its own widgets. */
    if (!current_css_provider) {
        current_css_provider = gtk_css_provider_new();
        gtk_style_context_add_provider_for_display(
            gdk_display_get_default(),
            GTK_STYLE_PROVIDER(current_css_provider),
            GTK_STYLE_PROVIDER_PRIORITY_APPLICATION - 1);
    }

    /* Custom themes and default themes: generate and apply CSS for widget theming */
    char *css = generate_css(target);
    gtk_css_provider_load_from_string(current_css_provider, css);
    g_free(css);

    /* Set Adw color scheme based on theme darkness */
    if (g_strcmp0(target->name, "Default") == 0) {
        adw_style_manager_set_color_scheme(style_mgr, ADW_COLOR_SCHEME_DEFAULT);
    } else if (target->is_dark) {
        adw_style_manager_set_color_scheme(style_mgr, ADW_COLOR_SCHEME_FORCE_DARK);
    } else {
        adw_style_manager_set_color_scheme(style_mgr, ADW_COLOR_SCHEME_FORCE_LIGHT);
    }

    invalidate_all_editors();
    notify_theme_changed_listeners();
}

const ViteTheme *
theme_manager_get_current(void)
{
    return override_theme ? override_theme : current_theme;
}

void
theme_manager_set_print_colors(gboolean enabled)
{
    override_theme = (enabled && all_themes) ? find_theme("Default Light") : NULL;
}

guint64
theme_manager_get_revision(void)
{
    return theme_revision;
}

gulong
theme_manager_add_changed_callback(ThemeManagerChangedCallback callback, gpointer user_data, GDestroyNotify destroy)
{
    if (!callback) return 0;

    if (!theme_changed_listeners) {
        theme_changed_listeners = g_ptr_array_new_with_free_func(theme_changed_listener_free);
    }

    ThemeChangedListener *listener = g_new0(ThemeChangedListener, 1);
    listener->id = next_theme_listener_id++;
    listener->callback = callback;
    listener->user_data = user_data;
    listener->destroy = destroy;
    g_ptr_array_add(theme_changed_listeners, listener);

    return listener->id;
}

void
theme_manager_remove_changed_callback(gulong callback_id)
{
    if (!theme_changed_listeners || callback_id == 0) return;

    for (guint i = 0; i < theme_changed_listeners->len; i++) {
        ThemeChangedListener *listener = g_ptr_array_index(theme_changed_listeners, i);
        if (listener && listener->id == callback_id) {
            g_ptr_array_remove_index(theme_changed_listeners, i);
            return;
        }
    }
}

/* --- Persistence --- */

/* Path of a theme's file inside its theme directory, or NULL for built-in themes.
 * Relative, so that it stays valid if ViTE is installed elsewhere. */
static char *
get_relative_theme_file(const ViteTheme *theme)
{
    if (!theme || !theme->file_path) return NULL;

    char *result = NULL;
    GPtrArray *dirs = get_theme_directories();
    for (guint i = 0; i < dirs->len && !result; i++) {
        const char *dir = g_ptr_array_index(dirs, i);
        size_t len = strlen(dir);
        if (strncmp(theme->file_path, dir, len) == 0 && theme->file_path[len] == '/') {
            result = g_strdup(theme->file_path + len + 1);
        }
    }
    g_ptr_array_unref(dirs);
    return result;
}

static char *
get_config_path(void)
{
    return g_build_filename(g_get_user_config_dir(), "vite", "theme.conf", NULL);
}

void
theme_manager_save_selection(const char *theme_name)
{
    if (!theme_name) return;

    char *config_dir = g_build_filename(g_get_user_config_dir(), "vite", NULL);
    g_mkdir_with_parents(config_dir, 0755);
    g_free(config_dir);

    char *path = get_config_path();
    GKeyFile *kf = g_key_file_new();
    g_key_file_set_string(kf, "Theme", "name", theme_name);
    char *file = all_themes ? get_relative_theme_file(find_theme(theme_name)) : NULL;
    if (file) g_key_file_set_string(kf, "Theme", "file", file);
    g_free(file);

    GError *error = NULL;
    if (!g_key_file_save_to_file(kf, path, &error)) {
        g_warning("Could not save theme selection: %s", error->message);
        g_error_free(error);
    }

    g_key_file_free(kf);
    g_free(path);
}

char *
theme_manager_load_selection(char **file)
{
    char *path = get_config_path();
    GKeyFile *kf = g_key_file_new();
    char *result = NULL;

    if (g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL)) {
        result = g_key_file_get_string(kf, "Theme", "name", NULL);
        if (file) *file = g_key_file_get_string(kf, "Theme", "file", NULL);
    }

    g_key_file_free(kf);
    g_free(path);
    return result;
}
