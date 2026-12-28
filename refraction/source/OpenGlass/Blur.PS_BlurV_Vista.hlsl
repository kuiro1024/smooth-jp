#include "SmoothGlass.hlsli"

float4 main(PS_INPUT input) : SV_Target0
{
	return SgGlass(input.pos.xy);
}
