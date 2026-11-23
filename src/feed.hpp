#ifndef PLAINROOT_RSS_FEED_HPP
#define PLAINROOT_RSS_FEED_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace plainroot::rss {

inline constexpr size_t maximum_article_images = 4;
inline constexpr size_t maximum_image_bytes = 8U * 1024U * 1024U;

struct Article {
  std::string key, title, body, url, date;
  int64_t id = 0;
  int64_t feed = 0;
  bool unread = true;
  std::vector<std::string> image_urls;
};

struct FeedDocument {
  std::string title;
  std::vector<Article> articles;
};

bool web_url(std::string_view value);
std::optional<FeedDocument> parse_feed(std::string_view xml, std::string_view source);

}  // namespace plainroot::rss

#endif
