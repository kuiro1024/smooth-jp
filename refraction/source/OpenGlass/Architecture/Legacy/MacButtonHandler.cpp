#include "pch.h"
#include "Shared.hpp"
#include "GlassKernel.hpp"
#include "MacButtonHandler.hpp"

using namespace OpenGlass;

namespace OpenGlass::MacButtonHandler
{
	enum Role : UINT { Minimize, Maximize, Close, Restore, RoleCount };
	// The order CButton::DrawStateW indexes its bitmap arrays with.
	enum State : UINT { Normal, Hot, Pressed, Disabled, StateCount };

	// All sizes are in pixels at 100 %.
	constexpr double c_dotRadius{ 7. };
	constexpr double c_spacing{ 23. };
	constexpr double c_cellSize{ 20. };
	constexpr double c_rightPadding{ 8.5 };

	// DWM draws all images of one visual from a single bitmap, so every picture for a scale is a clip of one bitmap.
	struct ButtonSet
	{
		winrt::com_ptr<uDWM::CBitmapSource> atlas;
		winrt::com_ptr<uDWM::CBitmapSource> blank;
		std::array<std::array<winrt::com_ptr<uDWM::CBitmapSource>, StateCount>, RoleCount> dots;
	};
	struct Picture
	{
		int cell{};
		int width{};
		int height{};
		std::vector<BYTE> pixels;
	};

	HRESULT MyCTopLevelWindow_UpdateNCAreaPositionsAndSizes(uDWM::CTopLevelWindow* This);
	HRESULT MyCTopLevelWindow_UpdateButtonVisuals(uDWM::CTopLevelWindow* This, const uDWM::CTopLevelWindow::WindowFrame* windowFrame);
	HRESULT MyCButton_SetVisualStates(uDWM::CButton* This, const uDWM::CBitmapSourceArray* buttonArray, const uDWM::CBitmapSourceArray* glyphArray, float opacity);
	HRESULT MyCButton_RedrawVisual(uDWM::CButton* This);
	Projection::Detour<uDWM::Symbol_CTopLevelWindow_UpdateNCAreaPositionsAndSizes, &MyCTopLevelWindow_UpdateNCAreaPositionsAndSizes> g_CTopLevelWindow_UpdateNCAreaPositionsAndSizes_Org{};
	Projection::Detour<uDWM::Symbol_CTopLevelWindow_UpdateButtonVisuals, &MyCTopLevelWindow_UpdateButtonVisuals> g_CTopLevelWindow_UpdateButtonVisuals_Org{};
	Projection::Detour<uDWM::Symbol_CButton_SetVisualStates_Raw, &MyCButton_SetVisualStates> g_CButton_SetVisualStates_Org{};
	Projection::Detour<uDWM::Symbol_CButton_RedrawVisual, &MyCButton_RedrawVisual> g_CButton_RedrawVisual_Org{};

	bool g_installed{ false };
	bool g_enabled{ false };
	std::map<UINT, Picture> g_pictures;
	std::map<UINT, ButtonSet> g_sets;
	// Set while CTopLevelWindow::UpdateButtonVisuals runs, which holds the DWM lock.
	uDWM::CTopLevelWindow* g_updatingWindow{ nullptr };

	// The part of Smooth that puts dots on the other windows has a window of this class. Without it, all is as Windows has it.
	constexpr wchar_t c_smoothClass[]{ L"SmoothMacDots" };
	// On DWM's notification window while the buttons come from here, so that Smooth leaves these windows alone.
	constexpr wchar_t c_nativeProperty[]{ L"Smooth.MacDots.Native" };
	bool Wanted();
	bool ReadEnabled();
	void SetEnabled(bool enabled);
	bool Applies(const uDWM::CTopLevelWindow* window);
	const Picture& GetPicture(UINT dpi);
	ButtonSet* GetButtonSet(UINT dpi);
	HRESULT CreateButtonSet(const Picture& picture, ButtonSet& set);
	bool IsMacButton(uDWM::CButton* button);
	void InvalidateAllWindows();
	void ApplyHooks();
}

// While DWM maximizes, restores or snaps a window it stretches a picture of the whole window, by up to about three
// times, and the dots with it. For that time they are taken out of the picture and drawn above it at their own size.
namespace OpenGlass::MacButtonHandler::Motion
{
	constexpr UINT c_firstDot{ Minimize }, c_dotCount{ 3 };
	// Fields of CTopLevelWindow3D. Read out of uDWM.dll 26100.10248 and only used with exactly that version.
	constexpr ULONG c_build{ 26100 }, c_revision{ 10248 };
	constexpr size_t c_moveX{ 0x158 }, c_moveY{ 0x160 }, c_scaleX{ 0x188 }, c_scaleY{ 0x190 };	// animation variables
	constexpr size_t c_variableValue{ 0x30 };	// double
	constexpr size_t c_movesBetweenRects{ 0x238 };	// bool, set for maximize, restore and snap
	constexpr size_t c_center{ 0x1DC };	// two floats, the point that stays in place when the picture is stretched, in sizes of the picture
	constexpr size_t c_parent{ 0x18 };	// in CVisual
	constexpr size_t c_content{ 0xE0 };	// in CTopLevelWindow: the visual with everything in the window. The pictures are taken of it.
	constexpr size_t c_renderRecursive{ 6 };	// in the table of virtual functions of CVisual: sends a visual to the compositor without waiting for the next frame
	// Fields of CSolidRectangleVisual, whose own functions for them only know black.
	constexpr size_t c_solidRect{ 0xF0 }, c_solidColor{ 0x100 };
	constexpr ULONG c_solidDirty{ 0x4000 };
	// Smooth puts this on windows that draw their own buttons and got dots from it. From the lowest bit: middle of the
	// rightmost dot, 16 bits from the right and 16 bits from the top of the window; the color behind (B, G, R);
	// 3 bits for the buttons there are, 3 for those that can be used, and a 1 at the top.
	constexpr wchar_t c_placeProperty[]{ L"Smooth.MacDots" };
	// The place in the maximized window, and the size of that window (width, height << 32).
	constexpr wchar_t c_maximizedPlaceProperty[]{ L"Smooth.MacDots.Max" };
	constexpr wchar_t c_maximizedSizeProperty[]{ L"Smooth.MacDots.MaxSize" };
	// Half of a dot under the mouse, with its glow, at 96 dpi.
	constexpr double c_reach{ 12. };
	constexpr ULONGLONG c_forgottenAfter{ 100 };
	constexpr size_t c_opacity{ 0x78 };	// double, in CVisual
	constexpr size_t c_timeline{ 0x158 }, c_timelineDone{ 0x48 };	// of the crossfade of a CButton
	constexpr size_t c_imageOpacity{ 0x44 };	// 0 to 255, in CAtlasedImage

	struct Places
	{
		bool native{};	// drawn by DWM, so they can be taken out of the picture
		UINT dpi{};
		int cell{};
		std::array<bool, c_dotCount> shown{}, enabled{};
		std::array<POINT, c_dotCount> dots{};	// left top of each cell, relative to the window
		D2D1_COLOR_F color{};	// behind them, if they are not native
		LONG width{};	// of the window
		bool maximized{};

		// All that may be seen of the dots.
		RECT Area() const
		{
			const LONG more = static_cast<LONG>(std::lround(c_reach * dpi / 96.)) - cell / 2;
			RECT area{ LONG_MAX, LONG_MAX, LONG_MIN, LONG_MIN };
			for (UINT i = 0; i < c_dotCount; ++i)
			{
				if (shown[i])
				{
					area.left = std::min(area.left, dots[i].x - more);
					area.top = std::min(area.top, dots[i].y - more);
					area.right = std::max(area.right, dots[i].x + cell + more);
					area.bottom = std::max(area.bottom, dots[i].y + cell + more);
				}
			}
			return area;
		}
		int Anchor() const { for (int i = c_dotCount - 1; i >= 0; --i) { if (shown[i]) { return i; } } return -1; }
	};
	struct Entry
	{
		HWND hwnd{};
		ULONGLONG since{};
		bool hidden{};
		bool tracking{};
		bool failed{};
		std::optional<POINT> oldDot;	// on the screen, before the window changed
		std::optional<Places> oldPlaces;
		double beginScaleX{ 1. }, beginScaleY{ 1. };
		double oldFromRight{}, oldFromTop{};
		winrt::com_ptr<uDWM::CVisual> patch;	// in the window, over dots that are not native, so they are not in the pictures
		winrt::com_ptr<uDWM::CAtlasedRectsVisual> dots;
		winrt::com_ptr<uDWM::CAtlasedRectsVisual> standIn;	// for the dots until the animation starts, on the window but not in the pictures
		int layouts{};	// of the title bar since the start, before the first frame
		RECT picture{};	// the window in its own coordinates, when the animation started
	};

