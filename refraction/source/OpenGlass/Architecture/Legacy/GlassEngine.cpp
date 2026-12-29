#include "pch.h"
#include "Shared.hpp"
#include "GlassEngine.hpp"
#include "CaptionTextHandler.hpp"
#include "CaptionMetricsTweaker.hpp"
#include "ButtonGlowHandler.hpp"
#include "GlassKernel.hpp"
#include "AccentOverrider.hpp"
#include "GlassFrameHandler.hpp"
#include "GlassFrameDemodernizer.hpp"
#include "GlassFrameEnhancer.hpp"
#include "GlassReflectionHandler.hpp"
#include "WindowMotionHandler.hpp"
#include "GlassRenderer.hpp"
#include "GlassIntegrity.hpp"
#include "MacButtonHandler.hpp"
#include "CustomThemeAtlasLoader.hpp"
#include "GlassService.hpp"
#include "SystemSettings.hpp"
#include "SmoothGlass.hpp"

using namespace OpenGlass;
namespace OpenGlass::GlassEngine
{
	wil::unique_hkey g_dwmKey{ nullptr };
	wil::unique_hkey g_machineDwmKey{ nullptr };
	wil::unique_hkey g_personalizeKey{ nullptr };
	HWND g_notificationWindow{ nullptr };
}

HKEY GlassEngine::GetDwmKey()
{
	return g_dwmKey.get();
}

HKEY GlassEngine::GetMachineDwmKey()
{
	return g_machineDwmKey.get();
}

HKEY GlassEngine::GetPersonalizeKey()
{
	return g_personalizeKey.get();
}

void GlassEngine::LoadRegistry(bool redrawNow)
{
	UnloadRegistry();

	GlassService::RequestBuffer content{ GlassService::RequestType::OpenUserRegistry };
	const auto hr = GlassService::SendRequest(content);
	if (SUCCEEDED(hr))
	{
		if (content.dwmKey)
		{
			g_dwmKey.reset(content.dwmKey);
		}
		if (content.personalizeKey)
		{
			g_personalizeKey.reset(content.personalizeKey);
		}
		Update(UpdateType::All, redrawNow);
	}
}
void GlassEngine::UnloadRegistry()
{
	g_dwmKey.reset();
	LOG_IF_FAILED(wil::reg::open_unique_key_nothrow(HKEY_LOCAL_MACHINE, DwmSettings::g_keyPath, g_machineDwmKey));
	LOG_IF_FAILED(wil::reg::open_unique_key_nothrow(HKEY_LOCAL_MACHINE, Util::g_personalizeKeyPath, g_personalizeKey));
}

void GlassEngine::SetDwmNotificationWindow(HWND hWnd)
{
	g_notificationWindow = hWnd;
}

HWND GlassEngine::GetDwmNotificationWindow()
{
	return g_notificationWindow;
}

void GlassEngine::Update(UpdateType type, bool redrawNow)
{
	{
		const auto lock = wil::EnterCriticalSection(uDWM::CDesktopManager::s_csDwmInstance);
		GlassKernel::Update(type);
		GlassIntegrity::Update(type);
		GlassRenderer::Update(type);

		AccentOverrider::Update(type);
		MacButtonHandler::Update(type);
		if (redrawNow)
		{
			GlassKernel::RedrawAllTopLevelWindow(false);
		}
	}
	LOG_IF_FAILED(DwmFlush());
}

void GlassEngine::Startup()
{
	Shared::g_disabledHooks = GetDwordFromRegistry(L"DisabledHooks", 0);

	// wait for compositor thread to be idle before starting up,
	// to avoid racing with it and causing potential deadlock or other issues
	LOG_IF_FAILED(DwmFlush());
	MacButtonHandler::Prepare();

	HookHelper::GetHookRundown().Open();
	{
		HookHelper::HookTransaction transaction{ HookHelper::HookMode::Install };
		GlassKernel::Startup();
		GlassIntegrity::Startup();
		GlassRenderer::Startup();
		{
			const auto lock = wil::EnterCriticalSection(uDWM::CDesktopManager::s_csDwmInstance);
			AccentOverrider::Startup();
			MacButtonHandler::Startup();
			transaction.Commit();
			GlassKernel::RedrawAllTopLevelWindow(true);
		}
	}
}
// Smooth: nothing of other windows is touched, so there is no theme to reload. Tell Smooth that the glass works.
void GlassEngine::Activate()
{
	LOG_IF_WIN32_BOOL_FALSE(SetPropW(g_notificationWindow, SmoothGlass::ReadyProperty, reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(SmoothGlass::Version))));
}
void GlassEngine::Shutdown()
{
	RemovePropW(g_notificationWindow, SmoothGlass::ReadyProperty);
	HookHelper::GetHookRundown().BeginShutdown();
	LOG_IF_FAILED(DwmFlush());

	{
		HookHelper::HookTransaction transaction{ HookHelper::HookMode::Remove };
		MacButtonHandler::Shutdown();
		AccentOverrider::Shutdown();
		GlassRenderer::Shutdown();
		GlassIntegrity::Shutdown();
		GlassKernel::Shutdown();
		{
			const auto lock = wil::EnterCriticalSection(uDWM::CDesktopManager::s_csDwmInstance);
			transaction.Commit();
		}
	}

	HookHelper::GetHookRundown().WaitForDrain(std::chrono::seconds{ 1 });

	{
		const auto lock = wil::EnterCriticalSection(uDWM::CDesktopManager::s_csDwmInstance);
		AccentOverrider::Cleanup();
		MacButtonHandler::Cleanup();
	}


	{
		const auto lock = wil::EnterCriticalSection(uDWM::CDesktopManager::s_csDwmInstance);
		GlassKernel::RedrawAllTopLevelWindow(true);
		GlassRenderer::Cleanup();
		GlassIntegrity::Cleanup();
		GlassKernel::Cleanup();
	}
}
