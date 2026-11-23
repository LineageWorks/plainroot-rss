#include "reader.hpp"

#include <plainroot/i18n/i18n.h>

#include <array>
#include <cstdio>
#include <exception>

int main() {
  plainroot_i18n_options_v1 options{};
  options.struct_size = sizeof(options);
  options.fallback_language_tag = "en-US";
  std::array<char, 512> error{};
  if (plainroot_i18n_initialize_v1(&options, error.data(), error.size()) != PLAINROOT_I18N_RESULT_OK ||
      plainroot_i18n_bind_domain_v1("plainroot-rss", nullptr, error.data(), error.size()) !=
          PLAINROOT_I18N_RESULT_OK) {
    std::fprintf(stderr, "plainroot-rss: %s\n", error.data());
    return 1;
  }
  try {
    plainroot::rss::Reader reader;
    return reader.run();
  } catch (const std::exception &exception) {
    std::fprintf(stderr, "plainroot-rss: %s\n%s\n",
        plainroot::rss::_("Could not start Plainroot RSS."), exception.what());
    return 1;
  }
}
