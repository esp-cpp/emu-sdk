// emu-sdk: included first in every source of a core that builds espp
// (emu_sdk_add_core's ESPP): fmt's configuration for a core.
#pragma once
// fmt's errors (a failed write) go to its assert_fail() (a message, then
// abort(), which the firmware reports) without constructing a
// std::system_error: cores build without exceptions, and one links
// libstdc++'s exception support. (Only fmt's code expands it.)
#define FMT_THROW(x) ::fmt::assert_fail(__FILE__, __LINE__, __func__)
// no std::locale ({:L}): it links libstdc++'s locale machinery, every facet
#define FMT_USE_LOCALE 0
