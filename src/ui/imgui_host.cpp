#include "ui/imgui_host.h"

#include <filesystem>

#include <SDL3/SDL.h>

#include "backends/imgui_impl_dx11.h"
#include "backends/imgui_impl_sdl3.h"
#include "imgui.h"
#include "ui/app_icon.h"

namespace p3fes::ui {

namespace {

ImFont* g_heading = nullptr;

bool exists(const char* path) {
    std::error_code ec;
    return std::filesystem::exists(path, ec);
}

// One accent (a muted indigo) over neutral charcoal; everything else is a shade of the two.
void apply_style() {
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowPadding = ImVec2(18, 16);
    s.FramePadding = ImVec2(10, 6);
    s.ItemSpacing = ImVec2(10, 8);
    s.ItemInnerSpacing = ImVec2(8, 6);
    s.CellPadding = ImVec2(8, 5);
    s.IndentSpacing = 18;
    s.ScrollbarSize = 12;
    s.GrabMinSize = 12;
    s.WindowRounding = 8, s.ChildRounding = 6, s.FrameRounding = 6, s.PopupRounding = 6;
    s.ScrollbarRounding = 6, s.GrabRounding = 6, s.TabRounding = 6;
    s.WindowBorderSize = 1, s.FrameBorderSize = 0, s.PopupBorderSize = 1, s.TabBorderSize = 0;
    s.SeparatorTextBorderSize = 1;
    s.SeparatorTextPadding = ImVec2(0, 4);
    s.WindowTitleAlign = ImVec2(0.0f, 0.5f);

    const ImVec4 accent(0.42f, 0.48f, 0.86f, 1.0f);
    const auto with_alpha = [](ImVec4 c, float a) { return ImVec4(c.x, c.y, c.z, a); };
    ImVec4* c = s.Colors;
    c[ImGuiCol_Text] = ImVec4(0.92f, 0.92f, 0.95f, 1.0f);
    c[ImGuiCol_TextDisabled] = ImVec4(0.56f, 0.57f, 0.64f, 1.0f);
    c[ImGuiCol_WindowBg] = ImVec4(0.085f, 0.088f, 0.11f, 0.97f);
    c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_PopupBg] = ImVec4(0.11f, 0.115f, 0.145f, 0.98f);
    c[ImGuiCol_Border] = ImVec4(1, 1, 1, 0.08f);
    c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_FrameBg] = ImVec4(0.155f, 0.16f, 0.20f, 1.0f);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.20f, 0.21f, 0.27f, 1.0f);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.24f, 0.25f, 0.33f, 1.0f);
    c[ImGuiCol_TitleBg] = ImVec4(0.105f, 0.11f, 0.14f, 1.0f);
    c[ImGuiCol_TitleBgActive] = ImVec4(0.105f, 0.11f, 0.14f, 1.0f);
    c[ImGuiCol_TitleBgCollapsed] = ImVec4(0.105f, 0.11f, 0.14f, 1.0f);
    c[ImGuiCol_MenuBarBg] = ImVec4(0.105f, 0.11f, 0.14f, 1.0f);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(1, 1, 1, 0.12f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(1, 1, 1, 0.20f);
    c[ImGuiCol_ScrollbarGrabActive] = with_alpha(accent, 0.8f);
    c[ImGuiCol_CheckMark] = accent;
    c[ImGuiCol_SliderGrab] = accent;
    c[ImGuiCol_SliderGrabActive] = ImVec4(0.55f, 0.61f, 0.95f, 1.0f);
    c[ImGuiCol_Button] = ImVec4(0.19f, 0.20f, 0.26f, 1.0f);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.26f, 0.28f, 0.37f, 1.0f);
    c[ImGuiCol_ButtonActive] = with_alpha(accent, 0.85f);
    c[ImGuiCol_Header] = with_alpha(accent, 0.30f);
    c[ImGuiCol_HeaderHovered] = with_alpha(accent, 0.42f);
    c[ImGuiCol_HeaderActive] = with_alpha(accent, 0.60f);
    c[ImGuiCol_Separator] = ImVec4(1, 1, 1, 0.10f);
    c[ImGuiCol_SeparatorHovered] = with_alpha(accent, 0.6f);
    c[ImGuiCol_SeparatorActive] = accent;
    c[ImGuiCol_ResizeGrip] = ImVec4(1, 1, 1, 0.06f);
    c[ImGuiCol_ResizeGripHovered] = with_alpha(accent, 0.5f);
    c[ImGuiCol_ResizeGripActive] = accent;
    c[ImGuiCol_Tab] = ImVec4(0.13f, 0.135f, 0.17f, 1.0f);
    c[ImGuiCol_TabHovered] = ImVec4(0.24f, 0.26f, 0.38f, 1.0f);
    c[ImGuiCol_TabSelected] = ImVec4(0.20f, 0.22f, 0.33f, 1.0f);
    c[ImGuiCol_TabSelectedOverline] = accent;
    c[ImGuiCol_TabDimmed] = c[ImGuiCol_Tab];
    c[ImGuiCol_TabDimmedSelected] = c[ImGuiCol_TabSelected];
    c[ImGuiCol_TabDimmedSelectedOverline] = with_alpha(accent, 0.5f);
    c[ImGuiCol_TableHeaderBg] = ImVec4(0.13f, 0.135f, 0.17f, 1.0f);
    c[ImGuiCol_TableBorderStrong] = ImVec4(1, 1, 1, 0.08f);
    c[ImGuiCol_TableBorderLight] = ImVec4(1, 1, 1, 0.05f);
    c[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TableRowBgAlt] = ImVec4(1, 1, 1, 0.025f);
    c[ImGuiCol_TextSelectedBg] = with_alpha(accent, 0.35f);
    c[ImGuiCol_NavCursor] = accent;
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0.55f);
}

} // namespace