	HRESULT MyCTopLevelWindow3D_UpdateAnimatedResources(uDWM::CTopLevelWindow3D* This);
	void MyCTopLevelWindow3D_ReleaseSceneObjects(uDWM::CTopLevelWindow3D* This);
	void* MyAnimatedTransitionVisualWrapper_Construct(void* This, uDWM::CTopLevelWindow3D* window);
	void MyCButton_UpdateCrossfade(uDWM::CButton* This);
	Projection::Detour<uDWM::Symbol_CTopLevelWindow3D_UpdateAnimatedResources, &MyCTopLevelWindow3D_UpdateAnimatedResources> g_CTopLevelWindow3D_UpdateAnimatedResources_Org{};
	Projection::Detour<uDWM::Symbol_CTopLevelWindow3D_ReleaseSceneObjects, &MyCTopLevelWindow3D_ReleaseSceneObjects> g_CTopLevelWindow3D_ReleaseSceneObjects_Org{};
	Projection::Detour<uDWM::Symbol_AnimatedTransitionVisualWrapper_Construct, &MyAnimatedTransitionVisualWrapper_Construct> g_AnimatedTransitionVisualWrapper_Construct_Org{};
	Projection::Detour<uDWM::Symbol_CButton_UpdateCrossfade, &MyCButton_UpdateCrossfade> g_CButton_UpdateCrossfade_Org{};

	bool g_available{ false };
	bool g_log{ false };	// SmoothMacButtonsLog in the registry: writes the steps to the debugger output
	// The keys are only compared. Guarded by the lock of DWM, which nearly every caller holds already.
	std::map<uDWM::CTopLevelWindow3D*, Entry> g_entries;

	bool Available();
	uDWM::CTopLevelWindow* FindWindow(HWND hwnd);
	std::optional<Places> Locate(uDWM::CWindowData* data);
	void SetNativeDots(uDWM::CTopLevelWindow* window, bool visible);
	void Begin(uDWM::CTopLevelWindow3D* owner);
	HRESULT Track(uDWM::CTopLevelWindow3D* owner);
	void End(uDWM::CTopLevelWindow3D* owner);
	void Sweep();
	void EndAll();
	void Heal(uDWM::CButton* button);
	auto Lock() { return wil::EnterCriticalSection(uDWM::CDesktopManager::s_csDwmInstance); }
	auto TryLock() { return wil::TryEnterCriticalSection(uDWM::CDesktopManager::s_csDwmInstance); }
	HRESULT CreateDots(uDWM::CVisual* parent, const Places& places, winrt::com_ptr<uDWM::CAtlasedRectsVisual>& dots);
	void TakeOut(uDWM::CVisual* visual);
	void Restore(uDWM::CTopLevelWindow* window, Entry& entry);
	void OnLayout(uDWM::CTopLevelWindow* window);
	HRESULT UpdatePatch(uDWM::CTopLevelWindow* window, Entry& entry, const Places& places);
	template <typename T>
	T& Field(void* object, size_t offset) { return *reinterpret_cast<T*>(static_cast<BYTE*>(object) + offset); }
	void Log(PCWSTR format, ...)
	{
		if (!g_log)
		{
			return;
		}
		wchar_t text[300]{};
		LARGE_INTEGER now{}, frequency{};
		QueryPerformanceCounter(&now);
		QueryPerformanceFrequency(&frequency);
		const int length = _snwprintf_s(text, _TRUNCATE, L"[MacButtons] %.1f ", static_cast<double>(now.QuadPart) * 1000. / static_cast<double>(frequency.QuadPart));
		va_list arguments;
		va_start(arguments, format);
		_vsnwprintf_s(text + length, std::size(text) - length, _TRUNCATE, format, arguments);
		va_end(arguments);
		OutputDebugStringW(text);
	}
	double Variable(uDWM::CTopLevelWindow3D* owner, size_t offset, double fallback)
	{
		const auto variable = Field<BYTE*>(owner, offset);
		return variable ? *reinterpret_cast<const double*>(variable + c_variableValue) : fallback;
	}
}

// Store apps such as Settings show their buttons above every child window, and a window of Smooth that follows them is
// ahead of them while they are resized: DWM keeps the old size until the app has drawn the new one. So their dots are
// part of the window here. They keep their distance from its right edge like the buttons of Windows, in the same frame.
namespace OpenGlass::MacButtonHandler::Pins
{
	// On DWM's notification window while this works. Another number each time, so Smooth sees that its dots are gone.
	constexpr wchar_t c_supportedProperty[]{ L"Smooth.MacDots.Pins" };
	// On a window with pinned dots, next to the place of the dots. From the lowest bit: how far the middle of the symbols
	// for minimize, maximize and close is to the left of the middle of the rightmost dot, 16 bits each; 8 bits for half
	// of the size of the patches over them; and a 1 at the top.
	constexpr wchar_t c_symbolsProperty[]{ L"Smooth.MacDots.Symbols" };

	struct Pinned
	{
		uDWM::CTopLevelWindow* window{};	// only compared
		std::array<winrt::com_ptr<uDWM::CVisual>, Motion::c_dotCount> patches;
		winrt::com_ptr<uDWM::CAtlasedRectsVisual> dots;
	};
	// Guarded by the lock of DWM.
	std::map<HWND, Pinned> g_pins;

	HRESULT MyCTopLevelWindow_OnWindowSizeUpdated(uDWM::CTopLevelWindow* This);
	Projection::Detour<uDWM::Symbol_CTopLevelWindow_OnWindowSizeUpdated, &MyCTopLevelWindow_OnWindowSizeUpdated> g_CTopLevelWindow_OnWindowSizeUpdated_Org{};
	constexpr int c_layoutDirty{ 2 };

	bool Available() { return Motion::g_available && uDWM::Symbol_CTopLevelWindow_OnWindowSizeUpdated; }

	bool Has(HWND hwnd) { return !g_pins.empty() && g_pins.contains(hwnd); }
	void Remove(Pinned& pinned);
	void Place(Pinned& pinned, HWND hwnd, const Motion::Places& places);
	HRESULT Create(uDWM::CTopLevelWindow* window, HWND hwnd, const Motion::Places& places);
	bool Refresh(HWND hwnd);
	void OnLayout(uDWM::CTopLevelWindow* window);
	void Clear();
}

namespace OpenGlass::MacButtonHandler::Drawing
{
	struct Point { double x, y; };
	// Closed polygons around the centre, in pixels at 100 %.
	struct Glyph { std::vector<std::vector<Point>> contours; };
	struct Color { double r, g, b; };

	// Reads the M, L, H, V, C and Z commands of an SVG path.
	Glyph ParsePath(const char* path, double boxWidth, double boxHeight, double width)
	{
		Glyph glyph;
		const double scale = width / boxWidth;
		double x{}, y{};
		char command{};
		const auto number = [&]
		{
			while (*path == ' ' || *path == ',') { ++path; }
			char* end{};
			const double value = std::strtod(path, &end);
			path = end == path ? path + 1 : end;
			return value;
		};
		const auto add = [&](double px, double py)
		{
			glyph.contours.back().push_back({ (px - boxWidth / 2) * scale, (py - boxHeight / 2) * scale });
		};
		for (;;)
		{
			while (*path == ' ') { ++path; }
			if (!*path) { break; }
			if (*path >= 'A' && *path <= 'Z') { command = *path++; }
			if (command == 'Z') { continue; }
			if (command == 'C')
			{
				double v[6];
				for (auto& value : v) { value = number(); }
				for (int i = 1; i <= 6; ++i)
				{
					const double t = i / 6., m = 1 - t;
					add(
						m * m * m * x + 3 * m * m * t * v[0] + 3 * m * t * t * v[2] + t * t * t * v[4],
						m * m * m * y + 3 * m * m * t * v[1] + 3 * m * t * t * v[3] + t * t * t * v[5]
					);
				}
				x = v[4];
				y = v[5];
				continue;
			}
			if (command == 'H') { x = number(); }
			else if (command == 'V') { y = number(); }
			else { x = number(); y = number(); }
			if (command == 'M')
			{
				glyph.contours.emplace_back();
				command = 'L';
			}
			add(x, y);
		}
		return glyph;
	}

