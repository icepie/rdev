#include "Desktop.h"
#include <d3d11_1.h>
#include <d3dcompiler.h>

namespace tv {
namespace {
struct ColorParams {
    UINT mode;
    float sdrWhiteScale;
    float dstWidth;
    float dstHeight;
};
static_assert(sizeof(ColorParams) == 16);

const char kRgbToNv12Hlsl[] = R"(Texture2D srcTex:register(t0);
SamplerState srcSampler:register(s0);
cbuffer ColorParams:register(b0){uint mode;float sdrWhiteScale;float dstWidth;float dstHeight;};
struct VSOut{float4 pos:SV_Position;};
VSOut vsMain(uint id:SV_VertexID){
VSOut o;
float2 uv=float2((id<<1)&2,id&2);
o.pos=float4(uv*float2(2.0,-2.0)+float2(-1.0,1.0),0.0,1.0);
return o;
}
float3 linearToSrgb(float3 c){
c=saturate(c);
float3 lo=12.92*c;
float3 hi=1.055*pow(max(c,0.0031308),1.0/2.4)-0.055;
return lerp(lo,hi,step(0.0031308,c));
}
float3 pqToLinearNits(float3 pq){
const float m1=2610.0/16384.0;
const float m2=2523.0/32.0;
const float c1=3424.0/4096.0;
const float c2=2413.0/128.0;
const float c3=2392.0/128.0;
float3 np=pow(saturate(pq),1.0/m2);
float3 num=max(np-c1,0.0);
float3 den=max(c2-c3*np,1e-6);
return pow(num/den,1.0/m1)*10000.0;
}
float3 toSrgb(float3 rgb){
if(mode==0u)return rgb;
float white=max(sdrWhiteScale,1.0);
if(mode==1u){rgb=max(rgb,0.0)/white;}
else{
float3 nits2020=pqToLinearNits(rgb);
float3 nits709=float3(dot(nits2020,float3(1.6604910,-0.5876411,-0.0728499)),dot(nits2020,float3(-0.1245505,1.1328999,-0.0083494)),dot(nits2020,float3(-0.0181508,-0.1005789,1.1187297)));
rgb=max(nits709,0.0)/(white*80.0);
}
float peak=max(rgb.r,max(rgb.g,rgb.b));
if(peak>1.0)rgb/=peak;
return linearToSrgb(rgb);
}
float psY(VSOut i):SV_Target{
uint texW,texH;
srcTex.GetDimensions(texW,texH);
float3 rgb;
if(texW==uint(dstWidth)&&texH==uint(dstHeight)){rgb=toSrgb(srcTex.Load(int3(int2(i.pos.xy),0)).rgb);}
else{float2 uv=i.pos.xy/float2(dstWidth,dstHeight);rgb=toSrgb(srcTex.SampleLevel(srcSampler,uv,0).rgb);}
return saturate((16.0+219.0*dot(rgb,float3(0.2126,0.7152,0.0722)))/255.0);
}
float2 psUV(VSOut i):SV_Target{
uint texW,texH;
srcTex.GetDimensions(texW,texH);
float3 rgb;
if(texW!=uint(dstWidth)||texH!=uint(dstHeight)){
float2 invDst=1.0/float2(dstWidth,dstHeight);
float2 base=float2(2.0,2.0)*floor(i.pos.xy);
float3 rgbL=toSrgb(srcTex.SampleLevel(srcSampler,(base+float2(0.0,1.0))*invDst,0).rgb);
float3 rgbR=toSrgb(srcTex.SampleLevel(srcSampler,(base+float2(1.0,1.0))*invDst,0).rgb);
rgb=0.5*(rgbL+rgbR);
}else if(mode==0u){
float2 inv=1.0/float2(texW,texH);
float2 base=float2(2.0,2.0)*floor(i.pos.xy);
float3 rgbL=srcTex.SampleLevel(srcSampler,(base+float2(0.0,1.0))*inv,0).rgb;
float3 rgbR=srcTex.SampleLevel(srcSampler,(base+float2(1.0,1.0))*inv,0).rgb;
rgb=0.5*(rgbL+rgbR);
}else{
int2 p=2*int2(i.pos.xy);
int maxX=int(texW)-1;
int maxY=int(texH)-1;
int x0=max(p.x-1,0);
int x1=min(p.x,maxX);
int x2=min(p.x+1,maxX);
int y0=min(p.y,maxY);
int y1=min(p.y+1,maxY);
float3 r0=0.25*toSrgb(srcTex.Load(int3(x0,y0,0)).rgb)+0.50*toSrgb(srcTex.Load(int3(x1,y0,0)).rgb)+0.25*toSrgb(srcTex.Load(int3(x2,y0,0)).rgb);
float3 r1=0.25*toSrgb(srcTex.Load(int3(x0,y1,0)).rgb)+0.50*toSrgb(srcTex.Load(int3(x1,y1,0)).rgb)+0.25*toSrgb(srcTex.Load(int3(x2,y1,0)).rgb);
rgb=0.5*(r0+r1);
}
float cb=(128.0+224.0*dot(rgb,float3(-0.114572,-0.385428,0.5)))/255.0;
float cr=(128.0+224.0*dot(rgb,float3(0.5,-0.454153,-0.045847)))/255.0;
return saturate(float2(cb,cr));
}
float4 psTonemap(VSOut i):SV_Target{
float3 rgb=toSrgb(srcTex.Load(int3(int2(i.pos.xy),0)).rgb);
return float4(rgb,1.0);
}
float3 srgbToLinear(float3 c){
c=saturate(c);
float3 lo=c/12.92;
float3 hi=pow(max((c+0.055)/1.055,1e-6),2.4);
return lerp(lo,hi,step(0.04045,c));
}
float3 linearToPq(float3 nits2020){
const float m1=2610.0/16384.0;
const float m2=2523.0/32.0;
const float c1=3424.0/4096.0;
const float c2=2413.0/128.0;
const float c3=2392.0/128.0;
float3 y=saturate(max(nits2020,0.0)/10000.0);
float3 ym1=(y>0.0)?pow(max(y,1e-12),m1):0.0;
float3 base=saturate((c1+c2*ym1)/(1.0+c3*ym1));
return (y>0.0)?pow(max(base,1e-12),m2):0.0;
}
float3 toPq2020(float3 rgb){
if(mode==2u)return saturate(rgb);
float3 nits709=(mode==1u)?(max(rgb,0.0)*80.0):(srgbToLinear(rgb)*max(sdrWhiteScale,1.0)*80.0);
float3 nits2020=float3(
dot(nits709,float3(0.6274040,0.3292820,0.0433136)),
dot(nits709,float3(0.0690970,0.9195400,0.0113612)),
dot(nits709,float3(0.0163916,0.0880132,0.8955950)));
return linearToPq(nits2020);
}
float psYP010(VSOut i):SV_Target{
uint texW,texH;
srcTex.GetDimensions(texW,texH);
float3 pq;
if(texW==uint(dstWidth)&&texH==uint(dstHeight)){pq=toPq2020(srcTex.Load(int3(int2(i.pos.xy),0)).rgb);}
else{float2 uv=i.pos.xy/float2(dstWidth,dstHeight);pq=toPq2020(srcTex.SampleLevel(srcSampler,uv,0).rgb);}
float y10=round(clamp(64.0+876.0*dot(pq,float3(0.2627,0.6780,0.0593)),64.0,940.0));
return (y10*64.0)/65535.0;
}
float2 psUVP010(VSOut i):SV_Target{
uint texW,texH;
srcTex.GetDimensions(texW,texH);
float3 pq;
if(texW!=uint(dstWidth)||texH!=uint(dstHeight)){
float2 invDst=1.0/float2(dstWidth,dstHeight);
float2 base=float2(2.0,2.0)*floor(i.pos.xy);
float3 pqL=toPq2020(srcTex.SampleLevel(srcSampler,(base+float2(0.0,1.0))*invDst,0).rgb);
float3 pqR=toPq2020(srcTex.SampleLevel(srcSampler,(base+float2(1.0,1.0))*invDst,0).rgb);
pq=0.5*(pqL+pqR);
}else{
int2 p=2*int2(i.pos.xy);
int maxX=int(texW)-1;
int maxY=int(texH)-1;
int x0=max(p.x-1,0);
int x1=min(p.x,maxX);
int x2=min(p.x+1,maxX);
int y0=min(p.y,maxY);
int y1=min(p.y+1,maxY);
float3 r0=0.25*toPq2020(srcTex.Load(int3(x0,y0,0)).rgb)+0.50*toPq2020(srcTex.Load(int3(x1,y0,0)).rgb)+0.25*toPq2020(srcTex.Load(int3(x2,y0,0)).rgb);
float3 r1=0.25*toPq2020(srcTex.Load(int3(x0,y1,0)).rgb)+0.50*toPq2020(srcTex.Load(int3(x1,y1,0)).rgb)+0.25*toPq2020(srcTex.Load(int3(x2,y1,0)).rgb);
pq=0.5*(r0+r1);
}
float cb10=round(clamp(512.0+896.0*dot(pq,float3(-0.139630,-0.360370,0.5)),64.0,960.0));
float cr10=round(clamp(512.0+896.0*dot(pq,float3(0.5,-0.459786,-0.040214)),64.0,960.0));
return (float2(cb10,cr10)*64.0)/65535.0;
})";

DXGI_FORMAT resolveSrvFormat(DXGI_FORMAT format) {
    switch (format) {
        case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
        default: return format;
    }
}

UINT resolveColorMode(DXGI_FORMAT viewFormat, bool hdr) {
    if (viewFormat == DXGI_FORMAT_R16G16B16A16_FLOAT) return 1u;
    if (viewFormat == DXGI_FORMAT_R10G10B10A2_UNORM && hdr) return 2u;
    return 0u;
}

bool compileHlsl(const char* entry, const char* target, ComPtr<ID3DBlob>& blob) {
    ComPtr<ID3DBlob> errors;
    HRESULT hr = D3DCompile(kRgbToNv12Hlsl, sizeof(kRgbToNv12Hlsl) - 1, nullptr, nullptr, nullptr,
        entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &errors);
    return SUCCEEDED(hr) && blob;
}
} // namespace

