#include "syntax-internal.h"
#include <string.h>

void 
syntax_highlight_xml(SyntaxContext *ctx, PangoAttrList *attrs, const char *text, size_t len, SyntaxState state)
{
    size_t cur = 0;

    /* A quoted value can go on over many lines: its quote is kept in the state above the low 8 bits */
    char quote = (char)(state >> 8);
    state &= 0xFF;

    while (cur < len) {
        if (state == STATE_IN_ML_COMMENT) {
            size_t start_pos = cur;
            while (cur + 2 < len) {
                if (text[cur] == '-' && text[cur+1] == '-' && text[cur+2] == '>') {
                    cur += 3;
                    state = STATE_ROOT;
                    break;
                }
                cur++;
            }
            if (state == STATE_IN_ML_COMMENT) cur = len;
            add_color_attr(ctx, attrs, start_pos, cur, COLOR_COMMENT);
            continue;
        }

        if (state == STATE_XML_CDATA) {
            size_t start_pos = cur;
            while (cur + 2 < len) {
                if (text[cur] == ']' && text[cur+1] == ']' && text[cur+2] == '>') {
                    cur += 3;
                    state = STATE_ROOT;
                    break;
                }
                cur++;
            }
            if (state == STATE_XML_CDATA) cur = len;
            add_color_attr(ctx, attrs, start_pos, cur, COLOR_STRING);
            continue;
        }

        if (state == STATE_XML_TAG) {
            /* Attributes and strings inside tag */
            while (cur < len && (quote || text[cur] != '>')) {
                if (quote) {
                    size_t str_start = cur;
                    while (cur < len && text[cur] != quote) cur++;
                    if (cur < len) {
                        cur++;
                        quote = 0;
                    }
                    add_color_attr(ctx, attrs, str_start, cur, COLOR_STRING);
                    continue;
                }
                if (g_ascii_isspace(text[cur])) {
                    cur++;
                    continue;
                }
                if (text[cur] == '/') {
                    add_color_attr(ctx, attrs, cur, cur + 1, COLOR_TAG);
                    cur++;
                    continue;
                }
                if (text[cur] == '<') {
                    /* The tag before was never closed, or was no tag, as in "i<n" */
                    state = STATE_ROOT;
                    break;
                }
                if (text[cur] == '"' || text[cur] == '\'') {
                    /* Only a value, after "=", can go on over many lines. Any other quote must
                       close on this line: it can be an apostrophe, as in "don't" */
                    size_t before = cur;
                    while (before > 0 && g_ascii_isspace(text[before-1])) before--;
                    if ((before > 0 && text[before-1] == '=') || memchr(text + cur + 1, text[cur], len - cur - 1)) {
                        quote = text[cur];
                        add_color_attr(ctx, attrs, cur, cur + 1, COLOR_STRING);
                    }
                    cur++;
                    continue;
                }
                if (text[cur] == '=') {
                    add_color_attr(ctx, attrs, cur, cur + 1, COLOR_OPERATOR);
                    cur++;
                    continue;
                }
                if (g_ascii_isalpha(text[cur]) || text[cur] == '_' || text[cur] == ':') {
                    size_t attr_start = cur;
                    while (cur < len && (g_ascii_isalnum(text[cur]) || text[cur] == ':' || text[cur] == '-' || text[cur] == '.' || text[cur] == '_')) {
                        cur++;
                    }
                    add_color_attr(ctx, attrs, attr_start, cur, COLOR_ATTRIBUTE);
                    continue;
                }
                cur++;
            }
            if (state == STATE_XML_TAG && cur < len && text[cur] == '>') {
                add_color_attr(ctx, attrs, cur, cur + 1, COLOR_TAG);
                cur++;
                state = STATE_ROOT;
            }
            continue;
        }

        if (state == STATE_ROOT) {
            if (g_ascii_isspace(text[cur])) {
                cur++;
                continue;
            }
            if (text[cur] == '<' && cur + 3 < len && text[cur+1] == '!' && text[cur+2] == '-' && text[cur+3] == '-') {
                state = STATE_IN_ML_COMMENT;
                size_t start_pos = cur;
                cur += 4;
                while (cur + 2 < len) {
                    if (text[cur] == '-' && text[cur+1] == '-' && text[cur+2] == '>') {
                        cur += 3;
                        state = STATE_ROOT;
                        break;
                    }
                    cur++;
                }
                if (state == STATE_IN_ML_COMMENT) cur = len;
                add_color_attr(ctx, attrs, start_pos, cur, COLOR_COMMENT);
                continue;
            }

            if (text[cur] == '<' && cur + 8 < len && strncmp(text + cur, "<![CDATA[", 9) == 0) {
                state = STATE_XML_CDATA;
                size_t start_pos = cur;
                cur += 9;
                while (cur + 2 < len) {
                    if (text[cur] == ']' && text[cur+1] == ']' && text[cur+2] == '>') {
                        cur += 3;
                        state = STATE_ROOT;
                        break;
                    }
                    cur++;
                }
                if (state == STATE_XML_CDATA) cur = len;
                add_color_attr(ctx, attrs, start_pos, cur, COLOR_STRING);
                continue;
            }

            if (text[cur] == '<' && cur + 1 < len && (g_ascii_isalpha(text[cur+1]) || strchr("/!?_:", text[cur+1]))) {
                size_t tag_start = cur;
                cur++;
                if (cur < len && text[cur] == '/') cur++; /* </ */
                
                while (cur < len && (g_ascii_isalnum(text[cur]) || text[cur] == ':' || text[cur] == '-' || text[cur] == '.' || text[cur] == '_')) {
                    cur++;
                }
                add_color_attr(ctx, attrs, tag_start, cur, COLOR_TAG);
                state = STATE_XML_TAG;
                continue;
            }

            cur++;
        }
    }
    
    set_line_end_state(ctx, state | ((guint32)(guchar)quote << 8));
}
