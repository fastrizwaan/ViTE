#include "syntax-internal.h"
#include <string.h>

static const char *rust_keywords[] = {
    "as", "async", "await", "break", "const", "continue", "crate", "dyn", "else", 
    "enum", "extern", "false", "fn", "for", "if", "impl", "in", "let", "loop", 
    "match", "mod", "move", "mut", "pub", "ref", "return", 
    "static", "struct", "super", "trait", "true", "type", "unsafe", "use", 
    "where", "while", "abstract", "become", "box", "do", "final", "macro", 
    "override", "priv", "typeof", "unsized", "virtual", "yield", "try", "union",
    NULL
};

static const char *rust_types[] = {
    "bool", "char", "i8", "i16", "i32", "i64", "i128", "isize", 
    "u8", "u16", "u32", "u64", "u128", "usize", "f32", "f64", "str", 
    "String", "Vec", "Option", "Result", "Box", "Rc", "Arc", "Cell", "RefCell",
    "HashMap", "BTreeMap", "HashSet", "BTreeSet", "LinkedList", "BinaryHeap",
    NULL
};

static const char *rust_constants[] = {
    "true", "false", "Some", "None", "Ok", "Err", NULL
};

/* Inside a raw string r#"..."#; the number of # is added to this */
#define RUST_RAW_STRING 0x100