bool Desktop::initNv12Shader() {
    auto resetNv12Only = [&]() {
        yRtv_.Reset();
        uvRtv_.Reset();
        yPs_.Reset();
        uvPs_.Reset();
        linearSampler_.Reset();
    };
    auto resetAll = [&]() {
        resetNv12Only();
        fullscreenVs_.Reset();
        tonemapPs_.Reset();
        colorParamsCb_.Reset();
        rasterizer_.Reset();
    };

    // Compile the shared HDR->SDR tonemap pipeline first.
    ComPtr<ID3DBlob> vsBlob, tmBlob;
    if (!compileHlsl("vsMain", "vs_4_0", vsBlob) ||
        !compileHlsl("psTonemap", "ps_4_0", tmBlob) ||
        FAILED(device_->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &fullscreenVs_)) ||
        FAILED(device_->CreatePixelShader(tmBlob->GetBufferPointer(), tmBlob->GetBufferSize(), nullptr, &tonemapPs_))) {
        resetAll();
        return false;
    }

    D3D11_BUFFER_DESC cbDesc{};
    cbDesc.ByteWidth = sizeof(ColorParams);
    cbDesc.Usage = D3D11_USAGE_DEFAULT;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(device_->CreateBuffer(&cbDesc, nullptr, &colorParamsCb_))) {
        resetAll();
        return false;
    }

    D3D11_RASTERIZER_DESC rast{};
    rast.FillMode = D3D11_FILL_SOLID;
    rast.CullMode = D3D11_CULL_NONE;
    rast.DepthClipEnable = FALSE;
    if (FAILED(device_->CreateRasterizerState(&rast, &rasterizer_))) {
        resetAll();
        return false;
    }

    D3D11_RENDER_TARGET_VIEW_DESC yDesc{};
    yDesc.Format = hdrOutput_ ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM;
    yDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    if (FAILED(device_->CreateRenderTargetView(surface_.Get(), &yDesc, &yRtv_))) {
        resetNv12Only();
        return false;
    }

    D3D11_RENDER_TARGET_VIEW_DESC uvDesc{};
    uvDesc.Format = hdrOutput_ ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM;
    uvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    if (FAILED(device_->CreateRenderTargetView(surface_.Get(), &uvDesc, &uvRtv_))) {
        resetNv12Only();
        return false;
    }

    ComPtr<ID3DBlob> yBlob, uvBlob;
    if (!compileHlsl(hdrOutput_ ? "psYP010" : "psY", "ps_4_0", yBlob) ||
        !compileHlsl(hdrOutput_ ? "psUVP010" : "psUV", "ps_4_0", uvBlob) ||
        FAILED(device_->CreatePixelShader(yBlob->GetBufferPointer(), yBlob->GetBufferSize(), nullptr, &yPs_)) ||
        FAILED(device_->CreatePixelShader(uvBlob->GetBufferPointer(), uvBlob->GetBufferSize(), nullptr, &uvPs_))) {
        resetNv12Only();
        return false;
    }

    D3D11_SAMPLER_DESC samp{};
    samp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    samp.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp.ComparisonFunc = D3D11_COMPARISON_NEVER;
    samp.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(device_->CreateSamplerState(&samp, &linearSampler_))) {
        resetNv12Only();
        return false;
    }
    colorConvertMode_ = hdrOutput_ ? "hlsl_bt2020_pq" : "hlsl_bt709";
    return true;
}

