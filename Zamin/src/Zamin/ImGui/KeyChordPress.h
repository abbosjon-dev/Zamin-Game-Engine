#pragma once
// Key presses with modifiers, read as they were when the key went down.
//
// ImGui applies a frame's queued input events together (it only holds back a second change of the
// same key), so a Ctrl released right after the S - a quick Ctrl+S on a slow frame, or xdotool, which
// lets go of Ctrl first - is already up in io.KeyCtrl by the time the frame sees S pressed: a check
// like `io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S)` loses the shortcut (and a `!io.KeyCtrl && F`
// check takes Ctrl+F for a bare F). These helpers walk the frame's input event trail back to the
// press and undo every modifier change that came after it.
//
// Use them for a key press that means something together with its modifiers (a shortcut). A modifier
// held during a continuous interaction (Ctrl while dragging, Shift-click) is read from io as before.
// Header-only: it needs nothing but ImGui (the vendored text widget uses it too).
#include <imgui.h>
#include <imgui_internal.h>

namespace Zamin::KeyChordPress {

    // The modifiers (ImGuiMod_Ctrl | _Shift | _Alt | _Super) when the last press of `key` among
    // `trail` happened, `current` being the modifiers after the whole trail; `current` when the trail
    // holds no press of `key` (a key repeat, or a key that went down in an earlier frame).
    // `key` == ImGuiKey_None: the last press of any key that is not a modifier.
    inline ImGuiKeyChord ModsAtPress(const ImVector<ImGuiInputEvent>& trail, ImGuiKey key, ImGuiKeyChord current)
    {
        auto isModifier = [](ImGuiKey k) {
            return (k & ImGuiMod_Mask_) != 0 || k == ImGuiKey_LeftCtrl || k == ImGuiKey_RightCtrl || k == ImGuiKey_LeftShift ||
                   k == ImGuiKey_RightShift || k == ImGuiKey_LeftAlt || k == ImGuiKey_RightAlt || k == ImGuiKey_LeftSuper ||
                   k == ImGuiKey_RightSuper || k == ImGuiKey_ReservedForModCtrl || k == ImGuiKey_ReservedForModShift ||
                   k == ImGuiKey_ReservedForModAlt || k == ImGuiKey_ReservedForModSuper;
        };
        int press = trail.Size - 1;
        for (; press >= 0; press--)
        {
            const ImGuiInputEvent& e = trail[press];
            if (e.Type == ImGuiInputEventType_Key && e.Key.Down && (key == ImGuiKey_None ? !isModifier(e.Key.Key) : e.Key.Key == key))
                break;
        }
        ImGuiKeyChord mods = current & ImGuiMod_Mask_;
        for (int i = trail.Size - 1; press >= 0 && i > press; i--)
        {
            const ImGuiInputEvent& e = trail[i];
            if (e.Type != ImGuiInputEventType_Key || (e.Key.Key & ImGuiMod_Mask_) == 0)
                continue;
            const ImGuiKeyChord mod = (ImGuiKeyChord)e.Key.Key; // ImGuiMod_Ctrl / _Shift / _Alt / _Super
            mods = e.Key.Down ? (mods & ~mod) : (mods | mod);   // the state before this change
        }
        return mods;
    }

    // The modifiers held when `key` went down this frame (io.KeyMods when it did not go down this frame).
    inline ImGuiKeyChord ModsAtPress(ImGuiKey key)
    {
        const ImGuiContext& g = *ImGui::GetCurrentContext();
        return ModsAtPress(g.InputEventsTrail, key, g.IO.KeyMods);
    }

    // The modifiers held when the last key that is not a modifier went down this frame.
    inline ImGuiKeyChord ModsAtLastPress() { return ModsAtPress(ImGuiKey_None); }

    // `key` pressed this frame (`repeat`: or repeated), `mods` set to the modifiers held at its press.
    inline bool KeyPressed(ImGuiKey key, ImGuiKeyChord& mods, bool repeat = false)
    {
        if (!ImGui::IsKeyPressed(key, repeat))
            return false;
        mods = ModsAtPress(key);
        return true;
    }

    // `chord` (a key | ImGuiMod_ flags) pressed this frame: the key went down (`repeat`: or repeated)
    // with exactly these modifiers held at the press.
    inline bool ChordPressed(ImGuiKeyChord chord, bool repeat = false)
    {
        ImGuiKeyChord mods = 0;
        return KeyPressed((ImGuiKey)(chord & ~ImGuiMod_Mask_), mods, repeat) && mods == (chord & ImGuiMod_Mask_);
    }

    // `key` pressed this frame without Ctrl held at its press (other modifiers allowed).
    inline bool PressedWithoutCtrl(ImGuiKey key, bool repeat = false)
    {
        ImGuiKeyChord mods = 0;
        return KeyPressed(key, mods, repeat) && (mods & ImGuiMod_Ctrl) == 0;
    }

    // `key` pressed this frame with Ctrl held at its press (other modifiers allowed).
    inline bool PressedWithCtrl(ImGuiKey key, bool repeat = false)
    {
        ImGuiKeyChord mods = 0;
        return KeyPressed(key, mods, repeat) && (mods & ImGuiMod_Ctrl) != 0;
    }

}
