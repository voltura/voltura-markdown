# Architecture and code map

[Project overview](../README.md) · [Repository/document map](REPOSITORY.md) · [Build and checks](BUILDING.md)

The reader is a native Windows process with one window per invocation. Its priorities are fast first content, responsive input, and a small executable. Reading uses an immutable document model; optional source editing uses a separate draft and lazily loaded Windows Rich Edit control. There is no browser engine.

## Source ownership

| File | Responsibility | Change it for |
| --- | --- | --- |
| [main.cpp](../src/main.cpp) | Application/window lifecycle, DirectWrite layouts, Direct2D canvas, selection/search, scrolling, themes, toolbar/menu, Help/About navigation | Reading interactions, controls, layout, painting, fullscreen, DPI |
| [search.h](../src/search.h) / [word-character.h](../src/word-character.h) | Ordinal search, sparse and dense hit indexes, highlights, markers and Unicode character classes shared with word counts | Matching, wrapping, cancellation and total-count consistency |
| [document.h](../src/document.h) / [document.cpp](../src/document.cpp) | Encodings, MD4C adapter, formatted text, blocks/runs/cells, source segmentation, safe HTML subset | Syntax, text/anchor model, encoding handling, parser bounds |
| [edit.h](../src/edit.h) / [edit.cpp](../src/edit.cpp) | Markdown text operations and encoding-aware atomic saves | Insertions, source fidelity, conflict detection, warnings |
| [editor.h](../src/editor.h) / [editor.cpp](../src/editor.cpp) | Lazy native editor, toolbar/dialogs, draft state and background work | Editing interactions, undo, preview, validation scheduling |
| [editor-tools.h](../src/editor-tools.h) / [editor-tools.cpp](../src/editor-tools.cpp) | Bounded syntax helpers, replacements, managed assets and links | On-demand editing tools |
| [table-edit.cpp](../src/table-edit.cpp) | Markdown table commands use row and cell boundaries from MD4C | Source positions, container prefixes and caret placement |
| [editor-analysis.cpp](../src/editor-analysis.cpp) / [parse-listener.h](../src/parse-listener.h) | Collect draft headings and reference diagnostics during the renderer's parse | Draft analysis, validation and source offsets |
| [file-stamp.h](../src/file-stamp.h) / [file-watch.h](../src/file-watch.h) / [save-dialog.cpp](../src/save-dialog.cpp) | File identity, change notifications and native overwrite consent | External changes, conflict handling and Save As |
| [recovery.cpp](../src/recovery.cpp) / [picker.cpp](../src/picker.cpp) | Atomic checkpoints and a filterable native list | Recovery and outline selection |
| [html-export.cpp](../src/html-export.cpp) / [print.cpp](../src/print.cpp) | HTML and print generation | Export semantics and pagination |
| [reader-navigation.h](../src/reader-navigation.h) / [reader-viewport.inl](../src/reader-viewport.inl) | Reading history, anchors, hit regions and layout reuse | Navigation and viewport stability |
| [layout-index.h](../src/layout-index.h) / [table-layout.h](../src/table-layout.h) / [code-view.h](../src/code-view.h) | Estimated/measured heights, column tracks, folding and line numbers | Layout algorithms |
| [reader-accessibility.cpp](../src/reader-accessibility.cpp) / [native-colors.h](../src/native-colors.h) | On-demand UI Automation text ranges and shared system colors | Accessibility and contrast themes |
| [background.h](../src/background.h) / [window-job.h](../src/window-job.h) | Pool submission, cancellation and ownership of delayed results | Worker lifetimes |
| [images.h](../src/images.h) / [images.cpp](../src/images.cpp) | Background image queue/cache, local/HTTPS reads, WIC and NanoSVG decoding | Image formats, fetch/decode limits, caching |
| [shell.h](../src/shell.h) / [shell.cpp](../src/shell.cpp) | Preferences, links, registration, clipboard/file actions, external app chooser, license text | Windows integration and persisted options |
| [empty-state.h](../src/empty-state.h) / [empty-state.cpp](../src/empty-state.cpp) | Static native vector illustration | Empty-view artwork and matching icon source |
| [app.rc](../assets/app.rc) / [app.manifest](../assets/app.manifest) | Embedded icon, version metadata, platform/DPI declarations | Executable identity and Windows resources |
| `scripts/installer.nsi` / `scripts/build-installer.ps1` | NSIS packaging, per-user install/upgrade/uninstall integration | Optional Windows Setup distribution |
| [CMakeLists.txt](../CMakeLists.txt) | Targets, static runtime, system libraries, test registration | Build dependencies and packaging configuration |

`vm::Document` retains original decoded source, rendered text, flat blocks, path/encoding metadata. Timing fields exist only in the instrumented test build. `Block` references text ranges with style/link `Run` entries and table `Cell` entries. A sampled reserve limits growth of the contiguous block array. Table cells allocate only on rows. Runs and language labels refer to stable nodes owned by the document. A search or statistics job takes a shared immutable snapshot of the text it reads, so a save can adopt exact disk line endings on the UI thread without changing a worker's input. Ordinary text has no style record; image, language and anchor metadata allocate only when present. The flat structure avoids a native window/widget per Markdown element.

## Document flow

