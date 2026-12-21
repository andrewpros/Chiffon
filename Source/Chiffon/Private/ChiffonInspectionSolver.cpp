#include "ChiffonInspectionSolver.h"

#if WITH_EDITOR
#include "ChiffonDeformer.h"
#include "ChiffonFrameBindings.h"
#include "ChiffonRender.h"
#include "ChiffonSetting.h"
#include "Components/SkeletalMeshComponent.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "RHICommandList.h"

namespace ChiffonInspection
{
static int32 RuleBit(int32 Group, int32 Column, int32 Count)
{
	return Column == 0 || Column == Count + 1 ? 2 : Column == Group + 1 ? 4 : 8;
}

struct FPendingFrame
{
	FRHIGPUBufferReadback Readback{TEXT("Chiffon.InspectSurface")};
	FRHIPooledRenderQuery Begin, End;
};
}

struct FChiffonInspectionSolver::FHistory
{
	TSharedPtr<const FChiffonSimulationData> Data;
	FChiffonFrame Base;
	TArray<float> Response;
	TArray<FVector3f> Rest;
	TArray<FVector4f> Skin;

	// Only the render thread touches the simulation and pending copies.
	TUniquePtr<FChiffonSimulationState> State, Calm;
	FRenderQueryPoolRHIRef Pool;
	TArray<TUniquePtr<ChiffonInspection::FPendingFrame>> Pending;
	TArray<FChiffonInspectionOutput> Completed;
	FString Failure;
	std::atomic<bool> Busy{false};

	// Each wind case must start with the same velocities, interpolation history and soft-body state.
	// The immutable snapshot remains on the GPU. Never share a writable UAV between cases.
	void RestoreCalm(FRDGBuilder& Graph)
	{
		check(Calm);
		State = MakeUnique<FChiffonSimulationState>();
		State->Data = Calm->Data;
		State->Static = Calm->Static;
		State->Clock = Calm->Clock;
		State->TickCount = Calm->TickCount;
		State->ResetSerial = Calm->ResetSerial;
		State->LastLocation = Calm->LastLocation;
		State->LastRotation = Calm->LastRotation;
		State->PreviousCapsules = Calm->PreviousCapsules;
		State->PreviousCapsuleAssets = Calm->PreviousCapsuleAssets;
		State->LastSoftLumps = Calm->LastSoftLumps;
		State->SoftLumpFade = Calm->SoftLumpFade;
		// CollisionWork is derived from the fixed topology and rules. Rebuild it on first use.
		auto Copy = [&](const TRefCountPtr<FRDGPooledBuffer>& Source, TRefCountPtr<FRDGPooledBuffer>& Target)
		{
			if (!Source) return;
			FRDGBufferRef Dest = Graph.CreateBuffer(Source->Desc, TEXT("Inspection.Restored"));
			AddCopyBufferPass(Graph, Dest, Graph.RegisterExternalBuffer(Source));
			Target = Graph.ConvertToExternalBuffer(Dest);
		};
		Copy(Calm->Positions, State->Positions);
		Copy(Calm->PreviousPositions, State->PreviousPositions);
		Copy(Calm->LastTargets, State->LastTargets);
		Copy(Calm->PreviousOffsets, State->PreviousOffsets);
		Copy(Calm->FrameTargets, State->FrameTargets);
		Copy(Calm->FrameSkin, State->FrameSkin);
		Copy(Calm->SoftInterior, State->SoftInterior);
		Copy(Calm->SoftPrevious, State->SoftPrevious);
		Copy(Calm->PreviousSoftOffsets, State->PreviousSoftOffsets);
		Copy(Calm->SoftLumpState, State->SoftLumpState);
	}

