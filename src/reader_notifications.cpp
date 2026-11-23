#include "reader.hpp"

#include <plainroot/image/image.h>
#include <plainroot/notifications/client.h>

#include <gio/gio.h>
#include <png.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace plainroot::rss {
namespace {

constexpr size_t maximum_body_bytes = 16384;

std::string escape_markup(std::string_view text) {
  const std::unique_ptr<char, decltype(&g_free)> escaped(
      g_markup_escape_text(text.data(), text.size()), g_free);
  return escaped.get();
}

void prune_thumbnails(const std::filesystem::path &directory) {
  struct Thumbnail {
    std::filesystem::path path;
    std::filesystem::file_time_type modified;
  };
  std::vector<Thumbnail> files;
  for (const auto &file : std::filesystem::directory_iterator(directory)) {
    if (file.path().extension() == ".png" && file.is_regular_file())
      files.push_back({file.path(), file.last_write_time()});
  }
  constexpr size_t capacity = PLAINROOT_NOTIFICATION_HISTORY_LIMIT_V1;
  if (files.size() <= capacity) return;
  std::ranges::sort(files, {}, &Thumbnail::modified);
  for (size_t i = 0; i < files.size() - capacity; ++i) {
    std::error_code ignored;
    std::filesystem::remove(files[i].path, ignored);
  }
}

std::string cache_thumbnail(std::span<const uint8_t> bytes) {
  if (bytes.empty()) return {};
  const std::unique_ptr<plainroot_image, decltype(&plainroot_image_destroy)> decoded(
      decode_feed_image(bytes), plainroot_image_destroy);
  plainroot_image_data_v1 source{};
  source.struct_size = sizeof(source);
  if (!decoded || plainroot_image_get_data_v1(decoded.get(), &source) != PLAINROOT_IMAGE_RESULT_OK ||
      source.width == 0 || source.height == 0) return {};

  const auto scale = std::min({1.0, 200.0 / source.width, 100.0 / source.height});
  png_image thumbnail{};
  thumbnail.version = PNG_IMAGE_VERSION;
  thumbnail.width = std::max(1U, static_cast<uint32_t>(scale * source.width));
  thumbnail.height = std::max(1U, static_cast<uint32_t>(scale * source.height));
  thumbnail.format = PNG_FORMAT_RGBA;
  std::vector<uint8_t> pixels(PNG_IMAGE_SIZE(thumbnail));
  for (uint32_t y = 0; y < thumbnail.height; ++y) {
    const auto *row = source.rgba + (y * source.height / thumbnail.height) * source.row_stride;
    for (uint32_t x = 0; x < thumbnail.width; ++x) {
      const auto source_x = x * source.width / thumbnail.width;
      std::memcpy(pixels.data() + (y * thumbnail.width + x) * 4, row + source_x * 4, 4);
    }
  }
  png_alloc_size_t size = PNG_IMAGE_PNG_SIZE_MAX(thumbnail);
  std::vector<uint8_t> png(size);
  if (!png_image_write_to_memory(&thumbnail, png.data(), &size, 0, pixels.data(), 0, nullptr))
    return {};

  const auto directory = std::filesystem::path(g_get_user_cache_dir()) /
      "plainroot/rss/notification-images";
  const std::unique_ptr<char, decltype(&g_free)> name(g_uuid_string_random(), g_free);
  const auto path = directory / (std::string(name.get()) + ".png");
  const std::unique_ptr<char, decltype(&g_free)> uri(
      g_filename_to_uri(path.c_str(), nullptr, nullptr), g_free);
  if (!uri || std::strlen(uri.get()) > 4096) return {};

  static std::mutex cache_mutex;
  const std::lock_guard lock(cache_mutex);
  if (g_mkdir_with_parents(directory.c_str(), 0700) != 0 ||
      !g_file_set_contents_full(path.c_str(), reinterpret_cast<const char *>(png.data()), size,
                              G_FILE_SET_CONTENTS_CONSISTENT, 0600, nullptr))
    return {};
  prune_thumbnails(directory);
  return uri.get();
}

}  // namespace

void Reader::notify_new_entries(const Source &feed, const Article &entry) {
  const auto title = escape_markup(entry.title.empty() ? _("Untitled entry") : entry.title);
  FeedNotice notice{feed.id, _("New feed entries"), {}, escape_markup(_("Attached image"))};
  const auto label = escape_markup(feed.label());
  if (!label.empty() && label.size() <= 2048) notice.body = label + '\n';
  if (entry.url.size() <= 4096 && web_url(entry.url)) {
    const auto url = escape_markup(entry.url);
    const auto link = "<a href=\"" + url + "\">" + title + "</a>";
    if (notice.body.size() + link.size() <= maximum_body_bytes) notice.body += link;
    else notice.body += title;
  } else {
    notice.body += title;
  }

  if (!entry.image_urls.empty() && pending_notices_.size() < 4) {
    const auto request = submit_image_request(entry.image_urls.front(), 8000);
    if (request != 0) {
      pending_notices_.emplace(request, std::move(notice));
      return;
    }
  }
  send_notice(std::move(notice));
}

void Reader::complete_notice_image(const plainroot_net_event_v1 &event) {
  auto pending = pending_notices_.extract(event.request_id);
  auto &notice = pending.mapped();
  const auto sources = store_.sources();
  const auto feed = std::ranges::find(sources, notice.source, &Source::id);
  if (feed == sources.end() || !feed->notify) return;
  if (event.outcome == PLAINROOT_NET_OUTCOME_OK && event.http_status >= 200 &&
      event.http_status < 300 && event.data != nullptr) {
    send_notice(std::move(notice), {event.data, event.data_size});
  } else {
    send_notice(std::move(notice));
  }
}

void Reader::send_notice(FeedNotice notice, std::span<const uint8_t> image) {
  struct Job { FeedNotice notice; std::vector<uint8_t> bytes; };
  auto job = std::make_unique<Job>(Job{std::move(notice), {image.begin(), image.end()}});
  auto *task = g_task_new(nullptr, nullptr, nullptr, nullptr);
  g_task_set_task_data(task, job.release(), [](void *data) { delete static_cast<Job *>(data); });
  g_task_run_in_thread(task, [](GTask *task, void *, void *data, GCancellable *) {
    auto &job = *static_cast<Job *>(data);
    auto &message = job.notice;
    try {
      const auto uri = cache_thumbnail(job.bytes);
      if (!uri.empty()) {
        const auto image = "\n<img src=\"" + escape_markup(uri) + "\" alt=\"" +
            message.image_alt + "\"/>";
        if (message.body.size() + image.size() <= maximum_body_bytes) message.body += image;
      }
    } catch (const std::exception &error) {
      std::fprintf(stderr, "plainroot-rss: could not cache notification image: %s\n", error.what());
    }
    const plainroot_notification_v2 notification{sizeof(notification),
        {sizeof(notification.base), message.summary.c_str(), message.body.c_str(), app_title,
         "application-rss+xml", 0, -1, PLAINROOT_NOTIFICATION_NORMAL}, app_id};
    uint32_t id = 0;
    g_task_return_boolean(task, plainroot_notifications_send_v2(&notification, &id) ==
        PLAINROOT_NOTIFICATIONS_OK);
  });
  g_object_unref(task);
}

}  // namespace plainroot::rss
