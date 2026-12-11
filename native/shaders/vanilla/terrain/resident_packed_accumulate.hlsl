#define LC_PACKED_RESIDENT
#pragma radray_keyword_group FOG_MODE "PLAIN" "CLOUDS"
#define SOURCE MULTIDRAW
#pragma radray_keyword_group SURFACE "TRANSLUCENT" "WATER"
#define PHASE ACCUMULATE
#include "vanilla/terrain/packed.hlsli"
