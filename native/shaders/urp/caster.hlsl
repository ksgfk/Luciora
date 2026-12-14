#pragma radray_keyword_group STORAGE "VERTICES" "PACKED"
#include "urp/caster.hlsli"

[shader("pixel")]
void PSMain(Caster input) {
    if (input.cutout != 0 && Atlas.SampleLevel(AtlasSampler, input.uv, 0).a < .5) discard;
}
