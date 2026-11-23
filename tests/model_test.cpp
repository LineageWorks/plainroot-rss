#include "feed.hpp"
#include "store.hpp"

#include <glib.h>
#include <sqlite3.h>

#include <cstdio>
#include <memory>
#include <stdexcept>

namespace {

void expect(bool value, const char *message) {
  if (!value) throw std::runtime_error(message);
}

}  // namespace

int main() try {
  using namespace plainroot::rss;
  constexpr auto url = "https://example.test/news.xml";
  const auto rss = parse_feed(R"(
    <rss version="2.0"><channel><title>Example feed</title>
      <item><title>Café</title><guid>article-a</guid><link>/cafes</link>
        <pubDate>Mon, 23 Nov 2026 10:00:00 +0300</pubDate>
        <description><![CDATA[<p>Hello &amp; welcome</p><img src="inline.png"><script>discard this</script>]]></description>
        <enclosure url="https://example.test/cafe.jpg" length="1024" type="image/jpeg"/>
        <enclosure url="https://example.test/menu.png" length="2048" type="image/png"/>
        <enclosure url="https://example.test/menu.png" length="2048" type="image/png"/>
        <enclosure url="https://example.test/audio.ogg" length="2048" type="audio/ogg"/>
        <enclosure url="https://example.test/unknown.gif" type="image/gif"/>
        <enclosure url="https://example.test/large.webp" length="9000000" type="image/webp"/>
        <enclosure url="file:///tmp/private.png" length="32" type="image/png"/>
        <enclosure url="/relative.png" length="32" type="image/png"/>
      </item>
    </channel></rss>
  )", url);
  expect(rss && rss->title == "Example feed" && rss->articles.size() == 1, "parse RSS");
  expect(rss->articles[0].url == "https://example.test/cafes" &&
      rss->articles[0].body == "Hello & welcome", "resolve links and extract inert text");
  expect(rss->articles[0].image_urls == std::vector<std::string>{
      "https://example.test/cafe.jpg", "https://example.test/menu.png"},
      "parse distinct RSS 2.0 image enclosures with absolute URLs and numeric lengths");

  const auto atom = parse_feed(R"(
    <feed xmlns="http://www.w3.org/2005/Atom"><title>Atom feed</title>
      <entry xml:base="https://example.test/articles/"><id>article-b</id><title>Another entry</title>
        <updated>2026-11-23T06:30:00Z</updated>
        <link rel="self" href="atom.xml"/><link href="b"/>
        <link rel="enclosure" type="image/webp" href="photo.webp"/>
        <content type="text">Keep &lt;tag&gt; as text.</content>
      </entry>
    </feed>
  )", url);
  expect(atom && atom->articles.size() == 1 &&
      atom->articles[0].url == "https://example.test/articles/b" &&
      atom->articles[0].body == "Keep <tag> as text.", "parse Atom alternate links and text");
  expect(atom->articles[0].image_urls == std::vector<std::string>{
      "https://example.test/articles/photo.webp"}, "resolve Atom enclosure against xml:base");
  expect(!parse_feed("<html/>", url) &&
      !parse_feed("<!DOCTYPE rss SYSTEM 'file:///no'><rss><channel/></rss>", url) &&
      !web_url("file:///tmp/read") && !web_url("https://user:password@example.test/"),
      "reject unsupported and unsafe input");

  Store store(":memory:");
  const auto first = store.add_source(url);
  expect(first != 0 && store.add_source(url) == 0 && !store.sources()[0].notify,
      "subscriptions are unique and notifications default to off");
  store.set_notifications(first, true);
  expect(!store.ingest(first, *rss) && !store.ingest(first, *rss),
      "baseline and duplicate refreshes do not notify");
  expect(store.ingest(first, *atom) == &atom->articles.front() && !store.ingest(first, *atom),
      "notify with the newly inserted entry and suppress duplicates");
  const auto second = store.add_source("https://example.test/other");
  expect(!store.ingest(second, *rss) && !store.ingest(second, *atom), "second feed still opted out");
  const auto filtered = store.articles(first, "CAFÉ", true, 20);
  expect(filtered.size() == 1 && store.article(filtered[0].id)->body == "Hello & welcome",
      "filter by source, Unicode search and unread state");
  expect(store.article(filtered[0].id)->image_urls == rss->articles[0].image_urls,
      "store image enclosures in feed order");
  store.set_unread(filtered[0].id, false);
  auto updated = *rss;
  updated.articles[0].image_urls = {"https://example.test/cafe-new.png"};
  expect(!store.ingest(first, updated) && store.articles(first, "café", true, 20).empty(),
      "preserve read state across refreshes");
  expect(store.article(filtered[0].id)->image_urls == updated.articles[0].image_urls,
      "replace image enclosures on refresh without treating the item as new");
  store.rename_source(first, "Renamed feed");
  expect(store.sources()[0].label() == "Renamed feed", "rename a feed");
  auto batch = *rss;
  batch.articles.push_back(atom->articles.front());
  batch.articles.push_back(rss->articles.front());
  batch.articles[1].key += "-new";
  batch.articles[2].key += "-new";
  const auto *notice = store.ingest(first, batch);
  expect(notice == &batch.articles[1] && notice->url == atom->articles.front().url &&
      notice->image_urls == atom->articles.front().image_urls && !store.ingest(first, batch),
      "select the first new entry and return its link and attachments from a batch");
  store.remove_source(first);
  expect(!store.article(filtered[0].id) && store.articles(0, "", false, 20).size() == 2,
      "remove only the selected subscription and its entries");

  const auto third = store.add_source("https://example.test/third");
  auto dated = *atom;
  dated.articles[0].date = "2026-11-23T07:00:00.250Z";
  dated.articles[0].body = "CAFÉ";
  dated.articles.push_back({"another", "Café undated", "", "", "", 0, 0, true, {}});
  dated.articles.push_back({"invalid", "Invalid date", "", "", "unavailable", 0, 0, true, {}});
  store.ingest(third, dated);
  const auto recent = store.articles(0, "", false, 20);
  const auto oldest = store.articles(0, "", false, 20, DateOrder::oldest_first);
  expect(recent.size() == 5 && recent[0].feed == third && recent[1].key == rss->articles[0].key &&
      recent[2].feed == second && recent[2].key == atom->articles[0].key &&
      recent[3].key == "another" && recent[4].key == "invalid",
      "sort RSS and Atom dates across sources by UTC timestamp including fractions");
  expect(oldest.size() == 5 && oldest[0].key == atom->articles[0].key && oldest[0].feed == second &&
      oldest[1].key == rss->articles[0].key && oldest[2].feed == third &&
      oldest[3].key == "invalid" && oldest[4].key == "another",
      "show undated entries after dated entries in either order");
  const auto page = store.articles(third, "café", true, 1);
  expect(page.size() == 1 && page[0].key == atom->articles[0].key, "show only one matching row on this page");
  store.mark_all_read(third, "café");
  expect(store.articles(third, "café", true, 20).empty() &&
      store.articles(third, "", true, 20).size() == 1 &&
      store.articles(second, "café", true, 20).size() == 1,
      "mark matches beyond the page read while preserving other queries and sources");
  store.mark_all_read(0, "");
  expect(store.articles(0, "", true, 20).empty(), "mark every feed read when unfiltered");

  const std::unique_ptr<char, decltype(&g_free)> temporary(
      g_dir_make_tmp("plainroot-rss-model-XXXXXX", nullptr), g_free);
  expect(temporary != nullptr, "create a private database fixture");
  const auto path = std::filesystem::path(temporary.get()) / "reader.sqlite3";
  {
    Store disk(path);
    const auto id = disk.add_source(url);
    disk.set_notifications(id, true);
    expect(!disk.ingest(id, *rss), "suppress notifications on the first refresh");
    disk.set_unread(disk.articles(id, "", false, 20)[0].id, false);
    disk.ingest(id, *atom);
  }
  {
    sqlite3 *handle = nullptr;
    expect(sqlite3_open(path.c_str(), &handle) == SQLITE_OK, "open pre-enclosure fixture");
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> legacy(handle, sqlite3_close);
    expect(sqlite3_exec(legacy.get(), R"SQL(
        DROP TABLE article_images;
        DROP INDEX articles_by_date;
        ALTER TABLE articles DROP COLUMN published_at;
      )SQL", nullptr, nullptr, nullptr) == SQLITE_OK, "simulate a database before enclosures and date sorting");
  }
  {
    Store disk(path);
    const auto feeds = disk.sources();
    const auto entries = disk.articles(0, "", false, 20);
    expect(feeds.size() == 1 && feeds[0].notify && entries.size() == 2 &&
        entries[0].key == rss->articles[0].key && !entries[0].unread && entries[1].key == atom->articles[0].key,
        "backfill stored publication dates and preserve feed, approval and read state");
    expect(disk.article(entries[0].id)->image_urls.empty() &&
        !disk.ingest(feeds[0].id, *rss), "upgrade the store and deduplicate across a restart");
    expect(disk.article(entries[0].id)->image_urls == rss->articles[0].image_urls,
        "populate image enclosures for entries saved before the update");
  }
  std::filesystem::remove_all(temporary.get());
  return 0;
} catch (const std::exception &error) {
  std::fprintf(stderr, "%s\n", error.what());
  return 1;
}
