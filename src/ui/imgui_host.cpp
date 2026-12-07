#include "ui/imgui_host.h"

#include <filesystem>

#include <SDL3/SDL.h>

#include "backends/imgui_impl_dx11.h"
#include "backends/imgui_impl_sdl3.h"
#include "imgui.h"

namespace p3fes::ui {

bool ImGuiHost::init(SDL_Window* window, ID3D11Device* device, ID3D11DeviceContext* context) {
    if (ready_) return true;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // no layout file: the overlay is the same every time
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    // The default font has no kana, kanji or full-width letters, which the titles of saves use (icon.sys is Shift-JIS):
    // a Japanese system font is merged in when the machine has one (glyphs are made on demand).
    io.Fonts->AddFontDefault();
    for (const char* path : {"C:/Windows/Fonts/YuGothM.ttc", "C:/Windows/Fonts/meiryo.ttc", "C:/Windows/Fonts/msgothic.ttc"}) {
        std::error_code ec;
        if (!std::filesystem::exists(path, ec)) continue;
        ImFontConfig merge;
        merge.MergeMode = true;
        if (io.Fonts->AddFontFromFileTTF(path, 0.0f, &merge)) break;
    }
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 6.0f;
    style.FrameRounding = 4.0f;
    style.TabRounding = 4.0f;
    style.Colors[ImGuiCol_WindowBg] = ImVec4(0.07f, 0.07f, 0.10f, 0.94f);
    if (!ImGui_ImplSDL3_InitForD3D(window) || !ImGui_ImplDX11_Init(device, context)) {
        ImGui::DestroyContext();
        return false;
    }
    ready_ = true;
    context_ = context;
    set_scale(SDL_GetWindowDisplayScale(window) * 1.35f);
    return true;
}

void ImGuiHost::set_scale(float scale) {
    if (!ready_ || scale <= 0 || scale == scale_) return;
    scale_ = scale;
    ImGui::GetStyle().FontScaleMain = scale;
}

void ImGuiHost::shutdown() {
    if (!ready_) return;
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    ready_ = false;
}

void ImGuiHost::process_event(const SDL_Event& event) {
    if (ready_) ImGui_ImplSDL3_ProcessEvent(&event);
}

void ImGuiHost::begin_frame() {
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
}

void ImGuiHost::render(ID3D11RenderTargetView* target) {
    ImGui::Render();
    ID3D11RenderTargetView* views[1] = {target};
    context_->OMSetRenderTargets(1, views, nullptr);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
}

} // namespace p3fes::ui
