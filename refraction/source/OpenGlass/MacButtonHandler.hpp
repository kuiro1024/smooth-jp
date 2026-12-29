#pragma once
#include "framework.hpp"
#include "cpprt.hpp"
#include "GlassEngine.hpp"

// Smooth: draws the caption buttons of standard title bars as round yellow, green and red buttons.
// Off unless the DWORD "SmoothMacButtons" is 1 when the service starts; while it is off, no function is hooked.
namespace OpenGlass::MacButtonHandler
{
	void Update(GlassEngine::UpdateType type);
	// Smooth sends WM_DWMCOLORIZATIONCOLORCHANGED with this as the color and a window: its pinned dots have changed.
	constexpr WPARAM c_pinRequest{ 0x534D4F54 };
	// Returns c_pinRequest if the window has pinned dots now. Takes the DWM lock.
	LRESULT Pin(HWND hwnd);
	// Draws the pictures for the usual scales. Call it before taking the DWM lock.
	void Prepare();
	void Startup();
	void Shutdown();
	void Cleanup();
}
