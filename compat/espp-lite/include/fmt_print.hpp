// emu-sdk compat: the little of fmt the ports print with: fmt::print and
// fmt::format, for {} and {:<spec>} (floats: .1f, .2f, .3f; ints: x, 08x,
// 02x, d), to stdout (the firmware's console)
#pragma once

#include <cstdio>
#include <string>
#include <string_view>
#include <type_traits>

namespace fmt {
namespace detail {
template <class T> void format_one(std::string &out, std::string_view spec, const T &v) {
  char buf[64];
  using U = std::decay_t<T>;
  if constexpr (std::is_same_v<U, bool>) {
    out += v ? "true" : "false";
    return;
  } else if constexpr (std::is_floating_point_v<U>) {
    const char *f = spec == ".1f" ? "%.1f" : spec == ".2f" ? "%.2f" : spec == ".3f" ? "%.3f" : "%g";
    snprintf(buf, sizeof buf, f, static_cast<double>(v));
  } else if constexpr (std::is_integral_v<U> || std::is_enum_v<U>) {
    // (hex as {:x} / {:08x} / {:02x}: width and zero fill from the spec)
    if (!spec.empty() && spec.back() == 'x') {
      char f[16] = "%";
      size_t n = 1;
      for (char c : spec.substr(0, spec.size() - 1)) {
        if (n < sizeof f - 4 && ((c >= '0' && c <= '9'))) {
          f[n++] = c;
        }
      }
      f[n++] = 'l';
      f[n++] = 'l';
      f[n++] = 'x';
      f[n] = '\0';
      snprintf(buf, sizeof buf, f, static_cast<unsigned long long>(v));
    } else if constexpr (std::is_signed_v<U> || std::is_enum_v<U>) {
      snprintf(buf, sizeof buf, "%lld", static_cast<long long>(v));
    } else {
      snprintf(buf, sizeof buf, "%llu", static_cast<unsigned long long>(v));
    }
  } else if constexpr (std::is_pointer_v<U> && !std::is_same_v<U, const char *> && !std::is_same_v<U, char *>) {
    snprintf(buf, sizeof buf, "%p", static_cast<const void *>(v));
  } else {
    out += std::string_view(v);
    return;
  }
  out += buf;
}
} // namespace detail

template <class... Args> std::string format(std::string_view f, const Args &...args) {
  std::string out;
  size_t at = 0;
  const auto next = [&](const auto &v) {
    const size_t open = f.find('{', at), close = open == f.npos ? f.npos : f.find('}', open);
    if (close == f.npos) {
      return;
    }
    out.append(f.substr(at, open - at));
    std::string_view field = f.substr(open + 1, close - open - 1);
    detail::format_one(out, field.size() && field[0] == ':' ? field.substr(1) : std::string_view{}, v);
    at = close + 1;
  };
  (next(args), ...);
  out.append(f.substr(at));
  return out;
}

template <class... Args> void print(std::string_view f, const Args &...args) {
  fputs(format(f, args...).c_str(), stdout);
}
} // namespace fmt
