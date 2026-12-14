// ╒═════════════════════════════ UI.cpp ═╕
// │ Syngine Studio                       │
// │ Created 2026-08-24                   │
// ├──────────────────────────────────────┤
// │ Copyright (c) SentyTek 2025-2026     │
// │ Licensed under the MIT License       │
// ╰──────────────────────────────────────╯

#include "UI.hpp"
#include "Background.h"
#include "IconManager.hpp"
#include "SceneControls.h"
#include "History.h"
#include "ProjectSelector.hpp"

#include <Syngine/Syngine.h>

#include <SDL3/SDL.h>

#include "Syngine/Utils/Serializer.h"
#include "bgfx/bgfx.h"
#include "imgui/backends/imgui_impl_bgfx.hpp"
#include "imgui/imgui_internal.h"
#include "imgui/imgui.h"

#include <cstring>
#include <memory>
#include <algorithm>
#include <cctype>
#include <string>
#include <mutex>

namespace SynEditor {

bool                        UI::m_layoutBuilt    = false;
bool                        UI::ConfigFileExists = false;
std::vector<UI::LogMessage> UI::m_logMessages;

std::unique_ptr<AssetDirectory> AssetWindow::g_rootDirectory =
    std::make_unique<AssetDirectory>(AssetDirectory{
        .name = "Assets", .children = {}, .assets = {}, .parent = nullptr });
int                        AssetWindow::ASSET_TILE_SIZE            = 128;
int                        AssetWindow::TILE_FIT_WIDTH             = 0;
int                        AssetWindow::g_numShownAssets           = 0;
uint32_t                   AssetWindow::g_shownAssetsTotalSizeDisk = 0;
uint32_t                   AssetWindow::g_shownAssetsTotalSizeVFS  = 0;
AssetDirectory*            AssetWindow::m_currentDirectory         = nullptr;
std::vector<FavoriteEntry> AssetWindow::g_favorites;

namespace {
void SetParentWithHistory(Syngine::GameObject& object,
                          Syngine::GameObject* parent) {
    if (object.GetParent() == parent) return;
    if (!object.CanBeParentedTo(parent)) {
        Syngine::Logger::Warn(
            "Cannot create a cycle in the GameObject hierarchy");
        return;
    }
    if (parent &&
        (Syngine::GameObjectRegistry::GetGameObjectByID(parent->GetID()) !=
             parent ||
         Syngine::GameObjectRegistry::IsRemovalPending(parent->GetID()) ||
         !parent->GetComponent<Syngine::TransformComponent>() ||
         Syngine::GameObjectRegistry::IsComponentRemovalPending(
             parent, Syngine::SYN_COMPONENT_TRANSFORM))) {
        Syngine::Logger::Error(
            "Cannot parent GameObject: parent is unavailable");
        return;
    }
    if (History::AddAction({ HistoryActionType::UpdateParent, object.GetID() }))
        object.SetParent(parent);
}

void RecordObjectUpdate(const Syngine::GameObject& object) {
    Syngine::Serializer::DataNode data;
    data["name"] = object.name;
    data["tags"] = object.GetTags();
    History::AddAction(
        { HistoryActionType::UpdateObject, object.GetID(), data });
}

bool EditObjectText(const char*          label,
                    std::string&         value,
                    Syngine::GameObject& object) {
    std::vector<char> buffer(std::max<size_t>(128, value.size() + 128), '\0');
    std::copy(value.begin(), value.end(), buffer.begin());
    const bool changed = ImGui::InputText(
        label, buffer.data(), buffer.size(), ImGuiInputTextFlags_NoUndoRedo);
    static ImGuiID editingItem = 0;
    static bool    recorded    = false;
    const ImGuiID  item        = ImGui::GetItemID();
    if (ImGui::IsItemActivated() || (changed && editingItem != item)) {
        editingItem = item;
        recorded    = false;
    }
    if (!changed || value == buffer.data()) return false;
    if (!recorded) {
        RecordObjectUpdate(object);
        recorded = true;
    }
    value = buffer.data();
    return true;
}

void FocusCurrentWindowOnRightClick() {
    if (ImGui::IsWindowHovered(ImGuiHoveredFlags_RootAndChildWindows) &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Right))
        ImGui::SetWindowFocus();
}
} // namespace

struct UI::SceneDialogState {
    std::mutex  mutex;
    std::string path;
    std::string error;
    bool        save      = false;
    bool        completed = false;
    bool        pending   = false;
};

void UI::_NewScene() {
    CancelGizmoEdit();
    m_selectedObject = nullptr;
    m_gizmoObject    = nullptr;
    m_scene.reset();
    Syngine::GameObjectRegistry::Clear();
    Syngine::Renderer::SetActiveCamera(EditorScene::editorCamera);
    History::Clear();
    m_scene = std::make_unique<Syngine::SceneInstance>("Untitled");
    m_scenePath.clear();
    m_savedRevision = History::GetRevision();
}

void UI::_UpdateWindowTitle() {
    SDL_Window* window = Syngine::Window::_GetSDLWindow();
    if (!window) return;
    if (m_baseTitle.empty()) m_baseTitle = SDL_GetWindowTitle(window);
    const std::string sceneName =
        m_scenePath.empty()
            ? "Untitled"
            : std::filesystem::path(m_scenePath).filename().string();
    const bool  dirty = History::GetRevision() != m_savedRevision;
    std::string title = m_baseTitle;
    if (!g_projectName.empty()) title += " - " + g_projectName;
    title += " - " + sceneName + (dirty ? " *" : "");
    if (title == m_currentTitle) return;
    m_currentTitle = title;
    SDL_SetWindowTitle(window, title.c_str());
}

bool UI::_OpenScene(const std::string& path) {
    auto data = Syngine::Serializer::Scene::LoadFromFile(path);
    if (!data.isValid) {
        SDL_ShowSimpleMessageBox(
            SDL_MESSAGEBOX_ERROR,
            "Open scene",
            "Could not load the scene. The current scene was not changed.",
            Syngine::Window::_GetSDLWindow());
        return false;
    }
    _NewScene();
    m_scene     = std::make_unique<Syngine::SceneInstance>(data, "", path);
    m_scenePath = path;
    if (!m_projects->SetLastScene(path))
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR,
                                 "Project configuration",
                                 "The last-opened scene could not be saved.",
                                 Syngine::Window::_GetSDLWindow());
    return true;
}

bool UI::_SaveScene(const std::string& path) {
    std::vector<Syngine::UUID> roots;
    for (const auto& [id, object] :
         Syngine::GameObjectRegistry::GetAllGameObjects()) {
        if (!object.GetParent() &&
            !Syngine::GameObjectRegistry::IsRemovalPending(id))
            roots.push_back(id);
    }
    m_scene->SetGameObjects(std::move(roots));
    if (!Syngine::Serializer::Scene::SaveToFile(path, *m_scene)) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR,
                                 "Save scene",
                                 "Could not save the scene.",
                                 Syngine::Window::_GetSDLWindow());
        return false;
    }
    m_scenePath     = path;
    m_savedRevision = History::GetRevision();
    if (!m_projects->SetLastScene(path))
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR,
                                 "Project configuration",
                                 "The last-opened scene could not be saved.",
                                 Syngine::Window::_GetSDLWindow());
    return true;
}

void UI::_ShowSceneDialog(bool save) {
    {
        std::lock_guard lock(m_sceneDialog->mutex);
        if (m_sceneDialog->pending) return;
        m_sceneDialog->pending = true;
        m_sceneDialog->save    = save;
    }

    auto* holder = new std::shared_ptr<SceneDialogState>(m_sceneDialog);
    static const SDL_DialogFileFilter filters[] = { { "Scene XML", "xml" } };
    auto callback = [](void* userdata, const char* const* files, int) {
        std::unique_ptr<std::shared_ptr<SceneDialogState>> holder(
            static_cast<std::shared_ptr<SceneDialogState>*>(userdata));
        auto            state = *holder;
        std::lock_guard lock(state->mutex);
        if (!files) {
            state->error = SDL_GetError();
            if (state->error.empty()) state->error = "The scene dialog failed.";
        } else if (files[0])
            state->path = files[0];
        state->completed = true;
    };

    if (save) {
        SDL_ShowSaveFileDialog(callback,
                               holder,
                               Syngine::Window::_GetSDLWindow(),
                               filters,
                               1,
                               g_projectDirectory.cstr());
    } else {
        SDL_ShowOpenFileDialog(callback,
                               holder,
                               Syngine::Window::_GetSDLWindow(),
                               filters,
                               1,
                               g_projectDirectory.cstr(),
                               false);
    }
}

