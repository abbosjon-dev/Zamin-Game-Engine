#include "Zamin/Scene/WorldStreaming.h"
#include "Zamin/Core/JsonParse.h"
#include "Zamin/Scene/SceneManager.h"
#include "Zamin/Scene/Entity.h"
#include "Zamin/AI/NavMosaic.h"
#include "Zamin/Scene/WorldCheckpoint.h"
#include "Zamin/Scene/WorldCheckpointWriter.h"
#include "Zamin/Scene/SceneSerializerJson.h"
#include "Zamin/Core/ThreadClock.h"
#include "Zamin/Project/Project.h"
#include "Zamin/Asset/AssetImporter.h"
#include "Zamin/Renderer/Texture.h"
#include "Zamin/Scripting/EventBus.h"
#include "Zamin/Utils/FileSystem.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <deque>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <limits>
#include <set>
#include <thread>
#include <atomic>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>

namespace Zamin {
    namespace {
        using Clock = std::chrono::steady_clock;
        using json = nlohmann::json;
        double Elapsed(Clock::time_point start) { return std::chrono::duration<double, std::milli>(Clock::now() - start).count(); }
        json PolicyJSON(const WorldStreaming::Policy& p)
        {
            json links = json::array();
            for (const auto& l : p.NavigationLinks)
                links.push_back({ { "ID", l.ID }, { "From", { l.From.x, l.From.y } }, { "To", { l.To.x, l.To.y } }, { "Cost", l.Cost }, { "Bidirectional", l.Bidirectional }, { "Enabled", l.Enabled } });
            return { { "AsyncNavigation", p.AsyncNavigation }, { "NavigationQueryWorkers", p.NavigationQueryWorkers }, { "NavigationQueryCapacity", p.NavigationQueryCapacity }, { "NavigationQueryStarts", p.NavigationQueryStarts }, { "NavigationQueryResults", p.NavigationQueryResults }, { "NavigationLinks", links }, { "LoadRadius", p.LoadRadius }, { "UnloadRadius", p.UnloadRadius }, { "MainThreadMilliseconds", p.MainThreadMilliseconds }, { "AxisMask", p.AxisMask }, { "Layers", p.Layers }, { "MaxResidentCells", p.MaxResidentCells }, { "MaxResidentEntities", p.MaxResidentEntities }, { "MaxEntitiesPerCell", p.MaxEntitiesPerCell }, { "MaxBuildingCells", p.MaxBuildingCells }, { "MaxActivationsPerFrame", p.MaxActivationsPerFrame }, { "MaxUnloadsPerFrame", p.MaxUnloadsPerFrame }, { "MaxResolveEntitiesPerFrame", p.MaxResolveEntitiesPerFrame }, { "DeclaredCPUBytes", p.DeclaredCPUBytes }, { "DeclaredGPUBytes", p.DeclaredGPUBytes }, { "ObservedRSSLimitBytes", p.ObservedRSSLimitBytes }, { "RequestedGPULimitBytes", p.RequestedGPULimitBytes }, { "PressureResumeRatio", p.PressureResumeRatio }, { "EvictOnPressure", p.EvictOnPressure }, { "PressureCooldownFrames", p.PressureCooldownFrames }, { "CacheEntriesPerKind", p.CacheEntriesPerKind }, { "MaxCacheEvictionsPerFrame", p.MaxCacheEvictionsPerFrame }, { "AssetStreaming", p.AssetStreaming }, { "MaxAssetFilesPerCell", p.MaxAssetFilesPerCell }, { "MaxAssetUploadsPerFrame", p.MaxAssetUploadsPerFrame }, { "MaxAssetFileBytes", p.MaxAssetFileBytes }, { "MaxAssetBytesPerCell", p.MaxAssetBytesPerCell }, { "MaxStagedAssetBytes", p.MaxStagedAssetBytes }, { "MaxAssetUploadBytesPerFrame", p.MaxAssetUploadBytesPerFrame }, { "MaxAssetReleaseBytesPerFrame", p.MaxAssetReleaseBytesPerFrame }, { "NavigationMode", p.NavigationMode }, { "NavigationMaxCells", p.NavigationMaxCells },
                     { "ViewDirectionWeight", p.ViewDirectionWeight }, { "AlwaysLoadedLayers", p.AlwaysLoadedLayers }, { "PersistCellState", p.PersistCellState },
                     { "MeasuredBudgets", p.MeasuredBudgets }, { "MaxSources", p.MaxSources },
                     { "HLODDistance", p.HLODDistance }, { "HLODFadeSeconds", p.HLODFadeSeconds }, { "HLODMaxResidentBytes", p.HLODMaxResidentBytes },
                     { "HLODMaxUploadsPerFrame", p.HLODMaxUploadsPerFrame }, { "HLODMaxTriangles", p.HLODMaxTriangles }, { "HLODClusterSize", p.HLODClusterSize },
                     { "FloatingOriginDistance", p.FloatingOriginDistance } };
        }
        bool ReadPolicy(const json& j, WorldStreaming::Policy& p, std::string& error)
        {
            if (!j.is_object())
            {
                error = "Streaming must be an object";
                return false;
            }
            auto read = [&](const char* name, auto& value) {
                if (!j.contains(name)) return;
                using T = std::decay_t<decltype(value)>;
                const auto& v = j.at(name);
                if constexpr (std::is_integral_v<T>)
                {
                    if (!v.is_number_unsigned() || v.get<uint64_t>() > std::numeric_limits<T>::max()) throw std::runtime_error("Invalid streaming integer");
                }
                else if (!v.is_number()) throw std::runtime_error("Invalid streaming number");
                value = v.get<T>();
            };
            read("LoadRadius", p.LoadRadius);
            read("UnloadRadius", p.UnloadRadius);
            read("MainThreadMilliseconds", p.MainThreadMilliseconds);
            read("AxisMask", p.AxisMask);
            read("MaxResidentCells", p.MaxResidentCells);
            read("MaxResidentEntities", p.MaxResidentEntities);
            read("MaxEntitiesPerCell", p.MaxEntitiesPerCell);
            read("MaxBuildingCells", p.MaxBuildingCells);
            read("MaxActivationsPerFrame", p.MaxActivationsPerFrame);
            read("MaxUnloadsPerFrame", p.MaxUnloadsPerFrame);
            read("MaxResolveEntitiesPerFrame", p.MaxResolveEntitiesPerFrame);
            read("DeclaredCPUBytes", p.DeclaredCPUBytes);
            read("DeclaredGPUBytes", p.DeclaredGPUBytes);
            read("ObservedRSSLimitBytes", p.ObservedRSSLimitBytes);
            read("RequestedGPULimitBytes", p.RequestedGPULimitBytes);
            read("PressureResumeRatio", p.PressureResumeRatio);
            read("CacheEntriesPerKind", p.CacheEntriesPerKind);
            read("NavigationMode", p.NavigationMode);
            read("NavigationMaxCells", p.NavigationMaxCells);
            read("NavigationQueryWorkers", p.NavigationQueryWorkers);
            read("NavigationQueryCapacity", p.NavigationQueryCapacity);
            read("NavigationQueryStarts", p.NavigationQueryStarts);
            read("NavigationQueryResults", p.NavigationQueryResults);
            if (j.contains("AsyncNavigation")) p.AsyncNavigation = j.at("AsyncNavigation").get<bool>();
            read("MaxCacheEvictionsPerFrame", p.MaxCacheEvictionsPerFrame);
            auto flag = [&](const char* name, bool& value) {
                if (!j.contains(name)) return;
                if (!j.at(name).is_boolean()) throw std::runtime_error("Invalid streaming flag");
                value = j.at(name).get<bool>();
            };
            flag("AssetStreaming", p.AssetStreaming);
            flag("EvictOnPressure", p.EvictOnPressure);
            read("PressureCooldownFrames", p.PressureCooldownFrames);
            read("MaxAssetFilesPerCell", p.MaxAssetFilesPerCell);
            read("MaxAssetUploadsPerFrame", p.MaxAssetUploadsPerFrame);
            read("MaxAssetFileBytes", p.MaxAssetFileBytes);
            read("MaxAssetBytesPerCell", p.MaxAssetBytesPerCell);
            read("MaxStagedAssetBytes", p.MaxStagedAssetBytes);
            read("MaxAssetUploadBytesPerFrame", p.MaxAssetUploadBytesPerFrame);
            read("MaxAssetReleaseBytesPerFrame", p.MaxAssetReleaseBytesPerFrame);
            if (j.contains("NavigationLinks"))
            {
                const auto& links = j.at("NavigationLinks");
                if (!links.is_array() || links.size() > 4096) throw std::runtime_error("Invalid navigation links");
                p.NavigationLinks.clear();
                for (const auto& item : links)
                {
                    if (!item.at("ID").is_number_unsigned() || !item.at("From").is_array() || item.at("From").size() != 2 ||
                        !item.at("To").is_array() || item.at("To").size() != 2 || !item.at("Cost").is_number() ||
                        !item.at("Bidirectional").is_boolean() || !item.at("Enabled").is_boolean()) throw std::runtime_error("Invalid navigation link fields");
                    p.NavigationLinks.push_back({ item.at("ID").get<uint64_t>(), { item.at("From")[0].get<float>(), item.at("From")[1].get<float>() }, { item.at("To")[0].get<float>(), item.at("To")[1].get<float>() }, item.at("Cost").get<float>(), item.at("Bidirectional").get<bool>(), item.at("Enabled").get<bool>() });
                }
            }
            if (j.contains("Layers")) p.Layers = j.at("Layers").get<std::vector<std::string>>();
            // World partition v2 (definition version 2; absent in version 1 files: off).
            read("ViewDirectionWeight", p.ViewDirectionWeight);
            read("MaxSources", p.MaxSources);
            flag("PersistCellState", p.PersistCellState);
            flag("MeasuredBudgets", p.MeasuredBudgets);
            if (j.contains("AlwaysLoadedLayers")) p.AlwaysLoadedLayers = j.at("AlwaysLoadedLayers").get<std::vector<std::string>>();
            // HLOD and floating origin (definition version 3; absent in older files: off).
            read("HLODDistance", p.HLODDistance);
            read("HLODFadeSeconds", p.HLODFadeSeconds);
            read("HLODMaxResidentBytes", p.HLODMaxResidentBytes);
            read("HLODMaxUploadsPerFrame", p.HLODMaxUploadsPerFrame);
            read("HLODMaxTriangles", p.HLODMaxTriangles);
            read("HLODClusterSize", p.HLODClusterSize);
            read("FloatingOriginDistance", p.FloatingOriginDistance);
            return p.Validate(error);
        }
    }
    bool WorldStreaming::Policy::Validate(std::string& error) const
    {
        error.clear();
        if (!std::isfinite(LoadRadius) || !std::isfinite(UnloadRadius) || LoadRadius < 0 || UnloadRadius < LoadRadius || UnloadRadius > 1e6 ||
            !std::isfinite(MainThreadMilliseconds) || MainThreadMilliseconds < .1 || MainThreadMilliseconds > 100 ||
            !AxisMask || AxisMask > 7 || !MaxResidentCells || MaxResidentCells > 128 || !MaxResidentEntities || MaxResidentEntities > 1000000 ||
            !MaxEntitiesPerCell || MaxEntitiesPerCell > 100000 || !MaxBuildingCells || MaxBuildingCells > 8 ||
            !MaxActivationsPerFrame || MaxActivationsPerFrame > 16 || !MaxUnloadsPerFrame || MaxUnloadsPerFrame > 16 ||
            !MaxResolveEntitiesPerFrame || MaxResolveEntitiesPerFrame > 4096 || !DeclaredCPUBytes || !DeclaredGPUBytes ||
            DeclaredCPUBytes > WorldManifest::MaxDeclaredBytesPerCell || DeclaredGPUBytes > WorldManifest::MaxDeclaredBytesPerCell || Layers.size() > 32 ||
            ObservedRSSLimitBytes > WorldManifest::MaxDeclaredBytesPerCell || RequestedGPULimitBytes > WorldManifest::MaxDeclaredBytesPerCell ||
            !std::isfinite(PressureResumeRatio) || PressureResumeRatio < .1 || PressureResumeRatio > .99 ||
            CacheEntriesPerKind > 100000 || !MaxCacheEvictionsPerFrame || MaxCacheEvictionsPerFrame > 256 ||
            (NavigationMode != 0 && NavigationMode != 2 && NavigationMode != 3) || !NavigationMaxCells || NavigationMaxCells > 1048576)
        {
            error = "Invalid world streaming policy";
            return false;
        }
        if (!MaxAssetFilesPerCell || MaxAssetFilesPerCell > 4096 || !MaxAssetUploadsPerFrame || MaxAssetUploadsPerFrame > 256 ||
            !MaxAssetFileBytes || MaxAssetFileBytes > WorldManifest::MaxDeclaredBytesPerCell || !MaxAssetBytesPerCell ||
            MaxAssetBytesPerCell > MaxStagedAssetBytes || MaxStagedAssetBytes > WorldManifest::MaxDeclaredBytesPerCell ||
            MaxAssetUploadBytesPerFrame < 65536 || MaxAssetUploadBytesPerFrame > (uint64_t(1) << 30) ||
            MaxAssetReleaseBytesPerFrame < 65536 || MaxAssetReleaseBytesPerFrame > WorldManifest::MaxDeclaredBytesPerCell ||
            !PressureCooldownFrames || PressureCooldownFrames > 36000)
        {
            error = "Invalid world asset streaming budget";
            return false;
        }
        if (!NavAtlas::ValidateLinks(NavigationLinks, error)) return false;
        if ((AsyncNavigation && !NavigationMode) || !NavigationQueryWorkers || NavigationQueryWorkers > 4 ||
            !NavigationQueryCapacity || NavigationQueryCapacity > 1024 || !NavigationQueryStarts || NavigationQueryStarts > 64 ||
            !NavigationQueryResults || NavigationQueryResults > 64)
        {
            error = "Invalid async navigation policy";
            return false;
        }
        if (!std::isfinite(ViewDirectionWeight) || ViewDirectionWeight < 0 || ViewDirectionWeight > 8 || !MaxSources || MaxSources > 256 || AlwaysLoadedLayers.size() > 32)
        {
            error = "Invalid world partition policy";
            return false;
        }
        if (!std::isfinite(HLODDistance) || HLODDistance < 0 || HLODDistance > 1e6 || (HLODDistance > 0 && HLODDistance < LoadRadius) ||
            !std::isfinite(HLODFadeSeconds) || HLODFadeSeconds < 0 || HLODFadeSeconds > 10 || HLODMaxResidentBytes < (1u << 20) ||
            HLODMaxResidentBytes > WorldManifest::MaxDeclaredBytesPerCell || !HLODMaxUploadsPerFrame || HLODMaxUploadsPerFrame > 64 ||
            HLODMaxTriangles < 64 || HLODMaxTriangles > (1u << 20) || !std::isfinite(HLODClusterSize) || HLODClusterSize < 0.5 || HLODClusterSize > 256 ||
            !std::isfinite(FloatingOriginDistance) || FloatingOriginDistance < 0 || (FloatingOriginDistance > 0 && FloatingOriginDistance < 64) ||
            FloatingOriginDistance > 1e6)
        {
            error = "Invalid world HLOD / floating origin policy";
            return false;
        }
        for (const auto* list : { &Layers, &AlwaysLoadedLayers })
        {
            std::set<std::string> unique;
            for (const auto& layer : *list)
                if (layer.empty() || layer.size() > 64 || !unique.insert(layer).second || !std::all_of(layer.begin(), layer.end(), [](unsigned char c) {
                    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
                }))
                {
                    error = "Invalid streaming layer selection";
                    return false;
                }
        }
        return true;
    }
    bool WorldStreaming::LoadDefinition(const std::filesystem::path& file, WorldManifest& manifest, Policy& policy, std::string& error)
    {
        try
        {
            struct Handle
            {
                int FD;
                ~Handle()
                {
                    if (FD >= 0) close(FD);
                }
            } in{ open(file.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC) };
            struct stat before
            {
            }, after{};
            if (in.FD < 0 || fstat(in.FD, &before) || !S_ISREG(before.st_mode) || before.st_size < 0 || uint64_t(before.st_size) > WorldManifest::MaxFileBytes)
                throw std::runtime_error("World definition must be a bounded regular file");
            std::string text(size_t(before.st_size), '\0');
            size_t offset = 0;
            while (offset < text.size())
            {
                const auto count = read(in.FD, text.data() + offset, text.size() - offset);
                if (count < 0 && errno == EINTR) continue;
                if (count <= 0) throw std::runtime_error("World definition changed while reading");
                offset += size_t(count);
            }
            char extra;
            if (read(in.FD, &extra, 1) != 0 || fstat(in.FD, &after) || before.st_size != after.st_size ||
                before.st_mtim.tv_sec != after.st_mtim.tv_sec || before.st_mtim.tv_nsec != after.st_mtim.tv_nsec ||
                before.st_ctim.tv_sec != after.st_ctim.tv_sec || before.st_ctim.tv_nsec != after.st_ctim.tv_nsec)
                throw std::runtime_error("World definition changed while reading");
            WorldManifest next;
            Policy settings;
            if (!next.Deserialize(text, error)) return false;
            const auto j = ParseJson<json>(text);
            if (j.contains("Streaming") && !ReadPolicy(j.at("Streaming"), settings, error)) return false;
            manifest = std::move(next);
            policy = std::move(settings);
            error.clear();
            return true;
        }
        catch (const std::exception& e)
        {
            error = e.what();
            return false;
        }
    }
    bool WorldStreaming::SaveDefinition(const std::filesystem::path& file, const WorldManifest& manifest, const Policy& policy, std::string& error)
    {
        std::string text;
        if (file.extension() != ".zworld")
        {
            error = "World definitions must use .zworld";
            return false;
        }
        if (!policy.Validate(error) || !manifest.Serialize(text, error)) return false;
        try
        {
            auto j = ParseJson<json>(text);
            j["Streaming"] = PolicyJSON(policy);
            text = j.dump(2);
            if (text.size() > WorldManifest::MaxFileBytes || !FileSystem::WriteTextFileAtomic(file, text)) throw std::runtime_error("Cannot save world definition");
            return true;
        }
        catch (const std::exception& e)
        {
            error = e.what();
            return false;
        }
    }

