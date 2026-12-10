#!/usr/bin/env bash
# Creates HorizonEditor.app bundle + HorizonEditor-<version>-macOS.dmg
#
# Usage (manual):  scripts/package_macos.sh [version]
# Usage (CMake):   cmake --build <build_dir> --target dmg
#
# Sources from:    out/deploy/Editor/   (populated by the normal build POST_BUILD)
# Output:          out/HorizonEditor-<version>-macOS.dmg
#
# Requirements: Xcode Command Line Tools (codesign, hdiutil, install_name_tool)
set -eo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
SOURCE_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
# Version and sky-themed codename — single source of truth is CMakeLists.txt, so a
# release bump is one edit there and never drifts from what the binary reports.
# Shown in the macOS About panel as "Version <VERSION> (<CODENAME>)", e.g.
# 0.3.0 (Aurora).
CMAKE_VERSION="$(grep -oE 'project\(HorizonEngine VERSION [0-9]+\.[0-9]+\.[0-9]+' "$SOURCE_DIR/CMakeLists.txt" 2>/dev/null | head -1 | grep -oE '[0-9]+\.[0-9]+\.[0-9]+')"
VERSION="${1:-${CMAKE_VERSION:-0.0.0}}"

CODENAME="${DMG_CODENAME:-$(grep -oE 'HE_VERSION_CODENAME "[^"]+"' "$SOURCE_DIR/CMakeLists.txt" 2>/dev/null | head -1 | sed -E 's/.*"([^"]+)".*/\1/')}"
[ -n "$CODENAME" ] || CODENAME="$VERSION"

APP_NAME="HorizonEditor"
DMG_NAME="${APP_NAME}-${VERSION}.dmg"

DEPLOY_DIR="$SOURCE_DIR/out/deploy/Editor"
STAGING="$SOURCE_DIR/out/dmg_staging"
APP_PATH="$STAGING/${APP_NAME}.app"
MACOS_PATH="$APP_PATH/Contents/MacOS"
FW_PATH="$APP_PATH/Contents/Frameworks"
RES_PATH="$APP_PATH/Contents/Resources"
BINARY="$MACOS_PATH/$APP_NAME"
DMG_OUT="$SOURCE_DIR/out/$DMG_NAME"

echo "======================================================================"
echo "  HorizonEngine macOS packager   v${VERSION}"
echo "======================================================================"
echo "  Source : $DEPLOY_DIR"
echo "  Output : $DMG_OUT"
echo ""

# ─── 1. Sanity check ──────────────────────────────────────────────────────────
if [ ! -f "$DEPLOY_DIR/$APP_NAME" ]; then
    echo "ERROR: $DEPLOY_DIR/$APP_NAME not found."
    echo "Run a full build first:  cmake --build <build_dir> --target HorizonEditor"
    exit 1
fi

# The deploy directory is shared by every build directory, so it holds whatever
# configuration was built LAST — which is how a Debug editor ends up inside a DMG
# that looks like a release. That is not a cosmetic difference: a Debug build needs
# ~83 s to initialise the Metal renderer where Release needs ~1.2 s (measured on an
# M5), so the installer feels broken. The build stamps its configuration into
# .build-type; refuse to package anything but an optimised one.
BUILD_TYPE="$(cat "$DEPLOY_DIR/.build-type" 2>/dev/null | tr -d '[:space:]')"
case "$BUILD_TYPE" in
    Release|RelWithDebInfo|MinSizeRel) ;;
    "")
        echo "    WARNING: $DEPLOY_DIR/.build-type is missing — cannot tell which"
        echo "             configuration this deploy came from. Rebuild the editor to"
        echo "             stamp it. Packaging anyway."
        ;;
    *)
        if [ "${HE_ALLOW_DEBUG_DMG:-0}" = "1" ]; then
            echo "    WARNING: packaging a $BUILD_TYPE build (HE_ALLOW_DEBUG_DMG=1)."
            echo "             Expect a startup of a minute or more, not a second."
        else
            echo "ERROR: $DEPLOY_DIR holds a $BUILD_TYPE build — refusing to package it."
            echo "       A Debug editor takes ~83 s to start where Release takes ~1.2 s."
            echo ""
            echo "       Build an optimised editor first, e.g.:"
            echo "         cmake -B cmake-build-release -DCMAKE_BUILD_TYPE=Release"
            echo "         cmake --build cmake-build-release --target HorizonEditor"
            echo "         cmake --build cmake-build-release --target dmg"
            echo ""
            echo "       To package a $BUILD_TYPE build on purpose: HE_ALLOW_DEBUG_DMG=1 $0"
            exit 1
        fi
        ;;
