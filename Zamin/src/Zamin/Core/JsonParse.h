#pragma once
// JSON from files, saves, feeds and the network, parsed with a nesting limit.
//
// nlohmann::json parses iteratively, but copying, comparing and writing a document recurse once per level, and so do
// the engine's own readers: a file of 100 000 nested brackets (200 KB) ran the stack out and crashed every reader that
// copied or wrote back a member (the P8 file format fuzzing, docs/QualityGate.md#fuzzing-the-file-formats). ParseJson
// refuses a document nested deeper than MaxJsonDepth before nlohmann sees it - the same way a syntax error is refused:
// a parse_error (101) when exceptions are allowed, a discarded value when they are not.
//
//   json a = ParseJson<json>(text);                         // throws nlohmann::json::parse_error
//   ordered_json b = ParseJson<ordered_json>(text, false);  // b.is_discarded() when broken or too deep
//   json c = ParseJson<json>(first, last, false);           // a character range
#include <nlohmann/json.hpp>

#include <cstddef>
#include <format>
#include <iterator>
#include <string>
#include <string_view>
#include <type_traits>

namespace Zamin {

    // Deeper than any file the engine writes (scenes, graphs and worlds stay under 20 levels); shallow enough that every
    // recursive walk of a document fits on any thread's stack.
    inline constexpr size_t MaxJsonDepth = 512;

    // How deep the arrays / objects of `text` nest (strings skipped); stops counting past `limit`. Returns the byte where
    // the limit was passed in `where` (else the text's size).
    inline size_t JsonNestingDepth(std::string_view text, size_t limit = MaxJsonDepth, size_t* where = nullptr)
    {
        size_t depth = 0, deepest = 0;
        bool inString = false, escaped = false;
        for (size_t i = 0; i < text.size(); i++)
        {
            const char c = text[i];
            if (inString)
            {
                if (escaped)
                    escaped = false;
                else if (c == '\\')
                    escaped = true;
                else if (c == '"')
                    inString = false;
                continue;
            }
            if (c == '"')
                inString = true;
            else if (c == '[' || c == '{')
            {
                if (++depth > deepest && (deepest = depth) > limit)
                {
                    if (where)
                        *where = i;
                    return deepest;
                }
            }
            else if ((c == ']' || c == '}') && depth > 0)
                depth--;
        }
        if (where)
            *where = text.size();
        return deepest;
    }

    namespace Detail {
        template<typename J>
        J RefuseTooDeep(size_t where, bool allowExceptions)
        {
            if (!allowExceptions)
                return J(J::value_t::discarded);
            throw J::parse_error::create(101, where + 1,
                                         std::format("syntax error while parsing value - nested deeper than {} levels", MaxJsonDepth), nullptr);
        }
    }

    // `text`: anything a std::string_view is made from (std::string, const char*, std::string_view).
    template<typename J = nlohmann::json>
    J ParseJson(std::string_view text, bool allowExceptions = true)
    {
        size_t where = 0;
        if (JsonNestingDepth(text, MaxJsonDepth, &where) > MaxJsonDepth)
            return Detail::RefuseTooDeep<J>(where, allowExceptions);
        return J::parse(text, nullptr, allowExceptions);
    }

    // A range of characters in contiguous memory (std::string / std::vector<char | uint8_t> iterators).
    template<typename J = nlohmann::json, typename It>
        requires std::contiguous_iterator<It>
    J ParseJson(It first, It last, bool allowExceptions = true)
    {
        const std::string_view text(reinterpret_cast<const char*>(std::to_address(first)), size_t(last - first));
        return ParseJson<J>(text, allowExceptions);
    }

}