    struct WorldStreaming::Data
    {
        struct Cell
        {
            CellInfo Info;
            Ref<Scene> SceneRef;
            std::unique_ptr<SceneLoadJob> Job;
            std::vector<UUID> Resolve;
            std::vector<UUID> Owned;
            size_t Resolved = 0;
            // AssetStreaming: the staging ticket and what pins the cell's textures / models until it is active.
            struct AssetStage
            {
                uint64_t Ticket = 0, GPUBytes = 0;
                bool Adopted = false;
                uint32_t Attempts = 0;
                std::vector<Ref<Texture2D>> Textures;
                std::vector<Ref<Model>> Models;
            } Assets;
            double Distance = 0;    // to the viewer, as selection last measured it
            uint64_t GPUAtBuild = 0; // tracked GPU requests when it began to build
            uint64_t HeldUntil = 0; // residency limit: not selected before this tick
            bool AwaitsRoom = false; // its measured assets did not fit under the GPU limit
            bool BudgetDropped = false; // within reach of a source but left out by a budget (priority eviction)
            uint32_t ImportWaits = 0;   // frames its import waited for a frame with budget left
            uint64_t ChargedCPU = 0, ChargedGPU = 0; // what the budgets count for it while admitted
        };
        WorldManifest Manifest;
        Policy Rules;
        Ref<Scene> Anchor;
        // Floating origin: the world position of the scenes' (0, 0, 0); HLOD: the proxies (null without HLOD).
        glm::dvec3 Origin{ 0 };
        std::unique_ptr<WorldHLODRuntime> HLOD;
        Clock::time_point LastTick{};
        glm::dvec3 CellOffset(size_t i) const { return Manifest.Bounds(Manifest.Cells[i]).first - Origin; }
        std::unique_ptr<WorldCellLoader> Loader;
        std::vector<Cell> Cells;
        std::unordered_map<uint64_t, size_t> Index;
        std::vector<UUID> Order;
        using Mask = std::array<uint64_t, WorldManifest::MaxCells / 64>;
        std::vector<Mask> Closures;
        glm::dvec3 Viewer{ 0 };
        bool Override = false;
        std::vector<Source> HostSources, Sources; // given by the host / used by the last tick
        std::vector<size_t> OrderRank;            // a cell's place in the dependency order
        std::vector<UUID> PriorityOrder;          // the wanted cells, dependencies first, by priority
        // A cell not measured yet counts as the median of those that were (a world's cells are alike more often
        // than not; one odd measurement does not move it): fewer evictions when its own measurement arrives. An
        // admitted cell keeps what it was charged at admission (ChargedCPU / ChargedGPU), so a measurement arriving
        // later never pushes the admitted set over a budget - the next admissions use it.
        std::vector<uint64_t> MeasuredCPUs, MeasuredGPUs;
        uint64_t TypicalCPU = 0, TypicalGPU = 0;
        uint64_t EstimateCPU(size_t i) const
        {
            const uint64_t declared = Manifest.Cells[i].DeclaredCPUBytes, measured = Cells[i].Info.MeasuredCPUBytes;
            if (!Rules.MeasuredBudgets) return declared;
            return std::max(declared, measured ? measured : TypicalCPU);
        }
        uint64_t EstimateGPU(size_t i) const
        {
            const uint64_t declared = Manifest.Cells[i].DeclaredGPUBytes, measured = Cells[i].Info.MeasuredGPUBytes;
            if (!Rules.MeasuredBudgets) return declared;
            return std::max(declared, measured ? measured : TypicalGPU);
        }
        uint64_t CostCPU(size_t i) const { return Cells[i].Info.Admitted ? Cells[i].ChargedCPU : EstimateCPU(i); }
        uint64_t CostGPU(size_t i) const { return Cells[i].Info.Admitted ? Cells[i].ChargedGPU : EstimateGPU(i); }
        static uint64_t Median(std::vector<uint64_t> values)
        {
            if (values.empty()) return 0;
            std::nth_element(values.begin(), values.begin() + values.size() / 2, values.end());
            return values[values.size() / 2];
        }
        void Measured(uint64_t& field, uint64_t value, bool cpu)
        {
            if (value <= field) return;
            auto& list = cpu ? MeasuredCPUs : MeasuredGPUs;
            if (field)
            {
                if (auto it = std::find(list.begin(), list.end(), field); it != list.end()) *it = value;
            }
            else list.push_back(value);
            field = value;
            (cpu ? TypicalCPU : TypicalGPU) = Median(list);
        }
        Stats Counters;
        std::unique_ptr<WorldCheckpoint> State, PendingState;
        bool CaptureOnUnload = false;
        std::deque<std::pair<uint64_t, Command>> Commands;
        uint64_t NextCommand = 0;
        std::unique_ptr<WorldCheckpointWriter> Writer;
        bool Capture(size_t index, WorldCheckpoint& state, std::string& error)
        {
            auto& cell = Cells[index];
            if (cell.Info.Stage != WorldRuntimeStage::Active)
            {
                error = "Only active cells can be captured";
                return false;
            }
            std::vector<Entity> entities;
            std::unordered_set<uint64_t> ids;
            for (auto id : cell.Owned)
                if (auto live = Anchor->GetEntityByUUID(id))
                {
                    entities.push_back(live);
                    ids.insert(uint64_t(id));
                }
            for (auto entity : entities)
                for (auto child : Anchor->GetChildren(entity))
                    if (!ids.contains(uint64_t(child.GetUUID())))
                    {
                        error = "Checkpoint cell has an unowned child; adopt its subtree first";
                        return false;
                    }
            for (auto entity : entities)
                if (auto parent = Anchor->GetParent(entity); parent && !ids.contains(uint64_t(parent.GetUUID())))
                {
                    error = "Checkpoint cell has a parent outside its ownership";
                    return false;
                }
            try
            {
                // The JSON tree directly (no text round trip: this runs on the main thread as a cell leaves).
                SceneSerializer::EntitySetWriteOptions options;
                options.HiddenLocked = options.PrefabLinks = options.RootLink = false;
                auto doc = SceneSerializerJson::EntitySetToJson(*Anchor, entities, options);
                doc.erase("ZaminEntities");
                doc.erase("Kind");
                doc["Scene"] = Manifest.Cells[index].ScenePath;
                const auto offset = CellOffset(index); // the cell's corner in the scene (world - origin)
                for (auto& entity : doc["Entities"])
                    if (!entity.contains("Parent") || entity["Parent"] == 0)
                    {
                        auto& value = entity["Transform"]["Translation"];
                        for (int axis = 0; axis < 3; ++axis) value[axis] = value.at(axis).get<double>() - offset[axis];
                    }
                return state.Put(cell.Info.ID, doc, error);
            }
            catch (const std::exception& e)
            {
                error = e.what();
                return false;
            }
        }
        bool PublishOverrides(const WorldCheckpoint& state, std::string& error)
        {
            // Clear first so replacing a full-size snapshot never double-charges old/new overlays.
            for (const auto& source : Manifest.Cells)
                if (!Loader->SetSourceOverride(source.ID, nullptr, error)) return false;
            for (const auto& [id, text] : state.GetCells())
                if (!Loader->SetSourceOverride(UUID(id), text, error)) return false;
            return true;
        }
        std::unique_ptr<WorldAssetStager> Stager;
        AsyncLoader::UploadBudget PreviousBudget;
        AsyncLoader::Stats UploadBase;
        uint64_t DecodeBase = 0, ParseBase = 0;
        ~Data()
        {
            if (ReleaseThread.joinable()) ReleaseThread.join();
            for (auto& cell : Cells) ReleaseAssets(cell, true);
            if (Stager) AsyncLoader::SetUploadBudget(PreviousBudget);
        }
        // The asset files the staged cell scene's components load when they are resolved (main thread).
        static std::vector<WorldAssetStager::Request> CollectAssets(Scene& scene)
        {
            std::vector<WorldAssetStager::Request> out;
            const auto root = Project::GetAssetDirectory();
            auto texture = [&](const std::string& path, bool pixelArt) {
                if (path.empty()) return;
                WorldAssetStager::Request request;
                request.File = Project::GetAssetFileSystemPath(path);
                request.PixelArt = pixelArt;
                if (request.File.is_absolute()) out.push_back(std::move(request));
            };
            auto material = [&](const std::string& path) {
                if (path.empty()) return;
                WorldAssetStager::Request request;
                request.Type = WorldAssetStager::Kind::Material;
                request.File = Project::GetAssetFileSystemPath(path);
                request.AssetRoot = root;
                if (request.File.is_absolute()) out.push_back(std::move(request));
            };
            for (auto entity : scene.GetEntitiesInOrder())
            {
                if (const auto* sprite = entity.TryGetComponent<SpriteRendererComponent>()) texture(sprite->TexturePath, sprite->PixelArt);
                if (const auto* tilemap = entity.TryGetComponent<TilemapComponent>()) texture(tilemap->TilesetPath, tilemap->PixelArt);
                if (const auto* image = entity.TryGetComponent<UIImageComponent>()) texture(image->TexturePath, image->PixelArt);
                if (const auto* mesh = entity.TryGetComponent<MeshRendererComponent>())
                {
                    if (mesh->Type == PrimitiveMesh::Model && !mesh->ModelPath.empty())
                    {
                        WorldAssetStager::Request request;
                        request.Type = WorldAssetStager::Kind::Model;
                        request.File = Project::GetAssetFileSystemPath(mesh->ModelPath);
                        if (request.File.is_absolute())
                        {
                            request.Model = AssetImporter::GetModelSettings(request.File);
                            out.push_back(std::move(request));
                        }
                    }
                    for (const auto* path : { &mesh->AlbedoPath, &mesh->NormalPath, &mesh->MetalRoughPath, &mesh->EmissivePath }) texture(*path, false);
                    material(mesh->MaterialPath);
                    for (const auto& path : mesh->SubmeshMaterials) material(path);
                }
            }
            return out;
        }
        // The cell lets go of its asset pins and its ticket. `cancel`: before activation - textures still
        // loading that nothing else waits for leave the cache with their uploads, a model nobody drew too.
        void ReleaseAssets(Cell& cell, bool cancel)
        {
            auto& stage = cell.Assets;
            if (cancel && (stage.Ticket || !stage.Textures.empty() || !stage.Models.empty())) ++Counters.AssetCancellations;
            if (cancel)
            {
                for (auto& model : stage.Models)
                {
                    if (!model || model->IsResident()) continue;
                    std::vector<Ref<Texture2D>> maps;
                    for (const auto& sub : model->GetSubMeshes())
                        for (const auto& map : { sub.Mat.AlbedoMap, sub.Mat.NormalMap, sub.Mat.MetalRoughMap, sub.Mat.EmissiveMap })
                            if (map && !map->IsReady()) maps.push_back(map);
                    const auto path = model->GetPath();
                    model.reset();
                    if (Model::ReleaseIfUnused(path))
                        for (auto& map : maps) TextureLibrary::ReleasePending(map);
                }
                for (auto& texture : stage.Textures) TextureLibrary::ReleasePending(texture);
            }
            if (stage.Ticket && Stager) Stager->Release(stage.Ticket);
            stage = {};
        }
        // True once everything the cell's components load is on the GPU. False while it waits; a budget
        // failure sets `error`.
        bool AdvanceAssets(Cell& cell, std::string& error)
        {
            error.clear();
            auto& stage = cell.Assets;
            if (!stage.Ticket && !stage.Adopted)
            {
                // What the caches already have is pinned now, so that trimming cannot take it away before the
                // cell resolves (it would be loaded again by the main thread); the rest goes to the workers.
                std::vector<WorldAssetStager::Request> requests;
                for (auto& request : CollectAssets(*cell.SceneRef))
                {
                    if (request.Type == WorldAssetStager::Kind::Texture)
                    {
                        if (auto texture = TextureLibrary::LoadStaged(request.File, request.PixelArt))
                        {
                            stage.Textures.push_back(std::move(texture));
                            continue;
                        }
                    }
                    else if (request.Type == WorldAssetStager::Kind::Model && Model::IsCached(request.File))
                    {
                        if (auto model = Model::Load(request.File)) stage.Models.push_back(std::move(model));
                        continue;
                    }
                    requests.push_back(std::move(request));
                }
                if (requests.empty()) stage.Adopted = true;
                else
                {
                    stage.Ticket = Stager->Submit(std::move(requests), error);
                    return false;
                }
            }
            if (!stage.Adopted)
            {
                const auto status = Stager->GetStatus(stage.Ticket);
                if (status.Stage == WorldAssetStager::State::Failed)
                {
                    error = status.Error.empty() ? "World asset budget exceeded" : status.Error;
                    return false;
                }
                if (status.Stage != WorldAssetStager::State::Ready) return false;
                Measured(cell.Info.MeasuredGPUBytes, status.GPUBytes, false);
                if (!FitsGPULimit(cell, status.GPUBytes))
                {
                    // Nothing of it is uploaded: back to dormant until that much is free (Select checks it).
                    cell.AwaitsRoom = true;
                    ++Counters.ResidencyRefusals;
                    return false;
                }
                bool missing = false;
                for (const auto& request : Stager->GetStaged(stage.Ticket))
                    if (request.Type == WorldAssetStager::Kind::Texture)
                    {
                        if (auto texture = TextureLibrary::LoadStaged(request.File, request.PixelArt)) stage.Textures.push_back(std::move(texture));
                        else missing = true; // evicted between staging and now
                    }
                    else if (auto model = Model::Load(request.File)) stage.Models.push_back(std::move(model));
                if (missing && ++stage.Attempts < 3)
                {
                    // Staged again with a new ticket; what was taken so far stays pinned by this cell.
                    Stager->Release(stage.Ticket);
                    stage.Ticket = 0;
                    ++Counters.AssetRestages;
                    return false;
                }
                stage.Adopted = true;
                stage.GPUBytes = status.GPUBytes;
            }
            for (const auto& texture : stage.Textures)
                if (!texture->IsReady()) return false;
            for (const auto& model : stage.Models)
                if (!model->IsResident()) return false;
            return true;
        }
        // Tracked GPU bytes the cells still loading are expected to ask for (their measured sizes).
        uint64_t InFlightGPU(const Cell* except) const
        {
            uint64_t bytes = 0;
            for (const auto& cell : Cells)
                if (&cell != except && cell.Info.Admitted && cell.Info.Stage != WorldRuntimeStage::Active)
                    bytes += std::min(std::max(cell.Info.MeasuredGPUBytes, cell.Assets.GPUBytes), UINT64_MAX - bytes);
            return bytes;
        }
        bool FitsGPULimit(const Cell& cell, uint64_t bytes) const
        {
            if (!Rules.RequestedGPULimitBytes || !bytes) return true;
            const uint64_t used = AssetResidency::Inspect().RequestedGPUBytes, flight = InFlightGPU(&cell);
            // (strictly below: reaching the limit is pressure already)
            return used < Rules.RequestedGPULimitBytes && flight < Rules.RequestedGPULimitBytes - used && bytes < Rules.RequestedGPULimitBytes - used - flight;
        }
        // Residency limit: the farthest admitted cell nothing admitted depends on is held out (the normal
        // unload path retires it next tick). Never a cell the viewer is in.
        bool EvictFarthest()
        {
            Cell* victim = nullptr;
            for (size_t i = 0; i < Cells.size(); ++i)
            {
                auto& cell = Cells[i];
                // (the lowest priority: Priority grows with the distance to the sources and behind them)
                if (!cell.Info.Admitted || cell.Info.AlwaysLoaded || cell.Distance <= 0 || (victim && cell.Info.Priority <= victim->Info.Priority)) continue;
                bool needed = false;
                for (size_t other = 0; other < Cells.size() && !needed; ++other)
                    needed = other != i && Cells[other].Info.Admitted && (Closures[other][i / 64] & (uint64_t(1) << (i % 64)));
                if (!needed) victim = &cell;
            }
            if (!victim) return false;
            victim->HeldUntil = Tick + Rules.PressureCooldownFrames;
            // With a GPU limit it also waits until what it was measured to need is free again.
            victim->AwaitsRoom = Rules.RequestedGPULimitBytes && victim->Info.MeasuredGPUBytes;
            ++Counters.PressureEvictions;
            return true;
        }
        ResidencyPressure Pressure;
        bool RoomWanted = false; // a cell waits for GPU room: unused cache entries are given up first
        bool FreedSinceRelease = false; // cells or cache entries went since freed memory was last handed back
        uint64_t ReleasedThisFrame = 0; // tracked GPU bytes cache trimming released in this tick
        bool TrimAgain = false;
        // Handing freed heap memory back walks the heap (milliseconds): done by a helper thread, one at a time.
        std::thread ReleaseThread;
        std::atomic<bool> ReleaseBusy{ false };
        std::atomic<double> ReleaseMilliseconds{ 0 };
        void ReleaseFreeMemory()
        {
            if (ReleaseBusy.exchange(true)) return;
            if (ReleaseThread.joinable()) ReleaseThread.join();
            ReleaseThread = std::thread([this] {
                const auto before = Clock::now();
                MemoryStats::ReleaseFreeMemory();
                ReleaseMilliseconds.store(Elapsed(before));
                ReleaseBusy.store(false);
            });
        }
        Clock::time_point NextRSSAction{};
        uint64_t Tick = 0;
        uint64_t Frame = 0;
        size_t CacheEvictionsThisFrame = 0;
        size_t Trim(size_t target)
        {
            const size_t allowance = Rules.MaxCacheEvictionsPerFrame > CacheEvictionsThisFrame ? Rules.MaxCacheEvictionsPerFrame - CacheEvictionsThisFrame : 0;
            // One entry at a time: with the asset budget on, trimming also stops once this frame has released
            // MaxAssetReleaseBytesPerFrame of tracked GPU requests (freeing large GPU objects costs main-thread
            // time too). An entry larger than what is left still goes when it is the frame's first.
            size_t count = 0;
            if (!Stager) count = AssetResidency::Trim(target, allowance);
            else
                while (count < allowance && (ReleasedThisFrame == 0 || ReleasedThisFrame < Rules.MaxAssetReleaseBytesPerFrame))
                {
                    const uint64_t before = MemoryStats::Get(MemoryCategory::Textures).Bytes + MemoryStats::Get(MemoryCategory::Meshes).Bytes;
                    if (!AssetResidency::Trim(target, 1)) break;
                    const uint64_t after = MemoryStats::Get(MemoryCategory::Textures).Bytes + MemoryStats::Get(MemoryCategory::Meshes).Bytes;
                    ReleasedThisFrame += before > after ? before - after : 0;
                    ++count;
                }
            // Stopped by the release budget: the next tick goes on instead of waiting for the periodic scan.
            TrimAgain = Stager && count && ReleasedThisFrame >= Rules.MaxAssetReleaseBytesPerFrame;
            FreedSinceRelease |= count > 0;
            CacheEvictionsThisFrame += count;
            Counters.CacheEvictions += count;
            return count;
        }
        UUID NavigationRoot{ 0 };
        std::shared_ptr<const NavAtlas> Atlas;
        bool NavigationDirty = false;
        std::unique_ptr<NavQueryQueue> Queries;
        std::unordered_map<uint64_t, uint32_t> QueryEntities;
        void PumpQueries()
        {
            if (!Queries) return;
            for (auto key : Queries->Keys())
            {
                auto entity = Anchor->GetEntityByUUID(UUID(key));
                const auto* agent = entity ? entity.TryGetComponent<NavAgentComponent>() : nullptr;
                const auto binding = QueryEntities.find(key);
                if (!agent || !agent->WorldNavigation || !agent->HasDestination || !Anchor->IsActiveInHierarchy(entity) || binding == QueryEntities.end() || binding->second != uint32_t(entity))
                {
                    Queries->Cancel(key);
                    QueryEntities.erase(key);
                }
            }
            Queries->Pump(Rules.NavigationQueryStarts, Rules.NavigationQueryResults);
        }
        std::vector<std::array<uint64_t, 4>> NavigationStamp;
        void UpdateNavigation()
        {
            if (!Rules.NavigationMode) return;
            std::vector<std::pair<uint64_t, const NavGrid*>> sources;
            for (const auto& cell : Cells)
                if (cell.Info.Stage == WorldRuntimeStage::Active)
                    for (auto id : cell.Owned)
                    {
                        auto e = Anchor->GetEntityByUUID(id);
                        if (!e || !Anchor->IsActiveInHierarchy(e)) continue;
                        if (Rules.NavigationMode == 2)
                        {
                            if (const auto* g = e.TryGetComponent<NavGrid2DComponent>(); g && g->Baked && !g->Grid.IsEmpty())
                                sources.emplace_back(uint64_t(id), &g->Grid);
                        }
                        else if (const auto* g = e.TryGetComponent<NavGrid3DComponent>(); g && g->Baked && !g->Grid.IsEmpty())
                            sources.emplace_back(uint64_t(id), &g->Grid);
                    }
            std::sort(sources.begin(), sources.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
            std::vector<std::array<uint64_t, 4>> stamp;
            std::vector<const NavGrid*> grids;
            for (const auto& [id, g] : sources)
            {
                stamp.push_back({ id, g->GetSerial(), g->GetRevision(), g->GetCarveRevision() });
                grids.push_back(g);
            }
            if (stamp == NavigationStamp && !NavigationDirty) return;
            NavigationDirty = false;
            if (Queries) Queries->CancelAll();
            QueryEntities.clear();
            NavigationStamp = std::move(stamp);
            std::vector<NavAtlas::Source> tiles;
            for (const auto& [id, grid] : sources) tiles.push_back({ id, grid });
            auto atlas = std::make_shared<NavAtlas>();
            if (atlas->Build(tiles, Rules.NavigationLinks, Counters.AtlasError, Rules.NavigationMaxCells)) Atlas = std::move(atlas);
            else Atlas.reset(); // old retained snapshots remain immutable; current queries fail closed
            Counters.AtlasCells = Atlas ? Atlas->GetCellCount() : 0;
            Counters.AtlasBytes = Atlas ? Atlas->GetMemoryBytes() : 0;
            Counters.ActiveNavigationLinks = Atlas ? Atlas->GetActiveLinks() : 0;
            auto root = Anchor->GetEntityByUUID(NavigationRoot);
            if (!root)
            {
                root = Anchor->CreateEntity("World navigation mosaic");
                NavigationRoot = root.GetUUID();
                if (Rules.NavigationMode == 2)
                {
                    auto& c = root.AddComponent<NavGrid2DComponent>();
                    c.Paths.BakeOnStart = false;
                    c.AutoRebuild = false;
                }
                else
                {
                    auto& c = root.AddComponent<NavGrid3DComponent>();
                    c.Paths.BakeOnStart = false;
                }
            }
            auto& destination = Rules.NavigationMode == 2 ? root.GetComponent<NavGrid2DComponent>().Grid : root.GetComponent<NavGrid3DComponent>().Grid;
            std::string error;
            const bool ready = !grids.empty() && BuildNavMosaic(grids, destination, error, Rules.NavigationMaxCells);
            if (!ready) destination.Clear(); // never expose the previous tile topology after failure
            if (Rules.NavigationMode == 2) root.GetComponent<NavGrid2DComponent>().Baked = ready;
            else root.GetComponent<NavGrid3DComponent>().Baked = ready;
            Counters.NavigationTiles = grids.size();
            Counters.NavigationCells = ready ? (Rules.NavigationMode == 2 ? root.GetComponent<NavGrid2DComponent>().Grid.GetCellCount() : root.GetComponent<NavGrid3DComponent>().Grid.GetCellCount()) : 0;
            Counters.NavigationError = std::move(error);
            ++Counters.NavigationRebuilds;
            // Topology may change while revisions happen to match. All automatic / mosaic-bound
            // agents replan explicitly; references to authored grids retain their own semantics.
            for (auto handle : Anchor->GetAllEntitiesWith<NavAgentComponent>())
            {
                auto& agent = Entity(handle, Anchor.get()).GetComponent<NavAgentComponent>();
                if (!agent.Grid || agent.Grid.ID == NavigationRoot) agent.RepathRequested = true;
            }
        }

        // Update's own time on the main thread since `start` (after LastMilliseconds, its wall time).
        void CountThreadTime(const ThreadClock::Sample& start)
        {
            const ThreadClock::Sample spent = ThreadClock::Now() - start;
            Counters.LastCpuMilliseconds = spent.Valid ? spent.CpuMilliseconds : Counters.LastMilliseconds;
            Counters.PeakCpuMilliseconds = std::max(Counters.PeakCpuMilliseconds, Counters.LastCpuMilliseconds);
            Counters.LastWaits = spent.Waits;
            Counters.LastPreemptions = spent.Preemptions;
        }

        void Recount()
        {
            auto previous = Counters;
            Counters = {};
            Counters.Activations = previous.Activations;
            Counters.Unloads = previous.Unloads;
            Counters.Residency = previous.Residency;
            Counters.MemoryPressure = previous.MemoryPressure;
            Counters.CacheEvictions = previous.CacheEvictions;
            Counters.PressureFrames = previous.PressureFrames;
            Counters.AtlasCells = previous.AtlasCells;
            Counters.AtlasBytes = previous.AtlasBytes;
            Counters.ActiveNavigationLinks = previous.ActiveNavigationLinks;
            Counters.AtlasError = previous.AtlasError;
            Counters.NavigationQueries = Queries ? Queries->GetStats() : NavQueryQueue::Stats{};
            Counters.NavigationStaleResults = previous.NavigationStaleResults;
            Counters.NavigationTiles = previous.NavigationTiles;
            Counters.NavigationCells = previous.NavigationCells;
            Counters.NavigationRebuilds = previous.NavigationRebuilds;
            Counters.NavigationError = previous.NavigationError;
            Counters.PendingCommands = Commands.size() + (Writer && Writer->IsBusy() ? 1 : 0);
            Counters.CompletedCommands = previous.CompletedCommands;
            Counters.FailedCommands = previous.FailedCommands;
            Counters.Captures = previous.Captures;
            Counters.Restores = previous.Restores;
            Counters.CheckpointCells = State ? State->GetCount() : 0;
            Counters.CheckpointBytes = State ? State->GetBytes() : 0;
            Counters.CaptureOnUnload = CaptureOnUnload;
            Counters.RestorePending = bool(PendingState);
            Counters.CheckpointError = previous.CheckpointError;
            Counters.LastMilliseconds = previous.LastMilliseconds;
            Counters.PeakMilliseconds = previous.PeakMilliseconds;
            Counters.LastCpuMilliseconds = previous.LastCpuMilliseconds;
            Counters.PeakCpuMilliseconds = previous.PeakCpuMilliseconds;
            Counters.LastWaits = previous.LastWaits;
            Counters.LastPreemptions = previous.LastPreemptions;
            Counters.BudgetBlocked = previous.BudgetBlocked;
            Counters.AssetCancellations = previous.AssetCancellations;
            Counters.PressureEvictions = previous.PressureEvictions;
            Counters.ResidencyRefusals = previous.ResidencyRefusals;
            Counters.ResidencyBlocked = previous.ResidencyBlocked;
            Counters.MemoryReleases = previous.MemoryReleases;
            Counters.PeakMemoryReleaseMilliseconds = std::max(previous.PeakMemoryReleaseMilliseconds, ReleaseMilliseconds.load());
            Counters.AssetRestages = previous.AssetRestages;
            Counters.AssetStreaming = bool(Stager);
            Counters.Sources = Sources.size();
            Counters.Cancellations = previous.Cancellations;
            Counters.PriorityEvictions = previous.PriorityEvictions;
            Counters.PeakAccountedCPU = previous.PeakAccountedCPU;
            Counters.PeakAccountedGPU = previous.PeakAccountedGPU;
            Counters.BudgetOvershootFrames = previous.BudgetOvershootFrames;
            Counters.HeapBytes = previous.HeapBytes;
            Counters.PeakHeapBytes = previous.PeakHeapBytes;
            Counters.HLOD = bool(HLOD);
            if (HLOD) Counters.Proxies = HLOD->GetStats();
            Counters.Origin = Origin;
            Counters.Rebases = previous.Rebases;
            Counters.LastRebaseMilliseconds = previous.LastRebaseMilliseconds;
            Counters.PeakRebaseMilliseconds = previous.PeakRebaseMilliseconds;
            if (Stager)
            {
                Counters.Assets = Stager->GetStats();
                auto uploads = AsyncLoader::GetStats();
                // (peaks are the process's since its statistics were last reset; the sums are this world's)
                uploads.Loads -= std::min(uploads.Loads, UploadBase.Loads);
                uploads.Finished -= std::min(uploads.Finished, UploadBase.Finished);
                uploads.Uploads -= std::min(uploads.Uploads, UploadBase.Uploads);
                uploads.UploadBytes -= std::min(uploads.UploadBytes, UploadBase.UploadBytes);
                uploads.UploadCalls -= std::min(uploads.UploadCalls, UploadBase.UploadCalls);
                uploads.BudgetDeferrals -= std::min(uploads.BudgetDeferrals, UploadBase.BudgetDeferrals);
                uploads.OversizeUploads -= std::min(uploads.OversizeUploads, UploadBase.OversizeUploads);
                uploads.UploadMilliseconds -= std::min(uploads.UploadMilliseconds, UploadBase.UploadMilliseconds);
                Counters.Uploads = uploads;
                Counters.PendingUploads = AsyncLoader::GetPendingUploadCount();
                Counters.PendingUploadBytes = AsyncLoader::GetPendingUploadBytes();
            }
            Counters.MainThreadImageDecodes = TextureLibrary::GetThreadDecodeCount() - DecodeBase;
            Counters.MainThreadModelParses = Model::GetThreadParseCount() - ParseBase;
            for (size_t i = 0; i < Cells.size(); ++i)
            {
                const auto& c = Cells[i];
                Counters.Desired += c.Info.Desired;
                if (c.Info.Admitted)
                {
                    ++Counters.Admitted;
                    Counters.Entities += c.Info.Entities;
                    Counters.DeclaredCPU += CostCPU(i);
                    Counters.DeclaredGPU += CostGPU(i);
                }
                Counters.Active += c.Info.Stage == WorldRuntimeStage::Active;
                Counters.Building += c.Info.Stage == WorldRuntimeStage::Building || c.Info.Stage == WorldRuntimeStage::Resolving || c.Info.Stage == WorldRuntimeStage::Staging;
                Counters.Failed += c.Info.Stage == WorldRuntimeStage::Failed;
            }
            Counters.Loader = Loader->GetStats();
            Counters.AccountedCPU = Counters.DeclaredCPU;
            Counters.AccountedGPU = Counters.DeclaredGPU;
            Counters.PeakAccountedCPU = std::max(Counters.PeakAccountedCPU, Counters.AccountedCPU);
            Counters.PeakAccountedGPU = std::max(Counters.PeakAccountedGPU, Counters.AccountedGPU);
        }
        void Fail(Cell& cell, std::string error)
        {
            cell.Job.reset();
            cell.SceneRef.reset();
            ReleaseAssets(cell, true);
            cell.Resolve.clear();
            cell.Resolved = 0;
            cell.Info.Stage = WorldRuntimeStage::Failed;
            cell.Info.Error = std::move(error);
            cell.Info.Admitted = false;
            cell.Info.Entities = 0;
            Recount();
        }
        // The distance to the nearest source (its radius scale applied) and the priority (lower first): the
        // distance / weight, times up to (1 + ViewDirectionWeight) for a cell behind the source.
        void Rank(size_t i)
        {
            auto& c = Cells[i];
            const auto& source = Manifest.Cells[i];
            auto [min, max] = Manifest.Bounds(source);
            const glm::dvec3 centre = (min + max) * 0.5;
            double best = std::numeric_limits<double>::infinity(), priority = best;
            for (const auto& s : Sources)
            {
                double distance = 0;
                glm::dvec3 toward(0), forward(0);
                for (int axis = 0; axis < 3; ++axis)
                    if (Rules.AxisMask & (1u << axis))
                    {
                        const double delta = std::max({ min[axis] - s.Position[axis], 0.0, s.Position[axis] - max[axis] });
                        distance += delta * delta;
                        toward[axis] = centre[axis] - s.Position[axis];
                        forward[axis] = s.Forward[axis];
                    }
                distance = std::sqrt(distance) / s.RadiusScale;
                double rank = distance / s.Weight;
                const double lt = glm::length(toward), lf = glm::length(forward);
                if (distance > 0 && Rules.ViewDirectionWeight > 0 && lt > 1e-9 && lf > 1e-9)
                {
                    const double cosine = std::clamp(glm::dot(toward, forward) / (lt * lf), -1.0, 1.0);
                    rank *= 1.0 + Rules.ViewDirectionWeight * (1.0 - cosine) * 0.5;
                }
                best = std::min(best, distance);
                priority = std::min(priority, rank);
            }
            c.Distance = c.Info.Distance = Sources.empty() ? 0 : best;
            c.Info.Priority = c.Info.AlwaysLoaded ? -1.0 : (Sources.empty() ? 0 : priority);
        }
        void Select()
        {
            std::vector<std::pair<double, size_t>> candidates;
            for (size_t i = 0; i < Cells.size(); ++i)
            {
                auto& c = Cells[i];
                const double radius = (c.Info.Admitted || c.Info.Desired) ? Rules.UnloadRadius : Rules.LoadRadius;
                c.Info.Desired = false;
                c.BudgetDropped = false;
                const auto& source = Manifest.Cells[i];
                c.Info.AlwaysLoaded = std::find(Rules.AlwaysLoadedLayers.begin(), Rules.AlwaysLoadedLayers.end(), source.Layer) != Rules.AlwaysLoadedLayers.end();
                const bool layer = c.Info.AlwaysLoaded || std::find(Rules.Layers.begin(), Rules.Layers.end(), source.Layer) != Rules.Layers.end();
                Rank(i);
                if (!layer) continue;
                // (an admitted cell holds its place against a slightly better one: no swapping back and forth
                // at the edge of a budget while a source turns)
                if (c.Info.AlwaysLoaded || c.Distance <= radius) candidates.emplace_back(c.Info.Admitted ? c.Info.Priority * 0.9 : c.Info.Priority, i);
            }
            std::sort(candidates.begin(), candidates.end());
            size_t count = 0;
            uint64_t cpu = 0, gpu = 0;
            Counters.BudgetBlocked = 0;
            Counters.ResidencyBlocked = 0;
            // Residency limits: cells cooling down after an eviction, and cells whose measured assets do not
            // fit under the GPU limit right now, are not selected - nor is anything that depends on them.
            Data::Mask held{};
            RoomWanted = false;
            uint64_t room = 0, flight = 0;
            if (Rules.RequestedGPULimitBytes)
            {
                const uint64_t used = AssetResidency::Inspect().RequestedGPUBytes;
                flight = InFlightGPU(nullptr);
                room = used < Rules.RequestedGPULimitBytes ? Rules.RequestedGPULimitBytes - used : 0;
                room = flight < room ? room - flight : 0;
            }
            for (size_t i = 0; i < Cells.size(); ++i)
            {
                auto& c = Cells[i];
                bool hold = c.HeldUntil > Tick;
                if (c.AwaitsRoom)
                {
                    // (its own in-flight share is in `flight` until it is retired)
                    if (c.Info.Admitted || c.Info.MeasuredGPUBytes >= room)
                    {
                        hold = true;
                        RoomWanted |= c.Distance <= Rules.LoadRadius; // (only a cell the viewer would load asks the caches)
                    }
                    else
                    {
                        c.AwaitsRoom = false;
                        room -= c.Info.MeasuredGPUBytes; // one at a time takes the room
                    }
                }
                c.Info.Held = hold;
                if (hold) held[i / 64] |= uint64_t(1) << (i % 64);
            }
            Data::Mask chosen{};
            for (auto [distance, index] : candidates)
            {
                (void)distance;
                bool blocked = false;
                for (size_t word = 0; word < held.size() && !blocked; ++word) blocked = (Closures[index][word] & held[word]) != 0;
                if (blocked)
                {
                    ++Counters.ResidencyBlocked;
                    continue;
                }
                Data::Mask addition{};
                size_t extraCount = 0;
                for (size_t word = 0; word < chosen.size(); ++word)
                {
                    addition[word] = Closures[index][word] & ~chosen[word];
                    extraCount += std::popcount(addition[word]);
                }
                if (count + extraCount > Rules.MaxResidentCells)
                {
                    ++Counters.BudgetBlocked;
                    Cells[index].BudgetDropped = true;
                    continue;
                }
                uint64_t extraCPU = 0, extraGPU = 0;
                for (size_t word = 0; word < addition.size(); ++word)
                    for (uint64_t bits = addition[word]; bits; bits &= bits - 1)
                    {
                        const size_t i = word * 64 + std::countr_zero(bits);
                        extraCPU += CostCPU(i);
                        extraGPU += CostGPU(i);
                    }
                if (extraCPU > Rules.DeclaredCPUBytes - cpu || extraGPU > Rules.DeclaredGPUBytes - gpu)
                {
                    ++Counters.BudgetBlocked;
                    Cells[index].BudgetDropped = true;
                    continue;
                }
                for (size_t word = 0; word < chosen.size(); ++word) chosen[word] |= addition[word];
                count += extraCount;
                cpu += extraCPU;
                gpu += extraGPU;
            }
            for (size_t i = 0; i < Cells.size(); ++i) Cells[i].Info.Desired = (chosen[i / 64] & (uint64_t(1) << (i % 64))) != 0;
            // The wanted cells in the order their work goes: a dependency takes the best priority of what needs it
            // (so it can never come after it), ties keep the dependency order.
            std::vector<double> effective(Cells.size(), std::numeric_limits<double>::infinity());
            std::vector<size_t> wanted;
            for (size_t i = 0; i < Cells.size(); ++i)
                if (Cells[i].Info.Desired)
                {
                    wanted.push_back(i);
                    for (size_t word = 0; word < Closures[i].size(); ++word)
                        for (uint64_t bits = Closures[i][word]; bits; bits &= bits - 1)
                        {
                            const size_t dependency = word * 64 + std::countr_zero(bits);
                            effective[dependency] = std::min(effective[dependency], Cells[i].Info.Priority);
                        }
                }
            std::sort(wanted.begin(), wanted.end(), [&](size_t a, size_t b) {
                return effective[a] != effective[b] ? effective[a] < effective[b] : OrderRank[a] < OrderRank[b];
            });
            PriorityOrder.clear();
            for (auto i : wanted) PriorityOrder.push_back(Cells[i].Info.ID);
        }
    };