bool Desktop::initVideoProcessorFallback(UINT srcWidth, UINT srcHeight, std::string* err) {
    if (!setHrError(device_.As(&video_), "D3D video device", err)) return false;
    if (!setHrError(context_.As(&processorContext_), "D3D video context", err)) return false;
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC content{};
    content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    content.InputWidth = srcWidth;
    content.InputHeight = srcHeight;
    content.OutputWidth = width_;
    content.OutputHeight = height_;
    content.InputFrameRate = content.OutputFrameRate = {60, 1};
    content.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
    if (!setHrError(video_->CreateVideoProcessorEnumerator(&content, &formats_), "Video conversion formats", err)) return false;
    if (!setHrError(video_->CreateVideoProcessor(formats_.Get(), 0, &processor_), "Video processor", err)) return false;
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC view{};
    view.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    if (!setHrError(video_->CreateVideoProcessorOutputView(surface_.Get(), formats_.Get(), &view, &output_), "NV12 output view", err))
        return false;
    processorContext_->VideoProcessorSetStreamAutoProcessingMode(processor_.Get(), 0, FALSE);
    ComPtr<ID3D11VideoContext1> vc1;
    ComPtr<ID3D11VideoProcessorEnumerator1> enum1;
    BOOL supported = FALSE;
    if (SUCCEEDED(processorContext_.As(&vc1)) && SUCCEEDED(formats_.As(&enum1)) &&
        SUCCEEDED(enum1->CheckVideoProcessorFormatConversion(
            DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709,
            DXGI_FORMAT_NV12, DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709, &supported)) &&
        supported) {
        vc1->VideoProcessorSetStreamColorSpace1(processor_.Get(), 0, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
        vc1->VideoProcessorSetOutputColorSpace1(processor_.Get(), DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);
        colorConvertMode_ = "video_processor_cs1";
    } else {
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE rgb{};
        rgb.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
        processorContext_->VideoProcessorSetStreamColorSpace(processor_.Get(), 0, &rgb);
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE color{};
        color.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
        color.YCbCr_Matrix = 1; // BT.709
        processorContext_->VideoProcessorSetOutputColorSpace(processor_.Get(), &color);
        colorConvertMode_ = "video_processor_legacy";
    }
    return true;
}

ID3D11Texture2D* Desktop::tonemapToBgra(ID3D11Texture2D* texture, const D3D11_TEXTURE2D_DESC& srcDesc) {
    if (!ensureCompositedSurface(srcDesc.Width, srcDesc.Height)) return nullptr;
    if (texture == composited_.Get()) return composited_.Get();
    if (srcDesc.Format == DXGI_FORMAT_B8G8R8A8_UNORM) {
        context_->CopyResource(composited_.Get(), texture);
        return composited_.Get();
    }
    if (!fullscreenVs_ || !tonemapPs_ || !colorParamsCb_ || !compositedRtv_) {
        return nullptr;
    }
    ID3D11ShaderResourceView* srv = resolveSourceSrv(texture, srcDesc, nullptr);
    if (!srv) return nullptr;
    const DXGI_FORMAT viewFormat = resolveSrvFormat(srcDesc.Format);
    const ColorParams params{resolveColorMode(viewFormat, hdr_), sdrWhiteScale_,
                             static_cast<float>(srcDesc.Width), static_cast<float>(srcDesc.Height)};
    context_->UpdateSubresource(colorParamsCb_.Get(), 0, nullptr, &params, 0, 0);

    ID3D11Buffer* cb = colorParamsCb_.Get();
    ID3D11RenderTargetView* rtv = compositedRtv_.Get();
    D3D11_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(srcDesc.Width), static_cast<float>(srcDesc.Height), 0.0f, 1.0f};
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->RSSetState(rasterizer_.Get());
    context_->RSSetViewports(1, &vp);
    context_->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
    context_->OMSetDepthStencilState(nullptr, 0);
    context_->OMSetRenderTargets(1, &rtv, nullptr);
    context_->VSSetShader(fullscreenVs_.Get(), nullptr, 0);
    context_->PSSetConstantBuffers(0, 1, &cb);
    context_->PSSetShaderResources(0, 1, &srv);
    context_->PSSetShader(tonemapPs_.Get(), nullptr, 0);
    context_->Draw(3, 0);

    ID3D11RenderTargetView* nullRtv = nullptr;
    ID3D11ShaderResourceView* nullSrv = nullptr;
    context_->OMSetRenderTargets(1, &nullRtv, nullptr);
    context_->PSSetShaderResources(0, 1, &nullSrv);
    return composited_.Get();
}