```text
Command line / Open / drop
          ↓
App starts cancellable background load
          ↓
Read bytes → detect/decode encoding → MD4C callbacks
          ↓
Document { source, formatted text, blocks/runs/cells }
          ↓
Completion message to UI thread (discard obsolete work)
          ↓
Index block heights → lay out viewport and nearby blocks
          ↓
Bounded DirectWrite layouts → Direct2D document canvas
```

Parsing covers the complete document for references and nesting. Layout is progressive around the viewport. Very long source/code/paragraph text is split into bounded layout units; unusually long table cells use continuation rows. Parsed document/source memory still grows with input, independently of bounded layout and image caches.

Source view derives blocks lazily from the original decoded source. Large inputs build initial height estimates on the loading worker. A grouped Fenwick tree stores a float per block and double-precision group sums. The visible layout takes priority when the viewport changes. Measured height updates are logarithmic. Theme/view changes retain document structure and reuse or rebuild layout as appropriate. If a block cannot be laid out, its text remains readable locally; parser failure retains the complete text in reading mode when memory permits. Selection/copy never modifies source bytes or saves files.

## Independent UI and image paths

The toolbar/header and document canvas are separate windows. Native controls use offscreen buffering. Scrolling or image completion invalidates the document area; the loading spinner invalidates its own small region. Keep redraw regions narrow so document activity cannot cause repeated toolbar painting.

Visible/nearby image blocks request `vm::Images` entries. Background workers fetch/decode with bounded work and cache limits, then notify the UI. Text interaction does not wait for image network or decoding work. WIC handles PNG/JPEG/GIF, and NanoSVG handles a restricted static SVG subset.

The first match runs independently. After the first highlighted frame, a lower-priority job counts overlapping hits. Sparse matches keep exact offsets. Dense matches use one bit per source unit plus sampled positions. An existing index answers next and previous queries directly. A failed index allocation falls back to counting without highlights.

The window owns one current job per operation. Completion messages wake the UI without carrying pointers. Replacing a job or closing the window revokes its notification target before the handle can be reused. Image workers drain a bounded queue and reuse session handles between batches. They retain only shared state while a slow read finishes. The editor uses revision checks to discard stale results.

The shell boundary owns optional per-user registration, file clipboard data, supported URL launching, Explorer, and the external-editor chooser. Default application selection remains with Windows Settings. Preferences are small per-user local data; the separate test executable can use temporary preferences. Production `vmd.exe` and its parser exclude test state, options, verification routines, failure injection and timing code with `VMD_TESTING` guards; `vmd-test.exe` and `markdown_test` explicitly enable those guards.

## Change and verification map

| Change area | Relevant evidence |
| --- | --- |
| Parsing/encoding/source fidelity | [tests.cpp](../tests/tests.cpp), [CommonMark runner](../scripts/commonmark.py), [compatibility guide](COMPATIBILITY.md) |
| Images, registry, clipboard, Unicode paths | [integration.cpp](../tests/integration.cpp); registry tests use an isolated override |
| UI Automation, task activation and selection | [external accessibility client](../tests/accessibility.cpp) and [isolated runner](../scripts/test-accessibility.py) |
| Editing, undo, drafts, conflict prompts and split scrolling | [editor tests](../tests/edit.cpp), [regression cases](../tests/maintenance.cpp), [window fixtures](../tests/editor-window.inl), [workflow runner](../scripts/test-editing.py) |
| Toolbar, search, scrolling, themes, fullscreen, Help/About | `vmd-test.exe --verify-ui`, [showcase fixture](../tests/showcase.md), actual light/dark display inspection |
| Runtime/resources/icon/version | [package verifier](../scripts/verify-package.py), [artwork notes](../assets/ICON-NOTES.md), clean Windows execution |
| Startup/layout/memory | [benchmark runner](../scripts/benchmark.py), [performance methodology](../PERFORMANCE.md), actual cold/warm conditions |

Editor initialization, parsing, validation, and saving do not run during reader startup. Typing marks a revision without copying the full source on each keystroke; a 400 ms timer captures a snapshot for cancellable background parsing and validation. Revision checks reject stale results. Preview reuses the renderer and leaves the native source/undo buffer alive. Optional live preview publishes completed draft revisions without changing typing focus, with side-by-side panes at 1000 logical pixels and stacked panes below that width. The renderer uses the preview pane width and maps pointer input from that pane; the main header retains the window width. Saving makes the source read-only and reuses a current preview for the same destination. A worker checks the disk baseline, writes and flushes a sibling temporary file, rechecks the baseline and replaces the destination. Overwrite consent is tied to the version the user was shown. Link checks run separately and never gate saving. Abandoning a dirty session is centralized in the window lifecycle; update-driven restarts veto dirty drafts rather than storing draft text in restart snapshots.

Known native edits accumulate a changed interval, allowing snapshot capture to read only that interval. Undo, overtype, and uncertain mutations fall back to full capture. Visible source highlighting is bounded and suspends formatting undo records. Outline/fence maps come from background snapshots. Recovery has a separate periodic worker so continuous typing still checkpoints; retired recovery writers are drained before normal close. Image copying, replacement, export, and external-change probes use revision-checked background jobs. Print cancellation uses CancelDC with synchronized HDC ownership. None of these workers run during reader startup.

See the [code style guide](CODE-STYLE.md) before editing. Keep new functionality in the existing owner when it remains cohesive; extract a dedicated module when complexity justifies it, without adding layers solely for file-count symmetry. Preserve read-mode behavior and measure performance-sensitive changes.
