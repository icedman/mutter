default_plugin_c_args = [
  '-fPIC',
  '-DG_LOG_DOMAIN="mutter"',
  '-DGETTEXT_PACKAGE="@0@"'.format(meson.project_name()),
]

default_plugin = shared_module('default',
  sources: [
    'commands.c',
    'commands.h',
    'default.c',
    'gestures.c',
    'gestures.h',
    'keybindings.c',
    'keybindings.h',
    'layer-shell.c',
    'layer-shell.h',
    'layout-anim.c',
    'layout-anim.h',
    'layout-manager.c',
    'layout-manager.h',
    'layout-tree.c',
    'layout-tree.h',
    'layout-focus.c',
    'layout-focus.h',
    'plugin-config.c',
    'plugin-config.h',
    'wallpaper.c',
    'wallpaper.h',
    'window-behavior.c',
    'window-behavior.h',
    'window-border.c',
    'window-border.h',
    'workspace-grab.h',
    'xdg-decoration.c',
    'xdg-decoration.h',
  ] + wayland_protocol_sources + wayland_protocol_server_headers,
  include_directories: mutter_includes,
  c_args: default_plugin_c_args,
  dependencies: [
    glib_dep,
    json_glib_dep,
    gsettings_desktop_schemas_dep,
    libmutter_dep,
    gvdb_dep,
    wayland_server_dep,
  ],
  install_dir: pkglibdir / 'plugins',
  install_rpath: pkglibdir,
  install: true,
)

# Pure layout logic (GLib only) and its unit tests. Not part of the plugin yet.
if have_tests
  layout_tests = executable('mutter-layout-tests',
    sources: [
      'layout-tree.c',
      'layout-tree.h',
      'layout-focus.c',
      'layout-focus.h',
      'tests/layout-tests.c',
    ],
    include_directories: mutter_includes,
    c_args: ['-DG_LOG_DOMAIN="mutter-layout-tests"'],
    dependencies: [ glib_dep ],
    install: false,
  )
  test('layout-tests', layout_tests, suite: ['layout', 'unit'])
endif