	bool Contains(const Glyph& glyph, double x, double y)
	{
		int winding{};
		for (const auto& contour : glyph.contours)
		{
			for (size_t i = 0; i < contour.size(); ++i)
			{
				const auto& a = contour[i];
				const auto& b = contour[(i + 1) % contour.size()];
				if ((a.y <= y) != (b.y <= y) && (b.x - a.x) * (y - a.y) / (b.y - a.y) + a.x > x)
				{
					winding += b.y > a.y ? 1 : -1;
				}
			}
		}
		return winding != 0;
	}

	// One button, centred in a square cell, as premultiplied BGRA. Same colours, light and glyphs as the Zen theme.
	void DrawDot(BYTE* pixels, int stride, int size, double scale, Role role, State state)
	{
		static const Glyph glyphs[RoleCount]
		{
			ParsePath("M0 0L7.3 0L7.3 1.8L0 1.8Z", 7.3, 1.8, 7.3),
			ParsePath("M3.53068 0.433838L15.0933 12.0409C15.0933 12.0409 15.0658 5.35028 15.0658 4.01784C15.0658 1.32095 14.1813 0.433838 11.5378 0.433838C10.6462 0.433838 3.53068 0.433838 3.53068 0.433838ZM12.4409 15.5378L0.87735 3.93073C0.87735 3.93073 0.905794 10.6214 0.905794 11.9538C0.905794 14.6507 1.79024 15.5378 4.43291 15.5378C5.32535 15.5378 12.4409 15.5378 12.4409 15.5378Z", 16, 16, 7),
			ParsePath("M15.7522 4.44381L11.1543 9.04165L15.7494 13.6368C16.0898 13.9771 16.078 14.5407 15.724 14.8947L13.8907 16.728C13.5358 17.0829 12.9731 17.0938 12.6328 16.7534L8.03766 12.1583L3.44437 16.7507C3.10402 17.091 2.54132 17.0801 2.18645 16.7253L0.273257 14.8121C-0.0807018 14.4572 -0.0925004 13.8945 0.247845 13.5542L4.84024 8.96087L0.32499 4.44653C-0.0153555 4.10619 -0.00355681 3.54258 0.350402 3.18862L2.18373 1.35529C2.53859 1.00042 3.1013 0.989533 3.44164 1.32988L7.95689 5.84422L12.5556 1.24638C12.8951 0.906035 13.4587 0.917833 13.8126 1.27179L15.7267 3.18589C16.0807 3.53985 16.0925 4.10346 15.7522 4.44381Z", 16, 18, 6.5),
			ParsePath("M8.7 7.3V1.2L14.8 7.3ZM7.3 8.7V14.8L1.2 8.7Z", 16, 16, 10.5)
		};
		static constexpr Color c_base[]{ { 252, 181, 0 }, { 2, 189, 0 }, { 245, 82, 73 }, { 128, 128, 128 } };
		static constexpr Color c_light[]{ { 255, 207, 48 }, { 82, 198, 59 }, { 241, 106, 98 }, { 150, 150, 150 } };
		static constexpr Color c_rim[]{ { 255, 251, 124 }, { 176, 250, 146 }, { 255, 194, 186 }, { 190, 190, 190 } };
		static constexpr Color c_ink[]{ { 0x6b, 0x3d, 0 }, { 0, 0x4d, 0 }, { 0x5c, 0x0a, 0x05 } };

		const UINT hue = role == Restore ? static_cast<UINT>(Maximize) : role;
		const UINT paint = state == Disabled ? 3 : hue;
		const bool showGlyph = state == Hot || state == Pressed;
		const double k = scale * (state == Hot ? 1.2 : state == Pressed ? 1.1 : 1.);
		const auto clamp = [](double value) { return std::clamp(value, 0., 1.); };
		constexpr int samples{ 5 };

		for (int y = 0; y < size; ++y)
		{
			for (int x = 0; x < size; ++x)
			{
				const double u = (x + .5 - size / 2.) / k, v = (y + .5 - size / 2.) / k, distance = std::hypot(u, v);
				const double cover = clamp((c_dotRadius - distance) * k + .5);
				const double shadow = .175 * std::erfc((distance - c_dotRadius) / .354);
				const double glow = showGlyph ? .11 * std::erfc((distance - c_dotRadius) / 2.83) : 0.;
				const double light = clamp((8.79 - std::hypot(u, v - 5.32)) / 6.24);
				const double rimTop = clamp((std::hypot(u, v - 1.1) - 7.1) / .6 + .5);
				const double rimBottom = clamp((std::hypot(u, v + 1.1) - 7.1) / .6 + .5);
				double ink{};
				if (showGlyph && cover > 0.)
				{
					for (int i = 0; i < samples * samples; ++i)
					{
						ink += Contains(
							glyphs[role],
							(x + (i % samples + .5) / samples - size / 2.) / k,
							(y + (i / samples + .5) / samples - size / 2.) / k
						);
					}
					ink /= samples * samples;
				}

				const double around = glow + shadow * (1 - glow);
				const double alpha = cover + around * (1 - cover);
				const auto channel = [&](double Color::* c)
				{
					double value = c_base[paint].*c;
					value += (c_light[paint].*c - value) * light;
					value += (c_rim[paint].*c - value) * rimTop;
					value += (c_rim[paint].*c - value) * rimBottom;
					if (state == Pressed) { value += (255 - value) * .12; }
					value += (c_ink[hue].*c - value) * ink;
					const double premultiplied = value * cover + c_base[paint].*c * glow * (1 - shadow) * (1 - cover);
					return static_cast<BYTE>(std::min(alpha * 255, premultiplied) + .5);
				};
				BYTE* pixel = pixels + static_cast<size_t>(y) * stride + static_cast<size_t>(x) * 4;
				pixel[0] = channel(&Color::b);
				pixel[1] = channel(&Color::g);
				pixel[2] = channel(&Color::r);
				pixel[3] = static_cast<BYTE>(alpha * 255 + .5);
			}
		}
	}
}

bool MacButtonHandler::Wanted()
{
	if (!GlassEngine::GetDwordFromRegistry(L"SmoothMacButtons", 0))
	{
		return false;
	}
	// High contrast has its own button colours.
	HIGHCONTRASTW contrast{ sizeof(contrast) };
	return !(SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) && (contrast.dwFlags & HCF_HIGHCONTRASTON));
}

// 1 in the registry: while Smooth has its buttons on. 2: always.
bool MacButtonHandler::ReadEnabled()
{
	return Wanted() && (GlassEngine::GetDwordFromRegistry(L"SmoothMacButtons", 0) == 2 || FindWindowW(c_smoothClass, nullptr));
}

void MacButtonHandler::SetEnabled(bool enabled)
{
	g_enabled = enabled;
	const HWND window = GlassEngine::GetDwmNotificationWindow();
	if (enabled)
	{
		if (Pins::Available())
		{
			LOG_IF_WIN32_BOOL_FALSE(SetPropW(window, Pins::c_supportedProperty, reinterpret_cast<HANDLE>(GetTickCount64() | 1)));
		}
		LOG_IF_WIN32_BOOL_FALSE(SetPropW(window, c_nativeProperty, reinterpret_cast<HANDLE>(1)));
	}
	else
	{
		Pins::Clear();
		if (window)
		{
			RemovePropW(window, c_nativeProperty);
			RemovePropW(window, Pins::c_supportedProperty);
		}
	}
}

