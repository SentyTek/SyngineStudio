// ╒═════════════════════════════ UI.cpp ═╕
// │ Syngine Studio                       │
// │ Created 2026-08-24                   │
// ├──────────────────────────────────────┤
// │ Copyright (c) SentyTek 2025-2026     │
// │ Licensed under the MIT License       │
// ╰──────────────────────────────────────╯

#include "UI.hpp"
#include "AssetWindow.hpp"
#include "Background.h"
#include "IconManager.hpp"
#include "Process.hpp"
#include "SceneControls.h"
#include "History.h"
#include "MaterialInstanceAsset.hpp"
#include "ProjectSelector.hpp"

#include <Syngine/Syngine.h>

#include <SDL3/SDL.h>

#include "Syngine/GameObjects/Components/MeshComponent.h"
#include "Syngine/Utils/Serializer.h"
#include "bgfx/bgfx.h"
#include "imgui/backends/imgui_impl_bgfx.hpp"
#include "imgui/imgui_internal.h"
#include "imgui/imgui.h"

#include <cstring>
#include <memory>
#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <optional>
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
ProjectSelector*           UI::m_projects = nullptr;

namespace {
namespace fs = std::filesystem;

Syngine::GameObject* FindObjectByPersistentID(const Syngine::UUID& id) {
    for (const auto& [runtimeID, object] :
         Syngine::GameObjectRegistry::GetAllGameObjects()) {
        if (object.GetPersistentID() == id)
            return const_cast<Syngine::GameObject*>(&object);
    }
    return nullptr;
}

bool WriteEditorFile(const fs::path& path,
                     scl::stream&    data,
                     bool            replace,
                     std::string&    error) {
    const fs::path outputPath =
        replace ? fs::path(path.string() + "." +
                           Syngine::GenerateUUID().ToString() + ".tmp")
                : path;
    SDL_IOStream* file = SDL_IOFromFile(outputPath.string().c_str(), "wbx");
    if (!file) {
        error = "Cannot create " + outputPath.string() + ": " + SDL_GetError();
        return false;
    }
    const size_t size    = static_cast<size_t>(data.tell());
    const bool   written = SDL_WriteIO(file, data.data(), size) == size;
    if (!written)
        error = "Cannot write " + outputPath.string() + ": " + SDL_GetError();
    const bool closed = SDL_CloseIO(file);
    if (!closed && written)
        error = "Cannot close " + outputPath.string() + ": " + SDL_GetError();
    if (!written || !closed) {
        if (!SDL_RemovePath(outputPath.string().c_str()))
            Syngine::Logger::Error("Cannot remove incomplete file: " +
                                   outputPath.string());
        return false;
    }
    if (replace &&
        !SDL_RenamePath(outputPath.string().c_str(), path.string().c_str())) {
        error = "Cannot replace " + path.string() + ": " + SDL_GetError();
        if (!SDL_RemovePath(outputPath.string().c_str()))
            Syngine::Logger::Error("Cannot remove temporary file: " +
                                   outputPath.string());
        return false;
    }
    return true;
}

bool LoadEditorMaterial(const fs::path&        instancePath,
                        MaterialInstanceAsset& instance,
                        scl::xml::XmlDocument& master,
                        std::string&           error) {
    if (instancePath.empty() || instancePath.extension() != ".matinst") {
        error = "Invalid editor material instance path.";
        return false;
    }
    scl::xml::XmlDocument doc;
    if (!doc.load_file(instancePath.string().c_str()) || !instance.Read(doc)) {
        error = "Cannot read material instance: " + instancePath.string();
        return false;
    }
    const fs::path masterFile(instance.master);
    if (masterFile.empty() || masterFile.has_root_path() ||
        masterFile.extension() != ".mat" ||
        !master.load_file((instancePath.parent_path() / masterFile)
                              .lexically_normal()
                              .string()
                              .c_str()) ||
        master.tag() != "Material" || !master.find_attr("Version") ||
        master.find_attr("Version")->data() != "1.0") {
        error = "Cannot read master material: " + instance.master;
        return false;
    }
    return true;
}

bool MasterParameter(scl::xml::XmlDocument& doc,
                     const std::string&     name,
                     MaterialValue&         value) {
    const auto sections = doc.find_children("Parameters");
    if (sections.size() != 1) return false;
    for (const auto* param : sections.front()->find_children("Parameter")) {
        const auto* paramName  = param->find_attribute("name");
        const auto* paramValue = param->find_attribute("value");
        if (paramName && paramName->data() == name.c_str())
            return paramValue && paramValue->data() &&
                   DecodeMaterialValue(paramValue->data().cstr(), value);
    }
    return false;
}

bool PrepareEditorMaterial(
    Syngine::MaterialInstance&                          current,
    const MaterialInstanceAsset&                        asset,
    scl::xml::XmlDocument&                              master,
    std::vector<std::pair<std::string, MaterialValue>>& values,
    std::string&                                        error) {
    const auto* shader     = current.GetShader();
    const auto* shaderName = master.find_attr("shader");
    if (!shader || !shader->isValid || !shaderName ||
        shaderName->data() != shader->GetNameForEditor().c_str()) {
        error =
            "The material's shader does not match the mesh: " + asset.master;
        return false;
    }
    for (const auto& desc : shader->GetMaterialParameters()) {
        MaterialValue base{}, currentValue{};
        if (!MasterParameter(master, desc.name, base)) {
            error = "Invalid master material parameter: " + desc.name;
            return false;
        }
        if (!current.GetParameterForEditor(desc.name, currentValue)) {
            error = "Cannot read material parameter: " + desc.name;
            return false;
        }
        const auto* overrideValue = asset.Find(desc.name);
        values.emplace_back(desc.name, overrideValue ? *overrideValue : base);
    }
    for (const auto& value : asset.overrides) {
        if (std::none_of(values.begin(), values.end(), [&](const auto& item) {
                return item.first == value.name;
            })) {
            error = "Unknown material override: " + value.name;
            return false;
        }
    }
    return true;
}

struct MaterialDocumentCache {
    std::string                          path;
    std::filesystem::file_time_type      time;
    std::optional<scl::xml::XmlDocument> document;

