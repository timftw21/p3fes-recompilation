// DESIGN.txt section 4: no shader is compiled at run time. Dear ImGui's Direct3D 11 backend compiles two small shaders
// with D3DCompile() the first time it draws; its source file is built with D3DCompile renamed to the function below
// (CMakeLists.txt), which hands back the bytecode FXC produced at build time from src/ui/shaders/imgui_vs.hlsl and
// imgui_ps.hlsl (the same text the backend carries). The vendored backend is otherwise unchanged.

#include <atomic>
#include <cstring>

#include <d3d11.h>

#include "imgui_ps.h"
#include "imgui_vs.h"

namespace {

class Blob final : public ID3DBlob {
public:
    Blob(const void* data, size_t size) : data_(data), size_(size) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ID3DBlob)) {
            *out = static_cast<ID3DBlob*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++count_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG n = --count_;
        if (n == 0) delete this;
        return n;
    }
    LPVOID STDMETHODCALLTYPE GetBufferPointer() override { return const_cast<void*>(data_); }
    SIZE_T STDMETHODCALLTYPE GetBufferSize() override { return size_; }

private:
    const void* data_;
    size_t size_;
    std::atomic<ULONG> count_{1};
};

} // namespace

extern "C" HRESULT WINAPI p3fes_precompiled_imgui_shader(LPCVOID, SIZE_T, LPCSTR, CONST D3D_SHADER_MACRO*, ID3DInclude*,
                                                         LPCSTR, LPCSTR target, UINT, UINT, ID3DBlob** code,
                                                         ID3DBlob** errors) {
    if (errors) *errors = nullptr;
    if (!code || !target) return E_INVALIDARG;
    if (std::strncmp(target, "vs_", 3) == 0)
        *code = new Blob(g_imgui_vs, sizeof(g_imgui_vs));
    else if (std::strncmp(target, "ps_", 3) == 0)
        *code = new Blob(g_imgui_ps, sizeof(g_imgui_ps));
    else
        return E_INVALIDARG;
    return S_OK;
}
