#define COBJMACROS
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "nv2a_pgraph_d3d11_projective.h"

static const char projective_shader[] =
    "cbuffer Draw : register(b0) { float2 viewport; float2 extent; uint alphaFunc; uint alphaRef; uint2 addressMode; uint linearFilter; };"
    "Texture2D material : register(t0); SamplerState filterState : register(s0);"
    "struct V { float4 p : POSITION; float2 uv : TEXCOORD; float4 color : COLOR; };"
    "struct P { float4 p : SV_POSITION; float2 uv : TEXCOORD; float4 color : COLOR; };"
    "P vs(V v) { P r; float w = 1.0 / v.p.w;"
    " r.p = float4(v.p.x * 2 / viewport.x - 1, 1 - v.p.y * 2 / viewport.y,"
    " v.p.z / 16777215.0, 1) * w; r.uv = linearFilter ? v.uv / extent : v.uv; r.color = v.color; return r; }"
    /* Match the software point path: floor in texel space before addressing. */
    "int point_address(float coordinate, int size, uint mode) {"
    " int texel = (int)floor(coordinate);"
    " if (mode == 3) return clamp(texel, 0, size - 1);"
    " int period = mode == 2 ? size * 2 : size;"
    " int index = texel % period;"
    " if (index < 0) index += period;"
    " return index < size ? index : period - 1 - index; }"
    "float4 ps(P p) : SV_TARGET {"
    " float4 sampled;"
    " if (linearFilter) sampled = material.Sample(filterState, p.uv);"
    " else sampled = material.Load(int3(point_address(p.uv.x, (int)extent.x, addressMode.x),"
    "                                  point_address(p.uv.y, (int)extent.y, addressMode.y), 0));"
    " float4 texel = floor(sampled * 255.0 + 0.5) / 255.0;"
    " float4 c = saturate(2 * texel * p.color); uint a = (uint)floor(c.a * 255 + 0.5);"
    " bool alpha_pass = alphaFunc == 7 || (alphaFunc == 1 && a < alphaRef)"
    " || (alphaFunc == 2 && a == alphaRef) || (alphaFunc == 3 && a <= alphaRef)"
    " || (alphaFunc == 4 && a > alphaRef) || (alphaFunc == 5 && a != alphaRef)"
    " || (alphaFunc == 6 && a >= alphaRef); if (!alpha_pass) discard; return c; }";

static HRESULT read_surface(ID3D11Device *device, ID3D11DeviceContext *context,
                            ID3D11Texture2D *source, uint32_t *pixels)
{
    D3D11_TEXTURE2D_DESC desc;
    ID3D11Texture2D *staging = NULL;
    D3D11_MAPPED_SUBRESOURCE map;
    ID3D11Texture2D_GetDesc(source, &desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    HRESULT hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &staging);
    if (FAILED(hr)) return hr;
    ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)staging, (ID3D11Resource *)source);
    hr = ID3D11DeviceContext_Map(context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &map);
    if (SUCCEEDED(hr)) {
        for (uint32_t y = 0; y < desc.Height; ++y)
            memcpy(pixels + (size_t)y * desc.Width,
                   (const uint8_t *)map.pData + (size_t)y * map.RowPitch, desc.Width * 4u);
        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);
    }
    ID3D11Texture2D_Release(staging);
    return hr;
}

