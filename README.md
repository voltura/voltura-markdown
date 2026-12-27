# Voltura Markdown

<img src="assets/icon-master.png" width="96" height="96" alt="Voltura Markdown document and lightning icon">

A fast, compact Markdown reader and editor for Windows 10/11 x64. One portable executable, a minimal interface, and light/dark themes. Open documents in reading mode and edit when you need to.

[Version 1.4.1](docs/releases/1.4.1.md) fixes table edits that could change nearby text, preserves mixed line endings on save and improves keyboard navigation and screen reader support. See [all 100 fixes](docs/releases/1.4.1-fixes.md).

## Download

Visit the [product website](https://markdown.voltura.se/) or open [Releases](https://github.com/voltura/voltura-markdown/releases) and choose an asset:

| Download | Use |
| --- | --- |
| **`vmd.exe`** | Portable reader and editor. Download, keep in a suitable folder, and run. |
| **`VolturaMarkdown-Setup-<version>-win-x64.exe`** | Per-user installation with a Start menu shortcut and Windows uninstall entry. |

The published Windows downloads are self-signed and timestamped. Choose an executable asset to run the app. GitHub’s source archives contain the code.

Setup requires no administrator access. Its optional **Choose as default Markdown reader** checkbox opens Windows Default apps so you can make the final choice.

## Use

Double-click the app, use **Ctrl+O**, or drop a `.md` file onto its window. You can also pass a full document path:

```powershell
.\vmd.exe "C:\Documents\example.md"
```

The app starts in a normal window without a document, and fullscreen when launched with a document (unless **Start fullscreen** is disabled). **F11** switches window modes. In reading mode, **Escape** closes directly when launched with a file path, including from Explorer; otherwise it leaves fullscreen or closes a normal window. Search and Help/About are dismissed first. Modified drafts prompt to save, discard, or cancel before closing. Press **F1** for Help.

To update, close the reader and replace the portable executable, or run the newer Setup. Documents and preferences are retained.

## Features

- Formatted Markdown and selectable, read-only source.
- Optional edit mode, new documents, live preview, validation warnings, Save, and Save As.
- **Split** keeps Markdown and the preview together. Drag the dotted divider to resize the panes. Choose **Source**, **Preview** or **Read** to change views.
- Filter headings with **Ctrl+Shift+O**. Move between links with **F7** and **Shift+F7**, then press **Enter** to follow a link. Return to your previous reading position with **Alt+Left**.
- Click a task in the preview to update its source. **Ctrl+Shift+D** shows source and selection statistics. **Ctrl+Shift+R** opens draft recovery.
- Helpers for headings 1–6, bold/italic/underline, lists, tables, links, images/placeholders, and code blocks.
- Find/Replace, a heading outline, smart list continuation, source/code highlighting, and table row/column editing.
- Synchronized live-preview scrolling, clipboard/image-file drops into managed assets, and local crash-recovery drafts.
- Export formatted HTML, print, or create a PDF with a Windows PDF printer.
- Search, copy, zoom, smooth scrolling, and DPI-aware controls.
- Wrap, number or collapse code and copy the complete block in one click. Common language labels enable syntax coloring.
- Light/dark themes, including menus, dialogs, file/print pickers, tooltips, scrollbars, Help, and About.
- Tables, task lists, footnotes, alerts, Unicode, and local/HTTPS images.
- HTML tables with merged cells, captions, nested tables and images; HTML image dimensions, light/dark pictures, subscripts, superscripts, and sharper SVG badges. Adjacent Markdown badges wrap together.
- Colored links show their destination on hover. Rich HTML uses a native presentation subset; exceptionally large table bands fall back to readable child blocks.
- Copy file/name/path, show in Explorer, and choose an external editor.
- Optional `.md` registration through Windows Settings.
- Opt-in stable automatic updates with publisher-signature and checksum verification. Manual updates restore unchanged open documents and reading positions.

The portable reader needs no companion DLLs, browser engine, .NET, or Visual C++ redistributable. Reading stays read-only until you choose **Edit Markdown** (**Ctrl+E**). **Ctrl+N** starts a new document; **Ctrl+S** saves explicitly. A missing full file path supplied at startup offers to create a draft at that location, writing it only when you save.

## Documentation

- [User guide](docs/USER-GUIDE.md) · [Supported formats and limits](docs/COMPATIBILITY.md)
- [Release notes](docs/releases/1.4.1.md) · [Changelog](CHANGELOG.md)
- [Folder and document map](docs/REPOSITORY.md) · [Architecture](docs/ARCHITECTURE.md)
- [Build and verify](docs/BUILDING.md) · [Code style](docs/CODE-STYLE.md) · [Performance](PERFORMANCE.md)
- [Local releases and signing](docs/RELEASING.md) · [Product website](docs/PAGES.md)
- [Automatic updates](docs/UPDATES.md)
- [Contributing](CONTRIBUTING.md) · [Security reporting](SECURITY.md)

The separate `site/` product website introduces the app; this README introduces the source repository. Build, signing, release, and website publication use local scripts, without GitHub Actions.

## License

[MIT](LICENSE), copyright © 2026 Voltura AB. Developed by Joakim Skoglund. Dependencies and test fixtures retain their [own licenses and attribution](THIRD-PARTY-NOTICES.md).
