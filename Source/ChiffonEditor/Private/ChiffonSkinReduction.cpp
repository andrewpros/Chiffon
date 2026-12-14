#include "ChiffonSkinReduction.h"
#include "ChiffonCookCache.h"
#include "ChiffonDeformer.h"
#include "ChiffonCooker.h"
#include "DynamicMesh/DynamicMesh3.h"
#include "MeshSimplification.h"
#include "Remesher.h"

namespace
{
using namespace UE::Geometry;

// A collapse can move the surviving vertex to the other endpoint. Track its source
// explicitly so bone weights and every morph still come from the same render vertex.
class FSkinSimplifier final : public FQEMSimplification
{
public:
	FSkinSimplifier(FDynamicMesh3& Surface, TArray<int32>& InSources)
		: FQEMSimplification(&Surface), Sources(InSources)
	{
		CollapseMode = ESimplificationCollapseModes::MinimalExistingVertexError;
		bPreventTinyTriangles = true;
		MeshBoundaryConstraint = EEdgeRefineFlags::FullyConstrained;
		GroupBoundaryConstraint = MaterialBoundaryConstraint = EEdgeRefineFlags::NoConstraint;
	}

	virtual void OnEdgeCollapse(int, int, int, const FDynamicMesh3::FEdgeCollapseInfo& Info) override
	{
		if (Info.CollapseT > .5) Sources[Info.KeptVertex] = Sources[Info.RemovedVertex];
	}

private:
	TArray<int32>& Sources;
};

// A UV split is not necessarily an opening. Sew only unambiguous edges whose
// endpoints have the same animation, including every stored morph delta.
bool BuildSkinWelds(const FChiffonCookedData& Data, bool bBody, const TArray<FIntVector>& Faces, TArray<int32>& Roots)
{
	const auto& Positions = bBody ? Data.BodyPositions : Data.CpuSkin.Positions;
	const auto& Ranges = bBody ? Data.BodyWeightRanges : Data.CpuSkin.Ranges;
	if (Ranges.Num() != Positions.Num()) return false;
	FChiffonCookMesh Input;
	Input.Vertices.SetNum(Positions.Num());
	for (int32 V = 0; V < Positions.Num(); ++V) Input.Vertices[V].Position = Positions[V];
	for (const FIntVector& T : Faces)
		if (!Positions.IsValidIndex(T.X) || !Positions.IsValidIndex(T.Y) || !Positions.IsValidIndex(T.Z)) return false;
	Input.Triangles = Faces;
	FString Error;
	if (!FChiffonCooker::BuildWeldMap(Input, 0.f, Roots, Error)) return false;

	TMap<int32, TArray<TPair<int32, FVector3f>>> Morphs;
	if (!bBody)
	{
		int32 Index = 0;
		for (const auto& Pair : Data.CpuSkin.Morphs)
		{
			const auto& M = Pair.Value;
			for (int32 J = 0; J < M.Vertices.Num(); ++J) Morphs.FindOrAdd(M.Vertices[J]).Emplace(Index, M.Deltas[J]);
			++Index;
		}
	}
	for (int32 V = 0; V < Roots.Num(); ++V)
	{
		const int32 R = Roots[V];
		if (V == R) continue;
		const auto* A = Morphs.Find(V);
		const auto* B = Morphs.Find(R);
		const FIntPoint L = Ranges[V], H = Ranges[R];
		bool bSame = L.Y == H.Y && ((!A && !B) || (A && B && *A == *B));
		for (int32 K = 0; bSame && K < L.Y; ++K)
		{
			const int32 I = L.X + K, J = H.X + K;
			bSame = bBody ? Data.BodyBones[I] == Data.BodyBones[J] && Data.BodyWeights[I] == Data.BodyWeights[J]
				: Data.CpuSkin.Influences[I] == Data.CpuSkin.Influences[J];
		}
		if (!bSame) Roots[V] = V;
	}
	return true;
}

bool ReduceSurface(const FChiffonCookedData& Data, bool bBody, TArray<FIntVector>& Faces, float Percent, bool bRemesh)
{
	const int32 Target = FMath::Max(4, FMath::RoundToInt(Faces.Num() * (1.f - Percent * .01f)));
	if (Target >= Faces.Num()) return true;

	const auto& Positions = bBody ? Data.BodyPositions : Data.CpuSkin.Positions;
	TArray<int32> Roots;
	if (!BuildSkinWelds(Data, bBody, Faces, Roots)) return false;
	FDynamicMesh3 Surface;
	TArray<int32> Local, Sources;
	Local.Init(INDEX_NONE, Positions.Num());
	FMeshConstraints Constraints;
	TArray<FIntVector> Preserved;
	for (const FIntVector& Face : Faces)
	{
		FIndex3i Tri;
		for (int32 K = 0; K < 3; ++K)
		{
			const int32 V = Roots[Face[K]];
			if (Local[V] == INDEX_NONE)
			{
				Local[V] = Surface.AppendVertex(FVector3d(Positions[V]));
				check(Local[V] == Sources.Num());
				Sources.Add(V);
			}
			Tri[K] = Local[V];
		}
		// Keep rejected (duplicate, degenerate or non-manifold) faces in the
		// collision surface and keep their shared vertices stationary.
		if (Tri.A == Tri.B || Tri.A == Tri.C || Tri.B == Tri.C ||
			FVector3f::CrossProduct(Positions[Face.Y] - Positions[Face.X], Positions[Face.Z] - Positions[Face.X]).SizeSquared() < 1.e-16f ||
			Surface.AppendTriangle(Tri) < 0)
		{
			Preserved.Add(Face);
			for (int32 K = 0; K < 3; ++K) Constraints.SetOrUpdateVertexConstraint(Tri[K], FVertexConstraint::FullyConstrained());
		}
	}
	if (Surface.TriangleCount() <= 4) return true;
	// Never bridge an opening left by a simulated group, UV split or material filter.
	for (int32 V : Surface.VertexIndicesItr())
		if (Surface.IsBoundaryVertex(V) || Surface.IsBowtieVertex(V))
			Constraints.SetOrUpdateVertexConstraint(V, FVertexConstraint::FullyConstrained());

	FSkinSimplifier Simplifier(Surface, Sources);
	Simplifier.SetExternalConstraints(MoveTemp(Constraints));
	Simplifier.SimplifyToTriangleCount(FMath::Max(4, Target - Preserved.Num()));
	if (Surface.TriangleCount() == 0 || Surface.TriangleCount() + Preserved.Num() >= Faces.Num()) return true;
	if (bRemesh)
	{
		// Retriangulate without inserting or moving samples. A new sample would
		// need its own binding to the animated, potentially morphed surface.
		FRemesher Remesher(&Surface);
		Remesher.bEnableCollapses = Remesher.bEnableSplits = Remesher.bEnableSmoothing = false;
		Remesher.bPreventNormalFlips = Remesher.bPreventTinyTriangles = true;
		Remesher.FlipMetric = FRemesher::EFlipMetric::MinEdgeLength;
		for (int32 Pass = 0; Pass < 3; ++Pass) Remesher.BasicRemeshPass();
	}
	for (int32 T : Surface.TriangleIndicesItr())
	{
		const FIndex3i Tri = Surface.GetTriangle(T);
		Preserved.Emplace(Sources[Tri.A], Sources[Tri.B], Sources[Tri.C]);
	}
	Faces = MoveTemp(Preserved);
	return true;
}

bool CompactBody(FChiffonCookedData& Data)
{
	TArray<int32> Remap, Bones;
	TArray<FIntPoint> Ranges;
	TArray<FVector3f> Positions;
	TArray<float> Weights;
	Remap.Init(INDEX_NONE, Data.BodyPositions.Num());
	for (FIntVector& Face : Data.BodyTriangles)
	{
		for (int32 K = 0; K < 3; ++K)
		{
			const int32 V = Face[K];
			if (!Remap.IsValidIndex(V) || !Data.BodyWeightRanges.IsValidIndex(V)) return false;
			if (Remap[V] == INDEX_NONE)
			{
				Remap[V] = Positions.Add(Data.BodyPositions[V]);
				const FIntPoint Range = Data.BodyWeightRanges[V];
				Ranges.Emplace(Bones.Num(), Range.Y);
				for (int32 J = 0; J < Range.Y; ++J)
				{
					if (!Data.BodyBones.IsValidIndex(Range.X + J) || !Data.BodyWeights.IsValidIndex(Range.X + J)) return false;
					Bones.Add(Data.BodyBones[Range.X + J]);
					Weights.Add(Data.BodyWeights[Range.X + J]);
				}
			}
			Face[K] = Remap[V];
		}
	}
	Data.BodyPositions = MoveTemp(Positions);
	Data.BodyWeightRanges = MoveTemp(Ranges);
	Data.BodyBones = MoveTemp(Bones);
	Data.BodyWeights = MoveTemp(Weights);
	return true;
}
}