    WorldStreaming::WorldStreaming(std::unique_ptr<Data> data) : m_Data(std::move(data)) {}
    WorldStreaming::~WorldStreaming() = default;
    std::unique_ptr<WorldStreaming> WorldStreaming::Create(SceneManager& manager, const WorldManifest& manifest,
                                                           const Policy& policy, const std::filesystem::path& assets, std::string& error,
                                                           const std::filesystem::path& worldFile)
    {
        if (!manager.IsRunning() || !manager.GetActiveScene())
        {
            error = "Streaming needs a running anchor scene";
            return nullptr;
        }
        if (!manifest.Validate(error) || !policy.Validate(error)) return nullptr;
        auto d = std::make_unique<Data>();
        std::set<std::string> paths;
        for (const auto& cell : manifest.Cells)
            if (!paths.insert(std::filesystem::path(cell.ScenePath).lexically_normal().generic_string()).second)
            {
                error = "Streaming v1 requires distinct scene files per cell";
                return nullptr;
            }
        WorldCellLoader::Limits limits;
        limits.MaxWantedCells = policy.MaxResidentCells;
        limits.MaxEntities = policy.MaxEntitiesPerCell;
        d->Loader = WorldCellLoader::Create(manifest, assets, limits, error);
        if (!d->Loader) return nullptr;
        d->DecodeBase = TextureLibrary::GetThreadDecodeCount();
        d->ParseBase = Model::GetThreadParseCount();
        if (policy.AssetStreaming)
        {
            WorldAssetStager::Limits staging;
            staging.MaxTickets = 16;
            staging.MaxFilesPerTicket = policy.MaxAssetFilesPerCell;
            staging.MaxFileBytes = policy.MaxAssetFileBytes;
            staging.MaxTicketBytes = policy.MaxAssetBytesPerCell;
            staging.MaxStagedBytes = policy.MaxStagedAssetBytes;
            staging.MaxUploadUnitBytes = policy.MaxAssetUploadBytesPerFrame;
            auto stager = WorldAssetStager::Create(staging, error);
            if (!stager) return nullptr;
            // Set only once nothing can fail any more: ~Data restores it.
            d->PreviousBudget = AsyncLoader::GetUploadBudget();
            d->UploadBase = AsyncLoader::GetStats();
            d->Stager = std::move(stager);
            AsyncLoader::SetUploadBudget({ policy.MaxAssetUploadsPerFrame, policy.MaxAssetUploadBytesPerFrame });
        }
        d->Manifest = manifest;
        d->State = std::make_unique<WorldCheckpoint>(manifest);
        d->Rules = policy;
        d->Anchor = manager.GetActiveScene();
        manifest.DependencyOrder(d->Order, error);
        d->Cells.resize(manifest.Cells.size());
        for (size_t i = 0; i < manifest.Cells.size(); ++i)
        {
            d->Index[manifest.Cells[i].ID] = i;
            d->Cells[i].Info.ID = manifest.Cells[i].ID;
        }
        d->OrderRank.resize(manifest.Cells.size());
        for (size_t rank = 0; rank < d->Order.size(); ++rank) d->OrderRank[d->Index.at(d->Order[rank])] = rank;
        d->CaptureOnUnload = policy.PersistCellState;
        d->Closures.resize(manifest.Cells.size());
        for (auto id : d->Order)
        {
            const size_t i = d->Index.at(id);
            auto& mask = d->Closures[i];
            mask[i / 64] |= uint64_t(1) << (i % 64);
            for (auto dependency : manifest.Cells[i].Dependencies)
                for (size_t word = 0; word < mask.size(); ++word) mask[word] |= d->Closures[d->Index.at(dependency)][word];
        }
        if (policy.HLODDistance > 0 && !worldFile.empty())
        {
            WorldHLODRuntime::Settings hlod;
            hlod.Distance = policy.HLODDistance;
            hlod.FadeSeconds = policy.HLODFadeSeconds;
            hlod.MaxBytes = policy.HLODMaxResidentBytes;
            hlod.MaxUploadsPerFrame = policy.HLODMaxUploadsPerFrame;
            d->HLOD = std::make_unique<WorldHLODRuntime>(worldFile, assets, manifest, hlod);
            if (d->HLOD->GetBatch()) d->Anchor->SetWorldHLOD(d->HLOD->GetBatch());
            d->Counters.HLOD = true;
        }
        return std::unique_ptr<WorldStreaming>(new WorldStreaming(std::move(d)));
    }

