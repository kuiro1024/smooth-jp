#include "pch.h"
#include "resource.h"
#include "Util.hpp"
#include "D3DGlassRealizer.hpp"
#include "PillGeometry.hpp"
#include "Shared.hpp"
#include "DxgiPrivates.hpp"
#include "BlurSettings.hpp"
#include <array>
#include <ShellScalingApi.h>
#pragma comment(lib, "Shcore.lib")

using namespace OpenGlass;

namespace OpenGlass
{
	constexpr int c_maxTriangle = 2048;

	[[nodiscard]] D3D11_RECT ToScissorRect(
		const D2D1_RECT_F& rc,
		LONG width,
		LONG height
	)
	{
		auto scissorRect = RectF::ToRectL(rc);
		scissorRect.left = std::max(scissorRect.left, 0l);
		scissorRect.top = std::max(scissorRect.top, 0l);
		scissorRect.right = std::min(scissorRect.right, width);
		scissorRect.bottom = std::min(scissorRect.bottom, height);

		return scissorRect;
	}

	// https://learn.microsoft.com/en-us/archive/msdn-magazine/2014/march/directx-factor-triangles-and-tessellation
	class CTessellationSink : public winrt::implements<CTessellationSink, ID2D1TessellationSink, winrt::non_agile, winrt::no_weak_ref>
	{
		std::vector<D2D1_TRIANGLE> m_triangles{};
	public:
		CTessellationSink() { m_triangles.reserve(32); }
		STDMETHOD_(void, AddTriangles)(_In_reads_(trianglesCount) CONST D2D1_TRIANGLE* triangles, UINT32 trianglesCount) override
		{
			const auto triangleViews = std::span{ triangles, trianglesCount };
			m_triangles.insert(m_triangles.end(), triangleViews.begin(), triangleViews.end());
		}
		STDMETHOD(Close)() override
		{
			return S_OK;
		}
		const std::vector<D2D1_TRIANGLE>& GetTriangles() const
		{
			return m_triangles;
		}
	};
}

// When frosted glass was last drawn. DWM has to redraw a wider margin around it, which would be a waste without any.
static std::atomic<ULONGLONG> s_frostAt{ 0 };