ID3D11ShaderResourceView* Desktop::resolveSourceSrv(ID3D11Texture2D* texture,
    const D3D11_TEXTURE2D_DESC& srcDesc, std::string* err) {
    if (texture == composited_.Get() && compositedSrv_) {
        return compositedSrv_.Get();
    }
    const DXGI_FORMAT viewFormat = resolveSrvFormat(srcDesc.Format);
    if (texture == cachedSrcTex_.Get() && viewFormat == cachedSrcFormat_ && cachedSrcSrv_) {
        return cachedSrcSrv_.Get();
    }
    if ((srcDesc.BindFlags & D3D11_BIND_SHADER_RESOURCE) != 0) {
        D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
        const D3D11_SHADER_RESOURCE_VIEW_DESC* descPtr = nullptr;
        if (viewFormat != srcDesc.Format) {
            srvDesc.Format = viewFormat;
            srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            srvDesc.Texture2D.MipLevels = 1;
            descPtr = &srvDesc;
        }
        ComPtr<ID3D11ShaderResourceView> srv;
        if (SUCCEEDED(device_->CreateShaderResourceView(texture, descPtr, &srv))) {
            cachedSrcTex_ = texture;
            cachedSrcFormat_ = viewFormat;
            cachedSrcSrv_ = std::move(srv);
            return cachedSrcSrv_.Get();
        }
    }
    bool recreate = !srvScratch_ || !srvScratchView_;
    if (!recreate) {
        D3D11_TEXTURE2D_DESC cached{};
        srvScratch_->GetDesc(&cached);
        recreate = (cached.Width != srcDesc.Width || cached.Height != srcDesc.Height || cached.Format != viewFormat);
    }
    if (recreate) {
        srvScratch_.Reset();
        srvScratchView_.Reset();
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = srcDesc.Width;
        desc.Height = srcDesc.Height;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = viewFormat;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (!setHrError(device_->CreateTexture2D(&desc, nullptr, &srvScratch_), "Create NV12 shader scratch texture", err))
            return nullptr;
        if (!setHrError(device_->CreateShaderResourceView(srvScratch_.Get(), nullptr, &srvScratchView_), "Create NV12 shader scratch SRV", err))
            return nullptr;
    }
    context_->CopyResource(srvScratch_.Get(), texture);
    return srvScratchView_.Get();
}

