#include "ChiffonInspectionSession.h"
#include "ChiffonInspectionGeometry.h"
#include "ChiffonDeformer.h"
#include "Async/ParallelFor.h"
#include "Tasks/Task.h"
#include "Misc/Base64.h"
#include "HAL/IConsoleManager.h"

namespace ChiffonInspection
{
struct FReading
{
	int32 Count = 0, Pins = 0, Shapes = 0, Contacts = 0, Penetrating = 0, PinnedInside = 0, Multiple = 0;
	int32 WorstVertex = -1, WorstBone = -1, NearBody = 0, Behind = 0, Cuts = 0, CutFace = -1;
	int32 Turned = 0, Unbound = 0;
	int32 NewCuts = 0, NewPenetrating = 0, NewCutFace = -1, BodySamples = 0;
	float AddedDepth = 0;
	float Depth = 0, Shortfall = 0, BodyDepth = 0, Travel = 0, Offset = 0, Step = 0, Stretch = 1, Seam = 0, Follow = 0;
	void Write(FString& Text, double GpuMs) const
	{
		Text.Appendf(TEXT("%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%.5f,%.5f,%.5f,%.5f,%.5f,%.5f,%.5f,%.5f,%.5f,%.5f,%.4f\n"),
			Count, Pins, Shapes, Contacts, Penetrating, PinnedInside, Multiple, WorstVertex, WorstBone,
			NearBody, Behind, Cuts, CutFace, Turned, Unbound, NewCuts, NewPenetrating, NewCutFace, BodySamples,
			Depth, Shortfall, BodyDepth, Travel, Offset, Step, Stretch, Seam, Follow, AddedDepth, GpuMs);
	}
};

struct FPoint
{
	FVector3f Position;
	uint8 Depth, Body, Offset, Flags;
};
static_assert(sizeof(FPoint) == 16);
struct FCalmFrame
{
	TArray<FReading> Stats;
	TArray<FVector3f> ActivePositions;
};
struct FSample
{
	TArray<FPoint> Points;
	TArray<float> Depths;
	TArray<bool> Cuts;
	FString Rows;
};
}

struct FChiffonInspectionData
{
	FChiffonInspectionSolver Solver;
	TArray<FVector3f> Rest, Previous, Baseline;
	TArray<int32> Groups, Active, SeamMate;
	TArray<bool> Pins, IsBody;
	TArray<FIntVector> Cloth;
	TArray<int32> ClothIds, ClothGroups;
	TArray<FChiffonFollowBinding> Followers;
	TArray<TArray<int32>> BoneIds;
	FChiffonCookMesh Body;
	TUniquePtr<ChiffonCook::FBodyTree> Tree;
	TArray<float> Signs;
	bool bSeparate = false, bPending = false, bReading = false;
	bool bGravity = false, bReset = false, bUnitWind = false, bSaveCalm = false, bRestoreCalm = false;
	int32 Mask = 0, Submitted = 0;
	TArray<FVector> Winds;
	TArray<ChiffonInspection::FCalmFrame> CalmFrames;
	// Only Next is filled from the render thread's completed output. The worker owns its
	// input by value, and the game thread publishes Working only after the task finishes.
	TArray<FChiffonInspectionOutput> Next;
	UE::Tasks::FTask Evaluation;
	TArray<ChiffonInspection::FSample> Working;
	TArray<ChiffonInspection::FSample> Samples;
	ChiffonInspection::FSample Reference;

	void SubmitNext()
	{
		const int32 Start = Submitted;
		Submitted = FMath::Min(Start + 8, Winds.Num());
		TArray<FVector> Batch(Winds.GetData() + Start, Submitted - Start);
		Solver.Submit(MoveTemp(Batch), Mask, bGravity, bReset && Start == 0, bUnitWind,
			bSaveCalm && Submitted == Winds.Num(), bRestoreCalm && Start == 0);
		bReading = true;
	}

