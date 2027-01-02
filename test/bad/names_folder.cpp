// builds, but its file names a folder of the machine that built it: mkcore says
// so (another checkout's build of the same sources is another core)
#include "common.hpp"
int bad::work() { return sdk::host::core_id() == 0 ? 0 : EMU_BAD_FOLDER[sdk::host::core_id() % sizeof EMU_BAD_FOLDER]; }
