#define LC_PACKED_RESIDENT
#pragma radray_keyword_group FOG_MODE "PLAIN" "CLOUD_FLAG" "SKY" "CLOUDS"
#define SOURCE MULTIDRAW
#pragma radray_keyword_group SURFACE "SOLID" "CUTOUT" "TRANSLUCENT" "WATER"
#define PHASE FORWARD
#include "vanilla/terrain/packed.hlsli"