	void Evaluate(const TArray<FVector3f>& Points, const TArray<FVector3f>& Prev, double Ms,
		ChiffonInspection::FSample& Sample, ChiffonInspection::FCalmFrame* Calm = nullptr) const
	{
		using namespace ChiffonInspection;
		TArray<FReading> Stats;
		Stats.SetNum(Solver.Shapes.Num());
		Sample.Points.SetNumUninitialized(Points.Num());
		const bool bReference = &Sample == &Reference;
		if (bReference)
		{
			Sample.Depths.SetNumZeroed(Points.Num());
			Sample.Cuts.Init(false, Cloth.Num());
		}
		const FBodySurface Surface(*Tree, bSeparate ? BodyPositions : Points);
		for (int32 V : Active)
		{
			const int32 G = Groups[V];
			auto& S = Stats[G];
			const FVector3f P = Points[V];
			++S.Count;
			S.Pins += Pins[V];
			S.Shapes = Solver.Shapes[G].Num();
			float Depth = 0, BodyDepth = 0;
			int32 Touch = 0;
			for (int32 I = 0; I < S.Shapes; ++I)
			{
				const auto& Shape = Solver.Shapes[G][I];
				const float Gap = SignedGap(P, Shape);
				if (Gap <= Shape.Margin + 0.01f) ++Touch;
				S.Shortfall = FMath::Max(S.Shortfall, (Shape.Margin - Gap) * 10);
				Depth = FMath::Max(Depth, -10 * Gap);
				if (Depth > S.Depth)
				{
					S.Depth = Depth;
					S.WorstVertex = V;
					S.WorstBone = BoneIds[G][I];
				}
			}
			S.Contacts += Touch > 0;
			S.Multiple += Touch > 1;
			S.Penetrating += Depth > 0.001f;
			S.PinnedInside += Depth > 0.001f && Pins[V];
			if (bReference) Sample.Depths[V] = Depth;
			else
			{
				S.NewPenetrating += Depth > 0.001f && Reference.Depths[V] <= 0.001f;
				S.AddedDepth = FMath::Max(S.AddedDepth, Depth - Reference.Depths[V]);
			}
			// Open VRM surfaces do not define a solid. Distance on the inward side is only a near-surface estimate.
			if (!IsBody[V] && !Surface.Bounds.IsEmpty())
			{
				++S.BodySamples;
				int32 Face = INDEX_NONE;
				float Best = 4.f; // 2 cm band, squared
				Surface.Nearest(0, P, Best, Face);
				if (Face >= 0)
				{
					const auto& T = Surface.Triangles[Face];
					S.NearBody += Best <= 0.01f;
					if (((P - T.P[0]) | T.Normal()) * Signs[Face] < 0 && Best > 1.e-8f)
					{
						BodyDepth = 10 * FMath::Sqrt(Best);
						S.BodyDepth = FMath::Max(S.BodyDepth, BodyDepth);
						++S.Behind;
					}
				}
			}
			const float Offset = 10 * (P - Baseline[V]).Size();
			S.Offset = FMath::Max(S.Offset, Offset);
			S.Travel = FMath::Max(S.Travel, 10 * (P - Rest[V]).Size());
			S.Step = FMath::Max(S.Step, 10 * (P - Prev[V]).Size());
			if (SeamMate[V] >= 0)
			{
				const int32 U = SeamMate[V];
				S.Seam = FMath::Max(S.Seam, 10 * ((P - Rest[V]) - (Points[U] - Rest[U])).Size());
			}
			auto Quantize = [](float Mm) { return uint8(FMath::Clamp(Mm * 10.f + 0.5f, 0.f, 255.f)); };
			Sample.Points[V] = {P, Quantize(Depth), Quantize(BodyDepth), Quantize(Offset), uint8(Pins[V])};
		}
		for (int32 I = 0; I < Cloth.Num(); ++I)
		{
			const auto V = Cloth[I];
			auto& S = Stats[ClothGroups[I]];
			const FTriangle T{{Points[V.X], Points[V.Y], Points[V.Z]}};
			const FTriangle Initial{{Rest[V.X], Rest[V.Y], Rest[V.Z]}};
			S.Turned += (T.Normal() | Initial.Normal()) < 0;
			for (int32 J = 0; J < 3; ++J)
			{
				const int32 K = (J + 1) % 3;
				const float Den = (Initial.P[K] - Initial.P[J]).SizeSquared();
				if (Den > 1.e-6f) S.Stretch = FMath::Max(S.Stretch, (T.P[K] - T.P[J]).SizeSquared() / Den);
			}
			if (Surface.Bounds.IsEmpty() || IsBody[V.X] || IsBody[V.Y] || IsBody[V.Z]) continue;
			FBounds Box;
			for (auto P : T.P) Box.Add(P);
			if (Surface.Intersects(0, T, Box))
			{
				++S.Cuts;
				if (bReference) Sample.Cuts[I] = true;
				else if (!Reference.Cuts[I])
				{
					++S.NewCuts;
					if (S.NewCutFace < 0) S.NewCutFace = ClothIds[I];
				}
				if (S.CutFace < 0) S.CutFace = ClothIds[I];
				for (int32 K = 0; K < 3; ++K) if (Groups[V[K]] >= 0) Sample.Points[V[K]].Flags |= 2;
			}
		}
		for (const auto& B : Followers)
		{
			const auto V = B.Vertices;
			auto& S = Stats[Groups[V.X]];
			if (V.Y < 0) { ++S.Unbound; continue; }
			auto Distance = [&](const TArray<FVector3f>& X)
			{
				return (X[V.X] - X[V.Y] - (X[V.Z] - X[V.Y]) * B.Coordinates.X - (X[V.W] - X[V.Y]) * B.Coordinates.Y).Size();
			};
			S.Follow = FMath::Max(S.Follow, 10 * FMath::Abs(Distance(Points) - Distance(Rest)));
		}
		for (auto& S : Stats)
		{
			S.Stretch = FMath::Sqrt(S.Stretch);
			S.Write(Sample.Rows, Ms);
		}
		if (Calm)
		{
			Calm->Stats = MoveTemp(Stats);
			Calm->ActivePositions.Reserve(Active.Num());
			for (int32 V : Active) Calm->ActivePositions.Add(Points[V]);
		}
	}

