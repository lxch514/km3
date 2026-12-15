#include "km3/hal/lys_can_device.hpp"
extern "C" int TestIdentityPreflight() { return km3::RealLysSdk().open ? 1 : 0; }
