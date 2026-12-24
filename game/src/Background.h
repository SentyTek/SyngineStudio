// ╒═══════════════════════ Background.h ═╕
// │ Syngine Studio                       │
// │ Created 2026-09-07                   │
// ├──────────────────────────────────────┤
// │ Copyright (c) SentyTek 2025-2026     │
// │ Licensed under the MIT License       │
// ╰──────────────────────────────────────╯

#pragma once

#include <filesystem>
#include <string>

#include "Process.hpp"
#include <miniscl.hpp>

#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>

namespace SynEditor {

class BackgroundActivities {
    enum ProcessType { Asset, Project, None };
    static SDL_Window*   g_startupWindow;
    static SDL_Renderer* g_startupRenderer;
    static SDL_Texture*  g_startupTexture;

    static TTF_TextEngine* g_textEngine;
    static TTF_Font*       g_titleFont;
    static TTF_Font*       g_subtitleFont;
    static TTF_Text*       g_titleObj;
    static TTF_Text*       g_loadingTextObj;
    static TTF_Text*       g_subtitleObj;
    static ProcessType     curProcess;
    static std::string     sourceDir;
    static bool            g_buildJustTools;
    static int projectBuildState; // 0 = not started, 1 = cmake, 2 = ninja
    static int MAX_POPUP_HEIGHT;
    static std::string m_lastLine;
    static std::string m_lastLineOld;

#ifdef _WIN32
    static std::filesystem::path FindMSVC();
#endif

  public:
    static Process     g_assetProcess;
    static Process     g_projectProcess;
    static bool        g_showCmakePopup;
    static std::string g_loadingText;
    static std::string g_subtitleText;

    static void RenderBuildPopup();

    static void BuildAssets(const std::string& sourceDir,
                            bool               showPopup   = true,
                            bool               releaseMode = false);
    static void BuildProject(const std::string& sourceDir,
                             bool               showPopup      = true,
                             bool               releaseMode    = false,
                             bool               buildJustTools = false);

    static bool UpdateProjectBuild();

    static bool ShowStartupScreen();
    static void RenderStartupScreen();
    static void HideStartupScreen();

    static void PrepareBuild(const std::string& projectPath);
    static void FinishBuild();
};

} // namespace SynEditor
