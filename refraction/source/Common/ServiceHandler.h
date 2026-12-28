#pragma once
#include <windef.h>

#ifdef OPENGLASS_EXPORTS
#define OPENGLASS_API __declspec(dllexport)
#else
#define OPENGLASS_API __declspec(dllimport)
#endif

#ifdef __cplusplus
constexpr PCWSTR c_serviceName = L"SmoothRefraction";
constexpr PCWSTR c_serviceDesc = L"Smooth refraction";
#else
#define SERVICE_NAME L"SmoothRefraction"
#define SERVICE_DESC L"Smooth refraction"
#endif

EXTERN_C OPENGLASS_API VOID WINAPI ServiceMain(
	DWORD dwNumServicesArgs,
	LPWSTR* lpServiceArgVectors
);
