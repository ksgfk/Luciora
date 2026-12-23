#pragma once
namespace luciora {
struct WorldGraph;
struct CompiledWorldFrame;
bool AddRigidDepth(WorldGraph& graph, const CompiledWorldFrame& frame);
}  // namespace luciora
