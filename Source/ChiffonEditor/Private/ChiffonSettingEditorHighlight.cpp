#include "ChiffonSettingEditorPrivate.h"
#include "Materials/MaterialExpressionCustom.h"
#include "Materials/MaterialExpressionFresnel.h"
#include "Materials/MaterialExpressionVertexInterpolator.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "RHIShaderPlatform.h"

#define LOCTEXT_NAMESPACE "ChiffonSettingEditor"

namespace
{
constexpr float HighlightDuration = 1.5f;
const FName HighlightOpacity(TEXT("ChiffonHighlightOpacity"));
}

TSharedRef<SWidget> FChiffonSettingEditor::BuildHighlightBar()
{
	return SNew(SHorizontalBox)
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(8, 4)
		[
			SNew(STextBlock).Text(LOCTEXT("SwingHighlightLabel", "Highlight"))
			.ToolTipText(LOCTEXT("SwingHighlightTip", "Show the selected swing on the model. Mask views keep their own colors."))
		]
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 3)
		[
			SNew(SSegmentedControl<EHighlightMode>)
			.Value_Lambda([this]() { return HighlightMode; })
			.OnValueChanged_Lambda([this](EHighlightMode Mode) { SetHighlightMode(Mode); })
			+ SSegmentedControl<EHighlightMode>::Slot(EHighlightMode::Off)
				.Text(LOCTEXT("SwingHighlightOff", "Off"))
			+ SSegmentedControl<EHighlightMode>::Slot(EHighlightMode::Temporary)
				.Text(LOCTEXT("SwingHighlightTemporary", "Temporary"))
				.ToolTip(LOCTEXT("SwingHighlightTemporaryTip", "Highlight for 1.5 seconds. Click the same swing to show it again."))
			+ SSegmentedControl<EHighlightMode>::Slot(EHighlightMode::Always)
				.Text(LOCTEXT("SwingHighlightAlways", "Always"))
				.ToolTip(LOCTEXT("SwingHighlightAlwaysTip", "Keep the selected swing highlighted in Model view."))
		];
}

void FChiffonSettingEditor::SetHighlightMode(EHighlightMode Mode)
{
	HighlightMode = Mode;
	TriggerHighlight();
	if (Mode == EHighlightMode::Off) ClearHighlight();
}

void FChiffonSettingEditor::TriggerHighlight()
{
	HighlightRemaining = HighlightMode == EHighlightMode::Temporary && Setting ? HighlightDuration : 0.f;
	RedrawPreview();
}

void FChiffonSettingEditor::CreateHighlightMaterial()
{
	// An overlay shares the preview's skinned/deformed vertex factory, including animated cloth.
	HighlightMaterial = NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient);
	HighlightMaterial->SetUsageByFlag(MATUSAGE_SkeletalMesh, true);
	HighlightMaterial->SetUsageByFlag(MATUSAGE_MeshDeformer, true);
	HighlightMaterial->SetShadingModel(MSM_Unlit);
	HighlightMaterial->BlendMode = BLEND_Translucent;
	HighlightMaterial->TwoSided = true;
	auto& Expressions = HighlightMaterial->GetExpressionCollection();
	auto* Colors = NewObject<UMaterialExpressionVertexColor>(HighlightMaterial);
	auto* Opacity = NewObject<UMaterialExpressionScalarParameter>(HighlightMaterial);
	Opacity->ParameterName = HighlightOpacity;
	Opacity->DefaultValue = 1.f;
	auto* Rim = NewObject<UMaterialExpressionFresnel>(HighlightMaterial);
	Rim->Exponent = 3.f;
	Rim->BaseReflectFraction = 0.f;
	// Decode one low bit before interpolation. Preserve RGB and keep the source alpha within 1/255.
	auto* Bit = NewObject<UMaterialExpressionCustom>(HighlightMaterial);
	Bit->Inputs.SetNum(1);
	Bit->Inputs[0].InputName = TEXT("SourceAlpha");
	Bit->Inputs[0].Input.Connect(4, Colors);
	Bit->OutputType = CMOT_Float1;
	Bit->Code = TEXT("return fmod(round(SourceAlpha * 255.0), 2.0);");
	auto* Selection = NewObject<UMaterialExpressionVertexInterpolator>(HighlightMaterial);
	Selection->Input.Connect(0, Bit);
	Expressions.AddExpression(Bit);
	Expressions.AddExpression(Selection);
	auto* Highlight = NewObject<UMaterialExpressionCustom>(HighlightMaterial);
	Expressions.AddExpression(Colors);
	Expressions.AddExpression(Opacity);
	Expressions.AddExpression(Rim);
	Expressions.AddExpression(Highlight);
	Highlight->Inputs.SetNum(3);
	Highlight->Inputs[0].InputName = TEXT("SelectedWeight");
	Highlight->Inputs[0].Input.Connect(0, Selection);
	Highlight->Inputs[1].InputName = TEXT("VisibilityScale");
	Highlight->Inputs[1].Input.Connect(0, Opacity);
	Highlight->Inputs[2].InputName = TEXT("RimLight");
	Highlight->Inputs[2].Input.Connect(0, Rim);
	Highlight->OutputType = CMOT_Float4;
	// Light rim for separate pieces, and a screen-space line where a selection crosses a triangle.
	Highlight->Code =
		TEXT("float inside = smoothstep(0.45, 0.55, SelectedWeight);\n")
		TEXT("float border = saturate(1.5 - abs(SelectedWeight - 0.5) / max(fwidth(SelectedWeight), 0.001));\n")
		TEXT("float edge = max(border, inside * saturate(RimLight * 2.0));\n")
		TEXT("float alpha = lerp(lerp(0.40, 0.18, inside), 0.95, edge);\n")
		TEXT("return float4(lerp(inside.xxx * 0.55, float3(1.5,1.5,1.5), edge), alpha * VisibilityScale);");
	auto* Inputs = HighlightMaterial->GetEditorOnlyData();
	Inputs->EmissiveColor.Connect(0, Highlight);
	Inputs->EmissiveColor.SetMask(1, 1, 1, 1, 0);
	Inputs->Opacity.Connect(0, Highlight);
	Inputs->Opacity.SetMask(1, 0, 0, 0, 1);
	HighlightMaterial->PostEditChange();
	HighlightInstance = UMaterialInstanceDynamic::Create(HighlightMaterial, GetTransientPackage());
}

