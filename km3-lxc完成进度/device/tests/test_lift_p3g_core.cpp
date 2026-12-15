#include "lift_p3g_fixture.hpp"
#include <sys/timex.h>
// Existing test-only synchronized-clock seam, without changing Mono/Wall time.
extern "C" int __wrap_adjtimex(struct timex* state) { state->status=0;return 0; }
int main(int argc,char**argv){return km3::lift::p3g::Main(argc,argv,true);}