    scl::xml::XmlDocument* Load(const std::string& filename) {
        std::error_code ec;
        const auto modified = std::filesystem::last_write_time(filename, ec);
        if (ec) {
            document.reset();
            return nullptr;
        }
        if (!document || path != filename || time != modified) {
            path = filename;
            time = modified;
            document.emplace();
            if (!document->load_file(filename.c_str())) {
                document.reset();
                return nullptr;
            }
        }
        return &*document;
    }
};

bool DrawMaterialParameter(const Syngine::MaterialParameterDesc& desc,
                           MaterialValue&                        value) {
    const size_t width = desc.type == Syngine::UniformType::VEC4   ? 4
                         : desc.type == Syngine::UniformType::MAT3 ? 9
                         : desc.type == Syngine::UniformType::MAT4 ? 16
                                                                   : 0;
    if (!width || !desc.count ||
        width * desc.count > value.size() / sizeof(float)) {
        ImGui::Text("%s: unsupported value", desc.name.c_str());
        return false;
    }

    std::array<float, 16> values{};
    const size_t          size = width * desc.count * sizeof(float);
    std::memcpy(values.data(), value.data(), size);
    ImGui::TextUnformatted(desc.name.c_str());
    const int columns = desc.type == Syngine::UniformType::MAT3 ? 3 : 4;
    const int rows    = static_cast<int>(width * desc.count) / columns;
    bool      changed = false;
    for (int row = 0; row < rows; ++row) {
        ImGui::PushID(row);
        if (columns == 3) {
            changed |= ImGui::DragFloat3("##value",
                                         values.data() + row * columns,
                                         0.01f,
                                         0.0f,
                                         0.0f,
                                         "%.3f");
        } else {
            changed |= ImGui::DragFloat4("##value",
                                         values.data() + row * columns,
                                         0.01f,
                                         0.0f,
                                         0.0f,
                                         "%.3f");
        }
        ImGui::PopID();
    }
    if (changed) std::memcpy(value.data(), values.data(), size);
    return changed;
}

bool DrawMaterialEditor(const AssetInfo& asset) {
    const bool isInstance = asset.type == AssetType::MATERIAL_INSTANCE;
    if (asset.type != AssetType::MATERIAL && !isInstance) return false;

    static MaterialDocumentCache assetCache;
    static MaterialDocumentCache masterCache;
    auto* doc = assetCache.Load(asset.path.absoluteDiskPath);
    if (!doc || doc->tag() != (isInstance ? "MaterialInstance" : "Material")) {
        ImGui::TextUnformatted("Could not read material asset.");
        return true;
    }
    const auto* version = doc->find_attr("Version");
    if (!version || version->data() != "1.0") {
        ImGui::TextUnformatted("Unsupported material version.");
        return true;
    }

    scl::xml::XmlDocument* master = doc;
    MaterialInstanceAsset  instance;
    if (isInstance) {
        if (!instance.Read(*doc)) {
            ImGui::TextUnformatted("Invalid material instance.");
            return true;
        }
        const std::filesystem::path relative(instance.master);
        if (relative.empty() || relative.is_absolute() ||
            relative.extension() != ".mat") {
            ImGui::TextUnformatted("Invalid master material reference.");
            return true;
        }
        const auto masterPath =
            (std::filesystem::path(asset.path.absoluteDiskPath).parent_path() /
             relative)
                .lexically_normal();
        ImGui::Text("Master material: %s", instance.master.c_str());
        master = masterCache.Load(masterPath.string());
        if (!master || master->tag() != "Material" ||
            !master->find_attr("Version") ||
            master->find_attr("Version")->data() != "1.0") {
            ImGui::TextUnformatted("Could not load master material.");
            return true;
        }
    } else if (ImGui::Button("Create Material Instance")) {
        AssetWindow::RequestMaterialInstance(asset);
    }

    ImGui::SeparatorText("Textures");
    const auto textureSections = master->find_children("Textures");
    bool       hasTextures     = false;
    for (const auto* section : textureSections) {
        for (const auto* texture : section->find_children("Texture")) {
            hasTextures       = true;
            const auto* name  = texture->find_attribute("name");
            const auto* stage = texture->find_attribute("stage");
            const auto* flags = texture->find_attribute("samplerFlags");
            ImGui::TextUnformatted(name && name->data()
                                       ? name->data().cstr()
                                       : "Missing texture slot name");
            ImGui::Text(
                "Stage: %s  Sampler flags: %s",
                stage && stage->data() ? stage->data().cstr() : "missing",
                flags && flags->data() ? flags->data().cstr() : "missing");
        }
    }
    if (hasTextures)
        ImGui::TextWrapped("Texture images are not stored in material files.");
    else
        ImGui::TextUnformatted("No texture slots in this material.");

    ImGui::SeparatorText("Material Parameters");
    const auto* shaderName = master->find_attr("shader");
    if (!shaderName) {
        ImGui::TextUnformatted("Material has no shader.");
        return true;
    }
    ImGui::Text("Shader: %s", shaderName->data().cstr());
    const auto* shader =
        Syngine::ShaderManager::GetIfReady(shaderName->data().cstr());
    const std::vector<Syngine::MaterialParameterDesc>* descriptions = nullptr;
    if (shader) {
        descriptions = &(*shader)->GetMaterialParameters();
    } else {
        static Syngine::ShaderMaterialMetadata metadata;
        std::string                            message;
        if (!AssetWindow::LoadShaderMetadata(
                shaderName->data().cstr(), metadata, message)) {
            ImGui::TextUnformatted(message.c_str());
            return true;
        }
        descriptions = &metadata.parameters;
    }

    const auto sections = master->find_children("Parameters");
    if (sections.empty()) {
        ImGui::TextUnformatted("Material has no parameters.");
        return true;
    }

    bool changed = false;
    ImGui::PushID(asset.path.absoluteDiskPath.c_str());
    ImGui::BeginDisabled(asset.source != AssetSource::GAME);
    const auto parameters = sections.front()->find_children("Parameter");
    for (const auto& desc : *descriptions) {
        auto it =
            std::find_if(parameters.begin(), parameters.end(), [&](auto* p) {
                const auto* name = p->find_attr("name");
                return name && name->data() == desc.name.c_str();
            });
        if (it == parameters.end() || !(*it)->find_attr("value")) {
            ImGui::Text("%s: missing value", desc.name.c_str());
            continue;
        }
        auto*       masterValue = (*it)->find_attr("value");
        const auto* overrideValue =
            isInstance ? instance.Find(desc.name) : nullptr;
        if (!masterValue->data()) {
            ImGui::Text("%s: missing value", desc.name.c_str());
            continue;
        }
        MaterialValue masterBytes{};
        const bool    valid =
            DecodeMaterialValue(masterValue->data().cstr(), masterBytes);
        MaterialValue bytes = overrideValue ? *overrideValue : masterBytes;
        if (!valid) {
            ImGui::Text("%s: invalid value", desc.name.c_str());
            continue;
        }

        ImGui::PushID(desc.name.c_str());
        bool parameterChanged = DrawMaterialParameter(desc, bytes);
        if (overrideValue) {
            ImGui::SameLine();
            if (ImGui::SmallButton("Reset")) {
                instance.Reset(desc.name);
                changed          = true;
                parameterChanged = false;
            }
            ImGui::SetItemTooltip("Use the master material value.");
        }
        ImGui::PopID();
        if (parameterChanged) {
            if (isInstance)
                instance.Set(desc.name, bytes, masterBytes);
            else
                masterValue->set_data(EncodeMaterialValue(bytes));
            changed = true;
        }
    }
    ImGui::EndDisabled();
    ImGui::PopID();
    if (asset.source != AssetSource::GAME)
        ImGui::TextUnformatted("Engine materials are read-only.");

    if (changed) {
        scl::stream output;
        const bool  serialized = isInstance
                                     ? instance.Write(output)
                                     : doc->print(output).code == scl::xml::OK;
        if (!serialized) {
            Syngine::Logger::Error("Could not serialize material: " +
                                   asset.path.absoluteDiskPath);
            assetCache.document.reset();
            return true;
        }
        scl::stream file;
        if (!file.open(scl::path(asset.path.absoluteDiskPath),
                       scl::OpenMode::RWTRUNC) ||
            !file.write(output.data(), static_cast<size_t>(output.tell()))) {
            Syngine::Logger::Error("Could not save material: " +
                                   asset.path.absoluteDiskPath);
        } else {
            file.flush();
            file.close();
        }
        assetCache.document.reset();
    }
    return true;
}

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
    if (value.length() >= 128) {
        return false;
    }
    std::vector<char> buffer(128, '\0');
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

bool UI::_CreateEditorMaterial(Syngine::GameObject&       object,
                               uint8_t                    submesh,
                               Syngine::MaterialInstance& instance,
                               std::string&               error) {
    auto*       mesh     = object.GetComponent<Syngine::MeshComponent>();
    const auto* material = instance.GetMaterial();
    const auto* shader   = instance.GetShader();
    if (!mesh || !mesh->modelData.valid || !material || !shader ||
        !shader->isValid) {
        error = "The mesh or material is not ready.";
        return false;
    }

    scl::stream masterOutput;
    if (!Syngine::MaterialManager::SerializeMaterialForEditor(*material,
                                                              masterOutput)) {
        error = "Cannot serialize the master material; check the log.";
        return false;
    }
    const fs::path  directory = fs::path(g_projectDirectory.cstr()) / "editor";
    std::error_code ec;
    fs::create_directories(directory, ec);
    if (ec) {
        error = "Cannot create editor directory: " + ec.message();
        return false;
    }
    std::string name = material->name;
    for (char& ch : name) {
        if (static_cast<unsigned char>(ch) < 32 ||
            std::strchr("<>:\"/\\|?*", ch))
            ch = '_';
    }
    if (name.empty() || name == "." || name == "..") name = "Material";
    if (name.size() > 80) name.resize(80);
    while (!name.empty() && (name.back() == '.' || name.back() == ' '))
        name.pop_back();
    if (name.empty()) name = "Material";

    fs::path masterPath;
    bool     masterExists = false;
    for (unsigned int i = 1;; ++i) {
        masterPath =
            directory /
            (name + (i == 1 ? "" : " (" + std::to_string(i) + ")") + ".mat");
        masterExists = fs::exists(masterPath, ec);
        if (ec) {
            error = "Cannot check master material: " + ec.message();
            return false;
        }
        if (!masterExists) break;

        scl::xml::XmlDocument candidate;
        if (!candidate.load_file(masterPath.string().c_str()) ||
            candidate.tag() != "Material" || !candidate.find_attr("Version") ||
            candidate.find_attr("Version")->data() != "1.0" ||
            !candidate.find_attr("name") ||
            !candidate.find_attr("name")->data() ||
            !candidate.find_attr("shader") ||
            !candidate.find_attr("shader")->data()) {
            error = "Cannot read master material: " + masterPath.string();
            return false;
        }
        if (candidate.find_attr("name")->data() == material->name.c_str() &&
            candidate.find_attr("shader")->data() ==
                shader->GetNameForEditor().c_str())
            break;
    }

    scl::xml::XmlDocument master;
    const std::string masterXml(static_cast<const char*>(masterOutput.data()),
                                static_cast<size_t>(masterOutput.tell()));
    if (!(masterExists ? master.load_file(masterPath.string().c_str())
                       : master.load_string(masterXml))) {
        error = "Cannot read master material: " + masterPath.string();
        return false;
    }
    MaterialInstanceAsset asset;
    for (const auto& desc : shader->GetMaterialParameters()) {
        MaterialValue base{}, value{};
        if (!MasterParameter(master, desc.name, base) ||
            !instance.GetParameterForEditor(desc.name, value)) {
            error = "Cannot read material parameter: " + desc.name;
            return false;
        }
        asset.Set(desc.name, value, base);
    }
    fs::path instancePath;
    for (unsigned int i = 1;; ++i) {
        instancePath = directory /
                       (name + " (Instance " + std::to_string(i) + ").matinst");
        const bool exists = fs::exists(instancePath, ec);
        if (ec) {
            error = "Cannot check material instance: " + ec.message();
            return false;
        }
        if (!exists) break;
    }
    asset.master = masterPath.filename().string();
    scl::stream instanceOutput;
    if (!asset.Write(instanceOutput)) {
        error = "Cannot serialize material instance.";
        return false;
    }
    if (!masterExists &&
        !WriteEditorFile(masterPath, masterOutput, false, error))
        return false;
    if (!WriteEditorFile(instancePath, instanceOutput, false, error)) {
        if (!masterExists && !SDL_RemovePath(masterPath.string().c_str()))
            Syngine::Logger::Error(
                "Cannot remove incomplete master material: " +
                masterPath.string());
        return false;
    }

    if (!mesh->CreateEditorMaterialInstance(submesh)) {
        error = "Cannot create the submesh material instance.";
        const bool instanceRemoved =
            SDL_RemovePath(instancePath.string().c_str());
        const bool masterRemoved =
            masterExists || SDL_RemovePath(masterPath.string().c_str());
        if (!instanceRemoved || !masterRemoved)
            Syngine::Logger::Error("Cannot remove incomplete material assets.");
        return false;
    }
    m_editorMaterials.push_back({ object.GetPersistentID(),
                                  submesh,
                                  instancePath.filename().string() });
    m_editorMaterials.back().objectResolved = true;
    m_editorMaterials.back().runtimeObject  = object.GetID();
    History::MarkSceneChanged();
    return true;
}

void UI::_UpdateEditorMaterials() {
    const fs::path project(g_projectDirectory.cstr());
    for (auto& link : m_editorMaterials) {
        auto* object = const_cast<Syngine::GameObject*>(
            Syngine::GameObjectRegistry::GetGameObjectByID(link.runtimeObject));
        if (!object || object->GetPersistentID() != link.object) {
            object = FindObjectByPersistentID(link.object);
            if (object) link.runtimeObject = object->GetID();
        }
        if (!object) {
            if (!link.objectResolved && !link.errorReported) {
                Syngine::Logger::Error(
                    "Material link references an unknown object: " +
                    link.object.ToString());
                link.errorReported = true;
            }
            continue;
        }
        if (!link.objectResolved) {
            link.objectResolved = true;
            link.errorReported  = false;
        }
        if (Syngine::GameObjectRegistry::IsRemovalPending(object->GetID()))
            continue;
        auto* mesh = object->GetComponent<Syngine::MeshComponent>();
        if (!mesh || !mesh->modelData.valid ||
            Syngine::GameObjectRegistry::IsComponentRemovalPending(
                object, Syngine::SYN_COMPONENT_MESH))
            continue;
        auto* current = mesh->GetMaterialInstance(link.submesh);
        if (!current) {
            if (!link.errorReported)
                Syngine::Logger::Error(
                    "Material link has an invalid submesh: " +
                    link.instanceFile);
            link.errorReported = true;
            link.applied       = false;
            continue;
        }
        if (!current->GetShader() || !current->GetShader()->isValid) continue;
        const auto report = [&](const std::string& message) {
            if (!link.errorReported) Syngine::Logger::Error(message);
            link.errorReported = true;
            link.applied       = false;
        };
        std::error_code ec;
        const auto      instancePath =
            EditorMaterialInstancePath(project, link.instanceFile);
        const auto instanceTime = fs::last_write_time(instancePath, ec);
        if (ec) {
            report("Cannot read material instance " + link.instanceFile + ": " +
                   ec.message());
            continue;
        }
        if (link.applied && mesh->HasEditorMaterialInstance(link.submesh) &&
            link.instanceTime == instanceTime && !link.masterFile.empty()) {
            const auto time = fs::last_write_time(
                instancePath.parent_path() / link.masterFile, ec);
            if (!ec && time == link.masterTime) continue;
        }
        MaterialInstanceAsset asset;
        scl::xml::XmlDocument master;
        std::string           error;
        if (!LoadEditorMaterial(instancePath, asset, master, error)) {
            report(error);
            continue;
        }
        const auto masterTime =
            fs::last_write_time(instancePath.parent_path() / asset.master, ec);
        if (ec) {
            report("Cannot read master material " + asset.master + ": " +
                   ec.message());
            continue;
        }
        if (link.applied && mesh->HasEditorMaterialInstance(link.submesh) &&
            link.instanceTime == instanceTime && link.masterTime == masterTime)
            continue;
        std::vector<std::pair<std::string, MaterialValue>> values;
        if (!PrepareEditorMaterial(*current, asset, master, values, error)) {
            report(error);
            continue;
        }
        auto* target = mesh->CreateEditorMaterialInstance(link.submesh);
        if (!target) {
            report("Cannot apply material instance: " + link.instanceFile);
            continue;
        }
        for (const auto& [name, value] : values)
            target->Set(name, value.data(), value.size());
        link.instanceTime  = instanceTime;
        link.masterTime    = masterTime;
        link.masterFile    = asset.master;
        link.applied       = true;
        link.errorReported = false;
    }
}

bool UI::_DrawProjectAssetPicker(
    const char*                                    title,
    std::initializer_list<const char*>             extensions,
    const std::function<bool(const std::string&)>& select,
    bool                                           caseInsensitive) {
    if (ImGui::Button(title)) {
        m_assetPickerSearch[0] = '\0';
        CollectProjectAssets(fs::path(g_projectDirectory.cstr()),
                             extensions,
                             m_assetPickerFiles,
                             m_assetPickerError,
                             caseInsensitive);
        ImGui::OpenPopup(title);
    }

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float          height = std::min(600.0f, viewport->WorkSize.y * 0.9f);
    ImGui::SetNextWindowSize(
        ImVec2(std::min({ 420.0f, viewport->WorkSize.x * 0.9f, height * 0.7f }),
               height),
        ImGuiCond_Appearing);
    ImGui::SetNextWindowPos(
        viewport->GetWorkCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    bool accepted   = false;
    bool pickerOpen = true;
    if (ImGui::BeginPopupModal(title, &pickerOpen)) {
        const ImVec2 pos  = ImGui::GetWindowPos();
        const ImVec2 size = ImGui::GetWindowSize();
        if ((ImGui::IsMouseClicked(ImGuiMouseButton_Left) ||
             ImGui::IsMouseClicked(ImGuiMouseButton_Right) ||
             ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) &&
            !ImGui::IsMouseHoveringRect(
                pos, ImVec2(pos.x + size.x, pos.y + size.y), false)) {
            ImGui::CloseCurrentPopup();
        } else {
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::InputTextWithHint("##asset-search",
                                     "Search assets",
                                     m_assetPickerSearch,
                                     sizeof(m_assetPickerSearch));
            if (!m_assetPickerError.empty())
                ImGui::TextWrapped("%s", m_assetPickerError.c_str());
            ImGui::BeginChild("AssetList");
            bool found = false;
            for (const auto& file : m_assetPickerFiles) {
                if (!_ContainsInsensitive(file, m_assetPickerSearch)) continue;
                found = true;
                ImGui::PushID(&file);
                const ImVec2 textPos = ImGui::GetCursorScreenPos();
                const bool   clicked = ImGui::Selectable(
                    "##asset", false, 0, ImVec2(0, ImGui::GetTextLineHeight()));
                ImGui::GetWindowDrawList()->AddText(
                    textPos, ImGui::GetColorU32(ImGuiCol_Text), file.c_str());
                if (clicked && select(file)) {
                    accepted = true;
                    ImGui::CloseCurrentPopup();
                }
                ImGui::PopID();
            }
            if (!found) ImGui::TextUnformatted("No matching assets found.");
            ImGui::EndChild();
        }
        ImGui::EndPopup();
    }
    return accepted;
}

void UI::_DrawMeshMaterialEditor(Syngine::GameObject&       object,
                                 uint8_t                    submesh,
                                 Syngine::MaterialInstance& instance) {
    const auto* material = instance.GetMaterial();
    const auto* shader   = instance.GetShader();
    if (!material || !shader || !shader->isValid) {
        ImGui::TextUnformatted("Material shader is not ready.");
        return;
    }

    ImGui::Indent();
    auto link =
        std::find_if(m_editorMaterials.begin(),
                     m_editorMaterials.end(),
                     [&](const auto& item) {
                         return item.object == object.GetPersistentID() &&
                                item.submesh == submesh;
                     });
    const auto* mesh  = object.GetComponent<Syngine::MeshComponent>();
    const bool  ready = link != m_editorMaterials.end() && link->applied &&
                        mesh && mesh->modelData.valid &&
                        mesh->HasEditorMaterialInstance(submesh);
    if (link == m_editorMaterials.end()) {
        if (ImGui::Button("Create instance to edit")) {
            std::string error;
            if (!_CreateEditorMaterial(object, submesh, instance, error)) {
                Syngine::Logger::Error(error);
                SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR,
                                         "Material",
                                         error.c_str(),
                                         Syngine::Window::_GetSDLWindow());
            } else {
                ImGui::Unindent();
                return;
            }
        }
        ImGui::SameLine();
    } else {
        ImGui::Text("Instance: %s", link->instanceFile.c_str());
        if (!ready) ImGui::TextUnformatted("Material instance is unavailable.");
    }
    if (_DrawProjectAssetPicker(
            "Select Material",
            { ".matinst" },
            [&](const std::string& selectedMaterial) {
                MaterialInstanceAsset                              asset;
                scl::xml::XmlDocument                              master;
                std::vector<std::pair<std::string, MaterialValue>> values;
                std::string                                        error;
                const auto instancePath = EditorMaterialInstancePath(
                    fs::path(g_projectDirectory.cstr()), selectedMaterial);
                if (!LoadEditorMaterial(instancePath, asset, master, error) ||
                    !PrepareEditorMaterial(
                        instance, asset, master, values, error)) {
                    Syngine::Logger::Error(error);
                    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR,
                                             "Select Material",
                                             error.c_str(),
                                             Syngine::Window::_GetSDLWindow());
                    return false;
                } else {
                    if (link == m_editorMaterials.end() ||
                        EditorMaterialInstancePath(
                            fs::path(g_projectDirectory.cstr()),
                            link->instanceFile)
                                .lexically_normal() !=
                            instancePath.lexically_normal() ||
                        !link->applied) {
                        EditorMaterialLink replacement{
                            object.GetPersistentID(), submesh, selectedMaterial
                        };
                        replacement.objectResolved = true;
                        replacement.runtimeObject  = object.GetID();
                        if (link == m_editorMaterials.end())
                            m_editorMaterials.push_back(std::move(replacement));
                        else
                            *link = std::move(replacement);
                        History::MarkSceneChanged();
                    }
                    return true;
                }
            },
            false)) {
        ImGui::Unindent();
        return;
    }
    ImGui::SeparatorText("Textures");
    const auto& textures = shader->GetTextureParametersForEditor();
    if (textures.empty()) ImGui::TextUnformatted("No texture slots.");
    for (const auto& desc : textures) {
        Syngine::TextureParameter texture{};
        if (!instance.GetTextureForEditor(desc.name, texture)) {
            ImGui::Text("%s: unavailable", desc.name.c_str());
            continue;
        }
        ImGui::Text("%s (stage %u, sampler flags %u)",
                    desc.name.c_str(),
                    static_cast<unsigned int>(texture.stage),
                    texture.samplerFlags);
        if (bgfx::isValid(texture.handle))
            ImGui::Image(Syngine::UI::Debug::SImGui::ToImGui(texture.handle),
                         ImVec2(64, 64));
        else
            ImGui::TextUnformatted("No texture assigned.");
    }