ImFont* heading_font() { return g_heading; }

bool ImGuiHost::init(SDL_Window* window, ID3D11Device* device, ID3D11DeviceContext* context) {
    if (ready_) return true;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // no layout file: the overlay is the same every time
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    // Windows' own UI font (Segoe UI, and its semibold for headings) when the machine has it, else ImGui's default. The
    // default has no kana, kanji or full-width letters, which the titles of saves use (icon.sys is Shift-JIS): a Japanese
    // system font is merged into the main font when the machine has one (glyphs are made on demand).
    const bool segoe = exists("C:/Windows/Fonts/segoeui.ttf");
    if (!segoe || !io.Fonts->AddFontFromFileTTF("C:/Windows/Fonts/segoeui.ttf", 0.0f)) io.Fonts->AddFontDefault();
    for (const char* path : {"C:/Windows/Fonts/YuGothM.ttc", "C:/Windows/Fonts/meiryo.ttc", "C:/Windows/Fonts/msgothic.ttc"}) {
        if (!exists(path)) continue;
        ImFontConfig merge;
        merge.MergeMode = true;
        if (io.Fonts->AddFontFromFileTTF(path, 0.0f, &merge)) break;
    }
    g_heading = segoe && exists("C:/Windows/Fonts/seguisb.ttf") ? io.Fonts->AddFontFromFileTTF("C:/Windows/Fonts/seguisb.ttf", 0.0f)
                                                               : nullptr;
    ImGui::StyleColorsDark();
    apply_style();
    ImGuiStyle& style = ImGui::GetStyle();
    style.FontSizeBase = segoe ? 17.0f : 13.0f;
    base_scale_ = segoe ? 1.0f : 1.35f; // the default font is small
    if (!ImGui_ImplSDL3_InitForD3D(window) || !ImGui_ImplDX11_Init(device, context)) {
        ImGui::DestroyContext();
        return false;
    }
    ready_ = true;
    device_ = device;
    context_ = context;
    set_scale(SDL_GetWindowDisplayScale(window) * base_scale_);
    return true;
}

void ImGuiHost::set_scale(float scale) {
    if (!ready_ || scale <= 0 || scale == scale_) return;
    scale_ = scale;
    ImGui::GetStyle().FontScaleMain = scale;
}

Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> ImGuiHost::texture(u32 width, u32 height, std::span<const u8> rgba) {
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
    if (!ready_ || !width || !height || rgba.size() != u64(width) * height * 4) return view;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = width;
    td.Height = height;
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA data{rgba.data(), width * 4, 0};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> image;
    if (SUCCEEDED(device_->CreateTexture2D(&td, &data, &image)))
        device_->CreateShaderResourceView(image.Get(), nullptr, &view);
    return view;
}

ID3D11ShaderResourceView* ImGuiHost::icon(u32 pixels) {
    if (!ready_ || pixels == 0) return nullptr;
    if (pixels != icon_pixels_) {
        icon_pixels_ = pixels;
        icon_ = texture(pixels, pixels, app_icon_rgba(pixels));
    }
    return icon_.Get();
}

void ImGuiHost::shutdown() {
    if (!ready_) return;
    icon_.Reset();
    icon_pixels_ = 0;
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    ready_ = false;
    scale_ = 0; // the next context starts at 1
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
