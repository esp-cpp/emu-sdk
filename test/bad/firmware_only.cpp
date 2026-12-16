// calls a firmware function abi/*.abi does not list: mkcore must name it
#include "common.hpp"
extern "C" void esp_restart(void);
int bad::work() {
  esp_restart();
  return 1;
}
