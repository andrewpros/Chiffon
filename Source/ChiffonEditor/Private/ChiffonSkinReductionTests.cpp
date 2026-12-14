#include "ChiffonSkinReduction.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "ChiffonDeformer.h"
#include "ChiffonCookCache.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonSkinReductionTest, "Chiffon.Cook.SkinReduction",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FChiffonSkinReductionTest::RunTest(const FString& Parameters)
{
	UChiffonDeformer* Asset = NewObject<UChiffonDeformer>();
	TestFalse(TEXT("Old assets opt out"), Asset->bSkinReduction);
	TestEqual(TEXT("Default target"), Asset->SkinReductionPercent, 70.f);
	FChiffonCookedData Base;
	constexpr int32 Side = 16;
	for (int32 Y = 0; Y < Side; ++Y)
	{
		for (int32 X = 0; X < Side; ++X)
		{
			const int32 V = Base.CpuSkin.Positions.Add(FVector3f(X, Y, .005f * X * X));
			Base.CpuSkin.Ranges.Emplace(V, 1);
			Base.CpuSkin.Influences.Add(65535);
			Base.BodyPositions.Add(Base.CpuSkin.Positions[V]);
			Base.BodyWeightRanges.Emplace(2 * V, 2);
			Base.BodyBones.Add(V);
			Base.BodyBones.Add(0);
			Base.BodyWeights.Add(.75f);
			Base.BodyWeights.Add(.25f);
			if (X && Y)
			{
				Base.RenderTriangles.Emplace(V - Side - 1, V - Side, V - 1);
				Base.RenderTriangles.Emplace(V - Side, V, V - 1);
			}
		}
	}
	Base.BodyTriangles = Base.RenderTriangles;
	Base.RenderToParticle.Init(INDEX_NONE, Side * Side);
	Base.RenderUV.Init(FVector2f::ZeroVector, Side * Side);
	Base.Followers.AddDefaulted_GetRef().Vertices.X = 0;
	for (int32 I = 0; I < 3; ++I)
	{
		const int32 V = Side + 2 + (I == 2 ? Side : I);
		Base.RenderToParticle[V] = I;
		auto& P = Base.Particles.AddDefaulted_GetRef();
		P.RenderVertex = V;
		P.Position = Base.CpuSkin.Positions[V];
		P.Group = 0;
	}
	Base.Triangles.Emplace(0, 1, 2);
	FString Error;
	FChiffonCookedData Full = Base;
	if (!TestTrue(TEXT("Unreduced cook"), BuildChiffonSkinReduction(*Asset, Full, Error) && Full.BuildTopology(1, Full.Topology))) return false;
	TestTrue(TEXT("Off preserves source faces"), Full.SkinTriangles.IsEmpty() && Full.BodyTriangles == Base.BodyTriangles);
	Asset->bSkinReduction = true;
	Asset->SkinReductionPercent = 0;
	FChiffonCookedData Zero = Base;
	TestTrue(TEXT("Zero preserves topology"), BuildChiffonSkinReduction(*Asset, Zero, Error) && Zero.BuildTopology(1, Zero.Topology)
		&& Zero.Topology.Faces == Full.Topology.Faces && Zero.BodyPositions == Base.BodyPositions);

	Asset->SkinReductionPercent = 70;
	for (auto Method : { EChiffonReductionMethod::Collapse, EChiffonReductionMethod::Remesh })
	{
		Asset->SkinReductionMethod = Method;
		FChiffonCookedData D = Base;
		if (!TestTrue(TEXT("Reduced surfaces cook"), BuildChiffonSkinReduction(*Asset, D, Error) && D.BuildTopology(1, D.Topology))) return false;
		TestTrue(TEXT("Render and cloth intact"), D.RenderTriangles == Base.RenderTriangles && D.Triangles == Base.Triangles &&
			D.Topology.Corners == Full.Topology.Corners && D.Topology.CornerRanges == Full.Topology.CornerRanges);
		TestTrue(TEXT("Both surfaces reduced"), D.SkinTriangles.Num() > 0 && D.SkinTriangles.Num() < Full.OriginalSkinTriangleCount &&
			D.BodyTriangles.Num() > 0 && D.BodyTriangles.Num() < Base.BodyTriangles.Num() && D.BodyPositions.Num() < Base.BodyPositions.Num());
		int32 Counts[3] = {};
		for (const auto& F : D.Topology.Faces)
		{
			if (F.W > 2) return false;
			++Counts[F.W];
			for (int32 K = 0; K < 3; ++K)
			{
				if (F.W == 0 && (F[K] == 0 || D.RenderToParticle[F[K]] != INDEX_NONE)) return false;
				if (F.W == 2 && !D.BodyPositions.IsValidIndex(int32(F[K]) - Side * Side)) return false;
			}
		}
		TestEqual(TEXT("Same mesh faces"), Counts[0], D.SkinTriangles.Num());
		TestEqual(TEXT("Cloth face"), Counts[1], 1);
		TestEqual(TEXT("Body faces"), Counts[2], D.BodyTriangles.Num());
		for (int32 I = 0; I < D.BodyPositions.Num(); ++I)
		{
			const auto Range = D.BodyWeightRanges[I];
			if (Range != FIntPoint(I * 2, 2) || D.BodyWeights[Range.X] != .75f || D.BodyWeights[Range.X + 1] != .25f ||
				Base.BodyPositions[D.BodyBones[Range.X]] != D.BodyPositions[I]) return false;
		}
		TestTrue(TEXT("Packed topology recognized"), D.HasRuntimeTopology(1));
		D.SkinTriangles.Pop();
		TestFalse(TEXT("Skin indices invalidate the packed topology"), D.HasRuntimeTopology(1));
	}
	return true;
}
#endif
