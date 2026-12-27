layer_shell_test_client = executable('layer-shell',
  sources: [
    'layer-shell.c',
    wayland_test_client_utils,
    layer_shell_protocol[0],
    layer_shell_protocol[1],
  ],
  include_directories: [
    tests_includes,
    include_directories('../..'),
    include_directories('../../../../tests/wayland-test-clients'),
  ],
  c_args: tests_c_args,
  dependencies: wayland_test_client_utils_deps,
  install: false,
)