void 
syntax_highlight_rust(SyntaxContext *ctx, PangoAttrList *attrs, const char *text, size_t len, SyntaxState state)
{
    size_t cur = 0;
    int paren_depth = get_line_start_bracket_depth(ctx);

    while (cur < len) {
        /* Nested Block Comments */
        if (state >= RUST_RAW_STRING) {
            /* Ends at a quote followed by as many # as it started with */
            size_t hashes = state - RUST_RAW_STRING;
            size_t start_pos = cur;
            while (cur < len && state != STATE_ROOT) {
                size_t n = 0;
                if (text[cur] == '"') {
                    while (n < hashes && cur + 1 + n < len && text[cur + 1 + n] == '#') n++;
                    if (n == hashes) state = STATE_ROOT;
                }
                cur += 1 + n;
            }
            add_color_attr(ctx, attrs, start_pos, cur, COLOR_STRING);
            continue;
        }

        if (state >= STATE_RUST_ML_COMMENT) {
            size_t start_pos = cur;
            while (cur + 1 < len) {
                 if (text[cur] == '/' && text[cur+1] == '*') {
                      state++;
                      cur += 2;
                      continue;
                 }
                 if (text[cur] == '*' && text[cur+1] == '/') {
                      state--;
                      cur += 2;
                      if (state < STATE_RUST_ML_COMMENT) {
                          state = STATE_ROOT;
                          break;
                      }
                      continue;
                 }
                 cur++;
            }
            if (state >= STATE_RUST_ML_COMMENT) cur = len; 
            add_color_attr(ctx, attrs, start_pos, cur, COLOR_COMMENT);
            continue;
        }

        /* String State */
        if (state == STATE_IN_DOUBLE_QUOTE) {
            size_t start_pos = cur;
            while (cur < len) {
                if (text[cur] == '"') {
                    add_color_attr(ctx, attrs, start_pos, cur + 1, COLOR_STRING);
                    cur++;
                    state = STATE_ROOT;
                    start_pos = cur; 
                    break;
                }
                if (text[cur] == '\\') {
                    add_color_attr(ctx, attrs, start_pos, cur, COLOR_STRING);
                    size_t esc_start = cur;
                    cur++;
                    if (cur < len) cur++; 
                    add_color_attr(ctx, attrs, esc_start, cur, COLOR_BUILTIN);
                    start_pos = cur;
                    continue; 
                }
                cur++;
            }
            if (state == STATE_IN_DOUBLE_QUOTE) {
                add_color_attr(ctx, attrs, start_pos, cur, COLOR_STRING);
            }
            continue;
        }

        if (state == STATE_ROOT) {
            /* Whitespace */
            if (g_ascii_isspace(text[cur])) {
                cur++;
                continue;
            }

            /* Punctuation (Braces, parens, semicolons, etc) */
            if (strchr(".,;", text[cur])) {
                add_color_attr(ctx, attrs, cur, cur + 1, COLOR_PUNCTUATION);
                cur++;
                continue;
            }

            /* Comments */
            if (text[cur] == '/' && cur+1 < len) {
                if (text[cur+1] == '/') {
                    add_color_attr(ctx, attrs, cur, len, COLOR_COMMENT);
                    cur = len;
                    continue;
                }
                if (text[cur+1] == '*') {
                    state = STATE_RUST_ML_COMMENT;
                    cur += 2;
                    add_color_attr(ctx, attrs, cur - 2, cur, COLOR_COMMENT);
                    continue;
                }
            }

            /* Raw Strings r#... */
            if (text[cur] == 'r' || (text[cur] == 'b' && cur + 1 < len && text[cur+1] == 'r')) {
                size_t p = cur + (text[cur] == 'b' ? 2 : 1);
                size_t hashes = 0;
                while (p < len && text[p] == '#') { p++; hashes++; }
                if (p < len && text[p] == '"') {
                    add_color_attr(ctx, attrs, cur, p + 1, COLOR_STRING);
                    cur = p + 1;
                    state = RUST_RAW_STRING + hashes;
                    continue;
                }
            }

            /* Byte Strings b"..." */
            if (text[cur] == 'b' && cur + 1 < len && text[cur+1] == '"') {
                size_t start_pos = cur;
                cur += 2; 
                add_color_attr(ctx, attrs, start_pos, cur, COLOR_STRING);
                state = STATE_IN_DOUBLE_QUOTE;
                continue;
            }

            /* Standard Strings "..." */
            if (text[cur] == '"') {
                size_t start_pos = cur;
                cur++;
                add_color_attr(ctx, attrs, start_pos, cur, COLOR_STRING);
                state = STATE_IN_DOUBLE_QUOTE;
                continue;
            }

            /* Characters '...' */
            if (text[cur] == '\'') {
                size_t start_pos = cur;
                
                // Lifetime 'ident
                if (cur + 1 < len && (g_ascii_isalpha(text[cur+1]) || text[cur+1] == '_')) {
                     gboolean is_char = FALSE;
                     size_t p = cur + 1;
                     if (p < len && text[p] == '\\') { p+=2; } else { p++; } 
                     if (p < len && text[p] == '\'') { is_char = TRUE; }
                     
                     if (is_char) {
                         p = cur + 1;
                         if (text[p] == '\\') {
                              add_color_attr(ctx, attrs, start_pos, p, COLOR_STRING);
                              add_color_attr(ctx, attrs, p, p+2, COLOR_BUILTIN);
                              p += 2;
                              add_color_attr(ctx, attrs, p, p+1, COLOR_STRING);
                              cur = p + 1;
                         } else {
                              cur = p + 1;
                              add_color_attr(ctx, attrs, start_pos, cur, COLOR_STRING);
                         }
                         continue;
                     } else {
                         // Lifetime -> Yellow (d_type)
                         cur++;
                         while (cur < len && (g_ascii_isalnum(text[cur]) || text[cur] == '_')) cur++;
                         add_color_attr(ctx, attrs, start_pos, cur, COLOR_TYPE); 
                         continue;
                     }
                } else if (cur + 1 < len && text[cur+1] == '\\') {
                    // Escaped char '\n', '\'' or '\u{1F600}'
                    size_t p = cur + 3;
                    while (p < len && text[p] != '\'') p++;
                    if (p < len) {
                        add_color_attr(ctx, attrs, cur, cur+1, COLOR_STRING);
                        add_color_attr(ctx, attrs, cur+1, p, COLOR_BUILTIN);
                        add_color_attr(ctx, attrs, p, p+1, COLOR_STRING);
                        cur = p + 1;
                        continue;
                    }
                } else if (cur + 1 < len) {
                    // Any other character, such as '(' or '1'
                    size_t p = cur + 2;
                    while (p < len && ((unsigned char)text[p] & 0xC0) == 0x80) p++;
                    if (p < len && text[p] == '\'') {
                        add_color_attr(ctx, attrs, cur, p + 1, COLOR_STRING);
                        cur = p + 1;
                        continue;
                    }
                }
                
                add_color_attr(ctx, attrs, cur, cur + 1, COLOR_PUNCTUATION);
                cur++;
                continue;
            }

            /* Attributes #[...] or #![...] */
            if (text[cur] == '#' && cur + 1 < len && (text[cur+1] == '[' || text[cur+1] == '!')) {
                // Highlight # and ! as Grey
                add_color_attr(ctx, attrs, cur, cur+1, COLOR_MEMBER); // #
                cur++;
                if (cur < len && text[cur] == '!') {
                     add_color_attr(ctx, attrs, cur, cur+1, COLOR_MEMBER); // !
                     cur++;
                }
                // now at [
                if (cur < len && text[cur] == '[') {
                     add_bracket_attr(ctx, attrs, cur, TRUE, &paren_depth);
                     cur++;
                     
                     // Parse inside attribute
                     while (cur < len && text[cur] != ']') {
                         if (g_ascii_isspace(text[cur])) {
                             cur++;
                             continue;
                         }
                         
                         // Brackets by depth; commas and equals -> Grey
                         if (strchr("(),=", text[cur])) {
                             if (strchr("()", text[cur])) add_bracket_attr(ctx, attrs, cur, text[cur] == '(', &paren_depth);
                             else add_color_attr(ctx, attrs, cur, cur+1, COLOR_MEMBER);
                             cur++;
                             continue;
                         }
                         
                         // String inside attribute -> Green
                         if (text[cur] == '"') {
                             size_t s_start = cur;
                             cur++;
                             while (cur < len && text[cur] != '"') {
                                 if (text[cur] == '\\') cur++;
                                 cur++;
                             }
                             if (cur < len) cur++;
                             add_color_attr(ctx, attrs, s_start, cur, COLOR_STRING);
                             continue;
                         }
                         
                         // Identifiers
                         if (g_ascii_isalpha(text[cur]) || text[cur] == '_') {
                             size_t id_start = cur;
                             while (cur < len && (g_ascii_isalnum(text[cur]) || text[cur] == '_')) cur++;
                             
                             // Check context: are we inside parens? 
                             // Simplified: Treat all identifiers inside #[...] as Yellow (types/args) unless it's the very first one?
                             // Actually, user wants "derive" or "route" to be Grey, and inner args Yellow.
                             // But tracking "first" is hard in a simple loop without state.
                             // Heuristic: If followed by '(', it's likely the attribute name -> Grey.
                             // Else -> Yellow.
                             
                             size_t p = cur;
                             while (p < len && g_ascii_isspace(text[p])) p++;
                             if (p < len && text[p] == '(') {
                                 add_color_attr(ctx, attrs, id_start, cur, COLOR_MEMBER); // Attribute Name (derive, route)
                             } else {
                                 // Check if it's a key in key="value". If next char is =, then Grey.
                                 if (p < len && text[p] == '=') {
                                     add_color_attr(ctx, attrs, id_start, cur, COLOR_MEMBER); // Key
                                 } else {
                                     add_color_attr(ctx, attrs, id_start, cur, COLOR_TYPE); // Value/Arg (Yellow)
                                 }
                             }
                             continue;
                         }
                         
                         cur++;
                     }
                     
                     // closing ]
                     if (cur < len && text[cur] == ']') {
                         add_bracket_attr(ctx, attrs, cur, FALSE, &paren_depth);
                         cur++;
                     }
                     continue;
                }
            }

            /* Numbers */
            if (g_ascii_isdigit(text[cur])) {
                size_t start_pos = cur;
                if (text[cur] == '0' && cur+1 < len && strchr("xXbBoO", text[cur+1])) {
                    cur += 2;
                    while (cur < len && (g_ascii_isxdigit(text[cur]) || text[cur] == '_')) cur++;
                } else {
                    while (cur < len && (g_ascii_isdigit(text[cur]) || text[cur] == '_' || text[cur] == '.')) {
                         if (text[cur] == '.') {
                             if (cur+1 < len && (text[cur+1] == '.' || g_ascii_isalpha(text[cur+1]))) {
                                 break;
                             }
                         }
                         cur++;
                    }
                    if (cur < len && (text[cur] == 'e' || text[cur] == 'E')) {
                        cur++;
                        if (cur < len && (text[cur] == '+' || text[cur] == '-')) cur++;
                        while (cur < len && (g_ascii_isdigit(text[cur]) || text[cur] == '_')) cur++;
                    }
                }
                while (cur < len && (g_ascii_isalnum(text[cur]))) cur++; 
                
                add_color_attr(ctx, attrs, start_pos, cur, COLOR_NUMBER);
                continue;
            }

            /* Identifiers */
            if (g_ascii_isalpha(text[cur]) || text[cur] == '_') {
                size_t start_pos = cur;
                while (cur < len && (g_ascii_isalnum(text[cur]) || text[cur] == '_')) cur++;
                size_t word_len = cur - start_pos;
                const char *word = text + start_pos;

                // Handle Self/self specifically
                if ((word_len == 4 && strncmp(word, "self", 4) == 0) || 
                    (word_len == 4 && strncmp(word, "Self", 4) == 0)) {
                    add_color_attr(ctx, attrs, start_pos, cur, COLOR_TYPE);
                    continue;
                }

                if (cur < len && text[cur] == '!') {
                    cur++; 
                    add_color_attr(ctx, attrs, start_pos, cur, COLOR_FUNCTION); 
                    continue;
                }
                
                size_t p = cur;
                while (p < len && g_ascii_isspace(text[p])) p++;
                if (p < len && text[p] == '(') {
                    if (is_word_in_list(word, word_len, rust_keywords)) {
                        add_color_attr(ctx, attrs, start_pos, cur, COLOR_KEYWORD);
                    } else {
                        add_color_attr(ctx, attrs, start_pos, cur, COLOR_FUNCTION);
                    }
                    continue;
                }

                if (is_word_in_list(word, word_len, rust_keywords)) {
                     add_color_attr(ctx, attrs, start_pos, cur, COLOR_KEYWORD);
                } else if (is_word_in_list(word, word_len, rust_types)) {
                     add_color_attr(ctx, attrs, start_pos, cur, COLOR_TYPE);
                } else if (is_word_in_list(word, word_len, rust_constants)) {
                     add_color_attr(ctx, attrs, start_pos, cur, COLOR_CONSTANT);
                } else if (g_ascii_isupper(word[0])) {
                     add_color_attr(ctx, attrs, start_pos, cur, COLOR_TYPE);
                } else {
                     add_color_attr(ctx, attrs, start_pos, cur, COLOR_VARIABLE);
                }
                continue;
            }

            /* Punctuation / Operators */
            /* Rainbow Brackets */
            if (strchr("([{", text[cur])) {
                 add_bracket_attr(ctx, attrs, cur, TRUE, &paren_depth);
                 cur++;
                 continue;
            }
            if (strchr(")]}", text[cur])) {
                 add_bracket_attr(ctx, attrs, cur, FALSE, &paren_depth);
                 cur++;
                 continue;
            }

            if (strchr(",.;", text[cur])) {
                 add_color_attr(ctx, attrs, cur, cur + 1, COLOR_PUNCTUATION);
                 cur++;
                 continue;
            }
            if (strchr("+-*/%=&|<>!^:", text[cur])) {
                 if (cur + 1 < len) {
                      // Check for compound operators
                      if (text[cur+1] == '=' || (text[cur] == '-' && text[cur+1] == '>') || 
                          (text[cur] == ':' && text[cur+1] == ':') ||
                          (text[cur] == '&' && text[cur+1] == '&') || // &&
                          (text[cur] == '|' && text[cur+1] == '|')) { // ||
                          
                          // && and || -> Cyan
                          if ((text[cur] == '&' && text[cur+1] == '&') || 
                              (text[cur] == '|' && text[cur+1] == '|')) {
                              add_color_attr(ctx, attrs, cur, cur + 2, COLOR_LOGICAL);
                          } else {
                              // compound ops like ==, +=, etc -> Cyan
                              add_color_attr(ctx, attrs, cur, cur + 2, COLOR_LOGICAL);
                          }
                          cur += 2;
                          continue;
                      }
                 }
                 
                 // Single Char Operator
                 // Check for '&' -> Grey
                 if (text[cur] == '&') {
                     add_color_attr(ctx, attrs, cur, cur + 1, COLOR_MEMBER); // Grey
                 } else {
                     add_color_attr(ctx, attrs, cur, cur + 1, COLOR_LOGICAL); // Cyan
                 }
                 cur++;
                 continue;
            }

            cur++;
        } else {
            // Unknown state fallthrough
            state = STATE_ROOT;
            cur++;
        }
    }

    set_line_end_state_with_depth(ctx, state, paren_depth);
}
