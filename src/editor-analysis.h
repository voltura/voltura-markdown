#pragma once
#include "editor-tools.h"
#include <functional>

namespace vm {
using Validation = std::function<std::vector<Diagnostic>(const Document &, const std::atomic_bool &)>;
struct DraftModel {
    std::shared_ptr<Document> document;
    std::vector<HeadingEntry> headings;
    std::vector<FencePoint> fences;
    Validation validate;
};
DraftModel analyzeDraft(std::wstring source, const std::filesystem::path &path,
                        const std::atomic_bool &cancel);
} // namespace vm