long pgraph_d3d11_projective_compare(const PgraphProjectiveDraw *d,
                                    const PgraphProjectiveVertex *vertices,
                                    const void *bc1, const uint32_t *color_in,
                                    const uint32_t *depth_in, uint32_t *color_out,
                                    uint32_t *depth_out, unsigned *hardware_vendor)
{
    if (!d || !vertices || !bc1 || !color_in || !depth_in || !color_out || !depth_out ||
        !d->width || !d->height || d->width > 4096 || d->height > 4096 ||
        d->left >= d->right || d->top >= d->bottom || d->right > d->width || d->bottom > d->height ||
        !d->texture_width || !d->texture_height || d->texture_width > 4096 || d->texture_height > 4096 ||
        (d->texture_width & 3) || (d->texture_height & 3) ||
        !d->mip_count || d->mip_count > PGRAPH_PROJECTIVE_MIPS ||
        d->filter_linear > 1 || (!d->filter_linear && (d->mip_first || d->mip_last)) ||
        d->mip_first > d->mip_last || d->mip_last >= d->mip_count ||
        d->address_u < 1 || d->address_u > 3 || d->address_v < 1 || d->address_v > 3 ||
        d->depth_func > 7 || d->depth_write > 1 || d->alpha_func > 7 || d->alpha_ref > 255 ||
        !d->vertex_count || d->vertex_count % 3 || d->vertex_count > 100000)
        return E_INVALIDARG;

    D3D11_SUBRESOURCE_DATA mips[PGRAPH_PROJECTIVE_MIPS] = {0};
    uint32_t width = d->texture_width, height = d->texture_height, offset = 0;
    for (uint32_t i = 0; i < d->mip_count; ++i) {
        uint32_t row = ((width + 3) / 4) * 8;
        uint32_t bytes = row * ((height + 3) / 4);
        if (offset > d->texture_bytes || bytes > d->texture_bytes - offset ||
            (width == 1 && height == 1 && i + 1 < d->mip_count)) return E_INVALIDARG;
        mips[i].pSysMem = (const uint8_t *)bc1 + offset;
        mips[i].SysMemPitch = row;
        offset += bytes;
        if (width > 1) width /= 2;
        if (height > 1) height /= 2;
    }
    if (offset != d->texture_bytes) return E_INVALIDARG;
    for (uint32_t i = 0; i < d->vertex_count; ++i) {
        const PgraphProjectiveVertex *vertex = &vertices[i];
        if (!(vertex->position[3] > 0) || !isfinite(vertex->position[3]) ||
            !isfinite(vertex->uv[0]) || !isfinite(vertex->uv[1]) ||
            (!d->filter_linear &&
             (fabsf(vertex->uv[0]) >= 0x1p30f || fabsf(vertex->uv[1]) >= 0x1p30f)))
            return E_INVALIDARG;
    }

    ID3D11Device *device = NULL;
    ID3D11DeviceContext *context = NULL;
    ID3DBlob *vs_code = NULL, *ps_code = NULL;
    ID3D11VertexShader *vs = NULL;
    ID3D11PixelShader *ps = NULL;
    ID3D11InputLayout *layout = NULL;
    ID3D11Buffer *vb = NULL, *cb = NULL;
    ID3D11Texture2D *target = NULL, *depth = NULL, *texture = NULL;
    ID3D11RenderTargetView *rtv = NULL;
    ID3D11DepthStencilView *dsv = NULL;
    ID3D11ShaderResourceView *srv = NULL;
    ID3D11RasterizerState *raster = NULL;
    ID3D11DepthStencilState *depth_state = NULL;
    ID3D11SamplerState *sampler = NULL;
    uint32_t *packed = malloc((size_t)d->width * d->height * sizeof(*packed));
    if (!packed) return E_OUTOFMEMORY;
    for (size_t i = 0; i < (size_t)d->width * d->height; ++i)
        packed[i] = (depth_in[i] >> 8) | (depth_in[i] << 24);

    HRESULT hr;
#define CHECK(expression) do { hr = (expression); if (FAILED(hr)) goto done; } while (0)
    CHECK(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0,
                           D3D11_SDK_VERSION, &device, NULL, &context));
    if (hardware_vendor) {
        IDXGIDevice *dxgi = NULL;
        IDXGIAdapter *adapter = NULL;
        DXGI_ADAPTER_DESC adapter_desc;
        *hardware_vendor = 0;
        if (SUCCEEDED(ID3D11Device_QueryInterface(device, &IID_IDXGIDevice, (void **)&dxgi))) {
            if (SUCCEEDED(IDXGIDevice_GetAdapter(dxgi, &adapter))) {
                if (SUCCEEDED(IDXGIAdapter_GetDesc(adapter, &adapter_desc)))
                    *hardware_vendor = adapter_desc.VendorId;
                IDXGIAdapter_Release(adapter);
            }
            IDXGIDevice_Release(dxgi);
        }
    }
    CHECK(D3DCompile(projective_shader, sizeof(projective_shader) - 1, NULL, NULL, NULL,
                     "vs", "vs_4_0", 0, 0, &vs_code, NULL));
    CHECK(D3DCompile(projective_shader, sizeof(projective_shader) - 1, NULL, NULL, NULL,
                     "ps", "ps_4_0", 0, 0, &ps_code, NULL));
    CHECK(ID3D11Device_CreateVertexShader(device, ID3D10Blob_GetBufferPointer(vs_code),
                                         ID3D10Blob_GetBufferSize(vs_code), NULL, &vs));
    CHECK(ID3D11Device_CreatePixelShader(device, ID3D10Blob_GetBufferPointer(ps_code),
                                        ID3D10Blob_GetBufferSize(ps_code), NULL, &ps));
    const D3D11_INPUT_ELEMENT_DESC elements[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0}
    };
    CHECK(ID3D11Device_CreateInputLayout(device, elements, 3, ID3D10Blob_GetBufferPointer(vs_code),
                                        ID3D10Blob_GetBufferSize(vs_code), &layout));
    const struct {
        float viewport[2], extent[2];
        uint32_t alpha_func, alpha_ref, address_u, address_v;
        uint32_t filter_linear, padding[3];
    } constants = {{(float)d->width, (float)d->height},
                   {(float)d->texture_width, (float)d->texture_height}, d->alpha_func, d->alpha_ref,
                   d->address_u, d->address_v, d->filter_linear};
    D3D11_BUFFER_DESC bd = {sizeof(constants), D3D11_USAGE_IMMUTABLE, D3D11_BIND_CONSTANT_BUFFER};
    D3D11_SUBRESOURCE_DATA init = {&constants, 0, 0};
    CHECK(ID3D11Device_CreateBuffer(device, &bd, &init, &cb));
    bd.ByteWidth = d->vertex_count * sizeof(*vertices);
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    init.pSysMem = vertices;
    CHECK(ID3D11Device_CreateBuffer(device, &bd, &init, &vb));

    D3D11_TEXTURE2D_DESC td = {d->width, d->height, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM,
                              {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
    init.pSysMem = color_in;
    init.SysMemPitch = d->width * 4;
    CHECK(ID3D11Device_CreateTexture2D(device, &td, &init, &target));
    CHECK(ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)target, NULL, &rtv));
    td.Format = DXGI_FORMAT_R24G8_TYPELESS;
    td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    init.pSysMem = packed;
    CHECK(ID3D11Device_CreateTexture2D(device, &td, &init, &depth));
    const D3D11_DEPTH_STENCIL_VIEW_DESC view = {DXGI_FORMAT_D24_UNORM_S8_UINT, D3D11_DSV_DIMENSION_TEXTURE2D};
    CHECK(ID3D11Device_CreateDepthStencilView(device, (ID3D11Resource *)depth, &view, &dsv));
    td.Width = d->texture_width;
    td.Height = d->texture_height;
    td.MipLevels = d->mip_count;
    td.Format = DXGI_FORMAT_BC1_UNORM;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    CHECK(ID3D11Device_CreateTexture2D(device, &td, mips, &texture));
    CHECK(ID3D11Device_CreateShaderResourceView(device, (ID3D11Resource *)texture, NULL, &srv));

    const D3D11_RASTERIZER_DESC rs = {.FillMode = D3D11_FILL_SOLID, .CullMode = D3D11_CULL_NONE,
                                    .DepthClipEnable = TRUE, .ScissorEnable = TRUE};
    CHECK(ID3D11Device_CreateRasterizerState(device, &rs, &raster));
    const D3D11_DEPTH_STENCIL_DESC ds = {.DepthEnable = TRUE,
        .DepthWriteMask = d->depth_write ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO,
        .DepthFunc = (D3D11_COMPARISON_FUNC)(1 + d->depth_func)};
    CHECK(ID3D11Device_CreateDepthStencilState(device, &ds, &depth_state));
    static const D3D11_TEXTURE_ADDRESS_MODE address[] = {D3D11_TEXTURE_ADDRESS_WRAP,
        D3D11_TEXTURE_ADDRESS_MIRROR, D3D11_TEXTURE_ADDRESS_CLAMP};
    const D3D11_SAMPLER_DESC sd = {.Filter = d->filter_linear ? D3D11_FILTER_MIN_MAG_MIP_LINEAR :
                  D3D11_FILTER_MIN_MAG_MIP_POINT,
        .AddressU = address[d->address_u - 1], .AddressV = address[d->address_v - 1],
        .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP, .MaxAnisotropy = 1,
        .ComparisonFunc = D3D11_COMPARISON_ALWAYS, .MinLOD = (float)d->mip_first, .MaxLOD = (float)d->mip_last};
    CHECK(ID3D11Device_CreateSamplerState(device, &sd, &sampler));

    const D3D11_VIEWPORT vp = {0, 0, (float)d->width, (float)d->height, 0, 1};
    const D3D11_RECT scissor = {(LONG)d->left, (LONG)d->top, (LONG)d->right, (LONG)d->bottom};
    const UINT stride = sizeof(*vertices), start = 0;
    ID3D11DeviceContext_IASetInputLayout(context, layout);
    ID3D11DeviceContext_IASetVertexBuffers(context, 0, 1, &vb, &stride, &start);
    ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_RSSetState(context, raster);
    ID3D11DeviceContext_RSSetViewports(context, 1, &vp);
    ID3D11DeviceContext_RSSetScissorRects(context, 1, &scissor);
    ID3D11DeviceContext_OMSetRenderTargets(context, 1, &rtv, dsv);
    ID3D11DeviceContext_OMSetDepthStencilState(context, depth_state, 0);
    ID3D11DeviceContext_VSSetShader(context, vs, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(context, 0, 1, &cb);
    ID3D11DeviceContext_PSSetShader(context, ps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(context, 0, 1, &cb);
    ID3D11DeviceContext_PSSetShaderResources(context, 0, 1, &srv);
    ID3D11DeviceContext_PSSetSamplers(context, 0, 1, &sampler);
    ID3D11DeviceContext_Draw(context, d->vertex_count, 0);
    ID3D11DeviceContext_OMSetRenderTargets(context, 0, NULL, NULL);
    CHECK(read_surface(device, context, target, color_out));
    CHECK(read_surface(device, context, depth, packed));
    for (size_t i = 0; i < (size_t)d->width * d->height; ++i)
        depth_out[i] = (packed[i] << 8) | (packed[i] >> 24);
done:
    if (context) ID3D11DeviceContext_ClearState(context);
#define RELEASE(object) do { if (object) IUnknown_Release((IUnknown *)(object)); } while (0)
    RELEASE(sampler); RELEASE(depth_state); RELEASE(raster); RELEASE(srv); RELEASE(dsv);
    RELEASE(rtv); RELEASE(texture); RELEASE(depth); RELEASE(target); RELEASE(cb); RELEASE(vb);
    RELEASE(layout); RELEASE(ps); RELEASE(vs); RELEASE(ps_code); RELEASE(vs_code);
    RELEASE(context); RELEASE(device);
#undef RELEASE
#undef CHECK
    free(packed);
    return hr;
}
