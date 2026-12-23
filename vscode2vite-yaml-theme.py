#!/usr/bin/env python3

import sys
import json
import re
import os

UI_MAPPING = {
    "editor.background": "editor_bg",
    "editor.foreground": "editor_fg",
    "editorGutter.background": "gutter_bg",
    "editorLineNumber.foreground": "gutter_fg",
    "editorLineNumber.activeForeground": "gutter_active_fg",
    "editor.lineHighlightBackground": "line_highlight",
    "editor.selectionBackground": "selection",
    "editorCursor.foreground": "cursor_color",
    "editor.findMatchBackground": "find_match",
    "editor.findMatchHighlightBackground": "find_match_highlight",
    
    "tab.activeBackground": "tab_active_bg",
    "tab.activeForeground": "tab_active_fg",
    "tab.inactiveBackground": "tab_inactive_bg",
    "tab.inactiveForeground": "tab_inactive_fg",
    "tab.border": "tab_border",
    
    "titleBar.activeBackground": "titlebar_bg",
    "titleBar.activeForeground": "titlebar_fg",
    "statusBar.background": "statusbar_bg",
    "statusBar.foreground": "statusbar_fg",
    
    "scrollbarSlider.background": "scrollbar_bg",
    "scrollbarSlider.hoverBackground": "scrollbar_hover",
    "scrollbarSlider.activeBackground": "scrollbar_active",
    
    "sideBar.background": "window_bg",
    "sideBar.foreground": "window_fg",
    "dropdown.background": "popover_bg",
    "dropdown.foreground": "popover_fg",
    "editorWidget.background": "dialog_bg",
    "editorWidget.foreground": "dialog_fg",
    "editorGroup.border": "border_color",
    "list.hoverBackground": "hover_bg",
    "descriptionForeground": "dim_fg",
    
    "input.background": "entry_bg",
    "input.foreground": "entry_fg",
    "input.border": "entry_border",
    "focusBorder": "entry_active_border"
}

# The first of these that is not just another gray becomes the accent color.
# Without one, ViTE picks a syntax color.
ACCENT_KEYS = ["button.background", "activityBarBadge.background", "badge.background",
               "progressBar.background", "textLink.foreground", "focusBorder"]

def find_accent(colors):
    for key in ACCENT_KEYS:
        value = colors.get(key) or ""
        if re.fullmatch(r'#[0-9a-fA-F]{6}', value):
            rgb = [int(value[i:i + 2], 16) for i in (1, 3, 5)]
            if max(rgb) - min(rgb) >= 64:
                return value
    return None

def clean_json(text):
    """Remove comments and trailing commas, but not inside of strings."""
    string = r'"(?:\\.|[^"\\])*"'
    text = re.sub(string + r'|/\*.*?\*/|//[^\r\n]*',
                  lambda m: m.group(0) if m.group(0).startswith('"') else "", text, flags=re.DOTALL)
    return re.sub(string + r'|,(?=\s*[}\]])',
                  lambda m: m.group(0) if m.group(0).startswith('"') else "", text)

def is_dark_theme(theme_data, colors):
    """The background decides, the type is optional."""
    m = re.fullmatch(r'#([0-9a-fA-F]{3,8})', colors.get("editor.background") or "")
    if m:
        h = m.group(1)
        if len(h) < 6:
            h = "".join(c * 2 for c in h)
        r, g, b = (int(h[i:i + 2], 16) for i in (0, 2, 4))
        return r * 0.299 + g * 0.587 + b * 0.114 < 127.5
    return theme_data.get("type", "dark") not in ("light", "vs", "hc-light")

def convert_theme(input_file, output_file):
    with open(input_file, 'r', encoding='utf-8-sig') as f:
        raw_json = f.read()
        
    cleaned_json = clean_json(raw_json)
    
    try:
        theme_data = json.loads(cleaned_json)
    except json.JSONDecodeError as e:
        print(f"Error parsing JSON: {e}")
        sys.exit(1)
        
    theme_name = theme_data.get("name", os.path.splitext(os.path.basename(input_file))[0])
    colors = theme_data.get("colors", {})
    is_dark = str(is_dark_theme(theme_data, colors)).lower()
    token_colors = theme_data.get("tokenColors", [])
    
    yaml_lines = []
    yaml_lines.append(f"version: 1")
    yaml_lines.append(f"name: \"{theme_name} (Converted)\"")
    yaml_lines.append(f"is_dark: {is_dark}")
    yaml_lines.append("")
    yaml_lines.append("ui:")
    
    mapped_ui = {}
    for vscode_key, vite_key in UI_MAPPING.items():
        if colors.get(vscode_key):
            mapped_ui[vite_key] = colors[vscode_key]
            
    accent = find_accent(colors)
    if accent:
        mapped_ui["accent_bg"] = accent

    # Apply standard fallbacks for missing critical UI colors
    if "gutter_bg" not in mapped_ui and "editor_bg" in mapped_ui:
        mapped_ui["gutter_bg"] = mapped_ui["editor_bg"]
    if "gutter_active_fg" not in mapped_ui and "editor_fg" in mapped_ui:
        mapped_ui["gutter_active_fg"] = mapped_ui["editor_fg"]
        
    for vite_key, color in mapped_ui.items():
        yaml_lines.append(f"  {vite_key}: \"{color}\"")
        
    yaml_lines.append("")
    yaml_lines.append("syntax:")
    yaml_lines.append("  common:")
    
    for token in token_colors:
        scope = token.get("scope")
        settings = token.get("settings", {})
        
        if not scope or not settings:
            continue
            
        fg = settings.get("foreground", "")
        font_style = settings.get("fontStyle")
        if font_style is not None:
            # An empty style is a rule too: it resets the style of broader scopes
            styles = [s for s in ("bold", "italic", "underline") if s in font_style]
            font_style = " ".join(styles) or "normal"
        else:
            font_style = ""
        
        if not fg and not font_style:
            continue
            
        val_str = f"{fg} {font_style}".strip()
        
        if isinstance(scope, str):
            scopes = [s.strip() for s in scope.split(",")]
        elif isinstance(scope, list):
            scopes = scope
        else:
            continue
            
        for s in scopes:
            if s:
                yaml_lines.append(f"    {s}: \"{val_str}\"")
                
    with open(output_file, 'w', encoding='utf-8') as f:
        f.write("\n".join(yaml_lines) + "\n")
        
    print(f"Successfully converted {input_file} to {output_file}")

if __name__ == "__main__":
    if len(sys.argv) < 2:
        print("Usage: python3 vscode2vite-yaml-theme.py <input.json> [output.yaml]")
        sys.exit(1)
        
    input_file = sys.argv[1]
    
    if len(sys.argv) >= 3:
        output_file = sys.argv[2]
    else:
        base_name = os.path.splitext(os.path.basename(input_file))[0]
        output_file = f"{base_name}.yaml"
        
    convert_theme(input_file, output_file)
