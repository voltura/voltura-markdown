#pragma once
#include "edit.h"
#include "editor-analysis.h"
#include "save-dialog.h"
#include "search.h"
#include <array>
#include <commctrl.h>
#include <commdlg.h>
#include <memory>

namespace vm {
constexpr UINT EditorLayout = WM_APP + 30, EditorPreview = WM_APP + 31, EditorSaved = WM_APP + 32,
               EditorFinish = WM_APP + 33, EditorChanged = WM_APP + 34, EditorScroll = WM_APP + 35,
               EditorFind = WM_APP + 36, EditorReplace = WM_APP + 37, EditorFindKey = WM_APP + 38,
               EditorResizeSplit = WM_APP + 39;
class Editor {
    struct Job;
    struct Auxiliary;
    HWND owner = nullptr, panel = nullptr, input = nullptr, warningList = nullptr, tooltip = nullptr;
    std::array<HWND, 17> buttons{};
    HFONT font = nullptr, mono = nullptr;
    std::array<HFONT, 3> styleFonts{};
    void releaseStyles();
    HBRUSH background = nullptr;
    HMODULE richEdit = nullptr;
    bool dark = false, ready = false, updating = false, preview = false, expanded = false;
    bool saving = false, previewPending = false, convertUtf8 = false;
    bool textCurrent = true, checkDue = false;
    bool fullCapture = false, localMutation = false;
    size_t liveLength = 0, keptPrefix = 0, keptSuffix = 0;
    void resetCapture();
    void trackCapture(size_t start, size_t oldEnd, size_t newEnd);
    bool needsFirstSave = false;
    bool live = false, sourceWrapped = false;
    double splitWidth = .5, splitHeight = .5;
    bool draggingSplit = false;
    int splitPosition(int width, int height) const;
    RECT splitBounds() const;
    RECT splitMargin() const;
    void paintSplit(HDC dc = nullptr) const;
    mutable std::optional<std::array<int64_t, 7>> paintedSplit;
    bool suppressCharacter = false;
    HWND scrollWindow = nullptr;
    bool settingScrollRegion = false;
    bool forwardingScrollWheel = false;
    int scrollAxis = SB_VERT, scrollGrab = 0;
    RECT scrollTrack(HWND window, int axis) const;
    RECT scrollThumb(HWND window, int axis) const;
    void updateScrollRegion(HWND window);
    void paintScrollbars(HWND window, HDC dc = nullptr) const;
    void paintLineNumbers(HDC dc = nullptr) const;
    mutable std::optional<std::array<uint64_t, 8>> paintedLineNumbers;
    mutable std::array<std::optional<std::array<int64_t, 14>>, 4> paintedScrollbars;
#ifdef VMD_TESTING
    mutable unsigned lineNumberPaints = 0;
    mutable unsigned scrollbarPaints = 0;
#endif
    void dragScrollbar(POINT point);
    POINT sourceScroll{};
    bool restoreScroll = false, revealSource = false;
    unsigned dpi = 96;
    uint64_t revision = 0, checkedRevision = UINT64_MAX;
    std::wstring baselineText, cachedText, findQuery, displayTitle;
    std::shared_ptr<const MatchIndex> searchResults;
    uint32_t activeSearch = UINT32_MAX;
    std::vector<int> searchMarkerRows;
    int searchActiveRow = -1;
    void projectFindMarkers();
    LONG searchFormatFrom = 0, searchFormatTo = 0;
    bool paintingFind = false;
    void paintFindHighlights();
    void clearFindHighlights();
    DWORD replaceFindFlags = FR_DOWN;
    std::filesystem::path filePath, savePath;
    std::filesystem::path recoveredSnapshot;
    std::filesystem::path recoveredBase;
    std::filesystem::path linkBase() const {
        return filePath.empty() ? recoveredBase : filePath;
    }
    std::shared_ptr<const FileBaseline> baseline = std::make_shared<FileBaseline>();
    std::vector<Diagnostic> diagnostics;
    int warningRows = 1;
    std::shared_ptr<Document> rendered;
    std::shared_ptr<Job> job, validationJob;
    void acceptAnalysis(DraftModel &model);
    std::shared_ptr<Auxiliary> auxiliary;
    std::shared_ptr<DraftRecovery> recovery;
    std::shared_ptr<Auxiliary> recoveryJob, discoveryJob;
    bool recoveryAvailable = false;
    void discoverDrafts();
    void refreshModes();
    std::vector<std::weak_ptr<DraftRecovery>> retiredRecovery;
    void retireRecovery();
    bool checkpointScheduled = false, recoveryErrorShown = false;
    std::vector<HeadingEntry> headings;
    std::vector<FencePoint> fences;
    size_t dirtyFrom = 0, changeFrom = SIZE_MAX;
    std::optional<FenceState> fenceAt(LONG lineStart);
    uint64_t outlineRevision = UINT64_MAX;
    bool highlighting = true, synchronized = true, syncing = false, externalChanged = false;
    HWND findDialog = nullptr;
    FINDREPLACEW findState{};
    std::array<wchar_t, 4096> findBuffer{}, replaceBuffer{};
    UINT findMessage = 0;
    FileStamp diskStamp;
    void findAction(DWORD flags);
    void outline();
    void highlight();
    void checkpoint();
    void toolsPoll();
    void exportDocument(bool print);
    bool smartEnter();
    void tableAction(TableAction action);
    void recover();
    size_t hiddenFrom = 10;
    static LRESULT CALLBACK windowProc(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK inputProc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    LRESULT message(UINT, WPARAM, LPARAM);
    void layout();
    void changed();
    void setSourceText(const std::wstring &text);
    bool applySavedSource(const std::wstring &text);
    void captureText();
    void check(bool forPreview = false);
    void poll();
    void updateWarnings();
    void startSave(std::optional<FileBaseline> approved = {}, std::optional<SaveTarget> target = {});
    void replace(const TextEdit &edit);
    void insert(Insert kind, unsigned level = 0);
    void popup(bool overflow);
    unsigned trackMenu(HMENU menu, UINT flags, int x, int y);
    void measureMenu(MEASUREITEMSTRUCT &item) const;
    void drawMenu(const DRAWITEMSTRUCT &item) const;
    void title(bool restore = false);

  public:
    enum class Leave { Allow, Cancel, Saving };
    Editor(HWND owner, const Document &document, bool dark, unsigned dpi, bool newFile = false);
    ~Editor();
    Editor(const Editor &) = delete;
    Editor &operator=(const Editor &) = delete;
    void position(int top);
    void theme(bool dark, unsigned dpi);
    bool key(WPARAM key);
    bool tab(bool backward, HWND noticeButton = nullptr);
    void command(unsigned id);
    void togglePreview();
    void focus();
    void find();
    void prepareFind();
    std::shared_ptr<const std::wstring> findTextSnapshot();
    uint64_t textRevision() const {
        return revision;
    }
    void setFindResults(std::shared_ptr<const MatchIndex> results, uint32_t active);
    void revealFind(uint32_t start, uint32_t length);
    void presentFind();
    void setReplaceFind(const std::wstring &query, SearchOptions options);
    void findReplace(bool replace);
    bool dialogMessage(MSG &message);
    bool addImage(const std::filesystem::path &path);
    bool pasteImage();
    void previewScroll(double fraction);
    double sourcePosition() const;
    bool canSynchronize() const {
        return live && synchronized && checkedRevision == revision;
    }
    void sourceAtHeading(size_t index);
    void sourceAt(size_t offset, size_t additionalLines = 0);
    bool canToggleTask() const {
        return ready && !saving && checkedRevision == revision && rendered && !rendered->tasks.empty();
    }
    void toggleTask(uint32_t sourceOffset);
    bool save(bool saveAs = false);
    Leave leave();
    const std::wstring &headerTitle() const {
        return displayTitle;
    }
    bool modified() const;
    bool busy() const;
    FileStamp savedStamp() const {
        return diskStamp;
    }
    bool canReload() const;
    void setExternalChange(bool changed) {
        externalChanged = changed;
    }
    bool isPreview() const {
        return preview;
    }
    bool isLive() const {
        return live;
    }
#ifdef VMD_TESTING
    bool sourceFocused() const {
        return GetFocus() == input;
    }
#endif
    RECT previewBounds(int top) const;
    int headerHeight() const;
    const std::filesystem::path &path() const {
        return filePath;
    }
    std::shared_ptr<Document> previewDocument() const {
        return rendered;
    }
    void setVisible(bool visible);
#ifdef VMD_TESTING
    void verify(const std::filesystem::path &testFolder);
#endif
};
} // namespace vm
