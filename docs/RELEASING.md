# Local releases and signing

Stable automatic updates use the existing executable assets and `SHA256SUMS.txt`. Both executables must retain their expected product/version metadata and the current publisher certificate; unsigned or differently signed assets are rejected. See [automatic updates](UPDATES.md) for staging, shutdown behavior, and isolated validation.

Required: Windows x64, the [build toolchain](BUILDING.md), Python, NSIS 3, and GitHub CLI for publication. Close the reader and run from the repository root.

## Keep source synchronized

Use the primary checkout on `main`; do not use worktrees. Before editing, run `scripts/sync-source.ps1` to fetch and fast-forward a clean checkout. If local edits or commits prevent synchronization, preserve and reconcile them first. Fetching updates remote-tracking history but does not itself update checked-out files.

Before publishing, commit reviewed changes on `main`, push normally, then run `scripts/sync-source.ps1 -CheckOnly`. Publication requires local `HEAD` to match `origin/main` and the selected GitHub repository to match `origin`. The release script checks this before building and again before publication, so a stale checkout cannot silently create a new release. Finish by fetching and confirming local `main`, `origin/main`, and the release tag agree.

## Prepare assets

```powershell
.\scripts\release.ps1
```

Builds/tests the app, runs CommonMark/package checks, builds Setup, and writes preview assets under ignored `build/releases/<version>/`: both executables, `SHA256SUMS.txt`, `RELEASE-NOTES.md`, and `release-manifest.json`. A configured local certificate signs both executables automatically. Preparation does not publish or modify Git.

Set the version in `CMakeLists.txt` and add `docs/releases/<version>.md`. CMake generates the app version for About and the Windows resources. Package verification checks the fixed numeric and visible text versions against the same source. Use `-NotesPath` for alternative reviewed notes. Placeholders are rejected. Existing release directories are not overwritten; inspect partial output after a failed run. Never reuse a published version for changed assets.

To run the isolated installer lifecycle against a built candidate while keeping a previous signed distribution in place, run `.\scripts\test-installer.ps1 -AppBinary .\build\Release\vmd.exe`. It verifies the production binary and uses a separate test installation, shortcut and registry entry.

## Sign locally

Create a local self-signed certificate once:

```powershell
.\scripts\setup-signing.ps1
.\scripts\release.ps1
```

Setup reuses the configured key on subsequent runs. Its non-exportable RSA private key stays in Windows CurrentUser Personal; the public certificate and configuration are stored under `%LOCALAPPDATA%\Voltura\Markdown\Signing`, outside the repository. No trusted-root or trusted-publisher stores are changed. A self-signed signature does not establish public publisher trust or remove Windows warnings.

Release preparation uses SHA-256 and an RFC 3161 timestamp, signs the reader before embedding it in Setup, then signs Setup separately. Both file digests, signer identities, and timestamps are verified before hashing. Verification only permits the expected untrusted-root result for the explicitly configured self-signed key; other signature errors fail.

To prepare another local build without overwriting existing output:

```powershell
.\scripts\release.ps1 -OutputDirectory .\build\releases\1.0.0-self-signed
```

Use `-Unsigned` to explicitly bypass local signing. For a different existing CurrentUser code-signing certificate, pass its thumbprint and RFC 3161 timestamp URL:

```powershell
Get-ChildItem Cert:\CurrentUser\My -CodeSigningCert |
    Select-Object Subject, Thumbprint, NotAfter
$thumbprint = Read-Host 'Certificate thumbprint'
$timestamp = Read-Host 'RFC 3161 timestamp URL'
.\scripts\release.ps1 -CertificateThumbprint $thumbprint -TimestampUrl $timestamp
```

Explicit certificates require trusted verification unless `-AllowSelfSigned` is also supplied. Keep private keys and credentials outside the repository. The release manifest distinguishes self-signed, trusted, and unsigned assets. See [SignTool](https://learn.microsoft.com/en-us/windows/win32/seccrypto/signtool).

Check signing configuration without changing a file. Include `-AllowSelfSigned` for a self-signed certificate even if Windows reports its signature as valid.

```powershell
.\scripts\sign.ps1 -Path .\dist\vmd.exe -CertificateThumbprint $thumbprint -TimestampUrl $timestamp -ValidateOnly
```

Run `./scripts/test-signing.ps1` after building to check timestamping, signer pinning, and rejection of modified executables using the local signing configuration.

## Publish explicitly

Requires an existing repository, authenticated GitHub CLI, and a clean committed checkout. Start with a fresh release output directory:

```powershell
$repository = Read-Host 'GitHub repository (owner/name)'
.\scripts\release.ps1 -Publish -Repository $repository
```

Add signing parameters for signed assets. Default publication uses `v<version>-preview.1`, marked prerelease and not latest. Select a later preview with `-PreviewNumber 2` and its reviewed `-NotesPath`; use a fresh `-OutputDirectory` when the version already has prepared assets. Use `-Stable` only after all gates below pass and stable notes are reviewed; it publishes `v<version>`. The script rechecks the source revision before publication.

After a network failure, inspect the remote release before retrying. Re-download published executables and compare their SHA-256 values. Do not silently replace assets under an existing version.

## Release checklist

- [ ] Review public files, metadata, MIT/dependency notices, and private security reporting.
- [ ] Synchronize version/notes; date the changelog when publishing.
- [ ] Run formatting, native/CommonMark/package checks, and both UI exit paths.
- [ ] Run isolated installer lifecycle tests and inspect wizard appearance/scaling.
- [x] Maintainer reports clean Windows execution without developer runtimes verified (2026-10-17).
- [x] Installer lifecycle automation passes; maintainer reports default association checks completed (2026-10-17). Developer associations remain unchanged.
- [x] Simulated mixed-DPI changes, fullscreen restoration, keyboard/copy/search, and both themes pass. Physical monitor movement remains additional hardware coverage.
- [ ] Compare startup, search, typing, scrolling, memory and package sizes against the previous release. Record the results and any hardware coverage gaps in [Performance](../PERFORMANCE.md).
- [ ] Record source/toolchain, checks, artifact identity, and signing state in the manifest.
- [ ] Re-download published assets and verify hashes.

Use [Building](BUILDING.md) for commands and [Performance](../PERFORMANCE.md) for methodology. Outstanding checks are in [Compatibility](COMPATIBILITY.md#platform). Publish a clearly labeled preview while gates remain unresolved.

Release assets contain executable packages and metadata only: exclude PDBs, tests, benchmarks, and build trees. Use the [notes template](RELEASE-NOTES-TEMPLATE.md) for concise download/use instructions. All preparation, signing, and publication run locally; GitHub Actions is not required.

Stable publication also rebuilds and publishes the product page locally. Both download links are pinned to the matching release tag, including the versioned installer filename, so cached pages keep working after later releases. Publish each stable version through this script so the page and installer remain synchronized.
