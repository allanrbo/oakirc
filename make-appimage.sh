#!/usr/bin/env bash
set -euo pipefail

script_dir="$(cd "$(dirname "$0")" && pwd)"

# Locate the inner project build and its generated package metadata.
build_dir="build-linux/project-build"
if [ ! -d "${build_dir}" ]; then
    echo "Build directory not found: ${build_dir}" >&2
    echo "Run the Linux build first:" >&2
    echo "  cmake -S . -B build-linux -DCMAKE_BUILD_TYPE=Release" >&2
    echo "  cmake --build build-linux --parallel 8" >&2
    exit 1
fi

build_dir="$(cd "${build_dir}" && pwd)"
cpack_config="${build_dir}/CPackConfig.cmake"
if [ ! -f "${cpack_config}" ]; then
    echo "Missing CPack config: ${cpack_config}" >&2
    exit 1
fi

cpack_name="$(awk -F '\"' 'index($0, "set(CPACK_PACKAGE_FILE_NAME ") == 1 {print $2; exit}' "${cpack_config}")"
if [ -z "${cpack_name}" ]; then
    echo "Failed to read CPACK_PACKAGE_FILE_NAME from ${cpack_config}" >&2
    exit 1
fi

appimage_name="${cpack_name}.AppImage"

# Select a supported AppImage tool architecture.
linuxdeploy_cmd="linuxdeploy"
tool_dir="${script_dir}/build-linux/tools"

arch="$(uname -m)"
case "${arch}" in
    x86_64|amd64)
        arch="x86_64"
        linuxdeploy_arch="x86_64"
        linuxdeploy_sha256="c20cd71e3a4e3b80c3483cef793cda3f4e990aca14014d23c544ca3ce1270b4d"
        runtime_sha256="2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d"
        ;;
    aarch64|arm64)
        arch="aarch64"
        linuxdeploy_arch="aarch64"
        linuxdeploy_sha256="620095110d693282b8ebeb244a95b5e911cf8f65f76c88b4b47d16ae6346fcff"
        runtime_sha256="00cbdfcf917cc6c0ff6d3347d59e0ca1f7f45a6df1a428a0d6d8a78664d87444"
        ;;
    i386|i686)
        arch="i686"
        linuxdeploy_arch="i386"
        linuxdeploy_sha256="a2a88d142aac42db779483ca07c10dbf318b27f514691107fc88a202faae17b5"
        runtime_sha256="e72ea0b140a0a16e680713238a6f30aad278b62c4ca17919c554864124515498"
        ;;
    *)
        echo "Unsupported architecture: ${arch}" >&2
        exit 1
        ;;
esac

tool_path="${tool_dir}/linuxdeploy-${linuxdeploy_arch}.AppImage"
runtime_file="${tool_dir}/runtime-${arch}"

# Require curl only when a missing packaging tool must be downloaded.
need_curl=0
if ! command -v linuxdeploy >/dev/null 2>&1 && [ ! -f "${tool_path}" ]; then
    need_curl=1
fi
if [ ! -f "${runtime_file}" ]; then
    need_curl=1
fi
if [ "${need_curl}" -eq 1 ] && ! command -v curl >/dev/null 2>&1; then
    echo "curl not found in PATH." >&2
    exit 1
fi

# Use linuxdeploy from PATH or unpack a pinned release into the build tree.
if ! command -v linuxdeploy >/dev/null 2>&1; then
    mkdir -p "${tool_dir}"
    if [ ! -f "${tool_path}" ]; then
        echo "Downloading linuxdeploy to ${tool_path}..."
        curl -fL -o "${tool_path}" \
            "https://github.com/linuxdeploy/linuxdeploy/releases/download/1-alpha-20251107-1/linuxdeploy-${linuxdeploy_arch}.AppImage"
        chmod +x "${tool_path}"
    else
        chmod +x "${tool_path}"
    fi
    if ! printf '%s  %s\n' "${linuxdeploy_sha256}" "${tool_path}" | sha256sum --check --status; then
        echo "linuxdeploy checksum mismatch: ${tool_path}" >&2
        exit 1
    fi
    extract_dir="${tool_dir}/squashfs-root"
    rm -rf "${extract_dir}"
    (cd "${tool_dir}" && "${tool_path}" --appimage-extract >/dev/null)
    linuxdeploy_cmd="${extract_dir}/AppRun"
fi

# Download the matching type-2 runtime once per build tree.
if [ ! -f "${runtime_file}" ]; then
    mkdir -p "${tool_dir}"
    echo "Downloading AppImage runtime to ${runtime_file}..."
    curl -fL -o "${runtime_file}" \
        "https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-${arch}"
fi
if ! printf '%s  %s\n' "${runtime_sha256}" "${runtime_file}" | sha256sum --check --status; then
    echo "AppImage runtime checksum mismatch: ${runtime_file}" >&2
    exit 1
fi

# Install the project into a fresh AppDir staging tree.
appdir="${build_dir}/appdir"
rm -rf "${appdir}"
DESTDIR="${appdir}" cmake --install "${build_dir}" --prefix /usr

desktop_path="${appdir}/usr/share/applications/oakirc.desktop"
icon_path="${appdir}/usr/share/icons/hicolor/256x256/apps/oakirc.png"
metainfo_path="${appdir}/usr/share/metainfo/oakirc.metainfo.xml"

# Verify the desktop integration files before invoking linuxdeploy.
if [ ! -f "${desktop_path}" ]; then
    echo "Missing desktop file: ${desktop_path}" >&2
    exit 1
fi

if [ ! -f "${icon_path}" ]; then
    echo "Missing icon file: ${icon_path}" >&2
    exit 1
fi

if [ ! -f "${metainfo_path}" ]; then
    echo "Missing AppStream metadata: ${metainfo_path}" >&2
    exit 1
fi

# Bundle the executable and desktop resources into an AppImage.
(
    cd "${script_dir}"
    LDAI_RUNTIME_FILE="${runtime_file}" \
        "${linuxdeploy_cmd}" \
        --appdir "${appdir}" \
        --executable "${appdir}/usr/bin/oakirc" \
        --desktop-file "${desktop_path}" \
        --icon-file "${icon_path}" \
        --output appimage
)

appimage_src="${script_dir}/OakIRC-${arch}.AppImage"
if [ ! -f "${appimage_src}" ]; then
    echo "Expected AppImage not found: ${appimage_src}" >&2
    exit 1
fi

# Rename the architecture-only output to the CPack package name.
mv -f "${appimage_src}" "${script_dir}/${appimage_name}"
echo "AppImage created: ${script_dir}/${appimage_name}"
