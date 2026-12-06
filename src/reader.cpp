#include "reader.hpp"

#include <plainroot/i18n/i18n.h>
#include <plainroot/ui/content.h>
#include <plainroot/ui/style.h>

#include <gio/gio.h>
#include <glib-unix.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <unistd.h>

namespace plainroot::rss {
namespace {

uint32_t direction() {
  return plainroot_i18n_get_layout_direction_v1() == PLAINROOT_I18N_LAYOUT_DIRECTION_RTL
      ? PLAINROOT_UI_TEXT_RTL : PLAINROOT_UI_TEXT_LTR;
}

std::string field(plainroot_ui_widget *widget) {
  const char *text = nullptr;
  uint32_t length = 0;
  if (plainroot_ui_text_field_get_text_v1(widget, &text, &length) != PLAINROOT_UI_RESULT_OK)
    return {};
  return {text, length};
}

void set_text(plainroot_ui_widget *widget, std::string_view text) {
  (void)plainroot_ui_widget_set_text_v1(widget, text.data(), text.size());
}

std::array<uint8_t, 32 * 32 * 4> rss_icon() {
  std::array<uint8_t, 32 * 32 * 4> image{};
  for (int y = 0; y < 32; ++y) {
    for (int x = 0; x < 32; ++x) {
      const auto radius = std::hypot(x - 8.0, y - 24.0);
      const bool arcs = x >= 8 && y <= 24 &&
          (std::abs(radius - 8.0) < 1.5 || std::abs(radius - 15.0) < 1.5);
      if (radius < 2.5 || arcs) {
        auto *pixel = &image[4 * (y * 32 + x)];
        pixel[0] = 226;
        pixel[1] = 112;
        pixel[2] = 30;
        pixel[3] = 255;
      }
    }
  }
  return image;
}

std::string hyprland_control() {
  const auto *instance = g_getenv("HYPRLAND_INSTANCE_SIGNATURE");
  if (!instance || !*instance) return {};
  const std::filesystem::path name(instance);
  if (name != name.filename() || name == "." || name == "..") return {};
  const auto socket = std::filesystem::path(g_get_user_runtime_dir()) / "hypr" / name / ".socket.sock";
  std::error_code error;
  if (!std::filesystem::is_socket(socket, error)) return {};
  std::unique_ptr<gchar, decltype(&g_free)> path(g_find_program_in_path("hyprctl"), g_free);
  return path ? path.get() : "";
}

}  // namespace

const char *_(const char *message) {
  return plainroot_i18n_gettext_v1("plainroot-rss", message);
}

Reader::Reader() : store_(std::filesystem::path(g_get_user_data_dir()) / "plainroot/rss/reader.sqlite3") {}

Reader::~Reader() {
  image_lifetime_.reset();
  for (const auto source : {net_source_, poll_source_, update_source_})
    if (source != 0) g_source_remove(source);
  if (net_ != nullptr) plainroot_net_client_release_v1(net_);
  if (tray_ != nullptr) plainroot_toolkit_tray_item_destroy_v1(tray_);
  if (app_ != nullptr) plainroot_toolkit_application_destroy(app_);
  if (app_bar_ != nullptr) plainroot_toolkit_app_bar_destroy(app_bar_);
  if (context_ != nullptr) plainroot_ui_context_destroy(context_);
}

int Reader::run() {
  plainroot_toolkit_application_options_v1 options{};
  options.struct_size = sizeof(options);
  options.flags = PLAINROOT_TOOLKIT_APPLICATION_KEEP_ALIVE;
  std::array<char, 512> detail{};
  app_ = plainroot_toolkit_application_create_v1(&options, detail.data(), detail.size());
  if (!app_) throw std::runtime_error(detail.data());

  const auto *language = plainroot_i18n_language_tag_v1();
  plainroot_toolkit_font_resolver_options_v1 font_options{};
  font_options.struct_size = sizeof(font_options);
  font_options.language = language;
  const std::unique_ptr<plainroot_toolkit_font_set, decltype(&plainroot_toolkit_font_set_destroy)>
      fonts(plainroot_toolkit_font_set_create_v1(&font_options), plainroot_toolkit_font_set_destroy);
  plainroot_ui_context_options_v5 ui{};
  ui.struct_size = sizeof(ui);
  ui.base.struct_size = sizeof(ui.base);
  ui.base.base.struct_size = sizeof(ui.base.base);
  ui.base.base.base.struct_size = sizeof(ui.base.base.base);
  auto &text = ui.base.base.base.base;
  text.struct_size = sizeof(text);
  text.language = language;
  text.text_direction = direction();
  std::unique_ptr<plainroot_ui_context, decltype(&plainroot_ui_context_destroy)>
      context(fonts ? plainroot_toolkit_ui_context_create_with_fonts_v1(fonts.get(), &ui) : nullptr,
              plainroot_ui_context_destroy);
  context_ = context.release();
  initialize_row_fonts(fonts.get());
  hyprctl_ = hyprland_control();
  if (!context_ || !build_ui()) throw std::runtime_error("could not build the RSS interface");

  if (plainroot_net_client_create_v1(nullptr, &net_) != PLAINROOT_NET_OK)
    throw std::runtime_error("could not initialize the network client");
  net_source_ = g_unix_fd_add(plainroot_net_client_notification_fd_v1(net_), G_IO_IN,
      [](int, GIOCondition, void *data) -> gboolean {
        auto &reader = *static_cast<Reader *>(data);
        size_t dispatched = 0;
        const auto result = plainroot_net_client_dispatch_v1(reader.net_, 16,
            [](const plainroot_net_event_v1 *event, void *data) {
              if (event->kind == PLAINROOT_NET_EVENT_COMPLETE) {
                auto &reader = *static_cast<Reader *>(data);
                try { reader.complete(*event); }
                catch (const std::exception &error) {
                  std::fprintf(stderr, "plainroot-rss: %s\n", error.what());
                  reader.error(_("Could not update the feed."));
                  reader.invoke(&Reader::pump);
                  reader.schedule_lists();
                }
              }
              return PLAINROOT_NET_STREAM_CONTINUE;
            }, &reader, &dispatched);
        if (result != PLAINROOT_NET_OK) {
          reader.net_source_ = 0;
          reader.error(_("Could not update the feed."));
          return G_SOURCE_REMOVE;
        }
        return G_SOURCE_CONTINUE;
      }, this);
  poll_source_ = g_timeout_add_seconds(15 * 60, [](void *data) -> gboolean {
    static_cast<Reader *>(data)->invoke(&Reader::refresh);
    return G_SOURCE_CONTINUE;
  }, this);

  rebuild_lists();
  show_window();
  const auto pixels = rss_icon();
  const plainroot_toolkit_image_data_v1 icon{sizeof(icon), 32, 32, 32 * 4,
                                            pixels.data(), pixels.size()};
  const plainroot_toolkit_tray_item_options_v1 tray{
      sizeof(tray), app_id, app_title, "application-rss+xml", &icon,
      [](void *data) { static_cast<Reader *>(data)->invoke(&Reader::show_window); },
      [](void *data, uint32_t available) {
        auto &reader = *static_cast<Reader *>(data);
        (void)plainroot_ui_widget_set_visible_v1(reader.minimize_item_, available);
        if (!available && !reader.window_) reader.invoke(&Reader::show_window);
        reader.redraw();
      }, this};
  (void)plainroot_toolkit_tray_item_create_v1(&tray, &tray_);
  (void)plainroot_ui_widget_set_visible_v1(minimize_item_, plainroot_toolkit_tray_item_is_available_v1(tray_));
  refresh();
  if (plainroot_toolkit_application_run_v1(app_, detail.data(), detail.size()) !=
      PLAINROOT_TOOLKIT_RESULT_OK)
    throw std::runtime_error(detail.data());
  return 0;
}

void Reader::show_window() {
  if (window_ != nullptr) return;
  plainroot_toolkit_window_options_v1 options{};
  options.struct_size = sizeof(options);
  options.app_id = app_id;
  options.title = app_title;
  options.initial_width = width_;
  options.initial_height = height_;
  options.minimum_width = 320;
  options.minimum_height = 280;
  options.ui_context = context_;
  options.clear_color[3] = 1.0F;
  (void)plainroot_ui_context_theme_color_v5(context_, PLAINROOT_UI_COLOR_SURFACE_V3,
                                           options.clear_color);
  std::array<char, 512> detail{};
  if (plainroot_toolkit_window_create_v1(app_, &options,
          [](void *data, plainroot_toolkit_window *) -> int {
            auto &reader = *static_cast<Reader *>(data);
            reader.window_ = nullptr;
            plainroot_toolkit_application_quit(reader.app_);
            return 1;
          }, this, &window_, detail.data(), detail.size()) != PLAINROOT_TOOLKIT_RESULT_OK)
    throw std::runtime_error(detail.data());
  (void)plainroot_toolkit_window_set_resize_callback_v1(window_,
      [](void *data, plainroot_toolkit_window *, const plainroot_toolkit_window_state_v1 *state,
         const plainroot_ui_rect_v1 *) {
        auto &reader = *static_cast<Reader *>(data);
        reader.width_ = state->width;
        reader.height_ = state->height;
        reader.compact_ = state->width < 752;
        reader.layout_panes();
      }, this);
  (void)plainroot_toolkit_window_set_ready_callback_v1(window_,
      [](void *data, plainroot_toolkit_window *) {
        auto &reader = *static_cast<Reader *>(data);
        reader.image_renderer_ready_ = true;
        reader.invoke(&Reader::update_article);
      }, this);
  plainroot_toolkit_shortcut_v1 back_shortcut{};
  back_shortcut.struct_size = sizeof(back_shortcut);
  back_shortcut.action_id = "back-to-entries";
  back_shortcut.key = PLAINROOT_TOOLKIT_KEY_ESCAPE;
  back_shortcut.callback = [](void *data, plainroot_toolkit_application *,
                              plainroot_toolkit_window *, const char *) {
    auto &reader = *static_cast<Reader *>(data);
    uint32_t tab = 0;
    if (reader.compact_ && reader.reading_ &&
        plainroot_ui_tabs_get_active_v1(reader.tabs_, &tab) == PLAINROOT_UI_RESULT_OK && tab == 0)
      reader.invoke(&Reader::back);
  };
  back_shortcut.user_data = this;
  (void)plainroot_toolkit_window_set_shortcuts_v1(window_, &back_shortcut, 1);
}

void Reader::minimize() {
  if (window_ == nullptr || !plainroot_toolkit_tray_item_is_available_v1(tray_)) return;
  if (plainroot_toolkit_window_destroy(window_) == PLAINROOT_TOOLKIT_RESULT_OK) {
    window_ = nullptr;
    image_renderer_ready_ = false;
    image_resources_.fill(0);
    update_article_images({});
  }
}

void Reader::toggle_window_mode() {
  if (!window_ || hyprctl_.empty()) return;
  const std::string command = "for _, window in pairs(hl.get_windows()) do "
      "if window.pid == " + std::to_string(getpid()) + " and window.class == '" + app_id +
      "' then hl.dispatch(hl.dsp.window.float({action='toggle', window=window})); return end end";
  GError *failure = nullptr;
  auto *process = g_subprocess_new(G_SUBPROCESS_FLAGS_NONE, &failure,
                                  hyprctl_.c_str(), "eval", command.c_str(), nullptr);
  if (!process) {
    std::fprintf(stderr, "plainroot-rss: %s\n", failure ? failure->message : "unable to toggle floating mode");
    g_clear_error(&failure);
    return;
  }
  g_subprocess_wait_check_async(process, nullptr, [](GObject *object, GAsyncResult *result, gpointer) {
    GError *failure = nullptr;
    if (!g_subprocess_wait_check_finish(G_SUBPROCESS(object), result, &failure) && failure)
      std::fprintf(stderr, "plainroot-rss: %s\n", failure->message);
    g_clear_error(&failure);
  }, nullptr);
  g_object_unref(process);
}

void Reader::redraw() {
  if (window_ != nullptr) (void)plainroot_toolkit_window_request_redraw(window_);
}

void Reader::schedule_lists() {
  if (update_source_ != 0) return;
  update_source_ = g_idle_add([](void *data) -> gboolean {
    auto &reader = *static_cast<Reader *>(data);
    reader.update_source_ = 0;
    reader.invoke(&Reader::rebuild_lists);
    return G_SOURCE_REMOVE;
  }, this);
}

void Reader::reset_entry_list() {
  limit_ = 100;
  (void)plainroot_ui_scroll_area_set_offset_v1(article_viewport_, 0, 0);
  schedule_lists();
}

const Source *Reader::source(int64_t id) const {
  const auto item = std::ranges::find(sources_, id, &Source::id);
  return item == sources_.end() ? nullptr : &*item;
}

void Reader::refresh() {
  for (const auto &feed : store_.sources()) queue(feed.id);
  pump();
  schedule_lists();
}

void Reader::queue(int64_t id) {
  if (std::ranges::find(queue_, id) == queue_.end() &&
      std::ranges::none_of(pending_, [id](const auto &entry) { return entry.second == id; }))
    queue_.push_back(id);
}

void Reader::pump() {
  const auto sources = store_.sources();
  while (!queue_.empty() && pending_.size() < 4) {
    const auto id = queue_.front();
    queue_.pop_front();
    const auto feed = std::ranges::find(sources, id, &Source::id);
    if (feed == sources.end()) continue;
    const plainroot_net_header_v1 headers[] = {
        {sizeof(plainroot_net_header_v1), "Accept",
         "application/rss+xml, application/atom+xml, application/xml, text/xml, */*;q=0.2"},
        {sizeof(plainroot_net_header_v1), "User-Agent", user_agent}};
    plainroot_net_request_options_v1 request{};
    request.struct_size = sizeof(request);
    request.method = "GET";
    request.url = feed->url.c_str();
    request.headers = headers;
    request.header_count = std::size(headers);
    request.maximum_response_bytes = 4U * 1024U * 1024U;
    request.connect_timeout_ms = 10000;
    request.total_timeout_ms = 30000;
    uint64_t ticket = 0;
    if (plainroot_net_client_submit_v1(net_, &request, &ticket) == PLAINROOT_NET_OK) {
      pending_.emplace(ticket, id);
      status_[id] = Status::loading;
    } else {
      status_[id] = Status::failed;
      std::fprintf(stderr, "plainroot-rss: network request could not be queued\n");
    }
  }
}

void Reader::complete(const plainroot_net_event_v1 &event) {
  if (image_request_ != 0 && event.request_id == image_request_) {
    complete_article_image(event);
    return;
  }
  if (pending_notices_.contains(event.request_id)) {
    complete_notice_image(event);
    return;
  }
  const auto request = pending_.find(event.request_id);
  if (request == pending_.end()) return;
  const auto id = request->second;
  pending_.erase(request);
  const auto current = store_.sources();
  const auto feed = std::ranges::find(current, id, &Source::id);
  if (feed != current.end()) {
    status_[id] = Status::failed;
    if (event.outcome == PLAINROOT_NET_OUTCOME_OK && event.http_status >= 200 &&
        event.http_status < 300 && event.data != nullptr) {
      const auto document = parse_feed(
          {reinterpret_cast<const char *>(event.data), event.data_size}, feed->url);
      if (document) {
        if (const auto *entry = store_.ingest(id, *document)) notify_new_entries(*feed, *entry);
        status_[id] = Status::idle;
      }
    }
    if (status_[id] == Status::failed)
      std::fprintf(stderr, "plainroot-rss: feed refresh failed for source %lld (HTTP %u, network result %u)\n",
                   static_cast<long long>(id), event.http_status, static_cast<unsigned>(event.outcome));
  }
  pump();
  schedule_lists();
}

void Reader::add_source() {
  auto url = field(url_);
  const auto first = url.find_first_not_of(" \t\r\n");
  if (first != std::string::npos)
    url = url.substr(first, url.find_last_not_of(" \t\r\n") - first + 1);
  if (!web_url(url)) {
    error(_("Enter an HTTP or HTTPS feed URL."));
    return;
  }
  const auto id = store_.add_source(url);
  if (id == 0) {
    error(_("This feed is already subscribed."));
    return;
  }
  managed_source_ = id;
  error("");
  set_text(url_, {});
  queue(id);
  pump();
  schedule_lists();
}

void Reader::rename_source() {
  store_.rename_source(managed_source_, field(name_));
  schedule_lists();
}

void Reader::confirm_remove() {
  if (source(managed_source_) == nullptr) return;
  pending_remove_ = managed_source_;
  plainroot_toolkit_dialog_options_v1 options{};
  options.struct_size = sizeof(options);
  const std::string_view title = _("Remove this feed?");
  const std::string_view body = _("Its saved entries will be removed.");
  const std::string_view remove = _("Remove feed");
  const std::string_view cancel = _("Cancel");
  options.title_utf8 = title.data();
  options.title_length = title.size();
  options.message_utf8 = body.data();
  options.message_length = body.size();
  options.primary_action_utf8 = remove.data();
  options.primary_action_length = remove.size();
  options.secondary_action_utf8 = cancel.data();
  options.secondary_action_length = cancel.size();
  options.dismiss_on_escape = 1;
  options.text_direction = direction();
  options.primary_action = [](void *data, plainroot_toolkit_window *) {
    static_cast<Reader *>(data)->invoke(&Reader::remove_source);
  };
  options.user_data = this;
  (void)plainroot_toolkit_window_show_confirmation_dialog_v1(window_, &options);
}

void Reader::remove_source() {
  const auto id = pending_remove_;
  store_.remove_source(id);
  for (const auto &[ticket, source] : pending_)
    if (source == id) (void)plainroot_net_client_cancel_v1(net_, ticket);
  status_.erase(id);
  if (managed_source_ == id) managed_source_ = 0;
  if (filter_source_ == id) filter_source_ = 0;
  schedule_lists();
}

void Reader::show_source_entries() {
  reading_ = false;
  (void)plainroot_ui_tabs_set_active_v1(tabs_, 0);
  filter_entries(managed_source_);
}

void Reader::filter_entries(int64_t source) {
  if (filter_source_ != source) {
    selected_article_ = 0;
    reading_ = false;
    layout_panes();
  }
  filter_source_ = source;
  reset_entry_list();
}

void Reader::mark_all_read() {
  store_.mark_all_read(filter_source_, query_);
  schedule_lists();
}

void Reader::open_entry() {
  const auto entry = store_.article(selected_article_);
  if (!entry || !web_url(entry->url)) return;

  const auto *opener = g_getenv("PLAINROOT_HOST_URI_OPENER");
  const auto *staged = g_getenv("PLAINROOT_STAGED_PREFIX");
  std::unique_ptr<char, decltype(&g_free)> staged_opener(nullptr, g_free);
  if ((!opener || !*opener) && staged && *staged) {
    staged_opener.reset(g_build_filename(staged, "libexec", "plainroot-open-host-uri", nullptr));
    if (g_file_test(staged_opener.get(), G_FILE_TEST_IS_EXECUTABLE))
      opener = staged_opener.get();
  }
  if (opener && *opener) {
    auto *process = g_subprocess_new(G_SUBPROCESS_FLAGS_NONE, nullptr, opener,
                                     entry->url.c_str(), nullptr);
    if (process) g_object_unref(process);
    else error(_("Could not open the original article."));
  } else if (!g_app_info_launch_default_for_uri(entry->url.c_str(), nullptr, nullptr)) {
    error(_("Could not open the original article."));
  }
}

void Reader::toggle_unread() {
  const auto entry = store_.article(selected_article_);
  if (entry) store_.set_unread(entry->id, !entry->unread);
  schedule_lists();
}

void Reader::back() {
  reading_ = false;
  layout_panes();
  const auto article = std::ranges::find(articles_, selected_article_, &Article::id);
  const auto index = static_cast<size_t>(article - articles_.begin());
  auto *focus = index < article_rows_.size() ? article_rows_[index].widget : search_;
  (void)plainroot_ui_widget_accessibility_perform_action_v1(focus, PLAINROOT_UI_ACCESSIBILITY_ACTION_FOCUS);
  redraw();
}

void Reader::more() {
  limit_ += 100;
  schedule_lists();
}

void Reader::show_menu() {
  uint32_t tab = 0;
  const bool entries_selected = plainroot_ui_tabs_get_active_v1(tabs_, &tab) == PLAINROOT_UI_RESULT_OK && tab == 0;
  (void)plainroot_ui_widget_set_visible_v1(subscriptions_item_,
                                          entries_selected && width_ >= 1200 && !sources_.empty());
  (void)plainroot_ui_menu_set_open_v1(menu_, 1);
}

void Reader::error(const char *message) {
  set_text(feedback_, message);
  (void)plainroot_ui_widget_set_visible_v1(feedback_inset_, *message != 0);
  redraw();
}

void Reader::invoke(Action action) {
  try { (this->*action)(); }
  catch (const std::exception &exception) {
    std::fprintf(stderr, "plainroot-rss: %s\n", exception.what());
    error(_("Could not complete the action."));
  }
}

}  // namespace plainroot::rss
