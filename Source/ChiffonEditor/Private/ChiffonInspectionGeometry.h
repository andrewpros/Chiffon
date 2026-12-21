#pragma once

#include "ChiffonBodyTree.h"
#include "ChiffonInspectionSolver.h"

namespace ChiffonInspection
{
inline float SignedGap(const FVector3f& P, const FChiffonInspectionShape& S)
{
	const FVector3f Axis = S.B - S.A;
	const float T = FMath::Clamp(((P - S.A) | Axis) / FMath::Max(Axis.SizeSquared(), 1.e-10f), 0.f, 1.f);
	return (P - (S.A + T * Axis)).Size() - S.Radius;
}

struct FTriangle
{
	FVector3f P[3];

	FVector3f Normal() const { return (P[1] - P[0]) ^ (P[2] - P[0]); }

	// Require an actual change of side. Coplanar overlap and touching a shared endpoint are not cuts.
	bool PiercedBy(const FTriangle& Other) const
	{
		const FVector3f N = Normal();
		const float Tol = N.Size() * 1.e-5f;
		const float D[] = { N | (Other.P[0] - P[0]), N | (Other.P[1] - P[0]), N | (Other.P[2] - P[0]) };
		for (int32 K = 0; K < 3; ++K)
		{
			const int32 J = (K + 1) % 3;
			if (!((D[K] > Tol && D[J] < -Tol) || (D[K] < -Tol && D[J] > Tol))) continue;
			const FVector3f X = Other.P[K] + (Other.P[J] - Other.P[K]) * (D[K] / (D[K] - D[J]));
			if ((((P[1] - P[0]) ^ (X - P[0])) | N) >= 0 &&
				(((P[2] - P[1]) ^ (X - P[1])) | N) >= 0 &&
				(((P[0] - P[2]) ^ (X - P[2])) | N) >= 0) return true;
		}
		return false;
	}
};

struct FBounds
{
	FVector3f Min{FLT_MAX}, Max{-FLT_MAX};
	void Add(const FVector3f& P) { Min = Min.ComponentMin(P); Max = Max.ComponentMax(P); }
	bool Overlaps(const FBounds& B) const
	{
		return Min.X <= B.Max.X && Min.Y <= B.Max.Y && Min.Z <= B.Max.Z &&
			Max.X >= B.Min.X && Max.Y >= B.Min.Y && Max.Z >= B.Min.Z;
	}
	float DistanceSq(const FVector3f& P) const
	{
		return (P - P.ComponentMax(Min).ComponentMin(Max)).SizeSquared();
	}
};

// Topology is immutable. Refit the bounds to THIS frame so simulated skin and Follow are measured in sync.
struct FBodySurface
{
	const ChiffonCook::FBodyTree& Tree;
	const TArray<FVector3f>& Points;
	TArray<FBounds> Bounds;
	TArray<FTriangle> Triangles;

	FBodySurface(const ChiffonCook::FBodyTree& InTree, const TArray<FVector3f>& InPoints)
		: Tree(InTree), Points(InPoints)
	{
		Triangles.SetNumUninitialized(Tree.Mesh.Triangles.Num());
		Bounds.SetNum(Tree.Nodes.Num());
		for (int32 I = Tree.Nodes.Num() - 1; I >= 0; --I)
		{
			const auto& Node = Tree.Nodes[I];
			FBounds& Box = Bounds[I];
			if (Node.Left >= 0)
			{
				Box = Bounds[Node.Left];
				Box.Add(Bounds[Node.Right].Min);
				Box.Add(Bounds[Node.Right].Max);
				continue;
			}
			for (int32 F : Node.Faces)
			{
				const FIntVector V = Tree.Mesh.Triangles[F];
				FTriangle& Tri = Triangles[F];
				for (int32 K = 0; K < 3; ++K)
				{
					Tri.P[K] = Points[V[K]];
					Box.Add(Tri.P[K]);
				}
			}
		}
	}

	void Nearest(int32 I, const FVector3f& P, float& Best, int32& Face) const
	{
		const auto& Node = Tree.Nodes[I];
		if (Node.Left >= 0)
		{
			const float L = Bounds[Node.Left].DistanceSq(P), R = Bounds[Node.Right].DistanceSq(P);
			if (FMath::Min(L, R) < Best) Nearest(L < R ? Node.Left : Node.Right, P, Best, Face);
			if (FMath::Max(L, R) < Best) Nearest(L < R ? Node.Right : Node.Left, P, Best, Face);
			return;
		}
		for (int32 F : Node.Faces)
		{
			const FTriangle& T = Triangles[F];
			if (T.Normal().SizeSquared() <= SMALL_NUMBER) continue;
			const float D = ChiffonCook::TriangleDistanceSquared(P, T.P[0], T.P[1], T.P[2]);
			if (D < Best) { Best = D; Face = F; }
		}
	}

	bool Intersects(int32 I, const FTriangle& T, const FBounds& Box) const
	{
		if (!Bounds[I].Overlaps(Box)) return false;
		const auto& Node = Tree.Nodes[I];
		if (Node.Left >= 0) return Intersects(Node.Left, T, Box) || Intersects(Node.Right, T, Box);
		for (int32 F : Node.Faces)
		{
			const FTriangle& B = Triangles[F];
			if (B.PiercedBy(T) || T.PiercedBy(B)) return true;
		}
		return false;
	}
};
}
