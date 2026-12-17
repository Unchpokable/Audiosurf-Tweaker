#!/usr/bin/env bash
# Builds a ready-to-run distributable bundle of Audiosurf Tweaker into /distr/.
# Bash/Git-Bash-under-Windows counterpart of Deploy.ps1 - same steps, same output layout, kept in
# sync by hand since there's no cross-shell script-sharing story here worth the indirection.
#
# Publishes TweakerUI as a win-x64 Native AOT executable. No .NET runtime install is needed.
# Native Avalonia/Skia/HarfBuzz libraries and TweakerNative.dll remain beside the executable;
# there is no CoreCLR bundle or first-launch self-extraction.
# LegacyDataConverter stays on .NET Framework 4.8.1 and is merged by ILRepack.
# Native package debug symbols are removed from the public bundle.
#
# asbridge.exe is NOT built separately here - TweakerUI.csproj already has its own CMake pre-build
# hook (BuildAsBridge/CopyAsBridge targets) that runs as part of any build, including the one
# `dotnet publish` performs internally. It only lands in the intermediate build output though, not
# in the publish folder itself (that target copies to $(OutDir), which `dotnet publish`'s own
# file-tracking doesn't pick up since asbridge.exe isn't a project item) - so this script locates
# it after publish and copies it across explicitly as a separate step.
#
# LegacyDataConverter has no real .NET Framework equivalent of "self-contained" (the CLR itself is
# an OS component on net481, not something an app can bundle) - instead its own csproj pulls in
# ILRepack.Lib.MSBuild.Task, which IL-merges every dependency DLL straight into
# LegacyDataConverter.exe as part of a normal Release build. What comes out of bin/Release/ is
# already a single dependency-free exe, so this script just copies that one file - no DLLs to drag
# along, no separate ServiceTools/ subfolder needed. TweakerCore.Engine.LegacyConverter shells out
# to "LegacyDataConverter.exe" expecting it directly next to TweakerUI.exe, which is exactly where
# this places it.
#
# Usage: Scripts/Deploy.sh [Configuration] [Runtime] [UpdateChannel] [UpdateBuild]
#   Configuration - default Release
#   Runtime       - RID for the self-contained TweakerUI publish, default win-x64 (the only
#                   supported target - the live game IPC is Windows-only regardless, see roadmap)
#   UpdateChannel - default Nightly
#   UpdateBuild   - release tag, or omitted for a local bundle
#
# TWEAKER_DIST_DIR overrides the folder that receives the bundle (default: <repository>/distr) -
# the counterpart of Deploy.ps1's -DistributionRoot. Scripts/DeployExternal.sh uses it to build
# next to the repository instead of inside it; see that script and development.md for why.

set -euo pipefail

CONFIGURATION="${1:-Release}"
RUNTIME="${2:-win-x64}"
UPDATE_CHANNEL="${3:-Nightly}"
UPDATE_BUILD="${4:-}"

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(dirname "$SCRIPT_DIR")"
DIST_DIR="${TWEAKER_DIST_DIR:-$REPO_ROOT/distr}"
# Callers may hand over a Windows path (e.g. built with cygpath -w); the file tools below want a
# Git Bash one.
case "$DIST_DIR" in
    [A-Za-z]:[\\/]*) DIST_DIR="$(cygpath -u "$DIST_DIR")" ;;
esac
TWEAKER_UI_PROJ="$REPO_ROOT/TweakerUI/TweakerUI.csproj"
LEGACY_CONVERTER_PROJ="$REPO_ROOT/LegacyDataConverter/LegacyDataConverter.csproj"

# The sky package and the script project are submodules: fail before distr/ is touched.
. "$SCRIPT_DIR/DeployPreflight.sh"
assert_deploy_sources "$REPO_ROOT"

echo "==> Cleaning $DIST_DIR"
# Retried, same as Deploy.ps1: Explorer/Defender/the indexer transiently hold a directory handle open
# right after a large exe is deleted from inside it often enough in practice that a single attempt
# flakes ("Device or resource busy"), and dying here throws away the whole publish that follows.
for attempt in 1 2 3 4 5; do
    rm -rf "$DIST_DIR" 2>/dev/null && break
    if [ "$attempt" -eq 5 ]; then
        echo "ERROR: could not remove $DIST_DIR - something is holding a handle inside it" >&2
        exit 1
    fi
    sleep 0.5
done
mkdir -p "$DIST_DIR"

# --- 1. TweakerUI: Native AOT publish -------------------------------------------------------
TWEAKER_OUT="$DIST_DIR/TweakerUI"
echo "==> Publishing TweakerUI ($CONFIGURATION, $RUNTIME, Native AOT)"
dotnet publish "$TWEAKER_UI_PROJ" -c "$CONFIGURATION" -r "$RUNTIME" --self-contained true \
    -p:PublishAot=true \
    "-p:TweakerReleasePayload=$(cygpath -m "$TWEAKER_OUT/PluginPayload")" \
    -p:DebugType=none -p:CopyOutputSymbolsToPublishDirectory=false \
    -o "$TWEAKER_OUT"