	void Run(FRHICommandListImmediate& Cmd, const TArray<FVector>& Winds, int32 Mask, bool bGravity, bool bReset,
		bool bUnit, bool bSaveCalm, bool bRestoreCalm)
	{
		using namespace ChiffonInspection;
		if (!bRestoreCalm && (bReset || !State)) State = MakeUnique<FChiffonSimulationState>();
		if (!Pool) Pool = RHICreateRenderQueryPool(RQT_AbsoluteTime);
		FChiffonFrame Frame = Base;
		Frame.bTriangleCollision = false;
		for (int32 G = 0; G < Frame.Groups.Num(); ++G)
		{
			auto& Card = Frame.Groups[G];
			if (!bGravity) Card.Acceleration = FVector4f(0, 0, 0, Card.Acceleration.W);
			if (!(Mask & 1)) Card.Motion.W = 0;
			if (!(Mask & 16)) Card.MotionLimits.BackstopClearanceCm = -1;
			for (int32 K = 0; K < Frame.Groups.Num() + 2; ++K)
			{
				uint32& Rule = Frame.CollisionRules[G * (Frame.Groups.Num() + 2) + K];
				if (!(RuleBit(G, K, Frame.Groups.Num()) & Mask)) Rule = 0;
				Frame.bTriangleCollision |= Rule != 0;
			}
		}

		for (int32 I = 0; I < Winds.Num(); ++I)
		{
			const FVector3f Pressure(Winds[I] * (50.0 * Winds[I].Size()));
			for (int32 G = 0; G < Frame.Groups.Num(); ++G)
			{
				Frame.Groups[G].WindAcceleration = FVector4f(Pressure * (bUnit ? 1.f : Response[G]), 0);
			}
			FRDGBuilder Graph(Cmd);
			if (bRestoreCalm && I == 0) RestoreCalm(Graph);
			auto* Targets = CreateStructuredBuffer(Graph, TEXT("Inspection.Rest"), sizeof(FVector4f), Skin.Num(),
				Skin.GetData(), Skin.Num() * sizeof(FVector4f));
			auto* Render = Graph.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(4, Rest.Num() * 3), TEXT("Inspection.Render"));
			// The production output pass only writes the simulated subset.
			Graph.QueueBufferUpload(Render, Rest.GetData(), Rest.Num() * sizeof(FVector3f));
			auto* Tangents = Graph.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(8, Rest.Num() * 2), TEXT("Inspection.Tangents"));
			AddClearUAVPass(Graph, Graph.CreateUAV(Tangents, PF_R32_UINT), 0u);
			auto& Entry = *Pending.Add_GetRef(MakeUnique<FPendingFrame>());
			Entry.Begin = Pool->AllocateQuery();
			Entry.End = Pool->AllocateQuery();
			Graph.AddPass(RDG_EVENT_NAME("Inspection.Begin"), ERDGPassFlags::None,
				[Q = Entry.Begin.GetQuery()](FRHICommandList& List) { List.EndRenderQuery(Q); });
			State->LastFrame = MAX_uint64;
			const uint64 PreviousTicks = State->TickCount;
			const bool bFirst = bReset && I == 0;
			AddChiffonSimulationPasses(Graph, ERHIFeatureLevel::SM6, *State, Data, Targets, Render, Tangents, nullptr,
				1.f / 60.f, bFirst, Frame);
			if (!bFirst && State->TickCount <= PreviousTicks) Failure = TEXT("Solver did not advance. Check chiffon.Simulate.");
			if (!Data->Followers.IsEmpty())
			{
				auto Buffers = GetChiffonStaticBuffers(Graph, Data);
				AddChiffonFollowPass(Graph, ERHIFeatureLevel::SM6, ERDGPassFlags::Compute, Data->Followers.Num(),
					Graph.RegisterExternalBuffer(Buffers->Followers), Targets, Render, Tangents);
			}
			Graph.AddPass(RDG_EVENT_NAME("Inspection.End"), ERDGPassFlags::None,
				[Q = Entry.End.GetQuery()](FRHICommandList& List) { List.EndRenderQuery(Q); });
			AddEnqueueCopyPass(Graph, &Entry.Readback, Render, Rest.Num() * sizeof(FVector3f));
			Graph.Execute();
		}
		if (bSaveCalm) Calm = MoveTemp(State);
		Busy.store(false);
	}

	void Collect()
	{
		for (const auto& P : Pending)
		{
			if (!P->Readback.IsReady())
			{
				Busy.store(false);
				return;
			}
		}
		for (const auto& P : Pending)
		{
			auto& Result = Completed.AddDefaulted_GetRef();
			uint64 A = 0, B = 0;
			if (RHIGetRenderQueryResult(P->Begin.GetQuery(), A, false) &&
				RHIGetRenderQueryResult(P->End.GetQuery(), B, false) && B >= A) Result.GpuMs = (B - A) * 0.001;
			const auto* Values = static_cast<const FVector3f*>(P->Readback.Lock(Rest.Num() * sizeof(FVector3f)));
			if (Values)
			{
				Result.Positions.Append(Values, Rest.Num());
				P->Readback.Unlock();
			}
			else Failure = TEXT("GPU readback failed");
		}
		Pending.Reset();
		Busy.store(false);
	}
};