    ImGui::SeparatorText("Material Parameters");
    const auto& parameters = shader->GetMaterialParameters();
    if (parameters.empty()) ImGui::TextUnformatted("No material parameters.");
    ImGui::BeginDisabled(!ready);
    for (const auto& desc : parameters) {
        MaterialValue value{};
        if (!instance.GetParameterForEditor(desc.name, value)) {
            ImGui::Text("%s: unavailable", desc.name.c_str());
            continue;
        }
        ImGui::PushID(desc.name.c_str());
        if (DrawMaterialParameter(desc, value)) {
            const auto instancePath = EditorMaterialInstancePath(
                fs::path(g_projectDirectory.cstr()), link->instanceFile);
            MaterialInstanceAsset asset;
            scl::xml::XmlDocument master;
            MaterialValue         base{};
            std::string           error;
            if (!LoadEditorMaterial(instancePath, asset, master, error) ||
                !MasterParameter(master, desc.name, base)) {
                if (error.empty())
                    error = "Cannot read master parameter: " + desc.name;
                Syngine::Logger::Error(error);
            } else {
                asset.Set(desc.name, value, base);
                scl::stream output;
                if (!asset.Write(output) ||
                    !WriteEditorFile(instancePath, output, true, error)) {
                    Syngine::Logger::Error(
                        error.empty() ? "Cannot serialize material instance."
                                      : error);
                } else {
                    instance.Set(desc.name, value.data(), value.size());
                    std::error_code ec;
                    link->instanceTime = fs::last_write_time(instancePath, ec);
                    if (ec) {
                        Syngine::Logger::Error(
                            "Cannot check saved material instance: " +
                            ec.message());
                        link->applied = false;
                    }
                }
            }
        }
        ImGui::PopID();
    }
    ImGui::EndDisabled();
    ImGui::Unindent();
}

