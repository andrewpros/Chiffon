#pragma once

#include "ChiffonSimulation.h"

DECLARE_LOG_CATEGORY_EXTERN(LogChiffonSolver, Log, All);

#if !UE_BUILD_SHIPPING
/**
 * Optional solver diagnostics behind the chiffon.* debug console variables: GPU readback checks, debug drawing,
 * collision pass timing and vertex tracking. They only read solver results; nothing here changes the simulation.
 */
namespace ChiffonDiagnostics
{
/** Solver modes that the readback report prints or depends on. */
struct FModes
{
	int32 ClothContacts, Collision, Iterations, SolverMode, Tethers;
};
/** True when chiffon.ValidateSolver asks for a sample that this state has not produced yet. */
bool WantsReadback(const FChiffonSimulationState& State);
void ConsumeReadback(FChiffonSimulationState& State, const FModes& Modes);
void EnqueueReadback(FRDGBuilder& GraphBuilder, FChiffonSimulationState& State, const TSharedPtr<const FChiffonSimulationData, ESPMode::ThreadSafe>& Data,
	const FChiffonFrame& Frame, FRDGBufferRef Totals, FRDGBufferRef SkinPositions, FRDGBufferRef Position, FRDGBufferRef Targets,
	FRDGBufferRef OutputPositions, FRDGBufferRef OutputTangents);
void LogTiming(const FChiffonSimulationData& Data, const FChiffonStepPlan& Plan, bool bNewFrame, float DeltaSeconds, double Move, int32 MaxUpdates);
/** chiffon.LogTiming 2: logs the rendered positions of a free, a half-pinned and a pinned vertex. */
void TrackVertices(FRDGBuilder& GraphBuilder, FChiffonSimulationState& State, const FChiffonSimulationData& Data, const FChiffonFrame& Frame, FRDGBufferRef OutputPositions);
void ConsumePassProfile(FChiffonSimulationState& State);
/** Non-blocking timestamps share one pool for edge and full collision profiling. */
void BeginPassProfile(FChiffonSimulationState& State, const FString& Mesh, uint32 Ticks, bool bEdges);
bool IsCollisionPass(int32 Type);
constexpr int32 SkinHashTiming = ChiffonPassCount;
constexpr int32 SkinRepeatTiming = ChiffonPassCount + 1;
}
#endif
