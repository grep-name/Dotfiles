project('myshell', 'cpp', 'c',
  version: '0.1',
  default_options: ['cpp_std=c++23', 'buildtype=release', 'warning_level=2', 'b_lto=true'])

scanner = find_program('wayland-scanner')
wp_dir = dependency('wayland-protocols').get_variable('pkgdatadir')

protocols = [
  wp_dir / 'stable/xdg-shell/xdg-shell.xml',   # needed by layer-shell
  wp_dir / 'staging/ext-session-lock/ext-session-lock-v1.xml',
  wp_dir / 'staging/cursor-shape/cursor-shape-v1.xml',
  wp_dir / 'unstable/tablet/tablet-unstable-v2.xml', # needed by cursor-shape
  wp_dir / 'unstable/idle-inhibit/idle-inhibit-unstable-v1.xml',
  meson.current_source_dir() / 'protocols/wlr-layer-shell-unstable-v1.xml',
]

generated = []
foreach xml : protocols
  generated += custom_target(input: xml, output: '@BASENAME@-client-protocol.h',
    command: [scanner, 'client-header', '@INPUT@', '@OUTPUT@'])
  generated += custom_target(input: xml, output: '@BASENAME@-protocol.c',
    command: [scanner, 'private-code', '@INPUT@', '@OUTPUT@'])
endforeach

sources = files(
  'src/main.cpp',
  'src/core/loop.cpp', 'src/core/gfx.cpp', 'src/core/text.cpp', 'src/core/theme.cpp',
  'src/wl/app.cpp',
  'src/services/hypr.cpp', 'src/services/sys.cpp', 'src/services/dbus.cpp', 'src/services/extra.cpp', 'src/services/icons.cpp',
  'src/ui/bar.cpp', 'src/ui/media.cpp', 'src/ui/osd.cpp', 'src/ui/panel.cpp', 'src/ui/lock.cpp',
  'src/ui/modal.cpp', 'src/ui/cheatsheet.cpp', 'src/ui/wallpapers.cpp', 'src/services/todo.cpp',
  'src/ui/screenshot.cpp',
)

cc = meson.get_compiler('cpp')
executable('myshell', sources, generated,
  cpp_args: ['-Wno-missing-field-initializers'],
  dependencies: [
    dependency('wayland-client'), dependency('wayland-egl'), dependency('egl'), dependency('glesv2'),
    dependency('freetype2'), dependency('harfbuzz'), dependency('fontconfig'), dependency('xkbcommon'),
    dependency('libsystemd'), dependency('pam'), dependency('threads'), dependency('zlib'),
  ],
  install: true)
