#pragma once
#include "md4c.h"
#include <string>
#include <string_view>

namespace vm {
// Optional editor-only consumer of the same MD4C traversal as the renderer.
// The adapter's guarded callbacks contain every exception on the C++ side.
struct ParseListener {
    std::string bytes;
    virtual void title(unsigned level, size_t position, std::wstring_view label) = 0;
    virtual void enter(MD_BLOCKTYPE, void *) = 0;
    virtual void leave(MD_BLOCKTYPE) = 0;
    virtual void spanEnter(MD_SPANTYPE, void *) = 0;
    virtual void spanLeave(MD_SPANTYPE) = 0;
    virtual void text(MD_TEXTTYPE, const char *, MD_SIZE) = 0;
    virtual ~ParseListener() = default;
};
} // namespace vm
