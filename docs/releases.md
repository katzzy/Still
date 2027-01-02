# Packaging and releases

[Developer guide](development.md) · [Local packages](#package-a-release) · [Publication](#publish-a-release) · [Recovery](#verify-and-recover)

Run commands in PowerShell 7 from the repository root. Local packaging produces files under `dist/`. Only pushing a signed release tag requests publication. Git signs the tag with OpenPGP. Windows file signing is a separate option.

## Unreleased Windows 11 migration notes

Still now requires Windows 11 24H2 (build 26100) or newer on x64 or ARM64. Existing users should read the [English guide](user-guide.md#configuration-file) or [中文指南](user-guide.zh-CN.md#配置文件) before upgrading.

- **Configuration change.** The installer and portable app share UTF-8 TOML v2 at `%LOCALAPPDATA%\Still\config.toml`. Still leaves the old INI untouched. Use **Settings → Advanced → Import legacy INI…** to preview and confirm a merge. Copy custom presets yourself and update old keymap command IDs. Keep the original files until you have checked the result.
- **Workspaces.** Move running tabs and their splits between windows in one process. Find commands by name or hierarchical ID in the command palette. Settings now supports search, field and page resets, and review of conflicting edits.
- **Rendering.** Windows on one adapter share graphics devices and recover independently. UI-thread rendering remains the default. Additional composition layers remain experimental.
- **Windows integration.** Installed copies add taskbar launch tasks and background notifications. Setup keeps the classic Explorer command available when optional package registration fails. The portable copy leaves shell registration to the installer. Still leaves your default terminal selection unchanged.

## Test the workflow locally

With Git and GnuPG installed, run the [release tests](../tests/release.ps1). They create a temporary signing key and a local Git remote under `build/`. They do not publish to GitHub.

```powershell
pwsh -NoProfile -File tests/release.ps1
```

## Package a release

Install Inno Setup 6.3 or newer. The build script looks for `ISCC.exe` in the dependency directory and on `PATH`, then checks the default installation folders for Inno Setup 7 before 6. To select a specific compiler, pass its path with `-InnoCompiler`.

Build into a fresh output directory under `dist\`. Without `-OutputDirectory`, the script uses `dist\<version>` for x64 and `dist\arm64\<version>` for ARM64. Each architecture ships its own ZIP, installer, checksum list and provenance file.

```powershell
.\scripts\build.ps1 -Package -OutputDirectory dist\candidate
.\scripts\verify-package.ps1 -Directory dist\candidate
```

The build script tests the application, produces the installer, portable ZIP, checksum manifest, and provenance file, and verifies the packages before making them available in the output directory. The ZIP and installer use the same [payload manifest](../installer/payload.txt), which includes the configuration example, both user guides, and third-party notices.

For optional Windows 11 Explorer integration, add `-PackageIdentity` to a signed package build with `-SigningThumbprint`, `-SignTool` and `-TimestampUrl`. Use a certificate in the current user's personal store and the SDK SignTool beside MakeAppx. The certificate subject supplies both manifest publishers. The installer alone carries the signed identity MSIX, deployment helper and native Explorer DLL. The portable ZIP never registers them.

The Explorer task controls both registrations. Setup retains the classic commands if deployment fails. Check the setup log for the deployment result. Test each architecture with `-InstallLifecycle` on a disposable desktop that trusts the signer. When running `verify-package.ps1` directly on this variant, include `-ExpectIdentity`. Verify both folder and background commands, reinstall, task deselection and uninstall. Check an untrusted package separately for classic fallback.

The package provenance records the Release CTest run as `passed` or `skipped`. A local build can use `-Package -SkipTests` to produce packages for inspection. Publishing requires `passed` provenance from the packaged commit.

On a disposable runner, CI uses `build.ps1 -Package -InstallLifecycle` to run the lifecycle checks during package verification. To check Explorer integration, configuration preservation, and uninstall cleanup, run the installer lifecycle test in a disposable Windows user profile. Add `-PreviousInstaller <path>` to check upgrades from an earlier installer. The default lifecycle check reinstalls the current package. When changing migration or cleanup rules, verify the prior installer and confirm the legacy files or settings exist before testing the upgrade.

```powershell
.\scripts\verify-package.ps1 -Directory dist\candidate -InstallLifecycle
```

For Windows Authenticode signatures, pass `-SigningThumbprint`, `-SignTool`, `-TimestampUrl`, and `-RequireSigned` to the build script. Pass `-RequireSigned` to the verifier to enforce signatures.

## Publish a release

### Configure GitHub before the first release

1. Protect `main` and restrict creation of `v*` tags to release maintainers using repository rulesets. Block updates and deletions. A tag selects the workflow code that runs, so restrict who can create tags even with signature checks enabled.
2. Allow `v*` **tags** in `release-preview` and `release-stable`. Replace any branch-only deployment restriction. Configure [required reviewers](https://docs.github.com/en/actions/reference/workflows-and-actions/deployments-and-environments#required-reviewers) for `release-stable` and set its environment variable `STILL_STABLE_RELEASE_ENABLED` to `true`. With a single eligible maintainer, allow self-review. Approve stable deployments from **Review deployments**. The variable alone does not enforce review.
3. CI imports [the public key](../scripts/release-key.asc) and checks the exact signing fingerprint in [release-common.ps1](../scripts/release-common.ps1). To rotate keys, verify the new fingerprint independently, update both files through review and merge before signing new tags. Keep private keys off CI.

### Sign the version on main

Merge the desired `CMakeLists.txt` version into `main` and check Windows CI. Use `-alpha.N`, `-beta.N` or `-rc.N` for prereleases and an empty `STILL_VERSION_SUFFIX` for stable releases. Branch pushes and version changes alone never publish a release.

From a trusted checkout with SignRelay configured as Git's OpenPGP signer, supply the exact version on `origin/main`. The following example **pushes a real tag** and starts publication. Replace the example version before running it.

```powershell
.\scripts\tag-release.ps1 -Version 0.1.0-alpha.6
```

The script refreshes `origin/main`, checks the version and remote tags, signs `v<version>` with the annotation `Release v<version>`, verifies the signature and pushes only that object. After a network failure, the same command can reuse a matching verified local tag.

### Verify and recover

A `v*` tag push starts the [Release workflow](../.github/workflows/release.yml) with signature, name, version, release order and `main` ancestry checks. Windows Server 2025 tests x64 and Windows 11 tests ARM64. After both jobs pass, CI checks the same signed tag object again and publishes the verified x64 and ARM64 packages. Keep PR titles and descriptions in English for generated release notes.

Wait for publication before pushing a newer version. Use **Re-run failed jobs** on the original run to resume an incomplete draft. A changed tag or conflicting attachment stops publication. Use a higher version for source fixes and preserve public tags and attachments.

| Symptom | Next step |
| --- | --- |
| The version differs from `origin/main` | Check the merged version and suffix. Merge any required change before tagging. |
| The signer is untrusted | Compare the signing fingerprint with the reviewed public key. Stop until they match. |
| The push failed | Check `git ls-remote --tags origin`. If the tag is absent, retry with the same verified local tag. If present, inspect the original workflow run. |
| A stable deployment is waiting | Check the `release-stable` reviewer rule and approval status. |
| A draft has conflicting assets | Compare the original build's provenance and hashes. Preserve existing public assets and investigate before retrying. |
