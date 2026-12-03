#include "Zamin/Scene/WorldHLOD.h"
#include "Zamin/Core/JsonParse.h"
#include "Zamin/Renderer/FoliageHLOD.h"
#include "Zamin/Renderer/GraphicsContext.h"
#include "Zamin/Renderer/WorldHLODBatch.h"
#include "Zamin/Utils/FileSystem.h"
#include "Zamin/Utils/Image.h"

#include <nlohmann/json.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/quaternion.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <array>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <tuple>
#include <format>
#include <map>
#include <set>
#include <unordered_map>

namespace Zamin {
    namespace {
        using json = nlohmann::json;
        constexpr uint64_t FnvPrime = 1099511628211ull;
        constexpr char Magic[4] = { 'Z', 'H', 'L', 'D' };

        // ---------------------------------------------------------------- colours
        // Material colours are the shaders' sRGB-like values (the mesh / terrain shaders take pow(c, 2.2)): the palette
        // stores them as they are, in an sRGB texture, so a proxy's colour matches its source's.
        float ToLinear(float s) { return std::pow(std::clamp(s, 0.0f, 1.0f), 2.2f); }
        float ToGamma(float l) { return std::pow(std::clamp(l, 0.0f, 1.0f), 1.0f / 2.2f); }
        uint32_t Pack(const glm::vec4& color)
        {
            auto byte = [](float v) { return uint32_t(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
            return byte(color.r) | byte(color.g) << 8 | byte(color.b) << 16 | 0xffu << 24;
        }
        glm::vec3 Unpack(uint32_t c) { return { float(c & 255), float(c >> 8 & 255), float(c >> 16 & 255) }; }

        // ---------------------------------------------------------------- scene JSON
        uint64_t EntityID(const json& e, const char* key)
        {
            auto it = e.find(key);
            if (it == e.end()) return 0;
            if (it->is_number_unsigned()) return it->get<uint64_t>();
            if (it->is_number_integer() && it->get<int64_t>() > 0) return uint64_t(it->get<int64_t>());
            return 0;
        }
        glm::vec3 Vec3(const json& j, const char* key, glm::vec3 fallback)
        {
            auto it = j.find(key);
            if (it == j.end() || !it->is_array() || it->size() < 3) return fallback;
            glm::vec3 v;
            for (int i = 0; i < 3; ++i) v[i] = (*it)[i].is_number() ? (*it)[i].get<float>() : fallback[i];
            return v;
        }
        glm::vec4 Vec4(const json& j, const char* key, glm::vec4 fallback)
        {
            auto it = j.find(key);
            if (it == j.end() || !it->is_array() || it->size() < 3) return fallback;
            glm::vec4 v = fallback;
            for (size_t i = 0; i < std::min<size_t>(4, it->size()); ++i) v[int(i)] = (*it)[i].is_number() ? (*it)[i].get<float>() : fallback[int(i)];
            return v;
        }
        std::string Str(const json& j, const char* key)
        {
            auto it = j.find(key);
            return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
        }
        glm::mat4 LocalMatrix(const json& e)
        {
            auto t = e.find("Transform");
            if (t == e.end() || !t->is_object()) return glm::mat4(1);
            const glm::vec3 translation = Vec3(*t, "Translation", glm::vec3(0)), rotation = Vec3(*t, "Rotation", glm::vec3(0)), scale = Vec3(*t, "Scale", glm::vec3(1));
            return glm::translate(glm::mat4(1), translation) * glm::toMat4(glm::quat(rotation)) * glm::scale(glm::mat4(1), scale);
        }
        bool Finite(const glm::mat4& m)
        {
            for (int c = 0; c < 4; ++c)
                for (int r = 0; r < 4; ++r)
                    if (!std::isfinite(m[c][r])) return false;
            return true;
        }
        // The asset files a cell's scene references that change what its proxy looks like.
        std::set<std::string> References(const json& scene)
        {
            std::set<std::string> refs;
            if (!scene.contains("Entities") || !scene["Entities"].is_array()) return refs;
            for (const auto& e : scene["Entities"])
            {
                if (!e.is_object()) continue;
                if (auto mr = e.find("MeshRenderer"); mr != e.end() && mr->is_object())
                    for (const char* key : { "Model", "Material", "AlbedoMap" })
                        if (auto path = Str(*mr, key); !path.empty()) refs.insert(path);
                if (auto t = e.find("Terrain"); t != e.end() && t->is_object() && t->contains("Layers") && (*t)["Layers"].is_array())
                    for (const auto& layer : (*t)["Layers"])
                        if (layer.is_object())
                            if (auto path = Str(layer, "Texture"); !path.empty()) refs.insert(path);
            }
            return refs;
        }

        // ---------------------------------------------------------------- geometry
        struct Part
        {
            std::vector<MeshVertex> Vertices;
            std::vector<uint32_t> Indices;
            uint32_t Palette = 0; // the colour of every triangle (terrain: per quad in the vertices' UVs already)
            float Size = 0;       // the largest extent (meshes; 0: never clustered / dropped)
            glm::vec3 Extent{ 0 }; // per axis: the clusters follow the shape (a thin pillar keeps its sides)
            bool Clustered = true;
        };
        struct Palette
        {
            std::vector<uint32_t> Colors;
            uint32_t Of(const glm::vec4& linear)
            {
                const uint32_t packed = Pack(linear);
                for (uint32_t i = 0; i < Colors.size(); ++i)
                    if (Colors[i] == packed) return i;
                if (Colors.size() < HLODProxy::MaxPalette)
                {
                    Colors.push_back(packed);
                    return uint32_t(Colors.size() - 1);
                }
                // Full: the nearest colour there is (deterministic: the first of equals).
                uint32_t best = 0;
                float bestDistance = 1e30f;
                for (uint32_t i = 0; i < Colors.size(); ++i)
                {
                    const glm::vec3 d = Unpack(Colors[i]) - Unpack(packed);
                    if (const float distance = glm::dot(d, d); distance < bestDistance)
                    {
                        bestDistance = distance;
                        best = i;
                    }
                }
                return best;
            }
        };
        glm::vec2 PaletteUV(uint32_t index)
        {
            const float side = float(HLODProxy::PaletteSide);
            return { (float(index % HLODProxy::PaletteSide) + 0.5f) / side, (float(index / HLODProxy::PaletteSide) + 0.5f) / side };
        }
        void Transform(std::vector<MeshVertex>& vertices, const glm::mat4& m)
        {
            const glm::mat3 normal = glm::transpose(glm::inverse(glm::mat3(m)));
            for (auto& v : vertices)
            {
                v.Position = glm::vec3(m * glm::vec4(v.Position, 1));
                const glm::vec3 n = normal * v.Normal;
                v.Normal = glm::dot(n, n) > 1e-12f ? glm::normalize(n) : glm::vec3(0, 1, 0);
            }
        }
        void FlipWinding(std::vector<uint32_t>& indices)
        {
            for (size_t i = 0; i + 2 < indices.size(); i += 3) std::swap(indices[i + 1], indices[i + 2]);
        }
        float Extent(const std::vector<MeshVertex>& vertices)
        {
            AABB box = AABB::Empty();
            for (const auto& v : vertices) box.Encapsulate(v.Position);
            if (!box.IsValid()) return 0;
            const glm::vec3 size = box.GetSize();
            return std::max({ size.x, size.y, size.z });
        }
        void Box(const AABB& box, std::vector<MeshVertex>& vertices, std::vector<uint32_t>& indices)
        {
            MeshLibrary::GeneratePrimitive(PrimitiveMesh::Cube, vertices, indices);
            const glm::vec3 centre = box.GetCenter(), size = glm::max(box.GetSize(), glm::vec3(1e-3f));
            for (auto& v : vertices) v.Position = centre + v.Position * size;
        }
    }

    namespace WorldHLOD {
        uint64_t Hash(const void* data, size_t size, uint64_t seed)
        {
            uint64_t h = seed;
            const auto* bytes = static_cast<const uint8_t*>(data);
            for (size_t i = 0; i < size; ++i) h = (h ^ bytes[i]) * FnvPrime;
            return h;
        }
        uint64_t SourceHash(const std::string& sceneText, const std::filesystem::path& assets, const HLODSettings& settings)
        {
            uint64_t h = Hash("Zamin.HLOD", 10);
            const uint32_t version = FormatVersion;
            h = Hash(&version, sizeof(version), h);
            const float values[5] = { settings.ClusterSize, settings.RelativeDetail, settings.MinObjectSize, float(settings.MaxTriangles), settings.FoliageCellSize };
            h = Hash(values, sizeof(values), h);
            h = Hash(sceneText.data(), sceneText.size(), h);
            json scene = ParseJson<json>(sceneText, false);
            if (scene.is_discarded()) return h;
            for (const auto& path : References(scene))
            {
                h = Hash(path.data(), path.size(), h);
                const auto file = FileSystem::SafeJoin(assets, path);
                if (file.empty()) continue;
                std::error_code ec;
                if (!std::filesystem::is_regular_file(file, ec)) continue;
                const auto bytes = FileSystem::ReadBinaryFile(file);
                h = Hash(bytes.data(), bytes.size(), h);
            }
            return h;
        }

        void Cluster(std::vector<MeshVertex>& vertices, std::vector<uint32_t>& indices, float cell) { Cluster(vertices, indices, glm::vec3(cell)); }
        void Cluster(std::vector<MeshVertex>& vertices, std::vector<uint32_t>& indices, const glm::vec3& cell)
        {
            if (!(cell.x > 0) || !(cell.y > 0) || !(cell.z > 0) || vertices.empty()) return;
            struct Key
            {
                int64_t X, Y, Z;
                uint32_t UV; // a vertex keeps its palette entry: colours never blend
                bool operator<(const Key& o) const { return std::tie(X, Y, Z, UV) < std::tie(o.X, o.Y, o.Z, o.UV); }
            };
            std::map<Key, uint32_t> clusters;
            std::vector<glm::dvec3> sumPosition;
            std::vector<glm::vec3> sumNormal;
            std::vector<glm::vec2> uv;
            std::vector<uint32_t> count, remap(vertices.size());
            for (size_t i = 0; i < vertices.size(); ++i)
            {
                const auto& v = vertices[i];
                const glm::vec2 t = v.TexCoord * 64.0f;
                const Key key{ int64_t(std::floor(v.Position.x / cell.x)), int64_t(std::floor(v.Position.y / cell.y)), int64_t(std::floor(v.Position.z / cell.z)),
                               uint32_t(int(t.x)) | uint32_t(int(t.y)) << 16 };
                auto [it, added] = clusters.emplace(key, uint32_t(sumPosition.size()));
                if (added)
                {
                    sumPosition.emplace_back(0);
                    sumNormal.emplace_back(0);
                    uv.push_back(v.TexCoord);
                    count.push_back(0);
                }
                sumPosition[it->second] += glm::dvec3(v.Position);
                sumNormal[it->second] += v.Normal;
                ++count[it->second];
                remap[i] = it->second;
            }
            std::vector<MeshVertex> merged(sumPosition.size());
            for (size_t c = 0; c < merged.size(); ++c)
            {
                merged[c].Position = glm::vec3(sumPosition[c] / double(count[c]));
                merged[c].Normal = glm::dot(sumNormal[c], sumNormal[c]) > 1e-12f ? glm::normalize(sumNormal[c]) : glm::vec3(0, 1, 0);
                merged[c].TexCoord = uv[c];
            }
            std::vector<uint32_t> out;
            std::set<std::array<uint32_t, 3>> seen;
            for (size_t i = 0; i + 2 < indices.size(); i += 3)
            {
                const uint32_t a = remap[indices[i]], b = remap[indices[i + 1]], c = remap[indices[i + 2]];
                if (a == b || b == c || a == c) continue;
                // the same triangle twice (any rotation of its winding): once
                std::array<uint32_t, 3> canonical{ a, b, c };
                std::rotate(canonical.begin(), std::min_element(canonical.begin(), canonical.end()), canonical.end());
                if (!seen.insert(canonical).second) continue;
                out.insert(out.end(), { a, b, c });
            }
            // Only the clusters still used, in first-use order (deterministic).
            std::vector<uint32_t> used(merged.size(), UINT32_MAX);
            std::vector<MeshVertex> compact;
            for (auto& index : out)
            {
                if (used[index] == UINT32_MAX)
                {
                    used[index] = uint32_t(compact.size());
                    compact.push_back(merged[index]);
                }
                index = used[index];
            }
            vertices = std::move(compact);
            indices = std::move(out);
        }

        bool Bake(const BakeInput& input, HLODProxy& out, std::string& error)
        {
            out = {};
            out.Cell = input.Cell;
            out.Coordinate = input.Coordinate;
            out.SceneHash = Hash(input.SceneText.data(), input.SceneText.size());
            out.SourceHash = SourceHash(input.SceneText, input.Assets, input.Settings);
            const HLODSettings& s = input.Settings;
            if (!(s.ClusterSize > 0) || !(s.RelativeDetail > 0) || !(s.FoliageCellSize > 0) || s.MaxTriangles < 12)
            {
                error = "Invalid HLOD settings";
                return false;
            }
            json scene = ParseJson<json>(input.SceneText, false);
            if (scene.is_discarded() || !scene.is_object() || !scene.contains("Entities") || !scene["Entities"].is_array())
            {
                error = "The cell's scene is not a scene file";
                return false;
            }
            const json& entities = scene["Entities"];
            // World (cell-local) matrices through the parent links; inactive entities and their subtrees are left out.
            std::unordered_map<uint64_t, size_t> byID;
            for (size_t i = 0; i < entities.size(); ++i)
                if (entities[i].is_object())
                    if (const uint64_t id = EntityID(entities[i], "Entity")) byID.emplace(id, i);
            std::vector<int> state(entities.size(), 0); // 0 unknown, 1 visiting, 2 done
            std::vector<glm::mat4> world(entities.size(), glm::mat4(1));
            std::vector<bool> active(entities.size(), true);
            std::function<void(size_t)> resolve = [&](size_t i) {
                if (state[i] == 2) return;
                if (state[i] == 1)
                {
                    active[i] = false; // a cycle: not drawn
                    state[i] = 2;
                    return;
                }
                state[i] = 1;
                const json& e = entities[i];
                glm::mat4 parent(1);
                bool parentActive = true;
                if (const uint64_t p = EntityID(e, "Parent"))
                    if (auto it = byID.find(p); it != byID.end())
                    {
                        resolve(it->second);
                        parent = world[it->second];
                        parentActive = active[it->second];
                    }
                world[i] = parent * LocalMatrix(e);
                active[i] = parentActive && e.value("Active", true) && Finite(world[i]);
                state[i] = 2;
            };
            for (size_t i = 0; i < entities.size(); ++i)
                if (entities[i].is_object()) resolve(i);

            Palette palette;
            std::vector<Part> parts;
            std::unordered_map<std::string, glm::vec3> textureAverages;
            auto averageOf = [&](const std::string& path) -> glm::vec3 {
                if (path.empty()) return glm::vec3(1);
                if (auto it = textureAverages.find(path); it != textureAverages.end()) return it->second;
                glm::vec3 average(1);
                const auto file = FileSystem::SafeJoin(input.Assets, path);
                ImageData image;
                if (!file.empty() && Image::Load(file.string(), image, 4) && image.IsValid())
                {
                    glm::dvec3 sum(0);
                    const size_t pixels = size_t(image.Width) * image.Height;
                    for (size_t p = 0; p < pixels; ++p)
                        for (int c = 0; c < 3; ++c) sum[c] += ToLinear(float(image.Pixels[p * 4 + size_t(c)]) / 255.0f);
                    const glm::vec3 mean(sum / double(std::max<size_t>(1, pixels)));
                    average = { ToGamma(mean.r), ToGamma(mean.g), ToGamma(mean.b) }; // the mean light, back to the shader's scale
                }
                textureAverages.emplace(path, average);
                return average;
            };
            for (size_t i = 0; i < entities.size(); ++i)
            {
                const json& e = entities[i];
                if (!e.is_object() || !active[i]) continue;
                const glm::mat4& m = world[i];
                // ---- meshes
                if (auto mr = e.find("MeshRenderer"); mr != e.end() && mr->is_object())
                {
                    ++out.SourceObjects;
                    glm::vec4 albedo = Vec4(*mr, "Albedo", glm::vec4(1));
                    glm::vec3 emission = Vec3(*mr, "Emission", glm::vec3(0)) * mr->value("EmissionStrength", 0.0f);
                    std::string albedoMap = Str(*mr, "AlbedoMap");
                    if (const auto material = Str(*mr, "Material"); !material.empty())
                    {
                        const auto file = FileSystem::SafeJoin(input.Assets, material);
                        json mat = file.empty() ? json() : ParseJson<json>(FileSystem::ReadTextFile(file), false);
                        if (mat.is_object())
                        {
                            albedo = Vec4(mat, "Albedo", albedo);
                            emission = Vec3(mat, "Emission", glm::vec3(0)) * mat.value("EmissionStrength", 0.0f);
                            albedoMap = Str(mat, "AlbedoMap");
                        }
                    }
                    const glm::vec3 base = glm::vec3(albedo) * averageOf(albedoMap);
                    const glm::vec4 color(glm::clamp(base + emission * 0.25f, glm::vec3(0), glm::vec3(1)), 1);
                    const PrimitiveMesh type = PrimitiveMeshFromString(mr->value("Mesh", std::string("Cube")));
                    std::vector<std::pair<std::vector<MeshVertex>, std::vector<uint32_t>>> meshes;
                    std::vector<glm::vec4> colors;
                    if (type != PrimitiveMesh::Model)
                    {
                        meshes.emplace_back();
                        MeshLibrary::GeneratePrimitive(type, meshes.back().first, meshes.back().second);
                        colors.push_back(color);
                    }
                    else
                    {
                        const std::string model = Str(*mr, "Model");
                        const auto file = model.empty() ? std::filesystem::path() : FileSystem::SafeJoin(input.Assets, model);
                        std::string ext = file.extension().string();
                        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
                        std::vector<std::pair<AABB, glm::vec4>> boxes;
                        if (!file.empty() && ext == ".obj")
                        {
                            meshes.emplace_back();
                            if (!MeshLibrary::ReadOBJ(file, meshes.back().first, meshes.back().second)) meshes.pop_back();
                            else colors.push_back(color);
                        }
                        else if (!file.empty() && input.ModelParts && input.ModelParts(file, boxes))
                            for (const auto& [box, tint] : boxes)
                            {
                                meshes.emplace_back();
                                Box(box, meshes.back().first, meshes.back().second);
                                colors.push_back(glm::vec4(glm::clamp(glm::vec3(tint) * glm::vec3(albedo) + emission * 0.25f, glm::vec3(0), glm::vec3(1)), 1));
                            }
                        if (meshes.empty()) ++out.SkippedObjects;
                    }
                    for (size_t k = 0; k < meshes.size(); ++k)
                    {
                        auto& [vertices, indices] = meshes[k];
                        out.SourceTriangles += uint32_t(indices.size() / 3);
                        Transform(vertices, m);
                        if (glm::determinant(glm::mat3(m)) < 0) FlipWinding(indices);
                        Part part;
                        part.Size = Extent(vertices);
                        {
                            AABB box = AABB::Empty();
                            for (const auto& v : vertices) box.Encapsulate(v.Position);
                            part.Extent = box.IsValid() ? box.GetSize() : glm::vec3(0);
                        }
                        if (part.Size < s.MinObjectSize)
                        {
                            ++out.SkippedObjects;
                            continue;
                        }
                        part.Palette = palette.Of(colors[k]);
                        const glm::vec2 uv = PaletteUV(part.Palette);
                        for (auto& v : vertices) v.TexCoord = uv;
                        part.Vertices = std::move(vertices);
                        part.Indices = std::move(indices);
                        parts.push_back(std::move(part));
                    }
                }
                // ---- terrain: the heightfield subsampled on a grid that keeps the border samples (neighbours match)
                if (auto t = e.find("Terrain"); t != e.end() && t->is_object())
                {
                    ++out.SourceObjects;
                    const uint32_t res = std::clamp(t->value("Resolution", 65u), 2u, 257u);
                    glm::vec2 size(64);
                    if (auto it = t->find("Size"); it != t->end() && it->is_array() && it->size() == 2) size = { (*it)[0].get<float>(), (*it)[1].get<float>() };
                    std::vector<float> heights(size_t(res) * res, 0.0f);
                    if (auto it = t->find("Heights"); it != t->end() && it->is_array() && it->size() == heights.size())
                        for (size_t k = 0; k < heights.size(); ++k) heights[k] = (*it)[k].is_number() ? (*it)[k].get<float>() : 0.0f;
                    std::vector<glm::vec4> weights(heights.size(), glm::vec4(1, 0, 0, 0));
                    if (auto it = t->find("Paint"); it != t->end() && it->is_array())
                        for (const auto& p : *it)
                            if (p.is_object() && p.contains("Index") && p["Index"].is_number_unsigned() && p["Index"].get<size_t>() < weights.size())
                                weights[p["Index"].get<size_t>()] = Vec4(p, "Weight", glm::vec4(1, 0, 0, 0));
                    glm::vec3 layerColors[4] = { { 0.25f, 0.46f, 0.17f }, { 0.40f, 0.27f, 0.15f }, { 0.46f, 0.47f, 0.49f }, { 0.78f, 0.68f, 0.43f } };
                    if (auto it = t->find("Layers"); it != t->end() && it->is_array())
                        for (size_t l = 0; l < std::min<size_t>(4, it->size()); ++l)
                            if ((*it)[l].is_object()) layerColors[l] = Vec3((*it)[l], "Color", layerColors[l]) * averageOf(Str((*it)[l], "Texture"));
                    const glm::vec2 step = size / float(res - 1);
                    // The largest power-of-two stride that divides the grid and keeps the spacing within ClusterSize.
                    uint32_t stride = 1;
                    while ((res - 1) % (stride * 2) == 0 && std::max(step.x, step.y) * float(stride * 2) <= s.ClusterSize + 1e-4f) stride *= 2;
                    auto sample = [&](uint32_t x, uint32_t z) { return heights[size_t(z) * res + x]; };
                    auto position = [&](uint32_t x, uint32_t z) { return glm::vec3(float(x) * step.x, sample(x, z), float(z) * step.y); };
                    auto normalAt = [&](uint32_t x, uint32_t z) {
                        const float hl = sample(x > 0 ? x - 1 : x, z), hr = sample(x + 1 < res ? x + 1 : x, z);
                        const float hd = sample(x, z > 0 ? z - 1 : z), hu = sample(x, z + 1 < res ? z + 1 : z);
                        const float dx = (hr - hl) / (step.x * float((x > 0) + (x + 1 < res))), dz = (hu - hd) / (step.y * float((z > 0) + (z + 1 < res)));
                        return glm::normalize(glm::vec3(-dx, 1, -dz));
                    };
                    Part part;
                    part.Clustered = false;
                    out.SourceTriangles += (res - 1) * (res - 1) * 2;
                    for (uint32_t z = 0; z + stride < res; z += stride)
                        for (uint32_t x = 0; x + stride < res; x += stride)
                        {
                            // the quad's colour: the strongest layer at its first corner
                            const glm::vec4 w = weights[size_t(z) * res + x];
                            int layer = 0;
                            for (int l = 1; l < 4; ++l)
                                if (w[l] > w[layer]) layer = l;
                            const glm::vec2 uv = PaletteUV(palette.Of(glm::vec4(layerColors[layer], 1)));
                            const uint32_t base = uint32_t(part.Vertices.size());
                            for (auto [cx, cz] : { std::pair{ x, z }, std::pair{ x + stride, z }, std::pair{ x + stride, z + stride }, std::pair{ x, z + stride } })
                                part.Vertices.push_back({ position(cx, cz), normalAt(cx, cz), uv });
                            // counter-clockwise from above (+Y up)
                            part.Indices.insert(part.Indices.end(), { base, base + 2, base + 1, base, base + 3, base + 2 });
                        }
                    Transform(part.Vertices, m);
                    if (glm::determinant(glm::mat3(m)) < 0) FlipWinding(part.Indices);
                    parts.push_back(std::move(part));
                }
                // ---- packed foliage: clump pyramids (FoliageHLOD) per FoliageCellSize square
                if (auto f = e.find("Foliage"); f != e.end() && f->is_object() && f->contains("Instances") && (*f)["Instances"].is_array() && !(*f)["Instances"].empty())
                {
                    ++out.SourceObjects;
                    std::vector<glm::mat4> transforms;
                    for (const auto& item : (*f)["Instances"])
                    {
                        if (!item.is_object()) continue;
                        const float scale = item.value("Scale", 1.0f);
                        transforms.push_back(m * glm::translate(glm::mat4(1), Vec3(item, "Position", glm::vec3(0))) * glm::toMat4(glm::quat(Vec3(item, "Rotation", glm::vec3(0)))) *
                                             glm::scale(glm::mat4(1), glm::vec3(scale)));
                    }
                    std::vector<MeshVertex> prototype;
                    std::vector<uint32_t> unused;
                    MeshLibrary::GeneratePrimitive(PrimitiveMeshFromString(f->value("NearType", std::string("Cone"))), prototype, unused);
                    AABB bounds = AABB::Empty();
                    for (const auto& v : prototype) bounds.Encapsulate(v.Position);
                    if (!bounds.IsValid()) bounds = { glm::vec3(-.5f), glm::vec3(.5f) };
                    out.SourceTriangles += uint32_t(transforms.size() * unused.size() / 3);
                    const auto clumps = FoliageHLOD::Bake(transforms, bounds, s.FoliageCellSize);
                    if (clumps.IsValid() && !clumps.Indices.empty())
                    {
                        Part part;
                        part.Clustered = false;
                        part.Palette = palette.Of(glm::vec4(glm::vec3(Vec4(*f, "Tint", glm::vec4(.3f, .6f, .18f, 1))), 1));
                        const glm::vec2 uv = PaletteUV(part.Palette);
                        part.Vertices = clumps.Vertices;
                        for (auto& v : part.Vertices) v.TexCoord = uv;
                        part.Indices = clumps.Indices;
                        part.Size = 1e9f; // kept with the terrain
                        parts.push_back(std::move(part));
                    }
                }
            }
            // ---- simplify to the budget: coarser clusters first, then the smallest meshes go
            std::vector<Part> result;
            uint64_t triangles = 0;
            uint32_t collapsed = 0;
            for (float scale = 1.0f, attempt = 0; attempt < 6; ++attempt, scale *= 1.5f)
            {
                result.clear();
                triangles = 0;
                collapsed = 0;
                for (const auto& part : parts)
                {
                    Part copy = part;
                    if (copy.Clustered)
                    {
                        // ~1 / RelativeDetail clusters along each axis of the mesh's box (at most ClusterSize, at least 5 cm)
                        const glm::vec3 cell = glm::clamp(copy.Extent * s.RelativeDetail, glm::vec3(0.05f), glm::vec3(s.ClusterSize)) * scale;
                        Cluster(copy.Vertices, copy.Indices, cell);
                    }
                    if (copy.Indices.empty())
                    {
                        ++collapsed; // too small for the clusters: gone
                        continue;
                    }
                    triangles += copy.Indices.size() / 3;
                    result.push_back(std::move(copy));
                }
                if (triangles <= s.MaxTriangles) break;
            }
            out.SkippedObjects += collapsed;
            if (triangles > s.MaxTriangles)
            {
                std::vector<size_t> order(result.size());
                for (size_t k = 0; k < order.size(); ++k) order[k] = k;
                std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return result[a].Size < result[b].Size; });
                std::vector<bool> drop(result.size(), false);
                for (size_t k : order)
                {
                    if (triangles <= s.MaxTriangles) break;
                    if (!result[k].Clustered) continue; // the terrain and the foliage stay
                    triangles -= result[k].Indices.size() / 3;
                    drop[k] = true;
                    ++out.SkippedObjects;
                }
                std::vector<Part> kept;
                for (size_t k = 0; k < result.size(); ++k)
                    if (!drop[k]) kept.push_back(std::move(result[k]));
                result = std::move(kept);
            }
            AABB bounds = AABB::Empty();
            for (const auto& part : result)
            {
                const uint32_t base = uint32_t(out.Vertices.size());
                if (out.Vertices.size() + part.Vertices.size() > MaxVertices || out.Indices.size() + part.Indices.size() > MaxIndices)
                {
                    error = "The cell's proxy is too large";
                    return false;
                }
                for (const auto& v : part.Vertices) bounds.Encapsulate(v.Position);
                out.Vertices.insert(out.Vertices.end(), part.Vertices.begin(), part.Vertices.end());
                for (auto index : part.Indices) out.Indices.push_back(base + index);
            }
            out.Palette = palette.Colors;
            if (bounds.IsValid())
            {
                out.BoundsMin = bounds.Min;
                out.BoundsMax = bounds.Max;
            }
            return true;
        }

