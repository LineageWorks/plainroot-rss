#include "feed.hpp"

#include <glib.h>
#include <libxml/HTMLparser.h>
#include <libxml/parser.h>
#include <libxml/uri.h>

#include <algorithm>
#include <charconv>
#include <memory>

namespace plainroot::rss {
namespace {

using Document = std::unique_ptr<xmlDoc, decltype(&xmlFreeDoc)>;

bool named(const xmlNode *node, const char *name) {
  return node != nullptr && node->type == XML_ELEMENT_NODE &&
      xmlStrEqual(node->name, BAD_CAST name);
}

const xmlNode *child(const xmlNode *node, const char *name) {
  if (node != nullptr)
    for (auto *entry = node->children; entry != nullptr; entry = entry->next)
      if (named(entry, name)) return entry;
  return nullptr;
}

std::string owned(xmlChar *value) {
  std::string text = value == nullptr ? "" : reinterpret_cast<const char *>(value);
  xmlFree(value);
  return text;
}

std::string content(const xmlNode *node) {
  return node == nullptr ? std::string{} : owned(xmlNodeGetContent(node));
}

std::string attribute(const xmlNode *node, const char *name) {
  return owned(xmlGetProp(node, BAD_CAST name));
}

std::string trim(std::string text) {
  const auto first = text.find_first_not_of(" \n\t\r");
  if (first == std::string::npos) return {};
  return text.substr(first, text.find_last_not_of(" \n\t\r") - first + 1);
}

std::string shortened(std::string text, size_t limit) {
  if (text.size() <= limit) return text;
  while ((static_cast<unsigned char>(text[limit]) & 0xc0) == 0x80) --limit;
  text.resize(limit);
  return text;
}

void append_text(const xmlNode *node, std::string &output) {
  for (; node != nullptr; node = node->next) {
    if (named(node, "script") || named(node, "style") || named(node, "head")) continue;
    if (node->type == XML_TEXT_NODE || node->type == XML_CDATA_SECTION_NODE) {
      output += content(node);
      continue;
    }
    if (named(node, "p") || named(node, "div") || named(node, "br") ||
        named(node, "li") || named(node, "blockquote")) {
      if (!output.empty() && output.back() != '\n') output += '\n';
    }
    append_text(node->children, output);
  }
}

std::string markup_text(const xmlNode *node, bool atom) {
  if (node == nullptr) return {};
  const auto type = attribute(node, "type");
  if (atom && type != "html" && type != "xhtml") return trim(content(node));
  std::string output;
  if (type == "xhtml") {
    append_text(node->children, output);
    return trim(std::move(output));
  }
  auto text = content(node);
  const Document html(htmlReadMemory(text.data(), static_cast<int>(text.size()), nullptr, "UTF-8",
      HTML_PARSE_NONET | HTML_PARSE_NOERROR | HTML_PARSE_NOWARNING), xmlFreeDoc);
  if (html) append_text(xmlDocGetRootElement(html.get()), output);
  return trim(html ? std::move(output) : std::move(text));
}

std::string resolve_link(const xmlNode *node, std::string_view source,
                         const std::string &url) {
  if (url.empty()) return {};
  auto base = owned(xmlNodeGetBase(node->doc, node));
  if (!web_url(base)) base = owned(xmlBuildURI(BAD_CAST base.c_str(), BAD_CAST std::string(source).c_str()));
  const auto &origin = base.empty() ? std::string(source) : base;
  auto absolute = owned(xmlBuildURI(BAD_CAST url.c_str(), BAD_CAST origin.c_str()));
  return web_url(absolute) ? absolute : std::string{};
}

std::string link(const xmlNode *node, std::string_view source, bool atom) {
  std::string url;
  const xmlNode *link_node = nullptr;
  for (auto *entry = node->children; entry != nullptr; entry = entry->next) {
    if (!named(entry, "link")) continue;
    link_node = entry;
    if (!atom) {
      url = trim(content(entry));
      break;
    }
    const auto rel = attribute(entry, "rel");
    if (rel.empty() || rel == "alternate") {
      url = trim(attribute(entry, "href"));
      if (!url.empty()) break;
    }
  }
  return link_node ? resolve_link(link_node, source, url) : std::string{};
}

std::vector<std::string> image_enclosures(const xmlNode *node, std::string_view source,
                                          bool atom) {
  std::vector<std::string> urls;
  for (auto *entry = node->children;
       entry != nullptr && urls.size() < maximum_article_images; entry = entry->next) {
    if (atom ? !named(entry, "link") || attribute(entry, "rel") != "enclosure"
             : !named(entry, "enclosure") || entry->ns != nullptr)
      continue;

    auto type = attribute(entry, "type");
    if (const auto end = type.find(';'); end != std::string::npos) type.resize(end);
    type = trim(std::move(type));
    if (g_ascii_strcasecmp(type.c_str(), "image/png") != 0 &&
        g_ascii_strcasecmp(type.c_str(), "image/jpeg") != 0 &&
        g_ascii_strcasecmp(type.c_str(), "image/gif") != 0 &&
        g_ascii_strcasecmp(type.c_str(), "image/webp") != 0)
      continue;

    const auto length = trim(attribute(entry, "length"));
    if (!atom || !length.empty()) {
      size_t bytes = 0;
      const auto end = length.data() + length.size();
      const auto parsed = std::from_chars(length.data(), end, bytes);
      if (parsed.ec != std::errc{} || parsed.ptr != end || bytes > maximum_image_bytes)
        continue;
    }
    auto url = trim(attribute(entry, atom ? "href" : "url"));
    if (atom) url = resolve_link(entry, source, url);
    if (web_url(url) && std::ranges::find(urls, url) == urls.end())
      urls.push_back(std::move(url));
  }
  return urls;
}

}  // namespace

bool web_url(std::string_view value) {
  if (value.empty() || value.size() > 8192 || value.find_first_of(" \n\r\t") != std::string_view::npos ||
      value.find('\0') != std::string_view::npos)
    return false;
  const std::unique_ptr<GUri, decltype(&g_uri_unref)> uri(
      g_uri_parse(std::string(value).c_str(), G_URI_FLAGS_NONE, nullptr), g_uri_unref);
  if (!uri || g_uri_get_userinfo(uri.get()) != nullptr || g_uri_get_host(uri.get()) == nullptr ||
      *g_uri_get_host(uri.get()) == '\0')
    return false;
  const auto *scheme = g_uri_get_scheme(uri.get());
  return g_strcmp0(scheme, "http") == 0 || g_strcmp0(scheme, "https") == 0;
}

std::optional<FeedDocument> parse_feed(std::string_view xml, std::string_view source) {
  if (xml.empty() || xml.size() > 4U * 1024U * 1024U) return std::nullopt;
  int flags = XML_PARSE_NONET | XML_PARSE_NOERROR | XML_PARSE_NOWARNING;
#if LIBXML_VERSION >= 21300
  flags |= XML_PARSE_NO_XXE;
#endif
  const Document document(xmlReadMemory(xml.data(), static_cast<int>(xml.size()), nullptr, nullptr,
      flags), xmlFreeDoc);
  if (!document || document->intSubset || document->extSubset) return std::nullopt;
  const auto *root = xmlDocGetRootElement(document.get());
  const bool atom = named(root, "feed");
  const bool rdf = named(root, "RDF");
  const bool rss2 = named(root, "rss") && attribute(root, "version") == "2.0";
  const auto *channel = atom ? root : (named(root, "rss") || rdf) ? child(root, "channel") : nullptr;
  if (channel == nullptr) return std::nullopt;
  FeedDocument feed;
  feed.title = shortened(markup_text(child(channel, "title"), atom), 1024);
  for (auto *node = (rdf ? root : channel)->children;
       node != nullptr && feed.articles.size() < 500; node = node->next) {
    if (!named(node, atom ? "entry" : "item")) continue;
    Article article;
    article.title = shortened(markup_text(child(node, "title"), atom), 1024);
    const auto *body = child(node, atom ? "content" : "encoded");
    if (body == nullptr) body = child(node, atom ? "summary" : "description");
    article.body = markup_text(body, atom);
    article.url = link(node, source, atom);
    if (rss2 || atom) article.image_urls = image_enclosures(node, source, atom);
    article.date = trim(content(child(node, atom ? "published" : "pubDate")));
    if (article.date.empty()) article.date = trim(content(child(node, atom ? "updated" : "date")));
    article.date = shortened(std::move(article.date), 256);
    article.key = trim(content(child(node, atom ? "id" : "guid")));
    if (!article.key.empty()) article.key = "id:" + article.key;
    else if (!article.url.empty()) article.key = "url:" + article.url;
    else {
      if (article.title.empty() && article.body.empty()) continue;
      const auto identity = article.title + "\n" + article.date + "\n" + article.body;
      const std::unique_ptr<char, decltype(&g_free)> digest(
          g_compute_checksum_for_string(G_CHECKSUM_SHA256, identity.data(), identity.size()), g_free);
      article.key = std::string("hash:") + digest.get();
    }
    feed.articles.push_back(std::move(article));
  }
  return feed;
}

}  // namespace plainroot::rss
