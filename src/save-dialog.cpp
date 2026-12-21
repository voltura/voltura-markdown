#include "save-dialog.h"
#include "dialog-theme.h"
#include <shobjidl.h>
#include <wrl.h>

namespace vm {
namespace {
using namespace Microsoft::WRL;

std::filesystem::path itemPath(IShellItem *item) {
    PWSTR name = nullptr;
    if (!item || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &name)))
        return {};
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> text(name, CoTaskMemFree);
    return text.get();
}

// The native confirmation can remain open while another program replaces the
// destination. Remember which file the shell was asking about BEFORE it asks.
class OverwriteObserver final : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IFileDialogEvents> {
  public:
    SaveTarget observed;
    IFACEMETHODIMP OnOverwrite(IFileDialog *, IShellItem *item, FDE_OVERWRITE_RESPONSE *answer) override {
        *answer = FDEOR_DEFAULT;
        try {
            observed.path = itemPath(item);
            observed.stamp = fileStamp(observed.path);
        } catch (...) {
            observed = {};
            *answer = FDEOR_REFUSE;
        }
        return S_OK;
    }
    IFACEMETHODIMP OnFileOk(IFileDialog *) override {
        return S_OK;
    }
    IFACEMETHODIMP OnFolderChanging(IFileDialog *, IShellItem *) override {
        return S_OK;
    }
    IFACEMETHODIMP OnFolderChange(IFileDialog *) override {
        return S_OK;
    }
    IFACEMETHODIMP OnSelectionChange(IFileDialog *) override {
        return S_OK;
    }
    IFACEMETHODIMP OnTypeChange(IFileDialog *) override {
        return S_OK;
    }
    IFACEMETHODIMP OnShareViolation(IFileDialog *, IShellItem *,
                                    FDE_SHAREVIOLATION_RESPONSE *answer) override {
        *answer = FDESVR_DEFAULT;
        return S_OK;
    }
};
} // namespace

std::optional<SaveTarget> chooseSaveTarget(HWND owner, const std::filesystem::path &name, bool html) {
    const COMDLG_FILTERSPEC markdownTypes[] = {{L"Markdown files", L"*.md"}, {L"All files", L"*.*"}};
    const COMDLG_FILTERSPEC htmlType{L"HTML document", L"*.html"};
    auto observer = Make<OverwriteObserver>();
    ComPtr<IFileSaveDialog> dialog;
    FILEOPENDIALOGOPTIONS options{};
    DWORD cookie = 0;
    if (!observer ||
        FAILED(
            CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))) ||
        FAILED(dialog->GetOptions(&options)) ||
        FAILED(dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_OVERWRITEPROMPT | FOS_PATHMUSTEXIST |
                                  FOS_NOCHANGEDIR)) ||
        FAILED(dialog->SetFileTypes(html ? 1 : 2, html ? &htmlType : markdownTypes)) ||
        FAILED(dialog->SetDefaultExtension(html ? L"html" : L"md")) ||
        FAILED(dialog->SetFileName(name.filename().c_str())) ||
        FAILED(dialog->Advise(observer.Get(), &cookie))) {
        themedMessageBox(owner, L"Windows could not open the Save As dialog.", L"Save As",
                         MB_OK | MB_ICONERROR);
        return {};
    }
    if (name.has_parent_path()) {
        ComPtr<IShellItem> folder;
        if (SUCCEEDED(
                SHCreateItemFromParsingName(name.parent_path().c_str(), nullptr, IID_PPV_ARGS(&folder))))
            dialog->SetFolder(folder.Get());
    }
    HRESULT status = dialog->Show(owner);
    dialog->Unadvise(cookie);
    if (status == HRESULT_FROM_WIN32(ERROR_CANCELLED))
        return {};
    ComPtr<IShellItem> item;
    if (SUCCEEDED(status) && SUCCEEDED(dialog->GetResult(&item))) {
        auto path = itemPath(item.Get());
        if (!path.empty()) {
            if (path == observer->observed.path)
                return std::move(observer->observed);
            return SaveTarget{std::move(path)};
        }
    }
    themedMessageBox(owner, L"Windows could not select the destination.", L"Save As", MB_OK | MB_ICONERROR);
    return {};
}
} // namespace vm
