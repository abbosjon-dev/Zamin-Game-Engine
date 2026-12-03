#include "Zamin/Renderer/GPULightClusters.h"

#include "Zamin/Core/Log.h"
#include "Zamin/Platform/OpenGL/GLObjects.h"

#include <glad/glad.h>

#include <array>
#include <string>

namespace Zamin {

    namespace {
        // In: per cluster its box (2 texels), per light its sphere and candidate range (2 texels), 2 statistics texels.
        // Data: the clusters' buffer as uints (records at u_Layout.y texels: first index, count, 0, 0; indices at u_Layout.z).
        // Mode 0 counts each cluster's lights (record .z: all that touch it, .y: at most u_MaxPerCluster); then the
        // prefix sum (s_ScanCS: one work group; the global limit cuts the last lists) and the statistics; mode 1 fills
        // the indices and marks the lights listed; mode 3 counts them. The sphere test is LightClusterGrid::Touches, float for float
        // (`precise`: no fused multiply-add).
        const char* s_ClusterCS = R"(#version 430 core
layout(local_size_x = 64) in;
layout(std430, binding = 0) buffer Input { uvec4 In[]; };
layout(std430, binding = 1) buffer Clusters { uint Data[]; };
uniform uvec4 u_Grid;    // tiles across, tiles up, clusters, lights
uniform uvec4 u_Layout;  // the first light texel of In, the first cluster record, the first index texel, the most indices
uniform uint u_MaxPerCluster;
uniform int u_Mode;
uniform uvec2 u_Slices;  // the first slice header texel of In (first entry, count), the first entry texel (4 to a texel)

bool Candidate(uint light, uvec3 cell)
{
    uvec4 range = In[u_Layout.x + light * 2u + 1u];
    uvec3 lo = uvec3(range.x & 255u, (range.x >> 16) & 255u, range.y & 255u);
    uvec3 hi = uvec3((range.x >> 8) & 255u, (range.x >> 24) & 255u, (range.y >> 8) & 255u);
    return all(greaterThanEqual(cell, lo)) && all(lessThanEqual(cell, hi));
}

bool Touches(uint light, vec3 boxMin, vec3 boxMax)
{
    vec4 sphere = uintBitsToFloat(In[u_Layout.x + light * 2u]);
    precise vec3 d = sphere.xyz - clamp(sphere.xyz, boxMin, boxMax);
    precise float distance = d.x * d.x + d.y * d.y + d.z * d.z;
    return !(distance > sphere.w);
}

void main()
{
    uint lights = u_Grid.w;
    uint statsTexel = u_Layout.x + lights * 2u;
    if (u_Mode == 3)
    {
        // The lights listed in at least one cluster (one invocation per light; a single counter).
        uint light = gl_GlobalInvocationID.x;
        if (light < lights && In[u_Layout.x + light * 2u + 1u].z != 0u)
            atomicAdd(In[statsTexel + 1u].x, 1u);
        return;
    }
    uint cluster = gl_GlobalInvocationID.x;
    if (cluster >= u_Grid.z)
        return;
    uvec3 cell = uvec3(cluster % u_Grid.x, (cluster / u_Grid.x) % u_Grid.y, cluster / (u_Grid.x * u_Grid.y));
    vec3 boxMin = uintBitsToFloat(In[cluster * 2u].xyz), boxMax = uintBitsToFloat(In[cluster * 2u + 1u].xyz);
    uint record = (u_Layout.y + cluster) * 4u;
    // Only the lights whose candidate range reaches this cluster's slice (ascending: the CPU's light order).
    uvec4 slice = In[u_Slices.x + cell.z];
    uint begin = slice.x, end = slice.x + slice.y;
    if (u_Mode == 0)
    {
        uint n = 0u;
        for (uint k = begin; k < end; k++)
        {
            uint i = In[u_Slices.y + k / 4u][k % 4u];
            if (Candidate(i, cell) && Touches(i, boxMin, boxMax))
                n++;
        }
        Data[record + 1u] = min(n, u_MaxPerCluster);
        Data[record + 2u] = n;
        Data[record + 3u] = 0u;
        return;
    }
    uint first = Data[record], count = Data[record + 1u], n = 0u;
    uint base = u_Layout.z * 4u + first;
    for (uint k = begin; k < end && n < count; k++)
    {
        uint i = In[u_Slices.y + k / 4u][k % 4u];
        if (Candidate(i, cell) && Touches(i, boxMin, boxMax))
        {
            Data[base + n] = i;
            n++;
            In[u_Layout.x + i * 2u + 1u].z = 1u;
        }
    }
}
)";

