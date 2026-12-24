#ifndef SYNTAX_INTERNAL_H
#define SYNTAX_INTERNAL_H

#include "syntax.h"
#include "theme-manager.h"

/* --- Internal Structures --- */

typedef struct {
    size_t start_off;
    size_t end_off;
    SyntaxLanguage language;
} SyntaxRangeOverride;

/* What one line passes on to the next */
typedef struct {
    guint32 state;         /* SyntaxState; some languages keep more in the higher bits */
    guint32 depth;         /* brackets still open */
    guint32 heredoc;       /* shell: hash of the word that ends the here-document, or 0 */
    guint32 region;        /* range override that was active: its index + 1, 0 for none */
    guint32 region_state;
    guint32 region_depth;
    guint32 region_heredoc;
} SyntaxLineState;

struct _SyntaxContext {
    int ref_count;
    SyntaxLanguage lang;
    
    /* State tracking: element i is the SyntaxLineState AFTER line i */
    GArray *state_chain;

    /* The line being processed: what it starts with, and what the highlighter leaves */
    guint32 start_depth;
    guint32 end_state;
    guint32 end_depth;
    guint32 heredoc; /* read and changed by the shell highlighter */

    /* Absolute byte-range regional language overrides */
    GArray *range_overrides;

    /* Cache: maps line_index -> SyntaxCacheEntry* */
    GPtrArray *line_cache;
    
    /* Regexes (Shared or Specific) */
    /* Bash */
    GRegex *sh_keywords;
    GRegex *sh_builtins;
    GRegex *sh_comment;
    GRegex *sh_variable;
    GRegex *sh_string;
    GRegex *sh_string_sq;

    /* Javascript */
    GRegex *js_keywords; /* Just re-using for list check mostly */
    
    /* XML */
    GRegex *xml_tag_open;
    GRegex *xml_tag_close;
    GRegex *xml_attr;
    GRegex *xml_comment_start;
    GRegex *xml_comment_end;
    GRegex *xml_cdata_start;
    GRegex *xml_cdata_end;
    GRegex *xml_string_dq;

    /* Desktop Entry */
    GRegex *desktop_comment;
    GRegex *desktop_section; /* [Section] */
    GRegex *desktop_key;     /* Key= */
    GRegex *desktop_arg;     /* %f %u etc */
    GRegex *desktop_string_dq;
    GRegex *desktop_string_sq;

    size_t valid_up_to;  /* Number of lines with valid state in state_chain */
};

/* Cache entry structure */
typedef struct {
    guint content_hash;
    SyntaxLineState start;
    SyntaxLineState end;
    PangoAttrList *attrs;
} SyntaxCacheEntry;

/* --- Color System (Theme-Driven) --- */

/* Add a syntax-colored attribute using a ViteColorSlot.
   Looks up the actual color from the current theme using the context's language. */
void add_color_attr(SyntaxContext *ctx, PangoAttrList *attrs, int start, int end, ViteColorSlot slot);

/* Color a bracket by how deeply it is nested, and update the depth */
void add_bracket_attr(SyntaxContext *ctx, PangoAttrList *attrs, size_t pos, gboolean opening, int *depth);

/* --- Helper Functions --- */
/* How a highlighter ends its line. The first keeps the number of open brackets. */
void set_line_end_state(SyntaxContext *ctx, SyntaxState state);
void set_line_end_state_with_depth(SyntaxContext *ctx, SyntaxState state, int bracket_depth);
int get_line_start_bracket_depth(SyntaxContext *ctx);

gboolean is_all_caps(const char *s, size_t len);
gboolean is_word_in_list(const char *word, size_t len, const char **list);

/* Language Specific Handlers */
void syntax_highlight_c(SyntaxContext *ctx, PangoAttrList *attrs, const char *text, size_t len, SyntaxState state);
void syntax_highlight_python(SyntaxContext *ctx, PangoAttrList *attrs, const char *text, size_t len, SyntaxState state);
void syntax_highlight_bash(SyntaxContext *ctx, PangoAttrList *attrs, const char *text, size_t len, SyntaxState state);
void syntax_highlight_js(SyntaxContext *ctx, PangoAttrList *attrs, const char *text, size_t len, SyntaxState state);
void syntax_highlight_json(SyntaxContext *ctx, PangoAttrList *attrs, const char *text, size_t len, SyntaxState state);
void syntax_highlight_yaml(SyntaxContext *ctx, PangoAttrList *attrs, const char *text, size_t len, SyntaxState state);
void syntax_highlight_xml(SyntaxContext *ctx, PangoAttrList *attrs, const char *text, size_t len, SyntaxState state);
void syntax_highlight_desktop(SyntaxContext *ctx, PangoAttrList *attrs, const char *text, size_t len, SyntaxState state);
void syntax_highlight_rust(SyntaxContext *ctx, PangoAttrList *attrs, const char *text, size_t len, SyntaxState state);
void syntax_highlight_markdown(SyntaxContext *ctx, PangoAttrList *attrs, const char *text, size_t len, SyntaxState state);

#endif
