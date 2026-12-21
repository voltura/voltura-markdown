# Product site and GitHub Pages

The end-user page lives in [site/](../site/), separate from developer documentation. It uses static HTML, CSS and one local script. No external fonts, scripts or tracking are needed. The download links, app pictures and FAQ also work without JavaScript.

## Build and preview

Use the intended repository and release tag. These commands only generate local output; they do not create a repository, release, or website:

```powershell
.\scripts\build-pages.ps1 -Repository voltura/voltura-markdown
python -m http.server 8080 --bind 127.0.0.1 --directory build/pages
```

Open `http://127.0.0.1:8080`; Ctrl+C stops the server. Output lives in ignored `build/pages`. Repository/release links become usable once those destinations are actually published.

`-ReleaseTag` points downloads directly at a `vMAJOR.MINOR.PATCH` tag, optionally with a prerelease suffix. The installer filename uses that tag's numeric version. Omit it to use the stable tag matching `CMakeLists.txt`. Both downloads stay pinned to the same release. Ensure the chosen release contains both matching assets.

## Refresh the app pictures and sharing cards

The System setting follows browser color changes. Dark and Light override it. The site remembers this choice and the motion pause button locally when browser storage is available. The app pictures follow the resolved theme. These controls affect only the website.

Build the x64 Release test target first. The capture script opens the Markdown examples on an isolated Windows desktop and exports the reader, split editor, search and code views in both themes. It reads the sample documents and generated island scene from `assets/promo/` and leaves your app preferences alone. The examples, site artwork and development tools stay outside the Windows package.

```powershell
uv run --no-project --with pillow python scripts/capture-site.py
uv run --no-project --with playwright python scripts/create-social-preview.py
```

The second command uses headless Chrome by default. Pass `--channel msedge` for Microsoft Edge. It renders [the sharing template](../scripts/social-preview.html) with the real reader pictures, app icon and local site stylesheet. The two translucent wave layers come from Voltura’s homepage artwork. Instrument Sans is served locally with its [font license](../site/assets/instrument-sans-OFL.txt).

| Use | Checked-in file | Dimensions |
| --- | --- | --- |
| Open Graph | [Dark reader](../site/assets/social-preview.png) | 1200 × 630 |
| Large Twitter/X card | [Light reader](../site/assets/social-preview-light.png) | 1200 × 600 |

Both card URLs are absolute HTTPS metadata. Neither card is fetched during an ordinary page view. Update the image query string on artwork changes so cached social cards can refresh.

## Verify the site locally

Run the preview server above, then use a second terminal. The test tools install inside ignored `build/` and add no visitor dependencies.

```powershell
npm install --prefix build/site-tools --no-save --no-package-lock playwright axe-core
.\build\site-tools\node_modules\.bin\playwright.cmd install chromium webkit firefox
node scripts/test-pages.cjs http://127.0.0.1:8080/ chromium webkit firefox
```

The checks cover 30 widths from 320 to 2560 CSS pixels, keyboard and pointer interactions, the theme and motion controls, enlarged images, storage restrictions, script-free navigation, download paths and automated accessibility rules. Inspect the screenshots visually and verify the actual executable downloads after publication.

## Publish explicitly

The repository must already exist. Install Git/GitHub CLI and configure authentication, a Git commit identity, and repository push/Pages administration permissions.

```powershell
# Build only; no remote changes:
.\scripts\publish-pages.ps1 -Repository voltura/voltura-markdown -ReleaseTag v1.3.9

# Publish only after reviewing the local output and real release downloads:
.\scripts\publish-pages.ps1 -Repository voltura/voltura-markdown -ReleaseTag v1.3.9 -Publish
```

`-Publish` sends the generated files through GitHub's Git database API, preserves existing `gh-pages` history and `CNAME`, updates the remote ref without force, then configures [branch-based Pages](https://docs.github.com/en/rest/pages/pages) at `gh-pages:/`. It never creates another local checkout or switches the primary source away from `main`. No project GitHub Actions workflow is required. A concurrent branch update is rejected normally; review and rerun rather than force-publishing.

If Pages settings fail after the branch push, inspect the error and **Settings → Pages**. Verify the public URL and both downloads once deployment completes.

## Custom domain

The public product address is [https://markdown.voltura.se/](https://markdown.voltura.se/). GitHub Pages serves the existing `gh-pages:/` site directly at this hostname; one.com manages its DNS.

| Setting | Value |
| --- | --- |
| GitHub Pages custom domain | `markdown.voltura.se` |
| Published branch root `CNAME` file | `markdown.voltura.se` |
| one.com DNS type | `CNAME` |
| one.com hostname | `markdown` |
| one.com target | `voltura.github.io` |
| TTL | Provider default |

The DNS target is a hostname without a scheme or repository path. Keep **Enforce HTTPS** enabled after GitHub provisions the custom-domain certificate. The previous `https://voltura.github.io/voltura-markdown/` address redirects to the custom domain.

The publication script preserves the published branch's `CNAME`, so subsequent releases retain the custom domain. After publication, verify that file, the Pages domain and HTTPS settings, styles/artwork, and both downloads. DNS propagation and certificate provisioning can take time; confirm successful HTTPS before declaring the domain ready.

For rollback, remove this hostname's DNS record before removing the GitHub Pages custom-domain binding. Preserve the apex, wildcard, email, and other product DNS records.

## Source map

| File | Purpose |
| --- | --- |
| [index.html](../site/index.html) | Product copy, benefits, FAQ, download links |
| [styles.css](../site/styles.css) | Responsive layout, light/dark themes, focus styles |
| [site.js](../site/site.js) | System appearance, gallery, full-size preview and motion control |
| [capture-site.py](../scripts/capture-site.py) | Private desktop capture of native app views |
| [create-social-preview.py](../scripts/create-social-preview.py) | Both social cards |
| [test-pages.cjs](../scripts/test-pages.cjs) | Local browser checks |
| [build-pages.ps1](../scripts/build-pages.ps1) | Resolve repository/tag/version and copy static assets |
| [publish-pages.ps1](../scripts/publish-pages.ps1) | Explicit local `gh-pages` publication and Pages settings |

Before publishing, check narrow/desktop layouts, both themes, keyboard access, FAQ expansion, assets, and real download links. Keep build/architecture details in developer documentation.
