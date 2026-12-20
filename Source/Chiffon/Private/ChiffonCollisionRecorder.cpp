#include "ChiffonSolverRecorder.h"
#include "ChiffonQueue.h"
#include "HAL/IConsoleManager.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"

namespace
{
TAutoConsoleVariable<int32> CVarClothContacts(TEXT("chiffon.ClothContacts"), 1, TEXT("Debug: 1 cloth against cloth (self collision, other swings) uses the XPBD contact solver: keeps its side, catches pass-through and shares the push; 2 also looks one more thickness around each triangle (slower); 0 the simple contact used for skinned surfaces"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarClothEdgeContacts(TEXT("chiffon.ClothEdgeContacts"), 1, TEXT("Debug: 1 swings with Edge Contacts also test their edges against cloth edges (once per substep, needs chiffon.ClothContacts), 0 never"), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarCandidateCache(TEXT("chiffon.CandidateCache"), 1, TEXT("0 off, 1 cache simple triangle contacts (default), 2 also cache the split skin hash alongside XPBD cloth. Motion, cell changes and overflow use full search."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<float> CVarCandidateMargin(TEXT("chiffon.CandidateMargin"), 1.0f, TEXT("Conservative candidate margin in cm (0.001-10); query and target each get half. Smaller values rebuild/fall back sooner."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarCandidateCapacity(TEXT("chiffon.CandidateCapacity"), 64, TEXT("Cached face IDs per particle (1-256). Overflow uses the full search, never truncates contacts."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarCompactCollision(TEXT("chiffon.CompactCollision"), -1, TEXT("-1 compact collision work lists when the colliding faces and receiving particles are at most chiffon.CompactCollisionRatio of all of them; 0 full dispatches with a combined reference hash; 1 always compact. Mixed XPBD contacts use separate indexed hashes in modes -1 and 1."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<float> CVarCompactCollisionRatio(TEXT("chiffon.CompactCollisionRatio"), 0.25f, TEXT("With chiffon.CompactCollision -1: the largest share of faces plus particles that take part in mesh collision for which the compact lists are used. Provisional; a 10,000-particle test at 0.46 gained nothing."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarEdgeCandidateCapacity(TEXT("chiffon.EdgeCandidateCapacity"), 64, TEXT("Parallel edge candidates per edge (1-64). Overflow uses the complete serial search. 0 always uses the serial search (reference)."), ECVF_RenderThreadSafe);
TAutoConsoleVariable<int32> CVarEdgeCandidatePool(TEXT("chiffon.EdgeCandidatePool"), -1, TEXT("-1 use the deformer's Large Edge Candidate Lists, 0 off, 1 on: edges with more candidates than chiffon.EdgeCandidateCapacity borrow a shared list of up to 256 before falling back to the serial search"), ECVF_RenderThreadSafe);
}

int32 FChiffonSolverRecorder::ClothContactMode()
{
	return CVarClothContacts.GetValueOnRenderThread();
}

// Which kinds of mesh collision run this frame. Cloth contacts always use the bounded XPBD contact solver
// ("stable" contacts); the candidate cache and the simple contact serve the other surfaces.
void FChiffonSolverRecorder::ChooseCollision()
{
	MeshSweeps = FMath::Clamp(Frame.MeshPushOutIterations, 0, 32);
	Common.CapsuleSweeps = Frame.CapsulePushOutIterations < 0 ? MAX_uint32 : uint32(FMath::Min(Frame.CapsulePushOutIterations, 32));
	bTriangles = bEnabled && MeshSweeps > 0 && bCollisionEnabled && Frame.bTriangleCollision && !Data->Faces.IsEmpty();
	BodyVertexCount = bTriangles && Frame.UsesBodyMesh() ? uint32(Data->BodyRest.Num()) : 0u;
	SurfaceVertexCount = Data->RenderToParticle.Num() + BodyVertexCount;
	if (!bTriangles) State.FrameSkin.SafeRelease();
	if (!bRunSolver) return;
	bClothContacts = bTriangles && bMovingSurfaces && CVarClothContacts.GetValueOnRenderThread() != 0;
	bStableContacts = bClothContacts;
	bClothEdges = bClothContacts && CVarClothEdgeContacts.GetValueOnRenderThread() != 0 && Frame.HasEdgeContacts();
	bool bContinuousEdges = false;
	for (int32 Group = 0; Group < Frame.Groups.Num(); ++Group)
	{
		bContinuousEdges |= Frame.Groups[Group].EdgeContacts != 0 &&
			(Frame.Groups[Group].ContinuousContacts != 0);
	}
	bEdgeManifold=bStableContacts && bClothEdges && bContinuousEdges;
	Common.NumQueryEdges = ConstraintCount;
	Common.StableContacts = bStableContacts;
	const int32 CompactMode = CVarCompactCollision.GetValueOnRenderThread();
	if (bTriangles && (CompactMode != 0 || bStableContacts))
	{
		// The lists are rebuilt only when the collision rules change, so measuring them each frame is cheap.
		UpdateChiffonCollisionWork(*Data, Frame, State.CollisionWork);
		const FChiffonCollisionWork& Work = State.CollisionWork;
		const double Active = double(Work.HashFaces.Y) + Work.Particles.Y;
		const double Total = FMath::Max(1.0, double(Data->Faces.Num()) + ParticleCount);
		bCompactCollision = CompactMode > 0 || (CompactMode < 0 && Active <= Total * FMath::Clamp(CVarCompactCollisionRatio.GetValueOnRenderThread(), 0.f, 1.f));
		bSplitHash = CompactMode != 0 && bStableContacts && Work.SkinnedFaces.Y > 0 && Work.MovingFaces.Y > 0;
		// ContactBuild uses a whole workgroup per receiver, independent of hash density.
		// Keep the existing full-dispatch reference for CompactCollision=0.
		if (bStableContacts)
			ClothQueries = CompactMode == 0 ? FIntPoint(0, ParticleCount) : Work.ClothParticles;
	}
	// Stable cloth moves every substep. Cache only the separate skin query, never XPBD candidates.
	// Mixed caching is opt-in: on dense skins list writes and divergent queries can outweigh saved reads.
	const int32 CacheMode = CVarCandidateCache.GetValueOnRenderThread();
	bCandidateCache = bTriangles && NumIterations > 1 && (bStableContacts ? bSplitHash && CacheMode >= 2 : CacheMode != 0);
	if (bCandidateCache)
	{
		Common.CandidateCapacity = FMath::Clamp(CVarCandidateCapacity.GetValueOnRenderThread(), 1, 256);
		Common.CandidateMargin = FMath::Clamp(CVarCandidateMargin.GetValueOnRenderThread(), 0.001f, 10.0f);
		Common.CandidateFaces = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(
			FRDGBufferDesc::CreateStructuredDesc(sizeof(uint32), ParticleCount * Common.CandidateCapacity), TEXT("Chiffon.CandidateFaces")));
		Common.CandidateQueries = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(
			FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), ParticleCount), TEXT("Chiffon.CandidateQueries")));
		// First sweep of a new hash overwrites every active receiver's query.
	}
	FRDGBufferSRVRef CollisionWorkSRV = nullptr;
	if (bCompactCollision || bSplitHash || (ClothQueries.Y > 0 && uint32(ClothQueries.Y) < ParticleCount))
	{
		if (!State.CollisionWork.Buffer)
		{
			const auto& Indices = State.CollisionWork.Indices;
			const uint32 Empty = 0;
			State.CollisionWork.Buffer = GraphBuilder.ConvertToExternalBuffer(CreateStructuredBuffer(GraphBuilder,
				TEXT("Chiffon.CollisionWork"), sizeof(uint32), FMath::Max(1, Indices.Num()),
				Indices.IsEmpty() ? &Empty : Indices.GetData(), FMath::Max(1, Indices.Num()) * sizeof(uint32)));
		}
		CollisionWorkSRV = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.CollisionWork.Buffer));
	}
	// Full dispatches use the identity mapping and never read this fallback.
	Common.CollisionWork = CollisionWorkSRV ? CollisionWorkSRV : GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->Mapping));
	bGroupBounds = bStableContacts && Frame.Groups.Num() > 1 && !(bClothEdges && !bEdgeManifold);
	Common.UseGroupBounds = bGroupBounds;
}

// The triangle hash, the skinned surfaces and the contact buffers.
void FChiffonSolverRecorder::BindCollision(FRDGBufferRef BoneRows, bool bReset)
{
	Common.BodySkinned = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16,FMath::Max(1u,BodyVertexCount)), TEXT("Chiffon.BodySkinned")));
	if (BodyVertexCount)
	{
		Common.BodyRest = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->BodyRest));
		Common.BodyRanges = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->BodyRanges));
		Common.BodyWeights = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->BodyWeights));
		// Prefer the cloth's render bone matrices when skinning an external body.
		Common.BoneRows = BoneRows ? GraphBuilder.CreateSRV(BoneRows) : UploadFrame(Frame.BoneRows, TEXT("Chiffon.BoneRows"));
	}
	const bool bFreshSkin = bReset || bTeleport || !State.FrameSkin.IsValid() || State.FrameSkin->Desc.NumElements != SurfaceVertexCount;
	if (bFreshSkin)
	{
		State.FrameSkin = GraphBuilder.ConvertToExternalBuffer(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector4f), FMath::Max(1u, SurfaceVertexCount)), TEXT("Chiffon.FrameSkin")));
	}
	Common.FrameSkin = GraphBuilder.CreateUAV(GraphBuilder.RegisterExternalBuffer(State.FrameSkin));
	bInitFrameSkin = bFreshSkin;
	if (!bRunSolver) return;
	FRDGBufferRef GroupBoundsBuffer = GraphBuilder.CreateBuffer(
		FRDGBufferDesc::CreateStructuredDesc(sizeof(uint32), FMath::Max(1, Frame.Groups.Num()) * 6), TEXT("Chiffon.GroupBounds"));
	Common.GroupBoundsOut = GraphBuilder.CreateUAV(GroupBoundsBuffer);
	Common.GroupBoundsIn = GraphBuilder.CreateSRV(GroupBoundsBuffer);
	if (!bGroupBounds) ChiffonQueue::Clear(GraphBuilder, Common.GroupBoundsOut, 0u, PassFlags);
	Common.RestPositions = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->RestPositions));
	Common.GroupCount = Frame.Groups.Num();
	Common.MaxThickness = FMath::Max(0.001f, Frame.MaxThickness());
	const uint32 Count = Data->Faces.Num();
	// Edge queries decode a 2x2x2 node layout; the finer grid is only for vertex-face contacts.
	// Bound the extra node storage for the 4x4x4 grid to 20 MiB.
	const uint32 FineShift = Count <= 32768u ? 6u : 5u;
	Common.HashSlotShift = bStableContacts && !bClothEdges ? FineShift : 3u;
	const auto& Work = State.CollisionWork;
	auto AllocateHash = [&](FTriangleHash& Hash, FIntPoint Faces, uint32 ActiveFaces)
	{
		Hash.Faces = Faces;
		Hash.Capacity = Common.HashSlotShift == 3 ? Count : FMath::Max(1u, ActiveFaces);
		Hash.Mask = FMath::RoundUpToPowerOfTwo(FMath::Max(1u, ActiveFaces) * (bStableContacts ? 8 : 2) << (Common.HashSlotShift - 3)) - 1;
		Hash.Heads = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4, Hash.Mask + 3), TEXT("Chiffon.HashHeads")));
		// The edge layout indexes by original face ID. Its disjoint ranges can share node storage.
		// The fine grid assigns slots atomically, so each hash needs its own compact node pool.
		if (Common.HashSlotShift == 3 && SurfaceHash.Links)
		{
			Hash.Links = SurfaceHash.Links;
			Hash.Cells = SurfaceHash.Cells;
			return;
		}
		const uint32 Nodes = Hash.Capacity << Common.HashSlotShift;
		Hash.Links = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4, Nodes), TEXT("Chiffon.HashLinks")));
		Hash.Cells = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16, Nodes), TEXT("Chiffon.HashCells")));
	};
	if (bSplitHash)
	{
		AllocateHash(SurfaceHash, Work.MovingFaces, Work.MovingFaces.Y);
		AllocateHash(SkinHash, Work.SkinnedFaces, Work.SkinnedFaces.Y);
	}
	else
	{
		AllocateHash(SurfaceHash, bCompactCollision ? Work.HashFaces : FIntPoint(0, Count),
			Common.HashSlotShift == 3 ? Count : uint32(Work.HashFaces.Y));
	}
	BindHash(SurfaceHash);
	// Hash at the maximum thickness of receivers of this source. Edge pairs
	// take the maximum of both sides, so keep the full margin for cloth edges.
	TArray<float, TInlineAllocator<16>> Padding;
	const float ExtraReach = bClothContacts && ClothContactMode() >= 2 ? Common.MaxThickness : 0.f;
	for (int32 Source = 0; Source < Frame.Groups.Num() + 2; ++Source)
	{
		const bool bEdgeSource = bClothEdges && Source > 0 && Source <= Frame.Groups.Num();
		Padding.Add((bEdgeSource ? Common.MaxThickness : Frame.SourceThickness(Source)) + ExtraReach);
	}
	Common.HashPadding = GraphBuilder.CreateSRV(ChiffonQueue::Upload(GraphBuilder, TEXT("Chiffon.HashPadding"),
		sizeof(float), Padding.Num(), Padding.GetData(), Padding.Num() * sizeof(float)));
	Common.ParticleFaces = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->ParticleFaces));
	Common.CollisionRules = GraphBuilder.CreateSRV(ChiffonQueue::Upload(GraphBuilder, TEXT("Chiffon.CollisionRules"), sizeof(uint32), Frame.CollisionRules.Num(), Frame.CollisionRules.GetData(), Frame.CollisionRules.Num() * sizeof(uint32)));
	Common.Faces = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->Faces));
	Common.FaceEdges = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->FaceEdges));
	Common.EdgeQueryFlags = GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->EdgeQueryFlags));
	if (bStableContacts)
	{
		if (bEdgeManifold)
		{
			Common.EdgeLeafCount=State.Static->EdgeLeafCount; Common.EdgeLeafBase=State.Static->EdgeLeafBase;
			Common.EdgeLeaves=GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(State.Static->EdgeLeaves));
			Common.EdgeBoundsLow=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16,Common.EdgeLeafBase*2),TEXT("Chiffon.EdgeBoundsLow")));
			Common.EdgeBoundsHigh=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16,Common.EdgeLeafBase*2),TEXT("Chiffon.EdgeBoundsHigh")));
			Common.EdgeCandidateCapacity=FMath::Clamp(CVarEdgeCandidateCapacity.GetValueOnRenderThread(),0,64);
			// Few edges overflow; they share one pool instead of every edge reserving the long list.
			const int32 PoolRequest=CVarEdgeCandidatePool.GetValueOnRenderThread();
			const bool bPool=Common.EdgeCandidateCapacity>0 && (PoolRequest<0 ? Frame.bLargeEdgeCandidateLists : PoolRequest!=0);
			Common.EdgePoolEdges=bPool ? FMath::Clamp(ConstraintCount/16,64u,4096u) : 0;
			Common.EdgeCandidatePool=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(8,FMath::Max(1u,Common.EdgePoolEdges*(MaxEdgeCandidates-Common.EdgeCandidateCapacity))),TEXT("Chiffon.EdgeCandidatePool")));
			Common.EdgePoolIndex=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4,FMath::Max(1u,Common.NumQueryEdges)),TEXT("Chiffon.EdgePoolIndex")));
			Common.EdgePoolCounter=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4,1),TEXT("Chiffon.EdgePoolCounter")));
			Common.EdgeCandidates=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(8,FMath::Max(1u,Common.NumQueryEdges*Common.EdgeCandidateCapacity)),TEXT("Chiffon.EdgeCandidates")));
			Common.EdgeCandidateCounts=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4,FMath::Max(1u,Common.NumQueryEdges)),TEXT("Chiffon.EdgeCandidateCounts")));
			const uint32 EdgeSlots=FMath::Max(1u,Common.NumQueryEdges * 4);
			Common.EdgeContactParticles=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16,EdgeSlots),TEXT("Chiffon.EdgeContactParticles")));
			Common.EdgeContactWeights=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16,EdgeSlots),TEXT("Chiffon.EdgeContactWeights")));
			Common.EdgeContactPlanes=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16,EdgeSlots),TEXT("Chiffon.EdgeContactPlanes")));
			Common.EdgeContactLambdas=GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4,EdgeSlots),TEXT("Chiffon.EdgeContactLambdas")));
		}
		// Slots belong to queries. Degrees, sweep times and reaction deltas still belong
		// to all particles, including targets that never initiate a query.
		const uint32 Slots = FMath::Max(1u, uint32(ClothQueries.Y) * 12u);
		Common.ContactTimes = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4, ParticleCount), TEXT("Chiffon.ContactTimes")));
		Common.ContactFaces = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4, Slots), TEXT("Chiffon.ContactFaces")));
		Common.ContactNormals = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16, Slots), TEXT("Chiffon.ContactNormals")));
		Common.ContactBarycentrics = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16, Slots), TEXT("Chiffon.ContactBarycentrics")));
		Common.ContactLambdas = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4, Slots), TEXT("Chiffon.ContactLambdas")));
		Common.ContactDegrees = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(4, ParticleCount), TEXT("Chiffon.ContactDegrees")));
		Common.ContactDeltas = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16, ParticleCount), TEXT("Chiffon.ContactDeltas")));
	}

	Common.FacePositions = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16, Count * 3), TEXT("Chiffon.FacePositions")));
	Common.FacePrevious = GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(16, Count * 3), TEXT("Chiffon.FacePrevious")));
}

