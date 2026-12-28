#include "pch.h"
#include "AccentOverrider.hpp"
#include "GlassKernel.hpp"
#include "uDwmProjection.hpp"
#include "dwmcoreProjection.hpp"
#include "Shared.hpp"
#include "GlassEffectBrush.hpp"

using namespace OpenGlass;
namespace OpenGlass::AccentOverrider
{
	HRESULT MyCAccent_UpdateAccentPolicy(
		uDWM::CAccent* This,
		LPCRECT rect,
		uDWM::ACCENT_POLICY* policy,
		uDWM::CBaseGeometryProxy* geometry
	);
	HRESULT MyCAccent__UpdateSolidFill(
		uDWM::CAccent* This,
		uDWM::CRenderDataVisual* visual,
		UINT color,
		const D2D1_RECT_F& rect,
		float opacity
	);
	void MyCAccent_SetClipRegion(
		uDWM::CAccent* This,
		uDWM::CBaseGeometryProxy* geometry
	);
	void MyCAccent_Destructor(
		uDWM::CAccent* This
	);
	Projection::Detour<uDWM::Symbol_CAccent_UpdateAccentPolicy, &MyCAccent_UpdateAccentPolicy> g_CAccent_UpdateAccentPolicy_Org{};
	Projection::Detour<uDWM::Symbol_CAccent__UpdateSolidFill, &MyCAccent__UpdateSolidFill> g_CAccent__UpdateSolidFill_Org{};
	Projection::Detour<uDWM::Symbol_CAccent_SetClipRegion, &MyCAccent_SetClipRegion> g_CAccent_SetClipRegion_Org{};
	Projection::Detour<uDWM::Symbol_CAccent__CAccent, &MyCAccent_Destructor> g_CAccent_Destructor_Org{};

	struct CAccentInfo
	{
		winrt::com_ptr<uDWM::CBaseGeometryProxy> clipRegion;
		winrt::com_ptr<uDWM::CRgnGeometryProxy> drawRegion;
		winrt::com_ptr<uDWM::CRenderDataVisual> visual;
	};
	std::unordered_map<uDWM::CAccent*, CAccentInfo> g_accentClipRegions{};

	// Our own flag, unused by Windows: the window asks for its glass to be a pill, cut to an
	// outline rounded by half its height. It is removed before the policy reaches uDWM's own accent code.
	constexpr DWORD AccentFlagPill{ 0x80000000 };
	// Our own flag too: the glass sits behind the taskbar or Start, which draw their text by the Windows mode,
	// not by the apps' mode. Removed with the pill flag.
	constexpr DWORD AccentFlagShell{ 0x40000000 };

	// Smooth: only a window that asks for it with our flag gets glass.
	bool IsMarked(uDWM::CTopLevelWindow* window)
	{
		const auto data = window ? window->GetData() : nullptr;
		return data && (data->GetAccentPolicy()->AccentFlags & AccentFlagPill);
	}
}