// Tool windows have a small close button of their own.
bool MacButtonHandler::Applies(const uDWM::CTopLevelWindow* window)
{
	return g_enabled && window && window->GetData() && !window->IsToolWindow();
}

const MacButtonHandler::Picture& MacButtonHandler::GetPicture(UINT dpi)
{
	auto& picture = g_pictures[dpi];
	if (picture.pixels.empty())
	{
		const double scale = dpi / 96.;
		picture.cell = static_cast<int>(std::lround(c_cellSize * scale));
		// Clear pixels between the cells, and a clear strip at the bottom for the blank button background.
		const int step = picture.cell + 2;
		picture.width = step * static_cast<int>(RoleCount);
		picture.height = step * static_cast<int>(StateCount) + 8;
		const int stride = picture.width * 4;
		std::vector<BYTE> pixels(static_cast<size_t>(stride) * picture.height);
		for (UINT role = 0; role < RoleCount; ++role)
		{
			for (UINT state = 0; state < StateCount; ++state)
			{
				Drawing::DrawDot(
					pixels.data() + static_cast<size_t>(step) * state * stride + static_cast<size_t>(step) * role * 4,
					stride, picture.cell, scale, static_cast<Role>(role), static_cast<State>(state)
				);
			}
		}
		picture.pixels = std::move(pixels);
	}
	return picture;
}

HRESULT MacButtonHandler::CreateButtonSet(const Picture& picture, ButtonSet& set)
{
	const auto factory = uDWM::CDesktopManager::GetInstance()->GetWICFactory();
	RETURN_HR_IF_NULL(E_UNEXPECTED, factory);

	winrt::com_ptr<IWICBitmap> bitmap;
	RETURN_IF_FAILED(factory->CreateBitmapFromMemory(
		picture.width, picture.height, GUID_WICPixelFormat32bppPBGRA, picture.width * 4,
		static_cast<UINT>(picture.pixels.size()), const_cast<BYTE*>(picture.pixels.data()), bitmap.put()
	));

	ButtonSet created;
	const MARGINS margins{};
	RETURN_IF_FAILED(uDWM::Symbol_CBitmapSource_CreateFromBitmap(bitmap.get(), &margins, created.atlas.put()));

	const int step = picture.cell + 2;
	const RECT blank{ 2, picture.height - 6, 6, picture.height - 2 };
	RETURN_IF_FAILED(uDWM::Symbol_CBitmapSource_CreateClip(created.atlas.get(), &blank, &margins, created.blank.put()));
	for (int role = 0; role < static_cast<int>(RoleCount); ++role)
	{
		for (int state = 0; state < static_cast<int>(StateCount); ++state)
		{
			const RECT cell{ step * role, step * state, step * role + picture.cell, step * state + picture.cell };
			RETURN_IF_FAILED(uDWM::Symbol_CBitmapSource_CreateClip(created.atlas.get(), &cell, &margins, created.dots[role][state].put()));
		}
	}
	set = std::move(created);
	return S_OK;
}

MacButtonHandler::ButtonSet* MacButtonHandler::GetButtonSet(UINT dpi)
{
	const auto [it, inserted] = g_sets.try_emplace(dpi);
	if (inserted)
	{
		// A failed scale keeps an empty set, so Windows' own buttons stay and it is not tried again for every window.
		LOG_IF_FAILED(CreateButtonSet(GetPicture(dpi), it->second));
	}
	return it->second.atlas ? &it->second : nullptr;
}

// Asks the button itself rather than a list of buttons, so clones for live previews are found and nothing can go stale.
bool MacButtonHandler::IsMacButton(uDWM::CButton* button)
{
	const auto image = *button->GetFirstAtlasImage();
	const auto background = image ? uDWM::CAtlasedImage_GetBitmapSource.read(image) : nullptr;
	return background && std::ranges::any_of(g_sets, [&](const auto& entry) { return entry.second.blank.get() == background; });
}

HRESULT MacButtonHandler::MyCTopLevelWindow_UpdateButtonVisuals(
	uDWM::CTopLevelWindow* This,
	const uDWM::CTopLevelWindow::WindowFrame* windowFrame
)
{
	const auto previous = std::exchange(g_updatingWindow, This);
	const auto hr = g_CTopLevelWindow_UpdateButtonVisuals_Org(This, windowFrame);
	g_updatingWindow = previous;
	return hr;
}

// Replaces the arguments instead of calling SetVisualStates again: it compares them with what the button already has,
// and two different calls in a row would redraw the button every time.
HRESULT MacButtonHandler::MyCButton_SetVisualStates(
	uDWM::CButton* This,
	const uDWM::CBitmapSourceArray* buttonArray,
	const uDWM::CBitmapSourceArray* glyphArray,
	float opacity
)
{
	const auto window = g_updatingWindow;
	if (Applies(window))
	{
		std::optional<Role> role;
		if (This == window->GetButton(1)) { role = Minimize; }
		else if (This == window->GetButton(2)) { role = window->IsWindowMaximized() ? Restore : Maximize; }
		else if (This == window->GetButton(3)) { role = Close; }

		if (const auto set = role ? GetButtonSet(window->GetData()->GetWindowDPI()) : nullptr)
		{
			// The callee copies the pointers and takes its own references.
			std::array<uDWM::CBitmapSource*, StateCount> backgrounds;
			std::array<uDWM::CBitmapSource*, StateCount> dots;
			for (UINT state = 0; state < StateCount; ++state)
			{
				backgrounds[state] = set->blank.get();
				dots[state] = set->dots[*role][state].get();
			}
			const auto wrap = [](auto& items)
			{
				uDWM::CBitmapSourceArray array{};
				array.data = items.data();
				array.initialAllocation = items.data();
				array.allocSize = array.capacity = array.count = static_cast<UINT>(items.size());
				return array;
			};
			const auto macBackgrounds = wrap(backgrounds);
			const auto macDots = wrap(dots);
			// Windows fades the glyphs of inactive windows; these keep their colours.
			return g_CButton_SetVisualStates_Org(This, &macBackgrounds, &macDots, 1.f);
		}
	}
	return g_CButton_SetVisualStates_Org(This, buttonArray, glyphArray, opacity);
}

// At rest, DWM hands a button's image to the parent, which draws it from the theme's bitmap together with the frame.
// Ours come from another bitmap, so the button keeps its image, as Windows itself does while the pointer is over it.
HRESULT MacButtonHandler::MyCButton_RedrawVisual(uDWM::CButton* This)
{
	const auto hr = g_CButton_RedrawVisual_Org(This);
	if (FAILED(hr) || !IsMacButton(This))
	{
		return hr;
	}
	Motion::Heal(This);
	const auto image = *This->GetFirstAtlasImage();
	const auto parent = image->GetParent();
	if (parent == This)
	{
		return hr;
	}
	if (parent)
	{
		parent->RemoveAtlasImage(image);
	}
	RETURN_IF_FAILED(This->AddAtlasImage(image));
	uDWM::Symbol_CButton_UpdateAtlasPositionAndSize(This);
	return hr;
}

// DWM finds the button under the pointer with these same visuals, so the clickable areas move along.
HRESULT MacButtonHandler::MyCTopLevelWindow_UpdateNCAreaPositionsAndSizes(uDWM::CTopLevelWindow* This)
{
	const auto hr = g_CTopLevelWindow_UpdateNCAreaPositionsAndSizes_Org(This);
	Motion::OnLayout(This);
	Pins::OnLayout(This);
	const auto closeButton = This->GetButton(3);
	if (FAILED(hr) || !closeButton || !Applies(This))
	{
		return hr;
	}
	const UINT dpi = This->GetData()->GetWindowDPI();
	if (!GetButtonSet(dpi))
	{
		return hr;
	}
	const double scale = dpi / 96.;
	const auto spacing = static_cast<LONG>(std::lround(c_spacing * scale));
	int right = uDWM::CVisual_GetInsetFromParent.read(closeButton).cxRightWidth + static_cast<int>(std::lround(c_rightPadding * scale));
	for (const int index : { 3, 2, 1, 0 })
	{
		const auto button = This->GetButton(index);
		if (!button)
		{
			continue;
		}
		const SIZE size{ index == 0 ? button->GetWidth() : spacing, button->GetHeight() };
		auto inset = uDWM::CVisual_GetInsetFromParent.read(button);
		inset.cxRightWidth = right;
		button->SetSize(&size);
		button->SetInsetFromParent(inset);
		right += size.cx;
		if (index != 0)
		{
			Motion::Heal(button);
		}
	}
	return hr;
}