void FChiffonSolverRecorder::BindHash(const FTriangleHash& Hash)
{
	Common.HashMask = Hash.Mask;
	Common.HashSlotCapacity = Hash.Capacity;
	Common.Heads = Hash.Heads;
	Common.Links = Hash.Links;
	Common.HashCells = Hash.Cells;
}

void FChiffonSolverRecorder::BuildHash(const FTriangleHash& Hash)
{
	BindHash(Hash);
	ChiffonQueue::Clear(GraphBuilder, Hash.Heads, MAX_uint32, PassFlags);
	Pass(ChiffonPass::Hash, Hash.Faces.Y, Hash.Faces.X);
}

// Cloth contacts of a substep: hash the surfaces, then find each particle's (and edge's) contacts.
void FChiffonSolverRecorder::BuildClothContacts()
{
	if (bGroupBounds)
	{
		ChiffonQueue::Clear(GraphBuilder, Common.GroupBoundsOut, 0u, PassFlags);
		Pass(ChiffonPass::GroupBounds, ParticleCount);
	}
	// SimPosition interpolates skinned vertices to TickEndFrac, fixed across the tick's substeps.
	if (bSplitHash && Common.Substep == 0) BuildHash(SkinHash);
	BuildHash(SurfaceHash);
	ChiffonQueue::Clear(GraphBuilder, Common.ContactTimes, 0x3f800000u, PassFlags);
	ChiffonQueue::Clear(GraphBuilder, Common.ContactDegrees, 0u, PassFlags);
	Pass(ChiffonPass::ContactBuild, ClothQueries.Y, ClothQueries.X);
	if (bEdgeManifold)
	{
		if (Common.EdgeCandidateCapacity>0)
		{
			Pass(ChiffonPass::EdgeBounds, Common.EdgeLeafBase);
			for (uint32 Level = Common.EdgeLeafBase / 2; Level > 0; Level /= 2)
				Pass(ChiffonPass::EdgeBoundsRefit, Level, Level);
			ChiffonQueue::Clear(GraphBuilder,Common.EdgePoolCounter,0u, PassFlags);
			Pass(ChiffonPass::EdgeCandidates, Common.NumQueryEdges);
			Pass(ChiffonPass::EdgeNarrowPhase, Common.NumQueryEdges * ThreadGroupSize);
		}
		Pass(ChiffonPass::EdgeContactBuild, Common.NumQueryEdges); // Complete serial path for overflowing candidate lists.
	}
	Pass(ChiffonPass::ContactClamp, ParticleCount);
}