struct UI::SceneDialogState {
    std::mutex  mutex;
    std::string path;
    std::string error;
    bool        save      = false;
    bool        completed = false;
    bool        pending   = false;
};

void UI::_ShowEditorDialog() {
    {
        std::lock_guard lock(m_editorDialog->mutex);
        if (m_editorDialog->pending) return;
        m_editorDialog->pending = true;
    }
    auto* holder = new std::shared_ptr<SceneDialogState>(m_editorDialog);
    SDL_ShowOpenFileDialog(
        [](void* userdata, const char* const* files, int) {
            std::unique_ptr<std::shared_ptr<SceneDialogState>> holder(
                static_cast<std::shared_ptr<SceneDialogState>*>(userdata));
            auto            state = *holder;
            std::lock_guard lock(state->mutex);
            if (!files) {
                state->error = SDL_GetError();
                if (state->error.empty())
                    state->error = "The file dialog failed.";
            } else if (files[0]) {
                state->path = files[0];
            }
            state->completed = true;
        },
        holder,
        Syngine::Window::_GetSDLWindow(),
        nullptr,
        0,
        nullptr,
        false);
}

void UI::_ProcessEditorDialog() {
    std::string path, error;
    {
        std::lock_guard lock(m_editorDialog->mutex);
        if (!m_editorDialog->completed) return;
        m_editorDialog->completed = false;
        m_editorDialog->pending   = false;
        path                      = std::move(m_editorDialog->path);
        error                     = std::move(m_editorDialog->error);
        m_editorDialog->path.clear();
        m_editorDialog->error.clear();
    }
    if (!error.empty()) {
        Syngine::Logger::Error("Text editor dialog failed: " + error);
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR,
                                 "Text editor",
                                 error.c_str(),
                                 Syngine::Window::_GetSDLWindow());
    } else if (!path.empty() && !m_projects->SetTextEditor(path)) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR,
                                 "Preferences",
                                 "Could not save the text editor preference.",
                                 Syngine::Window::_GetSDLWindow());
    }
}

