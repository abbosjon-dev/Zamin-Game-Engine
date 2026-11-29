#include "Zamin/Network/NetHitbox.h"

#include "Zamin/Debug/DebugDraw.h"
#include "Zamin/Scene/Components.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace Zamin::Net {

    namespace {
        float MaxAbs2(const glm::vec3& s) { return std::max(std::abs(s.x), std::abs(s.y)); }
        float MaxAbs3(const glm::vec3& s) { return std::max({ std::abs(s.x), std::abs(s.y), std::abs(s.z) }); }

        // A ray against a sphere / circle of radius r around the origin of its frame: the entry distance.
        bool Round(const glm::vec3& o, const glm::vec3& d, float r, float& t)
        {
            const float b = glm::dot(o, d), c = glm::dot(o, o) - r * r;
            if (c <= 0.0f)
            {
                t = 0.0f; // starts inside
                return true;
            }
            if (b > 0.0f) return false;
            const float disc = b * b - glm::dot(d, d) * c;
            if (disc < 0.0f) return false;
            t = (-b - std::sqrt(disc)) / glm::dot(d, d);
            return t >= 0.0f;
        }

        // A ray against an axis-aligned box of half extents h around the origin (slabs); `dims` 2: X and Y only.
        bool Slabs(const glm::vec3& o, const glm::vec3& d, const glm::vec3& h, int dims, float& t)
        {
            float enter = 0.0f, leave = std::numeric_limits<float>::max();
            for (int i = 0; i < dims; ++i)
            {
                if (std::abs(d[i]) < 1e-9f)
                {
                    if (o[i] < -h[i] || o[i] > h[i]) return false;
                    continue;
                }
                float a = (-h[i] - o[i]) / d[i], b = (h[i] - o[i]) / d[i];
                if (a > b) std::swap(a, b);
                enter = std::max(enter, a);
                leave = std::min(leave, b);
                if (enter > leave) return false;
            }
            t = enter;
            return true;
        }
    }

    bool HasHitbox(Entity e)
    {
        return e.HasComponent<CircleCollider2DComponent>() || e.HasComponent<BoxCollider2DComponent>() || e.HasComponent<SphereCollider3DComponent>() ||
               e.HasComponent<BoxCollider3DComponent>() || e.HasComponent<CapsuleCollider3DComponent>();
    }

    Hitbox HitboxOf(Entity e, const Pose& pose)
    {
        Hitbox h;
        if (!e) return h;
        if (auto* c = e.TryGetComponent<CircleCollider2DComponent>())
        {
            const float angle = pose.Rotation.z;
            const glm::vec2 offset{ c->Offset.x * std::cos(angle) - c->Offset.y * std::sin(angle), c->Offset.x * std::sin(angle) + c->Offset.y * std::cos(angle) };
            h.Kind = Hitbox::Shape::Circle2D;
            h.Center = pose.Position + glm::vec3(offset, 0.0f);
            h.Radius = c->Radius * MaxAbs2(pose.Scale);
            return h;
        }
        if (auto* c = e.TryGetComponent<BoxCollider2DComponent>())
        {
            const float angle = pose.Rotation.z;
            const glm::vec2 offset{ c->Offset.x * std::cos(angle) - c->Offset.y * std::sin(angle), c->Offset.x * std::sin(angle) + c->Offset.y * std::cos(angle) };
            h.Kind = Hitbox::Shape::Box2D;
            h.Center = pose.Position + glm::vec3(offset, 0.0f);
            h.Rotation = glm::angleAxis(angle, glm::vec3(0.0f, 0.0f, 1.0f));
            h.HalfExtents = { c->Size.x * std::abs(pose.Scale.x), c->Size.y * std::abs(pose.Scale.y), 0.0f };
            return h;
        }
        const glm::quat rotation(pose.Rotation);
        if (auto* c = e.TryGetComponent<SphereCollider3DComponent>())
        {
            h.Kind = Hitbox::Shape::Sphere;
            h.Center = pose.Position + rotation * c->Offset;
            h.Radius = c->Radius * MaxAbs3(pose.Scale);
            return h;
        }
        if (auto* c = e.TryGetComponent<BoxCollider3DComponent>())
        {
            h.Kind = Hitbox::Shape::Box;
            h.Center = pose.Position + rotation * c->Offset;
            h.Rotation = rotation;
            h.HalfExtents = c->HalfExtents * glm::abs(pose.Scale);
            return h;
        }
        if (auto* c = e.TryGetComponent<CapsuleCollider3DComponent>())
        {
            h.Kind = Hitbox::Shape::Capsule;
            h.Center = pose.Position + rotation * c->Offset;
            h.Rotation = rotation;
            h.Radius = c->Radius * std::max(std::abs(pose.Scale.x), std::abs(pose.Scale.z));
            h.HalfHeight = c->HalfHeight * std::abs(pose.Scale.y);
            return h;
        }
        return h;
    }

    bool Raycast(const Hitbox& box, const glm::vec3& origin, const glm::vec3& direction, float maxDistance, float& distance)
    {
        if (box.Kind == Hitbox::Shape::None || !std::isfinite(maxDistance) || maxDistance < 0.0f) return false;
        float t = 0.0f;
        bool hit = false;
        if (box.Is2D())
        {
            glm::vec2 d2(direction);
            if (glm::length(d2) < 1e-9f) return false;
            d2 = glm::normalize(d2);
            glm::vec3 o(glm::vec2(origin) - glm::vec2(box.Center), 0.0f), d(d2, 0.0f);
            if (box.Kind == Hitbox::Shape::Circle2D) hit = Round(o, d, box.Radius, t);
            else
            {
                const glm::quat inverse = glm::inverse(box.Rotation);
                hit = Slabs(inverse * o, inverse * d, box.HalfExtents, 2, t);
            }
        }
        else
        {
            if (glm::length(direction) < 1e-9f) return false;
            const glm::vec3 d = glm::normalize(direction), o = origin - box.Center;
            if (box.Kind == Hitbox::Shape::Sphere) hit = Round(o, d, box.Radius, t);
            else if (box.Kind == Hitbox::Shape::Box)
            {
                const glm::quat inverse = glm::inverse(box.Rotation);
                hit = Slabs(inverse * o, inverse * d, box.HalfExtents, 3, t);
            }
            else
            {
                // A capsule: its cylinder (local Y, |y| <= HalfHeight) and its two end spheres; the nearest entry.
                const glm::quat inverse = glm::inverse(box.Rotation);
                const glm::vec3 lo = inverse * o, ld = inverse * d;
                const float r = box.Radius, h = box.HalfHeight;
                const float y = std::clamp(lo.y, -h, h);
                if (glm::length(lo - glm::vec3(0.0f, y, 0.0f)) <= r)
                {
                    t = 0.0f;
                    hit = true;
                }
                else
                {
                    float best = std::numeric_limits<float>::max();
                    const float a = ld.x * ld.x + ld.z * ld.z;
                    if (a > 1e-12f)
                    {
                        const float b = lo.x * ld.x + lo.z * ld.z, c = lo.x * lo.x + lo.z * lo.z - r * r;
                        const float disc = b * b - a * c;
                        if (disc >= 0.0f)
                        {
                            const float tc = (-b - std::sqrt(disc)) / a;
                            if (tc >= 0.0f && std::abs(lo.y + tc * ld.y) <= h) best = tc;
                        }
                    }
                    for (float end : { -h, h })
                        if (float ts; Round(lo - glm::vec3(0.0f, end, 0.0f), ld, r, ts)) best = std::min(best, ts);
                    hit = best < std::numeric_limits<float>::max();
                    t = best;
                }
            }
        }
        if (!hit || t > maxDistance) return false;
        distance = t;
        return true;
    }

    Pose Mix(const Pose& a, const Pose& b, float k)
    {
        Pose p;
        p.Position = glm::mix(a.Position, b.Position, k);
        p.Scale = glm::mix(a.Scale, b.Scale, k);
        // (Most entities do not turn between two ticks: no slerp for them.)
        p.Rotation = a.Rotation == b.Rotation ? a.Rotation : glm::eulerAngles(glm::slerp(glm::quat(a.Rotation), glm::quat(b.Rotation), k));
        return p;
    }

    void DrawHitbox(const Hitbox& box, const glm::vec4& color, float seconds)
    {
        switch (box.Kind)
        {
            case Hitbox::Shape::Circle2D: DebugDraw::Circle(box.Center, box.Radius, color, seconds, false); break;
            case Hitbox::Shape::Box2D: DebugDraw::Box(box.Center, glm::vec3(glm::vec2(box.HalfExtents), 0.001f), box.Rotation, color, seconds, false); break;
            case Hitbox::Shape::Sphere: DebugDraw::WireSphere(box.Center, box.Radius, color, seconds, false); break;
            case Hitbox::Shape::Box: DebugDraw::Box(box.Center, box.HalfExtents, box.Rotation, color, seconds, false); break;
            case Hitbox::Shape::Capsule:
                DebugDraw::WireCapsule(box.Center + box.Rotation * glm::vec3(0.0f, -box.HalfHeight, 0.0f), box.Center + box.Rotation * glm::vec3(0.0f, box.HalfHeight, 0.0f),
                                       box.Radius, color, seconds, false);
                break;
            case Hitbox::Shape::None: break;
        }
    }

}
