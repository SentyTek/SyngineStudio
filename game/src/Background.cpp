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
#include "ProjectSelector.hpp"
#include "BuildPreparation.hpp"
#include "SDL3/SDL_iostream.h"
#include "SDL3/SDL_render.h"
#include "SDL3_ttf/SDL_ttf.h"
#include "Syngine/Utils/Serializer.h"

#include <imgui/imgui.h>
#include <stb_image.h>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#endif

namespace SynEditor {

Process     BackgroundActivities::g_assetProcess;
Process     BackgroundActivities::g_projectProcess;
int         BackgroundActivities::projectBuildState = 0; // not started
std::string BackgroundActivities::sourceDir;
BackgroundActivities::ProcessType BackgroundActivities::curProcess;
bool        BackgroundActivities::g_showCmakePopup = false;
std::string BackgroundActivities::g_loadingText    = "Starting";
std::string BackgroundActivities::g_subtitleText   = "";
int         BackgroundActivities::MAX_POPUP_HEIGHT = 800;
bool        BackgroundActivities::g_buildJustTools = false;
std::string BackgroundActivities::m_lastLine;
std::string BackgroundActivities::m_lastLineOld;

SDL_Window*     BackgroundActivities::g_startupWindow   = nullptr;
SDL_Renderer*   BackgroundActivities::g_startupRenderer = nullptr;
SDL_Texture*    BackgroundActivities::g_startupTexture  = nullptr;
TTF_TextEngine* BackgroundActivities::g_textEngine      = nullptr;
TTF_Font*       BackgroundActivities::g_titleFont       = nullptr;
TTF_Font*       BackgroundActivities::g_subtitleFont    = nullptr;
TTF_Text*       BackgroundActivities::g_titleObj        = nullptr;
TTF_Text*       BackgroundActivities::g_loadingTextObj  = nullptr;
TTF_Text*       BackgroundActivities::g_subtitleObj     = nullptr;

namespace {
std::vector<uint8_t> g_titleFontData;
std::vector<uint8_t> g_subtitleFontData;
bool                 g_ttfInitialized = false;
bool                 g_openBuildPopup = false;
std::string          g_projectBuildError;
BuildPreparation     g_buildPreparation;
} // namespace

void BackgroundActivities::RenderBuildPopup() {
    if (projectBuildState != 0) {
        try {
            UpdateProjectBuild();
        } catch (const std::runtime_error& error) {
            g_projectBuildError = error.what();
            Syngine::Logger::Error(g_projectBuildError);
        }
    }

    const char* popupTitle = curProcess == Project
                                 ? "Project Build Output###BuildOutput"
                                 : "Asset Build Output###BuildOutput";
    if (g_openBuildPopup) {
        ImGui::OpenPopup(popupTitle);
        g_openBuildPopup = false;
    }
    if (g_showCmakePopup) {
        ImGui::SetNextWindowSizeConstraints(ImVec2(10, 10),
                                            ImVec2(700, MAX_POPUP_HEIGHT));
        if (ImGui::BeginPopupModal(
                popupTitle, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            // Process the CMake output and filter out any bgfx and file paths
            std::string outText = "Working...\n";
            switch (curProcess) {
            case Asset: outText += g_assetProcess.Output(); break;
            case Project: outText += g_projectProcess.Output(); break;
            case None: break;
            }
            // Filter out any lines containing "bgfx" or file paths
            std::istringstream outputStream(outText);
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
            if (curProcess == Project && !g_projectBuildError.empty()) {
                ImGui::TextWrapped("%s", g_projectBuildError.c_str());
            }

            ImGui::BeginDisabled(curProcess == Project &&
                                 projectBuildState == 2);
            if (ImGui::Button("Cancel")) {
                switch (curProcess) {
                case Asset: g_assetProcess.Kill(); break;
                case Project:
                    g_projectProcess.Kill();
                    projectBuildState = 0;
                    FinishBuild();
                    break;
                case None: break;
                }
                if (g_projectBuildError.empty() || curProcess != Project) {
                    g_showCmakePopup = false;
                    ImGui::CloseCurrentPopup();
                }
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(curProcess == Project &&
                                 projectBuildState != 0);
            if (ImGui::Button(curProcess == Asset ? "Close (Reimports assets)"
                                                  : "Close")) {
                g_showCmakePopup = false;
                ImGui::CloseCurrentPopup();
                if (curProcess == Asset) AssetWindow::RebuildTree();
            }
            ImGui::EndDisabled();
            ImGui::EndPopup();
        }
    }
}

void BackgroundActivities::BuildAssets(const std::string& sourceDir,
                                       bool               showPopup,
                                       bool               releaseMode) {
    g_showCmakePopup = showPopup;
    g_openBuildPopup = true;
    const auto quote = [](const std::string& value) {
        return std::string("\"") + value + "\"";
    };
#ifdef _WIN32
    std::string command =
        quote(sourceDir + "/build/" + (releaseMode ? "Release" : "Debug") +
              "/tools/syntools.exe") +
        " build-assets " + quote(sourceDir) + " " +
        quote(sourceDir + "/build/" + (releaseMode ? "Release" : "Debug") +
              "/bin/rom") +
        " " + quote(sourceDir + "/build/shaders");
#else
    std::string command =
        quote(sourceDir + "/build/" + (releaseMode ? "Release" : "Debug") +
              "/tools/syntools") +
        " build-assets " + quote(sourceDir) + " " +
        quote(sourceDir + "/build/" + (releaseMode ? "Release" : "Debug") +
              "/bin/rom") +
        " " + quote(sourceDir + "/build/shaders");
#endif
    curProcess = Asset;
    g_assetProcess.Start(command, sourceDir);
}

void BackgroundActivities::BuildProject(const std::string& sourceDir,
                                        bool               showPopup,
                                        bool               releaseMode,
                                        bool               buildJustTools) {
    g_showCmakePopup = showPopup;
    g_buildJustTools = buildJustTools;
    const auto quote = [](const std::string& value) {
        return std::string("\"") + value + "\"";
    };
    curProcess                      = Project;
    BackgroundActivities::sourceDir = sourceDir;

    // Have to run cmake to configure, then ninja to build the project
    std::string command =
        "cmake -S " + quote(sourceDir) + " -B " + quote(sourceDir + "/build") +
        " -G Ninja -DCMAKE_BUILD_TYPE=" + (releaseMode ? "Release" : "Debug");
#if defined(__linux__)
    command += " -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++";
    // Switching compilers makes CMake reset its cache. Configure once more to
    // ensure the requested build type is applied after that reset.
    command += " && " + command;
#endif
#ifdef _WIN32
    auto vcvars = FindMSVC();
    if (vcvars.empty()) {
        throw std::runtime_error("Failed to find MSVC vcvars64.bat");
    }
    command =
        "cmd /D /C \"call " + quote(vcvars.string()) + " && " + command + "\"";
#endif
    g_projectProcess.Start(command, sourceDir);
    projectBuildState = 1; // cmake started
    g_projectBuildError.clear();
    g_openBuildPopup = showPopup;
}

bool BackgroundActivities::UpdateProjectBuild() {
    if (projectBuildState == 1 && !g_projectProcess.IsRunning()) {
        if (g_projectProcess.GetExitCode() != 0) {
            projectBuildState = 0;
            throw std::runtime_error("CMake configuration failed: " +
                                     g_projectProcess.Output());
        }
        // CMake finished, start Ninja build
        std::string command =
            "ninja -C build" +
            std::string(g_buildJustTools ? " shaderc syntools" : "");
#ifdef _WIN32
        auto vcvars = FindMSVC();
        if (vcvars.empty()) {
            projectBuildState = 0;
            throw std::runtime_error("Failed to find MSVC vcvars64.bat");
        }
        command =
            "cmd /D /C \"call \"" + vcvars.string() + "\" && " + command + "\"";
#endif
        g_projectProcess.Start(command, sourceDir);
        projectBuildState = 2; // ninja started
    }
    if (projectBuildState == 2 && !g_projectProcess.IsRunning()) {
        // Ninja finished, reset build state
        projectBuildState = 0; // not started
        if (g_projectProcess.GetExitCode() != 0) {
            throw std::runtime_error("Build failed: " +
                                     g_projectProcess.Output());
        }
        FinishBuild();
    }

    // write to log to help debug errors
    const std::string output = g_projectProcess.Output();
    if (!output.empty()) {
        const auto newline = output.find_last_of('\n');
        m_lastLine = output.substr(newline == std::string::npos ? 0
                                                               : newline + 1);
    }
    if (m_lastLine != m_lastLineOld) {
        Syngine::Logger::LogF(
            Syngine::LogLevel::INFO, false, "%s", m_lastLine.c_str());
    }
    m_lastLineOld = m_lastLine;
    return projectBuildState != 0;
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
        g_loadingTextObj = TTF_CreateText(
            g_textEngine, g_subtitleFont, g_loadingText.c_str(), 0);
        g_subtitleObj = TTF_CreateText(
            g_textEngine, g_subtitleFont, g_subtitleText.c_str(), 0);
    }

    if (!g_titleObj || !g_loadingTextObj || !g_subtitleObj) {
        Syngine::Logger::Error("Failed to create text objects: " +
                               std::string(SDL_GetError()));
        HideStartupScreen();
        return false;
    }

    TTF_SetTextColor(g_titleObj, 255, 255, 255, 255);
    TTF_SetTextColor(g_loadingTextObj, 255, 255, 255, 255);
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

    if (!SDL_ShowWindow(g_startupWindow)) {
        Syngine::Logger::Error("Failed to show startup window: " +
                               std::string(SDL_GetError()));
        HideStartupScreen();
        return false;
    }
    SDL_RaiseWindow(g_startupWindow);

    Syngine::Logger::Info("Created startup window and renderer");

    for (int i = 0; i < 5; ++i) {
        RenderStartupScreen();
        SDL_Delay(10);
    }
    return true;
}

void BackgroundActivities::RenderStartupScreen() {
    if (!g_startupWindow || !g_startupRenderer || !g_titleObj ||
        !g_loadingTextObj || !g_subtitleObj) {
        return;
    }
    g_showCmakePopup = false;

    // poll events to keep the window responsive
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
    if (g_loadingTextObj && g_subtitleFont) {
        if (!TTF_SetTextString(g_loadingTextObj, g_loadingText.c_str(), 0))
            Syngine::Logger::Error("Failed to update startup text: " +
                                   std::string(SDL_GetError()));
        if (!TTF_SetTextString(g_subtitleObj, g_subtitleText.c_str(), 0))
            Syngine::Logger::Error("Failed to update startup subtitle: " +
                                   std::string(SDL_GetError()));
    }
    int titleW = 0, titleH = 0;
    TTF_GetTextSize(g_titleObj, &titleW, &titleH);
    float titleX = 10.0f;
    float titleY = (float)windowHeight - (float)titleH - 70.0f;

    TTF_DrawRendererText(g_titleObj, titleX, titleY);
    TTF_DrawRendererText(
        g_loadingTextObj, titleX, titleY + (float)titleH + 20.0f);
    TTF_DrawRendererText(g_subtitleObj, titleX, titleY + (float)titleH + 40.0f);

    SDL_RenderPresent(g_startupRenderer);
}

void BackgroundActivities::HideStartupScreen() {
    // Text objects must go before their engine, and the engine before the
    // renderer it draws with.
    if (g_titleObj) TTF_DestroyText(g_titleObj);
    if (g_subtitleObj) TTF_DestroyText(g_subtitleObj);
    if (g_loadingTextObj) TTF_DestroyText(g_loadingTextObj);
    g_titleObj = g_subtitleObj = g_loadingTextObj = nullptr;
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

#ifdef _WIN32
std::filesystem::path BackgroundActivities::FindMSVC() {
    constexpr const char* VSWHERE =
        R"(C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe)";

    if (!std::filesystem::exists(VSWHERE)) return {};

    std::string command = "\"" + std::string(VSWHERE) +
                          "\" -latest -products * -property installationPath";

    std::array<char, 512> buffer;
    std::string           output;
    FILE*                 pipe = _popen(command.c_str(), "r");
    if (!pipe) return {};

    while (fgets(buffer.data(), buffer.size(), pipe) != nullptr) {
        output += buffer.data();
    }
    _pclose(pipe);

    // Remove trailing characters
    while (!output.empty() && (output.back() == '\n' || output.back() == '\r' ||
                               output.back() == ' ' || output.back() == '\t')) {
        output.pop_back();
    }

    std::filesystem::path vsPath(output);

    auto vcvars = vsPath / "VC/Auxiliary/Build/vcvars64.bat";
    if (!std::filesystem::exists(vcvars)) return {};

    return vcvars;
}
#endif

void BackgroundActivities::PrepareBuild(const std::string& projectPath) {
    g_buildPreparation.Prepare(projectPath);
}

void BackgroundActivities::FinishBuild() { g_buildPreparation.Restore(); }

} // namespace SynEditor
