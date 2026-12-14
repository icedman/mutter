default_plugin_c_args = [
  '-fPIC',
  '-DG_LOG_DOMAIN="mutter"',
  '-DGETTEXT_PACKAGE="@0@"'.format(meson.project_name()),
]

default_plugin = shared_module('default',
  sources: [
    'default.c',
    'layer-shell.c',
    'layer-shell.h',
    'wallpaper.c',
    'wallpaper.h',
    'window-behavior.c',
    'window-behavior.h',
    'window-border.c',
    'window-border.h',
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