	// Gravity compares against B. The very same lead-in in a wind case compares against
	// the final gravity frame instead. Rebase per vertex once, before discarding positions.
	FString RebaseCalm()
	{
		ParallelFor(CalmFrames.Num(), [&](int32 I)
		{
			auto& Frame = CalmFrames[I];
			for (auto& S : Frame.Stats) S.Offset = 0;
			for (int32 K = 0; K < Active.Num(); ++K)
			{
				const int32 V = Active[K];
				auto& S = Frame.Stats[Groups[V]];
				S.Offset = FMath::Max(S.Offset, 10 * (Frame.ActivePositions[K] - Previous[V]).Size());
			}
		});
		FString Rows;
		for (const auto& Frame : CalmFrames)
		{
			for (const auto& S : Frame.Stats) S.Write(Rows, -1);
		}
		CalmFrames.Empty();
		return Rows;
	}
	TArray<FVector3f> BodyPositions;
};

bool UChiffonInspectionSession::PrepareInspection(UChiffonDeformer* Deformer, int32 LOD, const TArray<FName>& BodySlots)
{
	if (Inspection || !IsValid(Deformer) || !Deformer->Mesh || Deformer->Settings.Contains(nullptr))
	{
		Failure = TEXT("Provide a fresh session and a valid deformer with a mesh.");
		return false;
	}
	const auto* Collision = IConsoleManager::Get().FindConsoleVariable(TEXT("chiffon.Collision"));
	if (Collision && Collision->GetInt() == 0)
	{
		Failure = TEXT("chiffon.Collision is disabled.");
		return false;
	}
	auto* Cache = UChiffonCookLibrary::FindCache(Deformer, LOD);
	if (!Cache || !UChiffonCookLibrary::IsCacheCurrent(Deformer, Cache, Failure))
	{
		if (Failure.IsEmpty()) Failure = TEXT("Rebuild the requested simulation LOD first.");
		return false;
	}
	const auto& Cook = Cache->Data;
	FChiffonCookMesh Mesh;
	if (!FChiffonCooker::ReadMesh(Deformer->Mesh, LOD, Mesh, Failure)) return false;
	const int32 N = Mesh.Vertices.Num();
	auto D = MakeShared<FChiffonInspectionData>();
	for (const auto& V : Mesh.Vertices) D->Rest.Add(V.Position);
	if (!D->Solver.Init(*Deformer, LOD, D->Rest, Failure)) return false;
	EnabledMask = D->Solver.EnabledMask;
	for (const auto& Shapes : D->Solver.Shapes)
	{
		auto& Indices = D->BoneIds.AddDefaulted_GetRef();
		for (const auto& S : Shapes) Indices.Add(ShapeBones.AddUnique(S.Bone));
	}

	D->Groups.Init(-1, N);
	D->SeamMate.Init(-1, N);
	D->Pins.Init(false, N);
	D->IsBody.Init(false, N);
	TMap<int32, int32> First;
	for (int32 V = 0; V < N; ++V)
	{
		const int32 P = Cook.RenderToParticle[V];
		if (P < 0) continue;
		const auto& Particle = Cook.Particles[P];
		D->Groups[V] = Particle.Group;
		D->Pins[V] = (Cook.RenderBindingWeights.IsEmpty() ? Particle.Mask : Cook.RenderBindingWeights[V].W) <= 0;
		const int32 Weld = Cook.RenderNormalGroups.IsEmpty() ? P : Cook.RenderNormalGroups[V];
		if (Weld >= 0)
		{
			if (const int32* U = First.Find(Weld)) D->SeamMate[V] = *U;
			else First.Add(Weld, V);
		}
	}

	bool bHasBody = false;
	FChiffonCookMesh Separate;
	if (!FChiffonCooker::ReadBody(*Cache, Separate, bHasBody, Failure)) return false;
	D->Followers = Cook.Followers;
	if (!D->Followers.IsEmpty())
	{
		// The cook stores Follow bindings in vertex order without a group ID. Recover first-owner selection.
		TArray<int32> Owners;
		Owners.Init(-1, N);
		for (int32 G = 0; G < Deformer->Settings.Num(); ++G)
		{
			auto* Card = Deformer->Settings[G].Get();
			if (!Card->bEnabled || !Card->IsFollower()) continue;
			FChiffonCookedData Alone;
			if (!FChiffonCooker::Cook(Mesh, bHasBody ? &Separate : nullptr, { Card }, Deformer->WeldTolerance, Alone, Failure, true)) return false;
			for (const auto& B : Alone.Followers) if (Owners[B.Vertices.X] < 0) Owners[B.Vertices.X] = G;
		}
		for (const auto& B : D->Followers)
		{
			const int32 V = B.Vertices.X;
			if (!Owners.IsValidIndex(V) || Owners[V] < 0)
			{
				Failure = TEXT("Unable to map a Follow vertex to its card.");
				return false;
			}
			D->Groups[V] = Owners[V];
		}
	}
	for (int32 V = 0; V < N; ++V) if (D->Groups[V] >= 0) D->Active.Add(V);
	for (int32 F = 0; F < Mesh.Triangles.Num(); ++F)
	{
		const auto V = Mesh.Triangles[F];
		int32 G = D->Groups[V.X];
		if (G < 0) G = D->Groups[V.Y];
		if (G < 0) G = D->Groups[V.Z];
		if (G < 0) continue;
		D->Cloth.Add(V);
		D->ClothGroups.Add(G);
		D->ClothIds.Add(F);
	}

	D->bSeparate = BodySlots.IsEmpty() && bHasBody;
	const auto& Source = D->bSeparate ? Separate : Mesh;
	const auto& Slots = D->bSeparate ? Deformer->BodyMaterialSlots : BodySlots;
	for (FName Slot : Slots)
	{
		if (!Source.Vertices.ContainsByPredicate([Slot](const auto& V) { return V.bEnabled && V.MaterialSlot == Slot; }))
		{
			Failure = TEXT("Unknown body slot: ") + Slot.ToString();
			return false;
		}
	}
	if (D->bSeparate || !Slots.IsEmpty())
	{
		D->Body.Vertices.SetNum(Source.Vertices.Num());
		for (int32 V = 0; V < Source.Vertices.Num(); ++V)
		{
			D->Body.Vertices[V].Position = Source.Vertices[V].Position;
			if (D->bSeparate) D->BodyPositions.Add(Source.Vertices[V].Position);
			else D->IsBody[V] = Slots.Contains(Source.Vertices[V].MaterialSlot);
		}
		for (const auto& T : Source.Triangles)
		{
			const auto& A = Source.Vertices[T.X];
			const auto& B = Source.Vertices[T.Y];
			const auto& C = Source.Vertices[T.Z];
			if (!Slots.IsEmpty() && !Slots.Contains(A.MaterialSlot)) continue;
			const FVector3f Normal = (B.Position - A.Position) ^ (C.Position - A.Position);
			if (Normal.SizeSquared() <= SMALL_NUMBER) continue;
			FVector3f Hint = A.Normal + B.Normal + C.Normal;
			if (D->bSeparate) Hint = FVector3f(Cache->BodyToCloth.TransformVectorNoScale(FVector(Hint)));
			D->Signs.Add(FMath::Sign(Normal | Hint));
			D->Body.Triangles.Add(T);
		}
	}
	BodyFaces = D->Body.Triangles.Num();
	if (!BodyFaces && (!Slots.IsEmpty() || D->bSeparate))
	{
		Failure = TEXT("The selected body surface has no usable faces.");
		return false;
	}
	D->Tree = MakeUnique<ChiffonCook::FBodyTree>(D->Body);
	D->Previous = D->Baseline = D->Rest;
	D->Evaluate(D->Rest, D->Rest, -1, D->Reference);
	ReferenceRows = D->Reference.Rows;
	Inspection = MoveTemp(D);
	return true;
}