void UI::_ProcessSceneDialog() {
    std::string path, error;
    bool        save = false;
    {
        std::lock_guard lock(m_sceneDialog->mutex);
        if (!m_sceneDialog->completed) return;
        m_sceneDialog->completed = false;
        m_sceneDialog->pending   = false;
        path                     = std::move(m_sceneDialog->path);
        error                    = std::move(m_sceneDialog->error);
        m_sceneDialog->path.clear();
        m_sceneDialog->error.clear();
        save = m_sceneDialog->save;
    }

    if (!error.empty()) {
        Syngine::Logger::Error("Scene dialog failed: " + error);
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR,
                                 "Scene dialog",
                                 error.c_str(),
                                 Syngine::Window::_GetSDLWindow());
    } else if (!path.empty()) {
        if (save) {
            _SaveScene(path);
        } else {
            m_pendingScene       = path;
            m_confirmSceneChange = true;
        }
    }
}

// type 0 = empty, 2 = with mesh, 3 = with mesh & rigidbody
// shape 0 = cube, 1 = sphere
Syngine::GameObject& UI::_AddGameObject(int type, int shape) {
    Syngine::GameObject& gameObject =
        Syngine::GameObjectRegistry::CreateGameObject("GameObject");
    gameObject.AddComponent<Syngine::TransformComponent>();
    if (type > 1) {
        if (shape == 0) {
            gameObject.AddComponent<Syngine::MeshComponent>(
                "meshes/meshes.spk", "cube.glb", false);
        } else if (shape == 1) {
            gameObject.AddComponent<Syngine::MeshComponent>(
                "meshes/meshes.spk", "sphere.glb", false);
        }
    }

    if (type > 2) {
        Syngine::RigidbodyParameters params;
        if (shape == 0) {
            params.shape = Syngine::PhysicsShapes::BOX;
        } else if (shape == 1) {
            params.shape = Syngine::PhysicsShapes::SPHERE;
        }
        gameObject.AddComponent<Syngine::RigidbodyComponent>(params);
    }
    m_selectedObject = &gameObject;

    SynEditor::HistoryAction action;
    action.type     = SynEditor::HistoryActionType::AddObject;
    action.objectId = gameObject.GetID();
    action.data = Syngine::Serializer::Prefab(&gameObject).rootGameObjectData;
    SynEditor::History::AddAction(action);

    return gameObject;
}

bool UI::_ContainsInsensitive(const std::string& text, const char* searchText) {
    if (!searchText || !searchText[0]) {
        return true;
    }

    const std::string query(searchText);
    if (query.size() > text.size()) {
        return false;
    }

    return std::search(
               text.begin(),
               text.end(),
               query.begin(),
               query.end(),
               [](char left, char right) {
                   return std::tolower(static_cast<unsigned char>(left)) ==
                          std::tolower(static_cast<unsigned char>(right));
               }) != text.end();
}

bool UI::_HierarchyNodeMatches(Syngine::GameObject* object,
                               const char*          searchText) {
    if (!searchText || !searchText[0]) {
        return true;
    }
    if (_ContainsInsensitive(object->name, searchText)) {
        return true;
    }
    for (Syngine::GameObject* child : object->GetChildren()) {
        if (_HierarchyNodeMatches(child, searchText)) {
            return true;
        }
    }
    return false;
}

