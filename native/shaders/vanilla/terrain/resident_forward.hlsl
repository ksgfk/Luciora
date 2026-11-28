#pragma radray_keyword_group SURFACE "SOLID" "CUTOUT" "TRANSLUCENT"
#define SOLID 0
#define CUTOUT 1
#define TRANSLUCENT 2
#define RESIDENT_SRP
#if SURFACE == CUTOUT
#define ALPHA_CUTOFF 0.5
#elif SURFACE == TRANSLUCENT
#define ALPHA_CUTOFF 0.1
#endif
#include "terrain.hlsl"
