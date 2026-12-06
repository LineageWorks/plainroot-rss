#include "reader.hpp"

#include <plainroot/i18n/i18n.h>
#include <plainroot/render/canvas.hpp>
#include <plainroot/ui/style.h>

#include <glib.h>

#include <cmath>
#include <cstring>

namespace plainroot::rss {
namespace {

std::string single_line(std::string_view value) {
  std::string text;
  const char *end = value.data() + value.size();
  for (const char *character = value.data(); character < end;) {
    const auto codepoint = g_utf8_get_char_validated(character, end - character);
    if (codepoint == static_cast<gunichar>(-1) || codepoint == static_cast<gunichar>(-2)) {
      text += "�";
      ++character;
      continue;
    }
    const char *next = g_utf8_next_char(character);
    if (g_unichar_iscntrl(codepoint) || codepoint == 0x2028 || codepoint == 0x2029)
      text += ' ';
    else
      text.append(character, next - character);
    character = next;
  }
  return text;
}

}  // namespace

void Reader::initialize_row_fonts(const plainroot_toolkit_font_set *fonts) {
  if (fonts == nullptr) return;
  std::vector<plainroot_render_text_font_source_v1> sources;
  const auto count = plainroot_toolkit_font_set_face_count(fonts);
  sources.reserve(count);
  for (size_t index = 0; index < count; ++index) {
    plainroot_toolkit_font_face_info_v1 face{};
    face.struct_size = sizeof(face);
    if (plainroot_toolkit_font_set_face_v1(fonts, index, &face))
      sources.push_back({sizeof(plainroot_render_text_font_source_v1), face.font_data,
                         face.font_data_size, face.face_index, nullptr, 0});
  }
  const plainroot_render_text_context_options_v3 options{sizeof(options), sources.data(), sources.size()};
  if (!sources.empty()) row_fonts_.reset(plainroot_render_text_context_create_v3(&options));
}

bool Reader::add_entry_row(const Article &article, size_t index) {
  auto &row = article_rows_.emplace_back();
  row.owner = this;
  row.title.value = single_line(article.title.empty() ? _("Untitled entry") : article.title);
  if (const auto *feed = source(article.feed))
    row.caption.value = single_line(feed->label());
  if (!article.date.empty()) {
    if (!row.caption.value.empty()) row.caption.value += " · ";
    row.caption.value += single_line(article.date);
  }

  const auto &title = row.title.value;
  const auto &caption = row.caption.value;
  row.widget = plainroot_ui_navigation_drawer_item_create_v1(
      context_, row_fonts_ ? "" : title.c_str(), row_fonts_ ? 0 : title.size(),
      static_cast<int32_t>(index), 0);
  if (!row.widget ||
      plainroot_ui_widget_set_accessible_name_v1(row.widget, title.data(), title.size()) != PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_set_accessible_description_v1(row.widget, caption.data(), caption.size()) != PLAINROOT_UI_RESULT_OK ||
      (row_fonts_ && (plainroot_ui_widget_set_minimum_size_v1(row.widget, 0, 60) != PLAINROOT_UI_RESULT_OK ||
          plainroot_ui_widget_set_render_callback_v1(row.widget, draw_entry_row, &row) != PLAINROOT_UI_RESULT_OK)) ||
      plainroot_ui_widget_add_child_v1(article_list_, row.widget) != PLAINROOT_UI_RESULT_OK) {
    if (row.widget) (void)plainroot_ui_widget_destroy_subtree_v1(row.widget);
    article_rows_.pop_back();
    return false;
  }
  update_entry_unread(index);
  return true;
}

void Reader::update_entry_unread(size_t index) {
  auto *widget = article_rows_[index].widget;
  if (articles_[index].unread) {
    const auto *unread = _("Unread entry");
    (void)plainroot_ui_widget_set_badge_v1(
        widget, PLAINROOT_UI_BADGE_DOT, nullptr, 0, unread, std::strlen(unread));
  } else {
    (void)plainroot_ui_widget_clear_badge_v1(widget);
  }
}

int Reader::draw_entry_row(void *data, const plainroot_ui_rect_v1 *bounds,
                           const plainroot_ui_theme_v1 *theme,
                           plainroot_render_command_list_v2 *commands) {
  auto &row = *static_cast<EntryRow *>(data);
  constexpr float inset = 14.0F;
  if (bounds->width <= 2.0F * inset) return 1;
  auto &reader = *row.owner;
  const bool rtl = plainroot_i18n_get_layout_direction_v1() == PLAINROOT_I18N_LAYOUT_DIRECTION_RTL;
  const auto *language = plainroot_i18n_language_tag_v1();
  plainroot_ui_accessibility_info_v1 info{};
  info.struct_size = sizeof(info);
  const bool selected = plainroot_ui_widget_accessibility_v1(row.widget, &info) == PLAINROOT_UI_RESULT_OK &&
                        (info.state & PLAINROOT_UI_WIDGET_STATE_SELECTED);
  plainroot::render::Canvas2D canvas(commands, {bounds->x, bounds->y, bounds->width, bounds->height});
  const auto draw = [&](RowText &line, float size, float center, uint32_t role) {
    if (line.value.empty()) return true;
    if (line.font_size != size) {
      const bool text_rtl = content_direction(line.value) == PLAINROOT_UI_TEXT_RTL;
      const plainroot_render_text_layout_options_v1 options{
          sizeof(options), line.value.data(), static_cast<uint32_t>(line.value.size()), size,
          text_rtl ? PLAINROOT_RENDER_TEXT_RTL : PLAINROOT_RENDER_TEXT_LTR, 0, language};
      line.layout.reset(plainroot_render_text_layout_create_v1(reader.row_fonts_.get(), &options));
      line.metrics.struct_size = sizeof(line.metrics);
      if (line.layout && !plainroot_render_text_layout_metrics_v1(line.layout.get(), &line.metrics))
        line.layout.reset();
      line.font_size = size;
    }
    if (!line.layout) return true;
    std::array<float, 4> color{};
    if (plainroot_ui_context_theme_color_v5(reader.context_, role, color.data()) != PLAINROOT_UI_RESULT_OK)
      return false;
    const float x = rtl ? bounds->x + bounds->width - inset - std::abs(line.metrics.advance_x)
                        : bounds->x + inset;
    const float baseline = bounds->y + center + (line.metrics.ascent - line.metrics.descent) / 2;
    return canvas.draw_text_layout(line.layout.get(), {x, baseline}, {color[0], color[1], color[2], color[3]});
  };

  bool drawn = false;
  {
    const auto clip = canvas.push_clip({bounds->x + inset, bounds->y, bounds->width - 2.0F * inset,
                                       bounds->height});
    const float center = bounds->height / 2;
    drawn = draw(row.title, theme->font_size, row.caption.value.empty() ? center : center - 10.0F,
                 selected ? PLAINROOT_UI_COLOR_ON_SECONDARY_CONTAINER_V3 : PLAINROOT_UI_COLOR_ON_SURFACE_V3) &&
        draw(row.caption, theme->font_size * 0.8F, center + 12.0F,
             selected ? PLAINROOT_UI_COLOR_ON_SECONDARY_CONTAINER_V3 : PLAINROOT_UI_COLOR_ON_SURFACE_VARIANT_V3);
  }
  return drawn && canvas.finish();
}

}  // namespace plainroot::rss