bool MacButtonHandler::Motion::Available()
{
	return uDWM::g_versionInfo.build == c_build && uDWM::g_versionInfo.revision == c_revision &&
		uDWM::Symbol_CTopLevelWindow3D_UpdateAnimatedResources && uDWM::Symbol_CTopLevelWindow3D_ReleaseSceneObjects &&
		uDWM::Symbol_AnimatedTransitionVisualWrapper_Construct && uDWM::Symbol_CSecondaryWindowRepresentation_GetRelativeWindowRect &&
		uDWM::Symbol_CSolidRectangleVisual_Create && uDWM::Symbol_CAtlasedRectsVisual_Create &&
		uDWM::Symbol_CAtlasedImage_Create && uDWM::Symbol_CAtlasedImage_SetBitmapSource &&
		uDWM::Symbol_CAtlasedImage_SetSize && uDWM::Symbol_CAtlasedImage_SetOffset &&
		uDWM::Symbol_CButton_UpdateCrossfade && uDWM::Symbol_CAtlasedImage_SetOpacity &&
		uDWM::Symbol_CVisual_SetOffset_Raw && uDWM::Symbol_CVisual_SetOpacity_Raw && uDWM::Symbol_CVisual_UpdateOpacity_Raw;
}

uDWM::CTopLevelWindow* MacButtonHandler::Motion::FindWindow(HWND hwnd)
{
	ULONG_PTR desktopID{ 0 };
	Util::GetDesktopID(1, &desktopID);
	const auto windowList = uDWM::CDesktopManager::GetInstance()->GetWindowList()->GetWindowListForDesktop(desktopID);
	for (auto i = windowList->Blink; i != windowList; i = i->Blink)
	{
		if (const auto data = reinterpret_cast<uDWM::CWindowData*>(i); data->GetHwnd() == hwnd)
		{
			return data->GetWindow();
		}
	}
	return nullptr;
}

std::optional<MacButtonHandler::Motion::Places> MacButtonHandler::Motion::Locate(uDWM::CWindowData* data)
{
	const auto window = data ? data->GetWindow() : nullptr;
	const HWND hwnd = data ? data->GetHwnd() : nullptr;
	if (!window || !hwnd)
	{
		return std::nullopt;
	}
	Places places;
	places.dpi = data->GetWindowDPI();
	const auto set = GetButtonSet(places.dpi);
	if (!set)
	{
		return std::nullopt;
	}
	places.cell = GetPicture(places.dpi).cell;
	places.maximized = window->IsWindowMaximized();
	const RECT& position = data->GetWindowRect();
	const LONG width = places.width = position.right - position.left;

	if (Applies(window))
	{
		const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE));
		for (UINT i = 0; i < c_dotCount; ++i)
		{
			const auto button = window->GetButton(static_cast<int>(i) + 1);
			if (!button || !IsMacButton(button) || button->GetWidth() <= 0 || button->GetHeight() <= 0 || button->IsRTLMirrored())
			{
				continue;
			}
			const POINT offset = button->GetLocalToParentVisualOffset(window);
			places.dots[i] = { offset.x + (button->GetWidth() - places.cell) / 2, offset.y + (button->GetHeight() - places.cell) / 2 };
			places.shown[i] = true;
			places.enabled[i] = i == Close || (style & (i == Minimize ? WS_MINIMIZEBOX : WS_MAXIMIZEBOX));
		}
		if (places.Anchor() >= 0)
		{
			places.native = true;
			return places;
		}
	}

	// Smooth may hear of a change before or after us, so it tells both places and the size decides which one counts.
	const auto property = [hwnd](PCWSTR name) { return reinterpret_cast<ULONGLONG>(GetPropW(hwnd, name)); };
	const ULONGLONG size = static_cast<ULONG>(width) | static_cast<ULONGLONG>(static_cast<ULONG>(position.bottom - position.top)) << 32;
	auto place = property(c_placeProperty);
	if (const auto maximizedSize = property(c_maximizedSizeProperty); maximizedSize && (maximizedSize == size || !place))
	{
		place = property(c_maximizedPlaceProperty);
	}
	const UINT there = static_cast<UINT>(place >> 56) & 7, usable = static_cast<UINT>(place >> 59) & 7;
	if (!(place >> 63) || !there)
	{
		return std::nullopt;
	}
	const LONG fromRight = static_cast<short>(place & 0xFFFF), fromTop = static_cast<short>(place >> 16 & 0xFFFF);
	// Right after the window changed Smooth may still go by the old size.
	if (fromRight <= 0 || fromRight >= width || fromTop <= 0 || fromTop >= position.bottom - position.top)
	{
		return std::nullopt;
	}
	// DWM may still go by the scale the window was created with. Smooth draws by the one it has now.
	if (const UINT dpi = GetDpiForWindow(hwnd); dpi && dpi != places.dpi && GetButtonSet(dpi))
	{
		places.dpi = dpi;
		places.cell = GetPicture(dpi).cell;
	}
	int step{};
	for (int i = c_dotCount - 1; i >= 0; --i)
	{
		if (there & 1 << i)
		{
			places.shown[i] = true;
			places.enabled[i] = (usable & 1 << i) != 0;
			places.dots[i] = {
				width - fromRight - static_cast<LONG>(std::lround(c_spacing * places.dpi / 96. * step++)) - places.cell / 2,
				fromTop - places.cell / 2
			};
		}
	}
	// A solid rectangle takes amounts of light, not the values of a picture: 18 of 255 would come out as 75.
	const auto channel = [&](int shift)
	{
		const double value = static_cast<double>(place >> shift & 0xFF) / 255.;
		return static_cast<float>(value <= .04045 ? value / 12.92 : std::pow((value + .055) / 1.055, 2.4));
	};
	places.color = { channel(48), channel(40), channel(32), 1.f };
	return places;
}

// Sent to the compositor at once: the picture for the animation is taken before the next pass over the visuals.
void MacButtonHandler::Motion::SetNativeDots(uDWM::CTopLevelWindow* window, bool visible)
{
	for (UINT i = 0; i < c_dotCount; ++i)
	{
		if (const auto button = window ? window->GetButton(static_cast<int>(i) + 1) : nullptr)
		{
			uDWM::Symbol_CVisual_SetOpacity_Raw(button, visible ? 1. : 0.);
			LOG_IF_FAILED(uDWM::Symbol_CVisual_UpdateOpacity_Raw(button));
		}
	}
}

