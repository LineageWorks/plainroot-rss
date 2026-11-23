#ifndef PLAINROOT_RSS_READER_HPP
#define PLAINROOT_RSS_READER_HPP

#include "store.hpp"

#include <plainroot/net/net.h>
#include <plainroot/toolkit/toolkit.h>

#include <deque>
#include <map>
#include <string>

namespace plainroot::rss {

const char *_(const char *message);

class Reader final {
 public:
  Reader();
  ~Reader();
  int run();

 private:
  using Widget = plainroot_ui_widget;
  using Action = void (Reader::*)();
  enum class Status { idle, loading, failed };

  bool build_ui();
  void show_window();
  void minimize();
  void redraw();
  void layout_panes();
  void schedule_lists();
  void rebuild_lists();
  void update_source();
  void update_article();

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
  void clear_source_filter();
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
  int64_t managed_source_ = 0, filter_source_ = 0, selected_article_ = 0, pending_remove_ = 0;
  int64_t limit_ = 100, shown_source_ = 0;
  std::string query_;
  std::string displayed_body_;
  std::vector<Source> sources_;
  std::vector<Article> articles_;
  std::vector<Widget *> article_rows_;
  std::map<int64_t, Status> status_;
  std::deque<int64_t> queue_;
  std::map<uint64_t, int64_t> pending_;

  Widget *tabs_ = nullptr, *menu_ = nullptr, *minimize_item_ = nullptr;
  Widget *entries_ = nullptr, *detail_ = nullptr, *back_ = nullptr;
  Widget *source_viewport_ = nullptr, *article_list_container_ = nullptr, *detail_viewport_ = nullptr;
  Widget *source_list_ = nullptr, *article_list_ = nullptr;
  Widget *source_controls_ = nullptr, *url_ = nullptr, *name_ = nullptr, *notify_ = nullptr;
  Widget *source_status_ = nullptr, *filter_label_ = nullptr, *clear_filter_ = nullptr;
  Widget *article_title_ = nullptr, *article_meta_ = nullptr, *article_text_ = nullptr;
  Widget *feedback_ = nullptr, *feedback_inset_ = nullptr;
  Widget *open_ = nullptr, *mark_ = nullptr, *more_ = nullptr;
};

}  // namespace plainroot::rss

#endif
