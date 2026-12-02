#include "Zamin/Renderer/WorldHLODBatch.h"
#include "Zamin/Renderer/Shader.h"
#include "Zamin/Renderer/Texture.h"
#include "Zamin/Scene/WorldHLOD.h"
#include "Zamin/Platform/OpenGL/GLObjects.h"
#include <glad/glad.h>
#include <atomic>
#include <algorithm>
#include <glm/gtc/matrix_transform.hpp>

namespace Zamin {
    namespace {
        std::atomic<uint64_t> s_LiveBatches{ 0 };
        constexpr uint32_t InitialVertices = 64 * 1024, InitialIndices = 192 * 1024;
    }
    uint64_t WorldHLODBatch::GetLiveBatches() { return s_LiveBatches.load(); }

    bool WorldHLODBatch::Allocator::Allocate(uint32_t count, uint32_t& first)
    {
        // First fit (the proxies of a world are alike: little fragmentation).
        for (auto it = Free.begin(); it != Free.end(); ++it)
            if (it->second >= count)
            {
                first = it->first;
                const uint32_t rest = it->second - count;
                Free.erase(it);
                if (rest) Free[first + count] = rest;
                return true;
            }
        return false;
    }
    void WorldHLODBatch::Allocator::Release(uint32_t first, uint32_t count)
    {
        if (!count) return;
        auto it = Free.emplace(first, count).first;
        // Coalesce with the neighbours.
        if (auto next = std::next(it); next != Free.end() && it->first + it->second == next->first)
        {
            it->second += next->second;
            Free.erase(next);
        }
        if (it != Free.begin())
            if (auto prev = std::prev(it); prev->first + prev->second == it->first)
            {
                prev->second += it->second;
                Free.erase(it);
            }
    }
    void WorldHLODBatch::Allocator::Grow(uint32_t capacity)
    {
        if (capacity <= Capacity) return;
        Release(Capacity, capacity - Capacity);
        Capacity = capacity;
    }

