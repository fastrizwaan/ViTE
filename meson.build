project('Virtual Text Editor', 'c',
  version : '0.3',
  default_options : ['warning_level=3', 'c_std=gnu11'])

add_project_arguments('-D_FILE_OFFSET_BITS=64', '-Wno-pedantic', language: 'c')

cc = meson.get_compiler('c')

gtk_dep = dependency('gtk4', version: '>= 4.0.0')
adw_dep = dependency('libadwaita-1', version: '>= 1.0.0')
m_dep = cc.find_library('m', required : false)
json_glib_dep = dependency('json-glib-1.0', version: '>= 1.0.0')
uchardet_dep = dependency('uchardet', required: false)
if uchardet_dep.found()
  add_project_arguments('-DHAVE_UCHARDET=1', language: 'c')
endif
vte_dep = dependency('vte-2.91-gtk4', required: false)
if not vte_dep.found()
  vte_dep = dependency('vte-2.91', required: false)
endif
if vte_dep.found()
  add_project_arguments('-DHAVE_VTE=1', language: 'c')
endif

i18n = import('i18n')

# Define GETTEXT_PACKAGE
add_project_arguments('-DGETTEXT_PACKAGE="vite"', language:'c')
add_project_arguments('-DLOCALEDIR="' + join_paths(get_option('prefix'), get_option('localedir')) + '"', language:'c')

sources = files(
  'src/main.c',
  'src/piece-table.c',
  'src/resource-check.c',
  'src/document.c',
  'src/undo.c',
  'src/preferences.c',
  'src/settings.c',
  'src/syntax.c',
  'src/editor-actions.c',
  'src/editor-input.c',
  'src/editor-selection.c',
  'src/editor-renderer.c',
  'src/editor-scrolling.c',
  'src/editor-search.c',
  'src/editor-utils.c',
  'src/vite-clipboard.c',
  'src/editor-clipboard.c',
  'src/editor-widget.c',
  'src/find-replace-bar.c',

  'src/status-bar.c',
  'src/tab.c',
  'src/tab-bar.c',
  'src/fading-label.c',
  'src/popover-utils.c',
  'src/compact-matches.c',
  'src/syntax-c.c',
  'src/syntax-python.c',
  'src/syntax-shell.c',
  'src/syntax-js.c',
  'src/syntax-yaml.c',
  'src/syntax-xml.c',
  'src/syntax-desktop.c',
  'src/syntax-rust.c',
  'src/syntax-markdown.c',
  'src/editor-minimap.c',
  'src/editor-print.c',
  'src/theme-manager.c'
)

subdir('po')

app_deps = [gtk_dep, adw_dep, m_dep, json_glib_dep, uchardet_dep]
if vte_dep.found()
  app_deps += [vte_dep]
endif

executable('vite',
  sources,
  dependencies : app_deps,
  install : true)

# Install desktop file, with its translations
i18n.merge_file(
  input: 'data/io.github.fastrizwaan.ViTE.desktop',
  output: 'io.github.fastrizwaan.ViTE.desktop',
  type: 'desktop',
  po_dir: 'po',
  install: true,
  install_dir: join_paths(get_option('datadir'), 'applications')
)

# Install icon
install_data(
  'data/icons/io.github.fastrizwaan.ViTE.svg',
  install_dir: join_paths(get_option('datadir'), 'icons', 'hicolor', 'scalable', 'apps')
)

# Also install to pixmaps as fallback
install_data(
  'data/icons/io.github.fastrizwaan.ViTE.svg',
  install_dir: join_paths(get_option('datadir'), 'pixmaps')
)

# Install symbolic icons
install_data(
  'data/icons/hicolor/scalable/actions/minus-symbolic.svg',
  'data/icons/hicolor/scalable/actions/plus-symbolic.svg',
  install_dir: join_paths(get_option('datadir'), 'icons', 'hicolor', 'scalable', 'actions')
)

# Reproduction Test (disabled - test file doesn't exist)
# test_sources = files(
#   'tests/reproduce_crash.c',
#   'src/piece-table.c',
#   'src/document.c',
#   'src/undo.c',
#   'src/preferences.c',
#   'src/syntax.c',
#   'src/editor-widget.c',
#   'src/find-replace-bar.c',
#   'src/tab.c',
#   'src/tab-bar.c',
#   'src/fading-label.c',
#   'src/compact-matches.c'
# )

# reproduce_crash_exe = executable('reproduce_crash',
#   test_sources,
#   dependencies : [gtk_dep, adw_dep, m_dep],
#   install : false)

# Install AppData/AppStream metadata, with its translations
i18n.merge_file(
  input: 'data/io.github.fastrizwaan.ViTE.metainfo.xml',
  output: 'io.github.fastrizwaan.ViTE.metainfo.xml',
  type: 'xml',
  po_dir: 'po',
  install: true,
  install_dir: join_paths(get_option('datadir'), 'metainfo')
)

# Install VS Code theme files
install_subdir('vscode-themes',
  install_dir: join_paths(get_option('datadir'), 'vite', 'themes'),
  strip_directory: true
)