bool UI::_DrawHierarchyNode(Syngine::GameObject* object,
                            const char*          searchText) {
    if (!object || !_HierarchyNodeMatches(object, searchText)) {
        return false;
    }

    ImGuiTreeNodeFlags nodeFlags = ImGuiTreeNodeFlags_OpenOnDoubleClick |
                                   ImGuiTreeNodeFlags_SpanAvailWidth |
                                   ImGuiTreeNodeFlags_OpenOnArrow |
                                   ImGuiTreeNodeFlags_DefaultOpen;

    if (m_selectedObject == object) {
        nodeFlags |= ImGuiTreeNodeFlags_Selected;
    }
    if (object->GetChildren().empty()) {
        nodeFlags |= ImGuiTreeNodeFlags_Leaf;
    }

    if (searchText && searchText[0]) {
        ImGui::SetNextItemOpen(true, ImGuiCond_Always);
    }
    const std::string nodeId   = "##GameObject" + object->GetID().ToString();
    bool              open     = ImGui::TreeNodeEx(nodeId.c_str(), nodeFlags);
    const ImVec2      nodeMin  = ImGui::GetItemRectMin();
    const ImVec2      nodeSize = ImGui::GetItemRectSize();
    const float       iconSize = 20.0f;
    const float       contentX = nodeMin.x + ImGui::GetTreeNodeToLabelSpacing();
    const float       iconY = nodeMin.y + (nodeSize.y - iconSize) * 0.5f + 1.0f;
    ImGui::GetWindowDrawList()->AddImage(
        IconManager::GetIconImGui("assets/gameobject"),
        ImVec2(contentX, iconY),
        ImVec2(contentX + iconSize, iconY + iconSize));
    ImGui::GetWindowDrawList()->AddText(
        ImVec2(contentX + iconSize + ImGui::GetStyle().ItemSpacing.x,
               nodeMin.y + (nodeSize.y - ImGui::GetTextLineHeight()) * 0.5f),
        ImGui::GetColorU32(ImGuiCol_Text),
        object->name.c_str());

    if (ImGui::IsItemClicked()) {
        m_selectedObject = object;
    }

    bool shouldOpenRenamePopup = false;
    if (ImGui::BeginPopupContextItem("GameObjectHierarchyContextMenu")) {
        if (ImGui::MenuItem("Add empty child")) {
            object->AddChild(&_AddGameObject(0, -1));
        }

        if (ImGui::MenuItem("Rename")) {
            shouldOpenRenamePopup = true;
        }

        if (ImGui::MenuItem("Delete")) {
            _DeleteGameObject(object);
        }
        ImGui::EndPopup();
    }

    if (m_selectedObject == object && ImGui::IsKeyPressed(ImGuiKey_F2) &&
        ImGui::IsItemFocused()) {
        shouldOpenRenamePopup = true;
    }

    if (shouldOpenRenamePopup) {
        ImGui::OpenPopup("RenameGameObjectPopup");
    }

    if (ImGui::BeginPopup("RenameGameObjectPopup")) {
        static char newName[128] = "";
        if (ImGui::IsWindowAppearing()) {
            newName[0] = '\0';
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::InputTextWithHint(
            "New Name", object->name.c_str(), newName, IM_ARRAYSIZE(newName));
        if (ImGui::Button("Rename") || ImGui::IsKeyPressed(ImGuiKey_Enter)) {
            if (strlen(newName) > 0 && object->name != newName) {
                RecordObjectUpdate(*object);
                object->name = newName;
            }
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    // Drag source
    if (ImGui::BeginDragDropSource()) {
        ImGui::SetDragDropPayload(
            "SYNGINE_GAMEOBJECT", &object, sizeof(Syngine::GameObject*));
        ImGui::Text(
            "%s",
            object->name.c_str()); // Display the name of the dragged object
        ImGui::EndDragDropSource();
    }

    // Drop Target
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* payload =
                ImGui::AcceptDragDropPayload("SYNGINE_GAMEOBJECT")) {
            Syngine::GameObject* droppedObject =
                *(Syngine::GameObject**)payload->Data;
            if (droppedObject) SetParentWithHistory(*droppedObject, object);
        }
        ImGui::EndDragDropTarget();
    }

    // Children
    if (open) {
        for (Syngine::GameObject* child : object->GetChildren()) {
            _DrawHierarchyNode(child, searchText);
        }
        ImGui::TreePop();
    }
    return true;
}

void UI::_RegisterInspectorWidgets() {
    InspectorRegistry::RegisterInspectorFunction(
        Syngine::DefaultComponents::SYN_COMPONENT_TRANSFORM,
        InspectorWidgets::DrawTransformWidget);
    InspectorRegistry::RegisterInspectorFunction(
        Syngine::DefaultComponents::SYN_COMPONENT_LIGHT_DIRECTIONAL,
        InspectorWidgets::DrawDirectionalLightWidget);
    InspectorRegistry::RegisterInspectorFunction(
        Syngine::DefaultComponents::SYN_COMPONENT_MESH,
        InspectorWidgets::DrawMeshComponentWidget);
    InspectorRegistry::RegisterInspectorFunction(
        Syngine::DefaultComponents::SYN_COMPONENT_RIGIDBODY,
        InspectorWidgets::DrawRigidbodyComponentWidget);
    InspectorRegistry::RegisterInspectorFunction(
        Syngine::DefaultComponents::SYN_COMPONENT_ZONE,
        InspectorWidgets::DrawZoneComponentWidget);
    InspectorRegistry::RegisterInspectorFunction(
        Syngine::DefaultComponents::SYN_COMPONENT_CAMERA,
        InspectorWidgets::DrawCameraComponentWidget);
    InspectorRegistry::RegisterInspectorFunction(
        Syngine::DefaultComponents::SYN_COMPONENT_BILLBOARD,
        InspectorWidgets::DrawBillboardComponentWidget);
    InspectorRegistry::RegisterInspectorFunction(
        Syngine::DefaultComponents::SYN_COMPONENT_PLAYER,
        InspectorWidgets::DrawPlayerComponentWidget);
}

void UI::Setup(std::string        projectName,
               scl::path          projectDirectory,
               ProjectSelector&   projects,
               const std::string& lastScene) {
    g_projectName      = projectName;
    g_projectDirectory = projectDirectory;
    m_projects         = &projects;
    AssetWindow::g_favorites.clear();
    if (const ProjectEntry* project = projects.Selected()) {
        for (const auto& favorite : project->favorites)
            AssetWindow::g_favorites.push_back(
                { favorite.path, favorite.name, favorite.directory });
    }

    AssetWindow::g_onFavoritesChanged = [this] {
        std::vector<ProjectFavorite> favorites;
        for (const auto& favorite : AssetWindow::g_favorites)
            favorites.push_back({ favorite.relativePath,
                                  favorite.displayName,
                                  favorite.isDirectory });
        if (!m_projects->SetFavorites(std::move(favorites)))
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR,
                                     "Project configuration",
                                     "The favorites could not be saved.",
                                     Syngine::Window::_GetSDLWindow());
    };

    m_sceneDialog = std::make_shared<SceneDialogState>();
    m_scene       = std::make_unique<Syngine::SceneInstance>("Untitled");
    if (!lastScene.empty()) _OpenScene(lastScene);

    _RegisterInspectorWidgets();
    Syngine::Logger::RegisterCallback(_LogMsgCb);
    IconManager::LoadIcons();
    AssetWindow::BuildFileTree(g_projectDirectory, g_projectName);

    scl::stream fontData = Syngine::Serializer::_ReadFromBundle(
        "fonts/fonts.spk", "LiberationSans-Regular.ttf");
    m_font = nullptr;
    if (fontData.size() > 0) {
        void* fontCopy = IM_ALLOC(fontData.size());
        if (fontCopy) {
            std::memcpy(fontCopy, fontData.data(), fontData.size());
            m_font = ImGui::GetIO().Fonts->AddFontFromMemoryTTF(
                fontCopy,
                static_cast<int>(fontData.size()),
                SYNSTUDIO_FONT_SIZE);
        }
    }

    if (!bgfx::isValid(m_logoTexture)) {
        m_logoTexture = Syngine::UI::Debug::ImGui_ImplBgfx::LoadTex(
            "imgs/builtin.spk", "Syngine_Logo_Banner_Rounded.png");
    }

    // Add the 4 tool keybinds on 1-4
    Syngine::InputAction::RegisterAction(
        "editor.tool.eyedropper",
        "Eyedropper Tool",
        "Tools",
        Syngine::KeyBinding(Syngine::KeyShortcut(Syngine::Scancode::NUM_1,
                                                 Syngine::Keymod::NONE)),
        { .onPressed = [this]() {
            if (!ImGui::GetIO().WantTextInput)
                m_sceneSettings.tool = Tool::Select;
        } });
    Syngine::InputAction::RegisterAction(
        "editor.tool.translate",
        "Translate Tool",
        "Tools",
        Syngine::KeyBinding(Syngine::KeyShortcut(Syngine::Scancode::NUM_2,
                                                 Syngine::Keymod::NONE)),
        { .onPressed = [this]() {
            if (!ImGui::GetIO().WantTextInput)
                m_sceneSettings.tool = Tool::Move;
        } });
    Syngine::InputAction::RegisterAction(
        "editor.tool.rotate",
        "Rotate Tool",
        "Tools",
        Syngine::KeyBinding(Syngine::KeyShortcut(Syngine::Scancode::NUM_3,
                                                 Syngine::Keymod::NONE)),
        { .onPressed = [this]() {
            if (!ImGui::GetIO().WantTextInput)
                m_sceneSettings.tool = Tool::Rotate;
        } });
    Syngine::InputAction::RegisterAction(
        "editor.tool.scale",
        "Scale Tool",
        "Tools",
        Syngine::KeyBinding(Syngine::KeyShortcut(Syngine::Scancode::NUM_4,
                                                 Syngine::Keymod::NONE)),
        { .onPressed = [this]() {
            if (!ImGui::GetIO().WantTextInput)
                m_sceneSettings.tool = Tool::Scale;
        } });
}

void UI::_DeleteGameObject(Syngine::GameObject* object) {
    if (!object) return;
    History::AddAction({ HistoryActionType::RemoveObject, object->GetID() });
    Syngine::GameObjectRegistry::RemoveGameObject(object);
    if (m_selectedObject == object) m_selectedObject = nullptr;
}

void UI::_DuplicateSelectedObject() {
    if (!m_selectedObject) return;
    Syngine::GameObject& clone =
        Syngine::GameObjectRegistry::CloneGameObject(*m_selectedObject);
    if (Syngine::GameObject* parent = m_selectedObject->GetParent())
        clone.SetParent(parent);
    m_selectedObject = &clone;
    History::AddAction({ HistoryActionType::AddObject, clone.GetID() });
}

void UI::Shutdown() {
    AssetWindow::g_onFavoritesChanged = nullptr;
    m_scene.reset();
    if (bgfx::isValid(m_logoTexture)) {
        bgfx::destroy(m_logoTexture);
        m_logoTexture = BGFX_INVALID_HANDLE;
    }
    AssetWindow::Shutdown();
    IconManager::UnloadIcons();
    if (m_font) {
        ImGui::GetIO().Fonts->Clear();
        m_font = nullptr;
    }
}

void UI::CancelGizmoEdit() {
    if (!m_gizmo.IsDragging()) return;
    const auto& objects = Syngine::GameObjectRegistry::GetAllGameObjects();
    const bool  exists =
        std::any_of(objects.begin(), objects.end(), [this](const auto& entry) {
            return &entry.second == m_gizmoObject;
        });
    m_gizmo.Cancel(exists ? m_gizmoObject : nullptr);
    m_gizmoStart = Syngine::Serializer::DataNode();
}