# See header - native SkiaSharp/HarfBuzzSharp *.pdb files ride along regardless of the
# DebugType/CopyOutputSymbolsToPublishDirectory switches above (those only cover managed PDBs).
rm -f "$TWEAKER_OUT"/*.pdb

# Skins ride beside the exe: the Skin Changer reads <app>/Skins. BundledSkins is a submodule, and
# its LICENSE travels with the packs.
SKINS_OUT="$TWEAKER_OUT/Skins"
mkdir -p "$SKINS_OUT"
find "$REPO_ROOT/BundledSkins" -maxdepth 1 -type f ! -name '.*' -exec cp -f {} "$SKINS_OUT/" \;
echo "    BundledSkins -> $SKINS_OUT"

echo "==> Locating asbridge.exe from the CMake pre-build hook"
ASBRIDGE_EXE="$(find "$REPO_ROOT/TweakerUI/bin" -iname "asbridge.exe" -printf '%T@ %p\n' 2>/dev/null | sort -rn | head -1 | cut -d' ' -f2-)"
if [ -z "$ASBRIDGE_EXE" ]; then
    echo "ERROR: asbridge.exe not found under TweakerUI/bin - did the CMake pre-build hook run/fail silently?" >&2
    exit 1
fi
cp -f "$ASBRIDGE_EXE" "$TWEAKER_OUT/"
echo "    $ASBRIDGE_EXE -> $TWEAKER_OUT"

echo "==> Locating InjectHelper.exe from the CMake pre-build hook"
INJECT_HELPER_EXE="$(find "$REPO_ROOT/TweakerUI/bin" -iname "InjectHelper.exe" -printf '%T@ %p\n' 2>/dev/null | sort -rn | head -1 | cut -d' ' -f2-)"
if [ -z "$INJECT_HELPER_EXE" ]; then
    echo "ERROR: InjectHelper.exe not found under TweakerUI/bin - did the CMake pre-build hook run/fail silently?" >&2
    exit 1
fi
cp -f "$INJECT_HELPER_EXE" "$TWEAKER_OUT/"
echo "    $INJECT_HELPER_EXE -> $TWEAKER_OUT"

# The plugin ships as PluginPayload/ - a mirror of the layout its files take inside the game, so
# installing it is a plain copy of the tree (Docs/Internal/plugin-offline-mode.md В§6.1, В§6.3):
#
#     PluginPayload/channels/TweakerPlugin.dll      the game loads this by itself at startup
#     PluginPayload/TweakerStuff/Scripts/*.lua      loose Lua files, edited without a rebuild
#     PluginPayload/TweakerStuff/SkyboxReplacer/Skyboxes/*.sky    shipped sky packages
#
# CopyTweakerPlugin stages the payload from this publish directly into the distribution.
assert_plugin_payload "$TWEAKER_OUT/PluginPayload"

# --- 2. LegacyDataConverter: old-style net481 csproj, needs full MSBuild, not dotnet CLI ---------
echo "==> Locating MSBuild.exe (LegacyDataConverter is net481, dotnet CLI can't build it)"
VSWHERE="/c/Program Files (x86)/Microsoft Visual Studio/Installer/vswhere.exe"
if [ ! -f "$VSWHERE" ]; then
    echo "ERROR: vswhere.exe not found at $VSWHERE - is Visual Studio installed?" >&2
    exit 1
fi
MSBUILD="$("$VSWHERE" -latest -requires Microsoft.Component.MSBuild -find "MSBuild\\**\\Bin\\MSBuild.exe" | head -1)"
if [ -z "$MSBUILD" ]; then
    echo "ERROR: MSBuild.exe not found via vswhere" >&2
    exit 1
fi

echo "==> Building LegacyDataConverter ($CONFIGURATION)"
# Platform=AnyCPU pinned explicitly, and every switch below uses the single-dash long form
# (-p:/-restore/-nologo), not /p:/-restore - Git Bash rewrites a bare leading "/" into a POSIX
# path lookup (e.g. "/restore" -> some unrelated filesystem path), which silently corrupts the
# MSBuild command line. Single-dash long-form switches sidestep that entirely (MSBuild accepts
# both forms on Windows).
"$MSBUILD" "$LEGACY_CONVERTER_PROJ" -p:Configuration="$CONFIGURATION" -p:Platform=AnyCPU -restore -verbosity:minimal -nologo

# ILRepack.Lib.MSBuild.Task's own default Release-only target already merged every dependency DLL
# into this one exe and deleted the loose copies - just the single file to copy, straight next to
# TweakerUI.exe (see the header / LegacyConverter.cs for why it must live there, not a subfolder).
LEGACY_EXE="$REPO_ROOT/LegacyDataConverter/bin/$CONFIGURATION/LegacyDataConverter.exe"
if [ ! -f "$LEGACY_EXE" ]; then
    echo "ERROR: LegacyDataConverter.exe not found at $LEGACY_EXE" >&2
    exit 1
fi
cp -f "$LEGACY_EXE" "$TWEAKER_OUT/"
echo "    $LEGACY_EXE -> $TWEAKER_OUT"

# --- 3. twllink: the Lua project linker, Native AOT ----------------------------------------------
# One self-contained exe with no runtime to install (Docs/Internal/lua-engine-fix-roadmap.md В§9.2,
# В§9.9). It goes to DevTools/Binaries/ beside TweakerUI.exe - the folder the Script Dev tab runs it from
# and puts on an editor's PATH (Docs/Internal/script-manager.md В§8.1). Not part of
# PluginPayload/ - it is a tool of the host, and the game never sees it. Published into its own
# folder and only the exe is taken: Native AOT leaves ~16 MB of symbols next to it.
LINKER_PROJ="$REPO_ROOT/TweakerLuaLinker/TweakerLuaLinker.csproj"
LINKER_OUT="$REPO_ROOT/TweakerLuaLinker/bin/publish"
DEVTOOLS_OUT="$TWEAKER_OUT/DevTools/Binaries"
echo "==> Publishing twllink ($CONFIGURATION, Native AOT)"
if ! dotnet publish "$LINKER_PROJ" -c "$CONFIGURATION" -p:PublishAot=true -o "$LINKER_OUT"; then
    echo "ERROR: twllink publish failed - Native AOT links with MSVC (Visual Studio's C++ workload)" >&2
    exit 1
fi
mkdir -p "$DEVTOOLS_OUT"
cp -f "$LINKER_OUT/twllink.exe" "$DEVTOOLS_OUT/"
echo "    $LINKER_OUT/twllink.exe -> $DEVTOOLS_OUT"

# --- 4. The rest of DevTools/: CgrPy ---------------------------------------------------------
# What goes in is decided by TweakerUI.csproj's CopyDevTools target, which stages it as DevToolsPayload/
# (Docs/Internal/dev-bundle-roadmap.md В§3.1); this only carries it over, as with PluginPayload/ above.
# The freshest of the bin/ trees is the one with the newest DevToolsPayload.stamp - the publish above
# has just written it. The files inside cannot tell: Copy keeps their source timestamps.
echo "==> Locating DevToolsPayload/ (CgrPy) from the TweakerUI build"
DEVTOOLS_STAMP="$(find "$REPO_ROOT/TweakerUI/bin" -type f -name "DevToolsPayload.stamp" -printf '%T@ %p\n' 2>/dev/null | sort -rn | head -1 | cut -d' ' -f2-)"
if [ -z "$DEVTOOLS_STAMP" ]; then
    echo "ERROR: DevToolsPayload.stamp not found under TweakerUI/bin - did TweakerUI.csproj's CopyDevTools target run?" >&2
    exit 1
fi
DEVTOOLS_PAYLOAD="$(dirname "$DEVTOOLS_STAMP")/DevToolsPayload"
mkdir -p "$TWEAKER_OUT/DevTools"
cp -rf "$DEVTOOLS_PAYLOAD/." "$TWEAKER_OUT/DevTools/"
echo "    $DEVTOOLS_PAYLOAD -> $TWEAKER_OUT/DevTools"

echo "==> Writing update bundle manifest"
MANIFEST_WRITER="$(cygpath -m "$REPO_ROOT/Tools/ReleaseChannel/Write-UpdateBundleManifest.ps1")"
manifest_args=(-RepositoryRoot "$(cygpath -m "$REPO_ROOT")" -DistributionRoot "$(cygpath -m "$DIST_DIR")" -Channel "$UPDATE_CHANNEL")
if [ -n "$UPDATE_BUILD" ]; then
    manifest_args+=(-Build "$UPDATE_BUILD")
fi
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$MANIFEST_WRITER" "${manifest_args[@]}"

# --- Summary ---------------------------------------------------------------------------------
FILE_COUNT="$(find "$DIST_DIR" -type f | wc -l)"
TOTAL_SIZE_MB="$(find "$DIST_DIR" -type f -printf '%s\n' | awk '{sum+=$1} END {printf "%.1f", sum/1048576}')"
echo ""
echo "==> Bundle ready at $DIST_DIR"
echo "    $FILE_COUNT files, ${TOTAL_SIZE_MB} MB"