void FChiffonSolverRecorder::SolveClothContacts()
{
	ChiffonQueue::Clear(GraphBuilder, Common.ContactDeltas, 0u, PassFlags);
	Pass(ChiffonPass::ContactSolve, ClothQueries.Y * 12, ClothQueries.X);
	if (bEdgeManifold) Pass(ChiffonPass::EdgeContactSolve, Common.NumQueryEdges * 4);
	Pass(ChiffonPass::ContactApply, ParticleCount);
}

// Contacts inside the iteration loop: the next constraint solve spreads each push to the
// neighbors instead of leaving single vertices pulled away from their edges.
void FChiffonSolverRecorder::RunMeshContacts(int32 Iteration)
{
	for (int32 ContactSweep = 0; bTriangles && ContactSweep < MeshSweeps; ++ContactSweep)
	{
		if (bStableContacts)
		{
			if (Iteration == 0 && ContactSweep == 0) BuildClothContacts();
			SolveClothContacts();
		}
		if ((!bStableContacts || bSkinnedContacts) && !bFuseContacts)
		{
			if (bSplitHash) BindHash(SkinHash);
			Pass(bSplitHash ? ChiffonPass::SkinContact : ChiffonPass::TriangleContact, ParticleCount);
			if (bSplitHash) BindHash(SurfaceHash);
		}
		// Edges against edges once per substep, by distance colors: each dispatch moves both ends of its edges.
		if (bClothEdges && !bEdgeManifold && Iteration + 1 == NumIterations)
		{
			Pass(ChiffonPass::RefreshFaces, Data->Faces.Num());
			Pass(ChiffonPass::EdgeJacobi, ConstraintCount); Pass(ChiffonPass::Gather, ParticleCount); Pass(ChiffonPass::PinAndCapsule, ParticleCount);
		}
	}
}