esac

# ─── 1b. DMG tooling (icon + styled installer window) ─────────────────────────
# A small Python venv (cached in out/.dmgvenv) provides Pillow (asset rendering)
# and dmgbuild (headless styled-DMG layout — no Finder/AppleScript, so it never
# triggers a TCC "control Finder" prompt). If this can't be set up (e.g. offline),
# FANCY=0 and we fall back to a plain DMG with no icon/background.
ASSETS_DIR="$SCRIPT_DIR/dmg_assets"
ICON_SRC="$SOURCE_DIR/EditorDeps/Images/HC_Logo.png"
# Procedural backdrop theme — derived from the codename ("Solar Eclipse" →
# solar-eclipse), so a new release picks up its own look automatically. A codename
# without a matching THEMES entry in gen_assets.py falls back to twilight rather
# than failing the packaging run; add the theme there to give it its own backdrop.
THEME_FROM_CODENAME="$(printf '%s' "$CODENAME" | tr '[:upper:] ' '[:lower:]-')"
if ! grep -qE "^\s*\"${THEME_FROM_CODENAME}\":" "$ASSETS_DIR/gen_assets.py" 2>/dev/null; then
    echo "    NOTE: no DMG theme '${THEME_FROM_CODENAME}' in gen_assets.py — using twilight."
    THEME_FROM_CODENAME="twilight"
fi
DMG_THEME="${DMG_THEME:-$THEME_FROM_CODENAME}"   # twilight | midnight | sunrise | aurora
DMG_PHOTO="${DMG_PHOTO:-}"                   # optional: a screenshot backdrop (overrides DMG_THEME)
DMG_VENV="$SOURCE_DIR/out/.dmgvenv"
FANCY=1

if "$DMG_VENV/bin/python" -c "import dmgbuild, PIL" >/dev/null 2>&1; then
    DMG_PY="$DMG_VENV/bin/python"
elif python3 -m venv "$DMG_VENV" >/dev/null 2>&1 \
     && "$DMG_VENV/bin/pip" install --quiet --disable-pip-version-check dmgbuild Pillow >/dev/null 2>&1 \
     && "$DMG_VENV/bin/python" -c "import dmgbuild, PIL" >/dev/null 2>&1; then
    echo "--> Set up DMG tooling (dmgbuild + Pillow) in out/.dmgvenv"
    DMG_PY="$DMG_VENV/bin/python"
else
    echo "    WARNING: could not set up dmgbuild/Pillow — building a plain DMG."
    FANCY=0
fi
[ -f "$ICON_SRC" ] || { echo "    WARNING: $ICON_SRC missing — plain DMG."; FANCY=0; }

# ─── 2. Bundle skeleton ───────────────────────────────────────────────────────
echo "--> Creating bundle skeleton..."
rm -rf "$STAGING"
mkdir -p "$MACOS_PATH" "$FW_PATH" "$RES_PATH"

# ─── 3. Binary ────────────────────────────────────────────────────────────────
cp "$DEPLOY_DIR/$APP_NAME" "$BINARY"

# HorizonUpdater (src/HE_SelfUpdate): the self-update takeover helper. It is NOT
# one of the engine dylibs copied below (it is a separate executable, deployed by
# its own he_deploy_dll POST_BUILD step beside HorizonEditor in $DEPLOY_DIR, same
# as this binary), so without this line it is silently absent from the DMG and
# Takeover.cpp finds nothing next to the bundled editor to copy out and run.
if [ -f "$DEPLOY_DIR/HorizonUpdater" ]; then
    cp "$DEPLOY_DIR/HorizonUpdater" "$MACOS_PATH/HorizonUpdater"
    echo "    HorizonUpdater → Contents/MacOS"
else
    echo "    WARNING: $DEPLOY_DIR/HorizonUpdater not found — self-update will not work from this .app."
fi

# ─── 4. Engine dylibs: copy everything from the flat deploy ───────────────────
echo "--> Copying engine dylibs..."
for lib in "$DEPLOY_DIR/"*.dylib; do
    [ -f "$lib" ] || continue
    cp "$lib" "$FW_PATH/"
    echo "    $(basename "$lib")"
done

# ─── 5. BFS: find additional non-system deps (e.g. Homebrew liblz4) ──────────
# Engine dylibs already use @rpath/... internally, but may reference absolute
# Homebrew/local paths for third-party libs (e.g. liblz4).
echo "--> Scanning for additional dependencies..."
SEEN="|"
for lib in "$FW_PATH/"*.dylib; do
    [ -f "$lib" ] || continue
    SEEN="${SEEN}$(basename "$lib")|"