HRESULT CD3DGlassRealizer::CreateDeviceResources(ID3D11Device* device)
{
	std::span<const UCHAR> vsBytes{};
	RETURN_IF_FAILED(Util::GetResDataView(vsBytes, IDR_RCDATA_BLUR_VS));

	RETURN_IF_FAILED(
		device->CreateVertexShader(
			vsBytes.data(),
			vsBytes.size_bytes(),
			nullptr,
			m_vertexShader.put()
		)
	);

	D3D11_INPUT_ELEMENT_DESC layout[]
	{
		{ "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 3, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 48, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 4, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 64, D3D11_INPUT_PER_VERTEX_DATA, 0 },
	};
	UINT numElements{ ARRAYSIZE(layout) };

	RETURN_IF_FAILED(
		device->CreateInputLayout(
			layout,
			numElements,
			vsBytes.data(),
			vsBytes.size_bytes(),
			m_vertexLayout.put()
		)
	);

	std::span<const UCHAR> psBytesBlurH{};
	RETURN_IF_FAILED(Util::GetResDataView(psBytesBlurH, IDR_RCDATA_BLUR_PS_BLURH));

	RETURN_IF_FAILED(
		device->CreatePixelShader(
			psBytesBlurH.data(),
			psBytesBlurH.size_bytes(),
			nullptr,
			m_pixelShaderBlurH.put()
		)
	);

	std::span<const UCHAR> psBytesBlurV{};
	RETURN_IF_FAILED(Util::GetResDataView(psBytesBlurV, IDR_RCDATA_BLUR_PS_BLURV));

	RETURN_IF_FAILED(
		device->CreatePixelShader(
			psBytesBlurV.data(),
			psBytesBlurV.size_bytes(),
			nullptr,
			m_pixelShaderBlurV.put()
		)
	);

	std::span<const UCHAR> psBytesBlurV_Vista{};
	RETURN_IF_FAILED(Util::GetResDataView(psBytesBlurV_Vista, IDR_RCDATA_BLUR_PS_BLURV_VISTA));

	RETURN_IF_FAILED(
		device->CreatePixelShader(
			psBytesBlurV_Vista.data(),
			psBytesBlurV_Vista.size_bytes(),
			nullptr,
			m_pixelShaderBlurV_Vista.put()
		)
	);

	// Create small initial buffers (128) and grow dynamically on demand
	D3D11_BUFFER_DESC bd{};
	bd.Usage = D3D11_USAGE_DYNAMIC;
	bd.ByteWidth = static_cast<UINT>(sizeof(BlurVertex) * m_vertexCapacityBlur);
	bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
	bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	RETURN_IF_FAILED(device->CreateBuffer(&bd, nullptr, m_vertexBuffer.put()));

	// Compose buffers
	bd.Usage = D3D11_USAGE_DYNAMIC;
	bd.ByteWidth = static_cast<UINT>(sizeof(BlurVertex) * m_vertexCapacityCompose);
	bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
	bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	RETURN_IF_FAILED(device->CreateBuffer(&bd, nullptr, m_vertexBufferCompose.put()));

	bd.Usage = D3D11_USAGE_DYNAMIC;
	bd.ByteWidth = static_cast<UINT>(sizeof(WORD) * m_indexCapacityCompose);
	bd.BindFlags = D3D11_BIND_INDEX_BUFFER;
	bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	RETURN_IF_FAILED(device->CreateBuffer(&bd, nullptr, m_indexBufferCompose.put()));

	bd.Usage = D3D11_USAGE_DEFAULT;
	bd.ByteWidth = sizeof(CConstantBufferVS);
	bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	bd.CPUAccessFlags = 0;
	RETURN_IF_FAILED(device->CreateBuffer(&bd, nullptr, m_constantBufferVS.put()));

	bd = {};
	bd.Usage = D3D11_USAGE_DEFAULT;
	bd.ByteWidth = sizeof(CConstantBufferPS);
	bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	bd.CPUAccessFlags = 0;
	RETURN_IF_FAILED(device->CreateBuffer(&bd, nullptr, m_constantBufferPS.put()));

	D3D11_SAMPLER_DESC sampDesc{};
	// Win7 DWM uses D3D10_FILTER_MIN_MAG_MIP_LINEAR for the common blur sampler (index 4).
	// Using MIN_MAG_MIP_LINEAR here keeps behavior aligned (our textures are single-mip anyway).
	sampDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	// Clamp sampler (closer to Win7 DWM edge behavior)
	sampDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
	sampDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
	sampDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	sampDesc.ComparisonFunc = D3D11_COMPARISON_NEVER;
	sampDesc.MinLOD = 0;
	sampDesc.MaxLOD = D3D11_FLOAT32_MAX;
	RETURN_IF_FAILED(device->CreateSamplerState(&sampDesc, m_samplerLinearClamp.put()));

	D3D11_RASTERIZER_DESC rasterDesc{};
	// Match Win7 DWM 2D rasterizer (m_rgRasterizerStates[0] used by CHwSurfaceRenderTarget::Ensure2DState):
	// solid fill, no cull, scissor enabled, depth clip enabled.
	rasterDesc.FillMode = D3D11_FILL_SOLID;
	rasterDesc.CullMode = D3D11_CULL_NONE;
	rasterDesc.FrontCounterClockwise = FALSE;
	rasterDesc.DepthBias = 0;
	rasterDesc.DepthBiasClamp = 0.0f;
	rasterDesc.SlopeScaledDepthBias = 0.0f;
	rasterDesc.DepthClipEnable = TRUE;
	rasterDesc.ScissorEnable = TRUE;
	rasterDesc.MultisampleEnable = FALSE;
	rasterDesc.AntialiasedLineEnable = FALSE;
	RETURN_IF_FAILED(device->CreateRasterizerState(&rasterDesc, m_rasterizerStateScissor.put()));

	// Explicit opaque blend state (DWM frequently sets BlendModeType::Float with nullptr blend color,
	// so we avoid relying on implicit defaults / leftover state).
	D3D11_BLEND_DESC blendDesc{};
	blendDesc.AlphaToCoverageEnable = FALSE;
	blendDesc.IndependentBlendEnable = FALSE;
	blendDesc.RenderTarget[0].BlendEnable = FALSE;
	blendDesc.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
	blendDesc.RenderTarget[0].DestBlend = D3D11_BLEND_ZERO;
	blendDesc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
	blendDesc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
	blendDesc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
	blendDesc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
	blendDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
	RETURN_IF_FAILED(device->CreateBlendState(&blendDesc, m_blendStateOpaque.put()));

	// Pills: the shader returns premultiplied color faded by how much of the pixel lies inside
	// the rounded outline, so the corners keep what is already in the back buffer.
	blendDesc.RenderTarget[0].BlendEnable = TRUE;
	blendDesc.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
	blendDesc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
	RETURN_IF_FAILED(device->CreateBlendState(&blendDesc, m_blendStatePill.put()));

	return S_OK;
}

size_t CD3DGlassRealizer::GrowCapacity(size_t current, size_t required) const noexcept
{
	if (required <= current)
	{
		return current;
	}

	size_t capacity = (current == 0 ? 128ull : current);
	while (capacity < required)
	{
		capacity <<= 1;
	}
	return capacity;
}

void CD3DGlassRealizer::FillBlurSamples(
	BlurVertex& vertex,
	BlurAxis axis,
	float baseU,
	float baseV,
	float uvTextureWidth,
	float uvTextureHeight,
	float sampleCenterBias
) const noexcept
{
	const float dim = (axis == BlurAxis::Horizontal) ? uvTextureWidth : uvTextureHeight;
	float s[16]{};
	for (int i = 0; i < 8; ++i)
	{
		float u = baseU;
		float v = baseV;
		// DWM second stage (CBlurEffect::SetupVertexBuffer): adds sampleOffset/width or /height directly.
		// (The -0.5 adjustment is only present in the accumulation-buffer path.)
		const float d = (m_dwmHwSamples.offsets[static_cast<size_t>(i)] + sampleCenterBias) / dim;
		if (axis == BlurAxis::Horizontal)
		{
			u += d;
		}
		else
		{
			v += d;
		}
		s[i * 2 + 0] = u;
		s[i * 2 + 1] = v;
	}
	memcpy(vertex.s01, &s[0], sizeof(float) * 4);
	memcpy(vertex.s23, &s[4], sizeof(float) * 4);
	memcpy(vertex.s45, &s[8], sizeof(float) * 4);
	memcpy(vertex.s67, &s[12], sizeof(float) * 4);
}

BlurVertex CD3DGlassRealizer::MakeBlurVertex(
	float x,
	float y,
	UINT backBufferWidth,
	UINT backBufferHeight
) const noexcept
{
	BlurVertex v{};
	v.x = x * 0.25f;
	v.y = y;
	// Match DWM: base texture coordinates use bounds edges (no +0.5 here).
	// Sample coordinates use (sampleOffset - 0.5)/dim, and the rasterizer's +0.5 comes from interpolation.
	v.u = x / backBufferWidth;
	v.v = y / backBufferHeight;
	const float dim = static_cast<float>(backBufferWidth);
	float s[16]{};
	for (int i = 0; i < 8; ++i)
	{
		float uu = v.u + (m_dwmHwSamples.offsets[static_cast<size_t>(i)] - 0.5f) / dim;
		s[i * 2 + 0] = uu;
		s[i * 2 + 1] = v.v;
	}
	memcpy(v.s01, &s[0], sizeof(float) * 4);
	memcpy(v.s23, &s[4], sizeof(float) * 4);
	memcpy(v.s45, &s[8], sizeof(float) * 4);
	memcpy(v.s67, &s[12], sizeof(float) * 4);
	return v;
}

void CD3DGlassRealizer::SubmitBlurRectBatch(
	const std::span<const D2D1_RECT_F>& rectangles,
	const D2D1_RECT_F& drawingWorldBounds,
	[[maybe_unused]] const D2D1_RECT_F& geometryBounds,
	float expansion,
	UINT backBufferWidth,
	UINT backBufferHeight,
	std::vector<BlurVertex>& vertices
) const
{
	// DWM: DrawPrimitiveUP(TRIANGLELIST, 6 * rectCount, stride=0x50). No index buffer.
	vertices.reserve(vertices.size() + 6 * rectangles.size());
	for (auto subRectangle : rectangles)
	{
		if (RectF::IntersectUnsafe(subRectangle, drawingWorldBounds))
		{
			subRectangle =
			{
				std::max(subRectangle.left - expansion, 0.f),
				std::max(subRectangle.top - expansion, 0.f),
				std::min(subRectangle.right + expansion, static_cast<float>(backBufferWidth)),
				std::min(subRectangle.bottom + expansion, static_cast<float>(backBufferHeight))
			};
			// Match DWM vertex order:
			// 0: (L,B)  1: (L,T)  2: (R,T)
			// 3: (L,B)  4: (R,T)  5: (R,B)
			vertices.push_back(MakeBlurVertex(subRectangle.left, subRectangle.bottom, backBufferWidth, backBufferHeight));
			vertices.push_back(MakeBlurVertex(subRectangle.left, subRectangle.top, backBufferWidth, backBufferHeight));
			vertices.push_back(MakeBlurVertex(subRectangle.right, subRectangle.top, backBufferWidth, backBufferHeight));
			vertices.push_back(MakeBlurVertex(subRectangle.left, subRectangle.bottom, backBufferWidth, backBufferHeight));
			vertices.push_back(MakeBlurVertex(subRectangle.right, subRectangle.top, backBufferWidth, backBufferHeight));
			vertices.push_back(MakeBlurVertex(subRectangle.right, subRectangle.bottom, backBufferWidth, backBufferHeight));
		}
	}
}

HRESULT CD3DGlassRealizer::EnsureVertexBufferCapacity(
	ID3D11Device* device,
	size_t requiredVertexCount,
	winrt::com_ptr<ID3D11Buffer>& vb,
	size_t& vertexCapacity
)
{
	if (requiredVertexCount <= vertexCapacity)
	{
		return S_OK;
	}

	vertexCapacity = GrowCapacity(vertexCapacity, requiredVertexCount);
	D3D11_BUFFER_DESC bd{};
	bd.Usage = D3D11_USAGE_DYNAMIC;
	bd.ByteWidth = static_cast<UINT>(sizeof(BlurVertex) * vertexCapacity);
	bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
	bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	RETURN_IF_FAILED(device->CreateBuffer(&bd, nullptr, vb.put()));
	return S_OK;
}

HRESULT CD3DGlassRealizer::EnsureMeshBuffersCapacity(
	ID3D11Device* device,
	size_t requiredVertexCount,
	size_t requiredIndexCount,
	winrt::com_ptr<ID3D11Buffer>& vb,
	winrt::com_ptr<ID3D11Buffer>& ib,
	size_t& vertexCapacity,
	size_t& indexCapacity
)
{
	bool needVB = requiredVertexCount > vertexCapacity;
	bool needIB = requiredIndexCount > indexCapacity;
	if (!needVB && !needIB)
	{
		return S_OK;
	}

	D3D11_BUFFER_DESC bd{};
	if (needVB)
	{
		vertexCapacity = GrowCapacity(vertexCapacity, requiredVertexCount);
		bd.Usage = D3D11_USAGE_DYNAMIC;
		bd.ByteWidth = static_cast<UINT>(sizeof(BlurVertex) * vertexCapacity);
		bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
		bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		RETURN_IF_FAILED(device->CreateBuffer(&bd, nullptr, vb.put()));
	}
	if (needIB)
	{
		indexCapacity = GrowCapacity(indexCapacity, requiredIndexCount);
		if (indexCapacity > std::numeric_limits<WORD>::max())
		{
			indexCapacity = std::numeric_limits<WORD>::max();
		}
		bd = {};
		bd.Usage = D3D11_USAGE_DYNAMIC;
		bd.ByteWidth = static_cast<UINT>(sizeof(WORD) * indexCapacity);
		bd.BindFlags = D3D11_BIND_INDEX_BUFFER;
		bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		RETURN_IF_FAILED(device->CreateBuffer(&bd, nullptr, ib.put()));
	}
	return S_OK;
}

HRESULT CD3DGlassRealizer::Initialize(ID3D11Device* device)
{
	RETURN_IF_FAILED(CreateDeviceResources(device));

	m_initialized = true;
	return S_OK;
}

HRESULT CD3DGlassRealizer::Tessellate(
	ID2D1Geometry* geometry,
	std::vector<BlurVertex>& vertices,
	std::vector<WORD>& indices,
	BlurAxis axis,
	float positionScaleX,
	float positionScaleY,
	float uvScaleX,
	float uvScaleY,
	float uvTextureWidth,
	float uvTextureHeight,
	float sampleCenterBias
)
{
	const auto tessellationSink = winrt::make_self<CTessellationSink>();
	RETURN_IF_FAILED(
		geometry->Tessellate(
			nullptr,
			1.f,
			tessellationSink.get()
		)
	);

	const auto capacity = tessellationSink->GetTriangles().size() * 3;
	vertices.reserve(vertices.size() + capacity);
	indices.reserve(indices.size() + capacity);

	WORD baseVertexIndex = static_cast<WORD>(vertices.size());
	for (const auto& triangles : tessellationSink->GetTriangles())
	{
		BlurVertex v1{};
		v1.x = triangles.point1.x * positionScaleX;
		v1.y = triangles.point1.y * positionScaleY;
		// Match DWM: texture coordinates are derived from bounds edges (no explicit +0.5).
		// The rasterizer samples at pixel centers, so interpolation naturally accounts for the +0.5.
		v1.u = (triangles.point1.x * uvScaleX) / uvTextureWidth;
		v1.v = (triangles.point1.y * uvScaleY) / uvTextureHeight;
		FillBlurSamples(v1, axis, v1.u, v1.v, uvTextureWidth, uvTextureHeight, sampleCenterBias);
		vertices.push_back(v1);

		BlurVertex v2{};
		v2.x = triangles.point2.x * positionScaleX;
		v2.y = triangles.point2.y * positionScaleY;
		v2.u = (triangles.point2.x * uvScaleX) / uvTextureWidth;
		v2.v = (triangles.point2.y * uvScaleY) / uvTextureHeight;
		FillBlurSamples(v2, axis, v2.u, v2.v, uvTextureWidth, uvTextureHeight, sampleCenterBias);
		vertices.push_back(v2);

		BlurVertex v3{};
		v3.x = triangles.point3.x * positionScaleX;
		v3.y = triangles.point3.y * positionScaleY;
		v3.u = (triangles.point3.x * uvScaleX) / uvTextureWidth;
		v3.v = (triangles.point3.y * uvScaleY) / uvTextureHeight;
		FillBlurSamples(v3, axis, v3.u, v3.v, uvTextureWidth, uvTextureHeight, sampleCenterBias);
		vertices.push_back(v3);

		indices.push_back(baseVertexIndex++);
		indices.push_back(baseVertexIndex++);
		indices.push_back(baseVertexIndex++);
	}

	return S_OK;
}

void CD3DGlassRealizer::CalculateDwmHwSamples(float sigma)
{
	if (m_sigma == sigma)
	{
		return;
	}
	else
	{
		m_sigma = sigma;
	}

	// Mirrors Win7 DWM logic:
	//  - filterRadius = ceil(sigma * 2.3)
	//  - input samples = 2*radius + 1
	//  - pair input samples (0,1),(2,3)... and final single
	//  - hwOffset = (i-radius) + w1/(w0+w1)
	//  - normalize weights
	const double sigma_d = static_cast<double>(sigma);
	const int radius = static_cast<int>(std::ceil(sigma * 2.3f));
	const int inputCount = radius * 2 + 1;

	std::vector<double> inputW(static_cast<size_t>(inputCount));
	const double twoSigmaSquare = 2.0 * sigma_d * sigma_d;
	for (int i = 0; i < inputCount; ++i)
	{
		const int x = i - radius;
		inputW[static_cast<size_t>(i)] = std::exp(-(static_cast<double>(x) * static_cast<double>(x)) / twoSigmaSquare);
	}

	m_dwmHwSamples.radius = radius;
	double sum = 0.0;
	for (int hw = 0; hw < 8; ++hw)
	{
		const int i0 = hw * 2;
		const int i1 = i0 + 1;
		const double w0 = (i0 < inputCount) ? inputW[static_cast<size_t>(i0)] : 0.0;
		const double w1 = (i1 < inputCount) ? inputW[static_cast<size_t>(i1)] : 0.0;
		const double hwW = w0 + w1;
		const double frac = (hwW != 0.0) ? (w1 / hwW) : 0.0;
		const double hwOff = static_cast<double>(i0 - radius) + frac;
		m_dwmHwSamples.weights[static_cast<size_t>(hw)] = static_cast<float>(hwW);
		m_dwmHwSamples.offsets[static_cast<size_t>(hw)] = static_cast<float>(hwOff);
		sum += hwW;
	}
	if (sum != 0.0)
	{
		for (int i = 0; i < 8; ++i)
		{
			m_dwmHwSamples.weights[static_cast<size_t>(i)] = static_cast<float>(static_cast<double>(m_dwmHwSamples.weights[static_cast<size_t>(i)]) / sum);
		}
	}
}

HRESULT CD3DGlassRealizer::Render(
	ID3D11Device* device,
	ID3D11DeviceContext* context,
	ID3D11Texture2D* backBuffer,
	ID3D11RenderTargetView* backBufferRTV,
	[[maybe_unused]] ID3D11ShaderResourceView* backBufferSRV,
	ID2D1Geometry* geometry,
	const D2D1_RECT_F& drawingWorldBounds,
	[[maybe_unused]] const std::span<const D2D1_RECT_F>& rectangles,
	const CAeroParams& params,
	Shared::GlassType type
)
{
	// Smooth: everything is where it is on the target, except the glass the shader gets, which is turned upright.
	const auto onTarget = [&](const D2D1_RECT_F& r)
	{
		const auto& m = params.turn;
		const float x0 = r.left * m._11 + r.top * m._21 + m._31, y0 = r.left * m._12 + r.top * m._22 + m._32;
		const float x1 = r.right * m._11 + r.bottom * m._21 + m._31, y1 = r.right * m._12 + r.bottom * m._22 + m._32;
		return D2D1_RECT_F{ std::min(x0, x1), std::min(y0, y1), std::max(x0, x1), std::max(y0, y1) };
	};
	const auto upright = [&](const D2D1_RECT_F& r)
	{
		// The way back of a turn is its transpose.
		const auto& m = params.turn;
		const float l = r.left - m._31, t = r.top - m._32, e = r.right - m._31, b = r.bottom - m._32;
		const float x0 = l * m._11 + t * m._12, y0 = l * m._21 + t * m._22, x1 = e * m._11 + b * m._12, y1 = e * m._21 + b * m._22;
		return D2D1_RECT_F{ std::min(x0, x1), std::min(y0, y1), std::max(x0, x1), std::max(y0, y1) };
	};
	BOOL hwProtectionEnabled = FALSE;
	D3D11_TEXTURE2D_DESC backBufferDesc{};
	RETURN_IF_FAILED(
		Util::GetDescAndHwProtectionStateFromTexture(
			backBuffer,
			backBufferDesc,
			hwProtectionEnabled
		)
	);

	if (!m_initialized)
	{
		RETURN_IF_FAILED(Initialize(device));
	}

	// Smooth: a pane that magnifies its screen covers all of it, and by a pixel or so it reaches into the one beside it.
	const D2D1_RECT_F wholeTarget{ 0.f, 0.f, static_cast<float>(backBufferDesc.Width), static_cast<float>(backBufferDesc.Height) };
	if (params.screen)
	{
		const auto& r = params.pillBounds;
		const float wide = std::min(r.right, wholeTarget.right) - std::max(r.left, 0.f), tall = std::min(r.bottom, wholeTarget.bottom) - std::max(r.top, 0.f);
		if (wide < wholeTarget.right * 0.5f || tall < wholeTarget.bottom * 0.5f)
		{
			return S_OK;
		}
	}
	const D2D1_RECT_F uprightPill = upright(params.screen ? wholeTarget : params.pillBounds);

	CalculateDwmHwSamples(BlurSettings::Direct3DStandardDeviation);
	// DWM inflates bounds by filterRadius = ceil(sigma * 2.3) (sigma=3.0 => 7)
	const float expansion = static_cast<float>(m_dwmHwSamples.radius);
	// The compose pass reads the quarter-width buffer up to the refraction reach away, so pass 1 must refresh that
	// much around the glass as well. It used to refresh only the blur radius: the texels further out kept whatever
	// glass was last blurred there, an Explorer window dragged past for one, and a caption kept that window's tint
	// until moving it refreshed them; turning Fluid Glass off and on brought the same tint back.
	const float pass1Reach = expansion + GetFluidGlassReach() + GetWideBlurReach(params.frost);

	std::vector<BlurVertex> verticesBlur{};
	std::vector<BlurVertex> verticesCompose{};
	std::vector<WORD> indicesCompose{};
	RETURN_IF_FAILED(
		Tessellate(
			geometry,
			verticesCompose,
			indicesCompose,
			BlurAxis::Vertical,
			1.f,
			1.f,
			0.25f,
			1.f,
			static_cast<float>(std::max<UINT>(1u, backBufferDesc.Width >> 2)),
			static_cast<float>(backBufferDesc.Height),
			0.0f
		)
	);

	D2D1_RECT_F geometryBounds{};
	RETURN_IF_FAILED(geometry->GetBounds(nullptr, &geometryBounds));
	// The large kaleidoscope (profile 14) samples anywhere on their own glass, whatever part of it is drawn.
	// Everything the compose pass samples, pass 1 and the copies, then covers the whole glass. GetBlurExpansion makes
	// DWM redraw the whole glass as well, so the backdrop behind all of it is fresh.
	const bool wholeGlass = Shared::g_fluidGlass.enabled && Shared::g_fluidGlass.profile == 14;
	const D2D1_RECT_F sampledBounds = wholeGlass ?
		D2D1::RectF(
			std::min(drawingWorldBounds.left, geometryBounds.left),
			std::min(drawingWorldBounds.top, geometryBounds.top),
			std::max(drawingWorldBounds.right, geometryBounds.right),
			std::max(drawingWorldBounds.bottom, geometryBounds.bottom)
		) :
		drawingWorldBounds;
	const bool wide = GetWideBlurPasses(params.frost) > 0;
	// Smooth: no more than the pieces take.
	D2D1_RECT_F looked = params.screen ? wholeTarget : sampledBounds;
	if (params.pieceCount)
	{
		D2D1_RECT_F all{ FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX };
		for (unsigned i = 0; i < params.pieceCount; ++i)
		{
			const auto& piece = params.pieces[i];
			const float x = uprightPill.left + piece.x, y = uprightPill.top + piece.y, lean = std::abs(piece.s);
			const float w = (piece.width * piece.w + piece.height * lean) * 0.5f + 1.f, h = (piece.height * piece.h + piece.width * lean) * 0.5f + 1.f;
			const auto box = onTarget({ x - w, y - h, x + w, y + h });
			all = { std::min(all.left, box.left), std::min(all.top, box.top), std::max(all.right, box.right), std::max(all.bottom, box.bottom) };
		}
		looked = { std::max(looked.left, all.left), std::max(looked.top, all.top), std::min(looked.right, all.right), std::min(looked.bottom, all.bottom) };
	}
	// The pictures of what is behind are only as large as the glass and what it can look at around it, not as the screen.
	// They begin at multiples of 8, so that glass in motion always falls on the same grid of texels.
	const float around = std::max(std::ceil(BlurSettings::Direct3DStandardDeviation * 2.3f + 0.5f) + GetFluidGlassReach() + std::ceil(Shared::g_fluidGlass.softness * Shared::GetLargestMonitorScale() * std::max(params.zoom, 1.f)) + 2.f,
		wide ? pass1Reach + static_cast<float>(m_dwmHwSamples.radius + 1) : 0.f);
	const D2D1_RECT_F wanted{ std::max(looked.left - around, 0.f), std::max(looked.top - around, 0.f),
		std::min(looked.right + around, static_cast<float>(backBufferDesc.Width)), std::min(looked.bottom + around, static_cast<float>(backBufferDesc.Height)) };
	if (looked.left >= looked.right || looked.top >= looked.bottom || wanted.left >= wanted.right || wanted.top >= wanted.bottom)
	{
		return S_OK;
	}
	const D2D1_RECT_U region{ static_cast<UINT>(wanted.left) & ~7u, static_cast<UINT>(wanted.top) & ~7u, static_cast<UINT>(std::ceil(wanted.right)), static_cast<UINT>(std::ceil(wanted.bottom)) };
	{
		const D2D1_SIZE_U need{ (region.right - region.left + 127u) & ~127u, (region.bottom - region.top + 127u) & ~127u };
		m_needed = { std::max(m_needed.width, need.width), std::max(m_needed.height, need.height) };
		m_room = { std::max(m_room.width, need.width), std::max(m_room.height, need.height) };
		// What was large for a moment only does not stay large.
		if (const auto now = GetTickCount64(); now - m_neededSince > 10000ull)
		{
			if (static_cast<ULONGLONG>(m_room.width) * m_room.height > 2ull * m_needed.width * m_needed.height)
			{
				m_room = m_needed;
			}
			m_needed = need;
			m_neededSince = now;
		}
	}
	const UINT roomWidth = m_room.width, roomHeight = m_room.height, quarterWidth = roomWidth >> 2;
	const auto inRegion = [&](const D2D1_RECT_F& r) { return D2D1_RECT_F{ r.left - region.left, r.top - region.top, r.right - region.left, r.bottom - region.top }; };
	// The last place that was copied. What lies further out is left from before, so the last row stands for it.
	const auto last = [&](float inset) { return D2D1_POINT_2F{ (static_cast<float>(region.right - region.left) - inset) / roomWidth, (static_cast<float>(region.bottom - region.top) - inset) / roomHeight }; };
	if (wide)
	{
		RETURN_IF_FAILED(m_quarterResBuffer.Ensure(device, quarterWidth, roomHeight, backBufferDesc, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, hwProtectionEnabled));
		RETURN_IF_FAILED(m_quarterResBuffer.EnsureRTV(device));
		RETURN_IF_FAILED(m_quarterResBuffer.EnsureSRV(device));
		for (auto& buffer : m_wideBuffers)
		{
			RETURN_IF_FAILED(buffer.Ensure(device, quarterWidth, roomHeight >> 2, backBufferDesc, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, hwProtectionEnabled));
			RETURN_IF_FAILED(buffer.EnsureRTV(device));
			RETURN_IF_FAILED(buffer.EnsureSRV(device));
		}
	}
	else if (GetTickCount64() - s_frostAt.load(std::memory_order_relaxed) > 8000ull)
	{
		m_quarterResBuffer.Reset();
		for (auto& buffer : m_wideBuffers)
		{
			buffer.Reset();
		}
	}

	// Pass 1 (accumulation stage), from here on in the coordinates of the region:
	const D2D1_RECT_F lookedInside = inRegion(looked);
	const D2D1_RECT_F lookedRectangle[]{ lookedInside };
	const D2D1_RECT_F samplingWorldBounds =
	{
		lookedInside.left - pass1Reach,
		lookedInside.top - pass1Reach,
		lookedInside.right + pass1Reach,
		lookedInside.bottom + pass1Reach
	};
	SubmitBlurRectBatch(lookedRectangle, lookedInside, geometryBounds, pass1Reach, roomWidth, roomHeight, verticesBlur);

	if (verticesCompose.empty() || indicesCompose.empty() || verticesBlur.empty())
	{
		return S_OK;
	}

	// Ensure buffer capacities (pass 1 blur is non-indexed; compose uses verticesCompose/indicesCompose)
	RETURN_IF_FAILED(EnsureVertexBufferCapacity(device, verticesBlur.size(), m_vertexBuffer, m_vertexCapacityBlur));
	RETURN_IF_FAILED(EnsureMeshBuffersCapacity(device, verticesCompose.size(), indicesCompose.size(), m_vertexBufferCompose, m_indexBufferCompose, m_vertexCapacityCompose, m_indexCapacityCompose));

	Util::D3D11ContextStateGuard contextStateGuard(context);

	{
		winrt::com_ptr<ID3D11DeviceContext3> context3{};
		RETURN_IF_FAILED(context->QueryInterface(context3.put()));
		context3->SetHardwareProtectionState(static_cast<BOOL>(hwProtectionEnabled));
	}

	UINT stride{ sizeof(BlurVertex) };
	UINT offset{ 0 };
	context->IASetInputLayout(m_vertexLayout.get());
	context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

	//----------------------------------------------------------------------------------
	// Update PS Constant Buffer (Win7 DWM style layout)
	//----------------------------------------------------------------------------------
	CConstantBufferPS cbPS{};
	for (int i = 0; i < 8; ++i)
	{
		const float w = m_dwmHwSamples.weights[static_cast<size_t>(i)];
		cbPS.conv[i].x = w;
		cbPS.conv[i].y = w;
		cbPS.conv[i].z = w;
	}
	if (type == Shared::GlassType::Aero)
	{
		cbPS.fallback.x = params.fallback.r;
		cbPS.fallback.y = params.fallback.g;
		cbPS.fallback.z = params.fallback.b;
		cbPS.fallback.w = params.fallback.a;
		cbPS.color.x = params.color.r;
		cbPS.color.y = params.color.g;
		cbPS.color.z = params.color.b;
		cbPS.color.w = params.color.a;
		cbPS.afterglow.x = params.afterglow.r;
		cbPS.afterglow.y = params.afterglow.g;
		cbPS.afterglow.z = params.afterglow.b;
		cbPS.afterglow.w = params.afterglow.a;
		cbPS.blurBalance.x = params.blurBalance;
		cbPS.blurBalance.y = 0.f;
		cbPS.blurBalance.z = 0.f;
		cbPS.blurBalance.w = 0.f;
	}
	else
	{
		cbPS.color.x = params.color.r;
		cbPS.color.y = params.color.g;
		cbPS.color.z = params.color.b;
		cbPS.color.w = params.color.a;
	}
	if (params.frost) s_frostAt.store(GetTickCount64(), std::memory_order_relaxed);
	const auto& fg = Shared::g_fluidGlass;
	// The scale of the monitor this glass is drawn on, taken at the middle of the area being drawn now. The optics,
	// the corner radius and the softness are logical pixels and follow it, so a 150% laptop panel and a 100% screen
	// beside it both show the glass at the size the settings give.
	const bool drawingArea = drawingWorldBounds.right > drawingWorldBounds.left && drawingWorldBounds.bottom > drawingWorldBounds.top;
	const D2D1_RECT_F& scaleArea = drawingArea ? drawingWorldBounds : geometryBounds;
	const auto middle = params.middle.value_or(D2D1_POINT_2F{ (scaleArea.left + scaleArea.right) * 0.5f, (scaleArea.top + scaleArea.bottom) * 0.5f });
	const float monitorScale = Shared::GetMonitorScale(middle.x, middle.y) * params.zoom;
	// Never further than DWM redraws around a change, however much the screen is magnified.
	const float furthest = std::min(GetFluidGlassReach(monitorScale), GetFluidGlassReach());
	// A tooltip or a small popup keeps plain glass (FluidGlassSettings::IsSmallGlass). The taskbar pill keeps its optics.
	const bool optics = fg.enabled && (params.pill ||
		!fg.IsSmallGlass(geometryBounds.right - geometryBounds.left, geometryBounds.bottom - geometryBounds.top, monitorScale));
	const auto material = TaskbarGlass::Resolve(Shared::g_taskbarGlass, params.pill && fg.enabled, params.light,
		{ fg.clarity, fg.softness, params.light ? -fg.readabilityLight : fg.readability, fg.shadowLift });
	// Soft glass shows no detail finer than two pixels, so the softness is worked out at half the size. A lens stays sharp.
	const float softness = material.blur * monitorScale;
	const bool half = optics && !params.screen && !params.lens && !params.frost && material.clarity > 0.f && softness >= 1.5f;
	{
		// The convolution uses xyz; its spare w lanes keep the shader buffer layout stable.
		cbPS.conv[0].w = params.explorer && Shared::g_explorerGlint ? 1.f : 0.f;
		const auto opticalBounds = params.screen ? uprightPill : PillGeometry::OpticalBounds(params.pill, uprightPill, upright(geometryBounds));
		cbPS.fgRect = { opticalBounds.left, opticalBounds.top, opticalBounds.right, opticalBounds.bottom };
		// Pass 2 samples the quarter-width buffer: u advances by 0.25 / quarterWidth per back-buffer pixel.
		// A pill takes its own corner radius; by default more than any glass can hold, which the shader clamps to half the height.
		// A window Windows draws with square corners (maximized, snapped) gets square glass.
		// The settings are logical pixels. The shader takes the radius in physical ones.
		const float cornerRadius = params.pill ? fg.pillRadius : (params.square && params.pillWave.x < 4.5f) ? 0.f : fg.radius;
		cbPS.fgTex = { 1.f / static_cast<float>(roomWidth), 1.f / static_cast<float>(roomHeight), (params.pillRadius >= 0.f ? params.pillRadius : cornerRadius * monitorScale), optics ? 1.f : 0.f };
		cbPS.fgOptics = { params.deep > 0.f ? -params.deep : fg.ior, fg.bezel, fg.thickness, fg.scale };
		// Negative readability tells the shader the text is dark, so it lightens dark backdrops instead.
		cbPS.fgLook = { fg.chroma, fg.saturation, params.text ? 1.f : 0.f, params.screen ? -2.f : params.lens ? -1.f : fg.gap };
		cbPS.fgRim = { fg.rim, params.opacity, fg.lightDegrees * 3.14159265f / 180.f, static_cast<float>(fg.profile) };
		const auto end = last(half ? 1.f : 0.5f);
		cbPS.fgClearPane = { static_cast<float>(region.left), static_cast<float>(region.top), end.x, end.y };
		cbPS.fgLimit = { furthest, params.pill ? 1.f : 0.f, optics ? (params.light ? fg.grainLight : fg.grain) : 0.f, material.shadowLift ? 1.f : 0.f };
		cbPS.fgFull = { 1.f / static_cast<float>(roomWidth), 1.f / static_cast<float>(roomHeight), params.lens || params.screen ? 1.f : optics && !params.frost ? material.clarity : 0.f, params.lens || params.screen || half ? 0.f : softness };
		// Never 0: the shader divides by it.
		// The direction toward the light, once per draw instead of once per pixel (LgLight).
		const float lightAngle = fg.lightDegrees * 3.14159265f / 180.f;
		// Realistic glass: 0 off, otherwise 2 minus its share of the green, so 1 is all of the green (as before) and 2 none.
		cbPS.fgDpi = { monitorScale, params.linearWhite, std::cos(lightAngle), std::sin(lightAngle) };
		cbPS.fgBend = params.screen ? decltype(cbPS.fgBend){ params.look.x, params.look.y, params.look.z, 0.f } : decltype(cbPS.fgBend){};
		cbPS.fgTurn = { params.turn._11, params.turn._12, params.turn._21, params.turn._22 };
		cbPS.fgMove = { params.turn._31, params.turn._32, 0.f, 0.f };
	}
	if (memcmp(&m_cbPS, &cbPS, sizeof(cbPS)) != 0)
	{
		m_cbPS = cbPS;
		context->UpdateSubresource(m_constantBufferPS.get(), 0, nullptr, &cbPS, 0, 0);
	}

	D3D11_MAPPED_SUBRESOURCE mappedResource;

	RETURN_IF_FAILED(context->Map(m_vertexBuffer.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mappedResource));
	memcpy(mappedResource.pData, verticesBlur.data(), sizeof(BlurVertex) * verticesBlur.size());
	context->Unmap(m_vertexBuffer.get(), 0);

	// Pass 1 blur is non-indexed (DWM style), so we don't upload indices here.
	RETURN_IF_FAILED(context->Map(m_vertexBufferCompose.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mappedResource));
	memcpy(mappedResource.pData, verticesCompose.data(), sizeof(BlurVertex) * verticesCompose.size());
	context->Unmap(m_vertexBufferCompose.get(), 0);

	RETURN_IF_FAILED(context->Map(m_indexBufferCompose.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mappedResource));
	memcpy(mappedResource.pData, indicesCompose.data(), sizeof(WORD) * indicesCompose.size());
	context->Unmap(m_indexBufferCompose.get(), 0);

	D3D11_VIEWPORT vp{};
	vp.MinDepth = 0.0f;
	vp.MaxDepth = 1.0f;
	vp.TopLeftX = 0;
	vp.TopLeftY = 0;

	D3D11_RECT clipRect;
	context->OMSetBlendState(m_blendStateOpaque.get(), nullptr, 0xffffffff);
	context->VSSetShader(m_vertexShader.get(), nullptr, 0);
	ID3D11Buffer* vsCBs[] = { m_constantBufferVS.get() };
	ID3D11Buffer* psCBs[] = { m_constantBufferPS.get() };
	context->VSSetConstantBuffers(0, 1, vsCBs);
	context->PSSetConstantBuffers(0, 1, psCBs);
	ID3D11SamplerState* samplers[] = { m_samplerLinearClamp.get() };
	context->PSSetSamplers(0, 1, samplers);
	context->RSSetState(m_rasterizerStateScissor.get());

	// Glass is drawn onto what it looks at, so it needs a copy of that: the region, put into the corner of the texture.
	const bool fluidGlassSharp = optics && material.clarity > 0.f;
	RETURN_IF_FAILED(m_intermediateBuffer.Ensure(device, roomWidth, roomHeight, backBufferDesc, D3D11_BIND_SHADER_RESOURCE, hwProtectionEnabled));
	RETURN_IF_FAILED(m_intermediateBuffer.EnsureSRV(device));
	context->OMSetRenderTargets(0, nullptr, nullptr);
	Util::CopyTextureRegion(context, backBuffer, m_intermediateBuffer.m_texture.get(), region, 0, 0);
	ID3D11ShaderResourceView* pass1InputSRV = m_intermediateBuffer.m_srv.get();

	//----------------------------------------------------------------------------------
	// Pass 1: horizontal blur into quarter-width buffer
	//----------------------------------------------------------------------------------
	ID3D11Buffer* vbBlur[] = { m_vertexBuffer.get() };
	context->IASetVertexBuffers(0, 1, vbBlur, &stride, &offset);
	context->IASetIndexBuffer(nullptr, DXGI_FORMAT_UNKNOWN, 0);
	ID3D11RenderTargetView* rtvQuarter[] = { m_quarterResBuffer.m_rtv.get() };
	context->OMSetRenderTargets(1, rtvQuarter, nullptr);

	vp.Width = static_cast<float>(quarterWidth);
	vp.Height = static_cast<float>(roomHeight);
	context->RSSetViewports(1, &vp);

	// VS constants must match the current render target pixel space
	CConstantBufferVS cbVS{};
	cbVS.viewportSize.x = vp.Width;
	cbVS.viewportSize.y = vp.Height;
	if (memcmp(&m_cbVS, &cbVS, sizeof(cbVS)) != 0)
	{
		m_cbVS = cbVS;
		context->UpdateSubresource(m_constantBufferVS.get(), 0, nullptr, &cbVS, 0, 0);
	}

	context->PSSetShader(m_pixelShaderBlurH.get(), nullptr, 0);
	ID3D11ShaderResourceView* srvsBack[] = { pass1InputSRV };
	context->PSSetShaderResources(0, 1, srvsBack);

	// Tighten scissor to reduce pass 1 fill cost.
	clipRect = ToScissorRect(
		D2D1::RectF(
			samplingWorldBounds.left * 0.25f,
			samplingWorldBounds.top,
			samplingWorldBounds.right * 0.25f,
			samplingWorldBounds.bottom
		),
		static_cast<LONG>(quarterWidth),
		static_cast<LONG>(roomHeight)
	);

	context->RSSetScissorRects(1, &clipRect);
	if (wide)
	{
		auto stop = m_cbPS;
		const auto end = last(0.5f);
		stop.fgClearPane = { 0.f, 0.f, end.x, end.y };
		context->UpdateSubresource(m_constantBufferPS.get(), 0, nullptr, &stop, 0, 0);
		context->Draw(static_cast<UINT>(verticesBlur.size()), 0);
		// The steps after this one read their own pictures, which go on past that place.
		stop.fgClearPane = { 0.f, 0.f, 8.f, 8.f };
		context->UpdateSubresource(m_constantBufferPS.get(), 0, nullptr, &stop, 0, 0);
	}
	{ ID3D11ShaderResourceView* nullSRV[1] = { nullptr }; context->PSSetShaderResources(0, 1, nullSRV); }

	//----------------------------------------------------------------------------------
	// The wide blur: down to a quarter of the height, then across and down at that size. The same kernel reaches four
	// times as far there and costs a sixteenth.
	//----------------------------------------------------------------------------------
	if (GetWideBlurPasses(params.frost))
	{
		const float smallWidth = static_cast<float>(quarterWidth);
		const float smallHeight = static_cast<float>(roomHeight >> 2);
		const D2D1_RECT_F area
		{
			std::floor(std::max(samplingWorldBounds.left, 0.f) * 0.25f),
			std::floor(std::max(samplingWorldBounds.top, 0.f) * 0.25f),
			std::min(std::ceil(samplingWorldBounds.right * 0.25f), smallWidth),
			std::min(std::ceil(samplingWorldBounds.bottom * 0.25f), smallHeight)
		};
		const int steps = 1 + 2 * GetWideBlurPasses(params.frost);
		// A low strip like the dock holds icons only and stays clear. Text on a higher panel needs a calmer ground.
		const float spread = params.frost ? 1.f : (geometryBounds.bottom - geometryBounds.top) / monitorScale < 90.f ? 0.42f : 0.8f;
		std::vector<BlurVertex> verticesWide{};
		verticesWide.reserve(static_cast<size_t>(steps) * 6);
		for (int step = 0; step < steps; ++step)
		{
			// Step 0 comes from the full height, odd steps go across, even ones down.
			const auto axis = step % 2 ? BlurAxis::Horizontal : BlurAxis::Vertical;
			const float sourceHeight = step ? smallHeight : static_cast<float>(roomHeight);
			const auto corner = [&](float x, float y)
			{
				BlurVertex v{};
				v.x = x;
				v.y = y;
				v.u = x / smallWidth;
				v.v = y / smallHeight;
				// Samples closer together than a texel apart make the same kernel narrower.
				const float narrow = step ? spread : 1.f;
				FillBlurSamples(v, axis, v.u, v.v, smallWidth / narrow, sourceHeight / narrow, 0.f);
				verticesWide.push_back(v);
			};
			corner(area.left, area.bottom);
			corner(area.left, area.top);
			corner(area.right, area.top);
			corner(area.left, area.bottom);
			corner(area.right, area.top);
			corner(area.right, area.bottom);
		}
		RETURN_IF_FAILED(EnsureVertexBufferCapacity(device, verticesWide.size(), m_vertexBufferWide, m_vertexCapacityWide));
		RETURN_IF_FAILED(context->Map(m_vertexBufferWide.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mappedResource));
		memcpy(mappedResource.pData, verticesWide.data(), sizeof(BlurVertex) * verticesWide.size());
		context->Unmap(m_vertexBufferWide.get(), 0);
		ID3D11Buffer* vbWide[] = { m_vertexBufferWide.get() };
		context->IASetVertexBuffers(0, 1, vbWide, &stride, &offset);

		vp.Width = smallWidth;
		vp.Height = smallHeight;
		context->RSSetViewports(1, &vp);
		cbVS = {};
		cbVS.viewportSize.x = vp.Width;
		cbVS.viewportSize.y = vp.Height;
		m_cbVS = cbVS;
		context->UpdateSubresource(m_constantBufferVS.get(), 0, nullptr, &cbVS, 0, 0);
		clipRect = ToScissorRect(area, static_cast<LONG>(smallWidth), static_cast<LONG>(smallHeight));
		context->RSSetScissorRects(1, &clipRect);
		for (int step = 0; step < steps; ++step)
		{
			ID3D11ShaderResourceView* none[] = { nullptr };
			context->PSSetShaderResources(0, 1, none);
			ID3D11RenderTargetView* target[] = { m_wideBuffers[step ? step % 2 : 2].m_rtv.get() };
			context->OMSetRenderTargets(1, target, nullptr);
			ID3D11ShaderResourceView* source[] = { step == 0 ? m_quarterResBuffer.m_srv.get() : m_wideBuffers[step == 1 ? 2 : (step + 1) % 2].m_srv.get() };
			context->PSSetShaderResources(0, 1, source);
			context->Draw(6, static_cast<UINT>(step * 6));
		}
		ID3D11ShaderResourceView* none[] = { nullptr };
		context->PSSetShaderResources(0, 1, none);
		context->UpdateSubresource(m_constantBufferPS.get(), 0, nullptr, &m_cbPS, 0, 0);
	}

	//----------------------------------------------------------------------------------
	// Smooth: the softness, at half the width and height (SmoothGlass.hlsli)
	//----------------------------------------------------------------------------------
	const bool halved = half && fluidGlassSharp;
	if (halved)
	{
		const UINT halfWidth = roomWidth >> 1, halfHeight = roomHeight >> 1;
		RETURN_IF_FAILED(m_halfBuffer.Ensure(device, halfWidth, halfHeight, backBufferDesc, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, hwProtectionEnabled));
		RETURN_IF_FAILED(m_halfBuffer.EnsureRTV(device));
		RETURN_IF_FAILED(m_halfBuffer.EnsureSRV(device));
		vp.Width = static_cast<float>(halfWidth);
		vp.Height = static_cast<float>(halfHeight);
		// All that the glass can look at from where it is drawn now.
		const float reach = furthest + 4.f;
		const D2D1_RECT_F area
		{
			std::floor(std::max(lookedInside.left - reach, 0.f) * 0.5f),
			std::floor(std::max(lookedInside.top - reach, 0.f) * 0.5f),
			std::min(std::ceil((lookedInside.right + reach) * 0.5f), vp.Width),
			std::min(std::ceil((lookedInside.bottom + reach) * 0.5f), vp.Height)
		};
		if (area.left < area.right && area.top < area.bottom)
		{
			std::array<BlurVertex, 6> corners{};
			const D2D1_POINT_2F at[]{ { area.left, area.bottom }, { area.left, area.top }, { area.right, area.top }, { area.left, area.bottom }, { area.right, area.top }, { area.right, area.bottom } };
			for (size_t i = 0; i < corners.size(); ++i)
			{
				corners[i].x = at[i].x;
				corners[i].y = at[i].y;
			}
			RETURN_IF_FAILED(EnsureVertexBufferCapacity(device, corners.size(), m_vertexBufferWide, m_vertexCapacityWide));
			RETURN_IF_FAILED(context->Map(m_vertexBufferWide.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mappedResource));
			memcpy(mappedResource.pData, corners.data(), sizeof(corners));
			context->Unmap(m_vertexBufferWide.get(), 0);
			ID3D11Buffer* vbHalf[] = { m_vertexBufferWide.get() };
			context->IASetVertexBuffers(0, 1, vbHalf, &stride, &offset);
			context->RSSetViewports(1, &vp);
			cbVS = {};
			cbVS.viewportSize.x = vp.Width;
			cbVS.viewportSize.y = vp.Height;
			m_cbVS = cbVS;
			context->UpdateSubresource(m_constantBufferVS.get(), 0, nullptr, &cbVS, 0, 0);
			auto soft = m_cbPS;
			soft.fgLook.w = 2.f;
			soft.fgRect = { 1.f / vp.Width, 1.f / vp.Height, 0.f, 0.f };
			soft.fgFull.w = softness;
			const auto end = last(0.5f);
			soft.fgClearPane = { 0.f, 0.f, end.x, end.y };
			context->UpdateSubresource(m_constantBufferPS.get(), 0, nullptr, &soft, 0, 0);
			clipRect = ToScissorRect(area, static_cast<LONG>(halfWidth), static_cast<LONG>(halfHeight));
			context->RSSetScissorRects(1, &clipRect);
			ID3D11RenderTargetView* rtvHalf[] = { m_halfBuffer.m_rtv.get() };
			context->OMSetRenderTargets(1, rtvHalf, nullptr);
			context->PSSetShader(type == Shared::GlassType::Aero ? m_pixelShaderBlurV.get() : m_pixelShaderBlurV_Vista.get(), nullptr, 0);
			ID3D11ShaderResourceView* sharp[] = { nullptr, m_intermediateBuffer.m_srv.get() };
			context->PSSetShaderResources(0, 2, sharp);
			context->Draw(6, 0);
			ID3D11ShaderResourceView* none[] = { nullptr, nullptr };
			context->PSSetShaderResources(0, 2, none);
			context->UpdateSubresource(m_constantBufferPS.get(), 0, nullptr, &m_cbPS, 0, 0);
		}
	}

	//----------------------------------------------------------------------------------
	// Pass 2: the glass itself, written into the final back buffer (SmoothGlass.hlsli)
	//----------------------------------------------------------------------------------
	ID3D11Buffer* vbCompose[] = { m_vertexBufferCompose.get() };
	context->IASetVertexBuffers(0, 1, vbCompose, &stride, &offset);
	context->IASetIndexBuffer(m_indexBufferCompose.get(), DXGI_FORMAT_R16_UINT, 0);
	ID3D11RenderTargetView* rtvBack[] = { backBufferRTV };
	context->OMSetRenderTargets(1, rtvBack, nullptr);

	vp.Width = static_cast<float>(backBufferDesc.Width);
	vp.Height = static_cast<float>(backBufferDesc.Height);
	context->RSSetViewports(1, &vp);
	cbVS = {};
	cbVS.viewportSize.x = vp.Width;
	cbVS.viewportSize.y = vp.Height;
	if (memcmp(&m_cbVS, &cbVS, sizeof(cbVS)) != 0)
	{
		m_cbVS = cbVS;
		context->UpdateSubresource(m_constantBufferVS.get(), 0, nullptr, &cbVS, 0, 0);
	}

	if (type == Shared::GlassType::Aero)
	{
		context->PSSetShader(m_pixelShaderBlurV.get(), nullptr, 0);
	}
	else
	{
		context->PSSetShader(m_pixelShaderBlurV_Vista.get(), nullptr, 0);
	}
	if (params.pill || params.pillWave.x > 4.5f)
	{
		context->OMSetBlendState(m_blendStatePill.get(), nullptr, 0xffffffff);
	}
	ID3D11ShaderResourceView* srvsQuarter[] = { m_wideBuffers[0].m_srv.get(), halved ? m_halfBuffer.m_srv.get() : fluidGlassSharp ? m_intermediateBuffer.m_srv.get() : nullptr };
	context->PSSetShaderResources(0, 2, srvsQuarter);

	clipRect = ToScissorRect(
		D2D1::RectF(
			drawingWorldBounds.left,
			drawingWorldBounds.top,
			drawingWorldBounds.right,
			drawingWorldBounds.bottom
		),
		static_cast<LONG>(backBufferDesc.Width),
		static_cast<LONG>(backBufferDesc.Height)
	);
	context->RSSetScissorRects(1, &clipRect);
	if (!params.pieceCount)
	{
		context->DrawIndexed(static_cast<UINT>(indicesCompose.size()), 0, 0);
	}
	// All of them look at the same picture of what is behind, so another one costs next to nothing.
	for (unsigned i = 0; i < params.pieceCount; ++i)
	{
		const auto& piece = params.pieces[i];
		const float x = uprightPill.left + piece.x, y = uprightPill.top + piece.y;
		const float lean = std::abs(piece.s);
		const float w = (piece.width * piece.w + piece.height * lean) * 0.5f + 1.f;
		const float h = (piece.height * piece.h + piece.width * lean) * 0.5f + 1.f;
		const D3D11_RECT box = ToScissorRect(onTarget({ x - w, y - h, x + w, y + h }), static_cast<LONG>(backBufferDesc.Width), static_cast<LONG>(backBufferDesc.Height));
		const D3D11_RECT cut{ std::max(box.left, clipRect.left), std::max(box.top, clipRect.top), std::min(box.right, clipRect.right), std::min(box.bottom, clipRect.bottom) };
		if (cut.left >= cut.right || cut.top >= cut.bottom)
		{
			continue;
		}
		m_cbPS.fgRect = { x - piece.width * 0.5f, y - piece.height * 0.5f, x + piece.width * 0.5f, y + piece.height * 0.5f };
		m_cbPS.fgTex.z = piece.radius;
		m_cbPS.fgBend = { piece.w, piece.h, piece.s, 1.f };
		context->UpdateSubresource(m_constantBufferPS.get(), 0, nullptr, &m_cbPS, 0, 0);
		context->RSSetScissorRects(1, &cut);
		context->DrawIndexed(static_cast<UINT>(indicesCompose.size()), 0, 0);
	}
	{ ID3D11ShaderResourceView* nullSRV[2] = { nullptr, nullptr }; context->PSSetShaderResources(0, 2, nullSRV); }
	context->Flush();

	return S_OK;
}

float CD3DGlassRealizer::GetFluidGlassReach()
{
	// DWM redraws one band for every monitor, so it takes the reach at the largest monitor scale.
	return GetFluidGlassReach(Shared::GetLargestMonitorScale());
}

float CD3DGlassRealizer::GetFluidGlassReach(float scale)
{
	const auto& fg = Shared::g_fluidGlass;
	if (!fg.enabled)
	{
		return 0.f;
	}
	float reach = std::ceil(std::min((fg.thickness + fg.gap) * fg.scale * SmoothGlass::Deep, 160.f));
	// The textured profiles sample further than the bezel bends (Blur.Common.hlsli). Frosted blurs over a further 36 px
	// beside its 3 px relief, a front bubble shows the backdrop up to 2.8 radii of 28 px away, and a kaleidoscope cell
	// mirrors across its 78 px width. Cracked glass shows the backdrop up to 29 px off: a piece's own 8 px, a crack's
	// bend and its fracture face. A fluted strip squeezes the backdrop from up to 58 px away and blurs it over a further
	// 76 px across (LgFlutedBlur, the shader keeps the squeeze inside the rest). Ondulating moves it up to
	// 25 px (23 px and 6% more for blue), Molten iridescent up to 30 px (24 px and 22% more for blue). The Aurora glow
	// reads the backdrop up to 80 px toward and away from the light. Lens and Cylinder magnify within the reach they get.
	switch (fg.profile)
	{
	case 9:
		reach = std::max(reach, 80.f);
		break;
	case 11:
		reach += 40.f;
		break;
	case 12:
	case 13:
		reach = std::max(reach, 80.f);
		break;
	case 15:
		reach += 29.f;
		break;
	case 16:
		reach += 60.f + 76.f;
		break;
	case 17:
		reach += 25.f;
		break;
	case 18:
		reach += 30.f;
		break;
	}
	// Realistic glass adds slow swells that move the backdrop up to about 1.9 px.
	if (Shared::g_realisticGlass)
	{
		reach += 2.f;
	}
	// The shifts above are logical pixels. DWM redraws and the shader clamps in physical ones.
	return std::ceil(reach * scale);
}

int CD3DGlassRealizer::GetWideBlurPasses(bool frost)
{
	if (frost) return 2;
	// Clear glass does without.
	return Shared::g_fluidGlass.clarity >= 0.999f ? 0 : Shared::GetLargestMonitorScale() >= 1.9f ? 2 : 1;
}

float CD3DGlassRealizer::GetWideBlurReach(bool frost)
{
	// Seven texels of a quarter of the size each time, and a row of them for the way down and up again.
	const int passes = GetWideBlurPasses(frost);
	return passes ? static_cast<float>(passes) * 28.f + 8.f : 0.f;
}

void CD3DGlassRealizer::NoteScreenPane(HWND window)
{
	std::atomic<HWND>* room = nullptr;
	for (auto& pane : s_screenPanes)
	{
		const HWND old = pane.load(std::memory_order_relaxed);
		if (old == window) return;
		if (!room && (!old || !IsWindow(old))) room = &pane;
	}
	if (room) room->store(window, std::memory_order_relaxed);
}

float CD3DGlassRealizer::GetBlurExpansion()
{
	// Fluid Glass samples up to its reach plus the blur disc away, so DWM must redraw that much around changes.
	if (Shared::g_fluidGlass.enabled)
	{
		// The large kaleidoscope (profile 14) mirrors its whole glass, so any change on the glass or behind it
		// must redraw all of it. A band wider than any screen does that. It also turns off the occlusion culling around
		// glass while it is selected, which costs GPU time.
		if (Shared::g_fluidGlass.profile == 14)
		{
			return 8192.f;
		}
		const auto& tray = Shared::g_taskbarGlass;
		const float radius = tray.custom ? std::max(Shared::g_fluidGlass.softness, tray.blur100 / 100.f) : Shared::g_fluidGlass.softness;
		// Every spot of a magnified screen shows another one, so all of it is drawn anew whatever changes.
		for (auto& pane : s_screenPanes)
		{
			if (const HWND window = pane.load(std::memory_order_relaxed))
			{
				if (IsWindowVisible(window)) return 8192.f;
				if (!IsWindow(window)) pane.store(nullptr, std::memory_order_relaxed);
			}
		}
		return std::ceil(BlurSettings::Direct3DStandardDeviation * 2.3f + 0.5f) + GetFluidGlassReach() + GetWideBlurReach(GetTickCount64() - s_frostAt.load(std::memory_order_relaxed) < 8000ull) + std::ceil(radius * Shared::GetLargestMonitorScale()) + 2.f;
	}
	// Keep the existing conservative capture margin; the pass-local DWM kernel radius is ceil(σ × 2.3).
	return std::ceil(BlurSettings::Direct3DStandardDeviation * 2.3f + 0.5f);
}

namespace
{
	// The scale of each monitor as RefreshMonitorScales last read it. Drawing only reads this copy.
	struct MonitorScale
	{
		RECT rect;
		float scale;
	};
	SRWLOCK g_monitorLock = SRWLOCK_INIT;
	std::array<MonitorScale, 16> g_monitorScales{};
	size_t g_monitorCount{};
	float g_largestMonitorScale{};
	ULONGLONG g_monitorsRead{};
	constexpr ULONGLONG c_monitorRefreshMs{ 2000 };

	BOOL CALLBACK AddMonitorScale(HMONITOR monitor, HDC, LPRECT, LPARAM data)
	{
		auto& list = *reinterpret_cast<std::vector<MonitorScale>*>(data);
		MONITORINFO info{ sizeof(info) };
		UINT dpiX{}, dpiY{};
		if (GetMonitorInfoW(monitor, &info) && SUCCEEDED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &dpiX, &dpiY)))
		{
			// Anything that cannot be a Windows scale (100% to 500%) is left out, as for the system scale.
			const float scale = static_cast<float>(dpiX) / 96.f;
			if (scale >= 1.f && scale <= 5.f)
			{
				list.push_back({ info.rcMonitor, scale });
			}
		}
		return TRUE;
	}
}