void UI::Draw(int frameNum) {
    ImGui::PushFont(m_font);
    _ProcessSceneDialog();
    _UpdateWindowTitle();
    if (m_confirmSceneChange) {
        ImGui::OpenPopup("Discard scene changes?");
        m_confirmSceneChange = false;
    }

    if (ImGui::BeginPopupModal("Discard scene changes?",
                               nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("Unsaved scene changes will be lost.");
        if (ImGui::Button("Discard")) {
            if (m_pendingScene.empty()) {
                _NewScene();
                if (!m_projects->SetLastScene(""))
                    SDL_ShowSimpleMessageBox(
                        SDL_MESSAGEBOX_ERROR,
                        "Project configuration",
                        "The last-opened scene could not be cleared.",
                        Syngine::Window::_GetSDLWindow());
            } else {
                _OpenScene(m_pendingScene);
            }
            m_pendingScene.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    const auto& objects = Syngine::GameObjectRegistry::GetAllGameObjects();
    const auto  exists  = [&objects](const Syngine::GameObject* object) {
        return std::any_of(
            objects.begin(), objects.end(), [object](const auto& entry) {
                return &entry.second == object;
            });
    };
    if (m_selectedObject && !exists(m_selectedObject)) {
        m_selectedObject = nullptr;
    }

    if (m_gizmoObject && !exists(m_gizmoObject)) {
        m_gizmo.Cancel(nullptr);
        m_gizmoObject = nullptr;
        m_gizmoStart  = Syngine::Serializer::DataNode();
    }
    DrawMainMenuBar();
    DrawMainDockspace();

    DrawScene();
    DrawHierarchy();
    DrawInspector();
    DrawConsole();
    DrawAssets();

    ImGuiIO&   io = ImGui::GetIO();
    const bool shortcutsEnabled =
        !io.WantTextInput &&
        !ImGui::IsPopupOpen(nullptr,
                            ImGuiPopupFlags_AnyPopupId |
                                ImGuiPopupFlags_AnyPopupLevel);
    if (shortcutsEnabled) {
        if (io.KeyMods == ImGuiMod_Ctrl && ImGui::IsKeyPressed(ImGuiKey_O)) {
            _ShowSceneDialog(false);
        }

        if (io.KeyMods == ImGuiMod_Ctrl && ImGui::IsKeyPressed(ImGuiKey_S)) {
            if (m_scenePath.empty())
                _ShowSceneDialog(true);
            else
                _SaveScene(m_scenePath);
        }

        if (ImGui::IsKeyPressed(ImGuiKey_Delete) && m_selectedObject) {
            _DeleteGameObject(m_selectedObject);
        }

        if (io.KeyMods == ImGuiMod_Shift) {
            if (ImGui::IsKeyPressed(ImGuiKey_1))
                ImGui::SetWindowFocus("Hierarchy");
            if (ImGui::IsKeyPressed(ImGuiKey_2))
                ImGui::SetWindowFocus("Inspector");
            if (ImGui::IsKeyPressed(ImGuiKey_3))
                ImGui::SetWindowFocus("Assets");
            if (ImGui::IsKeyPressed(ImGuiKey_4))
                ImGui::SetWindowFocus("Console");
            if (ImGui::IsKeyPressed(ImGuiKey_5)) ImGui::SetWindowFocus("Scene");
        }
    }

    Syngine::DebugModes debug = Syngine::Core::GetDebugMode();
    debug.WireframeObjects.clear();

    // Highlight the selected object and its children with wireframe debug mode.
    if (m_selectedObject) {
        const auto addObjectAndChildren =
            [&debug](auto&& self, Syngine::GameObject* object) -> void {
            if (!object) return;
            debug.WireframeObjects.push_back(object);
            for (Syngine::GameObject* child : object->GetChildren()) {
                self(self, child);
            }
        };
        addObjectAndChildren(addObjectAndChildren, m_selectedObject);
    }
    Syngine::Core::SetDebugMode(debug);

    if (m_selectedObject && ImGui::IsKeyDown(ImGuiKey_F) &&
        !ImGui::GetIO().WantTextInput) {
        EditorScene::FocusSelectedObject(*m_selectedObject);
    }

    m_selectedAsset = AssetWindow::m_selectedAsset;
    ImGui::PopFont();
}

void UI::BuildDefaultLayout(ImGuiID dockSpace) {
    ImGui::DockBuilderRemoveNode(dockSpace);
    ImGui::DockBuilderAddNode(dockSpace, ImGuiDockNodeFlags_DockSpace);

    ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImVec2         workSize = viewport->WorkSize;
    ImVec2         workPos  = viewport->WorkPos;
    workSize.y -= ImGui::GetFrameHeightWithSpacing();

    ImGui::DockBuilderSetNodeSize(dockSpace, workSize);
    ImGui::DockBuilderSetNodePos(dockSpace, workPos);

    ImGuiID left;
    ImGuiID right;
    ImGuiID top;
    ImGuiID bottom;

    ImGui::DockBuilderSplitNode(
        dockSpace, ImGuiDir_Left, 0.2f, &left, &dockSpace);
    ImGui::DockBuilderSplitNode(
        dockSpace, ImGuiDir_Right, 0.25f, &right, &dockSpace);
    ImGui::DockBuilderSplitNode(
        dockSpace, ImGuiDir_Down, 0.35f, &bottom, &dockSpace);

    ImGui::DockBuilderDockWindow("Hierarchy", left);
    ImGui::DockBuilderDockWindow("Inspector", right);
    ImGui::DockBuilderDockWindow("Console", bottom);
    ImGui::DockBuilderDockWindow("Assets", bottom);
    ImGui::DockBuilderDockWindow("Scene", dockSpace);
    ImGui::DockBuilderDockWindow("Game", dockSpace);

    ImGui::DockBuilderFinish(dockSpace);
}

void UI::DrawMainDockspace() {
    ImGuiViewport* viewport     = ImGui::GetMainViewport();
    const float    footerHeight = ImGui::GetFrameHeightWithSpacing();

    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    ImGui::SetNextWindowViewport(viewport->ID);

    ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus |
        ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse;

    ImGui::Begin("EditorDockspace", nullptr, flags);

    ImGuiID dockSpace = ImGui::GetID("MainDockspace");

    if (!m_layoutBuilt && !ConfigFileExists) {
        BuildDefaultLayout(dockSpace);
        m_layoutBuilt = true;
    }

    ImGui::DockSpace(dockSpace, ImVec2(0, -footerHeight), 0);

    ImGui::BeginChild(
        "DockspaceFooter", ImVec2(0, footerHeight), ImGuiChildFlags_FrameStyle);

    const LogMessage* mostRecentError = nullptr;
    for (auto message = m_logMessages.rbegin(); message != m_logMessages.rend();
         ++message) {
        if (message->level == "ERROR") {
            mostRecentError = &*message;
            break;
        }
    }

    if (mostRecentError) {
        ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(255, 0, 0, 255));
        ImGui::Text("[%s] %s",
                    mostRecentError->level.c_str(),
                    mostRecentError->message.c_str());
        ImGui::PopStyleColor();
    }

    ImGui::EndChild();

    ImGui::End();
}

void UI::DrawMainMenuBar() {
    if (ImGui::BeginMainMenuBar()) {
        if (ImGui::BeginMenu("File")) {
            if (ImGui::MenuItem("New Scene")) {
                m_pendingScene.clear();
                m_confirmSceneChange = true;
            }
            if (ImGui::MenuItem("Open Scene...", "Ctrl+O")) {
                _ShowSceneDialog(false);
            }
            if (ImGui::MenuItem("Save Scene...", "Ctrl+S")) {
                if (m_scenePath.empty())
                    _ShowSceneDialog(true);
                else
                    _SaveScene(m_scenePath);
            }
            if (ImGui::MenuItem("Save Scene As...")) _ShowSceneDialog(true);
            ImGui::Separator();
            if (ImGui::MenuItem("Exit")) {
                // Exit application
                Syngine::Core::Quit();
            }
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Edit")) {
            if (ImGui::MenuItem("Undo", "Ctrl+Z")) {
                // Undo action
            }
            if (ImGui::MenuItem("Redo", "Ctrl+Y")) {
                // Redo action
            }
            ImGui::Separator();
            ImGui::MenuItem("Preferences");
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("View")) {
            if (ImGui::MenuItem("Hierarchy", "Shift+1")) {
                // Toggle Hierarchy window
                ImGui::SetWindowFocus("Hierarchy");
            }
            if (ImGui::MenuItem("Inspector", "Shift+2")) {
                // Toggle Inspector window
                ImGui::SetWindowFocus("Inspector");
            }
            if (ImGui::MenuItem("Assets", "Shift+3")) {
                // Toggle Assets window
                ImGui::SetWindowFocus("Assets");
            }
            if (ImGui::MenuItem("Console", "Shift+4")) {
                // Toggle Console window
                ImGui::SetWindowFocus("Console");
            }
            if (ImGui::MenuItem("Scene", "Shift+5")) {
                // Toggle Scene window
                ImGui::SetWindowFocus("Scene");
            }
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Add")) {
            if (ImGui::MenuItem("Empty")) {
                _AddGameObject(0, -1);
            }
            if (ImGui::MenuItem("Cube")) {
                _AddGameObject(3, 0);
            }
            if (ImGui::MenuItem("Sphere")) {
                _AddGameObject(3, 1);
            }
            ImGui::EndMenu();
        }

        bool openAbout = false;
        if (ImGui::BeginMenu("Help")) {
            if (ImGui::MenuItem("About")) {
                openAbout = true;
            }
            ImGui::EndMenu();
        }

        if (openAbout) {
            ImGui::OpenPopup("About");
        }

        if (ImGui::BeginPopup("About")) {
            ImGui::Text("Syngine Studio\nVersion: %s",
                        SYNGINE_STUDIO_VERSION_STRING);
            ImGui::Separator();
            ImGui::Text("Licensed under the MIT License, with licensed "
                        "technology from:");
            ImGui::TextLinkOpenURL("Syngine",
                                   "https://github.com/SentyTek/Syngine");
            ImGui::SameLine();
            ImGui::TextLinkOpenURL("ImGui", "https://github.com/ocornut/imgui");

            ImGui::TextLinkOpenURL("Syngine Studio on GitHub",
                                   "https://github.com/SentyTek/"
                                   "SyngineStudio");
            ImGui::Separator();
            ImGui::Image(Syngine::UI::Debug::SImGui::ToImGui(m_logoTexture),
                         ImVec2(600, 200));
            ImGui::Text("© 2025-2026 SentyTek Software. All rights reserved.");

            if (ImGui::Button("Close")) {
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        ImGui::EndMainMenuBar();
    }
}

void UI::DrawScene() {
    static bool viewPortActive  = false;
    static bool viewPortHovered = false;
    ImGui::Begin("Scene", nullptr, m_wFlags);
    FocusCurrentWindowOnRightClick();

    // Scene controls buttons
    {
        ImVec2       s            = ImVec2(19, 19);
        ImTextureRef toolGrabIcon = ImTextureRef(
            IconManager::GetIconImGui(std::string("buttons/tools/select")));
        bool pushed = false;
        if (m_sceneSettings.tool == Tool::Select) {
            ImGui::PushStyleColor(
                ImGuiCol_Button,
                ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
            pushed = true;
        }
        if (ImGui::ImageButton("tool_grab", toolGrabIcon, s)) {
            m_sceneSettings.tool = Tool::Select;
        }
        if (pushed) {
            ImGui::PopStyleColor();
            pushed = false;
        }
        ImGui::SetItemTooltip("Eyedropper");

        ImGui::SameLine();
        ImTextureRef toolMoveIcon = ImTextureRef(
            IconManager::GetIconImGui(std::string("buttons/tools/translate")));
        if (m_sceneSettings.tool == Tool::Move) {
            ImGui::PushStyleColor(
                ImGuiCol_Button,
                ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
            pushed = true;
        }
        if (ImGui::ImageButton("tool_move", toolMoveIcon, s)) {
            m_sceneSettings.tool = Tool::Move;
        }
        if (pushed) {
            ImGui::PopStyleColor();
            pushed = false;
        }
        ImGui::SetItemTooltip("Move");

        ImGui::SameLine();
        ImTextureRef toolRotateIcon = ImTextureRef(
            IconManager::GetIconImGui(std::string("buttons/tools/rotate")));
        if (m_sceneSettings.tool == Tool::Rotate) {
            ImGui::PushStyleColor(
                ImGuiCol_Button,
                ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
            pushed = true;
        }
        if (ImGui::ImageButton("tool_rotate", toolRotateIcon, s)) {
            m_sceneSettings.tool = Tool::Rotate;
        }
        if (pushed) {
            ImGui::PopStyleColor();
            pushed = false;
        }
        ImGui::SetItemTooltip("Rotate");

        ImGui::SameLine();
        ImTextureRef toolScaleIcon = ImTextureRef(
            IconManager::GetIconImGui(std::string("buttons/tools/scale")));
        if (m_sceneSettings.tool == Tool::Scale) {
            ImGui::PushStyleColor(
                ImGuiCol_Button,
                ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
            pushed = true;
        }
        if (ImGui::ImageButton("tool_scale", toolScaleIcon, s)) {
            m_sceneSettings.tool = Tool::Scale;
        }
        if (pushed) {
            ImGui::PopStyleColor();
            pushed = false;
        }
        ImGui::SetItemTooltip("Scale");

        ImGui::SameLine();
        ImVec2 cursorPos = ImGui::GetCursorScreenPos();
        ImGui::SetCursorScreenPos(ImVec2(cursorPos.x + 10, cursorPos.y));
        ImTextureRef toolGrid = ImTextureRef(
            IconManager::GetIconImGui(std::string("buttons/grid_unlock")));
        if (m_sceneSettings.gridSnap) {
            ImGui::PushStyleColor(
                ImGuiCol_Button,
                ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
            pushed = true;
        }
        if (ImGui::ImageButton("tool_grid", toolGrid, s)) {
            m_sceneSettings.gridSnap = !m_sceneSettings.gridSnap;
        }
        if (pushed) {
            ImGui::PopStyleColor();
            pushed = false;
        }
        ImGui::SetItemTooltip("Toggle Grid Snap");

        ImGui::SameLine();
        ImGui::SetNextItemWidth(100.0f);
        if (ImGui::InputFloat("##snap_amt",
                              &m_sceneSettings.snapAmount,
                              0.1f,
                              1.0f,
                              "%.3f")) {
        }
        ImGui::SetItemTooltip("Snap Amount");

        ImGui::SameLine();
        ImGui::SetNextItemWidth(100.0f);
        ImGui::DragFloat("Camera Speed",
                         &EditorScene::cameraSpeed,
                         0.1f,
                         0.0f,
                         EditorScene::editorState.DEFAULT_MAX_EDITOR_SPEED,
                         "%.1f");
        ImGui::SetItemTooltip("Camera Speed");

        ImGui::SameLine(ImGui::GetContentRegionAvail().x - 150);
        ImTextureRef reloadShaders = ImTextureRef(
            IconManager::GetIconImGui(std::string("buttons/reload_shaders")));
        if (ImGui::ImageButton("reload_shaders", reloadShaders, s)) {
            Syngine::Core::_ReloadShaders(); // Will do some extra plumbing too
        }
        ImGui::SetItemTooltip("Reload Shaders");

        ImGui::SameLine();
        ImTextureRef reloadMeshes = ImTextureRef(
            IconManager::GetIconImGui(std::string("buttons/reload_meshes")));
        if (ImGui::ImageButton("reload_meshes", reloadMeshes, s)) {
            Syngine::Core::_ReloadChangedAssets(); // Does the extra checks for
                                                   // changed assets
        }
        ImGui::SetItemTooltip("Reload Meshes");

        ImGui::SameLine();
        ImTextureRef reloadLua = ImTextureRef(
            IconManager::GetIconImGui(std::string("buttons/reload_lua")));
        if (ImGui::ImageButton("reload_lua", reloadLua, s)) {
            Syngine::Core::_ReloadLua(); // Reload the Lua scripts
        }
        ImGui::SetItemTooltip("Reload Lua Scripts");

        ImGui::SameLine(ImGui::GetContentRegionAvail().x - 20);
        ImTextureRef toolDebug = ImTextureRef(
            IconManager::GetIconImGui(std::string("buttons/debug/toggle")));
        if (ImGui::ImageButton("tool_debug", toolDebug, s)) {
            ImGui::OpenPopup("DebugSettingsPopup");
        }
        ImGui::SetItemTooltip("Toggle Debug Settings");

        if (ImGui::BeginPopup("DebugSettingsPopup")) {
            Syngine::DebugModes mode = Syngine::Core::GetDebugMode();
            if (SelectableWithIcon("Physics Wireframes",
                                   "buttons/debug/wireframes",
                                   true,
                                   mode.PhysWireframes)) {
                mode.PhysWireframes = !mode.PhysWireframes;
                Syngine::Core::SetDebugMode(mode);
            }
            if (SelectableWithIcon("CSM Bounds",
                                   "buttons/debug/shadows",
                                   true,
                                   mode.CSMBounds)) {
                mode.CSMBounds = !mode.CSMBounds;
                Syngine::Core::SetDebugMode(mode);
            }
            if (SelectableWithIcon(
                    "Gizmos", "buttons/debug/gizmos", true, mode.Gizmos)) {
                mode.Gizmos = !mode.Gizmos;
                Syngine::Core::SetDebugMode(mode);
            }
            if (SelectableWithIcon("Bounding Boxes",
                                   "buttons/debug/bounding_boxes",
                                   true,
                                   mode.DrawBoundingBoxes)) {
                mode.DrawBoundingBoxes = !mode.DrawBoundingBoxes;
                Syngine::Core::SetDebugMode(mode);
            }
            ImGui::EndPopup();
        }
    }

    ImVec2 avail = ImGui::GetContentRegionAvail();

    float aspect = Syngine::Renderer::width / (float)Syngine::Renderer::height;

    float width  = avail.x;
    float height = width / aspect;

    if (height > avail.y) {
        height = avail.y;
        width  = height * aspect;
    }

    ImGui::Image(Syngine::UI::Debug::SImGui::ToImGui(
                     Syngine::Renderer::GetSceneTexture()),
                 ImVec2(width, height));

    viewPortHovered = ImGui::IsItemHovered();

    bool gizmoConsumed = false;
    if (width > 0.0f && height > 0.0f && EditorScene::editorCamera) {
        const ImVec2                 mousePos = ImGui::GetMousePos();
        const ImVec2                 imageMin = ImGui::GetItemRectMin();
        const Syngine::Math::Vector2 screenPoint(
            (mousePos.x - imageMin.x) * Syngine::Renderer::width / width,
            (mousePos.y - imageMin.y) * Syngine::Renderer::height / height);

        if (m_gizmoObject != m_selectedObject ||
            m_sceneSettings.tool == Tool::Select) {
            m_gizmo.Cancel(m_gizmoObject);
            m_gizmoObject = m_selectedObject;
            m_gizmoStart  = Syngine::Serializer::DataNode();
        }

        if (m_sceneSettings.tool != Tool::Select && m_selectedObject) {
            TransformGizmo::Mode mode = m_sceneSettings.tool == Tool::Move
                                            ? TransformGizmo::Mode::Move
                                        : m_sceneSettings.tool == Tool::Rotate
                                            ? TransformGizmo::Mode::Rotate
                                            : TransformGizmo::Mode::Scale;
            const Syngine::Math::Vector3 camPos =
                EditorScene::editorCamera->GetCamera().eye;

            TransformGizmo::Input in;
            in.ray = EditorScene::editorCamera->ScreenPointToRay(screenPoint);
            in.rayValid   = viewPortHovered &&
                            !EditorScene::editorState.rmbHeld &&
                            !ImGui::IsMouseDown(ImGuiMouseButton_Right);
            in.pressed    = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
            in.down       = ImGui::IsMouseDown(ImGuiMouseButton_Left);
            in.cancel     = ImGui::IsKeyPressed(ImGuiKey_Escape);
            in.snap       = m_sceneSettings.gridSnap;
            in.snapAmount = m_sceneSettings.snapAmount;

            auto* transform =
                m_selectedObject->GetComponent<Syngine::TransformComponent>();
            const bool                    wasDragging = m_gizmo.IsDragging();
            Syngine::Serializer::DataNode before;
            if (transform && !wasDragging && in.pressed)
                before = History::CaptureComponent(*transform);
            gizmoConsumed = m_gizmo.Update(m_selectedObject, mode, camPos, in);
            if (!wasDragging && m_gizmo.IsDragging()) {
                m_gizmoStart = before;
            } else if (wasDragging && !m_gizmo.IsDragging()) {
                if (transform && !m_gizmoStart.IsNull() &&
                    !History::EqualState(m_gizmoStart,
                                         History::CaptureComponent(*transform)))
                    History::AddAction({ HistoryActionType::UpdateComponent,
                                         m_selectedObject->GetID(),
                                         m_gizmoStart });
                m_gizmoStart = Syngine::Serializer::DataNode();
            }
            m_gizmo.Submit(m_selectedObject, mode, camPos);
        }
    }

    if (viewPortHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
        !gizmoConsumed && width > 0.0f && height > 0.0f &&
        EditorScene::editorCamera && m_sceneSettings.tool == Tool::Select) {
        const ImVec2                 mousePos = ImGui::GetMousePos();
        const ImVec2                 imageMin = ImGui::GetItemRectMin();
        const Syngine::Math::Vector2 screenPoint(
            (mousePos.x - imageMin.x) * Syngine::Renderer::width / width,
            (mousePos.y - imageMin.y) * Syngine::Renderer::height / height);
        Syngine::Math::Ray ray =
            EditorScene::editorCamera->ScreenPointToRay(screenPoint);
        auto hit = Syngine::Core::Get()->GetPhysicsManager()->Raycast(ray);
        if (hit.hit && hit.object) {
            m_selectedObject = hit.object;
        } else {
            m_selectedObject = nullptr;
        }
    }

    if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
        viewPortActive = true;
    } else if (!viewPortHovered) {
        viewPortActive = false;
    }

    ImGui::End();

    Syngine::Core::viewportHovered = viewPortHovered;
    Syngine::Core::viewportActive  = viewPortActive;
}

void UI::DrawHierarchy() {
    ImGui::Begin("Hierarchy", nullptr, m_wFlags);
    FocusCurrentWindowOnRightClick();

    if (ImGui::Button("+")) {
        ImGui::OpenPopup("AddGameObjectPopup");
    }
    if (ImGui::BeginPopup("AddGameObjectPopup")) {
        if (ImGui::MenuItem("Empty")) {
            _AddGameObject(0, -1);
        }
        if (ImGui::MenuItem("Cube")) {
            _AddGameObject(3, 0);
        }
        if (ImGui::MenuItem("Sphere")) {
            _AddGameObject(3, 1);
        }
        ImGui::EndPopup();
    }

    ImGui::SameLine();
    static char searchBuffer[128] = "";
    ImGui::InputTextWithHint(
        "##HierarchySearch", "Search", searchBuffer, sizeof(searchBuffer));

    // Figure out root objects
    const auto& allObjects = Syngine::GameObjectRegistry::GetAllGameObjects();
    std::vector<const Syngine::GameObject*> rootObjects;
    for (auto& [id, object] : allObjects) {
        if (!object.GetParent()) {
            rootObjects.push_back(&object);
        }
    }

    ImGui::BeginChild("HierarchyTree", ImVec2(0, 0));

    for (const Syngine::GameObject* rootObject : rootObjects) {
        _DrawHierarchyNode(const_cast<Syngine::GameObject*>(rootObject),
                           searchBuffer);
    }

    // If dropped in empty space become a root object (no parent)
    float  treeBottom = ImGui::GetCursorScreenPos().y;
    ImVec2 min        = ImVec2(ImGui::GetWindowPos().x, treeBottom);
    ImVec2 max = ImVec2(ImGui::GetWindowPos().x + ImGui::GetWindowSize().x,
                        ImGui::GetWindowPos().y + ImGui::GetWindowSize().y);
    if (ImGui::BeginDragDropTargetCustom(ImRect(min, max),
                                         ImGui::GetID("HierarchyTree"))) {
        if (const ImGuiPayload* payload =
                ImGui::AcceptDragDropPayload("SYNGINE_GAMEOBJECT")) {
            auto object = *static_cast<Syngine::GameObject**>(payload->Data);

            if (object) SetParentWithHistory(*object, nullptr);
        }

        ImGui::EndDragDropTarget();
    }

    if (ImGui::BeginPopupContextWindow(nullptr,
                                       ImGuiPopupFlags_NoOpenOverItems)) {
        if (ImGui::MenuItem("Add Empty GameObject", "Ctrl+A")) {
            _AddGameObject(0, -1);
        }
        if (ImGui::MenuItem("Add Cube")) {
            _AddGameObject(3, 0);
        }
        if (ImGui::MenuItem("Add Sphere")) {
            _AddGameObject(3, 1);
        }
        ImGui::EndPopup();
    }

    // Deselect the currently selected object if the user clicks on empty space
    // in the hierarchy window
    if (ImGui::IsWindowHovered() &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        m_selectedObject = nullptr;
    }

    ImGui::EndChild();

    ImGuiIO& io = ImGui::GetIO();
    if (!io.WantTextInput &&
        !ImGui::IsPopupOpen(nullptr,
                            ImGuiPopupFlags_AnyPopupId |
                                ImGuiPopupFlags_AnyPopupLevel) &&
        io.KeyMods == ImGuiMod_Ctrl &&
        ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) {
        if (ImGui::IsKeyPressed(ImGuiKey_A, false)) _AddGameObject(0, -1);
        if (ImGui::IsKeyPressed(ImGuiKey_D)) _DuplicateSelectedObject();
    }

    ImGui::End();
}

void UI::DrawInspector() {
    ImGui::Begin("Inspector", nullptr, m_wFlags);
    FocusCurrentWindowOnRightClick();

    if (m_selectedObject) {
        ImGui::PushID(m_selectedObject->GetID().ToString().c_str());
        EditObjectText("Name", m_selectedObject->name, *m_selectedObject);

        bool active = m_selectedObject->IsActive();
        if (ImGui::Checkbox("Enabled", &active)) {
            m_selectedObject->SetActive(active);
        }

        if (ImGui::CollapsingHeader("Tags")) {
            auto tags = m_selectedObject->GetTags();
            for (size_t i = 0; i < tags.size(); ++i) {
                ImGui::PushID(static_cast<int>(i));
                if (EditObjectText("##tag", tags[i], *m_selectedObject)) {
                    m_selectedObject->SetTags(tags);
                }
                ImGui::SameLine();
                if (ImGui::Button("Remove")) {
                    RecordObjectUpdate(*m_selectedObject);
                    m_selectedObject->RemoveTag(tags[i]);
                    tags.erase(tags.begin() + i);
                    --i;
                }
                ImGui::PopID();
            }
            if (ImGui::Button("Add Tag") &&
                !m_selectedObject->HasTag("NewTag")) {
                RecordObjectUpdate(*m_selectedObject);
                m_selectedObject->AddTag("NewTag");
            }
        }
        ImGui::Separator();

        SynEditor::InspectorRegistry::Draw(*m_selectedObject);
        ImGui::PopID();

        ImGui::Separator();
        if (ImGui::Button("Add Component")) {
            ImGui::OpenPopup("AddComponentPopup");
        }

        if (ImGui::BeginPopup("AddComponentPopup")) {
            std::vector<HistoryAction> added;
            auto recordAdded = [&](Syngine::IComponent* component) {
                if (component)
                    added.push_back({ HistoryActionType::AddComponent,
                                      m_selectedObject->GetID(),
                                      History::CaptureComponent(*component) });
            };
            if (SelectableWithIcon("Transform", "component/transform")) {
                recordAdded(m_selectedObject
                                ->AddComponent<Syngine::TransformComponent>());
            }
            if (SelectableWithIcon("Mesh", "component/mesh")) {
                recordAdded(
                    m_selectedObject->AddComponent<Syngine::MeshComponent>());
            }
            if (SelectableWithIcon("Rigidbody", "component/rigidbody")) {
                Syngine::RigidbodyParameters p{};
                recordAdded(
                    m_selectedObject->AddComponent<Syngine::RigidbodyComponent>(
                        p));
            }
            if (SelectableWithIcon("Billboard", "component/billboard")) {
                recordAdded(
                    m_selectedObject->AddComponent<Syngine::BillboardComponent>(
                        "", ""));
            }
            if (SelectableWithIcon("Camera", "component/camera")) {
                if (auto* camera =
                        m_selectedObject
                            ->AddComponent<Syngine::CameraComponent>()) {
                    camera->syncToTransform = true;
                    recordAdded(camera);
                }
            }
            if (SelectableWithIcon("Player Controller",
                                   "component/player_controller")) {
                if (!m_selectedObject->HasComponent(
                        Syngine::SYN_COMPONENT_PLAYER)) {
                    recordAdded(
                        m_selectedObject
                            ->AddComponent<Syngine::TransformComponent>());
                    recordAdded(m_selectedObject
                                    ->AddComponent<Syngine::CameraComponent>());
                    recordAdded(m_selectedObject
                                    ->AddComponent<Syngine::PlayerComponent>(
                                        m_selectedObject->GetComponent<
                                            Syngine::CameraComponent>()));
                }
            }
            if (SelectableWithIcon("Zone", "component/zone")) {
                if (auto* transform =
                        m_selectedObject
                            ->GetComponent<Syngine::TransformComponent>()) {
                    recordAdded(
                        m_selectedObject->AddComponent<Syngine::ZoneComponent>(
                            Syngine::ZoneShape::BOX,
                            transform->GetWorldPosition(),
                            Syngine::Math::Vector3(1.0f, 1.0f, 1.0f)));
                } else {
                    Syngine::Logger::Error(
                        "Cannot add zone without a transform");
                }
            }
            if (SelectableWithIcon("Directional Light",
                                   "component/directional_light")) {
                recordAdded(
                    m_selectedObject
                        ->AddComponent<Syngine::DirectionalLightComponent>(
                            Syngine::Vector3(0.f, -1.0f, 0.f),
                            Syngine::Vector3(1.0f),
                            1.0f));
            }
            History::AddActions(std::move(added));
            ImGui::EndPopup();
        }
    } else if (m_selectedAsset) {
        ImGui::Text("Asset selected: %s", m_selectedAsset->displayName.c_str());
        ImGui::Separator();

        if (bgfx::isValid(m_selectedAsset->thumbnail)) {
            ImGui::Image(
                Syngine::UI::Debug::SImGui::ToImGui(m_selectedAsset->thumbnail),
                ImVec2(128, 128));
        } else {
            ImGui::Text("No Thumbnail");
        }

        ImGui::Text("Path on disk: %s",
                    m_selectedAsset->path.absoluteDiskPath.c_str());
        ImGui::Text("Bundle path: %s", m_selectedAsset->path.bundlePath.cstr());
        ImGui::Text("Path in bundle: %s",
                    m_selectedAsset->path.pathInBundle.cstr());
        ImGui::Text("Asset type: %s",
                    ASSET_TYPE_TO_STRING(m_selectedAsset->type));
        ImGui::Text("Asset source: %s",
                    ASSET_SOURCE_TO_STRING(m_selectedAsset->source));
        ImGui::Text("Asset size on disk: %u KB",
                    m_selectedAsset->sizeDisk / 1000);
        ImGui::Text("Asset size in VFS: %u KB",
                    m_selectedAsset->sizeVFS / 1000);

    } else {
        ImGui::Text("No object or asset selected :(");
    }

    ImGui::End();
}

void UI::DrawAssets() {
    ImGui::Begin("Assets",
                 nullptr,
                 m_wFlags | ImGuiWindowFlags_NoScrollbar |
                     ImGuiWindowFlags_NoScrollWithMouse);
    FocusCurrentWindowOnRightClick();

    const float           rowHeight = ImGui::GetFrameHeightWithSpacing();
    const AssetDirectory* currentDirectory =
        AssetWindow::GetCurrentShownDirectory();
    static char assetSearchBuffer[128] = "";

    ImGui::BeginChild("AssetHeader", ImVec2(0, rowHeight));
    if (ImGui::Button("<")) {
        AssetWindow::NavigateBack();
    }
    ImGui::SetItemTooltip("Previous");

    ImGui::SameLine();
    if (ImGui::Button(">")) {
        AssetWindow::NavigateForward();
    }
    ImGui::SetItemTooltip("Next");

    ImGui::SameLine();
    if (ImGui::Button("/\\")) {
        if (currentDirectory && currentDirectory->parent) {
            AssetWindow::SetCurrentShownDirectory(currentDirectory->parent);
        }
    }
    ImGui::SetItemTooltip("Up");

    std::vector<const AssetDirectory*> breadcrumbs;
    for (const AssetDirectory* directory = currentDirectory; directory;
         directory                       = directory->parent) {
        if (directory != AssetWindow::g_rootDirectory.get()) {
            breadcrumbs.push_back(directory);
        }
    }
    for (size_t index = breadcrumbs.size(); index-- > 0;) {
        if (index != breadcrumbs.size() - 1) {
            ImGui::SameLine();
            ImGui::Text("/");
        }
        ImGui::SameLine();
        ImGui::PushID(breadcrumbs[index]);
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0, 0, 0, 0));
        if (ImGui::Button(breadcrumbs[index]->name.c_str())) {
            AssetWindow::SetCurrentShownDirectory(breadcrumbs[index]);
        }
        ImGui::PopStyleColor(3);
        ImGui::PopID();
    }
    ImGui::SameLine(ImGui::GetContentRegionAvail().x - 200);
    ImGui::InputTextWithHint("##AssetsSearch",
                             "Search",
                             assetSearchBuffer,
                             sizeof(assetSearchBuffer));

    ImGui::EndChild();
    ImGui::Separator();

    ImGui::BeginChild(
        "AssetsSidebar", ImVec2(160, -rowHeight), ImGuiChildFlags_Borders);
    ImGui::Text("Sources");
    ImGui::Separator();

    if (ImGui::Button("Assets", ImVec2(-1, 0))) {
        const AssetDirectory* projectDirectory =
            AssetWindow::SearchForDirectory("assets");
        AssetWindow::SetCurrentShownDirectory(projectDirectory);
    }

    if (ImGui::Button("Game", ImVec2(-1, 0))) {
        const AssetDirectory* gameDirectory =
            AssetWindow::SearchForDirectory("game");
        AssetWindow::SetCurrentShownDirectory(gameDirectory);
    }

    if (ImGui::Button("Engine", ImVec2(-1, 0))) {
        const AssetDirectory* engineDirectory =
            AssetWindow::SearchForDirectory("engine");
        AssetWindow::SetCurrentShownDirectory(engineDirectory);
    }

    ImGui::Separator();
    ImGui::Text("Favorites");
    ImGui::Separator();
    std::string favoriteToRemove;
    for (const FavoriteEntry& favorite : AssetWindow::g_favorites) {
        ImGui::PushID(favorite.relativePath.c_str());
        if (ImGui::Button(favorite.displayName.c_str(), ImVec2(-1, 0))) {
            AssetWindow::NavigateToFavorite(favorite);
        }
        if (ImGui::BeginPopupContextItem("FavoriteContextMenu")) {
            if (ImGui::MenuItem("Remove from Favorites")) {
                favoriteToRemove = favorite.relativePath;
            }
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    if (!favoriteToRemove.empty()) {
        AssetWindow::ToggleFavorite(favoriteToRemove, "", false);
    }

    ImGui::Separator();
    if (ImGui::Button("Build Assets", ImVec2(-1, 0))) {
        // configures and runs cmake in the project dir on a worker thread
        ImGui::OpenPopup("Asset Build Output");
        BackgroundActivities::RunCmake(g_projectDirectory.cstr());
    }
    BackgroundActivities::RenderCmake();
    ImGui::EndChild();

    ImGui::SameLine();
    ImGui::BeginChild("AssetsContent", ImVec2(0, -rowHeight));
    AssetWindow::DrawAssetTree(assetSearchBuffer);

    if (ImGui::IsWindowHovered() &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        AssetWindow::m_selectedAsset = nullptr;
        m_selectedAsset              = nullptr;
    }

    ImGui::EndChild();

    ImGui::BeginChild(
        "AssetsFooter", ImVec2(0, rowHeight), ImGuiChildFlags_FrameStyle);

    ImGui::Text("Assets: %i    Size: (%u KB / %u KB) (compressed/disk)",
                AssetWindow::g_numShownAssets,
                AssetWindow::g_shownAssetsTotalSizeVFS / 1000,
                AssetWindow::g_shownAssetsTotalSizeDisk / 1000);

    const std::string selectedAssetName =
        AssetWindow::GetSelectedAssetDisplayName();
    if (!selectedAssetName.empty()) {
        ImGui::SameLine();
        ImGui::Text("    Selected: %s", selectedAssetName.c_str());
    }
    ImGui::EndChild();
    ImGui::End();
}

void UI::DrawConsole() {
    ImGui::Begin("Console", nullptr, m_wFlags);
    FocusCurrentWindowOnRightClick();

    if (ImGui::Button("Clear")) {
        m_logMessages.clear();
    }

    static bool autoScroll = true;
    static bool showInfo   = true;
    static bool showWarn   = true;
    static bool showError  = true;
    ImGui::SameLine();
    ImGui::Checkbox("Auto Scroll", &autoScroll);
    ImGui::SameLine();
    ImGui::Checkbox("Info", &showInfo);
    ImGui::SameLine();
    ImGui::Checkbox("Warn", &showWarn);
    ImGui::SameLine();
    ImGui::Checkbox("Error", &showError);
    ImGui::SameLine(ImGui::GetContentRegionAvail().x - 200);
    char consoleSearchBuf[128] = "";
    ImGui::InputText("Search", consoleSearchBuf, sizeof(consoleSearchBuf));
    ImGui::Separator();

    ImGui::BeginChild("ConsoleOutput",
                      ImVec2(0, 0),
                      ImGuiChildFlags_None,
                      ImGuiWindowFlags_HorizontalScrollbar);

    int i = 0;
    for (const auto& logMessage : m_logMessages) {
        bool shouldDisplay = false;
        if (logMessage.level == "INFO" && showInfo) {
            shouldDisplay = true;
        } else if (logMessage.level == "WARN" && showWarn) {
            shouldDisplay = true;
        } else if (logMessage.level == "ERROR" && showError) {
            shouldDisplay = true;
        }
        if (consoleSearchBuf[0] &&
            !_ContainsInsensitive(logMessage.message, consoleSearchBuf)) {
            shouldDisplay = false;
        }

        if (shouldDisplay) {
            ImGui::PushID(i++);
            ImVec4 color;
            if (logMessage.level == "INFO") {
                color = ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
            } else if (logMessage.level == "WARN") {
                color = ImVec4(1.0f, 1.0f, 0.0f, 1.0f);
            } else if (logMessage.level == "ERROR") {
                color = ImVec4(1.0f, 0.0f, 0.0f, 1.0f);
            } else {
                color = ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
            }

            ImGui::PushStyleColor(ImGuiCol_Text, color);
            const std::string logLine = "[" + logMessage.timestamp + "] [" +
                                        logMessage.level + "] " +
                                        logMessage.message;
            ImGui::Selectable(logLine.c_str());
            ImGui::PopStyleColor();

            if (ImGui::BeginPopupContextItem("LogContextMenu")) {
                if (ImGui::MenuItem("Copy Message")) {
                    ImGui::SetClipboardText(logMessage.message.c_str());
                }
                if (ImGui::MenuItem("Copy Full")) {
                    ImGui::SetClipboardText(logLine.c_str());
                }
                ImGui::EndPopup();
            }

            ImGui::PopID();
        }
    }

    if (autoScroll && ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) {
        ImGui::SetScrollHereY(1.0f);
    }

    ImGui::EndChild();
    ImGui::End();
}

void UI::_LogMsgCb(const std::string& message,
                   Syngine::LogLevel  level,
                   const std::string& timestamp) {
    m_logMessages.push_back(

        { message, SYN_LOGLEVEL_TO_STRING(level), timestamp });
}

} // namespace SynEditor
