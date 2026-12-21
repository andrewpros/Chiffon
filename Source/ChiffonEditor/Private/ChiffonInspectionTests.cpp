#include "ChiffonInspectionGeometry.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChiffonInspectionTest, "Chiffon.Inspection.Geometry",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FChiffonInspectionTest::RunTest(const FString& Parameters)
{
	using namespace ChiffonInspection;
	FChiffonInspectionShape Shape{FVector3f::ZeroVector, FVector3f::ZeroVector, 1.f, 0.5f, NAME_None};
	TestEqual(TEXT("Sphere center"), SignedGap({0, 0, 0}, Shape), -1.f);
	TestEqual(TEXT("In margin but outside sphere"), SignedGap({1.25f, 0, 0}, Shape), 0.25f);
	Shape.B.Z = 4.f;
	TestEqual(TEXT("Inside cylinder"), SignedGap({0, 0.75f, 2}, Shape), -0.25f);
	TestEqual(TEXT("Outside cap"), SignedGap({0, 0, 6}, Shape), 1.f);

	const ChiffonInspection::FTriangle Body{{{0, 0, 0}, {1, 0, 0}, {0, 1, 0}}};
	TestTrue(TEXT("Edge pierces interior"), Body.PiercedBy({{{0.1f, 0.2f, -1}, {0.1f, 0.2f, 1}, {1, 1, 1}}}));
	TestFalse(TEXT("Plane crossing outside face"), Body.PiercedBy({{{2, 2, -1}, {2, 2, 1}, {3, 2, 1}}}));
	TestFalse(TEXT("Touching only"), Body.PiercedBy({{{0, 0, 0}, {0, 1, 1}, {1, 0, 1}}}));
	TestFalse(TEXT("Coplanar"), Body.PiercedBy(Body));
	return true;
}
#endif
