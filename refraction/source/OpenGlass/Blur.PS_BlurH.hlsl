#include "Blur.Common.hlsli"

minfloat4 main(PS_INPUT input) : SV_Target0
{
	minfloat4 result = 0;
	
	result += minfloat4(conv[0].x * texture0.Sample(sampler0, min(input.tex1.xy, fgClearPane.zw)));
	result += minfloat4(conv[1].x * texture0.Sample(sampler0, min(input.tex1.zw, fgClearPane.zw)));
	result += minfloat4(conv[2].x * texture0.Sample(sampler0, min(input.tex2.xy, fgClearPane.zw)));
	result += minfloat4(conv[3].x * texture0.Sample(sampler0, min(input.tex2.zw, fgClearPane.zw)));
	result += minfloat4(conv[4].x * texture0.Sample(sampler0, min(input.tex3.xy, fgClearPane.zw)));
	result += minfloat4(conv[5].x * texture0.Sample(sampler0, min(input.tex3.zw, fgClearPane.zw)));
	result += minfloat4(conv[6].x * texture0.Sample(sampler0, min(input.tex4.xy, fgClearPane.zw)));
	result += minfloat4(conv[7].x * texture0.Sample(sampler0, min(input.tex4.zw, fgClearPane.zw)));

	return result;
}