bool FChiffonInspectionSolver::Init(UChiffonDeformer& Asset, int32 LOD, const TArray<FVector3f>& Rest, FString& Error)
{
	if (GUsingNullRHI || GMaxRHIFeatureLevel < ERHIFeatureLevel::SM6)
	{
		Error = TEXT("Inspection requires a rendering editor with SM6.");
		return false;
	}
	auto* Component = NewObject<USkeletalMeshComponent>();
	Component->SetSkeletalMesh(Asset.Mesh, false);
	auto H = MakeShared<FHistory>();
	H->Data = BuildChiffonInstanceData(&Asset, Component)->LODs.FindRef(LOD);
	if (!H->Data || H->Data->RenderToParticle.Num() != Rest.Num() || H->Data->Particles.IsEmpty())
	{
		Error = TEXT("Invalid simulation snapshot or no simulated vertices.");
		return false;
	}
	FChiffonFrameBindings Bindings;
	TArray<FName> Bones;
	H->Base = Bindings.Capture(*Component, Asset, FVector::ZeroVector, &Bones);
	if (H->Base.SolverMode == EChiffonSolverMode::CPUAsync)
	{
		Error = TEXT("Inspection supports GPU simulations only.");
		return false;
	}
	H->Base.UpdateBudget.Reset();
	H->Base.PassFlags = ERDGPassFlags::Compute;
	H->Base.bUseMorphTargets = false;
	H->Rest = Rest;
	H->Skin.Reserve(Rest.Num());
	for (const auto& P : Rest) H->Skin.Emplace(P, 1.f);
	const int32 N = H->Base.Groups.Num();
	Shapes.SetNum(N);
	for (int32 G = 0; G < N; ++G)
	{
		const auto& Card = H->Base.Groups[G];
		H->Response.Add(FMath::Max(Asset.WindMultiplier, 0.f) * FMath::Max(Asset.Settings[G]->WindResponse, 0.f));
		for (int32 K = 0; K < int32(Card.Motion.W); ++K)
		{
			const int32 Index = int32(Card.Motion.Z) + K;
			const FVector4f A = H->Base.Capsules[2 * Index];
			Shapes[G].Add({ FVector3f(A), FVector3f(H->Base.Capsules[2 * Index + 1]),
				A.W - Asset.Settings[G]->CollisionThickness, Card.Thickness, Bones[Index] });
			EnabledMask |= 1;
		}
		for (int32 K = 0; K < N + 2; ++K)
			if (H->Base.CollisionRules[G * (N + 2) + K]) EnabledMask |= ChiffonInspection::RuleBit(G, K, N);
		if (Card.MotionLimits.BackstopClearanceCm >= 0) EnabledMask |= 16;
	}
	History = MoveTemp(H);
	return true;
}

void FChiffonInspectionSolver::Submit(TArray<FVector> Velocities, int32 Mask, bool bGravity, bool bReset,
	bool bUnitWind, bool bSaveCalm, bool bRestoreCalm)
{
	History->Busy.store(true);
	ENQUEUE_RENDER_COMMAND(ChiffonInspectSubmit)([H = History, Wind = MoveTemp(Velocities), Mask, bGravity,
		bReset, bUnitWind, bSaveCalm, bRestoreCalm](FRHICommandListImmediate& Cmd)
	{
		H->Run(Cmd, Wind, Mask, bGravity, bReset, bUnitWind, bSaveCalm, bRestoreCalm);
	});
}

bool FChiffonInspectionSolver::Poll(TArray<FChiffonInspectionOutput>& Out, FString& Error)
{
	if (History->Busy.load()) return false;
	if (!History->Completed.IsEmpty())
	{
		Out = MoveTemp(History->Completed);
		Error = History->Failure;
		return true;
	}
	History->Busy.store(true);
	ENQUEUE_RENDER_COMMAND(ChiffonInspectCollect)([H = History](FRHICommandListImmediate&) { H->Collect(); });
	return false;
}
#endif