done

BFS_IDX=0
BFS_ITEMS=()
for lib in "$FW_PATH/"*.dylib; do
    [ -f "$lib" ] || continue
    BFS_ITEMS+=("$lib")
done

while [ "$BFS_IDX" -lt "${#BFS_ITEMS[@]}" ]; do
    CUR="${BFS_ITEMS[$BFS_IDX]}"
    BFS_IDX=$((BFS_IDX + 1))

    while IFS= read -r dep; do
        dep_name="$(basename "$dep")"
        case "$dep" in
            @*|/usr/lib/*|/System/*|"") continue ;;
        esac
        case "$SEEN" in *"|${dep_name}|"*) continue ;; esac
        SEEN="${SEEN}${dep_name}|"
        if [ -f "$dep" ]; then
            echo "    + ${dep_name}  (from ${dep})"
            cp -L "$dep" "$FW_PATH/"   # -L dereferences symlinks
            BFS_ITEMS+=("$FW_PATH/$dep_name")
        else
            echo "    ! WARNING: dependency not on disk: $dep"
        fi
    done < <(otool -L "$CUR" 2>/dev/null | tail -n +2 | awk '{print $1}')
done

# ─── 6. Resources (Fonts + Images + Docs + EngineContent + Game runtime + cmake) ─
# SDL_GetBasePath() returns Contents/Resources/ for a bundled .app, so everything the
# editor loads at runtime — AND the game runtime it copies when EXPORTING a game —
# must live here. The flat deploy in $DEPLOY_DIR holds the built game runtime + the
# bundled cmake; the static editor content comes from EditorDeps/.
echo "--> Copying resources to Contents/Resources/ ..."
EDITOR_DEPS="$SOURCE_DIR/EditorDeps"
[ -d "$EDITOR_DEPS/Fonts"         ] && cp -R "$EDITOR_DEPS/Fonts"         "$RES_PATH/"
[ -d "$EDITOR_DEPS/Images"        ] && cp -R "$EDITOR_DEPS/Images"        "$RES_PATH/"
# Docs: the manual the in-editor reader shows offline (Docs/he-docs.json plus its
# figures in Docs/img). Docs::bundlePath() looks for <base>/Docs/he-docs.json, and
# <base> is Contents/Resources for a bundled .app. Left out until now, so Help ▸
# Documentation in a packaged macOS editor opened an empty reader — the flat
# deploys on Windows and Linux never showed it, because the build copies the whole
# of EditorDeps/ next to the exe and only this packager picks resources by hand.
[ -d "$EDITOR_DEPS/Docs"          ] && cp -R "$EDITOR_DEPS/Docs"          "$RES_PATH/"
# EngineContent: the engine's read-only default assets (primitives, default material,
# fonts, …) the editor loads relative to its base path. Missing it → broken editor.
[ -d "$EDITOR_DEPS/EngineContent" ] && cp -R "$EDITOR_DEPS/EngineContent" "$RES_PATH/"
# he_mcp.py: the stdio shim a Claude session starts to reach the editor's remote
# control listener. "Add to Claude" in Preferences ▸ Remote Control writes
# <Resources>/he_mcp.py as an absolute path into Claude's config, so without this
# line the button in a downloaded editor registers a file that is not there — and
# the failure only shows up later, inside Claude.
[ -f "$DEPLOY_DIR/he_mcp.py"      ] && cp    "$DEPLOY_DIR/he_mcp.py"      "$RES_PATH/"

# The runtimes: exe + engine dylibs + SDL3 + Python + native deps, already
# @rpath-relocated + self-contained by the build (scripts/bundle_native_deps.sh).
# findRuntimeBundle() walks up from SDL_GetBasePath() looking for <dir>/<Name>, so
# they go to Resources/<Name>. Without Game a downloaded editor cannot export a
# runnable game — the exporter finds no runtime bundle and produces a data-only
# export; without AppAdvanced/AppBasic it exports an APP against the full Game
# runtime, which works but ships the whole engine for a window with buttons.
#
# The three come from two places, and that is not an oversight. The editor's
# POST_BUILD copies Game a second time into its own deploy ($DEPLOY_DIR, i.e.
# out/deploy/Editor), because the editor running out of the build tree needs it
# beside itself. The app flavours have no such second copy: scripts/build_runtimes.py
# deploys them flat into out/deploy, one level up. Both are where findRuntimeBundle()
# looks, from the respective binary.
#
# A missing app flavour is a warning, not an abort. Whoever runs `cmake --build
# <dir> --target dmg` on a dev box has not built them — that takes ten minutes and
# two extra build trees — and is entitled to a .app anyway. CI builds them first
# (.github/workflows/ci.yml), so a published DMG has all three.
#
# All of this has to happen BEFORE the ad-hoc signature further down, or the
# signature does not cover what was copied in afterwards.
for _rt in Game AppAdvanced AppBasic; do
    if [ "$_rt" = "Game" ]; then _src="$DEPLOY_DIR/Game"; else _src="$SOURCE_DIR/out/deploy/$_rt"; fi
    if [ -d "$_src" ]; then
        echo "    $_rt/ runtime → Resources/$_rt"
        rm -rf "$RES_PATH/$_rt"
        cp -R "$_src" "$RES_PATH/$_rt"
        # Drop dev-time run artifacts that the deploy may have accumulated.
        rm -f "$RES_PATH/$_rt/HorizonEngine.log" "$RES_PATH/$_rt/imgui.ini"
    elif [ "$_rt" = "Game" ]; then
        echo "    WARNING: $_src not found — the .app will NOT be able to export games."
        echo "             Build HorizonEditor first (it deploys the game runtime alongside)."
    else
        echo "    note: $_src not found — app exports will fall back to the Game runtime."
        echo "          scripts/build_runtimes.py builds it; CI does that before packaging."
    fi
done

# Bundled cmake (present only when built with -DHE_BUNDLE_CMAKE=ON) so C++ codegen
# export works from a downloaded editor without the user installing cmake. resolveCmake()
# looks for <base>/cmake/bin/cmake, and <base> = SDL_GetBasePath() = Resources.
[ -d "$DEPLOY_DIR/cmake" ] && { echo "    bundled cmake → Resources/cmake"; cp -R "$DEPLOY_DIR/cmake" "$RES_PATH/cmake"; }

# The HorizonCode codegen SDK (engine headers + glm + the HorizonCore library to link
# against), staged by the editor's POST_BUILD. resolveSdk() looks for <base>/SDK, so
# without it every "Compile HorizonCode" export from the .app ships interpreted
# ("no codegen SDK found"), and Build and Reload of a C++ project finds no engine headers.
if [ -d "$DEPLOY_DIR/SDK" ]; then
    echo "    codegen SDK → Resources/SDK"
    rm -rf "$RES_PATH/SDK"
    cp -R "$DEPLOY_DIR/SDK" "$RES_PATH/SDK"
else
    echo "    WARNING: $DEPLOY_DIR/SDK not found — the .app will export HorizonCode interpreted only."
fi

# The engine SDK (cmake/HorizonSDK.cmake): what every export compiles its game against
# (topic 222 step 3: no prebuilt game ships). The HorizonSDK target installs it beside
# the editor's deploy, a sibling like the app flavours, and the editor build runs that
# target. findGameSdk() looks for <base>/EngineSDK, so a .app without it cannot export
# at all, and packaging stops. It carries the lib set of the tree that built the editor
# (dev); a release set beside it comes from a release-profile tree (topic 222 step 4).
_engine_sdk="$SOURCE_DIR/out/deploy/Editor/EngineSDK"
[ -d "$_engine_sdk" ] || _engine_sdk="$SOURCE_DIR/out/deploy/EngineSDK"   # older build tree: SDK beside Editor/
if [ -d "$_engine_sdk" ]; then
    echo "    engine SDK (lib sets: $(ls "$_engine_sdk/lib" | grep -v '^cmake$' | paste -sd' ' -)) → Resources/EngineSDK"
    rm -rf "$RES_PATH/EngineSDK"
    cp -R "$_engine_sdk" "$RES_PATH/EngineSDK"
else
    echo "    ERROR: $_engine_sdk not found — the .app could not export any game."
    echo "           Build HorizonEditor first (it installs the engine SDK alongside)."
    exit 1
fi

# ─── 6b. App icon (.icns from the HC logo) ────────────────────────────────────
# Must land in Resources/ and be referenced in Info.plist BEFORE codesign so the
# signature covers it and the Finder/Dock icon sticks.
ICON_PLIST=""
DOC_ICON_PLIST=""
UTI_ICON_PLIST=""
if [ "$FANCY" -eq 1 ]; then
    echo "--> Generating app icon from HC logo..."
    if "$DMG_PY" "$ASSETS_DIR/gen_assets.py" icon --logo "$ICON_SRC" --out "$RES_PATH/AppIcon.icns"; then
        ICON_PLIST=$'\n    <key>CFBundleIconFile</key>\n    <string>AppIcon</string>'
    else
        echo "    WARNING: icon generation failed — bundle will have no custom icon."
    fi
    # Finder icon of .heproj files (section 7 registers the type). Without it Finder
    # shows a blank page; the type is registered either way.
    if "$DMG_PY" "$ASSETS_DIR/gen_assets.py" docicon --logo "$ICON_SRC" --out "$RES_PATH/ProjectIcon.icns"; then
        DOC_ICON_PLIST=$'\n            <key>CFBundleTypeIconFile</key>\n            <string>ProjectIcon</string>'
        UTI_ICON_PLIST=$'\n            <key>UTTypeIconFile</key>\n            <string>ProjectIcon</string>'
    else
        echo "    WARNING: document icon generation failed — .heproj files get a blank icon."
    fi
fi

# ─── 7. Info.plist ────────────────────────────────────────────────────────────
echo "--> Writing Info.plist..."
cat > "$APP_PATH/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleExecutable</key>
    <string>HorizonEditor</string>
    <key>CFBundleIdentifier</key>
    <string>dev.horizoncreations.horizon-editor</string>
    <key>CFBundleName</key>
    <string>HorizonEditor</string>
    <key>CFBundleDisplayName</key>
    <string>Horizon Editor</string>
    <key>CFBundleVersion</key>
    <string>${CODENAME}</string>
    <key>CFBundleShortVersionString</key>
    <string>${VERSION}</string>
    <key>CFBundlePackageType</key>
    <string>APPL</string>
    <key>NSHighResolutionCapable</key>
    <true/>
    <key>NSPrincipalClass</key>
    <string>NSApplication</string>
    <!-- Required from macOS Sequoia on: without this key (and the user's
         approval) every send to a LAN or multicast address fails with
         EHOSTUNREACH, while internet traffic keeps working. That silently
         breaks UPnP router discovery for collaboration sessions and any
         LAN peer discovery — a failure mode that looks like a routing bug
         rather than a missing permission. -->
    <key>NSLocalNetworkUsageDescription</key>
    <string>HorizonEngine uses the local network to discover your router for collaboration sessions and to find peers on your LAN.</string>${ICON_PLIST}
    <!-- .heproj project files: double-click in Finder opens them in the editor.
         The editor declares (exports) the type itself, so it exists on a Mac
         where nothing else knows the extension, and claims it as Owner so it
         stays the default although text editors also open public.json.
         Finder hands the file over as application:openFile:, which SDL turns
         into SDL_EVENT_DROP_FILE — EditorApplication routes that into the same
         guarded open as the project hub (ProjectLaunchOpen). Keep the UTI and
         the MIME type in step with the Linux MIME XML and the Windows ProgID. -->
    <key>CFBundleDocumentTypes</key>
    <array>
        <dict>
            <key>CFBundleTypeName</key>
            <string>Horizon Engine Project</string>
            <key>CFBundleTypeRole</key>
            <string>Editor</string>
            <key>LSHandlerRank</key>
            <string>Owner</string>
            <key>LSItemContentTypes</key>
            <array>
                <string>dev.horizoncreations.heproj</string>
            </array>${DOC_ICON_PLIST}
        </dict>
    </array>
    <key>UTExportedTypeDeclarations</key>
    <array>
        <dict>
            <key>UTTypeIdentifier</key>
            <string>dev.horizoncreations.heproj</string>
            <key>UTTypeDescription</key>
            <string>Horizon Engine Project</string>
            <key>UTTypeConformsTo</key>
            <array>
                <string>public.json</string>
            </array>
            <key>UTTypeTagSpecification</key>
            <dict>
                <key>public.filename-extension</key>
                <array>
                    <string>heproj</string>
                </array>
                <key>public.mime-type</key>
                <array>
                    <string>application/x-heproj</string>
                </array>
            </dict>${UTI_ICON_PLIST}
        </dict>
    </array>
</dict>
</plist>
PLIST
# Fail here on a malformed heredoc rather than ship a bundle whose plist Launch
# Services cannot read — it reports nothing, the app just does not open projects.
plutil -lint "$APP_PATH/Contents/Info.plist"

# ─── 8. Fix rpaths on the binary ──────────────────────────────────────────────
# The binary has absolute build-tree rpaths (e.g. /Users/.../cmake-build-release/src/HE_Core).
# Remove them all and replace with the bundle-relative path.
echo "--> Fixing rpaths..."
while IFS= read -r rpath; do
    install_name_tool -delete_rpath "$rpath" "$BINARY" 2>/dev/null || true
done < <(otool -l "$BINARY" | awk '/LC_RPATH/{f=1} f && /path /{print $2; f=0}')
install_name_tool -add_rpath "@executable_path/../Frameworks" "$BINARY"

# ─── 9. Fix dylib install names and cross-references ─────────────────────────
# Engine dylibs already use @rpath/... for their own install names and for
# references to other engine dylibs. Only third-party bundled libs (e.g. liblz4)
# need their install name changed from absolute to @rpath-relative.
for fw_lib in "$FW_PATH/"*.dylib; do
    [ -f "$fw_lib" ] || continue
    lib_name="$(basename "$fw_lib")"

    # Fix own install name if absolute (e.g. /opt/homebrew/... for liblz4)
    current_id="$(otool -D "$fw_lib" 2>/dev/null | tail -1)"
    case "$current_id" in
        @*) ;;  # already relative, leave it
        *)  install_name_tool -id "@rpath/$lib_name" "$fw_lib" ;;
    esac

    # Fix absolute references to other bundled libs (e.g. libHorizonCore → liblz4)
    while IFS= read -r dep; do
        dep_name="$(basename "$dep")"
        case "$dep" in
            @*|/usr/lib/*|/System/*|"") continue ;;
        esac
        if [ -f "$FW_PATH/$dep_name" ]; then
            install_name_tool -change "$dep" "@rpath/$dep_name" "$fw_lib" 2>/dev/null || true
        fi
    done < <(otool -L "$fw_lib" 2>/dev/null | tail -n +2 | awk '{print $1}')
done

# The executable itself can link a bundled lib by its absolute path too: with
# MoltenVK installed via Homebrew it loads /opt/homebrew/.../libMoltenVK.dylib,
# and a Mac without that file refuses to start the editor at all.
while IFS= read -r dep; do
    case "$dep" in
        @*|/usr/lib/*|/System/*|"") continue ;;
    esac
    dep_name="$(basename "$dep")"
    if [ -f "$FW_PATH/$dep_name" ]; then
        install_name_tool -change "$dep" "@rpath/$dep_name" "$BINARY" 2>/dev/null || true
    fi
done < <(otool -L "$BINARY" 2>/dev/null | tail -n +2 | awk '{print $1}')

# ─── 10. Verify: no stray absolute paths remain ───────────────────────────────
echo "--> Verifying linkage..."
VERIFY_FAIL=0
for f in "$BINARY" "$FW_PATH/"*.dylib; do
    [ -f "$f" ] || continue
    while IFS= read -r dep; do
        case "$dep" in
            @*|/usr/lib/*|/System/*|"") continue ;;
        esac
        echo "    BAD in $(basename "$f"): $dep"
        VERIFY_FAIL=1
    # A universal dylib (libphonon) prints one "<file> (architecture …):" header
    # per arch; those lines end in ':' and are not dependencies.
    done < <(otool -L "$f" 2>/dev/null | tail -n +2 | awk '!/:$/ {print $1}')
done
if [ "$VERIFY_FAIL" -eq 1 ]; then
    echo "    WARNING: absolute paths remain — app may not run on other machines."
else
    echo "    OK — all references are system libs or @rpath-relative."
fi

# ─── 10b. Verify: the resources the editor loads at run time are in there ─────
# Section 6 picks resources BY NAME, so anything added to EditorDeps/ later is
# simply not in the bundle — and nothing says so. That is how the manual shipped
# missing: the editor starts, the reader opens, and it is empty. Every path here
# is one the editor asks for relative to SDL_GetBasePath(); a new one belongs in
# this list the same day it is added to section 6.
echo "--> Verifying resources..."
RES_FAIL=0
for want in \
    "Fonts" \
    "Images/HC_Logo.png" \
    "Docs/he-docs.json" \
    "Docs/img" \
    "EngineContent" \
    "he_mcp.py"
do
    if [ -e "$RES_PATH/$want" ]; then
        echo "    ok   Resources/$want"
    else
        echo "    MISSING Resources/$want"
        RES_FAIL=1
    fi
done
if [ "$RES_FAIL" -eq 1 ]; then
    echo "    WARNING: the app is missing content the editor loads at run time."
    echo "             Check EditorDeps/ in the source tree and section 6 above."
fi

# The .heproj registration of section 7: claimed type == exported type == extension.
PB=/usr/libexec/PlistBuddy
PLIST_FILE="$APP_PATH/Contents/Info.plist"
DOC_UTI="$("$PB" -c 'Print :CFBundleDocumentTypes:0:LSItemContentTypes:0' "$PLIST_FILE" 2>/dev/null || true)"
EXP_UTI="$("$PB" -c 'Print :UTExportedTypeDeclarations:0:UTTypeIdentifier' "$PLIST_FILE" 2>/dev/null || true)"
EXP_EXT="$("$PB" -c 'Print :UTExportedTypeDeclarations:0:UTTypeTagSpecification:public.filename-extension:0' "$PLIST_FILE" 2>/dev/null || true)"
if [ -n "$DOC_UTI" ] && [ "$DOC_UTI" = "$EXP_UTI" ] && [ "$EXP_EXT" = "heproj" ]; then
    echo "    ok   Info.plist opens .$EXP_EXT as $DOC_UTI"
    DOC_ICON="$("$PB" -c 'Print :CFBundleDocumentTypes:0:CFBundleTypeIconFile' "$PLIST_FILE" 2>/dev/null || true)"
    if [ -n "$DOC_ICON" ] && [ ! -f "$RES_PATH/$DOC_ICON.icns" ]; then
        echo "    MISSING Resources/$DOC_ICON.icns (named as the .heproj document icon)"
    fi
else
    echo "    WARNING: Info.plist does not register .heproj (claimed '$DOC_UTI', exported '$EXP_UTI' for '.$EXP_EXT')."
    echo "             Double-clicking a project in Finder will not open the editor."
fi

# ─── 11. Code sign (ad-hoc) ───────────────────────────────────────────────────
# Ad-hoc signing lets the app run locally. For notarized public distribution,
# Signing identity: a STABLE one whenever the keychain offers it, ad-hoc only
# as the last resort. This is not about Gatekeeper — it is about the Local
# Network permission (macOS 15+): the system keys its allow/deny decision to
# the app's code identity, and an ad-hoc signature is a NEW identity on every
# build. The recorded answer then matches no current app: macOS neither asks
# again nor lists the app under Privacy & Security > Local Network, and every
# LAN packet fails silently. A certificate-backed signature keeps the identity
# constant, so the user answers the prompt once and the answer sticks.
#
# Override with HE_SIGN_IDENTITY (e.g. "Developer ID Application: Name (TEAM)");
# for notarised distribution: xcrun notarytool submit out/HorizonEditor-*.dmg --wait
pick_sign_identity() {
    if [ -n "${HE_SIGN_IDENTITY:-}" ]; then echo "$HE_SIGN_IDENTITY"; return; fi
    local ids
    ids=$(security find-identity -v -p codesigning 2>/dev/null) || true
    # Preference order: distribution-grade first, then a development cert —
    # either is stable, which is the property that matters here.
    local wanted
    for wanted in "Developer ID Application" "Apple Development" "Apple Distribution"; do
        local match
        match=$(printf '%s\n' "$ids" | grep -m1 "\"$wanted" | sed -E 's/.*"(.*)"/\1/') || true
        if [ -n "$match" ]; then echo "$match"; return; fi
    done
    echo "-"
}

SIGN_ID=$(pick_sign_identity)
if [ "$SIGN_ID" = "-" ]; then
    echo "--> Code-signing (ad-hoc — no signing certificate in the keychain)..."
    echo "    NOTE: the Local Network permission will NOT survive rebuilds this way."
else
    echo "--> Code-signing with \"$SIGN_ID\"..."
fi
if command -v codesign &>/dev/null; then
    for fw_lib in "$FW_PATH/"*.dylib; do
        [ -f "$fw_lib" ] || continue
        codesign --force --sign "$SIGN_ID" "$fw_lib" 2>/dev/null || true
    done
    if codesign --force --deep --sign "$SIGN_ID" "$APP_PATH" 2>/dev/null; then
        echo "    Signed."
    elif [ "$SIGN_ID" != "-" ] && codesign --force --deep --sign - "$APP_PATH" 2>/dev/null; then
        # The certificate path can fail without the keychain unlocked; ad-hoc
        # keeps the build usable rather than shipping an unsigned bundle.
        echo "    Certificate signing failed — fell back to ad-hoc."
    else
        echo "    codesign failed (non-fatal for local use)."
    fi
else
    echo "    codesign not found, skipping."
fi

# ─── 12. Create DMG ───────────────────────────────────────────────────────────
# The volume name carries the codename, because Finder resolves the backdrop that
# the DMG's .DS_Store points at *by path*. Two images with the same volume name are
# a trap: the second one mounts at "/Volumes/<name> 1", the .DS_Store reference
# still reads "/Volumes/<name>", and the installer window shows the OLD release's
# backdrop. Version + codename keeps that name unique per release; the loop below
# clears leftovers from earlier runs of this very build, which collide by definition.
VOL_NAME="${APP_NAME} ${VERSION}"
[ "$CODENAME" = "$VERSION" ] || VOL_NAME="${VOL_NAME} ${CODENAME}"

shopt -s nullglob
for mp in "/Volumes/${VOL_NAME}" "/Volumes/${VOL_NAME} "*; do
    [ -d "$mp" ] || continue
    if hdiutil detach "$mp" >/dev/null 2>&1; then
        echo "--> Ejected stale volume from an earlier run: $mp"
    else
        echo "    WARNING: '$mp' is still mounted and busy — eject it by hand, or"
        echo "             the new DMG will mount alongside it and show its backdrop."
    fi
done
shopt -u nullglob

mkdir -p "$SOURCE_DIR/out"
rm -f "$DMG_OUT"

if [ "$FANCY" -eq 1 ]; then
    PHOTO_ARG=()
    if [ -n "$DMG_PHOTO" ] && [ -f "$DMG_PHOTO" ]; then
        PHOTO_ARG=(--photo "$DMG_PHOTO")
        echo "--> Rendering DMG background (screenshot: $(basename "$DMG_PHOTO"))..."
    else
        echo "--> Rendering DMG background ('${DMG_THEME}' theme)..."
    fi
    WORK="$SOURCE_DIR/out/dmg_work"
    rm -rf "$WORK"; mkdir -p "$WORK"
    if "$DMG_PY" "$ASSETS_DIR/gen_assets.py" background \
            --logo "$ICON_SRC" --theme "$DMG_THEME" "${PHOTO_ARG[@]}" --out "$WORK/background.png" \
       && tiffutil -cathidpicheck "$WORK/background.png" "$WORK/background@2x.png" \
            -out "$WORK/background.tiff" >/dev/null 2>&1; then

        echo "--> Building styled DMG (dmgbuild)..."
        if "$DMG_VENV/bin/dmgbuild" \
                -s "$ASSETS_DIR/dmg_settings.py" \
                -D app="$APP_PATH" \
                -D background="$WORK/background.tiff" \
                -D volicon="$RES_PATH/AppIcon.icns" \
                "$VOL_NAME" "$DMG_OUT"; then
            echo "    Styled DMG created."
        else
            echo "    WARNING: dmgbuild failed — falling back to a plain DMG."
            FANCY=0
        fi
    else
        echo "    WARNING: background render failed — falling back to a plain DMG."
        FANCY=0
    fi
fi

if [ "$FANCY" -eq 0 ]; then
    echo "--> Creating plain DMG..."
    ln -sf /Applications "$STAGING/Applications"
    hdiutil create \
        -volname "$VOL_NAME" \
        -srcfolder "$STAGING" \
        -ov \
        -format UDZO \
        "$DMG_OUT"
fi

# ─── 12b. Custom Finder icon on the .dmg FILE ─────────────────────────────────
# dmgbuild sets the *mounted volume* icon, but not the icon Finder shows for the
# .dmg file itself. Embed the HC icon into the file's resource fork + set the
# "has custom icon" attribute so the download shows the logo.
ICNS_FILE="$RES_PATH/AppIcon.icns"
if [ -f "$ICNS_FILE" ] && [ -f "$DMG_OUT" ] \
   && xcrun -f Rez >/dev/null 2>&1 && xcrun -f DeRez >/dev/null 2>&1; then
    echo "--> Setting Finder icon on the DMG file..."
    TMPIC="$(mktemp -d)"
    cp "$ICNS_FILE" "$TMPIC/icon.icns"
    if sips -i "$TMPIC/icon.icns" >/dev/null 2>&1 \
       && xcrun DeRez -only icns "$TMPIC/icon.icns" > "$TMPIC/icon.rsrc" 2>/dev/null \
       && xcrun Rez -append "$TMPIC/icon.rsrc" -o "$DMG_OUT" 2>/dev/null; then
        xcrun SetFile -a C "$DMG_OUT"
        echo "    DMG file icon set."
    else
        echo "    WARNING: could not set DMG file icon (non-fatal)."
    fi
    rm -rf "$TMPIC"
fi

echo ""
echo "======================================================================"
echo "  Done: $DMG_OUT"
echo "======================================================================"
echo ""
echo "  NOTE: This DMG is ad-hoc signed. Users downloading it may see a"
echo "  Gatekeeper warning. They can bypass it with:"
echo "    sudo xattr -rd com.apple.quarantine HorizonEditor.app"
echo ""
echo "  For notarized public distribution:"
echo "    1. Re-sign with: codesign --sign \"Developer ID Application: ...\" ..."
echo "    2. Notarize:     xcrun notarytool submit $DMG_OUT --wait"