    void WorldStreaming::Update(SceneManager& manager)
    {
        auto& d = *m_Data;
        const auto start = Clock::now();
        const ThreadClock::Sample threadStart = ThreadClock::Now();
        ++d.Tick;
        d.CacheEvictionsThisFrame = 0;
        d.ReleasedThisFrame = 0;
        if (d.Writer)
        {
            WorldCheckpointWriter::Result completed;
            if (d.Writer->Poll(completed))
            {
                ++d.Counters.CompletedCommands;
                d.Counters.FailedCommands += !completed.Success;
                if (!completed.Success) d.Counters.CheckpointError = completed.Error;
                else d.Counters.CheckpointError.clear();
                manager.GetEventBus().Emit("WorldCommandCompleted", CommandResult{ completed.Serial, CommandKind::Save, completed.Success, completed.Error });
            }
        }
        // Process a fixed prefix: completion handlers may enqueue next-tick work, never recurse.
        const size_t commandCount = std::min(size_t(4), d.Commands.size());
        for (size_t i = 0; i < commandCount; ++i)
        {
            if (d.Writer && d.Writer->IsBusy()) break;
            auto [serial, command] = std::move(d.Commands.front());
            d.Commands.pop_front();
            bool asynchronous = false;
            CommandResult result;
            result.Serial = serial;
            result.Kind = command.Kind;
            try
            {
                switch (command.Kind)
                {
                    case CommandKind::Capture: result.Success = CaptureCell(command.Cell, result.Error); break;
                    case CommandKind::Save:
                    {
                        auto next = *d.State;
                        uint64_t captures = 0;
                        bool valid = !d.PendingState;
                        if (!valid) result.Error = "Restore pending";
                        for (size_t cell = 0; valid && cell < d.Cells.size(); ++cell)
                            if (d.Cells[cell].Info.Stage == WorldRuntimeStage::Active)
                            {
                                valid = d.Capture(cell, next, result.Error);
                                ++captures;
                            }
                        if (valid)
                        {
                            if (!d.Writer) d.Writer = std::make_unique<WorldCheckpointWriter>();
                            if (d.Writer->Submit(next, command.File, serial, result.Error))
                            {
                                d.PublishOverrides(next, result.Error);
                                *d.State = std::move(next);
                                d.Counters.Captures += captures;
                                result.Success = true;
                                asynchronous = true;
                            }
                        }
                        break;
                    }
                    case CommandKind::Restore: result.Success = RequestRestoreCheckpoint(command.File, result.Error); break;
                    case CommandKind::Reset:   result.Success = RequestResetToAuthored(result.Error); break;
                    case CommandKind::Adopt:   result.Success = AdoptEntity(command.Cell, command.Entity, result.Error); break;
                    case CommandKind::Remove:  result.Success = RemoveCellEntity(command.Cell, command.Entity, result.Error); break;
                }
            }
            catch (const std::exception& e)
            {
                result.Error = e.what();
            }
            if (asynchronous) continue;
            ++d.Counters.CompletedCommands;
            d.Counters.FailedCommands += !result.Success;
            if (!result.Success) d.Counters.CheckpointError = result.Error;
            manager.GetEventBus().Emit("WorldCommandCompleted", result);
        }
        // The streaming sources: the override alone (a camera path, a tool), else the anchor's Streaming Source
        // entities and the host's, else the render camera.
        d.Sources.clear();
        if (d.Override) d.Sources.push_back({ d.Viewer, glm::dvec3(0), 1, 1, UUID(0) });
        else
        {
            auto forwardOf = [&](const glm::mat4& world) {
                // 3D: the -Z axis (a camera's view); an XY world: the +X axis (a 2D character's facing).
                return d.Rules.AxisMask == 3 ? glm::dvec3(glm::normalize(glm::vec3(world[0]))) : glm::dvec3(-glm::normalize(glm::vec3(world[2])));
            };
            for (auto handle : d.Anchor->GetAllEntitiesWith<StreamingSourceComponent>())
            {
                Entity entity(handle, d.Anchor.get());
                const auto& component = entity.GetComponent<StreamingSourceComponent>();
                if (!component.Enabled || !d.Anchor->IsActiveInHierarchy(entity)) continue;
                const glm::mat4 world = d.Anchor->GetWorldTransform(entity);
                d.Sources.push_back({ glm::dvec3(world[3]) + d.Origin, component.UseViewDirection ? forwardOf(world) : glm::dvec3(0),
                                      std::clamp(double(component.RadiusScale), 0.1, 16.0), std::clamp(double(component.Weight), 0.01, 100.0), entity.GetUUID() });
            }
            d.Sources.insert(d.Sources.end(), d.HostSources.begin(), d.HostSources.end());
            if (d.Sources.empty())
                if (auto* render = manager.GetRenderScene())
                    if (auto camera = render->GetPrimaryCameraEntity())
                    {
                        const glm::mat4 world = render->GetWorldTransform(camera);
                        d.Sources.push_back({ glm::dvec3(world[3]) + d.Origin, forwardOf(world), 1, 1, UUID(0) });
                    }
            std::erase_if(d.Sources, [](const Source& source) {
                return !std::isfinite(source.Position.x) || !std::isfinite(source.Position.y) || !std::isfinite(source.Position.z) ||
                       !std::isfinite(source.Forward.x) || !std::isfinite(source.Forward.y) || !std::isfinite(source.Forward.z);
            });
            std::stable_sort(d.Sources.begin(), d.Sources.end(), [](const Source& a, const Source& b) { return a.Weight > b.Weight; });
            if (d.Sources.size() > d.Rules.MaxSources) d.Sources.resize(d.Rules.MaxSources);
            if (!d.Sources.empty()) d.Viewer = d.Sources.front().Position;
        }
        if (!std::isfinite(d.Viewer.x) || !std::isfinite(d.Viewer.y) || !std::isfinite(d.Viewer.z)) return;
        // Floating origin: the first source too far from the scene's (0, 0, 0) moves everything back (whole cells).
        if (d.Rules.FloatingOriginDistance > 0 && !d.Sources.empty() && !d.PendingState)
        {
            const glm::dvec3 local = d.Sources.front().Position - d.Origin;
            double distance = 0;
            for (int axis = 0; axis < 3; ++axis)
                if (d.Rules.AxisMask & (1u << axis)) distance += local[axis] * local[axis];
            if (std::sqrt(distance) > d.Rules.FloatingOriginDistance) Rebase(manager, d.Sources.front().Position);
        }
        d.Select();
        if (d.PendingState)
            for (auto& cell : d.Cells) cell.Info.Desired = false;
        size_t unloads = 0;
        for (auto it = d.Order.rbegin(); it != d.Order.rend(); ++it)
        {
            auto& c = d.Cells[d.Index.at(*it)];
            if (c.Info.Desired) continue;
            // Already at rest (most of a large world, every tick): nothing to retire.
            if (!c.Info.Admitted && c.Info.Stage == WorldRuntimeStage::Dormant && !c.Job && !c.SceneRef && c.Resolve.empty() && !c.Assets.Ticket &&
                c.Assets.Textures.empty() && c.Assets.Models.empty() && c.Info.Error.empty())
            {
                c.Info.Held = c.HeldUntil > d.Tick || c.AwaitsRoom;
                continue;
            }
            if (c.Info.Admitted && c.Info.Stage != WorldRuntimeStage::Active && c.Info.Stage != WorldRuntimeStage::Failed)
            {
                // No longer wanted before it became active (the source turned back): its read, build or uploads stop.
                ++d.Counters.Cancellations;
                ++c.Info.Cancellations;
            }
            if (c.Info.Stage == WorldRuntimeStage::Active)
            {
                // Unloads are not urgent: after the first, the rest wait for a frame with time left (a capture of
                // the cell's state serializes it on this thread).
                if (unloads >= d.Rules.MaxUnloadsPerFrame || (unloads && Elapsed(start) >= d.Rules.MainThreadMilliseconds)) continue;
                if (d.CaptureOnUnload && !d.PendingState)
                {
                    std::string captureError;
                    if (!d.Capture(d.Index.at(c.Info.ID), *d.State, captureError) || !d.Loader->SetSourceOverride(c.Info.ID, d.State->Get(c.Info.ID), captureError))
                    {
                        c.Info.Error = captureError;
                        d.Counters.CheckpointError = captureError;
                        continue;
                    }
                    ++d.Counters.Captures;
                }
                // What its entities held is measured as they go (the heap they free: their components' data,
                // bodies, meshes' CPU copies) - the cell's CPU cost under MeasuredBudgets from now on.
                auto gpuTracked = [] { return MemoryStats::Get(MemoryCategory::Meshes).Bytes + MemoryStats::Get(MemoryCategory::Textures).Bytes; };
                const uint64_t gpuBefore = gpuTracked();
                const uint64_t heapBefore = MemoryStats::GetHeapInUse();
                std::vector<Entity> leaving;
                for (auto entity = c.Owned.rbegin(); entity != c.Owned.rend(); ++entity)
                    if (auto live = d.Anchor->GetEntityByUUID(*entity)) leaving.push_back(live);
                d.Anchor->DestroyEntities(leaving); // one pass over the scene order for the whole cell
                c.Owned.clear();
                const uint64_t heapAfter = MemoryStats::GetHeapInUse();
                if (heapBefore > heapAfter) d.Measured(c.Info.MeasuredCPUBytes, heapBefore - heapAfter, true);
                // (and the GPU memory only it held: its meshes - terrain tiles, foliage batches; shared assets stay cached)
                if (const uint64_t gpuAfter = gpuTracked(); gpuBefore > gpuAfter) d.Measured(c.Info.MeasuredGPUBytes, gpuBefore - gpuAfter, false);
                d.Counters.HeapBytes = heapAfter;
                d.Counters.PeakHeapBytes = std::max(d.Counters.PeakHeapBytes, heapBefore);
                d.Counters.PriorityEvictions += c.BudgetDropped;
                manager.GetEventBus().Emit("WorldCellUnloaded", CellEvent{ c.Info.ID, d.Manifest.Cells[d.Index.at(c.Info.ID)].ScenePath });
                ++unloads;
                ++d.Counters.Unloads;
                ++c.Info.Unloads;
            }
            c.Job.reset();
            c.SceneRef.reset();
            d.ReleaseAssets(c, true); // (after the staged scene: its components hold no pending texture any more)
            c.Resolve.clear();
            c.Resolved = 0;
            // What it was measured at and its history are remembered across visits.
            auto kept = c.Info;
            c.Info = { c.Info.ID, WorldRuntimeStage::Dormant, false, false, 0, 0, {} };
            c.Info.MeasuredGPUBytes = kept.MeasuredGPUBytes;
            c.Info.MeasuredCPUBytes = kept.MeasuredCPUBytes;
            c.Info.SourceBytes = kept.SourceBytes;
            c.Info.Loads = kept.Loads;
            c.Info.Unloads = kept.Unloads;
            c.Info.Cancellations = kept.Cancellations;
            c.Info.AlwaysLoaded = kept.AlwaysLoaded;
            c.Info.Priority = kept.Priority;
            c.Info.Distance = kept.Distance;
            c.Info.Held = c.HeldUntil > d.Tick || c.AwaitsRoom;
        }
        d.Recount();
        if (d.PendingState)
        {
            std::vector<UUID> retained;
            for (const auto& cell : d.Cells)
                if (cell.Info.Admitted) retained.push_back(cell.Info.ID);
            std::string restoreError;
            d.Loader->SetWanted(retained, restoreError);
            d.Loader->Poll();
            if (retained.empty())
            {
                if (d.PublishOverrides(*d.PendingState, restoreError))
                {
                    d.State = std::move(d.PendingState);
                    ++d.Counters.Restores;
                    for (auto& cell : d.Cells)
                    {
                        cell.Info.Stage = WorldRuntimeStage::Dormant;
                        cell.Info.Error.clear();
                    }
                    d.Counters.CheckpointError.clear();
                }
                else
                {
                    d.Counters.CheckpointError = restoreError;
                    d.PendingState.reset();
                }
            }
            d.UpdateNavigation();
            d.PumpQueries();
            d.Recount();
            d.Counters.LastMilliseconds = Elapsed(start);
            d.CountThreadTime(threadStart);
            d.Counters.PeakMilliseconds = std::max(d.Counters.PeakMilliseconds, d.Counters.LastMilliseconds);
            return;
        }
        d.Counters.Residency = AssetResidency::Inspect();
        auto evaluatePressure = [&] {
            const auto& memory = d.Counters.Residency;
            return d.Pressure.Update(memory.Process.Resident, memory.Process.Valid, memory.RequestedGPUBytes,
                                     d.Rules.ObservedRSSLimitBytes, d.Rules.RequestedGPULimitBytes, d.Rules.PressureResumeRatio);
        };
        d.Counters.MemoryPressure = evaluatePressure();
        // Scan on retirement, periodically, or under pressure; no wait for async work and no live eviction.
        if (unloads || ++d.Frame % 60 == 0 || d.Counters.MemoryPressure || d.RoomWanted || d.TrimAgain)
        {
            d.Trim(d.Counters.MemoryPressure || d.RoomWanted ? 0 : d.Rules.CacheEntriesPerKind);
            d.Counters.Residency = AssetResidency::Inspect();
            d.Counters.MemoryPressure = evaluatePressure();
        }
        d.Counters.PressureFrames += d.Counters.MemoryPressure;
        d.FreedSinceRelease |= unloads > 0;
        // Still over a limit and the caches have nothing more to give: one cell goes.
        if (d.Counters.MemoryPressure && d.Rules.EvictOnPressure && !unloads && d.CacheEvictionsThisFrame < d.Rules.MaxCacheEvictionsPerFrame)
        {
            const auto& memory = d.Counters.Residency;
            const bool gpuSide = d.Rules.RequestedGPULimitBytes &&
                                 static_cast<long double>(memory.RequestedGPUBytes) >= static_cast<long double>(d.Rules.RequestedGPULimitBytes) * d.Rules.PressureResumeRatio;
            if (gpuSide) d.EvictFarthest(); // tracked requests are exact and immediate
            else if (d.FreedSinceRelease)
            {
                // Observed RSS lags what was freed: the allocator keeps it. Hand it back, then wait for a fresh
                // sample (they are read at most twice a second) before deciding that a cell has to go.
                d.ReleaseFreeMemory(); // (on its helper thread)
                d.FreedSinceRelease = false;
                ++d.Counters.MemoryReleases;
                d.NextRSSAction = Clock::now() + std::chrono::milliseconds(750);
            }
            else if (Clock::now() >= d.NextRSSAction)
            {
                d.EvictFarthest();
                d.NextRSSAction = Clock::now() + std::chrono::milliseconds(750);
            }
        }
        for (auto id : d.PriorityOrder)
        {
            const size_t index = d.Index.at(id);
            auto& c = d.Cells[index];
            const auto& source = d.Manifest.Cells[index];
            if (!c.Info.Desired || c.Info.Admitted || c.Info.Stage == WorldRuntimeStage::Failed) continue;
            bool wait = false, failed = false;
            for (auto dependency : source.Dependencies)
            {
                const auto& dep = d.Cells[d.Index.at(dependency)].Info;
                wait |= !dep.Admitted;
                failed |= dep.Stage == WorldRuntimeStage::Failed;
            }
            if (failed)
            {
                d.Fail(c, "Runtime cell dependency failed");
                continue;
            }
            const uint64_t cpu = d.EstimateCPU(index), gpu = d.EstimateGPU(index);
            if (d.Counters.MemoryPressure || wait || d.Counters.Admitted >= d.Rules.MaxResidentCells ||
                d.Counters.DeclaredCPU > d.Rules.DeclaredCPUBytes || d.Counters.DeclaredGPU > d.Rules.DeclaredGPUBytes ||
                cpu > d.Rules.DeclaredCPUBytes - d.Counters.DeclaredCPU || gpu > d.Rules.DeclaredGPUBytes - d.Counters.DeclaredGPU) continue;
            c.Info.Admitted = true;
            c.ChargedCPU = cpu;
            c.ChargedGPU = gpu;
            c.Info.Stage = WorldRuntimeStage::Loading;
            ++d.Counters.Admitted;
            d.Counters.DeclaredCPU += cpu;
            d.Counters.DeclaredGPU += gpu;
        }
        std::vector<UUID> wanted;
        for (const auto& c : d.Cells)
            if (c.Info.Admitted) wanted.push_back(c.Info.ID);
        std::string error;
        d.Loader->SetPriority(d.PriorityOrder); // the reads start with the most wanted
        if (!d.Loader->SetWanted(wanted, error)) return;
        d.Loader->Poll();
        size_t activations = 0, resolved = 0;
        // Unloads this frame took their share of the main-thread budget: builds / imports wait when it is spent.
        bool advanced = unloads > 0;
        d.Recount();
        for (auto id : d.PriorityOrder)
        {
            auto& c = d.Cells[d.Index.at(id)];
            if (!c.Info.Desired || !c.Info.Admitted || c.Info.Stage == WorldRuntimeStage::Active) continue;
            const auto& source = d.Manifest.Cells[d.Index.at(id)];
            bool dependenciesActive = true, dependencyFailed = false;
            for (auto dependency : source.Dependencies)
            {
                const auto stage = d.Cells[d.Index.at(dependency)].Info.Stage;
                dependenciesActive &= stage == WorldRuntimeStage::Active;
                dependencyFailed |= stage == WorldRuntimeStage::Failed;
            }
            if (dependencyFailed)
            {
                d.Fail(c, "Runtime cell dependency failed");
                continue;
            }
            if (!dependenciesActive || d.Counters.MemoryPressure) continue;
            if (advanced && Elapsed(start) >= d.Rules.MainThreadMilliseconds) break;
            if (c.Info.Stage == WorldRuntimeStage::Loading)
            {
                auto status = d.Loader->GetStatus(id);
                c.Info.Generation = status.Generation;
                if (status.Stage == WorldCellStage::Failed)
                {
                    d.Fail(c, status.Error);
                    continue;
                }
                if (status.Stage != WorldCellStage::Ready || d.Counters.Building >= d.Rules.MaxBuildingCells) continue;
                c.Job = d.Loader->TakeReady(id, status.Generation);
                if (!c.Job) continue;
                c.Info.SourceBytes = status.SourceBytes;
                if (c.Job->GetEntityCount() > d.Rules.MaxEntitiesPerCell || c.Job->GetEntityCount() > d.Rules.MaxResidentEntities - d.Counters.Entities)
                {
                    d.Fail(c, "Resident entity budget exceeded");
                    continue;
                }
                c.Info.Entities = c.Job->GetEntityCount();
                d.Counters.Entities += c.Info.Entities;
                c.Resolved = 0;
                c.SceneRef = CreateRef<Scene>();
                c.GPUAtBuild = AssetResidency::Inspect().RequestedGPUBytes;
                c.Info.Stage = WorldRuntimeStage::Building;
                ++d.Counters.Building;
            }
            if (c.Info.Stage == WorldRuntimeStage::Building)
            {
                advanced = true;
                if (!c.Job->Build(*c.SceneRef, std::max(0.0, d.Rules.MainThreadMilliseconds - Elapsed(start)))) continue;
                if (!c.Job->GetError().empty())
                {
                    d.Fail(c, c.Job->GetError());
                    continue;
                }
                if (d.State->Get(id) && c.Job->GetReport().HasIssues())
                {
                    d.Fail(c, "Checkpoint scene contained invalid components or hierarchy");
                    continue;
                }
                const auto offset = d.CellOffset(d.Index.at(id)); // its corner in the scene: world - origin
                if (std::abs(offset.x) > 1e6 || std::abs(offset.y) > 1e6 || std::abs(offset.z) > 1e6)
                {
                    d.Fail(c, "Floating origin is required outside +/-1000000 runtime units");
                    continue;
                }
                bool invalid = false;
                for (auto entity : c.SceneRef->GetEntitiesInOrder())
                {
                    if (entity.HasComponent<SubSceneComponent>())
                    {
                        invalid = true;
                        error = "Streamed cells cannot contain SubScene components";
                        break;
                    }
                    if (manager.FindEntityByUUID(entity.GetUUID()))
                    {
                        invalid = true;
                        error = "Cell entity UUID collides with a loaded scene";
                        break;
                    }
                    if (!c.SceneRef->GetParent(entity)) entity.GetTransform().Translation += glm::vec3(offset);
                    c.Resolve.push_back(entity.GetUUID());
                }
                if (invalid)
                {
                    d.Fail(c, error);
                    continue;
                }
                c.Info.Stage = d.Stager ? WorldRuntimeStage::Staging : WorldRuntimeStage::Resolving;
                c.Job.reset();
            }
            if (c.Info.Stage == WorldRuntimeStage::Staging)
            {
                // Workers decode / parse; AsyncLoader::Update uploads within its budget. Nothing is loaded here.
                if (!d.AdvanceAssets(c, error))
                {
                    if (!error.empty()) d.Fail(c, error);
                    continue;
                }
                c.Info.Stage = WorldRuntimeStage::Resolving;
            }
            if (c.Info.Stage == WorldRuntimeStage::Resolving)
            {
                advanced = true;
                bool failed = false;
                while (c.Resolved < c.Resolve.size() && resolved < d.Rules.MaxResolveEntitiesPerFrame && (!resolved || Elapsed(start) < d.Rules.MainThreadMilliseconds))
                {
                    try
                    {
                        if (auto entity = c.SceneRef->GetEntityByUUID(c.Resolve[c.Resolved])) c.SceneRef->ResolveEntityAssets(entity);
                    }
                    catch (const std::exception& e)
                    {
                        d.Fail(c, e.what());
                        failed = true;
                        break;
                    }
                    ++c.Resolved;
                    ++resolved;
                }
                if (failed) continue;
                if (c.Resolved != c.Resolve.size() || activations >= d.Rules.MaxActivationsPerFrame) continue;
                // The import (every entity into the anchor, bodies, scripts) is one piece: it starts in a frame
                // whose budget is not spent yet - after a few frames of waiting, in any frame (no starvation).
                if (Elapsed(start) >= d.Rules.MainThreadMilliseconds && c.ImportWaits < 8)
                {
                    ++c.ImportWaits;
                    continue;
                }
                c.ImportWaits = 0;
                try
                {
                    c.Owned = d.Anchor->ImportStagedCell(*c.SceneRef, error);
                    if (!error.empty())
                    {
                        d.Fail(c, error);
                        continue;
                    }
                    c.SceneRef.reset();
                    d.ReleaseAssets(c, false); // the imported entities hold them now
                    c.Info.Stage = WorldRuntimeStage::Active;
                    // One cell builds at a time: the growth of the tracked GPU requests since it began is its own
                    // (assets, generated meshes). Remembered for the GPU limit's admission.
                    if (d.Rules.MaxBuildingCells == 1)
                        if (const uint64_t now = AssetResidency::Inspect().RequestedGPUBytes; now > c.GPUAtBuild)
                            d.Measured(c.Info.MeasuredGPUBytes, now - c.GPUAtBuild, false);
                    c.Resolve.clear();
                    manager.GetEventBus().Emit("WorldCellLoaded", CellEvent{ c.Info.ID, source.ScenePath });
                    ++activations;
                    ++d.Counters.Activations;
                    ++c.Info.Loads;
                    if (d.Counters.Building) --d.Counters.Building;
                }
                catch (const std::exception& e)
                {
                    for (auto entity : c.Owned)
                        if (auto live = d.Anchor->GetEntityByUUID(entity)) d.Anchor->DestroyEntity(live);
                    c.Owned.clear();
                    d.Fail(c, e.what());
                }
            }
        }
        d.UpdateNavigation();
        d.PumpQueries();
        // HLOD: every cell of the streamed layers in reach of a source is drawn - for real once active, else its proxy.
        if (d.HLOD)
        {
            const auto now = Clock::now();
            const double dt = d.LastTick == Clock::time_point{} ? 0.0 : std::min(0.25, std::chrono::duration<double>(now - d.LastTick).count());
            d.LastTick = now;
            static thread_local std::vector<WorldHLODRuntime::CellView> views;
            views.resize(d.Cells.size());
            for (size_t i = 0; i < d.Cells.size(); ++i)
            {
                const auto& source = d.Manifest.Cells[i];
                auto& v = views[i];
                v.Min = d.Manifest.Bounds(source).first;
                v.Distance = d.Cells[i].Distance;
                v.Active = d.Cells[i].Info.Stage == WorldRuntimeStage::Active;
                v.Selected = std::find(d.Rules.Layers.begin(), d.Rules.Layers.end(), source.Layer) != d.Rules.Layers.end();
            }
            d.HLOD->Update(views, dt, d.Origin);
            d.Counters.Proxies = d.HLOD->GetStats();
        }
        d.Counters.Origin = d.Origin;
        d.Counters.LastMilliseconds = Elapsed(start);
        d.CountThreadTime(threadStart);
        d.Counters.PeakMilliseconds = std::max(d.Counters.PeakMilliseconds, d.Counters.LastMilliseconds);
        d.Recount();
        if (d.Tick % 30 == 1)
        {
            d.Counters.HeapBytes = MemoryStats::GetHeapInUse();
            d.Counters.PeakHeapBytes = std::max(d.Counters.PeakHeapBytes, d.Counters.HeapBytes);
        }
        d.Counters.BudgetOvershootFrames += d.Counters.AccountedCPU > d.Rules.DeclaredCPUBytes || d.Counters.AccountedGPU > d.Rules.DeclaredGPUBytes;
    }