// The window still looks and lies as before.
void MacButtonHandler::Motion::Begin(uDWM::CTopLevelWindow3D* owner)
{
	const auto data = owner->GetWindowData();
	// Pinned dots are in the picture. Smooth turns the animations of these windows off.
	if (data && Pins::Has(data->GetHwnd()))
	{
		return;
	}
	const auto places = Locate(data);
	if (!places)
	{
		return;
	}
	End(owner);
	auto& entry = g_entries[owner];
	entry.hwnd = data->GetHwnd();
	entry.since = GetTickCount64();
	const RECT& position = data->GetWindowRect();
	const POINT dot = places->dots[places->Anchor()];
	entry.oldDot = POINT{ position.left + dot.x, position.top + dot.y };
	entry.oldPlaces = places;
	Log(L"begin %p native=%d max=%d window=%ld,%ld,%ld,%ld dot=%ld,%ld lock=%d", static_cast<void*>(entry.hwnd), places->native, places->maximized,
		position.left, position.top, position.right, position.bottom, entry.oldDot->x, entry.oldDot->y,
		static_cast<DWORD>(reinterpret_cast<ULONG_PTR>(uDWM::CDesktopManager::s_csDwmInstance->OwningThread)) == GetCurrentThreadId());
	if (places->native)
	{
		entry.hidden = true;
		SetNativeDots(data->GetWindow(), false);
	}
	else if (FAILED_LOG(UpdatePatch(data->GetWindow(), entry, *places)))
	{
		return;
	}
	// The animation starts with the next frame. The picture is only taken of a part of the window, so dots next to
	// that part are seen in this frame, but not in the picture.
	if (SUCCEEDED_LOG(CreateDots(data->GetWindow(), *places, entry.standIn)))
	{
		const POINT offset{ dot.x + places->cell - static_cast<LONG>(entry.standIn->GetWidth()), dot.y };
		uDWM::Symbol_CVisual_SetOffset_Raw(entry.standIn.get(), &offset);
		LOG_IF_FAILED(entry.standIn->MoveToFront(false));
	}
	using RenderRecursive = HRESULT (*)(uDWM::CVisual*);
	for (const auto visual : { entry.patch.get(), static_cast<uDWM::CVisual*>(entry.standIn.get()) })
	{
		if (visual)
		{
			LOG_IF_FAILED(Field<RenderRecursive*>(visual, 0)[c_renderRecursive](visual));
		}
	}
}

void MacButtonHandler::Motion::TakeOut(uDWM::CVisual* visual)
{
	// A window that is destroyed takes itself out of its children.
	if (const auto parent = visual ? Field<uDWM::CVisual*>(visual, c_parent) : nullptr)
	{
		LOG_IF_FAILED(parent->GetVisualCollection()->Remove(visual));
	}
}

// The window goes back to how it looks without an animation.
void MacButtonHandler::Motion::Restore(uDWM::CTopLevelWindow* window, Entry& entry)
{
	TakeOut(std::exchange(entry.standIn, nullptr).get());
	TakeOut(std::exchange(entry.patch, nullptr).get());
	if (std::exchange(entry.hidden, false))
	{
		SetNativeDots(window, true);
	}
}

// Windows lays the title bar out twice: right before the first frame of the animation, and right after it for the new
// size. Sometimes it leaves the animation out. Then the second time comes without a frame, and the native dots have to
// be back at once.
void MacButtonHandler::Motion::OnLayout(uDWM::CTopLevelWindow* window)
{
	for (auto& [owner, entry] : g_entries)
	{
		if (!entry.tracking && window->GetData() && window->GetData()->GetHwnd() == entry.hwnd)
		{
			++entry.layouts;
			Log(L"layout %p %d", static_cast<void*>(entry.hwnd), entry.layouts);
			if (entry.layouts == 2)
			{
				Restore(window, entry);
			}
		}
	}
}

HRESULT MacButtonHandler::Motion::CreateDots(uDWM::CVisual* parent, const Places& places, winrt::com_ptr<uDWM::CAtlasedRectsVisual>& dots)
{
	const auto set = GetButtonSet(places.dpi);
	RETURN_HR_IF_NULL(E_UNEXPECTED, set);
	winrt::com_ptr<uDWM::CAtlasedRectsVisual> visual;
	RETURN_IF_FAILED(uDWM::Symbol_CAtlasedRectsVisual_Create(visual.put()));
	const POINT anchor = places.dots[places.Anchor()];
	int left{ anchor.x };
	for (UINT i = 0; i < c_dotCount; ++i)
	{
		if (places.shown[i]) { left = std::min<int>(left, places.dots[i].x); }
	}
	for (UINT i = 0; i < c_dotCount; ++i)
	{
		if (!places.shown[i])
		{
			continue;
		}
		winrt::com_ptr<uDWM::CAtlasedImage> image;
		RETURN_IF_FAILED(uDWM::Symbol_CAtlasedImage_Create(image.put()));
		const SIZE size{ places.cell, places.cell };
		const POINT offset{ places.dots[i].x - left, 0 };
		uDWM::Symbol_CAtlasedImage_SetBitmapSource(image.get(), set->dots[i][places.enabled[i] ? Normal : Disabled].get());
		uDWM::Symbol_CAtlasedImage_SetSize(image.get(), &size);
		uDWM::Symbol_CAtlasedImage_SetOffset(image.get(), &offset);
		RETURN_IF_FAILED(visual->AddAtlasImage(image.get()));
	}
	const SIZE size{ anchor.x - left + places.cell, places.cell };
	visual->SetSize(&size);
	RETURN_IF_FAILED(parent->GetVisualCollection()->InsertRelative(visual.get(), nullptr, false, false));
	dots = std::move(visual);
	return S_OK;
}

// In the window itself, so whatever Windows does with the pictures of it, it does with the patch as well.
HRESULT MacButtonHandler::Motion::UpdatePatch(uDWM::CTopLevelWindow* window, Entry& entry, const Places& places)
{
	const auto content = window ? Field<uDWM::CVisual*>(window, c_content) : nullptr;
	RETURN_HR_IF_NULL(E_UNEXPECTED, content);
	if (!entry.patch)
	{
		winrt::com_ptr<uDWM::CVisual> visual;
		RETURN_IF_FAILED(uDWM::Symbol_CSolidRectangleVisual_Create(visual.put()));
		Field<D2D1_COLOR_F>(visual.get(), c_solidColor) = places.color;
		RETURN_IF_FAILED(content->GetVisualCollection()->InsertRelative(visual.get(), nullptr, false, false));
		entry.patch = std::move(visual);
		LOG_IF_FAILED(entry.patch->MoveToFront(false));
	}
	const POINT offset = content->GetLocalToParentVisualOffset(window);
	RECT area = places.Area();
	OffsetRect(&area, -offset.x, -offset.y);
	auto& current = Field<RECT>(entry.patch.get(), c_solidRect);
	if (!EqualRect(&current, &area))
	{
		current = area;
		entry.patch->SetDirtyFlags(c_solidDirty);
	}
	return S_OK;
}

