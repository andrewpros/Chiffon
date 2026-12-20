#include "ChiffonSimulation.h"

bool UpdateChiffonCollisionWork(const FChiffonSimulationData& Data, const FChiffonFrame& Frame, FChiffonCollisionWork& Work)
{
	const int32 Groups = Frame.Groups.Num();
	check(Frame.CollisionRules.Num() == Groups * (Groups + 2));
	// Only changes that affect membership invalidate the cache. Animating stiffness,
	// thickness, the pose or substeps does not rebuild/upload the lists every frame.
	TArray<uint32, TInlineAllocator<16>> GroupModes;
	for (int32 G = 0; G < Groups; ++G)
	{
		const bool bMoves = Frame.Groups[G].Constraints.Z > 0 &&
			(Frame.SkinStrength(G, 0.f) < 1 || Frame.MinimumTipStrength(G) < 1);
		const uint32 EdgeMode = Frame.Groups[G].EdgeContacts;
		GroupModes.Add((EdgeMode << 1) | uint32(bMoves));
	}
	if (Work.bValid && Work.Rules == Frame.CollisionRules && Work.GroupModes == GroupModes) return false;
	Work.bValid = true;
	Work.Rules = Frame.CollisionRules;
	Work.GroupModes = GroupModes;
	Work.Buffer.SafeRelease();
	Work.Indices.Reset();
	++Work.Rebuilds;

	TArray<uint32> Needed;
	Needed.Init(0, Groups + 2);
	TArray<uint32> Receivers;
	Receivers.Init(0, Groups);
	for (int32 G = 0; G < Groups; ++G)
	{
		for (int32 S = 0; S < Groups + 2; ++S)
		{
			if (Frame.CollisionRules[G * (Groups + 2) + S])
			{
				Needed[S] = 1;
				Receivers[G] |= (S > 0 && S <= Groups) ? FChiffonFrame::ClothTarget : FChiffonFrame::SkinnedTarget;
			}
		}
	}
	Work.SkinnedFaces.X = Work.Indices.Num();
	for (int32 F = 0; F < Data.Faces.Num(); ++F)
	{
		const uint32 G = Data.Faces[F].W;
		if ((G == 0 || G == uint32(Groups + 1)) && Needed[G]) Work.Indices.Add(F);
	}
	Work.SkinnedFaces.Y = Work.Indices.Num() - Work.SkinnedFaces.X;
	Work.MovingFaces.X = Work.Indices.Num();
	for (int32 F = 0; F < Data.Faces.Num(); ++F)
	{
		const uint32 G = Data.Faces[F].W;
		// Pinned cloth faces are still surfaces for other particles. Never exclude
		// them on the basis of inverse mass, or change face/edge ownership IDs.
		if (G > 0 && G <= uint32(Groups) && Needed[G]) Work.Indices.Add(F);
	}
	Work.MovingFaces.Y = Work.Indices.Num() - Work.MovingFaces.X;
	Work.HashFaces = FIntPoint(Work.SkinnedFaces.X, Work.SkinnedFaces.Y + Work.MovingFaces.Y);
	auto CanMove = [&](uint32 P)
	{
		return FMath::AsFloat(Data.Particles[P].Z) > 0 && (GroupModes[Data.Particles[P].Y] & 1u) != 0;
	};
	Work.Particles.X = Work.Indices.Num();
	for (int32 P = 0; P < Data.Particles.Num(); ++P)
		if (CanMove(P) && Receivers[Data.Particles[P].Y]) Work.Indices.Add(P);
	Work.Particles.Y = Work.Indices.Num() - Work.Particles.X;

	// Preserve particle order and the original skin query list. Only mixed
	// scenes with skin-only receivers need a second range of particle IDs.
	Work.ClothParticles = Work.Particles;
	if (Receivers.Contains(FChiffonFrame::SkinnedTarget))
	{
		Work.ClothParticles.X = Work.Indices.Num();
		for (int32 Index = Work.Particles.X; Index < Work.ClothParticles.X; ++Index)
		{
			const uint32 P = Work.Indices[Index];
			if (Receivers[Data.Particles[P].Y] & FChiffonFrame::ClothTarget) Work.Indices.Add(P);
		}
		Work.ClothParticles.Y = Work.Indices.Num() - Work.ClothParticles.X;
	}
	return true;
}