        std::filesystem::path Directory(const std::filesystem::path& worldFile)
        {
            auto dir = worldFile;
            dir.replace_extension(".hlod");
            return dir;
        }
        std::filesystem::path FileOf(const std::filesystem::path& worldFile, UUID cell)
        {
            return Directory(worldFile) / std::format("{:016x}.zhlod", uint64_t(cell));
        }

        namespace {
            struct Header
            {
                char Magic[4];
                uint32_t Version;
                uint64_t SourceHash, SceneHash, Cell;
                int32_t Coordinate[3];
                float BoundsMin[3], BoundsMax[3];
                uint32_t Vertices, Indices, Palette, SourceTriangles, SourceObjects, SkippedObjects, Reserved;
                uint64_t PayloadHash;
            };
            static_assert(sizeof(Header) == 104, "the .zhlod header has no padding");
        }
        bool Write(const std::filesystem::path& file, const HLODProxy& proxy, std::string& error)
        {
            if (proxy.Vertices.size() > MaxVertices || proxy.Indices.size() > MaxIndices || proxy.Palette.size() > HLODProxy::MaxPalette || proxy.Indices.size() % 3)
            {
                error = "The proxy is outside the format's limits";
                return false;
            }
            Header h{};
            std::memcpy(h.Magic, Magic, 4);
            h.Version = FormatVersion;
            h.SourceHash = proxy.SourceHash;
            h.SceneHash = proxy.SceneHash;
            h.Cell = uint64_t(proxy.Cell);
            for (int a = 0; a < 3; ++a)
            {
                h.Coordinate[a] = proxy.Coordinate[a];
                h.BoundsMin[a] = proxy.BoundsMin[a];
                h.BoundsMax[a] = proxy.BoundsMax[a];
            }
            h.Vertices = uint32_t(proxy.Vertices.size());
            h.Indices = uint32_t(proxy.Indices.size());
            h.Palette = uint32_t(proxy.Palette.size());
            h.SourceTriangles = proxy.SourceTriangles;
            h.SourceObjects = proxy.SourceObjects;
            h.SkippedObjects = proxy.SkippedObjects;
            std::vector<uint8_t> payload(proxy.Vertices.size() * sizeof(MeshVertex) + proxy.Indices.size() * 4 + proxy.Palette.size() * 4);
            uint8_t* p = payload.data();
            if (!proxy.Vertices.empty()) std::memcpy(p, proxy.Vertices.data(), proxy.Vertices.size() * sizeof(MeshVertex));
            p += proxy.Vertices.size() * sizeof(MeshVertex);
            if (!proxy.Indices.empty()) std::memcpy(p, proxy.Indices.data(), proxy.Indices.size() * 4);
            p += proxy.Indices.size() * 4;
            if (!proxy.Palette.empty()) std::memcpy(p, proxy.Palette.data(), proxy.Palette.size() * 4);
            h.PayloadHash = Hash(payload.data(), payload.size());
            std::vector<uint8_t> bytes(sizeof(Header) + payload.size());
            std::memcpy(bytes.data(), &h, sizeof(Header));
            if (!payload.empty()) std::memcpy(bytes.data() + sizeof(Header), payload.data(), payload.size());
            std::error_code ec;
            std::filesystem::create_directories(file.parent_path(), ec);
            if (!FileSystem::WriteBinaryFileAtomic(file, bytes.data(), bytes.size()))
            {
                error = "Cannot write " + file.filename().string();
                return false;
            }
            return true;
        }
        bool Read(const std::filesystem::path& file, HLODProxy& proxy, std::string& error, bool headerOnly)
        {
            proxy = {};
            std::error_code ec;
            const auto size = std::filesystem::file_size(file, ec);
            if (ec || size < sizeof(Header) || size > (uint64_t(256) << 20))
            {
                error = ec ? "No proxy file" : "Not a proxy file";
                return false;
            }
            std::vector<uint8_t> bytes;
            if (headerOnly)
            {
                FILE* in = std::fopen(file.c_str(), "rb");
                if (!in)
                {
                    error = "Cannot read " + file.filename().string();
                    return false;
                }
                bytes.resize(sizeof(Header));
                const bool ok = std::fread(bytes.data(), 1, bytes.size(), in) == bytes.size();
                std::fclose(in);
                if (!ok)
                {
                    error = "Truncated proxy file";
                    return false;
                }
            }
            else bytes = FileSystem::ReadBinaryFile(file);
            if (bytes.size() < sizeof(Header))
            {
                error = "Truncated proxy file";
                return false;
            }
            Header h;
            std::memcpy(&h, bytes.data(), sizeof(Header));
            if (std::memcmp(h.Magic, Magic, 4) != 0)
            {
                error = "Not a proxy file";
                return false;
            }
            if (h.Version != FormatVersion)
            {
                error = std::format("Proxy format {} (this engine reads {}): bake it again", h.Version, FormatVersion);
                return false;
            }
            if (h.Vertices > MaxVertices || h.Indices > MaxIndices || h.Indices % 3 || h.Palette > HLODProxy::MaxPalette)
            {
                error = "Proxy counts are outside the format's limits";
                return false;
            }
            proxy.Cell = UUID(h.Cell);
            proxy.SourceHash = h.SourceHash;
            proxy.SceneHash = h.SceneHash;
            for (int a = 0; a < 3; ++a)
            {
                proxy.Coordinate[a] = h.Coordinate[a];
                proxy.BoundsMin[a] = h.BoundsMin[a];
                proxy.BoundsMax[a] = h.BoundsMax[a];
            }
            proxy.SourceTriangles = h.SourceTriangles;
            proxy.SourceObjects = h.SourceObjects;
            proxy.SkippedObjects = h.SkippedObjects;
            const uint64_t payload = uint64_t(h.Vertices) * sizeof(MeshVertex) + uint64_t(h.Indices) * 4 + uint64_t(h.Palette) * 4;
            if (size != sizeof(Header) + payload)
            {
                error = "Truncated proxy file";
                return false;
            }
            if (headerOnly) return true;
            if (Hash(bytes.data() + sizeof(Header), size_t(payload)) != h.PayloadHash)
            {
                error = "Corrupt proxy file";
                return false;
            }
            const uint8_t* p = bytes.data() + sizeof(Header);
            proxy.Vertices.resize(h.Vertices);
            if (h.Vertices) std::memcpy(proxy.Vertices.data(), p, size_t(h.Vertices) * sizeof(MeshVertex));
            p += size_t(h.Vertices) * sizeof(MeshVertex);
            proxy.Indices.resize(h.Indices);
            if (h.Indices) std::memcpy(proxy.Indices.data(), p, size_t(h.Indices) * 4);
            p += size_t(h.Indices) * 4;
            proxy.Palette.resize(h.Palette);
            if (h.Palette) std::memcpy(proxy.Palette.data(), p, size_t(h.Palette) * 4);
            for (auto index : proxy.Indices)
                if (index >= h.Vertices)
                {
                    proxy = {};
                    error = "Proxy index out of range";
                    return false;
                }
            for (const auto& v : proxy.Vertices)
                if (!std::isfinite(v.Position.x) || !std::isfinite(v.Position.y) || !std::isfinite(v.Position.z) || !std::isfinite(v.TexCoord.x) || !std::isfinite(v.TexCoord.y))
                {
                    proxy = {};
                    error = "Proxy vertex is not finite";
                    return false;
                }
            return true;
        }
        const char* StateName(ProxyState state)
        {
            switch (state)
            {
                case ProxyState::Missing: return "missing";
                case ProxyState::Stale:   return "stale";
                case ProxyState::Current: return "current";
                default:                  return "invalid";
            }
        }
        ProxyState Inspect(const std::filesystem::path& worldFile, UUID cell, uint64_t sourceHash, HLODProxy* header)
        {
            const auto file = FileOf(worldFile, cell);
            std::error_code ec;
            if (!std::filesystem::is_regular_file(file, ec)) return ProxyState::Missing;
            HLODProxy proxy;
            std::string error;
            if (!Read(file, proxy, error, true))
            {
                // another format version is a stale proxy (baking again fixes it), garbage is invalid
                return error.starts_with("Proxy format") ? ProxyState::Stale : ProxyState::Invalid;
            }
            if (header) *header = proxy;
            return proxy.SourceHash == sourceHash ? ProxyState::Current : ProxyState::Stale;
        }
        CookReport Cook(const std::filesystem::path& assets, const std::filesystem::path& worldFile, const WorldManifest& manifest, const HLODSettings& settings,
                        bool onlyStale, const std::vector<UUID>& cells, const ModelPartsFn& modelParts)
        {
            CookReport report;
            const auto start = std::chrono::steady_clock::now();
            for (const auto& cell : manifest.Cells)
            {
                if (!cells.empty() && std::find(cells.begin(), cells.end(), cell.ID) == cells.end()) continue;
                const auto scene = WorldManifest::ResolveScene(assets, cell);
                std::error_code ec;
                if (scene.empty() || !std::filesystem::is_regular_file(scene, ec))
                {
                    ++report.Failed;
                    if (report.FirstError.empty()) report.FirstError = "Missing cell scene: " + cell.ScenePath;
                    continue;
                }
                BakeInput input;
                input.SceneText = FileSystem::ReadTextFile(scene);
                input.Assets = assets;
                input.Settings = settings;
                input.ModelParts = modelParts;
                input.Cell = cell.ID;
                input.Coordinate = cell.Coordinate;
                if (onlyStale && Inspect(worldFile, cell.ID, SourceHash(input.SceneText, assets, settings)) == ProxyState::Current)
                {
                    ++report.UpToDate;
                    continue;
                }
                HLODProxy proxy;
                std::string error;
                if (!Bake(input, proxy, error) || !Write(FileOf(worldFile, cell.ID), proxy, error))
                {
                    ++report.Failed;
                    if (report.FirstError.empty()) report.FirstError = cell.ScenePath + ": " + error;
                    continue;
                }
                ++report.Baked;
                report.Triangles += proxy.GetTriangleCount();
                report.Bytes += proxy.GetByteSize();
            }
            report.Milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            return report;
        }
    }

