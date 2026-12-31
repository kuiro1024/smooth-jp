#pragma once
#include "CustomBlurEffect.hpp"
#include "SmoothGlass.hpp"
#include "BlurEffect.hpp"
#include "AeroColorizationEffect.hpp"

namespace OpenGlass
{
	struct CAeroParams : CBlurParams
	{
		D2D1_COLOR_F afterglow;
		D2D1_COLOR_F fallback;
		float blurBalance;
		D2D1_VECTOR_4F explorerClearPane{};
		D2D1_RECT_F pillBounds{};	// Full pill before occlusion, in the same world coordinates as the visible geometry.
		D2D1_VECTOR_4F pillWave{};	// Fluid Glass: active liquid wave on a taskbar pill { kind, phase, anchorLocalX, topPad }
		float pillRadius{ -1.f };	// Smooth: corner radius of this pill in physical pixels, negative for the common setting
		// What white is on a target in linear light (scRGB), or 0 for an ordinary one.
		float linearWhite{ 0.f };
		bool text{ false };	// Smooth: white text lies on it
		bool frost{ false };	// Smooth: blurred until only the colours are left
		bool lens{ false };	// Smooth: clear, and the edge mirrors what lies below
		float deep{ 0.f };	// Smooth: a dock, whose edge bends that many times as far. 0 for ordinary glass
		bool screen{ false };	// Smooth: a pane that magnifies its screen (SmoothGlass.hpp)
		D2D1_VECTOR_3F look{ 0.f, 0.f, 1.f };	// Smooth: around which point of the screen, and how much
		float zoom{ 1.f };	// Smooth: how much larger than on the desktop all of it is, while the screen is magnified
		// Smooth: glass in pieces, all in one window
		std::array<SmoothGlass::Piece, SmoothGlass::MostPieces> pieces{};
		unsigned pieceCount{ 0 };
		// Smooth: how the desktop is turned on the target. A screen that stands on its side has a target that does not, and
		// all bounds here are on the target, but the pieces are told as they lie in their upright window.
		D2D1_MATRIX_3X2_F turn{ 1.f, 0.f, 0.f, 1.f, 0.f, 0.f };
		// Smooth: the middle of the glass on the desktop, which says what monitor it is on.
		std::optional<D2D1_POINT_2F> middle{};
		float opacity{ 1.f };	// Smooth: below 1 while the glass comes or goes
		bool pill{ false };	// Fluid Glass: cut to a fully rounded outline (Direct3D only)
		bool square{ false };	// Fluid Glass: Windows draws the window with square corners, so the glass has none (Direct3D only)
		bool light{ false };	// Fluid Glass: the window draws dark text, so readability lightens instead (Direct3D only)
		bool explorer{ false };
	};

	class CAeroEffect : public winrt::implements<CAeroEffect, IRenderingEffect, winrt::non_agile, winrt::no_weak_ref>
	{
		bool m_initialized{ false };

		winrt::com_ptr<IRenderingEffect> m_customBlurEffect{};
		winrt::com_ptr<ID2D1Effect> m_colorizationEffect{};
		winrt::com_ptr<ID2D1Effect> m_outputEffect{};
		inline static winrt::com_ptr<ID2D1Factory1> s_factory{};
		inline static const auto s_customEffectScope = wil::scope_exit([] static
		{
			if (s_factory)
			{
				LOG_IF_FAILED(CAeroColorizationEffect::UnRegister(s_factory.get()));
				s_factory = nullptr;
			}
		});

		HRESULT Initialize(ID2D1DeviceContext* context);
	public:
		HRESULT Build(
			ID2D1DeviceContext* context,
			ID2D1Image* inputImage,
			const D2D1_RECT_F& imageRectangle,
			const void* additionalParams
		) override;
		D2D1_POINT_2F GetOutputOffset() const override { return m_customBlurEffect->GetOutputOffset(); }
		D2D1_MATRIX_3X2_F GetOutputMatrix() const override;
		void GetOutput(ID2D1Image** output) const override;
		void Reset() override;
	};
}
