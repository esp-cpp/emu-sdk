// a thread-local variable (the firmware lays out the thread-local block):
// the link must refuse it
#include "common.hpp"
thread_local int t_count;
int bad::work() { return ++t_count; }