    void WorldStreaming::Clear(SceneManager& manager)
    {
        auto& d = *m_Data;
        // The proxies' GPU batch goes with the world (the anchor may outlive it - and the GL context).
        if (d.HLOD && d.Anchor->GetWorldHLOD() == d.HLOD->GetBatch()) d.Anchor->SetWorldHLOD(nullptr);
        d.HLOD.reset();
        if (auto root = d.Anchor->GetEntityByUUID(d.NavigationRoot)) d.Anchor->DestroyEntity(root);
        d.NavigationRoot = UUID(0);
        for (auto it = d.Order.rbegin(); it != d.Order.rend(); ++it)
        {
            auto& c = d.Cells[d.Index.at(*it)];
            if (c.Info.Stage == WorldRuntimeStage::Active)
            {
                for (auto entity = c.Owned.rbegin(); entity != c.Owned.rend(); ++entity)
                    if (auto live = d.Anchor->GetEntityByUUID(*entity)) d.Anchor->DestroyEntity(live);
                c.Owned.clear();
                manager.GetEventBus().Emit("WorldCellUnloaded", CellEvent{ c.Info.ID, d.Manifest.Cells[d.Index.at(c.Info.ID)].ScenePath });
            }
        }
    }
    const WorldManifest& WorldStreaming::GetManifest() const { return m_Data->Manifest; }
    const WorldStreaming::Policy& WorldStreaming::GetPolicy() const { return m_Data->Rules; }
    std::vector<WorldStreaming::CellInfo> WorldStreaming::GetCells() const
    {
        std::vector<CellInfo> info;
        for (const auto& c : m_Data->Cells) info.push_back(c.Info);
        return info;
    }
    WorldStreaming::Stats WorldStreaming::GetStats() const { return m_Data->Counters; }
    glm::dvec3 WorldStreaming::GetViewer() const { return m_Data->Viewer; }
    glm::dvec3 WorldStreaming::GetOrigin() const { return m_Data->Origin; }
    const WorldHLODRuntime* WorldStreaming::GetHLOD() const { return m_Data->HLOD.get(); }
    bool WorldStreaming::Rebase(SceneManager& manager, const glm::dvec3& world)
    {
        auto& d = *m_Data;
        if (!std::isfinite(world.x) || !std::isfinite(world.y) || !std::isfinite(world.z) || d.PendingState) return false;
        // Whole cells on the world's axes: cell corners stay exact in float and the other axes keep their values.
        glm::dvec3 next = d.Origin;
        for (int axis = 0; axis < 3; ++axis)
            if (d.Rules.AxisMask & (1u << axis))
            {
                const double size = d.Manifest.CellSize[axis];
                next[axis] = d.Manifest.Origin[axis] + std::round((world[axis] - d.Manifest.Origin[axis]) / size) * size;
            }
        const glm::dvec3 delta = next - d.Origin;
        if (delta == glm::dvec3(0)) return false;
        const auto start = Clock::now();
        const glm::vec3 shift(delta);
        // Every loaded scene (the anchor and its cells, additive scenes) and the cells staged but not imported yet.
        const auto scenes = manager.GetLoadedScenes();
        for (const auto& scene : scenes)
            if (scene) scene->ShiftOrigin(shift);
        if (std::find(scenes.begin(), scenes.end(), d.Anchor) == scenes.end()) d.Anchor->ShiftOrigin(shift);
        for (auto& c : d.Cells)
            if (c.SceneRef && (c.Info.Stage == WorldRuntimeStage::Staging || c.Info.Stage == WorldRuntimeStage::Resolving)) c.SceneRef->ShiftOrigin(shift);
        d.Origin = next;
        d.NavigationDirty = true; // the mosaic and the atlas are made again from the moved grids
        ++d.Counters.Rebases;
        d.Counters.Origin = next;
        d.Counters.LastRebaseMilliseconds = Elapsed(start);
        d.Counters.PeakRebaseMilliseconds = std::max(d.Counters.PeakRebaseMilliseconds, d.Counters.LastRebaseMilliseconds);
        ZM_CORE_INFO("World origin moved by ({:.0f}, {:.0f}, {:.0f}) to ({:.0f}, {:.0f}, {:.0f}) in {:.2f} ms", delta.x, delta.y, delta.z, next.x, next.y, next.z,
                     d.Counters.LastRebaseMilliseconds);
        manager.GetEventBus().Emit("WorldOriginShifted", OriginEvent{ delta, next });
        return true;
    }
    void WorldStreaming::SetViewerOverride(const glm::dvec3& viewer)
    {
        m_Data->Viewer = viewer;
        m_Data->Override = true;
    }
    void WorldStreaming::ClearViewerOverride() { m_Data->Override = false; }
    void WorldStreaming::SetSources(std::vector<Source> sources)
    {
        for (auto& source : sources)
        {
            source.RadiusScale = std::isfinite(source.RadiusScale) ? std::clamp(source.RadiusScale, 0.1, 16.0) : 1.0;
            source.Weight = std::isfinite(source.Weight) ? std::clamp(source.Weight, 0.01, 100.0) : 1.0;
        }
        m_Data->HostSources = std::move(sources);
    }
    std::vector<WorldStreaming::Source> WorldStreaming::GetSources() const { return m_Data->Sources; }
    bool WorldStreaming::IsCellLoaded(UUID cell) const
    {
        const auto it = m_Data->Index.find(uint64_t(cell));
        return it != m_Data->Index.end() && m_Data->Cells[it->second].Info.Stage == WorldRuntimeStage::Active;
    }
    UUID WorldStreaming::CellAt(const glm::dvec3& position) const
    {
        const auto& d = *m_Data;
        for (size_t i = 0; i < d.Manifest.Cells.size(); ++i)
        {
            const auto& cell = d.Manifest.Cells[i];
            if (std::find(d.Rules.Layers.begin(), d.Rules.Layers.end(), cell.Layer) == d.Rules.Layers.end() &&
                std::find(d.Rules.AlwaysLoadedLayers.begin(), d.Rules.AlwaysLoadedLayers.end(), cell.Layer) == d.Rules.AlwaysLoadedLayers.end()) continue;
            const auto [min, max] = d.Manifest.Bounds(cell);
            bool inside = true;
            for (int axis = 0; axis < 3 && inside; ++axis)
                if (d.Rules.AxisMask & (1u << axis)) inside = position[axis] >= min[axis] && position[axis] < max[axis];
            if (inside) return cell.ID;
        }
        return UUID(0);
    }
    void WorldStreaming::SynchronizeNavigation()
    {
        m_Data->UpdateNavigation();
        m_Data->Counters.NavigationQueries = m_Data->Queries ? m_Data->Queries->GetStats() : NavQueryQueue::Stats{};
    }
    UUID WorldStreaming::GetNavigationEntity(int dimension) const
    {
        const auto& d = *m_Data;
        return d.Rules.NavigationMode && (dimension == 0 || dimension == int(d.Rules.NavigationMode)) ? d.NavigationRoot : UUID(0);
    }
    std::shared_ptr<const NavAtlas> WorldStreaming::GetNavigationAtlas() const { return m_Data->Atlas; }
    NavRoute WorldStreaming::FindNavigationRoute(glm::vec2 from, glm::vec2 to, const NavPathOptions& options) const
    {
        if (const auto atlas = GetNavigationAtlas()) return atlas->FindRoute(from, to, options);
        NavRoute result;
        result.Status = NavPathStatus::Failed;
        return result;
    }
    uint64_t WorldStreaming::SubmitNavigationQuery(UUID id, glm::vec2 from, glm::vec2 to, const NavPathOptions& options, std::string& error)
    {
        auto& d = *m_Data;
        auto entity = d.Anchor->GetEntityByUUID(id);
        const auto* agent = entity ? entity.TryGetComponent<NavAgentComponent>() : nullptr;
        if (!d.Rules.AsyncNavigation || !agent || !agent->WorldNavigation || !agent->HasDestination || !d.Anchor->IsActiveInHierarchy(entity))
        {
            error = "Navigation request needs an active world agent";
            return 0;
        }
        if (!d.Queries)
        {
            NavQueryQueue::Limits limits;
            limits.Workers = d.Rules.NavigationQueryWorkers;
            limits.Capacity = d.Rules.NavigationQueryCapacity;
            d.Queries = std::make_unique<NavQueryQueue>(limits);
        }
        const auto serial = d.Queries->Submit(uint64_t(id), d.Atlas, from, to, options, error);
        if (serial) d.QueryEntities[uint64_t(id)] = uint32_t(entity);
        return serial;
    }
    bool WorldStreaming::HasNavigationQuery(UUID id) const { return m_Data->Queries && m_Data->Queries->Has(uint64_t(id)); }
    void WorldStreaming::CancelNavigationQuery(UUID id)
    {
        if (m_Data->Queries) m_Data->Queries->Cancel(uint64_t(id));
    }
    bool WorldStreaming::PollNavigationQuery(UUID id, NavQueryQueue::Result& result)
    {
        auto& d = *m_Data;
        if (!d.Queries || !d.Queries->Poll(uint64_t(id), result)) return false;
        auto entity = d.Anchor->GetEntityByUUID(id);
        auto* agent = entity ? entity.TryGetComponent<NavAgentComponent>() : nullptr;
        const auto binding = d.QueryEntities.find(uint64_t(id));
        const bool sameEntity = entity && binding != d.QueryEntities.end() && binding->second == uint32_t(entity);
        d.QueryEntities.erase(uint64_t(id));
        bool valid = sameEntity && d.Atlas && result.Route.Revision == d.Atlas->GetRevision() && agent && agent->WorldNavigation && agent->HasDestination && d.Anchor->IsActiveInHierarchy(entity);
        if (valid)
        {
            const auto position = d.Anchor->GetWorldPosition(entity), destination = agent->Destination;
            const bool three = d.Rules.NavigationMode == 3;
            const auto plane = [&](glm::vec3 p) { return three ? glm::vec2(p.x, p.z) : glm::vec2(p); };
            const float offset = entity.HasComponent<CharacterController3DComponent>() ? 0.f : agent->BaseOffset;
            valid = !agent->RepathRequested && result.To == plane(destination) && glm::length(result.From - plane(position)) <= .1f && d.Atlas->SameWalkableCell(result.From, plane(position)) &&
                    result.Options.SmoothAtlas == agent->SmoothPath && result.Options.MaxExpanded == int(std::clamp(agent->WorldMaxExpanded, 1u, 1048576u)) &&
                    (!three || std::abs(position.y - offset - result.Options.StartHeight) <= .2f);
        }
        if (!valid)
        {
            ++d.Counters.NavigationStaleResults;
            result = {};
            return false;
        }
        return true;
    }
    bool WorldStreaming::SetNavigationLinks(std::vector<NavTraversalLink> links, std::string& error)
    {
        if (!NavAtlas::ValidateLinks(links, error)) return false;
        m_Data->Rules.NavigationLinks = std::move(links);
        m_Data->NavigationDirty = true;
        return true;
    }
    uint64_t WorldStreaming::Enqueue(Command command, std::string& error)
    {
        auto& d = *m_Data;
        if (d.Commands.size() + (d.Writer && d.Writer->IsBusy() ? 1 : 0) >= 64 || d.NextCommand == UINT64_MAX || command.File.native().size() > 4096 ||
            int(command.Kind) < int(CommandKind::Capture) || int(command.Kind) > int(CommandKind::Remove))
        {
            error = "Invalid world command or pending queue limit reached";
            return 0;
        }
        const auto serial = ++d.NextCommand;
        d.Commands.emplace_back(serial, std::move(command));
        d.Recount();
        error.clear();
        return serial;
    }
    void WorldStreaming::SetCaptureOnUnload(bool enabled)
    {
        m_Data->CaptureOnUnload = enabled;
        m_Data->Recount();
    }
    bool WorldStreaming::CaptureCell(UUID cell, std::string& error)
    {
        auto& d = *m_Data;
        const auto it = d.Index.find(uint64_t(cell));
        if (it == d.Index.end() || d.PendingState)
        {
            error = "Unknown cell or restore pending";
            return false;
        }
        auto next = *d.State;
        if (!d.Capture(it->second, next, error) || !d.Loader->SetSourceOverride(cell, next.Get(cell), error)) return false;
        *d.State = std::move(next);
        ++d.Counters.Captures;
        d.Counters.CheckpointError.clear();
        d.Recount();
        return true;
    }
    bool WorldStreaming::SaveCheckpoint(const std::filesystem::path& file, std::string& error)
    {
        auto& d = *m_Data;
        if (d.PendingState || (d.Writer && d.Writer->IsBusy()))
        {
            error = "Restore or checkpoint write pending";
            return false;
        }
        auto next = *d.State;
        uint64_t captures = 0;
        for (size_t i = 0; i < d.Cells.size(); ++i)
            if (d.Cells[i].Info.Stage == WorldRuntimeStage::Active)
            {
                if (!d.Capture(i, next, error)) return false;
                ++captures;
            }
        if (!next.Save(file, error)) return false;
        if (!d.PublishOverrides(next, error)) return false;
        *d.State = std::move(next);
        d.Counters.Captures += captures;
        d.Counters.CheckpointError.clear();
        d.Recount();
        return true;
    }
    bool WorldStreaming::RequestRestoreCheckpoint(const std::filesystem::path& file, std::string& error)
    {
        auto& d = *m_Data;
        auto next = std::make_unique<WorldCheckpoint>(d.Manifest);
        if (!next->Load(file, error)) return false;
        // Validate all components before retiring any live cell. No assets / scripts / physics
        // are started by a non-running staging scene. GPU and runtime activation still happen later.
        std::unordered_set<uint64_t> restoredIDs, ownedIDs;
        for (const auto& cell : d.Cells)
            for (auto id : cell.Owned) ownedIDs.insert(uint64_t(id));
        for (const auto& [id, text] : next->GetCells())
        {
            (void)id;
            SceneLoadJob job;
            Scene staged;
            if (!job.ParseString(*text))
            {
                error = job.GetError();
                return false;
            }
            while (!job.Build(staged, 10))
                if (!job.GetError().empty())
                {
                    error = job.GetError();
                    return false;
                }
            if (!job.GetError().empty() || job.GetReport().HasIssues())
            {
                error = "Checkpoint component preflight failed";
                return false;
            }
            if (job.GetEntityCount() > d.Rules.MaxEntitiesPerCell)
            {
                error = "Checkpoint exceeds per-cell entity budget";
                return false;
            }
            for (auto entity : staged.GetEntitiesInOrder())
            {
                const auto key = uint64_t(entity.GetUUID());
                if (!restoredIDs.insert(key).second || (d.Anchor->GetEntityByUUID(entity.GetUUID()) && !ownedIDs.contains(key)))
                {
                    error = "Checkpoint entity UUID conflicts with another cell or persistent anchor";
                    return false;
                }
            }
        }
        d.PendingState = std::move(next);
        d.Counters.CheckpointError.clear();
        d.Recount();
        return true;
    }
    bool WorldStreaming::RequestResetToAuthored(std::string& error)
    {
        auto& d = *m_Data;
        d.PendingState = std::make_unique<WorldCheckpoint>(d.Manifest);
        error.clear();
        d.Recount();
        return true;
    }
    std::vector<UUID> WorldStreaming::GetCellEntities(UUID cell) const
    {
        const auto& d = *m_Data;
        std::vector<UUID> out;
        auto it = d.Index.find(uint64_t(cell));
        if (it != d.Index.end())
            for (auto id : d.Cells[it->second].Owned)
                if (d.Anchor->GetEntityByUUID(id)) out.push_back(id);
        return out;
    }
    bool WorldStreaming::AdoptEntity(UUID cell, UUID entity, std::string& error)
    {
        auto& d = *m_Data;
        auto it = d.Index.find(uint64_t(cell));
        auto root = d.Anchor->GetEntityByUUID(entity);
        if (it == d.Index.end() || !root || d.PendingState || d.Cells[it->second].Info.Stage != WorldRuntimeStage::Active || entity == d.NavigationRoot)
        {
            error = "Adoption needs an active cell and a live anchor entity";
            return false;
        }
        auto& target = d.Cells[it->second];
        std::vector<UUID> add;
        std::vector<Entity> pending{ root };
        while (!pending.empty())
        {
            auto e = pending.back();
            pending.pop_back();
            if (e.GetUUID() == d.NavigationRoot)
            {
                error = "Internal navigation entity cannot be adopted";
                return false;
            }
            for (size_t i = 0; i < d.Cells.size(); ++i)
                if (std::find(d.Cells[i].Owned.begin(), d.Cells[i].Owned.end(), e.GetUUID()) != d.Cells[i].Owned.end())
                {
                    if (i != it->second)
                    {
                        error = "Entity is owned by another cell";
                        return false;
                    }
                    goto owned;
                }
            add.push_back(e.GetUUID());
        owned:
            for (auto child : d.Anchor->GetChildren(e)) pending.push_back(child);
        }
        if (auto parent = d.Anchor->GetParent(root); parent && std::find(target.Owned.begin(), target.Owned.end(), parent.GetUUID()) == target.Owned.end())
        {
            error = "Adopted root parent must belong to the target cell";
            return false;
        }
        if (add.size() > d.Rules.MaxEntitiesPerCell - target.Info.Entities || add.size() > d.Rules.MaxResidentEntities - d.Counters.Entities)
        {
            error = "Adoption entity budget exceeded";
            return false;
        }
        target.Owned.insert(target.Owned.end(), add.begin(), add.end());
        target.Info.Entities += add.size();
        d.Recount();
        error.clear();
        return true;
    }
    bool WorldStreaming::RemoveCellEntity(UUID cell, UUID entity, std::string& error)
    {
        auto& d = *m_Data;
        auto it = d.Index.find(uint64_t(cell));
        auto root = d.Anchor->GetEntityByUUID(entity);
        if (it == d.Index.end() || !root || d.PendingState)
        {
            error = "Unknown cell/entity or restore pending";
            return false;
        }
        auto& target = d.Cells[it->second];
        std::vector<UUID> remove;
        std::vector<Entity> pending{ root };
        while (!pending.empty())
        {
            auto e = pending.back();
            pending.pop_back();
            if (std::find(target.Owned.begin(), target.Owned.end(), e.GetUUID()) == target.Owned.end())
            {
                error = "Subtree contains an entity outside cell ownership";
                return false;
            }
            remove.push_back(e.GetUUID());
            for (auto child : d.Anchor->GetChildren(e)) pending.push_back(child);
        }
        d.Anchor->DestroyEntity(root);
        std::erase_if(target.Owned, [&](UUID id) { return std::find(remove.begin(), remove.end(), id) != remove.end(); });
        target.Info.Entities -= std::min(target.Info.Entities, remove.size());
        d.Recount();
        error.clear();
        return true;
    }
    size_t WorldStreaming::TrimCaches()
    {
        auto& d = *m_Data;
        const auto count = d.Trim(0);
        d.Counters.Residency = AssetResidency::Inspect();
        return count;
    }
    void WorldStreaming::RetryFailures()
    {
        auto& d = *m_Data;
        std::string error;
        for (auto& c : d.Cells)
            if (c.Info.Stage == WorldRuntimeStage::Failed)
            {
                d.Loader->Invalidate(c.Info.ID, error);
                c.Info.Stage = WorldRuntimeStage::Dormant;
                c.Info.Error.clear();
                c.Info.Admitted = false;
            }
    }
    bool WorldStreaming::IsAnchor(const Scene* scene) const { return scene && m_Data->Anchor.get() == scene; }
    const char* WorldStreaming::StageName(WorldRuntimeStage stage)
    {
        switch (stage)
        {
            case WorldRuntimeStage::Dormant:   return "Dormant";
            case WorldRuntimeStage::Loading:   return "Loading";
            case WorldRuntimeStage::Building:  return "Building";
            case WorldRuntimeStage::Resolving: return "Resolving";
            case WorldRuntimeStage::Active:    return "Active";
            case WorldRuntimeStage::Failed:    return "Failed";
            case WorldRuntimeStage::Staging:   return "Staging";
        }
        return "Unknown";
    }
}