void UI::_OpenTextFile(const std::string& path) {
    const auto& editor = m_projects->GetTextEditor();
    if (editor.empty()) {
        SDL_ShowSimpleMessageBox(
            SDL_MESSAGEBOX_ERROR,
            "Open asset",
            "Choose a text editor in Edit > Preferences first.",
            Syngine::Window::_GetSDLWindow());
        m_showPreferences = true;
        return;
    }
    std::string cmd = "\"" + editor + "\" \"" + path + "\"";

    Process p;
    p.Start(cmd);
}

void UI::_OpenAsset(const AssetInfo& asset) {
    if (asset.type == AssetType::SCRIPT) {
        _OpenTextFile(asset.path.absoluteDiskPath);
    } else if (asset.type == AssetType::SCENE) {
        m_pendingScene       = asset.path.absoluteDiskPath;
        m_pendingSceneCreate = false;
        m_confirmSceneChange = true;
    } else {
        Process p;
#if _WIN32
        p.Start("cmd.exe /C \"" + asset.path.absoluteDiskPath + "\"");
#else
        p.Start(asset.path.absoluteDiskPath);
#endif
    }
}

void UI::_DrawPreferences() {
    if (!m_showPreferences) return;
    if (ImGui::Begin("Preferences", &m_showPreferences)) {
        ImGui::TextUnformatted("Text editor");
        const auto& editor = m_projects->GetTextEditor();
        ImGui::TextWrapped("%s",
                           editor.empty() ? "Not selected" : editor.c_str());
        if (ImGui::Button("Choose...")) _ShowEditorDialog();
    }
    if (ImGui::Checkbox("Build in Release Mode", &m_buildInReleaseMode)) {
        // save to config
        m_projects->SetBuildInReleaseMode(m_buildInReleaseMode);
    }
    ImGui::End();
}