// Runs for every frame of the animation, right after DWM calculated how the picture is stretched in it.
HRESULT MacButtonHandler::Motion::Track(uDWM::CTopLevelWindow3D* owner)
{
	const auto data = owner->GetWindowData();
	const auto representation = owner->GetSecondaryWindowRepresentation();
	if (!data || !representation || !Field<bool>(owner, c_movesBetweenRects) || Pins::Has(data->GetHwnd()))
	{
		End(owner);
		return S_FALSE;
	}
	if (const auto it = g_entries.find(owner); it != g_entries.end() && it->second.hwnd != data->GetHwnd())
	{
		End(owner);
	}
	auto places = Locate(data);
	const auto it = g_entries.find(owner);
	if (!places)
	{
		if (it == g_entries.end() || !it->second.oldPlaces)
		{
			return S_FALSE;
		}
		// As far from the right edge as before.
		const RECT& position = data->GetWindowRect();
		places = it->second.oldPlaces;
		for (auto& dot : places->dots)
		{
			dot.x += position.right - position.left - places->width;
		}
		places->width = position.right - position.left;
	}
	auto& entry = it == g_entries.end() ? g_entries[owner] : it->second;
	if (entry.failed)
	{
		return S_FALSE;
	}
	entry.hwnd = data->GetHwnd();
	entry.since = GetTickCount64();

	// Windows sets the animation up with the picture of the first frame. Later the part of a maximized window that hangs
	// over the screen is cut off, which doesn't move anything.
	if (!entry.tracking)
	{
		uDWM::Symbol_CSecondaryWindowRepresentation_GetRelativeWindowRect(representation, &entry.picture);
	}
	const RECT& picture = entry.picture;
	const LONG width = picture.right - picture.left, height = picture.bottom - picture.top;
	if (width <= 0 || height <= 0)
	{
		return S_FALSE;
	}
	// The same as in CTopLevelWindow3D::CreateTransformMatrix.
	const RECT& position = data->GetWindowRect();
	const double scaleX = Variable(owner, c_scaleX, 1.), scaleY = Variable(owner, c_scaleY, 1.);
	const double centerX = Field<float>(owner, c_center), centerY = Field<float>(owner, c_center + sizeof(float));
	const double right = position.left + picture.left + Variable(owner, c_moveX, 0.) + (centerX + (1. - centerX) * scaleX) * width;
	const double top = position.top + picture.top + Variable(owner, c_moveY, 0.) + centerY * (1. - scaleY) * height;
	const POINT dot = places->dots[places->Anchor()];
	const double fromRight = picture.right - dot.x, fromTop = dot.y - picture.top;

	if (!entry.tracking)
	{
		entry.beginScaleX = scaleX;
		entry.beginScaleY = scaleY;
		entry.oldFromRight = entry.oldDot ? right - entry.oldDot->x : fromRight;
		entry.oldFromTop = entry.oldDot ? entry.oldDot->y - top : fromTop;
		if (places->native && !entry.hidden)
		{
			entry.hidden = true;
			SetNativeDots(data->GetWindow(), false);
		}
		RETURN_IF_FAILED(CreateDots(owner, *places, entry.dots));
		TakeOut(std::exchange(entry.standIn, nullptr).get());
		entry.tracking = true;
	}
	if (!places->native)
	{
		RETURN_IF_FAILED(UpdatePatch(data->GetWindow(), entry, *places));
	}

	const bool byWidth = std::abs(entry.beginScaleX - 1.) >= std::abs(entry.beginScaleY - 1.);
	const double begin = byWidth ? entry.beginScaleX : entry.beginScaleY, now = byWidth ? scaleX : scaleY;
	const double left = std::abs(begin - 1.) < .01 ? 0. : std::clamp((now - 1.) / (begin - 1.), 0., 1.);
	const double x = right - (fromRight + (entry.oldFromRight - fromRight) * left);
	const double y = top + fromTop + (entry.oldFromTop - fromTop) * left;

	const POINT offset{
		static_cast<LONG>(std::lround(x)) + places->cell - static_cast<LONG>(entry.dots->GetWidth()), static_cast<LONG>(std::lround(y))
	};
	uDWM::Symbol_CVisual_SetOffset_Raw(entry.dots.get(), &offset);
	Log(L"frame %p type=%d scale=%.3f,%.3f center=%.4f,%.4f right=%.1f top=%.1f dot=%.1f,%.1f real=%ld,%ld picture=%ld,%ld,%ld,%ld left=%.3f", static_cast<void*>(entry.hwnd),
		owner->GetAnimationType(), scaleX, scaleY, centerX, centerY, right, top, x, y, position.left + dot.x, position.top + dot.y,
		picture.left, picture.top, picture.right, picture.bottom, left);
	// The old picture is added after the first frame, on top.
	LOG_IF_FAILED(entry.dots->MoveToFront(false));
	return S_OK;
}

void MacButtonHandler::Motion::End(uDWM::CTopLevelWindow3D* owner)
{
	auto node = g_entries.extract(owner);
	if (node.empty())
	{
		return;
	}
	auto& entry = node.mapped();
	Log(L"end %p tracked=%d", static_cast<void*>(entry.hwnd), entry.tracking);
	// Only entries of a living owner have dots: ReleaseSceneObjects also runs when it is destroyed.
	if (entry.dots)
	{
		LOG_IF_FAILED(owner->GetVisualCollection()->Remove(entry.dots.get()));
	}
	Restore(entry.hidden ? FindWindow(entry.hwnd) : nullptr, entry);
}

// For windows that End could not find, because they went to another desktop meanwhile.
void MacButtonHandler::Motion::Heal(uDWM::CButton* button)
{
	if (!g_available)
	{
		return;
	}
	Sweep();
	if (g_entries.empty() && Field<double>(button, c_opacity) == 0.)
	{
		uDWM::Symbol_CVisual_SetOpacity_Raw(button, 1.);
	}
}

// Dots that were hidden for an animation that never came.
void MacButtonHandler::Motion::Sweep()
{
	const auto now = GetTickCount64();
	for (auto it = g_entries.begin(); it != g_entries.end();)
	{
		const auto owner = it->first;
		const bool forgotten = !it->second.tracking && now - it->second.since > c_forgottenAfter;
		++it;
		if (forgotten)
		{
			End(owner);
		}
	}
}

void MacButtonHandler::Motion::EndAll()
{
	while (!g_entries.empty())
	{
		End(g_entries.begin()->first);
	}
}

void MacButtonHandler::Pins::Remove(Pinned& pinned)
{
	Motion::TakeOut(std::exchange(pinned.dots, nullptr).get());
	for (auto& patch : pinned.patches)
	{
		Motion::TakeOut(std::exchange(patch, nullptr).get());
	}
}

// Nothing on the left and at the bottom, so DWM keeps them at the right edge when it lays them out.
void MacButtonHandler::Pins::Place(Pinned& pinned, HWND hwnd, const Motion::Places& places)
{
	const auto symbols = reinterpret_cast<ULONGLONG>(GetPropW(hwnd, c_symbolsProperty));
	const POINT anchor = places.dots[places.Anchor()];
	const int fromRight = places.width - anchor.x - places.cell;
	const auto pin = [](uDWM::CVisual* visual, int right, int top)
	{
		visual->SetInsetFromParent(MARGINS{ INT_MAX, right, top, INT_MAX });
	};
	pin(pinned.dots.get(), fromRight, anchor.y);
	const int half = static_cast<int>(symbols >> 48 & 0xFF), middle = fromRight + places.cell - places.cell / 2;
	for (UINT i = 0; i < Motion::c_dotCount; ++i)
	{
		if (pinned.patches[i])
		{
			pin(pinned.patches[i].get(), middle + static_cast<short>(symbols >> 16 * i & 0xFFFF) - half, anchor.y + places.cell / 2 - half);
		}
	}
}

HRESULT MacButtonHandler::Pins::Create(uDWM::CTopLevelWindow* window, HWND hwnd, const Motion::Places& places)
{
	const auto symbols = reinterpret_cast<ULONGLONG>(GetPropW(hwnd, c_symbolsProperty));
	const LONG half = static_cast<LONG>(symbols >> 48 & 0xFF);
	RETURN_HR_IF(E_INVALIDARG, !(symbols >> 63) || !half);

	Pinned created;
	created.window = window;
	auto undo = wil::scope_exit([&] { Remove(created); });
	const SIZE size{ half * 2, half * 2 };
	for (UINT i = 0; i < Motion::c_dotCount; ++i)
	{
		if (!places.shown[i])
		{
			continue;
		}
		winrt::com_ptr<uDWM::CVisual> patch;
		RETURN_IF_FAILED(uDWM::Symbol_CSolidRectangleVisual_Create(patch.put()));
		Motion::Field<D2D1_COLOR_F>(patch.get(), Motion::c_solidColor) = places.color;
		Motion::Field<RECT>(patch.get(), Motion::c_solidRect) = { 0, 0, size.cx, size.cy };
		patch->SetSize(&size);
		RETURN_IF_FAILED(window->GetVisualCollection()->InsertRelative(patch.get(), nullptr, false, false));
		created.patches[i] = std::move(patch);
		LOG_IF_FAILED(created.patches[i]->MoveToFront(false));
		created.patches[i]->SetDirtyFlags(Motion::c_solidDirty);
	}
	RETURN_IF_FAILED(Motion::CreateDots(window, places, created.dots));
	LOG_IF_FAILED(created.dots->MoveToFront(false));
	Place(created, hwnd, places);

	auto& pinned = g_pins[hwnd];
	Remove(pinned);
	pinned = std::move(created);
	undo.release();
	return S_OK;
}

// Makes the dots of a window what Smooth says on it.
bool MacButtonHandler::Pins::Refresh(HWND hwnd)
{
	for (auto it = g_pins.begin(); it != g_pins.end();)
	{
		it = IsWindow(it->first) ? std::next(it) : g_pins.erase(it);
	}
	const auto window = g_enabled && Available() && GetPropW(hwnd, c_symbolsProperty) ? Motion::FindWindow(hwnd) : nullptr;
	const auto places = window ? Motion::Locate(window->GetData()) : std::nullopt;
	if (places && !places->native && places->Anchor() >= 0 && SUCCEEDED_LOG(Create(window, hwnd, *places)))
	{
		Motion::Log(L"pin %p width=%d of %ld maximized=%d", static_cast<void*>(hwnd), window->GetWidth(), places->width, places->maximized);
		return true;
	}
	if (const auto it = g_pins.find(hwnd); it != g_pins.end())
	{
		Remove(it->second);
		g_pins.erase(it);
	}
	return false;
}

