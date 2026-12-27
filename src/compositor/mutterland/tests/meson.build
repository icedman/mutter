subdir('wayland-test-clients')

# The same environment as Mutter's own tests, but with this plugin loaded
layer_shell_test_env = environment()
foreach name, value: test_env_variables + {
    'MUTTER_TEST_PLUGIN_PATH': mutterland_plugin.full_path(),
  }
  layer_shell_test_env.set(name, value)
endforeach

layer_shell_tests = executable('mutter-wayland-layer-shell',
  sources: [
    'layer-shell-tests.c',
    files(
      '../../../tests/meta-wayland-test-driver.c',
      '../../../tests/meta-wayland-test-runner.c',
      '../../../tests/meta-wayland-test-utils.c',
    ),
    test_driver_server_header,
    test_driver_protocol_code,
  ],
  include_directories: [tests_includes, include_directories('../../../tests')],
  c_args: [
    tests_c_args,
    '-DG_LOG_DOMAIN="mutter-wayland-layer-shell-test"',
  ],
  dependencies: libmutter_test_dep,
  install: false,
)

test('wayland-layer-shell', layer_shell_tests,
  suite: ['core', 'mutter/wayland'],
  env: layer_shell_test_env,
  depends: [
    default_plugin,
    mutterland_plugin,
    layer_shell_test_client,
    test_client,
  ],
  is_parallel: false,
  timeout: 60,
)