bool UChiffonInspectionSession::SubmitFrames(const TArray<FVector>& Winds, int32 Mask, bool bGravity, bool bReset,
	bool bUnitWind, bool bSaveCalm, bool bRestoreCalm)
{
	if (!Inspection || Inspection->bPending || !Failure.IsEmpty() || Winds.IsEmpty() || Winds.Num() > 360 ||
		Mask < 0 || Mask > 31 || Winds.ContainsByPredicate([](const FVector& W) { return W.ContainsNaN() || W.Size() > 100; }) ||
		((bSaveCalm || bRestoreCalm) && (!bGravity || Mask != EnabledMask)) ||
		(bSaveCalm && (!bReset || Winds.Num() > 120 || Winds.ContainsByPredicate([](const FVector& W) { return !W.IsZero(); }))) ||
		(bRestoreCalm && (bReset || CalmRows.IsEmpty())))
	{
		Failure = TEXT("Invalid inspection case or previous case pending.");
		return false;
	}
	auto& D = *Inspection;
	if (bReset) D.Previous = D.Rest;
	if (bRestoreCalm) D.Previous = D.Baseline;
	if (bSaveCalm)
	{
		CalmRows.Reset();
		D.CalmFrames.SetNum(Winds.Num());
	}
	D.Winds = Winds;
	D.Submitted = 0;
	D.Mask = Mask;
	D.bGravity = bGravity;
	D.bReset = bReset;
	D.bUnitWind = bUnitWind;
	D.bSaveCalm = bSaveCalm;
	D.bRestoreCalm = bRestoreCalm;
	D.bPending = true;
	D.SubmitNext();
	return true;
}

