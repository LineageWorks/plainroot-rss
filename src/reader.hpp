#ifndef PLAINROOT_RSS_READER_HPP
#define PLAINROOT_RSS_READER_HPP

#include "store.hpp"

#include <plainroot/net/net.h>
#include <plainroot/render/text.h>
#include <plainroot/toolkit/toolkit.h>

#include <array>
#include <deque>
#include <map>
#include <memory>
#include <span>
#include <string>

struct plainroot_image;

namespace plainroot::rss {

inline constexpr char user_agent[] = "Plainroot RSS/0.1";
inline constexpr char app_id[] = "org.plainroot.Rss";
inline constexpr char app_title[] = "Plainroot RSS";
const char *_(const char *message);
uint32_t content_direction(std::string_view text);
plainroot_image *decode_feed_image(std::span<const uint8_t> bytes);

class Reader final {
 public:
  Reader();
  ~Reader();
  int run();

 private:
  using Widget = plainroot_ui_widget;
  using Action = void (Reader::*)();
  enum class Status { idle, loading, failed };
  struct FeedNotice {
    int64_t source;
    std::string summary, body, image_alt;
  };
  struct RowText {
    std::string value;
    float font_size = 0;
    std::unique_ptr<plainroot_render_text_layout, decltype(&plainroot_render_text_layout_destroy)>
        layout{nullptr, plainroot_render_text_layout_destroy};
    plainroot_render_text_metrics_v1 metrics{};
  };
  struct EntryRow {
    Reader *owner = nullptr;
    Widget *widget = nullptr;
    RowText title;
    RowText caption;
  };

  bool build_ui();
  void show_window();
  void minimize();
  void toggle_window_mode();
  void redraw();
  void layout_panes();
  void schedule_lists();
  void reset_entry_list();
  void rebuild_lists();
  void update_source_filter(bool sources_changed);
  void rebuild_subscription_navigation();
  void initialize_row_fonts(const plainroot_toolkit_font_set *fonts);
  bool add_entry_row(const Article &article, size_t index);
  void update_entry_unread(size_t index);
  static int draw_entry_row(void *data, const plainroot_ui_rect_v1 *bounds,
                            const plainroot_ui_theme_v1 *, plainroot_render_command_list_v2 *commands);
  void update_source();
  void update_article();
  void update_article_images(const std::vector<std::string> &urls);
  void request_article_image();
  void complete_article_image(const plainroot_net_event_v1 &event);
  void display_article_image(size_t index, const plainroot_image *image);
  uint64_t submit_image_request(const std::string &url, uint32_t timeout_ms);
  void notify_new_entries(const Source &feed, const Article &entry);
  void complete_notice_image(const plainroot_net_event_v1 &event);
  static void send_notice(FeedNotice notice, std::span<const uint8_t> image = {});

  void refresh();
  void queue(int64_t id);
  void pump();
  void complete(const plainroot_net_event_v1 &event);
  const Source *source(int64_t id) const;

  void add_source();
  void rename_source();
  void remove_source();
  void confirm_remove();
  void show_source_entries();
  void filter_entries(int64_t source);
  void mark_all_read();
  void open_entry();
  void toggle_unread();
  void back();
  void more();
  void show_menu();

  void error(const char *message);
  void invoke(Action action);
  template<Action action>
  static void activate(void *data, Widget *) {
    static_cast<Reader *>(data)->invoke(action);
  }

  Store store_;
  plainroot_toolkit_application *app_ = nullptr;
  plainroot_ui_context *context_ = nullptr;
  plainroot_toolkit_window *window_ = nullptr;
  plainroot_toolkit_app_bar *app_bar_ = nullptr;
  plainroot_toolkit_tray_item *tray_ = nullptr;
  plainroot_net_client *net_ = nullptr;
  unsigned net_source_ = 0, poll_source_ = 0, update_source_ = 0;
  uint32_t width_ = 1040, height_ = 720;
  bool compact_ = false, reading_ = false, unread_only_ = false, syncing_ = false;
  bool show_subscriptions_ = true;
  int64_t managed_source_ = 0, filter_source_ = 0, selected_article_ = 0, pending_remove_ = 0;
  int64_t limit_ = 100, shown_source_ = 0;
  DateOrder date_order_ = DateOrder::newest_first;
  std::string query_;
  std::string displayed_body_;
  std::vector<Source> sources_;
  std::vector<Article> articles_;
  std::unique_ptr<plainroot_render_text_context, decltype(&plainroot_render_text_context_destroy)>
      row_fonts_{nullptr, plainroot_render_text_context_destroy};
  std::vector<EntryRow> article_rows_;
  std::vector<Widget *> source_filter_items_;
  std::string hyprctl_;
  std::map<int64_t, Status> status_;
  std::deque<int64_t> queue_;
  std::map<uint64_t, int64_t> pending_;
  std::map<uint64_t, FeedNotice> pending_notices_;
  std::shared_ptr<int> image_lifetime_ = std::make_shared<int>(0);
  std::vector<std::string> image_urls_;
  std::array<plainroot_render_image_id, maximum_article_images> image_resources_{};
  uint64_t image_request_ = 0;
  uint64_t image_generation_ = 0;
  size_t next_image_ = 0;
  bool image_renderer_ready_ = false;
  bool decoding_image_ = false;

  Widget *tabs_ = nullptr, *menu_ = nullptr, *minimize_item_ = nullptr;
  Widget *subscriptions_item_ = nullptr, *subscriptions_ = nullptr, *subscription_list_ = nullptr;
  Widget *subscription_choices_ = nullptr;
  Widget *entry_filters_ = nullptr, *entry_body_viewport_ = nullptr, *search_ = nullptr;
  Widget *pane_divider_ = nullptr;
  Widget *entries_ = nullptr, *detail_ = nullptr, *back_ = nullptr;
  Widget *source_viewport_ = nullptr, *article_viewport_ = nullptr, *detail_viewport_ = nullptr;
  Widget *article_list_container_ = nullptr;
  Widget *source_list_ = nullptr, *article_list_ = nullptr;
  Widget *source_controls_ = nullptr, *url_ = nullptr, *name_ = nullptr, *notify_ = nullptr;
  Widget *source_status_ = nullptr, *source_empty_ = nullptr;
  Widget *source_filter_ = nullptr, *source_filter_menu_ = nullptr;
  Widget *mark_all_ = nullptr;
  Widget *article_feed_ = nullptr, *article_title_ = nullptr, *article_meta_ = nullptr, *article_text_ = nullptr;
  Widget *article_images_ = nullptr;
  Widget *article_image_status_ = nullptr;
  Widget *feedback_ = nullptr, *feedback_inset_ = nullptr;
  Widget *open_ = nullptr, *mark_ = nullptr, *more_ = nullptr;
};

}  // namespace plainroot::rss

#endif
