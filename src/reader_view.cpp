#include "reader.hpp"

#include <plainroot/ui/content.h>
#include <plainroot/ui/style.h>

#include <fribidi.h>
#include <glib.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <cstdio>
#include <stdexcept>

namespace plainroot::rss {
namespace {

using Widget = plainroot_ui_widget;

bool add(Widget *parent, Widget *child) {
  return plainroot_ui_widget_add_child_v1(parent, child) == PLAINROOT_UI_RESULT_OK;
}

void text(Widget *widget, std::string_view value) {
  (void)plainroot_ui_widget_set_text_v1(widget, value.data(), value.size());
}

void visible(Widget *widget, bool value) {
  (void)plainroot_ui_widget_set_visible_v1(widget, value);
}

int32_t selection(Widget *widget) {
  int32_t value = -1;
  uint32_t selected = 0;
  if (plainroot_ui_list_box_get_value_v1(widget, &value, &selected) != PLAINROOT_UI_RESULT_OK ||
      !selected)
    return -1;
  return value;
}

std::string article_label(const Article &article) {
  return article.title.empty() ? _("Untitled entry") : article.title;
}

uint32_t article_direction(std::string_view body) {
  for (const auto *byte = body.data(); byte != body.data() + body.size();
       byte = g_utf8_next_char(byte)) {
    const auto type = fribidi_get_bidi_type(g_utf8_get_char(byte));
    if (FRIBIDI_IS_LETTER(type))
      return FRIBIDI_IS_RTL(type) ? PLAINROOT_UI_TEXT_RTL : PLAINROOT_UI_TEXT_LTR;
  }
  return PLAINROOT_UI_TEXT_LTR;
}

}  // namespace

bool Reader::build_ui() {
  const auto column = [&](float gap, float flex = 0) {
    return plainroot_ui_box_create_v1(context_, PLAINROOT_UI_AXIS_VERTICAL, gap, flex);
  };
  const auto label = [&](std::string_view value, uint32_t role = PLAINROOT_UI_COLOR_ON_SURFACE_V3) {
    return plainroot_ui_label_create_v1(context_, value.data(), value.size(), role, 0);
  };
  const auto button = [&](const char *caption, plainroot_ui_button_activated_fn callback,
                          uint32_t style = PLAINROOT_UI_BUTTON_STYLE_FILLED_TONAL) -> Widget * {
    auto *widget = plainroot_ui_button_create_v1(context_, caption, std::strlen(caption), 0,
                                                 callback, this);
    if (plainroot_ui_button_set_style_v1(widget, style) != PLAINROOT_UI_RESULT_OK) return nullptr;
    return widget;
  };
  const auto input = [&](const char *caption, uint32_t limit,
                         plainroot_ui_value_changed_fn callback = nullptr, float flex = 0) {
    const auto length = std::strlen(caption);
    auto *widget = plainroot_ui_text_field_create_v1(context_, "", 0, caption, length,
                                                    limit, flex, callback, this);
    if (plainroot_ui_widget_set_accessible_name_v1(widget, caption, length) != PLAINROOT_UI_RESULT_OK)
      return static_cast<Widget *>(nullptr);
    return widget;
  };
  const auto page = [&](const char *caption, Widget *child) {
    auto *tab = plainroot_ui_tab_create_v1(context_, caption, std::strlen(caption));
    return add(tab, child) && add(tabs_, tab);
  };
  auto *root = column(0);
  const auto *menu_name = _("Application menu");
  const std::string_view app_title = "Plainroot RSS";
  const plainroot_toolkit_app_bar_action_v1 actions{
      sizeof(actions), PLAINROOT_UI_ICON_MORE, menu_name,
      static_cast<uint32_t>(std::strlen(menu_name)),
      [](void *data, Widget *anchor) {
        auto &reader = *static_cast<Reader *>(data);
        if (plainroot_ui_menu_set_anchor_v1(reader.menu_, anchor) == PLAINROOT_UI_RESULT_OK)
          reader.show_menu();
      }, this};
  const plainroot_toolkit_app_bar_options_v1 app_bar{
      sizeof(app_bar), app_title.data(), static_cast<uint32_t>(app_title.size()), &actions, 1};
  if (plainroot_toolkit_app_bar_create_v1(context_, &app_bar, &app_bar_) != PLAINROOT_TOOLKIT_RESULT_OK ||
      !add(root, plainroot_toolkit_app_bar_get_widget_v1(app_bar_)))
    return false;

  menu_ = plainroot_ui_menu_create_v1(context_, nullptr, 0);
  const auto menu_item = [&](const char *caption, plainroot_ui_button_activated_fn callback) {
    return plainroot_ui_menu_item_create_v1(context_, caption, std::strlen(caption), 0, callback, this);
  };
  minimize_item_ = menu_item(_("Minimize to tray"), [](void *data, Widget *) {
    auto &reader = *static_cast<Reader *>(data);
    (void)plainroot_toolkit_application_post_v1(reader.app_, [](void *data) {
      static_cast<Reader *>(data)->invoke(&Reader::minimize);
    }, &reader, nullptr);
  });
  if (!add(menu_, menu_item(_("Refresh feeds"), activate<&Reader::refresh>)) ||
      !add(menu_, minimize_item_) ||
      plainroot_ui_widget_set_enabled_v1(minimize_item_, 0) != PLAINROOT_UI_RESULT_OK)
    return false;

  auto *feedback_inset = plainroot_ui_padding_create_v1(context_, 16, 8, 16, 8, 0);
  feedback_ = label({}, PLAINROOT_UI_COLOR_ERROR_V3);
  feedback_inset_ = feedback_inset;
  if (!add(root, feedback_inset_) || !add(feedback_inset_, feedback_)) return false;
  visible(feedback_inset_, false);
  tabs_ = plainroot_ui_tabs_create_v1(context_, 1);
  auto *entry_inset = plainroot_ui_padding_create_v1(context_, 16, 12, 16, 16, 1);
  auto *panes = plainroot_ui_adaptive_box_create_v1(context_, PLAINROOT_UI_AXIS_VERTICAL,
                                                    PLAINROOT_UI_AXIS_HORIZONTAL, 720, 16, 1);
  entries_ = column(8, 1);
  detail_ = column(8, 2);
  auto *search = input(_("Search entries"), 512, [](void *data, Widget *widget) {
    auto &reader = *static_cast<Reader *>(data);
    const char *value = nullptr;
    uint32_t length = 0;
    if (plainroot_ui_text_field_get_text_v1(widget, &value, &length) == PLAINROOT_UI_RESULT_OK) {
      reader.query_.assign(value, length);
      reader.reset_entry_list();
    }
  });
  const auto *unread = _("Unread only");
  auto *unread_filter = plainroot_ui_switch_create_v1(context_, unread, std::strlen(unread), 0, 0,
      [](void *data, Widget *widget) {
        auto &reader = *static_cast<Reader *>(data);
        uint32_t value = 0;
        if (plainroot_ui_switch_get_checked_v1(widget, &value) == PLAINROOT_UI_RESULT_OK) {
          reader.unread_only_ = value != 0;
          reader.reset_entry_list();
        }
      }, this);
  source_filter_ = button(_("All feeds"), [](void *data, Widget *) {
    auto &reader = *static_cast<Reader *>(data);
    (void)plainroot_ui_menu_set_open_v1(reader.source_filter_menu_, 1);
    reader.redraw();
  }, PLAINROOT_UI_BUTTON_STYLE_OUTLINED);
  const auto *source_hint = _("Filter by source");
  (void)plainroot_ui_widget_set_tooltip_v1(source_filter_, source_hint, std::strlen(source_hint));
  (void)plainroot_ui_button_set_text_alignment_v1(source_filter_, PLAINROOT_UI_ALIGN_START);
  auto *entry_filters = plainroot_ui_wrap_create_v1(context_, 8, 8, 0);
  const auto *sort_label = _("Sort by date");
  auto *sort = plainroot_ui_dropdown_create_v1(context_, sort_label, std::strlen(sort_label), 0,
      [](void *data, Widget *widget) {
        auto &reader = *static_cast<Reader *>(data);
        int32_t value = 0;
        uint32_t selected = 0;
        if (plainroot_ui_dropdown_get_value_v1(widget, &value, &selected) != PLAINROOT_UI_RESULT_OK ||
            !selected) return;
        const auto order = value == 0 ? DateOrder::newest_first : DateOrder::oldest_first;
        if (reader.date_order_ == order) return;
        reader.date_order_ = order;
        reader.reset_entry_list();
      }, this);
  const auto *newest = _("Newest first");
  const auto *oldest = _("Oldest first");
  if (!add(sort, plainroot_ui_list_box_option_create_v1(context_, newest, std::strlen(newest), 0, 0)) ||
      !add(sort, plainroot_ui_list_box_option_create_v1(context_, oldest, std::strlen(oldest), 1, 0)) ||
      plainroot_ui_dropdown_set_value_v1(sort, 0) != PLAINROOT_UI_RESULT_OK)
    return false;
  (void)plainroot_ui_widget_set_tooltip_v1(sort, sort_label, std::strlen(sort_label));
  mark_all_ = button(_("Mark all as read"), activate<&Reader::mark_all_read>,
                     PLAINROOT_UI_BUTTON_STYLE_TEXT);
  article_viewport_ = plainroot_ui_vertical_scroll_area_create_v1(context_, 0, 0, 1);
  // A scroll area takes the list box through a container.
  article_list_container_ = column(0);
  more_ = button(_("Load more"), activate<&Reader::more>, PLAINROOT_UI_BUTTON_STYLE_TEXT);
  back_ = button(_("Back to entries"), activate<&Reader::back>, PLAINROOT_UI_BUTTON_STYLE_TEXT);
  detail_viewport_ = plainroot_ui_vertical_scroll_area_create_v1(context_, 460, 160, 1);
  auto *detail_inset = plainroot_ui_padding_create_v1(context_, 16, 16, 16, 16, 0);
  auto *article = column(12);
  article_title_ = label(_("Choose an entry."));
  (void)plainroot_ui_label_set_typography_v1(article_title_, PLAINROOT_UI_LABEL_TITLE_LARGE);
  article_meta_ = label({}, PLAINROOT_UI_COLOR_ON_SURFACE_VARIANT_V3);
  article_text_ = plainroot_ui_rich_text_create_v1(context_, 0, 0);
  const auto *previous_image = _("Previous");
  const auto *next_image = _("Next");
  const auto *image_carousel = _("Article images");
  const plainroot_ui_carousel_options_v1 carousel{sizeof(carousel),
      previous_image, static_cast<uint32_t>(std::strlen(previous_image)),
      next_image, static_cast<uint32_t>(std::strlen(next_image)),
      image_carousel, static_cast<uint32_t>(std::strlen(image_carousel))};
  article_images_ = plainroot_ui_carousel_create_v1(context_, &carousel, 0);
  article_image_status_ = label(_("Could not load attached images."),
                                PLAINROOT_UI_COLOR_ON_SURFACE_VARIANT_V3);
  visible(article_images_, false);
  visible(article_image_status_, false);
  auto *entry_actions = plainroot_ui_wrap_create_v1(context_, 8, 8, 0);
  open_ = button(_("Open original"), activate<&Reader::open_entry>);
  mark_ = button(_("Mark unread"), activate<&Reader::toggle_unread>, PLAINROOT_UI_BUTTON_STYLE_TEXT);

  if (!add(root, tabs_) || !page(_("Entries"), entry_inset) || !add(entry_inset, panes) ||
      !add(panes, entries_) || !add(panes, detail_) || !add(entries_, search) ||
      !add(entries_, source_filter_) || !add(entries_, entry_filters) ||
      !add(entry_filters, sort) || !add(entry_filters, unread_filter) || !add(entry_filters, mark_all_) ||
      !add(entries_, article_viewport_) || !add(article_viewport_, article_list_container_) ||
      !add(entries_, more_) ||
      !add(detail_, back_) || !add(detail_, detail_viewport_) ||
      !add(detail_viewport_, detail_inset) || !add(detail_inset, article) || !add(article, article_title_) ||
      !add(article, article_meta_) || !add(article, entry_actions) ||
      !add(entry_actions, open_) || !add(entry_actions, mark_) ||
      !add(article, article_images_) || !add(article, article_image_status_) ||
      !add(article, article_text_))
    return false;

  auto *source_inset = plainroot_ui_padding_create_v1(context_, 16, 12, 16, 16, 1);
  auto *source_page = plainroot_ui_vertical_scroll_area_create_v1(context_, 0, 0, 1);
  auto *sources = column(8);
  auto *subscription = plainroot_ui_adaptive_box_create_v1(context_, PLAINROOT_UI_AXIS_VERTICAL,
                                                             PLAINROOT_UI_AXIS_HORIZONTAL, 560, 8, 0);
  url_ = input(_("Feed URL"), 8192, nullptr, 1);
  auto *add_feed = button(_("Add feed"), activate<&Reader::add_source>);
  source_viewport_ = column(0);
  (void)plainroot_ui_widget_set_minimum_size_v1(source_viewport_, 0, 224);
  source_controls_ = column(8);
  name_ = input(_("Feed name"), 512, nullptr, 1);
  auto *rename = button(_("Save name"), activate<&Reader::rename_source>);
  auto *rename_row = plainroot_ui_adaptive_box_create_v1(context_, PLAINROOT_UI_AXIS_VERTICAL,
                                                           PLAINROOT_UI_AXIS_HORIZONTAL, 560, 8, 0);
  const auto *notifications = _("Notify about new entries");
  notify_ = plainroot_ui_switch_create_v1(context_, notifications, std::strlen(notifications), 0, 0,
      [](void *data, Widget *widget) {
        auto &reader = *static_cast<Reader *>(data);
        if (reader.syncing_) return;
        uint32_t enabled = 0;
        if (plainroot_ui_switch_get_checked_v1(widget, &enabled) == PLAINROOT_UI_RESULT_OK) {
          try { reader.store_.set_notifications(reader.managed_source_, enabled != 0); }
          catch (const std::exception &error) {
            std::fprintf(stderr, "plainroot-rss: %s\n", error.what());
            reader.error(_("Could not save notification settings."));
          }
          reader.schedule_lists();
        }
      }, this);
  source_status_ = label({}, PLAINROOT_UI_COLOR_ON_SURFACE_VARIANT_V3);
  auto *source_actions = plainroot_ui_wrap_create_v1(context_, 8, 8, 0);
  auto *show = button(_("Show feed entries"), activate<&Reader::show_source_entries>);
  auto *remove = button(_("Remove feed"), activate<&Reader::confirm_remove>,
                        PLAINROOT_UI_BUTTON_STYLE_TEXT);
  if (!page(_("Feeds"), source_inset) || !add(source_inset, source_page) || !add(source_page, sources) ||
      !add(sources, subscription) || !add(subscription, url_) || !add(subscription, add_feed) ||
      !add(sources, source_viewport_) || !add(sources, source_controls_) ||
      !add(source_controls_, rename_row) || !add(rename_row, name_) || !add(rename_row, rename) ||
      !add(source_controls_, notify_) || !add(source_controls_, source_status_) ||
      !add(source_controls_, source_actions) || !add(source_actions, show) || !add(source_actions, remove) ||
      plainroot_ui_context_set_root_v1(context_, root) != PLAINROOT_UI_RESULT_OK)
    return false;
  (void)plainroot_ui_widget_set_text_direction_v1(url_, PLAINROOT_UI_TEXT_LTR);
  return true;
}

void Reader::layout_panes() {
  visible(entries_, !compact_ || !reading_);
  visible(detail_, !compact_ || reading_);
  visible(back_, compact_ && reading_);
}

void Reader::rebuild_lists() {
  auto latest_sources = store_.sources();
  const bool sources_changed = source_list_ == nullptr || latest_sources != sources_;
  sources_ = std::move(latest_sources);
  if (managed_source_ && source(managed_source_) == nullptr) managed_source_ = 0;
  if (filter_source_ && source(filter_source_) == nullptr) filter_source_ = 0;
  articles_ = store_.articles(filter_source_, query_, unread_only_, limit_ + 1, date_order_);
  visible(more_, articles_.size() > static_cast<size_t>(limit_));
  if (articles_.size() > static_cast<size_t>(limit_)) articles_.pop_back();

  if (sources_changed && source_list_) (void)plainroot_ui_widget_destroy_subtree_v1(source_list_);
  if (article_list_) (void)plainroot_ui_widget_destroy_subtree_v1(article_list_);
  if (sources_changed) source_list_ = plainroot_ui_list_box_create_v1(context_, 0, 1,
      [](void *data, Widget *list) {
        auto &reader = *static_cast<Reader *>(data);
        if (reader.syncing_) return;
        const auto index = selection(list);
        if (index >= 0 && static_cast<size_t>(index) < reader.sources_.size()) {
          reader.managed_source_ = reader.sources_[index].id;
          reader.update_source();
          reader.redraw();
        }
      }, this);
  article_list_ = plainroot_ui_list_box_create_v1(context_, 0, 1,
      [](void *data, Widget *list) {
        auto &reader = *static_cast<Reader *>(data);
        if (reader.syncing_) return;
        const auto index = selection(list);
        if (index < 0 || static_cast<size_t>(index) >= reader.articles_.size()) return;
        try {
          reader.selected_article_ = reader.articles_[index].id;
          reader.reading_ = true;
          reader.store_.set_unread(reader.selected_article_, false);
          (void)plainroot_ui_scroll_area_set_offset_v1(reader.detail_viewport_, 0, 0);
          reader.update_article();
          reader.layout_panes();
          reader.articles_[index].unread = false;
          text(reader.article_rows_[index], article_label(reader.articles_[index]));
          if (reader.unread_only_) reader.schedule_lists();
          else reader.redraw();
        } catch (const std::exception &error) {
          std::fprintf(stderr, "plainroot-rss: %s\n", error.what());
          reader.error(_("Could not open the entry."));
        }
      }, this);
  if (sources_changed && sources_.empty()) {
    (void)plainroot_ui_widget_destroy_subtree_v1(source_list_);
    const auto *message = _("Add a feed to get started.");
    source_list_ = plainroot_ui_label_create_v1(context_, message, std::strlen(message),
                                               PLAINROOT_UI_COLOR_ON_SURFACE_VARIANT_V3, 0);
  }
  if (articles_.empty()) {
    (void)plainroot_ui_widget_destroy_subtree_v1(article_list_);
    const auto *message = _("No entries match.");
    article_list_ = plainroot_ui_label_create_v1(context_, message, std::strlen(message),
                                                 PLAINROOT_UI_COLOR_ON_SURFACE_VARIANT_V3, 0);
  }
  if ((sources_changed && !add(source_viewport_, source_list_)) ||
      !add(article_list_container_, article_list_))
    throw std::runtime_error("could not attach a feed or article list");

  syncing_ = true;
  for (size_t index = 0; sources_changed && index < sources_.size(); ++index) {
    const auto &feed = sources_[index];
    const auto &label = feed.label();
    if (!add(source_list_, plainroot_ui_list_box_option_create_v1(
            context_, label.data(), label.size(), static_cast<int32_t>(index), 0)))
      break;
    if (feed.id == managed_source_) (void)plainroot_ui_list_box_set_value_v1(source_list_, index);
  }
  article_rows_.clear();
  article_rows_.reserve(articles_.size());
  for (size_t index = 0; index < articles_.size(); ++index) {
    const auto &article = articles_[index];
    const auto label = article.unread ? "● " + article_label(article) : article_label(article);
    auto *row = plainroot_ui_list_box_option_create_v1(
        context_, label.data(), label.size(), static_cast<int32_t>(index), 0);
    if (!add(article_list_, row)) break;
    article_rows_.push_back(row);
    if (article.id == selected_article_) (void)plainroot_ui_list_box_set_value_v1(article_list_, index);
  }
  syncing_ = false;
  (void)plainroot_ui_widget_set_enabled_v1(mark_all_, !articles_.empty());
  update_source_filter(sources_changed);
  update_source();
  update_article();
  layout_panes();
  redraw();
}

void Reader::update_source_filter(bool sources_changed) {
  if (sources_changed) {
    if (source_filter_menu_) (void)plainroot_ui_widget_destroy_subtree_v1(source_filter_menu_);
    source_filter_menu_ = plainroot_ui_menu_create_v1(context_, source_filter_, 0);
    if (plainroot_ui_menu_set_max_height_v1(source_filter_menu_, 320) != PLAINROOT_UI_RESULT_OK)
      throw std::runtime_error("could not create the source filter menu");
    source_filter_items_.clear();
    const auto add_option = [&](std::string_view name) {
      auto *item = plainroot_ui_menu_radio_item_create_v1(context_, name.data(), name.size(), 0, 0,
          [](void *data, Widget *widget) {
            auto &reader = *static_cast<Reader *>(data);
            const auto &items = reader.source_filter_items_;
            const auto item = std::find(items.begin(), items.end(), widget);
            if (item == items.end()) return;
            const auto index = item - items.begin();
            reader.filter_entries(index == 0 ? 0 : reader.sources_[index - 1].id);
          }, this);
      if (!add(source_filter_menu_, item))
        throw std::runtime_error("could not add a source filter option");
      source_filter_items_.push_back(item);
    };
    add_option(_("All feeds"));
    for (const auto &feed : sources_) add_option(feed.label());
  }
  const auto *filtered = source(filter_source_);
  const auto index = filtered ? filtered - sources_.data() + 1 : 0;
  (void)plainroot_ui_menu_radio_item_set_selected_v1(source_filter_items_[index], 1);
  text(source_filter_, filtered ? filtered->label() : _("All feeds"));
  (void)plainroot_ui_widget_set_enabled_v1(source_filter_, !sources_.empty());
}

void Reader::update_source() {
  const auto *feed = source(managed_source_);
  visible(source_controls_, feed != nullptr);
  if (feed == nullptr) {
    shown_source_ = 0;
    return;
  }
  if (shown_source_ != feed->id) {
    text(name_, feed->name);
    shown_source_ = feed->id;
  }
  syncing_ = true;
  (void)plainroot_ui_switch_set_checked_v1(notify_, feed->notify);
  syncing_ = false;
  const auto status = status_.find(feed->id);
  if (status == status_.end() || status->second == Status::idle)
    text(source_status_, feed->url);
  else
    text(source_status_, status->second == Status::loading ? _("Refreshing feed…")
                                                            : _("Could not update the feed."));
}

void Reader::update_article() {
  const auto article = store_.article(selected_article_);
  if (!article) {
    selected_article_ = 0;
    reading_ = false;
  }
  text(article_title_, article ? article_label(*article) : _("Choose an entry."));
  std::string meta;
  if (article) {
    const auto *feed = source(article->feed);
    if (feed != nullptr) meta = feed->label();
    if (!article->date.empty()) meta += meta.empty() ? article->date : " · " + article->date;
  }
  text(article_meta_, meta);
  visible(article_meta_, !meta.empty());
  visible(open_, article && !article->url.empty());
  visible(mark_, article.has_value());
  if (article) text(mark_, article->unread ? _("Mark read") : _("Mark unread"));
  if (article) update_article_images(article->image_urls);
  else update_article_images({});
  std::string_view body;
  if (article) {
    body = article->body;
    if (body.empty() && article->image_urls.empty()) body = _("No preview is available.");
    if (body.size() > 65536) {
      size_t limit = 65536;
      while ((static_cast<unsigned char>(body[limit]) & 0xc0) == 0x80) --limit;
      body = body.substr(0, limit);
    }
  }
  if (body == displayed_body_) return;
  (void)plainroot_ui_rich_text_clear_v1(article_text_);
  if (!body.empty()) {
    (void)plainroot_ui_widget_set_text_direction_v1(article_text_, article_direction(body));
    (void)plainroot_ui_rich_text_append_v1(article_text_, body.data(), body.size(),
        PLAINROOT_UI_COLOR_ON_SURFACE_V3, 0, nullptr, 0, nullptr, nullptr);
  }
  displayed_body_ = body;
}

}  // namespace plainroot::rss
