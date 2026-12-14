#define LC_WATER_COVERAGE
#define LC_PACKED_RESIDENT
#pragma radray_keyword_group FOG_MODE "PLAIN" "CLOUD_FLAG" "SKY" "CLOUDS"
#define SOURCE MULTIDRAW
#pragma radray_keyword_group SURFACE "TRANSLUCENT" "WATER"
#define PHASE BOUNDS
#include "vanilla/terrain/packed.hlsli"
