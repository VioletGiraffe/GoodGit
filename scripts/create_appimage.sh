#!/bin/sh

# Packages the already-built release binaries into two distributable AppImages; building them is the caller's job:
# - GoodGit-<arch>.AppImage: the app and the terminal UI, of which AppRun starts one
# - ggterm_<arch>.AppImage: the terminal UI alone, for a server
# Run from the repository root: ./scripts/create_appimage.sh <Qt install dir>
# Downloads the continuous builds of linuxdeploy and its Qt plugin into build/ unless already there.

set -eu

MYSELF="$(basename "$0")"

if [ $# -ne 1 ]; then
	echo "Usage: ./scripts/${MYSELF} <Qt install dir>" >&2
	exit 1
fi

QT_DIR="$1"

EXECUTABLE="bin/release/gg"
TERMINAL_EXECUTABLE="bin/release/ggterm"
TOOLS="build/appimage-tools"
APPDIR="build/AppDir"
TERMINAL_APPDIR="build/TerminalAppDir"

for BINARY in "${EXECUTABLE}" "${TERMINAL_EXECUTABLE}"; do
	if [ ! -x "${BINARY}" ]; then
		echo "${MYSELF}: ${BINARY} not found - build the release configuration first" >&2
		exit 1
	fi
done

# The tools are named by `uname -m`; the release names the arm64 AppImage arm64, not aarch64
MACHINE="$(uname -m)"
case "${MACHINE}" in
	x86_64) ARCH_NAME="x86_64" ;;
	aarch64) ARCH_NAME="arm64" ;;
	*) echo "${MYSELF}: unsupported architecture ${MACHINE}" >&2; exit 1 ;;
esac
APPIMAGE="GoodGit-${ARCH_NAME}.AppImage"
# An underscore, not a dash: the updater of GoodGit 1.5.0 takes the first asset whose name has the architecture between
# dashes or dots, and GitHub lists ggterm before GoodGit
TERMINAL_APPIMAGE="ggterm_${ARCH_NAME}.AppImage"

mkdir -p "${TOOLS}"
for TOOL in linuxdeploy linuxdeploy-plugin-qt; do
	TOOL_FILE="${TOOLS}/${TOOL}-${MACHINE}.AppImage"
	if [ ! -x "${TOOL_FILE}" ]; then
		echo "${MYSELF}: downloading ${TOOL}"
		curl -fsSL -o "${TOOL_FILE}" "https://github.com/linuxdeploy/${TOOL}/releases/download/continuous/${TOOL}-${MACHINE}.AppImage"
		chmod +x "${TOOL_FILE}"
	fi
done

# The tools run without FUSE, which containers and CI runners lack
export APPIMAGE_EXTRACT_AND_RUN=1
export QMAKE="${QT_DIR}/bin/qmake"
export LD_LIBRARY_PATH="${QT_DIR}/lib${LD_LIBRARY_PATH:+:${LD_LIBRARY_PATH}}"
# xcb is always deployed; Wayland also brings its shell integration and decoration plugins
export EXTRA_PLATFORM_PLUGINS="libqwayland.so"
# Only this module deploys the Wayland graphics integration plugins: without them Qt has no OpenGL on Wayland
export EXTRA_QT_MODULES='waylandcompositor'
# appimagetool expects the AppStream metadata to be named after the desktop file, the AppStream standard after the application's id.
# CI validates the metadata itself.
export LDAI_NO_APPSTREAM=1

LINUXDEPLOY="${TOOLS}/linuxdeploy-${MACHINE}.AppImage"

echo "${MYSELF}: deploying into ${APPDIR}"
rm -rf "${APPDIR}"
"${LINUXDEPLOY}" --appdir "${APPDIR}" --executable "${EXECUTABLE}" --executable "${TERMINAL_EXECUTABLE}" --custom-apprun scripts/AppRun \
	--desktop-file app/res/goodgit.desktop --icon-file app/res/goodgit.png --plugin qt

# The app never uses QNetworkInformation
rm -rf "${APPDIR}/usr/plugins/networkinformation"

mkdir -p "${APPDIR}/usr/share/metainfo"
cp app/res/*.metainfo.xml "${APPDIR}/usr/share/metainfo/"

echo "${MYSELF}: creating ${APPIMAGE}"
LDAI_OUTPUT="${APPIMAGE}" "${LINUXDEPLOY}" --appdir "${APPDIR}" --output appimage

rm -rf "${APPDIR}"

# Without the Qt plugin: ggterm uses QtCore alone, which loads no plugins
echo "${MYSELF}: creating ${TERMINAL_APPIMAGE}"
rm -rf "${TERMINAL_APPDIR}"
mkdir -p "${TERMINAL_APPDIR}/usr/share/metainfo"
cp tui/*.metainfo.xml "${TERMINAL_APPDIR}/usr/share/metainfo/"
LDAI_OUTPUT="${TERMINAL_APPIMAGE}" "${LINUXDEPLOY}" --appdir "${TERMINAL_APPDIR}" --executable "${TERMINAL_EXECUTABLE}" \
	--desktop-file tui/ggterm.desktop --icon-file app/res/goodgit.png --output appimage
rm -rf "${TERMINAL_APPDIR}"

echo "${MYSELF}: ready for distribution: ${APPIMAGE}, ${TERMINAL_APPIMAGE}"