bool Desktop::convertWithShader(ID3D11Texture2D* texture, std::string* err) {
    D3D11_TEXTURE2D_DESC srcDesc{};
    texture->GetDesc(&srcDesc);

    ID3D11ShaderResourceView* srv = resolveSourceSrv(texture, srcDesc, err);
    if (!srv) return false;

    const DXGI_FORMAT viewFormat = resolveSrvFormat(srcDesc.Format);
    const ColorParams params{resolveColorMode(viewFormat, hdr_), sdrWhiteScale_,
                             static_cast<float>(width_), static_cast<float>(height_)};
    context_->UpdateSubresource(colorParamsCb_.Get(), 0, nullptr, &params, 0, 0);

    ID3D11Buffer* cb = colorParamsCb_.Get();
    ID3D11SamplerState* sampler = linearSampler_.Get();
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->RSSetState(rasterizer_.Get());
    context_->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
    context_->OMSetDepthStencilState(nullptr, 0);
    context_->VSSetShader(fullscreenVs_.Get(), nullptr, 0);
    context_->PSSetConstantBuffers(0, 1, &cb);
    context_->PSSetSamplers(0, 1, &sampler);
    context_->PSSetShaderResources(0, 1, &srv);

    // Y Pass (width_ x height_)
    D3D11_VIEWPORT yVp{0.0f, 0.0f, static_cast<float>(width_), static_cast<float>(height_), 0.0f, 1.0f};
    ID3D11RenderTargetView* rtv = yRtv_.Get();
    context_->RSSetViewports(1, &yVp);
    context_->OMSetRenderTargets(1, &rtv, nullptr);
    context_->PSSetShader(yPs_.Get(), nullptr, 0);
    context_->Draw(3, 0);

    // UV Pass ((width_ / 2) x (height_ / 2))
    D3D11_VIEWPORT uvVp{0.0f, 0.0f, static_cast<float>(width_ / 2), static_cast<float>(height_ / 2), 0.0f, 1.0f};
    rtv = uvRtv_.Get();
    context_->RSSetViewports(1, &uvVp);
    context_->OMSetRenderTargets(1, &rtv, nullptr);
    context_->PSSetShader(uvPs_.Get(), nullptr, 0);
    context_->Draw(3, 0);

    ID3D11RenderTargetView* nullRtv = nullptr;
    ID3D11ShaderResourceView* nullSrv = nullptr;
    context_->OMSetRenderTargets(1, &nullRtv, nullptr);
    context_->PSSetShaderResources(0, 1, &nullSrv);
    return true;
}

bool Desktop::convert(ID3D11Texture2D* texture, std::string* err) {
    if (yRtv_ && uvRtv_ && fullscreenVs_ && yPs_ && uvPs_ && colorParamsCb_) {
        return convertWithShader(texture, err);
    }
    D3D11_TEXTURE2D_DESC srcDesc{};
    texture->GetDesc(&srcDesc);
    const DXGI_FORMAT viewFormat = resolveSrvFormat(srcDesc.Format);
    if (resolveColorMode(viewFormat, hdr_) != 0 || srcDesc.Format != DXGI_FORMAT_B8G8R8A8_UNORM) {
        ID3D11Texture2D* mapped = tonemapToBgra(texture, srcDesc);
        if (!mapped) {
            if (err) *err = "Tone-map HDR desktop texture failed";
            return false;
        }
        texture = mapped;
    }
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC view{};
    view.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11VideoProcessorInputView> input;
    if (!setHrError(video_->CreateVideoProcessorInputView(texture, formats_.Get(), &view, &input), "Desktop input view", err))
        return false;
    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = input.Get();
    return setHrError(processorContext_->VideoProcessorBlt(processor_.Get(), output_.Get(), 0, 1, &stream), "Convert desktop to NV12", err);
}
} // namespace tv
