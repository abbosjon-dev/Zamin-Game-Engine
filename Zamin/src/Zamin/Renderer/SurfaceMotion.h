#pragma once

/// @file
/// @brief SurfaceMotion: temporal AA's motion vectors of what the 2D renderer and the particle renderer draw - moving
/// sprites and circles, and particles - recorded while they are drawn and written into the velocity target after them.

#include "Zamin/Core/Base.h"
#include "Zamin/Renderer/Texture.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

namespace Zamin {

    /// The motion vectors of surfaces drawn as quads (docs/Rendering.md#motion-vectors-of-transparent-surfaces-particles-and-sprites).
    /// While a view's 2D pass runs with temporal AA, Renderer2D records every quad and circle drawn with a motion delta
    /// set (SetDelta: a sprite that moved since the last frame - its previous corners are the delta times the current
    /// ones) and DrawParticleSystem records its particles (each one's centre where it was before the last simulation
    /// step). Draw then writes them into the velocity target: rg the motion in screen UV (unjittered), b the view depth,
    /// a 1 - where the quad's alpha (texture x colour; a circle's ring) is at least TemporalAA::SurfaceMotionAlpha.
    /// Main thread.
    class SurfaceMotion
    {
    public:
        enum class Shape : uint8_t
        {
            Quad,    ///< textured (or plain) quad: the texture's alpha x the colour's
            Circle,  ///< Renderer2D's circle: the ring of Thickness and Fade in the quad (UV 0 .. 1 across it)
        };
        struct Quad
        {
            glm::vec3 Current[4];   ///< world corners now (counter-clockwise from the bottom left)
            glm::vec3 Previous[4];  ///< ... and before the last frame
            glm::vec2 UV[4];
            float Alpha = 1.0f;
            Shape Kind = Shape::Quad;
            float Thickness = 1.0f, Fade = 0.005f;
            Ref<Texture2D> Texture; ///< null: none (the colour's alpha only)
        };

        /// Starts recording (the quads of the last Draw are dropped); End stops it. Recording: Renderer2D and the
        /// particle renderer add quads.
        static void Begin();
        static void End();
        static bool IsRecording();
        /// Renderer2D's motion delta for the quads and circles drawn next (previous corner = delta x current corner);
        /// null: they record nothing. Only while recording.
        static void SetDelta(const glm::mat4* delta);
        static const glm::mat4* GetDelta();
        /// The particle system drawn next: its space (local particles) before its last simulation step, set when that
        /// step came since this view's last frame (exactly one step: its particles' PreviousPosition is where they were
        /// then); null: its particles record nothing (not simulated since, or not recording).
        static void SetParticleSpace(const glm::mat4* previousSpace);
        static const glm::mat4* GetParticleSpace();
        static void Add(const Quad& quad);
        /// A quad of Renderer2D (its four world corners) with the current delta.
        static void AddWithDelta(const glm::vec3 corners[4], const glm::vec2 uvs[4], float alpha, const Ref<Texture2D>& texture,
                                 Shape kind = Shape::Quad, float thickness = 1.0f, float fade = 0.005f);
        static const std::vector<Quad>& GetQuads();

        /// Writes the recorded quads into the bound velocity target (its depth: the scene's, copied by the caller):
        /// `jitteredViewProjection` places them as they were drawn, the unjittered current and previous view-projections
        /// give the motion, `view` the depth. Depth tested, no depth writes; blending off. Returns the quads drawn.
        static uint32_t Draw(const glm::mat4& jitteredViewProjection, const glm::mat4& currentViewProjection, const glm::mat4& previousViewProjection,
                             const glm::mat4& view);
        static void Clear();
        static void Shutdown();
    };

}
