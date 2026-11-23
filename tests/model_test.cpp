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
  expect(store.ingest(first, *atom) && !store.ingest(first, *atom), "notify only for new entries");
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
  store.remove_source(first);
  expect(!store.article(filtered[0].id) && store.articles(0, "", false, 20).size() == 2,
      "remove only the selected subscription and its entries");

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
  }
  {
    sqlite3 *handle = nullptr;
    expect(sqlite3_open(path.c_str(), &handle) == SQLITE_OK, "open pre-enclosure fixture");
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> legacy(handle, sqlite3_close);
    expect(sqlite3_exec(legacy.get(), "DROP TABLE article_images", nullptr, nullptr, nullptr) ==
        SQLITE_OK, "simulate a database created before image enclosures");
  }
  {
    Store disk(path);
    const auto feeds = disk.sources();
    const auto entries = disk.articles(0, "", false, 20);
    expect(feeds.size() == 1 && feeds[0].notify && entries.size() == 1 && !entries[0].unread,
        "restore the feed, approval and read state from disk");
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
