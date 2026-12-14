#include <core/platform.hlsli>
VK_BINDING(0, 2) RWStructuredBuffer<uint> GridOutput : register(u0, space2);

[shader("compute")]
[numthreads(256, 1, 1)]
void CSMain(uint3 thread : SV_DispatchThreadID) {
    uint count, stride;
    GridOutput.GetDimensions(count, stride);
    if (thread.x < count) GridOutput[thread.x] = 0;
}
