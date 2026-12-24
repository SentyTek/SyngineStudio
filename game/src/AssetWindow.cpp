// ╒════════════════════ AssetWindow.cpp ═╕
// │ Syngine Studio                       │
// │ Created 2026-09-15                   │
// ├──────────────────────────────────────┤
// │ Copyright (c) SentyTek 2025-2026     │
// │ Licensed under the MIT License       │
// ╰──────────────────────────────────────╯

#include "IconManager.hpp"
#include "AssetWindow.hpp"
#include "ProjectSelector.hpp"
#include "UI.hpp"
#include "History.h"
#include "MaterialInstanceAsset.hpp"
#include "Process.hpp"
#include "Syngine/Core/Logger.h"
#include "Syngine/Utils/Serializer.h"
#include "src/Syngine/Graphics/Resources/TextureHelpers.h"

#include "bgfx/bgfx.h"
#include "SDL3/SDL.h"
#include "imgui/backends/imgui_impl_bgfx.hpp"

#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <system_error>
#include <unordered_map>
#include <unordered_set>

namespace SynEditor {

namespace {

std::string PathText(const std::filesystem::path& path) {
    const auto text = path.string();
    return std::string(text.begin(), text.end());
}

struct ShaderComponent {
    std::string directory;
    std::string name;
    std::string suffix;
};

bool ParseShaderComponent(const std::string& path, ShaderComponent& component) {
    std::string normalized = path;
    std::replace(normalized.begin(), normalized.end(), '\\', '/');
    const size_t separator = normalized.find_last_of('/');
    if (separator == std::string::npos) return false;
    const std::string filename = normalized.substr(separator + 1);
    for (const char* suffix : { ".frag.bgsl", ".vert.bgsl", ".vary.bgsl" }) {
        const size_t length = std::strlen(suffix);
        if (filename.size() <= length ||
            filename.compare(filename.size() - length, length, suffix) != 0)
            continue;
        component.directory = normalized.substr(0, separator);
        if (std::strcmp(suffix, ".vary.bgsl") == 0) {
            const size_t parent = component.directory.find_last_of('/');
            if (parent == std::string::npos ||
                component.directory.substr(parent + 1) != "varying")
                return false;
            component.directory.resize(parent);
        }
        component.name   = filename.substr(0, filename.size() - length);
        component.suffix = suffix;
        return true;
    }
    return false;
}

bool ValidAssetName(const std::string& name) {
    if (name.empty() || name == "." || name == ".." || name.back() == '.' ||
        name.back() == ' ')
        return false;
    if (name.size() >= 128) return false;
    for (unsigned char c : name) {
        if (c < 32 || std::strchr("<>:\"/\\|?*", c)) return false;
    }
    return true;
}

bool WriteNewFile(const std::string& path,
                  const char*        contents,
                  std::string&       error) {
    scl::stream file;
    if (!file.open(scl::path(path), scl::OpenMode::RWTRUNC)) {
        error = "Could not create " + path;
        return false;
    }
    if (!file.write(contents, std::strlen(contents))) {
        error = "Could not write " + path;
        return false;
    }
    file.flush();
    file.close();
    return true;
}

void CollectShaders(const AssetDirectory*     directory,
                    std::vector<std::string>& shaders) {
    if (!directory) return;
    for (const auto& asset : directory->assets) {
        if (asset.type == AssetType::SHADER &&
            asset.FindShaderFile(".vert.bgsl") &&
            asset.FindShaderFile(".frag.bgsl"))
            shaders.push_back(asset.displayName);
    }
    for (const auto& child : directory->children)
        CollectShaders(child.get(), shaders);
}

struct ShaderMetadataCacheEntry {
    std::filesystem::file_time_type vertexTime;
    std::filesystem::file_time_type fragmentTime;
    Syngine::ShaderMaterialMetadata metadata;
    std::string                     error;
    bool                            success = false;
};

std::unordered_map<std::string, ShaderMetadataCacheEntry> shaderMetadataCache;

} // namespace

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

bool AssetWindow::LoadShaderMetadata(const std::string& shaderName,
                                     Syngine::ShaderMaterialMetadata& metadata,
                                     std::string&                     error,
                                     bool                             refresh) {
    const AssetInfo* found     = nullptr;
    bool             ambiguous = false;
    const auto       find      = [&](auto&&                self,
                          const AssetDirectory* directory) -> void {
        if (!directory) return;
        for (const auto& asset : directory->assets) {
            if (asset.type != AssetType::SHADER ||
                asset.displayName != shaderName ||
                !asset.FindShaderFile(".vert.bgsl") ||
                !asset.FindShaderFile(".frag.bgsl"))
                continue;
            if (found) ambiguous = true;
            found = &asset;
        }
        for (const auto& child : directory->children) self(self, child.get());
    };
    find(find, g_rootDirectory.get());
    if (!found || ambiguous) {
        error = ambiguous ? "Shader name is ambiguous: " + shaderName
                          : "Shader source not found: " + shaderName;
        return false;
    }

    namespace fs                = std::filesystem;
    const std::string& vertex   = *found->FindShaderFile(".vert.bgsl");
    const std::string& fragment = *found->FindShaderFile(".frag.bgsl");
    std::error_code    ec;
    const auto         vertexTime = fs::last_write_time(vertex, ec);
    if (ec) {
        error = "Cannot read shader source: " + vertex + ": " + ec.message();
        return false;
    }
    const auto fragmentTime = fs::last_write_time(fragment, ec);
    if (ec) {
        error = "Cannot read shader source: " + fragment + ": " + ec.message();
        return false;
    }
    const auto cached = shaderMetadataCache.find(vertex);
    if (!refresh && cached != shaderMetadataCache.end() &&
        cached->second.vertexTime == vertexTime &&
        cached->second.fragmentTime == fragmentTime) {
        if (cached->second.success) metadata = cached->second.metadata;
        error = cached->second.error;
        return cached->second.success;
    }

    ShaderMetadataCacheEntry entry;
    entry.vertexTime    = vertexTime;
    entry.fragmentTime  = fragmentTime;
    const auto tempRoot = fs::temp_directory_path(ec);
    if (ec) {
        error = "Cannot locate temporary directory: " + ec.message();
        return false;
    }
    const fs::path tempDir = tempRoot / ("syngine-shader-meta-" +
                                         Syngine::GenerateUUID().ToString());
    if (!fs::create_directory(tempDir, ec)) {
        error = "Cannot create temporary shader metadata directory: " +
                (ec ? ec.message() : PathText(tempDir));
        return false;
    }

    const auto quote = [](const std::string& text) {
#ifdef _WIN32
        return "\"" + text + "\"";
#else
        std::string quoted = "'";
        for (char c : text) quoted += c == '\'' ? "'\\''" : std::string(1, c);
        return quoted + "'";
#endif
    };
    Process process;
#ifdef _WIN32
    process.Start(
        quote((m_projectRoot + "/build/" +
               (UI::GetProjects()->GetBuildInReleaseMode() ? "Release"
                                                           : "Debug") +
               "/tools/syntools.exe")
                  .cstr()) +
            " sm " + quote(PathText(fs::path(vertex).parent_path())) + " " +
            quote("--output=" + PathText(tempDir)),
        m_projectRoot.cstr());
#else
    process.Start(quote(m_projectRoot.cstr() + std::string("/build/") +
                        (UI::GetProjects()->GetBuildInReleaseMode() ? "Release"
                                                                    : "Debug") +
                        "/tools/syntools") +
                      " sm " + quote(PathText(fs::path(vertex).parent_path())) +
                      " " + quote("--output=" + PathText(tempDir)),
                  m_projectRoot.cstr());
#endif
    process.Wait();
    if (process.GetExitCode() != 0) {
        entry.error = "Cannot generate shader metadata: " + shaderName;
        Syngine::Logger::Error(entry.error + "\n" + process.Output());
    } else if (!Syngine::ShaderManager::LoadMaterialMetadataForEditor(
                   PathText(tempDir / "meta.xml"),
                   shaderName,
                   entry.metadata)) {
        entry.error = "Cannot read generated shader metadata: " + shaderName;
    } else {
        entry.success = true;
    }

    std::error_code cleanupError;
    fs::remove(tempDir / "meta.xml", cleanupError);
    if (cleanupError)
        Syngine::Logger::Error("Cannot remove temporary shader metadata: " +
                               cleanupError.message());
    cleanupError.clear();
    fs::remove(tempDir, cleanupError);
    if (cleanupError)
        Syngine::Logger::Error("Cannot remove temporary shader directory: " +
                               cleanupError.message());

    const auto it =
        shaderMetadataCache.insert_or_assign(vertex, std::move(entry)).first;
    if (it->second.success) metadata = it->second.metadata;
    error = it->second.error;
    return it->second.success;
}

void AssetWindow::BuildFileTree(scl::path   projectPath,
                                std::string projectName) {
    shaderMetadataCache.clear();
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
            AssetType type =
                vfsFile.endswith(".glb") ? AssetType::MODEL
                : vfsFile.endswith(".bin") || vfsFile.endswith(".bgsl")
                    ? AssetType::SHADER
                : vfsFile.endswith(".png")     ? AssetType::TEXTURE
                : vfsFile.endswith(".mat")     ? AssetType::MATERIAL
                : vfsFile.endswith(".matinst") ? AssetType::MATERIAL_INSTANCE
                : vfsFile.endswith(".scene")   ? AssetType::SCENE
                : vfsFile.endswith(".lua") || vfsFile.endswith(".h") ||
                        vfsFile.endswith(".hh") || vfsFile.endswith(".hpp") ||
                        vfsFile.endswith(".hxx") || vfsFile.endswith(".c") ||
                        vfsFile.endswith(".cc") || vfsFile.endswith(".cpp") ||
                        vfsFile.endswith(".cxx") || vfsFile.endswith(".inl")
                    ? AssetType::SCRIPT
                    : AssetType::UNKNOWN;
            const std::string stem =
                PathText(std::filesystem::path(fileName).stem());
            const bool isGame = projectFile != projectAssets.end() ||
                                gameFile != gameFiles.end();
            scl::path         diskFile = projectFile != projectAssets.end()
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

    std::unordered_map<std::string, size_t> shaders;
    std::vector<AssetInfo>                  displayAssets;
    for (auto& asset : allAssets) {
        ShaderComponent component;
        if (!ParseShaderComponent(asset.path.diskPath, component)) {
            displayAssets.push_back(std::move(asset));
            continue;
        }
        const std::string key =
            component.directory + "/" + component.name + ".frag.bgsl";
        const auto existing = shaders.find(key);
        if (existing == shaders.end()) {
            asset.shaderFiles.push_back(asset.path.absoluteDiskPath);
            asset.path.diskPath = key;
            asset.displayName   = component.name;
            asset.type          = AssetType::SHADER;
            asset.thumbnail     = IconManager::GetIcon("assets/shader");
            shaders.emplace(key, displayAssets.size());
            displayAssets.push_back(std::move(asset));
        } else {
            auto& shader = displayAssets[existing->second];
            shader.shaderFiles.push_back(asset.path.absoluteDiskPath);
            shader.sizeDisk += asset.sizeDisk;
            shader.sizeVFS += asset.sizeVFS;
            if (component.suffix == ".frag.bgsl") {
                shader.path.absoluteDiskPath = asset.path.absoluteDiskPath;
                shader.path.pathInBundle     = asset.path.pathInBundle;
                shader.path.bundlePath       = asset.path.bundlePath;
            }
        }
    }
    allAssets = std::move(displayAssets);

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
            const auto text     = relative.string();
            const auto parts    = scl::path((rootName + "/" +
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

    const auto hideEmptyVarying = [&](auto&&          self,
                                      AssetDirectory* directory) -> void {
        for (auto& child : directory->children) self(self, child.get());
        std::erase_if(directory->children, [](const auto& child) {
            return child->name == "varying" && child->assets.empty() &&
                   child->children.empty();
        });
    };
    hideEmptyVarying(hideEmptyVarying, g_rootDirectory.get());

    bool favoritesChanged = false;
    for (auto& favorite : g_favorites) {
        if (favorite.isDirectory) continue;
        ShaderComponent component;
        if (ParseShaderComponent(favorite.relativePath, component)) {
            const std::string key =
                component.directory + "/" + component.name + ".frag.bgsl";
            if (shaders.find(key) != shaders.end() &&
                favorite.relativePath != key) {
                favorite.relativePath = key;
                favoritesChanged      = true;
            }
        }
        const auto* asset = FindAssetByDiskPath(favorite.relativePath);
        if (asset && favorite.displayName != asset->displayName) {
            favorite.displayName = asset->displayName;
            favoritesChanged     = true;
        }
    }
    if (favoritesChanged) {
        std::unordered_set<std::string> paths;
        std::erase_if(g_favorites, [&](const FavoriteEntry& favorite) {
            return !paths.insert(favorite.relativePath).second;
        });
        if (g_onFavoritesChanged) g_onFavoritesChanged();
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
    const std::string currentPath =
        m_currentDirectory ? m_currentDirectory->relativePath : "";
    m_selectedAsset = nullptr;
    _DestroyThumbnails(g_rootDirectory.get());
    g_rootDirectory = std::make_unique<AssetDirectory>(AssetDirectory{
        .name = "Assets", .children = {}, .assets = {}, .parent = nullptr });
    BuildFileTree(m_projectRoot, m_projectName);
    if (!currentPath.empty()) {
        if (const auto* directory = FindDirectoryByRelativePath(currentPath)) {
            m_currentDirectory = const_cast<AssetDirectory*>(directory);
            m_directoryHistory = { m_currentDirectory };
            m_historyIndex     = 0;
        }
    }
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

void AssetWindow::RequestDelete(const std::string&              absolutePath,
                                bool                            isDirectory,
                                const std::string&              label,
                                const std::vector<std::string>& files) {
    if (absolutePath.empty()) {
        return;
    }
    m_hasPendingDeletion       = true;
    m_pendingDeleteIsDirectory = isDirectory;
    m_pendingDeletePath        = absolutePath;
    m_pendingDeleteLabel       = label;
    m_pendingDeleteFiles       = files;
}

void AssetWindow::RequestDeleteConfirmation(
    const std::string&              absolutePath,
    bool                            isDirectory,
    const std::string&              label,
    const std::vector<std::string>& files) {
    if (absolutePath.empty()) {
        return;
    }
    m_confirmDeleteIsDirectory = isDirectory;
    m_confirmDeletePath        = absolutePath;
    m_confirmDeleteLabel       = label;
    m_confirmDeleteFiles       = files;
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
        if (!m_confirmDeleteFiles.empty())
            ImGui::TextUnformatted("All shader source files will be deleted.");
        ImGui::Separator();

        if (ImGui::Button("Delete", ImVec2(120, 0))) {
            RequestDelete(m_confirmDeletePath,
                          m_confirmDeleteIsDirectory,
                          m_confirmDeleteLabel,
                          m_confirmDeleteFiles);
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
    std::string failedPath = m_pendingDeletePath;
    if (!m_pendingDeleteFiles.empty()) {
        for (const auto& file : m_pendingDeleteFiles) {
            failedPath = file;
            if (!std::filesystem::remove(std::filesystem::path(file))) {
                Syngine::Logger::Info("Failed to delete " + failedPath, true);
                break;
            }
        }
    } else if (m_pendingDeleteIsDirectory) {
        if (!std::filesystem::remove_all(m_pendingDeletePath)) {
            Syngine::Logger::LogF(Syngine::LogLevel::ERR,
                                  true,
                                  "Failed to delete %s",
                                  m_pendingDeletePath.c_str());
        }
    } else {
        if (!std::filesystem::remove(m_pendingDeletePath)) {
            Syngine::Logger::LogF(Syngine::LogLevel::ERR,
                                  true,
                                  "Failed to delete %s",
                                  m_pendingDeletePath.c_str());
        } else {
            Syngine::Logger::Info("Deleted " + m_pendingDeleteLabel, true);
            m_selectedAsset = nullptr;
            RebuildTree();
        }
    }
    RebuildTree();

    m_hasPendingDeletion = false;
    m_pendingDeletePath.clear();
    m_pendingDeleteLabel.clear();
    m_pendingDeleteFiles.clear();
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

void AssetWindow::RequestAssetAction(AssetAction        action,
                                     const std::string& path,
                                     const std::string& name,
                                     const std::string& relativePath,
                                     bool               isDirectory) {
    m_assetAction        = action;
    m_actionPath         = path;
    m_actionRelativePath = relativePath;
    m_actionIsDirectory  = isDirectory;
    m_actionError.clear();
    m_actionName    = name;
    m_openNamePopup = action != AssetAction::Folder;
    if (action == AssetAction::Material) {
        m_availableShaders.clear();
        CollectShaders(g_rootDirectory.get(), m_availableShaders);
        std::sort(m_availableShaders.begin(), m_availableShaders.end());
        m_availableShaders.erase(
            std::unique(m_availableShaders.begin(), m_availableShaders.end()),
            m_availableShaders.end());
        const auto defaultShader = std::find(m_availableShaders.begin(),
                                             m_availableShaders.end(),
                                             "default_pbr");
        m_actionShader =
            defaultShader != m_availableShaders.end() ? *defaultShader
            : m_availableShaders.empty()              ? ""
                                         : m_availableShaders.front();
    }
}

void AssetWindow::RequestMaterialInstance(const AssetInfo& material) {
    const std::filesystem::path directory =
        material.source == AssetSource::GAME
            ? std::filesystem::path(material.path.absoluteDiskPath)
                  .parent_path()
            : std::filesystem::path(m_projectRoot.cstr()) / "assets";
    RequestAssetAction(AssetAction::MaterialInstance,
                       PathText(directory),
                       material.displayName + " Instance");
    m_actionMasterMaterial = material.path.absoluteDiskPath;
}

bool AssetWindow::ProcessAssetAction() {
    namespace fs    = std::filesystem;
    const auto fail = [](const std::string& message) {
        m_actionError = message;
        Syngine::Logger::Error(message);
        return false;
    };

    const std::string name = m_actionName;
    if (!ValidAssetName(name))
        return fail("Enter a valid file or folder name.");

    const fs::path  source = fs::path(m_actionPath);
    std::error_code ec;
    if (m_assetAction == AssetAction::RenameShader) {
        ShaderComponent original;
        if (m_actionShaderFiles.empty() ||
            !ParseShaderComponent(m_actionShaderFiles.front(), original))
            return fail("Cannot identify the shader source files.");
        if (name == original.name) return true;

        const fs::path directory = fs::path(original.directory);
        std::vector<std::pair<fs::path, fs::path>> renames;
        for (const auto& file : m_actionShaderFiles) {
            ShaderComponent component;
            if (!ParseShaderComponent(file, component) ||
                component.directory != original.directory ||
                component.name != original.name)
                return fail("The shader source files do not match.");
            const fs::path oldPath = fs::path(file);
            renames.push_back(
                { oldPath,
                  oldPath.parent_path() / fs::path(name + component.suffix) });
        }

        for (const char* suffix :
             { ".frag.bgsl", ".vert.bgsl", ".vary.bgsl" }) {
            const fs::path parent = std::strcmp(suffix, ".vary.bgsl") == 0
                                        ? directory / "varying"
                                        : directory;
            const fs::path target = parent / fs::path(name + suffix);
            const auto     status = fs::symlink_status(target, ec);
            if (ec == std::errc::no_such_file_or_directory) {
                ec.clear();
                continue;
            }
            if (ec)
                return fail("Cannot check shader destination: " + ec.message());
            if (!fs::exists(status)) continue;
            bool sameFile = false;
#ifdef _WIN32
            std::string oldName = original.name;
            std::string newName = name;
            const auto  lower   = [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            };
            std::transform(
                oldName.begin(), oldName.end(), oldName.begin(), lower);
            std::transform(
                newName.begin(), newName.end(), newName.begin(), lower);
            if (oldName == newName && !fs::is_symlink(status)) {
                for (const auto& [oldPath, newPath] : renames) {
                    if (newPath == target &&
                        fs::equivalent(oldPath, target, ec)) {
                        sameFile = true;
                        break;
                    }
                    if (ec)
                        return fail("Cannot check shader destination: " +
                                    ec.message());
                }
            }
#endif
            if (!sameFile)
                return fail("A shader file with that name already exists.");
        }
        size_t renamed = 0;
        for (; renamed < renames.size(); ++renamed) {
            fs::rename(renames[renamed].first, renames[renamed].second, ec);
            if (ec) {
                const std::string error = ec.message();
                while (renamed > 0) {
                    --renamed;
                    std::error_code rollbackError;
                    fs::rename(renames[renamed].second,
                               renames[renamed].first,
                               rollbackError);
                    if (rollbackError)
                        Syngine::Logger::Error(
                            "Could not restore shader file " +
                            PathText(renames[renamed].first) + ": " +
                            rollbackError.message());
                }
                RebuildTree();
                return fail("Cannot rename shader: " + error);
            }
        }
        const size_t      separator = m_actionRelativePath.find_last_of("/\\");
        const std::string newRelative =
            (separator == std::string::npos
                 ? ""
                 : m_actionRelativePath.substr(0, separator + 1)) +
            name + ".frag.bgsl";
        bool favoritesChanged = false;
        for (auto& favorite : g_favorites) {
            if (favorite.relativePath == m_actionRelativePath) {
                favorite.relativePath = newRelative;
                favorite.displayName  = name;
                favoritesChanged      = true;
            }
        }
        if (favoritesChanged && g_onFavoritesChanged) g_onFavoritesChanged();
        RebuildTree();
        return true;
    }
    if (m_assetAction == AssetAction::Rename) {
        const std::string filename =
            name + (m_actionIsDirectory ? "" : PathText(source.extension()));
        const fs::path destination = source.parent_path() / fs::path(filename);
        if (source == destination) return true;
        const bool destinationExists = fs::exists(destination, ec);
        if (ec) return fail("Cannot check destination: " + ec.message());
        if (destinationExists) {
#ifdef _WIN32
            std::string oldName = PathText(source.filename());
            std::string newName = filename;
            const auto  lower   = [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            };
            std::transform(
                oldName.begin(), oldName.end(), oldName.begin(), lower);
            std::transform(
                newName.begin(), newName.end(), newName.begin(), lower);
            if (oldName != newName ||
                !fs::equivalent(source, destination, ec) || ec)
#endif
                return fail(ec ? "Cannot check destination: " + ec.message()
                               : "An item with that name already exists.");
        }
        fs::rename(source, destination, ec);
        if (ec) return fail("Cannot rename item: " + ec.message());

        const size_t      separator = m_actionRelativePath.find_last_of("/\\");
        const std::string newRelative =
            (separator == std::string::npos
                 ? ""
                 : m_actionRelativePath.substr(0, separator + 1)) +
            filename;

        // rename mightve affected favorites and current directory paths,
        // update them accordingly
        bool favoritesChanged = false;
        for (auto& favorite : g_favorites) {
            const auto& old = m_actionRelativePath;
            if (favorite.relativePath == old ||
                (m_actionIsDirectory &&
                 favorite.relativePath.size() > old.size() &&
                 favorite.relativePath.compare(0, old.size(), old) == 0 &&
                 favorite.relativePath[old.size()] == '/')) {
                if (favorite.relativePath == old) favorite.displayName = name;
                favorite.relativePath =
                    newRelative + favorite.relativePath.substr(old.size());
                favoritesChanged = true;
            }
        }

        if (favoritesChanged && g_onFavoritesChanged) g_onFavoritesChanged();
        std::string currentPath =
            m_currentDirectory ? m_currentDirectory->relativePath : "";
        if (m_actionIsDirectory &&
            (currentPath == m_actionRelativePath ||
             (currentPath.size() > m_actionRelativePath.size() &&
              currentPath.compare(
                  0, m_actionRelativePath.size(), m_actionRelativePath) == 0 &&
              currentPath[m_actionRelativePath.size()] == '/')))
            currentPath =
                newRelative + currentPath.substr(m_actionRelativePath.size());
        if (g_onPathRenamed)
            g_onPathRenamed(m_actionPath, PathText(destination));

        // Rebuild the asset tree and restore the current directory if it
        // still exists.
        RebuildTree();
        if (const auto* directory = FindDirectoryByRelativePath(currentPath)) {
            m_currentDirectory = const_cast<AssetDirectory*>(directory);
            m_directoryHistory = { m_currentDirectory };
            m_historyIndex     = 0;
        }
        return true;
    }

    // Create a new folder or scene if it doesn't already exist, handling
    // naming conflicts.
    fs::path destination = source / fs::path(name);
    std::vector<std::pair<std::string, bool>> createdPaths;
    if (m_assetAction == AssetAction::Folder) {
        for (unsigned int suffix = 1; fs::exists(destination, ec) && !ec;
             ++suffix) {
            destination =
                source / fs::path(name + " " + std::to_string(suffix));
        }

        if (ec) return fail("Cannot check folder: " + ec.message());

        const scl::path folder(PathText(destination));
        if (!scl::path::mkdir(folder) || !fs::is_directory(destination, ec) ||
            ec) {
            return fail("Cannot create folder: " + PathText(destination));
        }
        createdPaths.push_back({ PathText(destination), true });

    } else if (m_assetAction == AssetAction::Scene) {
        if (destination.extension() != ".scene") destination += ".scene";
        if (fs::exists(destination, ec) || ec)
            return fail(ec ? "Cannot check scene: " + ec.message()
                           : "A scene with that name already exists.");
        if (!g_onCreateScene) return fail("Scene creation is unavailable.");
        g_onCreateScene(PathText(destination));
        return true;

    } else {
        // Create file
        std::vector<std::pair<fs::path, std::string>> files;
        fs::path                                      createdVarying;
        if (m_assetAction == AssetAction::Shader) {
            const fs::path varying = source / "varying";
            if (fs::exists(varying, ec)) {
                if (!fs::is_directory(varying, ec) || ec)
                    return fail("The varying path is not a directory.");
            } else {
                if (ec)
                    return fail("Cannot check varying folder: " + ec.message());
                const scl::path folder(PathText(varying));
                if (!scl::path::mkdir(folder) ||
                    !fs::is_directory(varying, ec) || ec)
                    return fail("Cannot create varying folder: " +
                                PathText(varying));
                createdVarying = varying;
            }
            files = { { source / fs::path(name + ".frag.bgsl"),
                        "#include <bgfx_shader.sh>\n\nvoid main() {\n"
                        "    gl_FragColor = vec4(1.0, 1.0, 1.0, 1.0);\n}\n" },
                      { source / fs::path(name + ".vert.bgsl"),
                        "$input a_position\n#include <bgfx_shader.sh>\n\n"
                        "void main() {\n"
                        "    gl_Position = mul(u_modelViewProj, "
                        "vec4(a_position, 1.0));\n}\n" },
                      { varying / fs::path(name + ".vary.bgsl"),
                        "vec3 a_position : POSITION;\n" } };
        } else if (m_assetAction == AssetAction::MaterialInstance) {
            if (destination.extension() != ".matinst")
                destination += ".matinst";
            if (fs::exists(destination, ec) || ec)
                return fail(ec ? "Cannot check material instance: " +
                                     ec.message()
                               : "A material instance with that name already "
                                 "exists.");
            const fs::path master = fs::absolute(m_actionMasterMaterial, ec);
            if (ec)
                return fail("Cannot resolve master material: " + ec.message());
            if (!fs::is_regular_file(master, ec) || ec)
                return fail(ec ? "Cannot read master material: " + ec.message()
                               : "The master material no longer exists.");
            scl::xml::XmlDocument masterDocument;
            if (!masterDocument.load_file(PathText(master).c_str()) ||
                masterDocument.tag() != "Material" ||
                !masterDocument.find_attr("Version") ||
                masterDocument.find_attr("Version")->data() != "1.0")
                return fail("The master material is invalid or unsupported.");
            const fs::path instanceDir = fs::absolute(source, ec);
            if (ec)
                return fail("Cannot resolve instance directory: " +
                            ec.message());
            const fs::path relativeMaster =
                master.lexically_relative(instanceDir);
            if (relativeMaster.empty())
                return fail(
                    "Cannot make a relative path to the master material.");
            MaterialInstanceAsset instance;
            instance.master = relativeMaster.generic_string();
            scl::stream output;
            if (!instance.Write(output))
                return fail("Cannot serialize material instance.");
            files.push_back(
                { destination,
                  std::string(static_cast<const char*>(output.data()),
                              static_cast<size_t>(output.tell())) });
        } else if (m_assetAction == AssetAction::Material) {
            if (m_actionShader.empty())
                return fail("No shaders are available for this material.");
            if (destination.extension() != ".mat") destination += ".mat";
            const std::string materialName = PathText(destination.stem());
            scl::stream       output;
            if (Syngine::ShaderManager::GetIfReady(m_actionShader)) {
                if (!Syngine::MaterialManager::SerializeNewMaterial(
                        materialName, m_actionShader, output))
                    return fail(
                        "Cannot create material; check the log for details.");
            } else {
                std::string                     error;
                Syngine::ShaderMaterialMetadata metadata;
                if (!LoadShaderMetadata(m_actionShader, metadata, error, true))
                    return fail(error + ". Check the log for details.");
                if (!Syngine::MaterialManager::SerializeNewMaterialForEditor(
                        materialName, m_actionShader, metadata, output))
                    return fail(
                        "Cannot create material; check the log for details.");
            }
            files.push_back(
                { destination,
                  std::string(static_cast<const char*>(output.data()),
                              static_cast<size_t>(output.tell())) });
        } else {
            const char* extension =
                m_assetAction == AssetAction::Header           ? ".hpp"
                : m_assetAction == AssetAction::Implementation ? ".cpp"
                : m_assetAction == AssetAction::Lua            ? ".lua"
                                                               : ".inl";
            if (destination.extension() != extension) destination += extension;
            files.push_back({ destination, "" });
        }
        std::vector<std::string> created;
        for (const auto& [path, contents] : files) {
            std::string error;
            if (!WriteNewFile(PathText(path), contents.c_str(), error)) {
                for (const auto& file : created) {
                    if (!SDL_RemovePath(file.c_str()))
                        Syngine::Logger::Error("Could not remove " + file +
                                               ": " + SDL_GetError());
                }
                if (!createdVarying.empty() &&
                    !SDL_RemovePath(PathText(createdVarying).c_str()))
                    Syngine::Logger::Error("Could not remove varying folder: " +
                                           std::string(SDL_GetError()));
                return fail(error);
            }
            created.push_back(PathText(path));
        }
        if (!createdVarying.empty())
            createdPaths.push_back({ PathText(createdVarying), true });
        for (const auto& file : created)
            createdPaths.push_back({ file, false });
    }
    if (!History::RecordAssetCreation(createdPaths))
        return fail(
            "The asset was created, but could not be added to history.");
    RebuildTree();
    if (m_assetAction == AssetAction::MaterialInstance) {
        const auto selectCreated = [&](auto&&          self,
                                       AssetDirectory* directory) -> bool {
            for (auto& asset : directory->assets) {
                if (fs::path(asset.path.absoluteDiskPath).lexically_normal() ==
                    destination.lexically_normal()) {
                    SetCurrentShownDirectory(directory);
                    m_selectedAsset = &asset;
                    return true;
                }
            }
            for (auto& child : directory->children) {
                if (self(self, child.get())) return true;
            }
            return false;
        };
        if (!selectCreated(selectCreated, g_rootDirectory.get()))
            Syngine::Logger::Warn(
                "Created material instance is not in the asset tree: " +
                PathText(destination));
    }
    return true;
}

void AssetWindow::DrawAssetNamePopup() {
    if (m_assetAction == AssetAction::Folder) {
        if (!ProcessAssetAction()) {
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR,
                                     "Create folder",
                                     m_actionError.c_str(),
                                     Syngine::Window::_GetSDLWindow());
        }
        m_assetAction = AssetAction::None;
    }
    if (m_openNamePopup) {
        ImGui::OpenPopup("Asset name");
        m_openNamePopup = false;
    }
    if (ImGui::BeginPopupModal(
            "Asset name", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        std::vector<char> buf(std::max<size_t>(128, m_actionName.size() + 1),
                              '\0');
        std::copy(m_actionName.begin(), m_actionName.end(), buf.begin());
        if (ImGui::InputText("Name", buf.data(), buf.size()))
            m_actionName = buf.data();
        if (m_assetAction == AssetAction::Material) {
            if (ImGui::BeginCombo("Shader",
                                  m_actionShader.empty()
                                      ? "No shaders found"
                                      : m_actionShader.c_str())) {
                for (const auto& shader : m_availableShaders) {
                    const bool selected = shader == m_actionShader;
                    if (ImGui::Selectable(shader.c_str(), selected))
                        m_actionShader = shader;
                    if (selected) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
        }
        if (!m_actionError.empty())
            ImGui::TextWrapped("%s", m_actionError.c_str());
        if (ImGui::Button(m_assetAction == AssetAction::Rename ||
                                  m_assetAction == AssetAction::RenameShader
                              ? "Rename"
                              : "Create") &&
            ProcessAssetAction()) {
            m_assetAction = AssetAction::None;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) {
            m_assetAction = AssetAction::None;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

void AssetWindow::DrawNewAssetMenuItems(const AssetDirectory* targetDirectory) {
    const std::string directory = GetDirectoryAbsolutePath(targetDirectory);
    if (ImGui::MenuItem("Folder")) {
        RequestAssetAction(AssetAction::Folder, directory, "New Folder");
    }
    if (ImGui::MenuItem("Shader")) {
        RequestAssetAction(AssetAction::Shader, directory, "NewShader");
    }
    if (ImGui::MenuItem("Material")) {
        RequestAssetAction(AssetAction::Material, directory, "New Material");
    }
    if (ImGui::MenuItem("Scene")) {
        RequestAssetAction(AssetAction::Scene, directory, "New Scene");
    }
    if (ImGui::BeginMenu("Script")) {
        if (ImGui::MenuItem("C++ Header"))
            RequestAssetAction(AssetAction::Header, directory, "New Script");
        if (ImGui::MenuItem("C++ Impl"))
            RequestAssetAction(
                AssetAction::Implementation, directory, "New Script");
        if (ImGui::MenuItem("C++ Inline"))
            RequestAssetAction(AssetAction::Inline, directory, "New Script");
        if (ImGui::MenuItem("Lua"))
            RequestAssetAction(AssetAction::Lua, directory, "New Script");
        ImGui::EndMenu();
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
    ImGui::PushID(asset.isDirectory ? targetDir->relativePath.c_str()
                                    : asset.path.diskPath.c_str());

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
        if (asset.isDirectory)
            SetCurrentShownDirectory(targetDir);
        else if (asset.type != AssetType::SHADER && g_onOpenAsset)
            g_onOpenAsset(asset);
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
            if (ImGui::MenuItem("Rename"))
                RequestAssetAction(AssetAction::Rename,
                                   GetDirectoryAbsolutePath(targetDir),
                                   targetDir->name,
                                   targetDir->relativePath,
                                   true);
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
            if (asset.type == AssetType::SHADER && !asset.shaderFiles.empty()) {
                if (ImGui::BeginMenu("Open")) {
                    for (const auto& [label, suffix] :
                         { std::pair{ "Vertex", ".vert.bgsl" },
                           std::pair{ "Fragment", ".frag.bgsl" },
                           std::pair{ "Varying", ".vary.bgsl" } }) {
                        const auto* file = asset.FindShaderFile(suffix);
                        if (ImGui::MenuItem(label,
                                            nullptr,
                                            false,
                                            file && g_onOpenTextFile))
                            g_onOpenTextFile(*file);
                    }
                    ImGui::EndMenu();
                }
            } else if (ImGui::MenuItem("Open",
                                       nullptr,
                                       false,
                                       static_cast<bool>(g_onOpenAsset))) {
                g_onOpenAsset(asset);
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Rename")) {
                RequestAssetAction(asset.shaderFiles.empty()
                                       ? AssetAction::Rename
                                       : AssetAction::RenameShader,
                                   asset.path.absoluteDiskPath,
                                   asset.displayName,
                                   asset.path.diskPath);
                m_actionShaderFiles = asset.shaderFiles;
            }
            if (ImGui::MenuItem(IsFavorited(asset.path.diskPath)
                                    ? "Remove from Favorites"
                                    : "Add to Favorites")) {
                ToggleFavorite(asset.path.diskPath, asset.displayName, false);
            }
            if (ImGui::MenuItem("Delete")) {
                RequestDeleteConfirmation(asset.path.absoluteDiskPath,
                                          false,
                                          asset.displayName,
                                          asset.shaderFiles);
            }
            if (ImGui::MenuItem("Show in File Browser")) {
                ShowInFileBrowser(asset.path.absoluteDiskPath);
            }
        }

        ImGui::Separator();
        if (ImGui::BeginMenu("New Asset")) {
            const size_t separator = asset.path.diskPath.find_last_of("/\\");
            const AssetDirectory* newAssetTarget =
                asset.isDirectory ? targetDir
                : separator == std::string::npos
                    ? m_currentDirectory
                    : FindDirectoryByRelativePath(
                          asset.path.diskPath.substr(0, separator));
            if (!newAssetTarget) newAssetTarget = m_currentDirectory;
            DrawNewAssetMenuItems(newAssetTarget);
            ImGui::EndMenu();
        }

        ImGui::EndPopup();
    }
    ImGui::PopID();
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
    DrawAssetNamePopup();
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
        if (!ContainsInsensitive(asset.displayName, searchText) &&
            (!asset.shaderFiles.empty() ||
             !ContainsInsensitive(
                 PathText(
                     std::filesystem::path(asset.path.diskPath).filename()),
                 searchText))) {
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
    return Syngine::LoadTextureFromFile(pathInBundle.cstr());
#endif
}

} // namespace SynEditor
