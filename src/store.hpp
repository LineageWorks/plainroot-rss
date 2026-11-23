#ifndef PLAINROOT_RSS_STORE_HPP
#define PLAINROOT_RSS_STORE_HPP

#include "feed.hpp"

#include <filesystem>

struct sqlite3;

namespace plainroot::rss {

enum class DateOrder { newest_first, oldest_first };

struct Source {
  int64_t id;
  std::string url, name;
  bool notify;

  const std::string &label() const { return name.empty() ? url : name; }
  bool operator==(const Source &) const = default;
};

class Store final {
 public:
  explicit Store(const std::filesystem::path &path);
  ~Store();
  Store(const Store &) = delete;
  Store &operator=(const Store &) = delete;

  std::vector<Source> sources() const;
  int64_t add_source(std::string_view url);
  void remove_source(int64_t id);
  void rename_source(int64_t id, std::string_view name);
  void set_notifications(int64_t id, bool enabled);
  // Returns a newly inserted entry from feed when the subscription should notify.
  const Article *ingest(int64_t source, const FeedDocument &feed);
  std::vector<Article> articles(int64_t source, std::string_view query,
                                bool unread, int64_t limit,
                                DateOrder order = DateOrder::newest_first) const;
  std::optional<Article> article(int64_t id) const;
  void set_unread(int64_t id, bool unread);
  void mark_all_read(int64_t source, std::string_view query);

 private:
  sqlite3 *db_ = nullptr;
};

}  // namespace plainroot::rss

#endif