// When a window is maximized or restored, the title bar is laid out before Smooth hears of it.
void MacButtonHandler::Pins::OnLayout(uDWM::CTopLevelWindow* window)
{
	if (g_pins.empty() || !window->GetData())
	{
		return;
	}
	const auto it = g_pins.find(window->GetData()->GetHwnd());
	if (it == g_pins.end() || it->second.window != window || !it->second.dots)
	{
		return;
	}
	if (const auto places = Motion::Locate(window->GetData()); places && !places->native && places->Anchor() >= 0)
	{
		Place(it->second, it->first, *places);
	}
}

// DWM gives a window its new size here, but does not lay out what is in it again.
HRESULT MacButtonHandler::Pins::MyCTopLevelWindow_OnWindowSizeUpdated(uDWM::CTopLevelWindow* This)
{
	const auto hr = g_CTopLevelWindow_OnWindowSizeUpdated_Org(This);
	for (auto& [hwnd, pinned] : g_pins)
	{
		if (pinned.window != This || !pinned.dots)
		{
			continue;
		}
		for (const auto& patch : pinned.patches)
		{
			if (patch)
			{
				patch->SetDirtyFlags(c_layoutDirty);
			}
		}
		pinned.dots->SetDirtyFlags(c_layoutDirty);
	}
	return hr;
}

void MacButtonHandler::Pins::Clear()
{
	for (auto& [hwnd, pinned] : g_pins)
	{
		Remove(pinned);
	}
	g_pins.clear();
}

LRESULT MacButtonHandler::Pin(HWND hwnd)
{
	try
	{
		const auto lock = Motion::Lock();
		return Pins::Refresh(hwnd) ? static_cast<LRESULT>(c_pinRequest) : 0;
	}
	CATCH_LOG()
	return 0;
}

void* MacButtonHandler::Motion::MyAnimatedTransitionVisualWrapper_Construct(void* This, uDWM::CTopLevelWindow3D* window)
{
	try
	{
		if (const auto lock = TryLock(); lock && g_enabled && window)
		{
			Sweep();
			Begin(window);
		}
	}
	CATCH_LOG()
	return g_AnimatedTransitionVisualWrapper_Construct_Org(This, window);
}

HRESULT MacButtonHandler::Motion::MyCTopLevelWindow3D_UpdateAnimatedResources(uDWM::CTopLevelWindow3D* This)
{
	const auto hr = g_CTopLevelWindow3D_UpdateAnimatedResources_Org(This);
	if (const auto lock = TryLock(); lock && SUCCEEDED(hr) && g_enabled)
	{
		try
		{
			if (const auto trackHr = Track(This); FAILED(trackHr))
			{
				LOG_HR(trackHr);
				const HWND hwnd = This->GetWindowData() ? This->GetWindowData()->GetHwnd() : nullptr;
				End(This);
				// Not again for every frame of this animation.
				auto& entry = g_entries[This];
				entry.hwnd = hwnd;
				entry.failed = true;
			}
		}
		CATCH_LOG()
	}
	return hr;
}

void MacButtonHandler::Motion::MyCTopLevelWindow3D_ReleaseSceneObjects(uDWM::CTopLevelWindow3D* This)
{
	try
	{
		const auto lock = Lock();
		End(This);
	}
	CATCH_LOG()
	g_CTopLevelWindow3D_ReleaseSceneObjects_Org(This);
}

// Windows fades one picture out while the next fades in, so halfway a dot would let the title bar through.
// ComputeFadeValues would be the shorter way, but its callers expect it to leave rcx alone and crash with a detour on it.
void MacButtonHandler::Motion::MyCButton_UpdateCrossfade(uDWM::CButton* This)
{
	g_CButton_UpdateCrossfade_Org(This);
	const auto timeline = Field<BYTE*>(This, c_timeline);
	if (!timeline || timeline[c_timelineDone] || !IsMacButton(This))
	{
		return;
	}
	for (const auto image : { *This->GetFirstAtlasImage(), *This->GetSecondAtlasImage() })
	{
		if (const int opacity = image ? Field<int>(image, c_imageOpacity) : 0; opacity > 0 && opacity < 255)
		{
			uDWM::Symbol_CAtlasedImage_SetOpacity(image, std::min(1.f, static_cast<float>(opacity) * 2.f / 255.f));
		}
	}
}

// 0x1000 lays the title bar out again, 0x10000 updates its pictures.
void MacButtonHandler::InvalidateAllWindows()
{
	ULONG_PTR desktopID{ 0 };
	Util::GetDesktopID(1, &desktopID);
	const auto windowList = uDWM::CDesktopManager::GetInstance()->GetWindowList()->GetWindowListForDesktop(desktopID);
	for (auto i = windowList->Blink; i != windowList; i = i->Blink)
	{
		if (const auto window = reinterpret_cast<uDWM::CWindowData*>(i)->GetWindow())
		{
			window->SetDirtyFlags(0x11000u);
		}
	}
}

void MacButtonHandler::Update([[maybe_unused]] GlassEngine::UpdateType type)
{
	if (!g_installed)
	{
		return;
	}
	const bool enabled = ReadEnabled();
	if (enabled != g_enabled)
	{
		Motion::EndAll();
		SetEnabled(enabled);
		InvalidateAllWindows();
	}
}

void MacButtonHandler::Prepare()
{
	// The functions are only known for the Windows builds this was checked on. Elsewhere the buttons stay as they are.
	g_installed = Wanted() &&
		uDWM::Symbol_CBitmapSource_CreateFromBitmap &&
		uDWM::Symbol_CBitmapSource_CreateClip &&
		uDWM::Symbol_CButton_SetVisualStates_Raw &&
		uDWM::Symbol_CButton_UpdateAtlasPositionAndSize;
	Motion::g_available = g_installed && Motion::Available();
	Motion::g_log = GlassEngine::GetDwordFromRegistry(L"SmoothMacButtonsLog", 0) != 0;
	if (g_installed)
	{
		for (const UINT dpi : { 96u, 144u, GetDpiForSystem() })
		{
			GetPicture(dpi);
		}
	}
}

void MacButtonHandler::ApplyHooks()
{
	if (!g_installed)
	{
		return;
	}
	HookHelper::ApplyInlineHooks(
		std::initializer_list<HookHelper::DetourInfo>
		{
			{ &g_CButton_SetVisualStates_Org },
			{ &g_CButton_RedrawVisual_Org },
			{ &g_CTopLevelWindow_UpdateButtonVisuals_Org },
			{ &g_CTopLevelWindow_UpdateNCAreaPositionsAndSizes_Org },
			{ &Motion::g_CTopLevelWindow3D_UpdateAnimatedResources_Org, Motion::g_available },
			{ &Motion::g_CTopLevelWindow3D_ReleaseSceneObjects_Org, Motion::g_available },
			{ &Motion::g_AnimatedTransitionVisualWrapper_Construct_Org, Motion::g_available },
			{ &Motion::g_CButton_UpdateCrossfade_Org, Motion::g_available },
			{ &Pins::g_CTopLevelWindow_OnWindowSizeUpdated_Org, Pins::Available() }
		}
	);
}

// Called with the DWM lock held.
void MacButtonHandler::Startup()
{
	ApplyHooks();
	if (g_installed)
	{
		SetEnabled(ReadEnabled());
		InvalidateAllWindows();
	}
}

void MacButtonHandler::Shutdown()
{
	ApplyHooks();
}

// Called with the DWM lock held, after the hooks are gone: Windows puts its own pictures and layout back.
void MacButtonHandler::Cleanup()
{
	if (std::exchange(g_installed, false))
	{
		Motion::EndAll();
		SetEnabled(false);
		InvalidateAllWindows();
	}
	g_sets.clear();
	g_pictures.clear();
}
