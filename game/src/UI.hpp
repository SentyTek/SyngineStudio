// ╒═════════════════════════════ UI.hpp ═╕
// │ Syngine Studio                       │
// │ Created 2026-08-24                   │
// ├──────────────────────────────────────┤
// │ Copyright (c) SentyTek 2025-2026     │
// │ Licensed under the MIT License       │
// ╰──────────────────────────────────────╯

#pragma once

#include "Syngine/Core/Logger.h"
#include "bgfx/bgfx.h"
#define SYNGINE_STUDIO_VERSION_STRING "0.0.1.dev"

#include <Syngine/Core/Core.h>

#include <lib/imgui/imgui.h>
#include "InspectorWidgets.inl"
#include "AssetWindow.hpp"
#include "TransformGizmo.h"
#include "MaterialInstanceAsset.hpp"

namespace SynEditor {

class ProjectSelector;
enum class Tool { Select, Move, Rotate, Scale };
class UI {
    ImGuiWindowFlags m_wFlags =
        ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse;
    static bool m_layoutBuilt;

    bgfx::TextureHandle             m_logoTexture    = BGFX_INVALID_HANDLE;
    Syngine::GameObject*            m_selectedObject = nullptr;
    Syngine::GameObject*            m_gizmoObject    = nullptr;
    TransformGizmo                  m_gizmo;
    Syngine::Serializer::DataNode   m_gizmoStart;
    AssetInfo*                      m_selectedAsset = nullptr;
    std::vector<EditorMaterialLink> m_editorMaterials;
    std::vector<std::string>        m_assetPickerFiles;
    std::string                     m_assetPickerError;
    char                            m_assetPickerSearch[256]{};
    struct SceneDialogState;
    std::shared_ptr<SceneDialogState>       m_sceneDialog;
    std::shared_ptr<SceneDialogState>       m_editorDialog;
    std::unique_ptr<Syngine::SceneInstance> m_scene;
    static ProjectSelector*                 m_projects;
    std::string                             m_scenePath;
    std::string                             m_pendingScene;
    bool                                    m_confirmSceneChange = false;
    bool                                    m_pendingSceneCreate = false;
    bool                                    m_showPreferences    = false;
    uint64_t                                m_savedRevision      = 0;
    std::string                             m_baseTitle;
    std::string                             m_currentTitle;
    ImFont*                                 m_font;
    constexpr static float                  SYNSTUDIO_FONT_SIZE  = 16.0f;
    bool                                    m_buildInReleaseMode = false;

    void _UpdateWindowTitle();
    bool _OpenScene(const std::string& path);
    bool _SaveScene(const std::string& path);
    void _NewScene();
    void _ShowSceneDialog(bool save);
    void _ProcessSceneDialog();
    void _ShowEditorDialog();
    void _ProcessEditorDialog();
    void _OpenTextFile(const std::string& path);
    void _OpenAsset(const AssetInfo& asset);
    void _DrawPreferences();
    bool _DrawProjectAssetPicker(
        const char*                                    title,
        std::initializer_list<const char*>             extensions,
        const std::function<bool(const std::string&)>& select,
        bool                                           caseInsensitive = true);
    void _DrawMeshMaterialEditor(Syngine::GameObject&       object,
                                 uint8_t                    submesh,
                                 Syngine::MaterialInstance& instance);
    bool _CreateEditorMaterial(Syngine::GameObject&       object,
                               uint8_t                    submesh,
                               Syngine::MaterialInstance& instance,
                               std::string&               error);
    bool _ReadEditorMaterialLinks(const std::string&               path,
                                  std::vector<EditorMaterialLink>& links);
    void _UpdateEditorMaterials();

    bool _DrawHierarchyNode(Syngine::GameObject* object,
                            const char*          searchText);
    bool _HierarchyNodeMatches(Syngine::GameObject* object,
                               const char*          searchText);
    bool _ContainsInsensitive(const std::string& text, const char* searchText);
    void _RegisterInspectorWidgets();
    Syngine::GameObject& _AddGameObject(int type, int shape);
    void                 _DeleteGameObject(Syngine::GameObject* object);
    void                 _DuplicateSelectedObject();

    struct LogMessage {
        std::string message;
        std::string level;
        std::string timestamp;
    };
    static std::vector<LogMessage> m_logMessages;

    static void _LogMsgCb(const std::string& message,
                          Syngine::LogLevel  level,
                          const std::string& timestamp);

    friend class Syngine::Logger;

    struct SceneSettings {
        Tool  tool       = Tool::Select;
        float snapAmount = 0.1f;
        bool  gridSnap   = false;
    } m_sceneSettings;

    inline bool SelectableWithIcon(const char* label,
                                   const char* fileName     = nullptr,
                                   bool        drawCheckbox = false,
                                   bool        checked      = false) {
        ImVec2 pos  = ImGui::GetCursorScreenPos();
        ImVec2 size = ImVec2(250.0f, 24.0f);

        std::string lower = fileName ? fileName : label;
        for (auto& c : lower) c = std::tolower(c);
        // replace spaces with underscores
        for (auto& c : lower) {
            if (c == ' ') c = '_';
        }

        ImTextureRef icon = ImTextureRef(
            IconManager::GetIconImGui(fileName ? fileName : lower));

        bool clicked =
            ImGui::Selectable(("##" + lower).c_str(), false, 0, size);

        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddImage(
            icon, ImVec2(pos.x + 4, pos.y + 4), ImVec2(pos.x + 20, pos.y + 20));

        draw->AddText(ImVec2(pos.x + 24, pos.y + 4),
                      ImGui::GetColorU32(ImGuiCol_Text),
                      label);

        if (drawCheckbox) {
            ImVec2 checkboxPos = ImVec2(pos.x + size.x - 24, pos.y + 4);
            ImGui::GetWindowDrawList()->AddRectFilled(
                checkboxPos,
                ImVec2(checkboxPos.x + 16, checkboxPos.y + 16),
                checked ? IM_COL32(0, 255, 0, 255) : IM_COL32(255, 0, 0, 255));
        }

        return clicked;
    };

  public:
    std::string g_projectName;
    scl::path   g_projectDirectory;

    void Setup(std::string        projectName,
               scl::path          projectDirectory,
               ProjectSelector&   projects,
               const std::string& lastScene);
    void Shutdown();
    void Draw(int frameNum);

    void BuildDefaultLayout(ImGuiID dockSpace);

    void DrawMainDockspace();
    void DrawMainMenuBar();

    void                    DrawScene();
    void                    DrawHierarchy();
    void                    DrawInspector();
    void                    DrawAssets();
    void                    DrawConsole();
    void                    CancelGizmoEdit();
    static ProjectSelector* GetProjects() { return m_projects; }

    static bool ConfigFileExists;
};

} // namespace SynEditor