HRESULT AccentOverrider::MyCAccent_UpdateAccentPolicy(
	uDWM::CAccent* This,
	LPCRECT rect,
	uDWM::ACCENT_POLICY* policy,
	uDWM::CBaseGeometryProxy* geometry
)
{
	if (!Shared::g_overrideAccent)
	{
		return g_CAccent_UpdateAccentPolicy_Org(This, rect, policy, geometry);
	}

	if (
		(policy->AccentState != 3 &&
		policy->AccentState != 4) ||
		// Smooth: the blur of every other program stays as Windows draws it
		!(policy->AccentFlags & AccentFlagPill)
	)
	{
		return g_CAccent_UpdateAccentPolicy_Org(This, rect, policy, geometry);
	}

	auto accentPolicy = *policy;
	accentPolicy.AccentState = 1;
	accentPolicy.dwGradientColor = 0;
	accentPolicy.AccentFlags &= ~(AccentFlagPill | AccentFlagShell);
	if (const auto it = g_accentClipRegions.find(This); it != g_accentClipRegions.end() && it->second.clipRegion)
	{
		// remove accent border atlas
		accentPolicy.AccentFlags &= ~((1 << 5) | (1 << 6) | (1 << 7) | (1 << 8));
	}

	return g_CAccent_UpdateAccentPolicy_Org(This, rect, &accentPolicy, geometry);
}
HRESULT AccentOverrider::MyCAccent__UpdateSolidFill(
	uDWM::CAccent* This,
	uDWM::CRenderDataVisual* visual,
	UINT color,
	const D2D1_RECT_F& rect,
	float opacity
)
{
	const auto result = g_CAccent__UpdateSolidFill_Org(
		This,
		visual,
		color,
		rect,
		opacity
	);

	if (!Shared::g_overrideAccent)
	{
		return result;
	}

	const auto& accentPolicy = This->GetAccentPolicy();
	if (accentPolicy.AccentState == 2)
	{
		return result;
	}

	const auto window = uDWM::TryGetWindowFromVisual(This);
	if (!IsMarked(window))
	{
		return result;
	}

	auto data = window->GetData();
	if (!data)
	{
		return result;
	}

	if (data->GetAccentPolicy()->AccentState == 1)
	{
		return result;
	}

	auto& accentInfo = g_accentClipRegions[This];
	accentInfo.visual.copy_from(visual);

	// indicates window should transition on maximized, so we can receive colorization updates
	// this make permanent change to the attribute during its lifetime, until a update to the attribute is made
	// is there any better way to implement it?
	// Fluid Glass stays clear while another window is maximized: the Vista transition would
	// turn the glass opaque black, so it neither asks for the transition nor follows it.
	if (!Shared::g_fluidGlass.enabled)
	{
		data->GetClientBlurAttributeReference() |= 8;
	}

	winrt::com_ptr<uDWM::CSolidColorLegacyMilBrushProxy> effectBrush{ nullptr };
	const auto maximized = !Shared::g_fluidGlass.enabled && window->TreatAsMaximized(data);

	if (!visual->GetInstructions().views().empty())
	{
		winrt::com_ptr<uDWM::CDrawGeometryInstruction> instruction{ nullptr };
		{
			const auto solidRectangleInstruction = reinterpret_cast<uDWM::CSolidRectangleInstruction*>(visual->GetInstructions().views().front());
			const auto drawRect = RectF::ToRectL(solidRectangleInstruction->GetRectangle());

			RETURN_IF_FAILED(
				uDWM::ResourceHelper::CreateGeometryFromHRGN(
					wil::unique_hrgn{ CreateRectRgnIndirect(&drawRect) }.get(),
					accentInfo.drawRegion.put()
				)
			);
			RETURN_IF_FAILED(
				uDWM::CDesktopManager::GetInstance()->GetCompositor()->CreateSolidColorLegacyMilBrushProxy(
					effectBrush.put()
				)
			);
			const bool light = (data->GetAccentPolicy()->AccentFlags & AccentFlagShell) ? Shared::g_systemUsesLightTheme : GlassKernel::IsLightWindow(data);
			const bool clear = light && !(data->GetAccentPolicy()->AccentFlags & AccentFlagShell) && GlassKernel::IsClearLightWindow(data);
			auto glassColor = Color::sRGBToscRGB(
				GlassKernel::RealizeWindowColorization(
					GlassKernel::GetBaseColor(Shared::IsTransparencyDisabled(), maximized),
					GlassKernel::GetSourceColor(true, light, clear),
					GlassKernel::GetColorizationOpacity(true, maximized),
					Shared::IsTransparencyDisabled(),
					false,
					light,
					clear
				).GetEffectivescRGBBlendColor(0.f),
				0.f
			);
			GlassKernel::AlphaChannelReinterpreter marker{ true, maximized };
			marker.SetIsPill((data->GetAccentPolicy()->AccentFlags & AccentFlagPill) != 0);
			marker.SetIsSquare(!marker.GetIsPill() && GlassKernel::HasSquareCorners(window));
			marker.SetIsLight(light);
			marker.SetIsClear(clear);
			if (data->GetAccentPolicy()->AccentFlags & (AccentFlagPill | AccentFlagShell)) marker.SetPaneSlot(GlassKernel::PillSlot(data));
			else if (light || Shared::g_explorerGlint) marker.SetPaneSlot(GlassKernel::ExplorerPaneSlot(data));
			glassColor.a = marker.ToFloat();
			RETURN_IF_FAILED(effectBrush->Update(1.0, glassColor));

			RETURN_IF_FAILED(
				uDWM::CDrawGeometryInstruction::Create(
					effectBrush.get(),
					accentInfo.drawRegion.get(),
					instruction.put()
				)
			);
			RETURN_IF_FAILED(visual->ClearInstructions());
			RETURN_IF_FAILED(visual->AddInstruction(instruction.get()));
		}
	}

	if (
		accentPolicy.IsClipRegionEffective() &&
		accentInfo.clipRegion
	)
	{
		for (auto& instruction : accentInfo.visual->GetInstructions().views())
		{
			auto& originalGeometry = reinterpret_cast<uDWM::CDrawGeometryInstruction*>(instruction)->GetGeometry();
			if (originalGeometry)
			{
				originalGeometry->Release();
				originalGeometry = nullptr;
			}
			if (accentInfo.clipRegion)
			{
				winrt::com_ptr<uDWM::CCombinedGeometryProxy> combinedGeometry{ nullptr };
				RETURN_IF_FAILED(
					uDWM::ResourceHelper::CreateCombinedGeometry(
						accentInfo.clipRegion.get(),
						accentInfo.drawRegion.get(),
						D2D1_COMBINE_MODE_INTERSECT,
						combinedGeometry.put()
					)
				);
				originalGeometry = combinedGeometry.detach();
			}
			else
			{
				originalGeometry = accentInfo.drawRegion.get();
				originalGeometry->AddRef();
			}
		}
	}

	return result;
}
void AccentOverrider::MyCAccent_SetClipRegion(
	uDWM::CAccent* This,
	uDWM::CBaseGeometryProxy* geometry
)
{
	if (!Shared::g_overrideAccent)
	{
		return g_CAccent_SetClipRegion_Org(This, geometry);
	}

	const auto& accentPolicy = This->GetAccentPolicy();
	if (accentPolicy.AccentState == 2)
	{
		return g_CAccent_SetClipRegion_Org(This, geometry);
	}

	const auto window = uDWM::TryGetWindowFromVisual(This);
	if (!IsMarked(window))
	{
		return g_CAccent_SetClipRegion_Org(This, geometry);
	}

	auto data = window->GetData();
	if (!data)
	{
		return g_CAccent_SetClipRegion_Org(This, geometry);
	}

	if (data->GetAccentPolicy()->AccentState == 1)
	{
		return g_CAccent_SetClipRegion_Org(This, geometry);
	}

	auto& accentInfo = g_accentClipRegions[This];
	accentInfo.clipRegion.copy_from(geometry);

	if (
		accentPolicy.IsClipRegionEffective() &&
		accentInfo.visual &&
		accentInfo.drawRegion
	)
	{
		for (auto& instruction : accentInfo.visual->GetInstructions().views())
		{
			auto& originalGeometry = reinterpret_cast<uDWM::CDrawGeometryInstruction*>(instruction)->GetGeometry();
			if (originalGeometry)
			{
				originalGeometry->Release();
				originalGeometry = nullptr;
			}
			if (accentInfo.clipRegion)
			{
				winrt::com_ptr<uDWM::CCombinedGeometryProxy> combinedGeometry{ nullptr };
				THROW_IF_FAILED(
					uDWM::ResourceHelper::CreateCombinedGeometry(
						accentInfo.clipRegion.get(),
						accentInfo.drawRegion.get(),
						D2D1_COMBINE_MODE_INTERSECT,
						combinedGeometry.put()
					)
				);
				originalGeometry = combinedGeometry.detach();
			}
			else
			{
				originalGeometry = accentInfo.drawRegion.get();
				originalGeometry->AddRef();
			}
			THROW_IF_FAILED(accentInfo.visual->UpdateRenderData());
		}
	}
	return g_CAccent_SetClipRegion_Org(This, nullptr);
}
void AccentOverrider::MyCAccent_Destructor(
	uDWM::CAccent* This
)
{
	g_accentClipRegions.erase(This);
	return g_CAccent_Destructor_Org(This);
}
void AccentOverrider::Update(GlassEngine::UpdateType type)
{
	if (type & GlassEngine::UpdateType::Backdrop)
	{
		Shared::g_overrideAccent = static_cast<bool>(GlassEngine::GetDwordFromRegistry(L"GlassOverrideAccent", 1));
		if (!Shared::g_overrideAccent)
		{
			g_accentClipRegions.clear();
		}
	}
}

void AccentOverrider::Startup()
{
	if (Shared::g_disabledHooks.test(Shared::DisabledHooks_AccentOverrider))
	{
		return;
	}

	HookHelper::ApplyInlineHooks(
		std::initializer_list<HookHelper::DetourInfo>
		{
			{ &g_CAccent_UpdateAccentPolicy_Org },
			{ &g_CAccent__UpdateSolidFill_Org },
			{ &g_CAccent_SetClipRegion_Org },
			{ &g_CAccent_Destructor_Org },
		}
	);
}

void AccentOverrider::Shutdown()
{
	if (Shared::g_disabledHooks.test(Shared::DisabledHooks_AccentOverrider))
	{
		return;
	}

	HookHelper::ApplyInlineHooks(
		std::initializer_list<HookHelper::DetourInfo>
		{
			{ &g_CAccent_UpdateAccentPolicy_Org },
			{ &g_CAccent__UpdateSolidFill_Org },
			{ &g_CAccent_SetClipRegion_Org },
			{ &g_CAccent_Destructor_Org },
		}
	);

}

void AccentOverrider::Cleanup()
{
	g_accentClipRegions.clear();
}