void FChiffonSettingEditor::ClearHighlight()
{
	if (HighlightLOD == INDEX_NONE) return;
	auto Clear = [this]()
	{
		PreviewComponent->SetOverlayMaterial(nullptr);
		PreviewComponent->ClearVertexColorOverride(HighlightLOD);
	};
	if (auto* Instance = GetPreviewDeformerInstance()) Instance->UpdatePreviewOverlay(Clear);
	else Clear();
	HighlightLOD = INDEX_NONE;
	RedrawPreview();
}

void FChiffonSettingEditor::TickHighlight(float DeltaSeconds)
{
	const bool bTemporary = HighlightMode == EHighlightMode::Temporary;
	const bool bActive = HighlightMode == EHighlightMode::Always || (bTemporary && HighlightRemaining > 0.f);
	if (!bActive || View != EChiffonMaskView::Model || !bMeshValid || !bPreviewValid ||
		!Setting || SelectedCount == 0 || Preview.Selected.Num() != CookMesh.Vertices.Num())
	{
		HighlightRemaining = 0.f;
		ClearHighlight();
		return;
	}
	const bool bRebuild = HighlightLOD != LOD || bHighlightDirty;
	if (!bTemporary && !bRebuild && LastHighlightOpacity == 1.f) return;
	if (!HighlightMaterial) return;
	// Do not show the fallback material or use up the short highlight while shaders compile.
	if (HighlightMaterial->IsCompilingOrHadCompileError(GMaxRHIShaderPlatform)) return;
	if (bRebuild)
	{
		TArray<FColor> Colors;
		Colors.Reserve(CookMesh.Vertices.Num());
		for (int32 Vertex = 0; Vertex < CookMesh.Vertices.Num(); ++Vertex)
		{
			FColor Color = CookMesh.Vertices[Vertex].Color;
			Color.A = (Color.A & 0xfe) | (Preview.Selected[Vertex] ? 1 : 0);
			Colors.Add(Color);
		}
		auto Apply = [this, &Colors]()
		{
			PreviewComponent->SetVertexColorOverride(LOD, Colors);
			PreviewComponent->SetOverlayMaterial(HighlightInstance);
		};
		if (auto* Instance = GetPreviewDeformerInstance()) Instance->UpdatePreviewOverlay(Apply);
		else Apply();
		HighlightLOD = LOD;
		bHighlightDirty = false;
		RedrawPreview();
	}
	const float Fade = bTemporary ? FMath::Clamp(HighlightRemaining / 0.5f, 0.f, 1.f) : 1.f;
	const float Opacity = Fade * Fade * (3.f - 2.f * Fade);
	if (Opacity != LastHighlightOpacity)
	{
		HighlightInstance->SetScalarParameterValue(HighlightOpacity, Opacity);
		LastHighlightOpacity = Opacity;
	}
	if (bTemporary)
	{
		HighlightRemaining = FMath::Max(0.f, HighlightRemaining - DeltaSeconds);
		RedrawPreview();
	}
}

#undef LOCTEXT_NAMESPACE