    WorldHLODBatch::WorldHLODBatch()
    {
        ++s_LiveBatches;
        TextureSpecification spec;
        spec.Width = spec.Height = AtlasSize;
        spec.Filter = TextureFilter::Nearest; // palette texels: no bleeding between colours (a triangle samples one texel)
        spec.Wrap = TextureWrap::ClampToEdge;
        spec.GenerateMips = false;
        spec.SRGB = true;
        m_Material.AlbedoMap = Texture2D::Create(spec);
        m_Material.Albedo = glm::vec4(1);
        m_Material.Roughness = 0.9f;
        m_Material.Metallic = 0.0f;
        std::vector<uint32_t> grey(size_t(AtlasSize) * AtlasSize, 0xff808080u);
        m_Material.AlbedoMap->SetData(grey.data(), uint32_t(grey.size() * 4));
        GL::GenVertexArrays(1, &m_VAO);
        Reserve(InitialVertices, InitialIndices);
    }
    WorldHLODBatch::~WorldHLODBatch()
    {
        --s_LiveBatches;
        if (m_VBO) GL::DeleteBuffers(1, &m_VBO);
        if (m_IBO) GL::DeleteBuffers(1, &m_IBO);
        if (m_VAO) GL::DeleteVertexArrays(1, &m_VAO);
    }
    void WorldHLODBatch::Reserve(uint32_t vertices, uint32_t indices)
    {
        auto grow = [](uint32_t& buffer, GLenum target, uint64_t oldBytes, uint64_t newBytes) {
            GLuint next = 0;
            GL::GenBuffers(1, &next);
            glBindBuffer(GL_COPY_WRITE_BUFFER, next);
            glBufferData(GL_COPY_WRITE_BUFFER, GLsizeiptr(newBytes), nullptr, GL_DYNAMIC_DRAW);
            if (buffer && oldBytes)
            {
                glBindBuffer(GL_COPY_READ_BUFFER, buffer);
                glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0, 0, GLsizeiptr(oldBytes));
                glBindBuffer(GL_COPY_READ_BUFFER, 0);
            }
            glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
            if (buffer) GL::DeleteBuffers(1, &buffer);
            buffer = next;
            (void)target;
        };
        bool changed = false;
        if (vertices > m_VertexSpace.Capacity)
        {
            grow(m_VBO, GL_ARRAY_BUFFER, uint64_t(m_VertexSpace.Capacity) * sizeof(MeshVertex), uint64_t(vertices) * sizeof(MeshVertex));
            m_VertexSpace.Grow(vertices);
            changed = true;
        }
        if (indices > m_IndexSpace.Capacity)
        {
            grow(m_IBO, GL_ELEMENT_ARRAY_BUFFER, uint64_t(m_IndexSpace.Capacity) * 4, uint64_t(indices) * 4);
            m_IndexSpace.Grow(indices);
            changed = true;
        }
        if (!changed) return;
        glBindVertexArray(m_VAO);
        glBindBuffer(GL_ARRAY_BUFFER, m_VBO);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(MeshVertex), (const void*)offsetof(MeshVertex, Position));
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(MeshVertex), (const void*)offsetof(MeshVertex, Normal));
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(MeshVertex), (const void*)offsetof(MeshVertex, TexCoord));
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_IBO);
        glBindVertexArray(0);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        m_Stats.GPUBytes = uint64_t(m_VertexSpace.Capacity) * sizeof(MeshVertex) + uint64_t(m_IndexSpace.Capacity) * 4 + uint64_t(AtlasSize) * AtlasSize * 4;
    }
    int WorldHLODBatch::Add(const HLODProxy& proxy, const glm::dvec3& corner)
    {
        if (proxy.Indices.empty() || proxy.Vertices.empty() || proxy.Palette.size() > HLODProxy::MaxPalette) return -1;
        uint32_t tile;
        if (!m_FreeTiles.empty())
        {
            tile = m_FreeTiles.back();
            m_FreeTiles.pop_back();
        }
        else if (m_NextTile < TilesPerRow * TilesPerRow) tile = m_NextTile++;
        else return -1;
        const uint32_t vertexCount = uint32_t(proxy.Vertices.size()), indexCount = uint32_t(proxy.Indices.size());
        uint32_t firstVertex = 0, firstIndex = 0;
        while (!m_VertexSpace.Allocate(vertexCount, firstVertex)) Reserve(std::max(m_VertexSpace.Capacity * 2, m_VertexSpace.Capacity + vertexCount), m_IndexSpace.Capacity);
        while (!m_IndexSpace.Allocate(indexCount, firstIndex)) Reserve(m_VertexSpace.Capacity, std::max(m_IndexSpace.Capacity * 2, m_IndexSpace.Capacity + indexCount));
        if (!m_Anchored)
        {
            m_Anchor = corner;
            m_Anchored = true;
        }
        const glm::vec3 offset(corner - m_Anchor);
        const glm::vec2 tileOrigin(float(tile % TilesPerRow) * TileSide, float(tile / TilesPerRow) * TileSide);
        std::vector<MeshVertex> vertices(proxy.Vertices);
        AABB bounds = AABB::Empty();
        for (auto& v : vertices)
        {
            v.Position += offset;
            bounds.Encapsulate(v.Position);
            // tile-space (0..1) -> the atlas
            v.TexCoord = (tileOrigin + v.TexCoord * float(TileSide)) / float(AtlasSize);
        }
        std::vector<uint32_t> indices(proxy.Indices);
        for (auto& i : indices) i += firstVertex;
        glBindBuffer(GL_ARRAY_BUFFER, m_VBO);
        glBufferSubData(GL_ARRAY_BUFFER, GLintptr(uint64_t(firstVertex) * sizeof(MeshVertex)), GLsizeiptr(vertices.size() * sizeof(MeshVertex)), vertices.data());
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glBindBuffer(GL_COPY_WRITE_BUFFER, m_IBO);
        glBufferSubData(GL_COPY_WRITE_BUFFER, GLintptr(uint64_t(firstIndex) * 4), GLsizeiptr(indices.size() * 4), indices.data());
        glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
        uint32_t texels[TileSide * TileSide];
        for (uint32_t i = 0; i < TileSide * TileSide; ++i) texels[i] = i < proxy.Palette.size() ? proxy.Palette[i] : 0xff808080u;
        glBindTexture(GL_TEXTURE_2D, m_Material.AlbedoMap->GetRendererID());
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexSubImage2D(GL_TEXTURE_2D, 0, GLint(tileOrigin.x), GLint(tileOrigin.y), TileSide, TileSide, GL_RGBA, GL_UNSIGNED_BYTE, texels);
        glBindTexture(GL_TEXTURE_2D, 0);
        int slot;
        if (!m_FreeEntries.empty())
        {
            slot = int(m_FreeEntries.back());
            m_FreeEntries.pop_back();
        }
        else
        {
            slot = int(m_Entries.size());
            m_Entries.emplace_back();
        }
        auto& e = m_Entries[size_t(slot)];
        e.Used = true;
        e.Vertices = { firstVertex, vertexCount };
        e.Indices = { firstIndex, indexCount };
        e.Tile = tile;
        e.Fade = 0;
        e.Bounds = bounds;
        ++m_Stats.Slots;
        return slot;
    }
    void WorldHLODBatch::Remove(int slot)
    {
        if (slot < 0 || size_t(slot) >= m_Entries.size() || !m_Entries[size_t(slot)].Used) return;
        auto& e = m_Entries[size_t(slot)];
        m_VertexSpace.Release(e.Vertices.First, e.Vertices.Count);
        m_IndexSpace.Release(e.Indices.First, e.Indices.Count);
        m_FreeTiles.push_back(e.Tile);
        e = {};
        m_FreeEntries.push_back(uint32_t(slot));
        --m_Stats.Slots;
    }
    void WorldHLODBatch::Clear()
    {
        for (size_t i = 0; i < m_Entries.size(); ++i)
            if (m_Entries[i].Used) Remove(int(i));
        m_Anchored = false;
    }
    void WorldHLODBatch::SetFade(int slot, uint32_t level)
    {
        if (slot >= 0 && size_t(slot) < m_Entries.size() && m_Entries[size_t(slot)].Used) m_Entries[size_t(slot)].Fade = std::min(level, FadeLevels);
    }
    uint32_t WorldHLODBatch::GetFade(int slot) const
    {
        return slot >= 0 && size_t(slot) < m_Entries.size() && m_Entries[size_t(slot)].Used ? m_Entries[size_t(slot)].Fade : 0;
    }
    glm::mat4 WorldHLODBatch::GetModel() const { return glm::translate(glm::mat4(1), glm::vec3(m_Anchor - m_Origin)); }
    AABB WorldHLODBatch::GetBounds() const
    {
        AABB bounds = AABB::Empty();
        for (const auto& e : m_Entries)
            if (e.Used && e.Fade) bounds.Encapsulate(e.Bounds);
        if (!bounds.IsValid()) return bounds;
        const glm::vec3 shift(m_Anchor - m_Origin);
        return { bounds.Min + shift, bounds.Max + shift };
    }
    void WorldHLODBatch::Cull(const Frustum& frustum)
    {
        const glm::vec3 shift(m_Anchor - m_Origin);
        for (uint32_t level = 0; level <= FadeLevels; ++level)
        {
            m_Counts[level].clear();
            m_Offsets[level].clear();
        }
        m_Stats.Visible = m_Stats.Drawn = m_Stats.Triangles = 0;
        for (const auto& e : m_Entries)
        {
            if (!e.Used || !e.Fade) continue;
            ++m_Stats.Visible;
            if (!frustum.Intersects(AABB{ e.Bounds.Min + shift, e.Bounds.Max + shift })) continue;
            m_Counts[e.Fade].push_back(int(e.Indices.Count));
            m_Offsets[e.Fade].push_back((const void*)(uintptr_t(e.Indices.First) * 4));
            ++m_Stats.Drawn;
            m_Stats.Triangles += e.Indices.Count / 3;
        }
    }
    uint32_t WorldHLODBatch::Draw(Shader& shader)
    {
        uint32_t draws = 0;
        for (uint32_t level = 1; level <= FadeLevels; ++level)
        {
            if (m_Counts[level].empty()) continue;
            if (!draws) glBindVertexArray(m_VAO);
            // The proxy's half of the dither (the shader's foliage HLOD crossfade): -1 - t; -2 draws it whole.
            shader.SetFloat("u_LODFade", -1.0f - float(level) / float(FadeLevels));
            glMultiDrawElements(GL_TRIANGLES, m_Counts[level].data(), GL_UNSIGNED_INT, m_Offsets[level].data(), GLsizei(m_Counts[level].size()));
            ++draws;
        }
        if (draws)
        {
            shader.SetFloat("u_LODFade", 0.0f);
            glBindVertexArray(0);
        }
        m_Stats.Draws = draws;
        return draws;
    }
}
