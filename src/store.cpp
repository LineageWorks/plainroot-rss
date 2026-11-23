#include "store.hpp"

#include <curl/curl.h>
#include <glib.h>
#include <sqlite3.h>

#include <memory>
#include <stdexcept>

namespace plainroot::rss {
namespace {

void require(sqlite3 *db, int result) {
  if (result != SQLITE_OK) throw std::runtime_error(sqlite3_errmsg(db));
}

void exec(sqlite3 *db, const char *sql) {
  require(db, sqlite3_exec(db, sql, nullptr, nullptr, nullptr));
}

class Query final {
 public:
  Query(sqlite3 *db, const char *sql) : db_(db) {
    sqlite3_stmt *statement = nullptr;
    require(db, sqlite3_prepare_v2(db, sql, -1, &statement, nullptr));
    stmt_.reset(statement);
  }
  Query &bind(int column, int64_t value) {
    require(db_, sqlite3_bind_int64(stmt_.get(), column, value));
    return *this;
  }
  Query &bind(int column, std::string_view value) {
    require(db_, sqlite3_bind_text64(stmt_.get(), column,
        value.empty() ? "" : value.data(), value.size(), SQLITE_TRANSIENT, SQLITE_UTF8));
    return *this;
  }
  bool step() {
    const auto result = sqlite3_step(stmt_.get());
    if (result == SQLITE_DONE) return false;
    if (result == SQLITE_ROW) return true;
    require(db_, result);
    return false;
  }
  void reset() { require(db_, sqlite3_reset(stmt_.get())); }
  int64_t number(int column) const { return sqlite3_column_int64(stmt_.get(), column); }
  std::string text(int column) const {
    const auto *text = sqlite3_column_text(stmt_.get(), column);
    return text == nullptr ? std::string{} : reinterpret_cast<const char *>(text);
  }
 private:
  sqlite3 *db_;
  std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt_{nullptr, sqlite3_finalize};
};

Article read_article(const Query &row) {
  return {row.text(2), row.text(3), row.text(4), row.text(5), row.text(6),
          row.number(0), row.number(1), row.number(7) != 0, {}};
}

void publication_time(sqlite3_context *context, int, sqlite3_value **values) {
  const auto *date = reinterpret_cast<const char *>(sqlite3_value_text(values[0]));
  if (date == nullptr || *date == '\0') {
    sqlite3_result_null(context);
    return;
  }
  static const std::unique_ptr<GTimeZone, decltype(&g_time_zone_unref)> utc(
      g_time_zone_new_utc(), g_time_zone_unref);
  const std::unique_ptr<GDateTime, decltype(&g_date_time_unref)> iso(
      g_date_time_new_from_iso8601(date, utc.get()), g_date_time_unref);
  if (iso) {
    sqlite3_result_int64(context, g_date_time_to_unix(iso.get()) * G_USEC_PER_SEC +
        g_date_time_get_microsecond(iso.get()));
    return;
  }
  const auto seconds = curl_getdate(date, nullptr);
  if (seconds == -1) sqlite3_result_null(context);
  else sqlite3_result_int64(context, static_cast<int64_t>(seconds) * G_USEC_PER_SEC);
}

bool has_publication_time(sqlite3 *db) {
  Query columns(db, "PRAGMA table_info(articles)");
  while (columns.step())
    if (columns.text(1) == "published_at") return true;
  return false;
}

}  // namespace

Store::Store(const std::filesystem::path &path) {
  if (!path.parent_path().empty() && g_mkdir_with_parents(path.parent_path().c_str(), 0700) != 0)
    throw std::runtime_error("unable to create the RSS data directory");
  try {
    require(db_, sqlite3_open_v2(path.c_str(), &db_, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr));
    require(db_, sqlite3_busy_timeout(db_, 1000));
    exec(db_, R"SQL(
      PRAGMA foreign_keys=ON;
      CREATE TABLE IF NOT EXISTS sources (
        id INTEGER PRIMARY KEY AUTOINCREMENT, url TEXT NOT NULL UNIQUE,
        label TEXT NOT NULL DEFAULT '', title TEXT NOT NULL DEFAULT '',
        notify INTEGER NOT NULL DEFAULT 0, initialized INTEGER NOT NULL DEFAULT 0
      );
      CREATE TABLE IF NOT EXISTS articles (
        id INTEGER PRIMARY KEY, source INTEGER NOT NULL REFERENCES sources(id) ON DELETE CASCADE,
        entry_key TEXT NOT NULL, title TEXT NOT NULL, body TEXT NOT NULL,
        url TEXT NOT NULL, date TEXT NOT NULL, unread INTEGER NOT NULL DEFAULT 1,
        published_at INTEGER,
        UNIQUE(source, entry_key)
      );
      CREATE TABLE IF NOT EXISTS article_images (
        source INTEGER NOT NULL,
        entry_key TEXT NOT NULL,
        position INTEGER NOT NULL,
        url TEXT NOT NULL,
        PRIMARY KEY(source, entry_key, position),
        FOREIGN KEY(source, entry_key) REFERENCES articles(source, entry_key) ON DELETE CASCADE
      );
    )SQL");
    require(db_, sqlite3_create_function_v2(db_, "fold", 1, SQLITE_UTF8 | SQLITE_DETERMINISTIC,
        nullptr, [](sqlite3_context *context, int, sqlite3_value **values) {
          const auto *text = sqlite3_value_text(values[0]);
          if (text == nullptr) {
            sqlite3_result_null(context);
            return;
          }
          auto *folded = g_utf8_casefold(reinterpret_cast<const char *>(text), -1);
          sqlite3_result_text(context, folded, -1, g_free);
        }, nullptr, nullptr, nullptr));
    require(db_, sqlite3_create_function_v2(db_, "publication_time", 1,
        SQLITE_UTF8 | SQLITE_DETERMINISTIC, nullptr, publication_time,
        nullptr, nullptr, nullptr));
    if (!has_publication_time(db_)) {
      exec(db_, "BEGIN IMMEDIATE");
      if (!has_publication_time(db_)) {
        exec(db_, "ALTER TABLE articles ADD COLUMN published_at INTEGER");
        exec(db_, "UPDATE articles SET published_at=publication_time(date)");
      }
      exec(db_, "COMMIT");
    }
    exec(db_, "CREATE INDEX IF NOT EXISTS articles_by_date ON articles(published_at DESC, id DESC)");
  } catch (...) {
    sqlite3_close(db_);
    throw;
  }
}

Store::~Store() { sqlite3_close(db_); }

std::vector<Source> Store::sources() const {
  Query query(db_, "SELECT id,url,coalesce(nullif(label,''),title),notify FROM sources ORDER BY id");
  std::vector<Source> result;
  while (query.step())
    result.push_back({query.number(0), query.text(1), query.text(2), query.number(3) != 0});
  return result;
}

int64_t Store::add_source(std::string_view url) {
  Query query(db_, "INSERT INTO sources(url) VALUES (?) ON CONFLICT(url) DO NOTHING RETURNING id");
  query.bind(1, url);
  return query.step() ? query.number(0) : 0;
}

void Store::remove_source(int64_t id) {
  Query(db_, "DELETE FROM sources WHERE id=?").bind(1, id).step();
}

void Store::rename_source(int64_t id, std::string_view name) {
  Query(db_, "UPDATE sources SET label=? WHERE id=?").bind(1, name).bind(2, id).step();
}

void Store::set_notifications(int64_t id, bool enabled) {
  Query(db_, "UPDATE sources SET notify=? WHERE id=?").bind(1, enabled).bind(2, id).step();
}

const Article *Store::ingest(int64_t source, const FeedDocument &feed) {
  exec(db_, "BEGIN IMMEDIATE");
  try {
    bool notify = false;
    bool exists = false;
    {
      Query row(db_, "SELECT notify,initialized FROM sources WHERE id=?");
      exists = row.bind(1, source).step();
      if (exists) notify = row.number(0) && row.number(1);
    }
    const Article *new_entry = nullptr;
    if (exists) {
      Query insert(db_, R"SQL(
        INSERT INTO articles(source,entry_key,title,body,url,date,published_at)
          VALUES (?1,?2,?3,?4,?5,?6,publication_time(?6))
        ON CONFLICT(source,entry_key) DO UPDATE SET
          title=excluded.title, body=excluded.body, url=excluded.url, date=excluded.date,
          published_at=excluded.published_at
        WHERE articles.title<>excluded.title OR articles.body<>excluded.body
          OR articles.url<>excluded.url OR articles.date<>excluded.date
      )SQL");
      Query known(db_, "SELECT 1 FROM articles WHERE source=? AND entry_key=?");
      Query clear_images(db_, "DELETE FROM article_images WHERE source=? AND entry_key=?");
      Query add_image(db_, "INSERT INTO article_images(source,entry_key,position,url) VALUES (?,?,?,?)");
      for (auto entry = feed.articles.rbegin(); entry != feed.articles.rend(); ++entry) {
        if (notify) {
          if (!known.bind(1, source).bind(2, entry->key).step()) new_entry = &*entry;
          known.reset();
        }
        insert.bind(1, source).bind(2, entry->key).bind(3, entry->title)
            .bind(4, entry->body).bind(5, entry->url).bind(6, entry->date).step();
        insert.reset();
        clear_images.bind(1, source).bind(2, entry->key).step();
        clear_images.reset();
        for (size_t index = 0; index < entry->image_urls.size(); ++index) {
          add_image.bind(1, source).bind(2, entry->key).bind(3, index)
              .bind(4, entry->image_urls[index]).step();
          add_image.reset();
        }
      }
      Query(db_, "UPDATE sources SET title=coalesce(nullif(?,''),title),initialized=1 WHERE id=?")
          .bind(1, feed.title).bind(2, source).step();
    }
    exec(db_, "COMMIT");
    return new_entry;
  } catch (...) {
    sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
    throw;
  }
}

std::vector<Article> Store::articles(int64_t source, std::string_view query,
                                     bool unread, int64_t limit, DateOrder order) const {
  std::string sql = R"SQL(
    SELECT id,source,entry_key,title,'' AS body,url,date,unread FROM articles
    WHERE (?1=0 OR source=?1) AND (?2='' OR instr(fold(title || char(10) || body), fold(?2))>0)
      AND (?3=0 OR unread=1)
  )SQL";
  sql += order == DateOrder::oldest_first ?
      "ORDER BY published_at ASC NULLS LAST, id ASC LIMIT ?4" :
      "ORDER BY published_at DESC NULLS LAST, id DESC LIMIT ?4";
  Query select(db_, sql.c_str());
  select.bind(1, source).bind(2, query).bind(3, unread).bind(4, limit);
  std::vector<Article> result;
  while (select.step()) result.push_back(read_article(select));
  return result;
}

std::optional<Article> Store::article(int64_t id) const {
  Query select(db_, "SELECT id,source,entry_key,title,body,url,date,unread FROM articles WHERE id=?");
  if (!select.bind(1, id).step()) return std::nullopt;
  auto result = read_article(select);
  Query images(db_, "SELECT url FROM article_images WHERE source=? AND entry_key=? ORDER BY position");
  images.bind(1, result.feed).bind(2, result.key);
  while (images.step()) result.image_urls.push_back(images.text(0));
  return result;
}

void Store::set_unread(int64_t id, bool unread) {
  Query(db_, "UPDATE articles SET unread=? WHERE id=?").bind(1, unread).bind(2, id).step();
}

void Store::mark_all_read(int64_t source, std::string_view query) {
  Query(db_, R"SQL(
    UPDATE articles SET unread=0
    WHERE (?1=0 OR source=?1) AND (?2='' OR instr(fold(title || char(10) || body), fold(?2))>0)
      AND unread=1
  )SQL").bind(1, source).bind(2, query).step();
}

}  // namespace plainroot::rss