FString UChiffonInspectionSession::CollectFrames()
{
	if (!Inspection || !Inspection->bPending) return {};
	auto& D = *Inspection;
	if (D.bReading && D.Solver.Poll(D.Next, Failure)) D.bReading = false;
	if (!Failure.IsEmpty()) return {};

	// Publish in order. While N is being measured, N+1 may already have completed its GPU copy.
	if (D.Evaluation.IsValid())
	{
		if (!D.Evaluation.IsCompleted()) return {};
		D.Evaluation = {};
		D.Samples = MoveTemp(D.Working);
		D.bPending = D.bReading || !D.Next.IsEmpty();
		if (!D.bPending && D.bSaveCalm)
		{
			CalmRows = D.RebaseCalm();
			D.Baseline = D.Previous;
		}
		FString Rows;
		for (const auto& S : D.Samples) Rows += S.Rows;
		return Rows;
	}
	if (D.Next.IsEmpty()) return {};
	for (const auto& Frame : D.Next)
	{
		if (Frame.Positions.ContainsByPredicate([](const FVector3f& P) { return P.ContainsNaN(); }))
		{
			Failure = TEXT("Non-finite render vertex detected.");
			return {};
		}
	}
	const int32 Start = D.Submitted - D.Next.Num();
	D.Evaluation = UE::Tasks::Launch(TEXT("Chiffon.Inspection.Evaluate"),
		[Data = Inspection, Batch = MoveTemp(D.Next), Start]() mutable
	{
		Data->Working.SetNum(Batch.Num());
		ParallelFor(Batch.Num(), [&](int32 I)
		{
			Data->Evaluate(Batch[I].Positions, I ? Batch[I - 1].Positions : Data->Previous,
				Batch[I].GpuMs, Data->Working[I], Data->bSaveCalm ? &Data->CalmFrames[Start + I] : nullptr);
		});
		Data->Previous = MoveTemp(Batch.Last().Positions);
	});
	if (D.Submitted < D.Winds.Num()) D.SubmitNext();
	return {};
}

bool UChiffonInspectionSession::DrainInspection()
{
	if (!Inspection || !Inspection->bPending) return true;
	auto& D = *Inspection;
	if (D.bReading && D.Solver.Poll(D.Next, Failure)) D.bReading = false;
	if (D.bReading || !D.Evaluation.IsCompleted()) return false;
	Inspection.Reset();
	return true;
}

void UChiffonInspectionSession::MarkBaseline()
{
	if (Inspection && !Inspection->bPending)
	{
		CalmRows.Reset();
		Inspection->Baseline = Inspection->Previous;
	}
}

FString UChiffonInspectionSession::CapturePoints(int32 LocalFrame, int32 Group)
{
	if (!Inspection || (LocalFrame != -1 && !Inspection->Samples.IsValidIndex(LocalFrame))) return {};
	const auto& D = *Inspection;
	const auto& Frame = LocalFrame == -1 ? D.Reference : D.Samples[LocalFrame];
	TArray<ChiffonInspection::FPoint> Points;
	for (int32 V : D.Active) if (D.Groups[V] == Group) Points.Add(Frame.Points[V]);
	if (Points.IsEmpty()) return {};
	return FBase64::Encode(reinterpret_cast<const uint8*>(Points.GetData()), Points.Num() * sizeof(Points[0]));
}