void UI::_NewScene() {
    CancelGizmoEdit();
    m_selectedObject = nullptr;
    m_gizmoObject    = nullptr;
    m_editorMaterials.clear();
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

bool UI::_ReadEditorMaterialLinks(const std::string&               path,
                                  std::vector<EditorMaterialLink>& links) {
    scl::xml::XmlDocument doc;
    return doc.load_file(path.c_str()) && ReadEditorMaterialLinks(doc, links);
}

bool UI::_OpenScene(const std::string& path) {
    if (std::filesystem::path(path).extension() != ".scene") {
        Syngine::Logger::Error("Not a .scene file: " + path);
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR,
                                 "Open scene",
                                 "Select a .scene file.",
                                 Syngine::Window::_GetSDLWindow());
        return false;
    }
    auto data = Syngine::Serializer::Scene::LoadFromFile(path);
    if (!data.isValid) {
        SDL_ShowSimpleMessageBox(
            SDL_MESSAGEBOX_ERROR,
            "Open scene",
            "Could not load the scene. The current scene was not changed.",
            Syngine::Window::_GetSDLWindow());
        return false;
    }
    std::vector<EditorMaterialLink> links;
    if (!_ReadEditorMaterialLinks(path, links)) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR,
                                 "Open scene",
                                 "Invalid editor material links. The current "
                                 "scene was not changed.",
                                 Syngine::Window::_GetSDLWindow());
        return false;
    }
    _NewScene();
    m_scene     = std::make_unique<Syngine::SceneInstance>(data, "", path);
    m_scenePath = path;
    m_editorMaterials = std::move(links);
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
    if (!Syngine::Serializer::Scene::SaveToFileForEditor(
            path, *m_scene, [&](scl::xml::XmlDocument& doc) {
                std::vector<EditorMaterialLink> links;
                for (const auto& link : m_editorMaterials) {
                    auto* object = FindObjectByPersistentID(link.object);
                    if (!object) {
                        if (!link.objectResolved) links.push_back(link);
                        continue;
                    }
                    if (Syngine::GameObjectRegistry::IsRemovalPending(
                            object->GetID()) ||
                        !object->GetComponent<Syngine::MeshComponent>() ||
                        Syngine::GameObjectRegistry::IsComponentRemovalPending(
                            object, Syngine::SYN_COMPONENT_MESH))
                        continue;
                    links.push_back(link);
                }
                WriteEditorMaterialLinks(doc, links);
            })) {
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
    static const SDL_DialogFileFilter filters[] = { { "Scene", "scene" } };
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
            if (std::filesystem::path(path).extension() != ".scene")
                path += ".scene";
            _SaveScene(path);
        } else {
            m_pendingScene       = path;
            m_pendingSceneCreate = false;
            m_confirmSceneChange = true;
        }
    }
}

