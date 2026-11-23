#include "reader.hpp"

#include <plainroot/image/image.h>

#include <gio/gio.h>

#include <algorithm>
#include <cstring>
#include <span>

namespace plainroot::rss {
namespace {

struct ImageDecode {
  std::vector<uint8_t> bytes;
  std::weak_ptr<int> lifetime;
  Reader *reader;
  uint64_t generation;
  size_t index;
};

plainroot_image_format_v1 image_format(std::span<const uint8_t> bytes) {
  constexpr std::array<uint8_t, 8> png{137, 80, 78, 71, 13, 10, 26, 10};
  if (bytes.size() >= png.size() && std::equal(png.begin(), png.end(), bytes.begin()))
    return PLAINROOT_IMAGE_FORMAT_PNG;
  if (bytes.size() >= 3 && bytes[0] == 0xff && bytes[1] == 0xd8 && bytes[2] == 0xff)
    return PLAINROOT_IMAGE_FORMAT_JPEG;
  if (bytes.size() >= 6 && (std::memcmp(bytes.data(), "GIF87a", 6) == 0 ||
                            std::memcmp(bytes.data(), "GIF89a", 6) == 0))
    return PLAINROOT_IMAGE_FORMAT_GIF;
  if (bytes.size() >= 12 && std::memcmp(bytes.data(), "RIFF", 4) == 0 &&
      std::memcmp(bytes.data() + 8, "WEBP", 4) == 0)
    return PLAINROOT_IMAGE_FORMAT_WEBP;
  return {};
}

void decode(GTask *task, gpointer, gpointer task_data, GCancellable *) {
  const auto &job = *static_cast<ImageDecode *>(task_data);
  g_task_return_pointer(task, decode_feed_image(job.bytes), [](gpointer data) {
    plainroot_image_destroy(static_cast<plainroot_image *>(data));
  });
}

}  // namespace

plainroot_image *decode_feed_image(std::span<const uint8_t> bytes) {
  plainroot_image *image = nullptr;
  plainroot_core_stream_reader *stream = nullptr;
  const auto format = image_format(bytes);
  if (format != 0 &&
      plainroot_core_stream_reader_open_memory_v1(bytes.data(), bytes.size(),
                                                 &stream) == PLAINROOT_CORE_STREAM_OK) {
    (void)plainroot_image_load_reader_v1(stream, format, &image, nullptr, 0);
    plainroot_core_stream_reader_release_v1(stream);
  }
  return image;
}

uint64_t Reader::submit_image_request(const std::string &url, uint32_t timeout_ms) {
  if (!web_url(url)) return 0;
  const plainroot_net_header_v1 headers[] = {
      {sizeof(plainroot_net_header_v1), "Accept", "image/png, image/jpeg, image/gif, image/webp"},
      {sizeof(plainroot_net_header_v1), "User-Agent", user_agent}};
  plainroot_net_request_options_v1 request{};
  request.struct_size = sizeof(request);
  request.method = "GET";
  request.url = url.c_str();
  request.headers = headers;
  request.header_count = std::size(headers);
  request.maximum_response_bytes = maximum_image_bytes;
  request.connect_timeout_ms = 5000;
  request.total_timeout_ms = timeout_ms;
  uint64_t ticket = 0;
  if (plainroot_net_client_submit_v1(net_, &request, &ticket) != PLAINROOT_NET_OK) return 0;
  return ticket;
}

void Reader::update_article_images(const std::vector<std::string> &urls) {
  if (image_urls_ != urls) {
    if (image_request_ != 0) {
      (void)plainroot_net_client_cancel_v1(net_, image_request_);
      image_request_ = 0;
    }
    ++image_generation_;
    image_urls_ = urls;
    next_image_ = 0;
    (void)plainroot_ui_widget_set_visible_v1(article_images_, 0);
    (void)plainroot_ui_widget_set_visible_v1(article_image_status_, 0);
    (void)plainroot_ui_carousel_clear_v1(article_images_);
  }
  request_article_image();
}

void Reader::request_article_image() {
  if (!window_ || !image_renderer_ready_ || image_request_ != 0 || decoding_image_) return;
  while (next_image_ < image_urls_.size() && next_image_ < image_resources_.size()) {
    image_request_ = submit_image_request(image_urls_[next_image_++], 15000);
    if (image_request_ != 0) return;
  }
  uint32_t active = 0, count = 0;
  if (!image_urls_.empty() &&
      plainroot_ui_carousel_get_active_v1(article_images_, &active, &count) ==
          PLAINROOT_UI_RESULT_OK && count == 0) {
    (void)plainroot_ui_widget_set_visible_v1(article_image_status_, 1);
    redraw();
  }
}

void Reader::complete_article_image(const plainroot_net_event_v1 &event) {
  image_request_ = 0;
  if (event.outcome != PLAINROOT_NET_OUTCOME_OK || event.http_status < 200 ||
      event.http_status >= 300 || !event.data || event.data_size == 0) {
    request_article_image();
    return;
  }
  auto job = std::make_unique<ImageDecode>(ImageDecode{
      {event.data, event.data + event.data_size}, image_lifetime_, this,
      image_generation_, next_image_ - 1});
  auto *task = g_task_new(nullptr, nullptr, [](GObject *, GAsyncResult *result, gpointer) {
    auto *task = G_TASK(result);
    const auto &job = *static_cast<ImageDecode *>(g_task_get_task_data(task));
    const std::unique_ptr<plainroot_image, decltype(&plainroot_image_destroy)> image(
        static_cast<plainroot_image *>(g_task_propagate_pointer(task, nullptr)),
        plainroot_image_destroy);
    if (job.lifetime.expired()) return;
    auto &reader = *job.reader;
    reader.decoding_image_ = false;
    if (image && job.generation == reader.image_generation_)
      reader.display_article_image(job.index, image.get());
    reader.request_article_image();
  }, nullptr);
  g_task_set_task_data(task, job.release(), [](gpointer data) {
    delete static_cast<ImageDecode *>(data);
  });
  decoding_image_ = true;
  g_task_run_in_thread(task, decode);
  g_object_unref(task);
}

void Reader::display_article_image(size_t index, const plainroot_image *image) {
  plainroot_image_data_v1 pixels{};
  pixels.struct_size = sizeof(pixels);
  constexpr uint64_t maximum_pixels = 8U * 1024U * 1024U;
  if (!window_ || plainroot_image_get_data_v1(image, &pixels) != PLAINROOT_IMAGE_RESULT_OK ||
      static_cast<uint64_t>(pixels.width) * pixels.height > maximum_pixels)
    return;

  const plainroot_toolkit_image_data_v1 source{sizeof(source), pixels.width, pixels.height,
      pixels.row_stride, pixels.rgba, pixels.byte_count};
  auto &resource = image_resources_[index];
  // Reusing slots keeps resource ownership bounded and lets the renderer retire
  // replaced textures after their frames complete.
  const auto uploaded = resource
      ? plainroot_toolkit_window_update_image_v1(window_, resource, &source, nullptr, 0)
      : plainroot_toolkit_window_create_image_v1(window_, &source, &resource, nullptr, 0);
  if (uploaded != PLAINROOT_TOOLKIT_RESULT_OK) return;

  constexpr float preview_width = 432.0F;
  const float height = std::clamp(preview_width * pixels.height / pixels.width, 96.0F, 320.0F);
  const auto *name = _("Attached image");
  auto *widget = plainroot_ui_image_create_v1(context_, resource, pixels.width, pixels.height,
      preview_width, height, PLAINROOT_UI_IMAGE_FIT_CONTAIN, name, std::strlen(name), 0);
  if (!widget) return;
  if (plainroot_ui_carousel_add_slide_v1(article_images_, widget) != PLAINROOT_UI_RESULT_OK) {
    (void)plainroot_ui_widget_destroy_subtree_v1(widget);
    return;
  }
  (void)plainroot_ui_widget_set_visible_v1(article_images_, 1);
  redraw();
}

}  // namespace plainroot::rss
