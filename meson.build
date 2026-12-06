project('plainroot-rss', 'cpp', version: '0.1.0', meson_version: '>=1.3.0',
        default_options: ['cpp_std=c++23', 'warning_level=3'])

toolkit = dependency('plainroot-toolkit', version: '>=0.22.12')
ui = dependency('plainroot-ui', version: '>=0.34.11')
net = dependency('plainroot-net')
image = dependency('plainroot-image')
render = dependency('plainroot-render')
core = dependency('plainroot-core')
notifications = dependency('plainroot-notifications', version: '>=0.8.0')
i18n = dependency('plainroot-i18n')
glib = dependency('glib-2.0', version: '>=2.66')
curl = dependency('libcurl')
gio = dependency('gio-2.0')
bidi = dependency('fribidi')
png = dependency('libpng', version: '>=1.6')
xml = dependency('libxml-2.0')
sqlite = dependency('sqlite3', version: '>=3.35')

model_sources = files('src/feed.cpp', 'src/store.cpp')
model_dependencies = [glib, curl, xml, sqlite]
executable('plainroot-rss', model_sources,
  ['src/main.cpp', 'src/reader.cpp', 'src/reader_view.cpp', 'src/reader_rows.cpp', 'src/reader_images.cpp',
   'src/reader_notifications.cpp'],
  dependencies: [toolkit, ui, net, image, render, core, notifications, i18n, gio, bidi, png] + model_dependencies,
  install: true)

model_test = executable('rss-model-test', model_sources, 'tests/model_test.cpp',
  include_directories: include_directories('src'),
  dependencies: model_dependencies,
  build_by_default: get_option('build_tests'))
test('Feed parsing, filtering, persistence and notification opt-in', model_test)

install_data('data/org.plainroot.Rss.desktop',
  install_dir: get_option('datadir') / 'applications')
subdir('po')