void OpenGlass::Shared::RefreshMonitorScales(bool force)
{
	const ULONGLONG now = GetTickCount64();
	if (!force)
	{
		AcquireSRWLockShared(&g_monitorLock);
		const bool fresh = g_monitorsRead != 0 && now - g_monitorsRead < c_monitorRefreshMs;
		ReleaseSRWLockShared(&g_monitorLock);
		if (fresh)
		{
			return;
		}
	}
	// DWM declares only system DPI awareness. Per monitor awareness on this thread, for these calls only, gives each
	// monitor its own scale and its rectangle in physical pixels, the space the glass is drawn in.
	std::vector<MonitorScale> list{};
	const auto previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	EnumDisplayMonitors(nullptr, nullptr, AddMonitorScale, reinterpret_cast<LPARAM>(&list));
	if (previous)
	{
		SetThreadDpiAwarenessContext(previous);
	}

	AcquireSRWLockExclusive(&g_monitorLock);
	g_monitorCount = std::min(list.size(), g_monitorScales.size());
	float largest = 0.f;
	for (size_t i = 0; i < g_monitorCount; ++i)
	{
		g_monitorScales[i] = list[i];
		largest = std::max(largest, list[i].scale);
	}
	g_largestMonitorScale = largest;
	g_monitorsRead = now ? now : 1;
	ReleaseSRWLockExclusive(&g_monitorLock);
}

float OpenGlass::Shared::GetMonitorScale(float x, float y)
{
	float scale = 0.f;
	AcquireSRWLockShared(&g_monitorLock);
	for (size_t i = 0; i < g_monitorCount; ++i)
	{
		const RECT& r = g_monitorScales[i].rect;
		if (x >= static_cast<float>(r.left) && x < static_cast<float>(r.right) && y >= static_cast<float>(r.top) && y < static_cast<float>(r.bottom))
		{
			scale = g_monitorScales[i].scale;
			break;
		}
	}
	ReleaseSRWLockShared(&g_monitorLock);
	// A point outside every monitor, or monitors not read yet, keep the system scale, as before.
	return scale > 0.f ? scale : std::max(g_fluidGlass.dpiScale, 1.f);
}

float OpenGlass::Shared::GetLargestMonitorScale()
{
	AcquireSRWLockShared(&g_monitorLock);
	const float largest = g_largestMonitorScale;
	ReleaseSRWLockShared(&g_monitorLock);
	// The system scale counts too, so the band is never narrower than it was.
	return std::max({ largest, g_fluidGlass.dpiScale, 1.f });
}
