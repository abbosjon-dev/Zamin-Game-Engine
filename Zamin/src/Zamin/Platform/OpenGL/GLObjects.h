#pragma once

#include "Zamin/Core/SoakStats.h"

#include <glad/glad.h>

// The engine's OpenGL object calls, counted (GPUObjects: the soak test's GL object counts - docs/Quality.md). Every
// glGen* / glCreate* of the engine goes through these, and its glDelete* too; a delete of 0 is not counted (GL ignores it).
namespace Zamin::GL {

    namespace Detail {
        inline uint32_t NonZero(GLsizei n, const GLuint* ids)
        {
            uint32_t count = 0;
            for (GLsizei i = 0; ids && i < n; i++)
                count += ids[i] != 0;
            return count;
        }
    }

    inline void GenBuffers(GLsizei n, GLuint* ids)
    {
        glGenBuffers(n, ids);
        GPUObjects::Created(GPUObjectKind::Buffer, Detail::NonZero(n, ids));
    }
    inline void DeleteBuffers(GLsizei n, const GLuint* ids)
    {
        GPUObjects::Deleted(GPUObjectKind::Buffer, Detail::NonZero(n, ids));
        glDeleteBuffers(n, ids);
    }
    inline void GenTextures(GLsizei n, GLuint* ids)
    {
        glGenTextures(n, ids);
        GPUObjects::Created(GPUObjectKind::Texture, Detail::NonZero(n, ids));
    }
    inline void DeleteTextures(GLsizei n, const GLuint* ids)
    {
        GPUObjects::Deleted(GPUObjectKind::Texture, Detail::NonZero(n, ids));
        glDeleteTextures(n, ids);
    }
    inline void GenVertexArrays(GLsizei n, GLuint* ids)
    {
        glGenVertexArrays(n, ids);
        GPUObjects::Created(GPUObjectKind::VertexArray, Detail::NonZero(n, ids));
    }
    inline void DeleteVertexArrays(GLsizei n, const GLuint* ids)
    {
        GPUObjects::Deleted(GPUObjectKind::VertexArray, Detail::NonZero(n, ids));
        glDeleteVertexArrays(n, ids);
    }
    inline void GenFramebuffers(GLsizei n, GLuint* ids)
    {
        glGenFramebuffers(n, ids);
        GPUObjects::Created(GPUObjectKind::Framebuffer, Detail::NonZero(n, ids));
    }
    inline void DeleteFramebuffers(GLsizei n, const GLuint* ids)
    {
        GPUObjects::Deleted(GPUObjectKind::Framebuffer, Detail::NonZero(n, ids));
        glDeleteFramebuffers(n, ids);
    }
    inline void GenQueries(GLsizei n, GLuint* ids)
    {
        glGenQueries(n, ids);
        GPUObjects::Created(GPUObjectKind::Query, Detail::NonZero(n, ids));
    }
    inline void DeleteQueries(GLsizei n, const GLuint* ids)
    {
        GPUObjects::Deleted(GPUObjectKind::Query, Detail::NonZero(n, ids));
        glDeleteQueries(n, ids);
    }
    inline GLuint CreateProgram()
    {
        const GLuint program = glCreateProgram();
        if (program)
            GPUObjects::Created(GPUObjectKind::Program);
        return program;
    }
    inline void DeleteProgram(GLuint program)
    {
        if (program)
            GPUObjects::Deleted(GPUObjectKind::Program);
        glDeleteProgram(program);
    }
    inline GLsync FenceSync(GLenum condition, GLbitfield flags)
    {
        GLsync sync = glFenceSync(condition, flags);
        if (sync)
            GPUObjects::Created(GPUObjectKind::Sync);
        return sync;
    }
    inline void DeleteSync(GLsync sync)
    {
        if (sync)
            GPUObjects::Deleted(GPUObjectKind::Sync);
        glDeleteSync(sync);
    }

}