bool BuildChiffonSkinReduction(const UChiffonDeformer& Deformer, FChiffonCookedData& Data, FString& Error)
{
	TArray<FIntVector> Skin;
	if (!Data.GatherSkinTriangles(Skin))
	{
		Error = TEXT("Invalid render triangle in skin collision input.");
		return false;
	}
	Data.OriginalSkinTriangleCount = Skin.Num();
	Data.OriginalBodyTriangleCount = Data.BodyTriangles.Num();
	Data.SkinTriangles.Reset();
	if (!Deformer.bSkinReduction) return true;
	const float Percent = FMath::Clamp(Deformer.SkinReductionPercent, 0.f, 100.f);
	const bool bRemesh = Deformer.SkinReductionMethod == EChiffonReductionMethod::Remesh;
	if (!FMath::IsFinite(Deformer.SkinReductionPercent) ||
		!ReduceSurface(Data, false, Skin, Percent, bRemesh) ||
		!ReduceSurface(Data, true, Data.BodyTriangles, Percent, bRemesh) ||
		(Data.BodyTriangles.Num() < Data.OriginalBodyTriangleCount && !CompactBody(Data)))
	{
		Error = TEXT("Invalid triangle, position or bone weight in skin reduction.");
		return false;
	}
	if (Skin.Num() < Data.OriginalSkinTriangleCount) Data.SkinTriangles = MoveTemp(Skin);
	return true;
}