        // The prefix sum (a program of its own: one 256-wide work group).
        const char* s_ScanCS = R"(#version 430 core
layout(local_size_x = 256) in;
layout(std430, binding = 0) buffer Input { uvec4 In[]; };
layout(std430, binding = 1) buffer Clusters { uint Data[]; };
uniform uvec4 u_Grid;    // tiles across, tiles up, clusters, lights
uniform uvec4 u_Layout;  // the first light texel of In, the first cluster record, the first index texel, the most indices
shared uint s_Sums[256];
shared uint s_Stats[4];
void main()
{
    uint id = gl_LocalInvocationID.x;
    uint clusters = u_Grid.z;
    uint per = (clusters + 255u) / 256u;
    uint begin = min(id * per, clusters), end = min(begin + per, clusters);
    uint sum = 0u;
    for (uint k = begin; k < end; k++)
        sum += Data[(u_Layout.y + k) * 4u + 1u];
    s_Sums[id] = sum;
    if (id < 4u)
        s_Stats[id] = 0u;
    barrier();
    if (id == 0u)
    {
        uint total = 0u;
        for (uint j = 0u; j < 256u; j++)
        {
            uint s = s_Sums[j];
            s_Sums[j] = total;
            total += s;
        }
    }
    barrier();
    uint offset = s_Sums[id];
    uint limit = u_Layout.w;
    uint dropped = 0u, longest = 0u, used = 0u, references = 0u;
    for (uint k = begin; k < end; k++)
    {
        uint record = (u_Layout.y + k) * 4u;
        uint found = Data[record + 2u];
        uint room = offset < limit ? limit - offset : 0u;
        uint kept = min(Data[record + 1u], room);
        Data[record] = min(offset, limit);
        Data[record + 1u] = kept;
        Data[record + 2u] = 0u;
        dropped += found - kept;
        longest = max(longest, kept);
        used += kept > 0u ? 1u : 0u;
        references += kept;
        offset += kept;
    }
    atomicAdd(s_Stats[0], references);
    atomicMax(s_Stats[1], longest);
    atomicAdd(s_Stats[2], dropped);
    atomicAdd(s_Stats[3], used);
    barrier();
    if (id == 0u)
        In[u_Layout.x + u_Grid.w * 2u] = uvec4(s_Stats[0], s_Stats[1], s_Stats[2], s_Stats[3]);
}
)";

        struct GPUState
        {
            bool Tried = false, Supported = false;
            GLuint Program = 0, ScanProgram = 0;
            struct Readback
            {
                GLuint Buffer = 0;
                GLsync Fence = nullptr;
                uint64_t Frame = 0;
            };
            std::array<Readback, 4> Readbacks{};
            uint32_t NextReadback = 0;
            GPULightClusters::Stats Latest;
            bool HasLatest = false;
        };
        GPUState s_State;
        bool s_Enabled = true;
        uint64_t s_Builds = 0;

        GLuint Compile(const char* source, const char* name)
        {
            GLuint shader = glCreateShader(GL_COMPUTE_SHADER);
            glShaderSource(shader, 1, &source, nullptr);
            glCompileShader(shader);
            GLint ok = 0;
            glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
            if (!ok)
            {
                char log[2048]{};
                glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
                ZM_CORE_WARN("Light clusters: the {} compute shader did not compile ({}); the clusters are built on the CPU", name, log);
                glDeleteShader(shader);
                return 0;
            }
            GLuint program = GL::CreateProgram();
            glAttachShader(program, shader);
            glLinkProgram(program);
            glDeleteShader(shader);
            glGetProgramiv(program, GL_LINK_STATUS, &ok);
            if (!ok)
            {
                char log[2048]{};
                glGetProgramInfoLog(program, sizeof(log), nullptr, log);
                ZM_CORE_WARN("Light clusters: the {} compute program did not link ({}); the clusters are built on the CPU", name, log);
                GL::DeleteProgram(program);
                return 0;
            }
            return program;
        }

        uint32_t Groups(uint32_t count, uint32_t size) { return (count + size - 1) / size; }

        void SetGrid(GLuint program, const GPULightClusters::Layout& l)
        {
            glUniform4ui(glGetUniformLocation(program, "u_Grid"), l.TilesX, l.TilesY, l.Clusters, l.Lights);
            glUniform4ui(glGetUniformLocation(program, "u_Layout"), l.Clusters * 2u, l.ClusterBase, l.IndexBase, l.MaxReferences);
        }
    }

    bool GPULightClusters::IsSupported()
    {
        if (s_State.Tried)
            return s_State.Supported;
        s_State.Tried = true;
        if (!GLAD_GL_VERSION_4_3 || !glDispatchCompute || !glMemoryBarrier)
        {
            ZM_CORE_INFO("Light clusters: no GL 4.3 compute shaders on this context; the clusters are built on the CPU");
            return false;
        }
        s_State.Program = Compile(s_ClusterCS, "cluster");
        s_State.ScanProgram = s_State.Program ? Compile(s_ScanCS, "prefix sum") : 0;
        if (!s_State.ScanProgram)
        {
            if (s_State.Program)
                GL::DeleteProgram(s_State.Program);
            s_State.Program = 0;
            return false;
        }
        s_State.Supported = true;
        return true;
    }

    void GPULightClusters::SetEnabled(bool enabled) { s_Enabled = enabled; }
    bool GPULightClusters::IsEnabled() { return s_Enabled; }
    bool GPULightClusters::IsActive() { return s_Enabled && IsSupported(); }
    uint64_t GPULightClusters::GetBuildCount() { return s_Builds; }

    bool GPULightClusters::Build(const Layout& layout, uint32_t input, uint32_t clusters)
    {
        if (!IsSupported() || !input || !clusters || layout.Clusters == 0)
            return false;
        GLint previous = 0;
        glGetIntegerv(GL_CURRENT_PROGRAM, &previous);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, input);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, clusters);
        const GLuint program = s_State.Program;
        glUseProgram(program);
        SetGrid(program, layout);
        glUniform1ui(glGetUniformLocation(program, "u_MaxPerCluster"), LightClusterGrid::MaxLightsPerCluster);
        glUniform2ui(glGetUniformLocation(program, "u_Slices"), layout.SliceBase, layout.SliceListBase);
        const GLint mode = glGetUniformLocation(program, "u_Mode");
        glUniform1i(mode, 0);
        glDispatchCompute(Groups(layout.Clusters, 64), 1, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
        glUseProgram(s_State.ScanProgram);
        SetGrid(s_State.ScanProgram, layout);
        glDispatchCompute(1, 1, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
        glUseProgram(program);
        glUniform1i(mode, 1);
        glDispatchCompute(Groups(layout.Clusters, 64), 1, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
        if (layout.Lights)
        {
            glUniform1i(mode, 3);
            glDispatchCompute(Groups(layout.Lights, 64), 1, 1);
        }
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, 0);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, 0);
        glUseProgram(GLuint(previous));
        s_Builds++;
        return true;
    }

    void GPULightClusters::QueueStatsReadback(const Layout& layout, uint32_t input)
    {
        if (!IsSupported() || !input)
            return;
        GPUState::Readback& slot = s_State.Readbacks[s_State.NextReadback];
        if (slot.Fence)
            return; // (every slot still in flight: skip this build's numbers)
        if (!slot.Buffer)
        {
            GL::GenBuffers(1, &slot.Buffer);
            glBindBuffer(GL_COPY_WRITE_BUFFER, slot.Buffer);
            glBufferData(GL_COPY_WRITE_BUFFER, 32, nullptr, GL_STREAM_READ);
        }
        // (The statistics were stored by a shader: visible to a copy after a buffer update barrier.)
        glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
        glBindBuffer(GL_COPY_READ_BUFFER, input);
        glBindBuffer(GL_COPY_WRITE_BUFFER, slot.Buffer);
        glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, GLintptr(GetStatsTexel(layout) * 16), 0, 32);
        glBindBuffer(GL_COPY_READ_BUFFER, 0);
        glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
        slot.Fence = GL::FenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        slot.Frame = s_Builds;
        s_State.NextReadback = (s_State.NextReadback + 1) % uint32_t(s_State.Readbacks.size());
    }

    bool GPULightClusters::PollStats(Stats& out)
    {
        for (GPUState::Readback& slot : s_State.Readbacks)
        {
            if (!slot.Fence)
                continue;
            if (glClientWaitSync(slot.Fence, 0, 0) == GL_TIMEOUT_EXPIRED)
                continue;
            GL::DeleteSync(slot.Fence);
            slot.Fence = nullptr;
            if (slot.Frame < s_State.Latest.Frame)
                continue;
            uint32_t values[8] = {};
            glBindBuffer(GL_COPY_READ_BUFFER, slot.Buffer);
            glGetBufferSubData(GL_COPY_READ_BUFFER, 0, sizeof(values), values);
            glBindBuffer(GL_COPY_READ_BUFFER, 0);
            s_State.Latest = { values[0], values[1], values[2], values[3], values[4], slot.Frame };
            s_State.HasLatest = true;
        }
        out = s_State.Latest;
        return s_State.HasLatest;
    }

    void GPULightClusters::Shutdown()
    {
        for (GPUState::Readback& slot : s_State.Readbacks)
        {
            if (slot.Fence)
                GL::DeleteSync(slot.Fence);
            if (slot.Buffer)
                GL::DeleteBuffers(1, &slot.Buffer);
        }
        if (s_State.Program)
            GL::DeleteProgram(s_State.Program);
        if (s_State.ScanProgram)
            GL::DeleteProgram(s_State.ScanProgram);
        s_State = GPUState{};
    }

}
