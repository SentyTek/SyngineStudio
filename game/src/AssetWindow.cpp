// ╒════════════════════ AssetWindow.cpp ═╕
// │ Syngine Studio                       │
// │ Created 2026-09-15                   │
// ├──────────────────────────────────────┤
// │ Copyright (c) SentyTek 2025-2026     │
// │ Licensed under the MIT License       │
// ╰──────────────────────────────────────╯

#include "AssetWindow.hpp"
#include "SDL3/SDL_iostream.h"
#include "Syngine/Utils/Serializer.h"
#include "bgfx/bgfx.h"

#include "IconManager.hpp"
#include "imgui/backends/imgui_impl_bgfx.hpp"
#include "src/Syngine/Graphics/Resources/TextureHelpers.h"

#include <cctype>
#include <filesystem>
#include <system_error>

namespace SynEditor {

bool AssetWindow::ContainsInsensitive(const std::string& text,
                                      const char*        searchText) {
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

void AssetWindow::BuildFileTree(scl::path   projectPath,
                                std::string projectName) {
    m_projectRoot = projectPath;
    m_projectName = projectName;

    std::string rootPath = projectPath.cstr();
    while (rootPath.size() > 1 &&
           (rootPath.back() == '/' || rootPath.back() == '\\'))
        rootPath.pop_back();

    const size_t      rootNameOffset = rootPath.find_last_of("/\\");
    const std::string rootName       = rootPath.substr(
        rootNameOffset == std::string::npos ? 0 : rootNameOffset + 1);

    const auto toTreePath = [&](const scl::path& file) {
        std::string relative = file.cstr();
        std::string root     = rootPath;
        std::replace(relative.begin(), relative.end(), '\\', '/');
        std::replace(root.begin(), root.end(), '\\', '/');

        if (relative.compare(0, root.size(), root) == 0)
            relative.erase(0, root.size());

        while (!relative.empty() && relative.front() == '/')
            relative.erase(0, 1);

        return scl::path((rootName + "/" + relative).c_str());
    };

    // Building the tree is in four steps:
    // 1. Search the engine's directory for assets.
    // 2. Search the project's directory for assets.
    // 3. Search the virtual file system for assets. Ideally, there will be
    // 100% matches between the build VFS and the earlier discovered assets.
    // 4. Build the hierarchical tree structure based on the found assets.

    // 1. Search the engine's directory for assets.
    scl::path engineAssetsPath(projectPath / "engine/default");
    if (!engineAssetsPath.exists()) {
        Syngine::Logger::Fatal("Engine assets directory does not exist. "
                               "Double check your Syngine installation.");
    }

    auto engineAssets = scl::path::glob(engineAssetsPath / "**/*");

    // 2. Search the project's directory for assets.
    scl::path projectAssetsPath(projectPath / "assets");
    if (!projectAssetsPath.exists()) {
        Syngine::Logger::Fatal("Project assets directory does not exist. "
                               "Double check your project setup.");
    }

    auto projectAssets = scl::path::glob(projectAssetsPath / "**/*");

    // The project's game code folder is browsable too, but it is optional.
    scl::path gamePath(projectPath / "game");
    auto      gameFiles = gamePath.exists() ? scl::path::glob(gamePath / "**/*")
                                            : std::vector<scl::path>{};

#if 0
    // 3. Check the build VFS
#if BX_PLATFORM_OSX
    // Macos special app bundles think they're so special
    scl::path   appName(projectName + ".app");
    scl::string pattern = projectPath / "build/Debug/bin/" / appName /
                          "Contents/Resources/rom/**/*.spk";
    auto buildBundles = scl::path::glob(pattern);
#else
    scl::string pattern      = projectPath / "build/Debug/bin/rom/**/*.spk";
    auto        buildBundles = scl::path::glob(pattern);
#endif

    // name, bundle, compressed size, original size
    std::vector<std::tuple<scl::string, scl::path, uint32_t, uint32_t>>
                        allFilesInBundles;
    scl::pack::Packager packager;
    for (const auto& bundle : buildBundles) {
        if (!packager.open(bundle)) {
            continue;
        }
        const auto& files = packager.index();
        for (const auto& filename : files) {
            allFilesInBundles.push_back({ filename.second.filepath(),
                                          bundle,
                                          filename.second.compressed(),
                                          filename.second.original() });
        }
        packager.close();
    }
#else
    auto allFilesInBundles =
        std::vector<std::tuple<scl::string, scl::path, uint32_t, uint32_t>>{};
    for (const auto& engineFile : engineAssets) {
        allFilesInBundles.push_back({ engineFile.cstr(), "", 0, 0 });
    }
    for (const auto& projectFile : projectAssets) {
        allFilesInBundles.push_back({ projectFile.cstr(), "", 0, 0 });
    }
    for (const auto& gameFile : gameFiles) {
        allFilesInBundles.push_back({ gameFile.cstr(), "", 0, 0 });
    }
#endif

    // 3.5. Ensure every non-generated VFS file exists on disk. If it does,
    // create an AssetInfo entry for it, being sure to strip the full path
    // and just include the project path (e.g "assets/textures/texture.png")
    bool                   allMatch = true;
    std::vector<AssetInfo> allAssets;
    for (const auto& [vfsFile, bundle, compressedSize, originalSize] :
         allFilesInBundles) {
        const std::string vfsFileStr     = vfsFile.cstr();
        const size_t      fileNameOffset = vfsFileStr.find_last_of("/\\");
        const std::string fileName       = vfsFileStr.substr(
            fileNameOffset == std::string::npos ? 0 : fileNameOffset + 1);

        // Only exists in vfs and not an actual asset, or is a meta/system
        // file
        if (fileName == "meta.xml" || fileName == ".DS_Store") {
            continue;
        }

        const bool isPackagedShader =
            (vfsFileStr.size() >= 9 &&
             vfsFileStr.compare(vfsFileStr.size() - 9, 9, ".vert.bin") == 0) ||
            (vfsFileStr.size() >= 9 &&
             vfsFileStr.compare(vfsFileStr.size() - 9, 9, ".frag.bin") == 0);
        const scl::string diskSearchName =
            isPackagedShader ? vfsFileStr.substr(0, vfsFileStr.size() - 4)
                             : vfsFileStr;

        const auto findOnDisk = [&diskSearchName,
                                 isPackagedShader](const auto& diskFiles) {
            return std::find_if(
                diskFiles.begin(),
                diskFiles.end(),
                [&diskSearchName, isPackagedShader](const auto& diskFile) {
                    if (!diskFile.isfile()) {
                        return false;
                    }

                    // If it is a packaged shader, we need to match the base
                    // name without the ".bin" suffix.
                    const std::string diskPath = diskFile.cstr();
                    const size_t      diskFileNameOffset =
                        diskPath.find_last_of("/\\");
                    const std::string diskFileName =
                        diskPath.substr(diskFileNameOffset == std::string::npos
                                            ? 0
                                            : diskFileNameOffset + 1);
                    // Skip macOS metadata files like ".DS_Store".
                    if (diskFileName == ".DS_Store") {
                        return false;
                    }
                    const std::string searchName = diskSearchName.cstr();
                    const std::string suffix =
                        isPackagedShader ? searchName + "." : searchName;
                    const size_t suffixOffset = diskPath.rfind(suffix);
                    return suffixOffset != std::string::npos &&
                           (suffixOffset == 0 ||
                            diskPath[suffixOffset - 1] == '/' ||
                            diskPath[suffixOffset - 1] == '\\') &&
                           (isPackagedShader
                                ? suffixOffset + suffix.size() < diskPath.size()
                                : suffixOffset + suffix.size() ==
                                      diskPath.size());
                });
        };

        const auto engineFile  = findOnDisk(engineAssets);
        const auto projectFile = findOnDisk(projectAssets);
        const auto gameFile    = findOnDisk(gameFiles);
        if (engineFile == engineAssets.end() &&
            projectFile == projectAssets.end() && gameFile == gameFiles.end()) {
            allMatch = false;
            Syngine::Logger::ToConsole("File %s not found on disk.",
                                       vfsFile.cstr());
            continue;
        }

        {
            AssetType   type = vfsFile.endswith(".glb")   ? AssetType::MODEL
                               : vfsFile.endswith(".bin") ? AssetType::SHADER
                               : vfsFile.endswith(".png") ? AssetType::TEXTURE
                                                          : AssetType::UNKNOWN;
            std::string stem =
                vfsFileStr.substr(vfsFileStr.find_last_of("/\\") + 1);
            const bool isGame   = projectFile != projectAssets.end() ||
                                  gameFile != gameFiles.end();
            scl::path  diskFile = projectFile != projectAssets.end()
                                      ? *projectFile
                                  : gameFile != gameFiles.end() ? *gameFile
                                                                : *engineFile;
            const std::string absoluteDiskPath = diskFile.cstr();

            // Tree paths are rooted at the project folder's name, which is
            // independent of the (renamable) project listing name.
            diskFile = toTreePath(diskFile);

            bgfx::TextureHandle thumbnail = BGFX_INVALID_HANDLE;
            if (type == AssetType::TEXTURE) {
                thumbnail = TryGenerateThumbnail(bundle, vfsFileStr);
            } else if (type == AssetType::MODEL) {
                thumbnail = IconManager::GetIcon("component/mesh");
            } else if (type == AssetType::SHADER) {
                thumbnail = IconManager::GetIcon("assets/shader");
            }

            allAssets.push_back({
                .id          = 0,
                .type        = type,
                .source      = isGame ? AssetSource::GAME : AssetSource::ENGINE,
                .path        = { .diskPath         = diskFile.cstr(),
                                 .bundlePath       = bundle,
                                 .absoluteDiskPath = absoluteDiskPath,
                                 .pathInBundle     = vfsFileStr },
                .sizeDisk    = originalSize,
                .sizeVFS     = compressedSize,
                .displayName = stem,
                .thumbnail   = thumbnail,
            });
        }
    }

    // 4. Build the tree from the vfs. Project directories are added
    // explicitly so empty ones (like a new project's assets folder) show up.
    const auto ensureDirectory = [](const std::vector<scl::path>& parts,
                                    size_t                        count) {
        AssetDirectory* current = g_rootDirectory.get();
        for (size_t index = 0; index < count; ++index) {
            const std::string directory = parts[index].cstr();
            AssetDirectory*   child     = nullptr;

            for (auto& existing : current->children) {
                if (existing->name == directory) {
                    child = existing.get();
                    break;
                }
            }

            if (!child) {
                auto newDirectory =
                    std::make_unique<AssetDirectory>(AssetDirectory{
                        .name = directory,
                        .relativePath =
                            current->relativePath.empty()
                                ? directory
                                : current->relativePath + "/" + directory,
                        .children = {},
                        .assets   = {},
                        .parent   = current });
                child = newDirectory.get();
                current->children.push_back(std::move(newDirectory));
            }
            current = child;
        }
        return current;
    };

    // Glob only returns files, so walk the disk for directories. Top-level
    // folders are always created so empty ones still show up.
    const auto addDiskDirectories = [&](const char* folder) {
        ensureDirectory(scl::path((rootName + "/" + folder).c_str()).split(),
                        2);
        std::error_code error;
        const auto      root = std::filesystem::path(rootPath);
        for (std::filesystem::recursive_directory_iterator
                 it(root / folder, error),
             end;
             !error && it != end;
             it.increment(error)) {
            if (!it->is_directory(error)) continue;
            const auto relative = it->path().lexically_relative(root);
            const auto text     = relative.generic_u8string();
            const auto parts = scl::path((rootName + "/" +
                                          std::string(text.begin(), text.end()))
                                             .c_str())
                                   .split();
            ensureDirectory(parts, parts.size());
        }
    };
    addDiskDirectories("assets");
    addDiskDirectories("game");

    for (const auto& asset : allAssets) {
        // Build the tree from the asset path
        scl::path                    path(asset.path.diskPath);
        const std::vector<scl::path> parts = path.split();

        // Walk every directory component except the filename
        AssetDirectory* current =
            ensureDirectory(parts, parts.empty() ? 0 : parts.size() - 1);

        current->assets.push_back(std::move(asset));
    }

    // Find project dir and set it as the current directory
    AssetDirectory* projectDir =
        const_cast<AssetDirectory*>(SearchForDirectory("assets"));
    m_currentDirectory = projectDir ? projectDir : g_rootDirectory.get();

    m_directoryHistory = { m_currentDirectory };
    m_historyIndex     = 0;
}

// Only generated thumbnails are owned by the tree. Icon thumbnails are shared
// with IconManager and must remain valid across tree rebuilds.
void AssetWindow::_DestroyThumbnails(AssetDirectory* directory) {
    if (!directory) {
        return;
    }
    for (auto& asset : directory->assets) {
        if (asset.type == AssetType::TEXTURE &&
            bgfx::isValid(asset.thumbnail)) {
            bgfx::destroy(asset.thumbnail);
            asset.thumbnail = BGFX_INVALID_HANDLE;
        }
    }
    for (auto& child : directory->children) {
        _DestroyThumbnails(child.get());
    }
}

void AssetWindow::RebuildTree() {
    m_selectedAsset = nullptr;
    _DestroyThumbnails(g_rootDirectory.get());
    g_rootDirectory = std::make_unique<AssetDirectory>(AssetDirectory{
        .name = "Assets", .children = {}, .assets = {}, .parent = nullptr });
    BuildFileTree(m_projectRoot, m_projectName);
}

void AssetWindow::Shutdown() {
    m_selectedAsset = nullptr;
    _DestroyThumbnails(g_rootDirectory.get());
    g_rootDirectory.reset();
}

std::string
AssetWindow::GetDirectoryAbsolutePath(const AssetDirectory* directory) {
    if (!directory || directory->relativePath.empty()) {
        return m_projectRoot.parentpath().cstr();
    }
    return (m_projectRoot.parentpath() / directory->relativePath.c_str())
        .cstr();
}

void AssetWindow::RequestDelete(const std::string& absolutePath,
                                bool               isDirectory,
                                const std::string& label) {
    if (absolutePath.empty()) {
        return;
    }
    m_hasPendingDeletion       = true;
    m_pendingDeleteIsDirectory = isDirectory;
    m_pendingDeletePath        = absolutePath;
    m_pendingDeleteLabel       = label;
}

void AssetWindow::RequestDeleteConfirmation(const std::string& absolutePath,
                                            bool               isDirectory,
                                            const std::string& label) {
    if (absolutePath.empty()) {
        return;
    }
    m_confirmDeleteIsDirectory = isDirectory;
    m_confirmDeletePath        = absolutePath;
    m_confirmDeleteLabel       = label;
    m_openDeleteConfirmPopup   = true;
}

void AssetWindow::DrawDeleteConfirmationPopup() {
    if (m_openDeleteConfirmPopup) {
        ImGui::OpenPopup("Delete Asset?");
        m_openDeleteConfirmPopup = false;
    }

    if (ImGui::BeginPopupModal(
            "Delete Asset?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Are you sure you want to delete \"%s\"?\nThis cannot "
                    "be undone.",
                    m_confirmDeleteLabel.c_str());
        ImGui::Separator();

        if (ImGui::Button("Delete", ImVec2(120, 0))) {
            RequestDelete(m_confirmDeletePath,
                          m_confirmDeleteIsDirectory,
                          m_confirmDeleteLabel);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SetItemDefaultFocus();
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(120, 0))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

void AssetWindow::ProcessPendingDeletion() {
    std::error_code errorCode;
    if (m_pendingDeleteIsDirectory) {
        std::filesystem::remove_all(m_pendingDeletePath, errorCode);
    } else {
        std::filesystem::remove(m_pendingDeletePath, errorCode);
    }

    if (errorCode) {
        Syngine::Logger::LogF(Syngine::LogLevel::ERR,
                              true,
                              "Failed to delete %s: %s",
                              m_pendingDeletePath.c_str(),
                              errorCode.message().c_str());
    } else {
        Syngine::Logger::Info("Deleted " + m_pendingDeleteLabel, true);
        m_selectedAsset = nullptr;
        RebuildTree();
    }

    m_hasPendingDeletion = false;
    m_pendingDeletePath.clear();
    m_pendingDeleteLabel.clear();
}

void AssetWindow::ShowInFileBrowser(const std::string& absolutePath) {
    if (absolutePath.empty()) {
        return;
    }
    // Escape embedded quotes since the path is interpolated into a shell
    // command below.
    std::string escaped = absolutePath;
    size_t      pos     = 0;
    while ((pos = escaped.find('"', pos)) != std::string::npos) {
        escaped.insert(pos, "\\");
        pos += 2;
    }

    scl::path dir = scl::path(escaped.c_str());
    if (dir.isfile()) {
        dir = dir.parentpath();
    }

#if defined(_WIN32)
    const std::string file = "file:///" + std::string(dir.cstr());
    SDL_OpenURL(file.c_str());
#elif BX_PLATFORM_OSX
    const std::string command = "open -R \"" + std::string(dir.cstr()) + "\"";
    std::system(command.c_str());
#else
    const std::string command = "xdg-open \"" + std::string(dir.cstr()) + "\"";
    std::system(command.c_str());
#endif
}

void AssetWindow::CreateNewAsset(const char*           assetKind,
                                 const AssetDirectory* targetDirectory,
                                 const std::string&    assetName) {
    Syngine::Logger::Info("TODO: create new " + std::string(assetKind) +
                              " in " +
                              GetDirectoryAbsolutePath(targetDirectory),
                          true);
    if (assetKind == std::string("Folder")) {
        scl::path dirPath(
            (GetDirectoryAbsolutePath(targetDirectory) + "/" + assetName));
    }
    RebuildTree();
}

void AssetWindow::DrawNewAssetMenuItems(const AssetDirectory* targetDirectory) {
    if (ImGui::MenuItem("Folder")) {
        CreateNewAsset("Folder", targetDirectory, "New Folder");
    }
    if (ImGui::MenuItem("Shader")) {
        CreateNewAsset("Shader", targetDirectory, "New Shader");
    }
    if (ImGui::MenuItem("Scene")) {
        CreateNewAsset("Scene", targetDirectory, "New Scene");
    }
    if (ImGui::MenuItem("Prefab")) {
        CreateNewAsset("Prefab", targetDirectory, "New Prefab");
    }
}

void AssetWindow::DrawContentBackgroundContextMenu() {
    if (ImGui::BeginPopupContextWindow(
            "AssetsContentContextMenu",
            ImGuiPopupFlags_MouseButtonRight |
                ImGuiPopupFlags_NoOpenOverExistingPopup)) {
        if (ImGui::MenuItem("Show in File Browser")) {
            ShowInFileBrowser(GetDirectoryAbsolutePath(m_currentDirectory));
        }
        ImGui::Separator();
        if (ImGui::BeginMenu("New Asset")) {
            DrawNewAssetMenuItems(m_currentDirectory);
            ImGui::EndMenu();
        }
        ImGui::EndPopup();
    }
}

void AssetWindow::DrawAsset(const AssetInfo&      asset,
                            const AssetDirectory* targetDir,
                            bool                  sameLine) {
    const ImVec2      size(ASSET_TILE_SIZE, ASSET_TILE_SIZE);
    const ImGuiStyle& style = ImGui::GetStyle();

    if (sameLine) {
        ImGui::SameLine();
    }

    // Hover/press state must be known before BeginChild so the tile's
    // background color can react to it.
    const ImVec2 tileMin = ImGui::GetCursorScreenPos();
    const ImVec2 tileMax(tileMin.x + size.x, tileMin.y + size.y);
    const bool   tileHovered = ImGui::IsMouseHoveringRect(tileMin, tileMax);
    const bool   tilePressed =
        tileHovered && ImGui::IsMouseDown(ImGuiMouseButton_Left);
    const bool isSelected =
        !asset.isDirectory && m_selectedAsset &&
        asset.path.diskPath == m_selectedAsset->path.diskPath;

    ImVec4 tileColor = isSelected ? style.Colors[ImGuiCol_HeaderActive]
                                  : style.Colors[ImGuiCol_ChildBg];
    if (tilePressed) {
        tileColor = style.Colors[ImGuiCol_ButtonActive];
    } else if (tileHovered) {
        tileColor = style.Colors[ImGuiCol_ButtonHovered];
    }
    ImGui::PushStyleColor(ImGuiCol_ChildBg, tileColor);

    ImGui::BeginChild(asset.displayName.c_str(),
                      size,
                      ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_NoScrollbar |
                          ImGuiWindowFlags_NoScrollWithMouse);

    if (ImGui::IsWindowHovered() &&
        ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        SetCurrentShownDirectory(targetDir);
    }

    if (!asset.isDirectory && ImGui::IsWindowHovered() &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        m_selectedAsset = const_cast<AssetInfo*>(&asset);
    }

    const float labelHeight = ImGui::GetTextLineHeight();
    const float labelWidth  = size.x - style.WindowPadding.x * 2.0f;

    if (bgfx::isValid(asset.thumbnail)) {
        ImGui::Image(Syngine::UI::Debug::SImGui::ToImGui(asset.thumbnail),
                     ImVec2(ASSET_TILE_SIZE * 0.6f, ASSET_TILE_SIZE * 0.6f));
    } else {
        ImGui::Text("No Thumbnail");
    }

    ImGui::SetCursorPos(ImVec2(style.WindowPadding.x,
                               size.y - style.WindowPadding.y - labelHeight));
    const ImVec2 labelPosition = ImGui::GetCursorScreenPos();
    ImGui::RenderTextEllipsis(
        ImGui::GetWindowDrawList(),
        labelPosition,
        ImVec2(labelPosition.x + labelWidth, labelPosition.y + labelHeight),
        labelPosition.x + labelWidth,
        asset.displayName.c_str(),
        nullptr,
        nullptr);
    ImGui::Dummy(
        ImVec2(labelWidth,
               labelHeight)); // Needed for SetCursorPos to work correctly
    ImGui::EndChild();
    ImGui::PopStyleColor();

    const std::string contextMenuId = "AssetContextMenu##" + asset.displayName;
    if (ImGui::BeginPopupContextItem(contextMenuId.c_str())) {
        if (asset.isDirectory) {
            if (ImGui::MenuItem(IsFavorited(targetDir->relativePath)
                                    ? "Remove from Favorites"
                                    : "Add to Favorites")) {
                ToggleFavorite(targetDir->relativePath, targetDir->name, true);
            }
            if (ImGui::MenuItem("Delete")) {
                RequestDeleteConfirmation(
                    GetDirectoryAbsolutePath(targetDir), true, targetDir->name);
            }
            if (ImGui::MenuItem("Show in File Browser")) {
                ShowInFileBrowser(GetDirectoryAbsolutePath(targetDir));
            }
        } else {
            if (ImGui::MenuItem(IsFavorited(asset.path.diskPath)
                                    ? "Remove from Favorites"
                                    : "Add to Favorites")) {
                ToggleFavorite(asset.path.diskPath, asset.displayName, false);
            }
            if (ImGui::MenuItem("Delete")) {
                RequestDeleteConfirmation(
                    asset.path.absoluteDiskPath, false, asset.displayName);
            }
            if (ImGui::MenuItem("Show in File Browser")) {
                ShowInFileBrowser(asset.path.absoluteDiskPath);
            }
        }

        ImGui::Separator();
        if (ImGui::BeginMenu("New Asset")) {
            const AssetDirectory* newAssetTarget =
                asset.isDirectory ? targetDir : m_currentDirectory;
            DrawNewAssetMenuItems(newAssetTarget);
            ImGui::EndMenu();
        }

        ImGui::EndPopup();
    }
}

void AssetWindow::DrawAssetTree(const char* searchText) {
    ImVec2 contentRegion = ImGui::GetContentRegionAvail();
    TILE_FIT_WIDTH       = static_cast<int>(contentRegion.x) / ASSET_TILE_SIZE;
    g_numShownAssets     = 0;
    g_shownAssetsTotalSizeDisk = 0;
    g_shownAssetsTotalSizeVFS  = 0;

    const AssetDirectory* displayRoot = searchText && searchText[0]
                                            ? g_rootDirectory.get()
                                            : m_currentDirectory;
    if (displayRoot) {
        DrawAssetDirectory(displayRoot, searchText);
    }

    DrawContentBackgroundContextMenu();

    // Deferred so a tile's rebuild doesn't invalidate data still being
    // read by the traversal above.
    if (m_hasPendingDeletion) {
        ProcessPendingDeletion();
    }

    DrawDeleteConfirmationPopup();
}

void AssetWindow::DrawAssetDirectory(const AssetDirectory* directory,
                                     const char*           searchText) {
    const int columns    = std::max(1, TILE_FIT_WIDTH);
    int       assetIndex = 0;

    if (searchText && searchText[0]) {
        DrawAssetSearchResults(directory, searchText, assetIndex);
        return;
    }

    for (const auto& child : directory->children) {
        AssetInfo folder{ .path        = { .diskPath = child->name },
                          .displayName = child->name,
                          .thumbnail   = IconManager::GetIcon("assets/folder"),
                          .isDirectory = true };
        DrawAsset(folder, child.get(), assetIndex++ % columns != 0);
    }

    for (const auto& asset : directory->assets) {
        if (!ContainsInsensitive(asset.displayName, searchText)) {
            continue;
        }
        DrawAsset(asset, nullptr, assetIndex++ % columns != 0);
        g_numShownAssets++;
        g_shownAssetsTotalSizeDisk += asset.sizeDisk;
        g_shownAssetsTotalSizeVFS += asset.sizeVFS;
    }
}

void AssetWindow::DrawAssetSearchResults(const AssetDirectory* directory,
                                         const char*           searchText,
                                         int&                  assetIndex) {
    const int columns = std::max(1, TILE_FIT_WIDTH);
    for (const auto& child : directory->children) {
        if (ContainsInsensitive(child->name, searchText)) {
            AssetInfo folder{ .path        = { .diskPath = child->name },
                              .displayName = child->name,
                              .isDirectory = true };
            DrawAsset(folder, child.get(), assetIndex++ % columns != 0);
        }
        DrawAssetSearchResults(child.get(), searchText, assetIndex);
    }

    for (const auto& asset : directory->assets) {
        if (!ContainsInsensitive(asset.displayName, searchText)) {
            continue;
        }
        DrawAsset(asset, nullptr, assetIndex++ % columns != 0);
        g_numShownAssets++;
        g_shownAssetsTotalSizeDisk += asset.sizeDisk;
        g_shownAssetsTotalSizeVFS += asset.sizeVFS;
    }
}

void AssetWindow::SetCurrentShownDirectory(const AssetDirectory* directory) {
    if (!directory || directory == m_currentDirectory) {
        return;
    }
    if (m_historyIndex + 1 < m_directoryHistory.size()) {
        m_directoryHistory.resize(m_historyIndex + 1);
    }
    m_directoryHistory.push_back(const_cast<AssetDirectory*>(directory));
    m_historyIndex     = m_directoryHistory.size() - 1;
    m_currentDirectory = const_cast<AssetDirectory*>(directory);
}

const AssetDirectory*
AssetWindow::SearchForDirectory(const std::string&    name,
                                const AssetDirectory* startDirectory) {
    for (const auto& child : startDirectory->children) {
        if (child->name == name) {
            return child.get();
        }
    }
    // If not found in the immediate children, search recursively
    for (const auto& child : startDirectory->children) {
        const AssetDirectory* found = SearchForDirectory(name, child.get());
        if (found) {
            return found;
        }
    }
    return nullptr;
}

const AssetDirectory*
AssetWindow::FindDirectoryByRelativePath(const std::string&    relativePath,
                                         const AssetDirectory* startDirectory) {
    if (startDirectory->relativePath == relativePath) {
        return startDirectory;
    }
    for (const auto& child : startDirectory->children) {
        const AssetDirectory* found =
            FindDirectoryByRelativePath(relativePath, child.get());
        if (found) {
            return found;
        }
    }
    return nullptr;
}

const AssetInfo*
AssetWindow::FindAssetByDiskPath(const std::string&    diskPath,
                                 const AssetDirectory* startDirectory) {
    for (const auto& asset : startDirectory->assets) {
        if (asset.path.diskPath == diskPath) {
            return &asset;
        }
    }
    for (const auto& child : startDirectory->children) {
        const AssetInfo* found = FindAssetByDiskPath(diskPath, child.get());
        if (found) {
            return found;
        }
    }
    return nullptr;
}

void AssetWindow::ToggleFavorite(const std::string& relativePath,
                                 const std::string& displayName,
                                 bool               isDirectory) {
    const auto existing =
        std::find_if(g_favorites.begin(),
                     g_favorites.end(),
                     [&](const FavoriteEntry& favorite) {
                         return favorite.relativePath == relativePath;
                     });
    if (existing != g_favorites.end()) {
        g_favorites.erase(existing);
    } else {
        g_favorites.push_back({ .relativePath = relativePath,
                                .displayName  = displayName,
                                .isDirectory  = isDirectory });
    }
    if (g_onFavoritesChanged) g_onFavoritesChanged();
}

void AssetWindow::NavigateToFavorite(const FavoriteEntry& favorite) {
    if (favorite.isDirectory) {
        const AssetDirectory* directory =
            FindDirectoryByRelativePath(favorite.relativePath);
        SetCurrentShownDirectory(directory);
        return;
    }

    // Files are shown inside their parent directory; navigate there and
    // mark the file itself as selected.
    const size_t      separator = favorite.relativePath.find_last_of("/\\");
    const std::string parentRelativePath =
        separator == std::string::npos
            ? ""
            : favorite.relativePath.substr(0, separator);
    const AssetDirectory* directory =
        parentRelativePath.empty()
            ? g_rootDirectory.get()
            : FindDirectoryByRelativePath(parentRelativePath);
    SetCurrentShownDirectory(directory);
    m_selectedAsset =
        const_cast<AssetInfo*>(FindAssetByDiskPath(favorite.relativePath));
}

bgfx::TextureHandle
AssetWindow::TryGenerateThumbnail(scl::path bundle, scl::string pathInBundle) {
#if 0
    bgfx::TextureHandle thumbnail =
        Syngine::LoadTextureFromBundle(bundle.cstr(), pathInBundle.cstr());
    if (!bgfx::isValid(thumbnail)) {
        return BGFX_INVALID_HANDLE;
    }
    return thumbnail;
#else
    SDL_IOStream* rw = SDL_IOFromFile(pathInBundle.cstr(), "rb");
    if (!rw) {
        Syngine::Logger::LogF(Syngine::LogLevel::INFO,
                              false,
                              "Failed to open file: %s",
                              pathInBundle.cstr());
        return BGFX_INVALID_HANDLE;
    }

    Sint64               size = SDL_GetIOSize(rw);
    std::vector<uint8_t> data(size);
    SDL_ReadIO(rw, data.data(), size);
    SDL_CloseIO(rw);

    return Syngine::LoadTextureFromMemory(
        data.data(), static_cast<size_t>(size), pathInBundle.cstr());
#endif
}

} // namespace SynEditor