// type 0 = empty, 2 = with mesh, 3 = with mesh & rigidbody
// shape 0 = cube, 1 = sphere
// need to import object into project first so it can be built into project
Syngine::GameObject& UI::_AddGameObject(int type, int shape) {
    Syngine::GameObject& gameObject =
        Syngine::GameObjectRegistry::CreateGameObject("GameObject");
    gameObject.AddComponent<Syngine::TransformComponent>();
    if (type > 1) {
        scl::stream meshStream;
        std::string meshPath;

        if (shape == 0) {
            meshStream = Syngine::Serializer::_ReadFromBundle(
                "meshes/meshes.spk", "cube.glb");
            meshPath = "/assets/meshes/cube.glb";
        } else if (shape == 1) {
            meshStream = Syngine::Serializer::_ReadFromBundle(
                "meshes/meshes.spk", "sphere.glb");
            meshPath = "/assets/meshes/sphere.glb";
        }

        if (!meshStream.data()) {
            Syngine::Logger::Error("Failed to read mesh from bundle: " +
                                   meshPath);
            return gameObject;
        }

        std::string filePath = m_projects->Selected()->path + meshPath;

        if (!std::filesystem::exists(filePath)) {
            meshStream.seek(scl::StreamPos::start, 0);
            scl::stream file;
            file.open(scl::path(filePath), scl::OpenMode::WRITE, true);
            file.write(meshStream);
            file.close();
            AssetWindow::RebuildTree();
        }
        gameObject.AddComponent<Syngine::MeshComponent>("", filePath, false);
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
    m_selectedObject             = &gameObject;
    AssetWindow::m_selectedAsset = nullptr;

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
        m_selectedObject             = object;
        AssetWindow::m_selectedAsset = nullptr;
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
    InspectorWidgets::drawMeshModelSelector =
        [this](Syngine::MeshComponent& mesh) {
            _DrawProjectAssetPicker(
                "Select Model", { ".glb" }, [&](const std::string& file) {
                    const auto path = fs::absolute(
                        fs::path(g_projectDirectory.cstr()) / file);
                    if (!mesh.LoadMeshFromFile(path.string(),
                                               mesh.GetLoadTextures())) {
                        const std::string error =
                            "Cannot load model. Check the log for details.";
                        Syngine::Logger::Error(error);
                        SDL_ShowSimpleMessageBox(
                            SDL_MESSAGEBOX_ERROR,
                            "Select Model",
                            error.c_str(),
                            Syngine::Window::_GetSDLWindow());
                        return false;
                    }
                    return true;
                });
        };
    InspectorWidgets::drawBillboardTextureSelector =
        [this](Syngine::BillboardComponent& billboard) {
            _DrawProjectAssetPicker(
                "Select Texture",
                { ".png", ".jpg", ".jpeg" },
                [&](const std::string& file) {
                    const auto path = fs::absolute(
                        fs::path(g_projectDirectory.cstr()) / file);
                    if (!billboard.SetTextureFromFile(path.string())) {
                        const std::string error =
                            "Cannot load texture. Check the log for details.";
                        Syngine::Logger::Error(error);
                        SDL_ShowSimpleMessageBox(
                            SDL_MESSAGEBOX_ERROR,
                            "Select Texture",
                            error.c_str(),
                            Syngine::Window::_GetSDLWindow());
                        return false;
                    }
                    return true;
                });
        };
    InspectorWidgets::drawMeshMaterial =
        [this](Syngine::GameObject&       object,
               uint8_t                    submesh,
               Syngine::MaterialInstance& instance) {
            _DrawMeshMaterialEditor(object, submesh, instance);
        };
    InspectorWidgets::meshMaterialName =
        [this](const Syngine::GameObject& object, uint8_t submesh) {
            const auto it = std::find_if(
                m_editorMaterials.begin(),
                m_editorMaterials.end(),
                [&](const auto& link) {
                    return link.object == object.GetPersistentID() &&
                           link.submesh == submesh;
                });
            return it == m_editorMaterials.end()
                       ? std::string{}
                       : fs::path(it->instanceFile).stem().string();
        };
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
    AssetWindow::g_onCreateScene = [this](const std::string& path) {
        m_pendingScene       = path;
        m_pendingSceneCreate = true;
        m_confirmSceneChange = true;
    };
    AssetWindow::g_onOpenAsset = [this](const AssetInfo& asset) {
        _OpenAsset(asset);
    };
    AssetWindow::g_onOpenTextFile = [this](const std::string& path) {
        _OpenTextFile(path);
    };

    AssetWindow::g_onPathRenamed = [this](const std::string& oldPath,
                                          const std::string& newPath) {
        if (m_scenePath.empty()) return;

        auto relative =
            std::filesystem::path(m_scenePath).lexically_relative(oldPath);

        if (relative.empty() || *relative.begin() == "..") return;

        m_scenePath = (std::filesystem::path(newPath) / relative)
                          .lexically_normal()
                          .string();

        if (!m_projects->SetLastScene(m_scenePath))
            SDL_ShowSimpleMessageBox(
                SDL_MESSAGEBOX_ERROR,
                "Project configuration",
                "The last-opened scene could not be saved.",
                Syngine::Window::_GetSDLWindow());
    };

    m_sceneDialog  = std::make_shared<SceneDialogState>();
    m_editorDialog = std::make_shared<SceneDialogState>();
    m_scene        = std::make_unique<Syngine::SceneInstance>("Untitled");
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
    m_selectedObject             = &clone;
    AssetWindow::m_selectedAsset = nullptr;
    History::AddAction({ HistoryActionType::AddObject, clone.GetID() });
}

void UI::Shutdown() {
    BackgroundActivities::g_projectProcess.Wait();
    BackgroundActivities::FinishBuild();
    InspectorWidgets::drawMeshMaterial = nullptr;
    InspectorWidgets::meshMaterialName = nullptr;
    AssetWindow::g_onFavoritesChanged  = nullptr;
    AssetWindow::g_onCreateScene       = nullptr;
    AssetWindow::g_onOpenAsset         = nullptr;
    AssetWindow::g_onOpenTextFile      = nullptr;
    AssetWindow::g_onPathRenamed       = nullptr;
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
    _ProcessEditorDialog();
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
            } else if (m_pendingSceneCreate) {
                scl::stream file;
                if (!file.open(scl::path(m_pendingScene),
                               scl::OpenMode::WRITE)) {
                    Syngine::Logger::Error("Could not create scene");
                    return;
                }
                const auto name =
                    std::filesystem::path(m_pendingScene).stem().string();
                Syngine::SceneInstance scene(
                    std::string(name.begin(), name.end()));
                if (Syngine::Serializer::Scene::SaveToFile(m_pendingScene,
                                                           scene)) {
                    AssetWindow::RebuildTree();
                    m_selectedAsset = nullptr;
                    _OpenScene(m_pendingScene);
                    if (!History::RecordAssetCreation(
                            { { m_pendingScene, false } }))
                        Syngine::Logger::Error("The scene was created, "
                                               "but could not be added "
                                               "to history.");
                } else {
                    if (!SDL_RemovePath(m_pendingScene.c_str()))
                        Syngine::Logger::Error(
                            "Could not remove incomplete scene: " +
                            std::string(SDL_GetError()));
                    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR,
                                             "Create scene",
                                             "Could not save the new scene.",
                                             Syngine::Window::_GetSDLWindow());
                }
            } else {
                _OpenScene(m_pendingScene);
            }
            m_pendingScene.clear();
            m_pendingSceneCreate = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) {
            m_pendingScene.clear();
            m_pendingSceneCreate = false;
            ImGui::CloseCurrentPopup();
        }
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
    _UpdateEditorMaterials();
    DrawMainMenuBar();
    _DrawPreferences();
    DrawMainDockspace();

    DrawScene();
    DrawHierarchy();
    DrawInspector();
    DrawConsole();
    DrawAssets();
    BackgroundActivities::RenderBuildPopup();

    if (AssetWindow::m_selectedAsset &&
        AssetWindow::m_selectedAsset != m_selectedAsset)
        m_selectedObject = nullptr;
    m_selectedAsset = AssetWindow::m_selectedAsset;
    ImGuiIO&   io   = ImGui::GetIO();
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
                m_pendingSceneCreate = false;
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
            if (ImGui::MenuItem("Build Project")) {
                try {
                    BackgroundActivities::PrepareBuild(
                        m_projects->Selected()->path);
                    BackgroundActivities::BuildProject(
                        m_projects->Selected()->path,
                        true,
                        m_buildInReleaseMode);
                } catch (const std::runtime_error& error) {
                    BackgroundActivities::FinishBuild();
                    Syngine::Logger::Error(error.what());
                    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR,
                                             "Project build",
                                             error.what(),
                                             Syngine::Window::_GetSDLWindow());
                }
            }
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
            if (ImGui::MenuItem("Preferences")) m_showPreferences = true;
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
            ImGui::Text("Syngine Studio\nVersion: %s.\t\t Based on Syngine %s",
                        SYNGINE_STUDIO_VERSION_STRING,
                        SYN_VERSION_STRING);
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
            m_selectedObject             = hit.object;
            AssetWindow::m_selectedAsset = nullptr;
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

        const bool isMaterial = DrawMaterialEditor(*m_selectedAsset);
        if (!isMaterial && m_selectedAsset->type == AssetType::SCRIPT) {
            if (ImGui::Button("Open Script")) _OpenAsset(*m_selectedAsset);
        } else if (!isMaterial && m_selectedAsset->type == AssetType::SHADER &&
                   !m_selectedAsset->shaderFiles.empty()) {
            for (const auto& [label, suffix] :
                 { std::pair{ "Open Vertex Shader", ".vert.bgsl" },
                   std::pair{ "Open Fragment Shader", ".frag.bgsl" },
                   std::pair{ "Open Varying Shader", ".vary.bgsl" } }) {
                const auto* file = m_selectedAsset->FindShaderFile(suffix);
                ImGui::BeginDisabled(!file);
                if (ImGui::Button(label)) _OpenTextFile(*file);
                ImGui::EndDisabled();
            }
        } else if (!isMaterial) {
            if (ImGui::Button("Open")) _OpenAsset(*m_selectedAsset);
        }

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
        BackgroundActivities::BuildAssets(g_projectDirectory.cstr());
    }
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