    // -------------------------------------------------------------------- the runtime
    WorldHLODRuntime::WorldHLODRuntime(const std::filesystem::path& worldFile, const std::filesystem::path& assets, const WorldManifest& manifest, Settings settings)
        : m_World(worldFile), m_Assets(assets), m_Manifest(manifest), m_Settings(settings)
    {
        m_Slots.resize(manifest.Cells.size());
        std::error_code ec;
        for (size_t i = 0; i < manifest.Cells.size(); ++i)
        {
            const bool exists = std::filesystem::is_regular_file(WorldHLOD::FileOf(worldFile, manifest.Cells[i].ID), ec);
            m_Slots[i].Missing = !exists;
            m_Stats.Available += exists;
        }
        if (GraphicsContext::GetInfo().Valid) m_Batch = CreateRef<WorldHLODBatch>();
        m_Thread = std::thread([this] { Worker(); });
    }
    WorldHLODRuntime::~WorldHLODRuntime()
    {
        {
            std::lock_guard lock(m_Mutex);
            m_Quit = true;
        }
        m_Wake.notify_all();
        if (m_Thread.joinable()) m_Thread.join();
    }
    void WorldHLODRuntime::Worker()
    {
        for (;;)
        {
            std::pair<size_t, uint64_t> request;
            {
                std::unique_lock lock(m_Mutex);
                m_Wake.wait(lock, [&] { return m_Quit || !m_Requests.empty(); });
                if (m_Quit) return;
                request = m_Requests.front();
                m_Requests.pop_front();
            }
            const auto& cell = m_Manifest.Cells[request.first];
            auto proxy = std::make_unique<HLODProxy>();
            std::string error;
            bool stale = false;
            if (!WorldHLOD::Read(WorldHLOD::FileOf(m_World, cell.ID), *proxy, error)) proxy.reset();
            else
            {
                // The cheap check: the cell's scene text as it is now (a referenced texture's edit is the editor's to see).
                const auto scene = WorldManifest::ResolveScene(m_Assets, cell);
                const std::string text = scene.empty() ? std::string() : FileSystem::ReadTextFile(scene);
                stale = WorldHLOD::Hash(text.data(), text.size()) != proxy->SceneHash;
            }
            std::lock_guard lock(m_Mutex);
            m_Done.emplace_back(request.first, request.second, std::move(proxy), stale);
        }
    }
    bool WorldHLODRuntime::IsResident(size_t cell) const { return cell < m_Slots.size() && m_Slots[cell].Stage == Slot::State::Resident; }
    uint32_t WorldHLODRuntime::GetFadeLevel(size_t cell) const
    {
        if (!IsResident(cell)) return 0;
        return uint32_t(std::ceil(double(m_Slots[cell].Fade) * WorldHLODBatch::FadeLevels - 1e-6));
    }
    void WorldHLODRuntime::Update(const std::vector<CellView>& cells, double dt, const glm::dvec3& origin)
    {
        const auto start = std::chrono::steady_clock::now();
        const size_t n = std::min(cells.size(), m_Slots.size());
        // Reads that finished.
        decltype(m_Done) done;
        {
            std::lock_guard lock(m_Mutex);
            done.swap(m_Done);
        }
        for (auto& [index, generation, proxy, stale] : done)
        {
            auto& slot = m_Slots[index];
            if (slot.Stage != Slot::State::Queued || slot.Generation != generation) continue; // cancelled meanwhile
            ++m_Stats.Reads;
            if (!proxy)
            {
                slot.Stage = Slot::State::None;
                slot.Missing = true;
                ++m_Stats.FailedProxies;
                continue;
            }
            m_Stats.StaleProxies += stale;
            slot.Bytes = proxy->GetByteSize(); // on the GPU once uploaded (its CPU copy is dropped then), until then on the CPU
            slot.Triangles = proxy->GetTriangleCount();
            slot.Proxy = std::move(proxy);
            slot.Stage = Slot::State::Ready;
        }
        // What is wanted: the streamed layers' cells within the distance (a resident one is kept up to 10 % beyond).
        auto wanted = [&](size_t i) {
            const double reach = m_Slots[i].Stage == Slot::State::None ? m_Settings.Distance : m_Settings.Distance * 1.1;
            return cells[i].Selected && cells[i].Distance <= reach;
        };
        auto release = [&](size_t i) {
            auto& slot = m_Slots[i];
            if (slot.GPUSlot >= 0 && m_Batch) m_Batch->Remove(slot.GPUSlot);
            if (slot.Stage == Slot::State::Resident) ++m_Stats.Evictions;
            slot.GPUSlot = -1;
            slot.Proxy.reset();
            slot.Bytes = 0;
            slot.Triangles = 0;
            slot.Fade = 0;
            slot.Stage = Slot::State::None;
            ++slot.Generation; // a queued read of it is dropped when it arrives
        };
        std::vector<std::pair<double, size_t>> toRead;
        for (size_t i = 0; i < n; ++i)
        {
            auto& slot = m_Slots[i];
            if (!wanted(i))
            {
                if (slot.Stage != Slot::State::None) release(i);
                continue;
            }
            if (slot.Stage == Slot::State::None && !slot.Missing) toRead.emplace_back(cells[i].Distance, i);
        }
        // The budget: the farthest resident / read proxies go first.
        uint64_t bytes = 0;
        std::vector<std::pair<double, size_t>> held;
        for (size_t i = 0; i < n; ++i)
            if (m_Slots[i].Stage == Slot::State::Resident || m_Slots[i].Stage == Slot::State::Ready)
            {
                bytes += m_Slots[i].Bytes;
                held.emplace_back(cells[i].Distance, i);
            }
        std::sort(held.begin(), held.end(), std::greater<>());
        for (const auto& [distance, i] : held)
        {
            if (bytes <= m_Settings.MaxBytes) break;
            (void)distance;
            bytes -= m_Slots[i].Bytes;
            release(i);
        }
        // New reads, the nearest first (a few in flight: a turn of the source re-ranks them).
        std::sort(toRead.begin(), toRead.end());
        {
            std::lock_guard lock(m_Mutex);
            size_t inFlight = 0;
            for (const auto& slot : m_Slots) inFlight += slot.Stage == Slot::State::Queued;
            for (const auto& [distance, i] : toRead)
            {
                if (inFlight >= 16) break;
                (void)distance;
                auto& slot = m_Slots[i];
                slot.Stage = Slot::State::Queued;
                slot.Generation = ++m_Generation;
                m_Requests.emplace_back(i, slot.Generation);
                ++inFlight;
            }
        }
        m_Wake.notify_one();
        // The floating origin: the batch moves with it. Far from its anchor (8 km: float precision of the stored
        // positions) the batch starts again from the files - the proxies are read and uploaded anew.
        if (m_Batch)
        {
            if (m_Batch->HasAnchor() && glm::length(m_Batch->GetAnchor() - origin) > 8192.0)
            {
                for (size_t i = 0; i < n; ++i)
                    if (m_Slots[i].Stage == Slot::State::Resident || m_Slots[i].Stage == Slot::State::Ready) release(i);
                m_Batch->Clear();
                ++m_Stats.Reanchors;
            }
            m_Batch->SetOrigin(origin);
        }
        // Uploads, the nearest first.
        std::vector<std::pair<double, size_t>> ready;
        for (size_t i = 0; i < n; ++i)
            if (m_Slots[i].Stage == Slot::State::Ready) ready.emplace_back(cells[i].Distance, i);
        std::sort(ready.begin(), ready.end());
        for (size_t k = 0; k < ready.size() && k < m_Settings.MaxUploadsPerFrame; ++k)
        {
            auto& slot = m_Slots[ready[k].second];
            if (m_Batch)
            {
                slot.GPUSlot = m_Batch->Add(*slot.Proxy, cells[ready[k].second].Min);
                slot.Proxy.reset(); // the GPU has it
            }
            slot.Stage = Slot::State::Resident;
            // A proxy appears whole for a cell that is not drawn for real, hidden for one that is.
            slot.Fade = cells[ready[k].second].Active ? 0.0f : 1.0f;
            ++m_Stats.Uploads;
        }
        // The swap: drawn whole while the cell is not active (the tick it unloads too), dithered out once it is.
        m_Stats.Resident = m_Stats.Visible = m_Stats.Fading = m_Stats.Reading = 0;
        m_Stats.ResidentBytes = 0;
        m_Stats.VisibleTriangles = 0;
        bool gap = false;
        for (size_t i = 0; i < n; ++i)
        {
            auto& slot = m_Slots[i];
            m_Stats.Reading += slot.Stage == Slot::State::Queued;
            if (slot.Stage == Slot::State::Resident)
            {
                ++m_Stats.Resident;
                m_Stats.ResidentBytes += slot.Bytes;
                if (!cells[i].Active)
                {
                    if (slot.Fade <= 0.0f) ++m_Stats.Shows;
                    slot.Fade = 1.0f;
                }
                else if (slot.Fade > 0.0f)
                {
                    slot.Fade = m_Settings.FadeSeconds > 0 ? float(std::max(0.0, double(slot.Fade) - dt / m_Settings.FadeSeconds)) : 0.0f;
                    if (slot.Fade <= 0.0f) ++m_Stats.Swaps;
                }
                const uint32_t level = GetFadeLevel(i);
                if (m_Batch && slot.GPUSlot >= 0) m_Batch->SetFade(slot.GPUSlot, level);
                if (level)
                {
                    ++m_Stats.Visible;
                    m_Stats.Fading += level < WorldHLODBatch::FadeLevels;
                    m_Stats.VisibleTriangles += slot.Triangles;
                }
            }
            // A gap: a cell in reach that was drawn last tick (for real or as a proxy) is drawn by neither now.
            const bool drawn = cells[i].Active || GetFadeLevel(i) > 0;
            if (slot.WasDrawn && !drawn && cells[i].Selected && cells[i].Distance <= m_Settings.Distance)
            {
                ++m_Stats.GapCells;
                gap = true;
            }
            slot.WasDrawn = drawn;
        }
        m_Stats.GapFrames += gap;
        m_Stats.PeakResidentBytes = std::max(m_Stats.PeakResidentBytes, m_Stats.ResidentBytes);
        m_Stats.LastMilliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        m_Stats.PeakMilliseconds = std::max(m_Stats.PeakMilliseconds, m_Stats.LastMilliseconds);
    }
}
