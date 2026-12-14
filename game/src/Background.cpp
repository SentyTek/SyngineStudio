// ╒═════════════════════ Background.cpp ═╕
// │ Syngine Studio                       │
// │ Created 2026-09-07                   │
// ├──────────────────────────────────────┤
// │ Copyright (c) SentyTek 2025-2026     │
// │ Licensed under the MIT License       │
// ╰──────────────────────────────────────╯

#include <Syngine/Syngine.h>

#include "Background.h"
#include "Process.hpp"
#include "AssetWindow.hpp"
#include "SDL3/SDL_iostream.h"
#include "SDL3/SDL_render.h"
#include "SDL3_ttf/SDL_ttf.h"
#include "Syngine/Utils/Serializer.h"

#include <imgui/imgui.h>
#include <stb_image.h>

#include <cstring>

#ifdef _WIN32
#include <windows.h>
#endif

namespace SynEditor {

Process     BackgroundActivities::g_cmakeProcess;
bool        BackgroundActivities::g_showCmakePopup = false;
std::string BackgroundActivities::g_loadingText    = "Starting";

SDL_Window*     BackgroundActivities::g_startupWindow   = nullptr;
SDL_Renderer*   BackgroundActivities::g_startupRenderer = nullptr;
SDL_Texture*    BackgroundActivities::g_startupTexture  = nullptr;
TTF_TextEngine* BackgroundActivities::g_textEngine      = nullptr;
TTF_Font*       BackgroundActivities::g_titleFont       = nullptr;
TTF_Font*       BackgroundActivities::g_subtitleFont    = nullptr;
TTF_Text*       BackgroundActivities::g_titleObj        = nullptr;
TTF_Text*       BackgroundActivities::g_subtitleObj     = nullptr;

namespace {
std::vector<uint8_t> g_titleFontData;
std::vector<uint8_t> g_subtitleFontData;
bool                 g_ttfInitialized = false;
} // namespace

void BackgroundActivities::Update() {}

void BackgroundActivities::RenderCmake() {
    if (g_showCmakePopup) {
        if (ImGui::BeginPopupModal("Asset Build Output",
                                   nullptr,
                                   ImGuiWindowFlags_AlwaysAutoResize)) {
            // Process the CMake output and filter out any bgfx and file paths
            std::string cmakeOutput = "Working...\n" + g_cmakeProcess.Output();
            // Filter out any lines containing "bgfx" or file paths
            std::istringstream outputStream(cmakeOutput);
            std::string        filteredOutput;
            std::string        line;
            while (std::getline(outputStream, line)) {
                if (line.find("bgfx") == std::string::npos &&
                    line.find(":\\") == std::string::npos &&
                    line.find("/Users") == std::string::npos) {
                    filteredOutput += line + "\n";
                }
            }

            ImGui::BeginChild("Output", ImVec2(700, 300));
            ImGui::TextUnformatted(filteredOutput.c_str());
            ImGui::SetScrollHereY(1.0f);
            ImGui::EndChild();

            if (ImGui::Button("Cancel")) {
                g_cmakeProcess.Kill();
                g_showCmakePopup = false;
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Close (Reimports assets)")) {
                g_showCmakePopup = false;
                ImGui::CloseCurrentPopup();
                AssetWindow::RebuildTree();
            }
            ImGui::EndPopup();
        }
    }
}

void BackgroundActivities::RunCmake(const std::string& sourceDir) {
    g_showCmakePopup = true;
    const auto quote = [](const std::string& value) {
        return std::string("\"") + value + "\"";
    };
    std::string command = quote(SYNGINE_SYNTOOLS_PATH) + " build-assets " +
                          quote(sourceDir) + " " +
                          quote(SYNGINE_ASSET_OUTPUT_PATH) + " " +
                          quote(SYNGINE_SHADER_OUTPUT_PATH);
    g_cmakeProcess.Start(command, sourceDir);
}

bool BackgroundActivities::ShowStartupScreen() {
    if (g_startupWindow) {
        return true;
    }
    // Shows the "Syngine Studio" startup screen
    // Creates a borderless SDL window since this shows before the main window
    // is initialized
    int         windowWidth   = 800;
    int         windowHeight  = 600;
    SDL_Window* startupWindow = SDL_CreateWindow(
        "Syngine Studio", windowWidth, windowHeight, SDL_WINDOW_BORDERLESS);
    if (!startupWindow) {
        Syngine::Logger::Error("Failed to create startup window: " +
                               std::string(SDL_GetError()));
        return false;
    }
    SDL_HideWindow(startupWindow);
    SDL_SetWindowPosition(
        startupWindow, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);

    SDL_Renderer* renderer = SDL_CreateRenderer(startupWindow, nullptr);
    if (!renderer) {
        SDL_DestroyWindow(startupWindow);
        Syngine::Logger::LogF(Syngine::LogLevel::ERR,
                              false,
                              "Failed to create SDL renderer: %s",
                              SDL_GetError());
        return false;
    }

    // Own the window and renderer from here on so every failure path can
    // tear everything down through HideStartupScreen.
    g_startupWindow   = startupWindow;
    g_startupRenderer = renderer;
    g_startupTexture  = nullptr;

    if (!TTF_Init()) {
        Syngine::Logger::Error("Failed to initialize SDL_ttf: " +
                               std::string(SDL_GetError()));
        HideStartupScreen();
        return false;
    }
    g_ttfInitialized = true;
    g_textEngine     = TTF_CreateRendererTextEngine(renderer);

    scl::stream titleFontStream = Syngine::Serializer::_ReadFromBundle(
        "fonts/fonts.spk", "AnalogueRed-85Black.ttf");
    if (titleFontStream.size() == 0) {
        Syngine::Logger::Error("Failed to load font from bundle");
        HideStartupScreen();
        return false;
    }
    // Fonts read from this buffer lazily, so it must outlive them.
    const auto* fontBytes = static_cast<const uint8_t*>(titleFontStream.data());
    g_titleFontData.assign(fontBytes, fontBytes + titleFontStream.size());

    SDL_IOStream* titleio =
        SDL_IOFromConstMem(g_titleFontData.data(), g_titleFontData.size());

    g_titleFont = TTF_OpenFontIO(titleio, true, 40.0f);

    scl::stream subtitleFontStream = Syngine::Serializer::_ReadFromBundle(
        "fonts/fonts.spk", "LiberationSans-Regular.ttf");
    if (subtitleFontStream.size() == 0) {
        Syngine::Logger::Error("Failed to load font from bundle");
        HideStartupScreen();
        return false;
    }
    const auto* subtitleFontBytes =
        static_cast<const uint8_t*>(subtitleFontStream.data());
    g_subtitleFontData.assign(subtitleFontBytes,
                              subtitleFontBytes + subtitleFontStream.size());

    SDL_IOStream* subtitleio = SDL_IOFromConstMem(g_subtitleFontData.data(),
                                                  g_subtitleFontData.size());

    g_subtitleFont = TTF_OpenFontIO(subtitleio, true, 16.0f);

    if (g_textEngine && g_titleFont && g_subtitleFont) {
        g_titleObj =
            TTF_CreateText(g_textEngine, g_titleFont, "Syngine Studio", 0);
        g_subtitleObj = TTF_CreateText(
            g_textEngine, g_subtitleFont, g_loadingText.c_str(), 0);
    }

    if (!g_titleObj || !g_subtitleObj) {
        Syngine::Logger::Error("Failed to create text objects: " +
                               std::string(SDL_GetError()));
        HideStartupScreen();
        return false;
    }

    TTF_SetTextColor(g_titleObj, 255, 255, 255, 255);
    TTF_SetTextColor(g_subtitleObj, 255, 255, 255, 255);

    if (g_startupRenderer) {
        int            imgWidth = 0, imgHeight = 0, channels = 0;
        unsigned char* pixels = nullptr;

        // Loads from bundle using stream read
        auto stream = Syngine::Serializer::_ReadFromBundle("imgs/builtin.spk",
                                                           "StartupLogo.png");
        if (stream.size() > 0) {
            std::vector<stbi_uc> buffer(stream.size());
            stream.read(buffer.data(), buffer.size());
            pixels = stbi_load_from_memory(buffer.data(),
                                           (int)buffer.size(),
                                           &imgWidth,
                                           &imgHeight,
                                           &channels,
                                           4);
        }

        if (!pixels) {
            Syngine::Logger::Error("Failed to load startup image");
        } else {
            SDL_Surface* surface = SDL_CreateSurfaceFrom(imgWidth,
                                                         imgHeight,
                                                         SDL_PIXELFORMAT_RGBA32,
                                                         pixels,
                                                         imgWidth * 4);
            if (surface) {
                g_startupTexture =
                    SDL_CreateTextureFromSurface(g_startupRenderer, surface);
                SDL_DestroySurface(surface);
            }
            stbi_image_free(pixels);
        }
    }

    if (!SDL_ShowWindow(startupWindow)) {
        Syngine::Logger::Error("Failed to show startup window: " +
                               std::string(SDL_GetError()));
        HideStartupScreen();
        return false;
    }
    SDL_RaiseWindow(startupWindow);

    Syngine::Logger::Info("Created startup window and renderer");

    for (int i = 0; i < 5; ++i) {
        RenderStartupScreen();
        SDL_Delay(10);
    }
    return true;
}

void BackgroundActivities::RenderStartupScreen() {
    if (!g_startupWindow || !g_startupRenderer || !g_titleObj ||
        !g_subtitleObj) {
        return;
    }
    g_showCmakePopup = false;

    SDL_Event event;
    while (SDL_PollEvent(&event)) {
    }

    int windowWidth  = 800;
    int windowHeight = 600;
    SDL_GetWindowSize(g_startupWindow, &windowWidth, &windowHeight);

    // Clear background
    SDL_SetRenderDrawColor(g_startupRenderer, 20, 20, 26, 255);
    SDL_RenderClear(g_startupRenderer);

    // Render image taking up the full window
    if (g_startupTexture) {
        SDL_FRect dstRect = {
            0.0f, 0.0f, (float)windowWidth, (float)windowHeight
        };
        SDL_RenderTexture(
            g_startupRenderer, g_startupTexture, nullptr, &dstRect);
    }

    // New render text
    if (g_subtitleObj && g_subtitleFont) {
        if (!TTF_SetTextString(g_subtitleObj, g_loadingText.c_str(), 0))
            Syngine::Logger::Error("Failed to update startup text: " +
                                   std::string(SDL_GetError()));
    }
    int titleW = 0, titleH = 0;
    TTF_GetTextSize(g_titleObj, &titleW, &titleH);
    float titleX = 10.0f;
    float titleY = (float)windowHeight - (float)titleH - 60.0f;

    TTF_DrawRendererText(g_titleObj, titleX, titleY);
    TTF_DrawRendererText(g_subtitleObj, titleX, titleY + (float)titleH + 10.0f);

    SDL_RenderPresent(g_startupRenderer);
}

void BackgroundActivities::HideStartupScreen() {
    // Text objects must go before their engine, and the engine before the
    // renderer it draws with.
    if (g_titleObj) TTF_DestroyText(g_titleObj);
    if (g_subtitleObj) TTF_DestroyText(g_subtitleObj);
    g_titleObj = g_subtitleObj = nullptr;
    if (g_textEngine) TTF_DestroyRendererTextEngine(g_textEngine);
    g_textEngine = nullptr;
    if (g_titleFont) TTF_CloseFont(g_titleFont);
    if (g_subtitleFont) TTF_CloseFont(g_subtitleFont);
    g_titleFont = g_subtitleFont = nullptr;
    g_titleFontData.clear();
    g_titleFontData.shrink_to_fit();
    g_subtitleFontData.clear();
    g_subtitleFontData.shrink_to_fit();
    if (g_ttfInitialized) {
        TTF_Quit();
        g_ttfInitialized = false;
    }

    if (g_startupTexture) {
        SDL_DestroyTexture(g_startupTexture);
        g_startupTexture = nullptr;
    }
    if (g_startupRenderer) {
        SDL_DestroyRenderer(g_startupRenderer);
        g_startupRenderer = nullptr;
    }
    if (g_startupWindow) {
        SDL_HideWindow(g_startupWindow);
        SDL_DestroyWindow(g_startupWindow);
        g_startupWindow = nullptr;
    }
}

} // namespace SynEditor
