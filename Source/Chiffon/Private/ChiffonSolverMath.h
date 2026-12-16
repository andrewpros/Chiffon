#pragma once

#include "CoreMinimal.h"

// Pure kernels mirrored by ChiffonSolverMath.ush and exercised by Chiffon.Solver.MathParity.
namespace ChiffonSolverMath
{
// Convert last component space into current component space. Keep the full angle
// for teleport detection, but suppress sub-tolerance turns for both solvers.
struct FComponentTurn
{
	FVector3f Axis = FVector3f::ZeroVector;
	float Angle = 0.f;
	double FullAngle = 0.;

	FComponentTurn() = default;
	FComponentTurn(const FQuat& Current, const FQuat& Previous)
	{
		FQuat Rotation = Current.Inverse() * Previous;
		Rotation.Normalize();
		if (Rotation.W < 0) Rotation = FQuat(-Rotation.X, -Rotation.Y, -Rotation.Z, -Rotation.W);
		FVector Direction;
		Rotation.ToAxisAndAngle(Direction, FullAngle);
		if (FullAngle <= UE_DOUBLE_KINDA_SMALL_NUMBER) return;
		const FVector3f Turn(Direction * FullAngle);
		Angle = Turn.Size();
		Axis = Turn / Angle;
	}
};

inline FVector3f InertiaTranslation(const FVector3f& ComponentShift, float Inertia, float Weight)
{
	return ComponentShift * (Inertia * Weight);
}

// Rest space keeps motion from feeding back into the traveling wave. An island
// without a hard pin uses height for the phase and has no extra root fade.
inline float WindWaveFactor(const FVector3f& Rest, float Distance, const FVector4f& Travel,
	float WaveNumber, float StartPhase, float Time, float Weight)
{
	const bool bHasPin = Distance < 1.e19f;
	const float Path = (bHasPin ? Distance : -Rest.Z) + FVector3f::DotProduct(Rest, FVector3f(Travel));
	const float Fade = bHasPin ? FMath::Clamp(Distance * WaveNumber, 0.f, 1.f) : 1.f;
	return Weight * Fade * FMath::Sin(StartPhase + Time * Travel.W - Path * WaveNumber);
}

// Keep the original CPU evaluation order for both curves, including the powers near stiffness 1.
inline constexpr float MinimumScale = .0625f;
inline constexpr float ScaleRange = 1.f - MinimumScale;

inline float ShapeStiffnessScale(float Shape)
{
	const float S4 = FMath::Pow(Shape, 4.f);
	return MinimumScale + ScaleRange * FMath::Pow(S4, 4.f);
}

inline float ShapeCompliance(float Shape)
{
	const float S2 = Shape * Shape;
	const float S8 = FMath::Pow(S2, 4.f);
	const float Scale = MinimumScale + ScaleRange * S8 * S8;
	return (1.f - S8) / FMath::Max(100000.f * S2 * Scale, 1.e-8f);
}

inline float PoseCompliance(float Shape)
{
	const float S4 = FMath::Pow(Shape, 4.f);
	const float Scale = ShapeStiffnessScale(Shape);
	return FMath::Square(1.f - Shape) / FMath::Max(1000.f * S4 * S4 * Scale, 1.e-12f);
}

inline float TipVariationWave(const FVector3f& P, FVector2f Phase)
{
	return .6f * FMath::Sin(UE_TWO_PI * (FVector3f::DotProduct(P, FVector3f(.8f,.48f,.36f)) + Phase.X))
		+ .4f * FMath::Sin(UE_TWO_PI * (FVector3f::DotProduct(P, FVector3f(-.36f,.8f,-.48f)) + Phase.Y + .23f));
}

inline FVector3f BackstopPosition(const FVector3f& X, const FVector3f& Center, const FVector3f& N, float Clearance, float Radius)
{
	if (Radius <= 0.f) return X + FMath::Max(0.f, -Clearance - ((X - Center) | N)) * N;
	const FVector3f SphereCenter = Center - (Radius + Clearance) * N;
	const FVector3f D = X - SphereCenter;
	const float Length = D.Size();
	return Length < Radius ? SphereCenter + Radius * (Length > 1.e-6f ? D / Length : N) : X;
}

// Coulomb friction at position level, as ApplyFriction in ChiffonSolverMath.ush: remove up to Mu x Depth of the
// tangential move since the substep began. CPU surfaces and capsules stay put within a frame (Carried = 0).
inline FVector3f ApplyFriction(const FVector3f& X, const FVector3f& Start, const FVector3f& Normal, float Depth, float Mu)
{
	const FVector3f Relative = X - Start;
	const FVector3f Tangent = Relative - (Relative | Normal) * Normal;
	const float Length = Tangent.Size();
	return Length > 1.e-8f ? X - Tangent * FMath::Min(1.f, Mu * Depth / Length) : X;
}

}
