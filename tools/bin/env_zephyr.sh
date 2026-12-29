#!/bin/bash
# ============================================================================
# MeshX Zephyr Environment Setup Script (Linux Bash)
#
# Must be sourced, not executed directly.
#
# Usage:
#   source tools/bin/env_zephyr.sh [optional_sdk_source_path]
#
# Prerequisites:
#   - Python 3.10+ (with pip)
#   - git (for cloning ZEPHYR_BASE / west modules)
#   - tar, xz-utils, and curl or wget (for Zephyr SDK download/extract)
#
# Automatic User-Space Setup (no sudo required for SDK/Python tools):
#   - Python packages: west, kconfiglib, pyelftools, cmake, ninja (pip --user)
#   - ZEPHYR_BASE:     searches env/standard paths/third_party/zephyr;
#                      prompts to shallow-clone into third_party/zephyr if missing
#   - Zephyr SDK:      searches env/standard paths/$HOME/zephyr-sdk-*;
#                      if missing, queries latest release on GitHub (fallback 0.16.8),
#                      warns on 1.x+ with Zephyr 3.x, and prompts to install into
#                      $HOME/zephyr-sdk-<version> (runs ./setup.sh -c)
#   - West modules:    fetches hal_espressif (+ blobs), tinycrypt, hal_rpi_pico, cmsis
#
# Optional Environment Variables:
#   ZEPHYR_BASE=<path>          Use an existing Zephyr RTOS checkout
#   ZEPHYR_BRANCH=<branch>      Branch to clone if ZEPHYR_BASE is missing (default: v3.7-branch)
#   ZEPHYR_AUTO_INSTALL=1       Clone ZEPHYR_BASE without prompting (unattended)
#   ZEPHYR_SDK_INSTALL_DIR=<p>  Use an existing Zephyr SDK directory
#   ZEPHYR_SDK_VERSION=<ver>    Pin SDK version (skips GitHub latest lookup; e.g. 0.16.8)
#   ZEPHYR_SDK_AUTO_INSTALL=1   Download & install Zephyr SDK without prompting
#
# Notes:
#   - Interactive prompts are skipped in non-interactive shells unless *_AUTO_INSTALL=1.
#   - USB flashing udev rules require sudo; the script prints the command after SDK install.
# ============================================================================

# Exit if not sourced
(return 0 2>/dev/null) || { echo "This script must be sourced, not executed. Run: source tools/bin/env_zephyr.sh"; exit 1; }

# Resolve project directories
export PROJECT_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
SCRIPTS_DIR="$PROJECT_ROOT/tools/scripts"
TOOLS_BIN_DIR="$PROJECT_ROOT/tools/bin"
THIRD_PARTY_DIR="$PROJECT_ROOT/third_party"
TOOLS_DIR="$PROJECT_ROOT/tools"

echo "============================================================"
echo "MeshX Zephyr Environment Setup"
echo "Project Root: $PROJECT_ROOT"
echo "============================================================"

# ----------------------------------------------------------------------------
# 1. Python Discovery & PATH Configuration
# ----------------------------------------------------------------------------
if ! command -v python3 &>/dev/null; then
    if ! command -v python &>/dev/null; then
        echo "[ERROR] python3/python could not be found. Please install Python 3.10+ and add it to PATH."
        return 1
    fi
fi

# Add tools/scripts and tools/bin to PATH
export PATH="$SCRIPTS_DIR:$TOOLS_BIN_DIR:$PATH"

# Ensure ~/.local/bin is on PATH (standard Linux location for pip --user)
if [ -d "$HOME/.local/bin" ]; then
    export PATH="$HOME/.local/bin:$PATH"
fi

# Add Python user local bin (where pip --user installs west, etc.)
if command -v python3 &>/dev/null; then
    USER_BASE=$(python3 -m site --user-base 2>/dev/null)
    if [ -n "$USER_BASE" ] && [ -d "$USER_BASE/bin" ]; then
        export PATH="$USER_BASE/bin:$PATH"
    fi
fi

## ----------------------------------------------------------------------------
# 2. Check/Install Required Python Packages & Build Tools
# ----------------------------------------------------------------------------
PIP_ARGS="--user"
# If PEP 668 externally managed environment is enforced, add --break-system-packages
if python3 -m pip install --help 2>&1 | grep -q -- '--break-system-packages'; then
    PIP_ARGS="--user --break-system-packages"
fi

if ! command -v west &>/dev/null; then
    echo "[INFO] Installing 'west' meta-tool via pip ($PIP_ARGS)..."
    python3 -m pip install $PIP_ARGS west || echo "[WARN] pip install west failed."
    if [ -d "$HOME/.local/bin" ]; then
        export PATH="$HOME/.local/bin:$PATH"
    fi
    if command -v python3 &>/dev/null; then
        USER_BASE=$(python3 -m site --user-base 2>/dev/null)
        if [ -n "$USER_BASE" ] && [ -d "$USER_BASE/bin" ]; then
            export PATH="$USER_BASE/bin:$PATH"
        fi
    fi
    hash -r 2>/dev/null || true
fi

if ! python3 -c "import kconfiglib" &>/dev/null; then
    echo "[INFO] Installing Kconfiglib & Zephyr dependencies via pip ($PIP_ARGS)..."
    python3 -m pip install $PIP_ARGS kconfiglib pyelftools || echo "[WARN] pip install kconfiglib failed."
fi

# Auto-install CMake if missing
if ! command -v cmake &>/dev/null; then
    echo "[INFO] CMake not found. Installing via pip ($PIP_ARGS)..."
    python3 -m pip install $PIP_ARGS cmake
    if ! command -v cmake &>/dev/null; then
        if command -v apt-get &>/dev/null; then
            echo "[INFO] Attempting system package install: sudo apt-get update && sudo apt-get install -y cmake"
            sudo apt-get update && sudo apt-get install -y cmake
        fi
    fi
    hash -r 2>/dev/null || true
fi

# Auto-install Ninja if missing
if ! command -v ninja &>/dev/null; then
    echo "[INFO] Ninja not found. Installing via pip ($PIP_ARGS)..."
    python3 -m pip install $PIP_ARGS ninja
    if ! command -v ninja &>/dev/null; then
        if command -v apt-get &>/dev/null; then
            echo "[INFO] Attempting system package install: sudo apt-get install -y ninja-build"
            sudo apt-get install -y ninja-build
        fi
    fi
    hash -r 2>/dev/null || true
fi

# ----------------------------------------------------------------------------
# 3. Locate Zephyr RTOS (External System Path or Workspace Fallback)
# ----------------------------------------------------------------------------
if [ -n "$ZEPHYR_BASE" ]; then
    if [ -f "$ZEPHYR_BASE/VERSION" ]; then
        echo "[INFO] Using external ZEPHYR_BASE: $ZEPHYR_BASE"
    else
        echo "[WARN] ZEPHYR_BASE is set to '$ZEPHYR_BASE', but VERSION was not found."
        unset ZEPHYR_BASE
    fi
fi

if [ -z "$ZEPHYR_BASE" ]; then
    if [ -f "/mnt/d/Zephyr_Project/zephyr/VERSION" ]; then
        export ZEPHYR_BASE="/mnt/d/Zephyr_Project/zephyr"
    elif [ -f "$HOME/zephyrproject/zephyr/VERSION" ]; then
        export ZEPHYR_BASE="$HOME/zephyrproject/zephyr"
    elif [ -f "$HOME/zephyr/VERSION" ]; then
        export ZEPHYR_BASE="$HOME/zephyr"
    elif [ -f "$THIRD_PARTY_DIR/zephyr/VERSION" ]; then
        export ZEPHYR_BASE="$THIRD_PARTY_DIR/zephyr"
    elif [ -f "$PROJECT_ROOT/../zephyr/VERSION" ]; then
        export ZEPHYR_BASE="$(cd "$PROJECT_ROOT/../zephyr" && pwd)"
    fi
fi

DEFAULT_ZEPHYR_BRANCH="${ZEPHYR_BRANCH:-v3.7-branch}"

if [ -z "$ZEPHYR_BASE" ]; then
    _zephyr_clone_dest="$THIRD_PARTY_DIR/zephyr"
    _do_clone=0
    if [ "${ZEPHYR_AUTO_INSTALL:-0}" = "1" ]; then
        _do_clone=1
    elif [ -t 0 ]; then
        echo ""
        echo "[WARN] Zephyr RTOS (ZEPHYR_BASE) was not detected in environment or workspace."
        read -r -p "Clone Zephyr RTOS (${DEFAULT_ZEPHYR_BRANCH}) into ${_zephyr_clone_dest}? [y/N]: " _zephyr_clone_reply
        case "$_zephyr_clone_reply" in
            [yY]|[yY][eE][sS]) _do_clone=1 ;;
            *) _do_clone=0 ;;
        esac
        unset _zephyr_clone_reply
    fi

    if [ "$_do_clone" -eq 1 ]; then
        if ! command -v git &>/dev/null; then
            echo "[ERROR] 'git' is required to clone Zephyr RTOS."
        else
            echo "[INFO] Cloning Zephyr RTOS (${DEFAULT_ZEPHYR_BRANCH}) into ${_zephyr_clone_dest}..."
            if git clone --depth 1 --branch "$DEFAULT_ZEPHYR_BRANCH" https://github.com/zephyrproject-rtos/zephyr.git "$_zephyr_clone_dest"; then
                export ZEPHYR_BASE="$_zephyr_clone_dest"
                echo "[INFO] ZEPHYR_BASE set to: $ZEPHYR_BASE"
            else
                echo "[ERROR] Failed to clone Zephyr RTOS into $_zephyr_clone_dest."
            fi
        fi
    fi
    unset _zephyr_clone_dest _do_clone
fi

if [ -z "$ZEPHYR_BASE" ]; then
    echo ""
    echo "============================================================================"
    echo "[ERROR] ZEPHYR_BASE is not defined!"
    echo "============================================================================"
    echo "Zephyr RTOS was not detected in environment or workspace."
    echo ""
    echo "How to install Zephyr:"
    echo "  1. Clone Zephyr RTOS to your preferred location (e.g. ~/zephyrproject/zephyr):"
    echo "       git clone --depth 1 --branch v3.7-branch https://github.com/zephyrproject-rtos/zephyr.git ~/zephyrproject/zephyr"
    echo ""
    echo "  2. Set the environment variable in your ~/.bashrc or current session:"
    echo "       export ZEPHYR_BASE=~/zephyrproject/zephyr"
    echo ""
    echo "  3. Re-run this script:"
    echo "       source tools/bin/env_zephyr.sh"
    echo "============================================================================"
    echo ""
    return 1
fi

# Ensure root .west workspace configuration points to ZEPHYR_BASE
mkdir -p "$PROJECT_ROOT/.west"
python3 -c "import os; z=os.environ.get('ZEPHYR_BASE',''); r=os.environ.get('PROJECT_ROOT',''); rel=os.path.relpath(z, r) if z and r else z; open(os.path.join(r, '.west', 'config'), 'w').write(f'[manifest]\npath = {rel}\nfile = west.yml\n\n[zephyr]\nbase = {rel}\n')"


# ----------------------------------------------------------------------------
# 4. Locate Zephyr SDK Toolchain (External System Path or Workspace Fallback)
# ----------------------------------------------------------------------------
DEFAULT_ZEPHYR_SDK_VERSION="0.16.8"
ZEPHYR_SDK_RELEASES_API="https://api.github.com/repos/zephyrproject-rtos/sdk-ng/releases/latest"
ZEPHYR_SDK_TARGET_ARCHS="riscv64-zephyr-elf xtensa-espressif_esp32_zephyr-elf arm-zephyr-eabi"
ZEPHYR_SDK_API_TIMEOUT_SEC=10

resolve_latest_zephyr_sdk_version() {
    local api_json=""
    local latest_ver=""

    if command -v curl &>/dev/null; then
        api_json="$(curl -fsSL --max-time "$ZEPHYR_SDK_API_TIMEOUT_SEC" "$ZEPHYR_SDK_RELEASES_API" 2>/dev/null || true)"
    elif command -v wget &>/dev/null; then
        api_json="$(wget -qO- --timeout="$ZEPHYR_SDK_API_TIMEOUT_SEC" "$ZEPHYR_SDK_RELEASES_API" 2>/dev/null || true)"
    fi

    if [ -n "$api_json" ] && command -v python3 &>/dev/null; then
        latest_ver="$(printf '%s' "$api_json" | python3 -c "import json, sys; tag = json.load(sys.stdin).get('tag_name', ''); print(tag.lstrip('v'))" 2>/dev/null || true)"
    fi

    if [ -n "$latest_ver" ]; then
        printf '%s' "$latest_ver"
        return 0
    fi

    printf '%s' "$DEFAULT_ZEPHYR_SDK_VERSION"
    return 1
}

install_zephyr_sdk_user() {
    local sdk_version="$1"
    if [ -z "$sdk_version" ]; then
        if ! sdk_version="$(resolve_latest_zephyr_sdk_version)"; then
            echo "[WARN] Could not query latest Zephyr SDK release; falling back to v${sdk_version}."
        fi
    fi
    local sdk_dest="$HOME/zephyr-sdk-${sdk_version}"
    local os_name
    local raw_arch
    local sdk_arch
    local archive_name
    local download_url
    local tmp_archive
    local use_minimal=0
    local setup_args=("-c")

    os_name="$(uname -s 2>/dev/null)"
    if [ "$os_name" != "Linux" ]; then
        echo "[WARN] Automatic SDK install is only supported on Linux (detected: $os_name)."
        return 1
    fi

    raw_arch="$(uname -m 2>/dev/null)"
    case "$raw_arch" in
        x86_64|amd64) sdk_arch="x86_64" ;;
        aarch64|arm64) sdk_arch="aarch64" ;;
        *)
            echo "[ERROR] Unsupported Linux architecture for auto-install: $raw_arch"
            return 1
            ;;
    esac

    if ! command -v tar &>/dev/null; then
        echo "[ERROR] 'tar' is required to extract the Zephyr SDK."
        return 1
    fi
    if ! command -v curl &>/dev/null && ! command -v wget &>/dev/null; then
        echo "[ERROR] Either 'curl' or 'wget' is required to download the Zephyr SDK."
        return 1
    fi

    # SDK 1.x+ ships _gnu bundles; 0.16.x/0.17.x ship _minimal bundles.
    case "$sdk_version" in
        0.*)
            archive_name="zephyr-sdk-${sdk_version}_linux-${sdk_arch}_minimal.tar.xz"
            use_minimal=1
            ;;
        *)
            archive_name="zephyr-sdk-${sdk_version}_linux-${sdk_arch}_gnu.tar.xz"
            ;;
    esac

    download_url="https://github.com/zephyrproject-rtos/sdk-ng/releases/download/v${sdk_version}/${archive_name}"
    tmp_archive="$HOME/${archive_name}"

    if [ -f "$sdk_dest/sdk_version" ]; then
        echo "[INFO] Zephyr SDK v${sdk_version} already exists at: $sdk_dest"
        export ZEPHYR_SDK_INSTALL_DIR="$sdk_dest"
        return 0
    fi

    echo "[INFO] Downloading Zephyr SDK v${sdk_version} (user install, no sudo)..."
    echo "       URL:  $download_url"
    echo "       Dest: $sdk_dest"

    if command -v curl &>/dev/null; then
        if ! curl -fSL --progress-bar "$download_url" -o "$tmp_archive"; then
            echo "[ERROR] Failed to download Zephyr SDK from $download_url"
            rm -f "$tmp_archive"
            return 1
        fi
    else
        if ! wget -O "$tmp_archive" "$download_url"; then
            echo "[ERROR] Failed to download Zephyr SDK from $download_url"
            rm -f "$tmp_archive"
            return 1
        fi
    fi

    echo "[INFO] Extracting $archive_name into $HOME..."
    if ! tar -xJf "$tmp_archive" -C "$HOME"; then
        echo "[ERROR] Failed to extract $tmp_archive (ensure 'xz-utils' is installed)."
        rm -f "$tmp_archive"
        return 1
    fi
    rm -f "$tmp_archive"

    if [ ! -f "$sdk_dest/setup.sh" ]; then
        echo "[ERROR] Expected setup script not found at $sdk_dest/setup.sh"
        return 1
    fi

    if [ "$use_minimal" -eq 1 ]; then
        local target
        for target in $ZEPHYR_SDK_TARGET_ARCHS; do
            setup_args+=("-t" "$target")
        done
    fi

    echo "[INFO] Running $sdk_dest/setup.sh ${setup_args[*]}..."
    if ! (cd "$sdk_dest" && ./setup.sh "${setup_args[@]}"); then
        echo "[ERROR] Zephyr SDK setup.sh failed."
        return 1
    fi

    export ZEPHYR_SDK_INSTALL_DIR="$sdk_dest"
    echo "[INFO] Zephyr SDK v${sdk_version} installed at $ZEPHYR_SDK_INSTALL_DIR"
    echo "[NOTE] Optional: for USB OpenOCD flashing without root, copy udev rules with sudo:"
    echo "       sudo cp \"$sdk_dest/sysroots/${sdk_arch}-pokysdk-linux/usr/share/openocd/contrib/60-openocd.rules\" /etc/udev/rules.d/"
    echo "       sudo udevadm control --reload"
    return 0
}

if [ -z "$ZEPHYR_SDK_INSTALL_DIR" ] && [ -n "$ZEPHYR_SDK_INSTALL" ]; then
    export ZEPHYR_SDK_INSTALL_DIR="$ZEPHYR_SDK_INSTALL"
fi

if [ -n "$ZEPHYR_SDK_INSTALL_DIR" ]; then
    if [ -f "$ZEPHYR_SDK_INSTALL_DIR/sdk_version" ]; then
        echo "[INFO] Using external ZEPHYR_SDK_INSTALL_DIR: $ZEPHYR_SDK_INSTALL_DIR"
    else
        echo "[WARN] ZEPHYR_SDK_INSTALL_DIR is set to '$ZEPHYR_SDK_INSTALL_DIR', but sdk_version was not found."
        unset ZEPHYR_SDK_INSTALL_DIR
    fi
fi

# Check if first argument points to an SDK
if [ -n "$1" ] && [ -f "$1/sdk_version" ]; then
    export ZEPHYR_SDK_INSTALL_DIR="$(cd "$1" && pwd)"
fi

if [ -z "$ZEPHYR_SDK_INSTALL_DIR" ]; then
    if [ -f "/mnt/d/Zephyr_Project/zephyr-sdk/sdk_version" ]; then
        export ZEPHYR_SDK_INSTALL_DIR="/mnt/d/Zephyr_Project/zephyr-sdk"
    elif [ -f "$HOME/zephyr-sdk/sdk_version" ]; then
        export ZEPHYR_SDK_INSTALL_DIR="$HOME/zephyr-sdk"
    elif [ -f "$THIRD_PARTY_DIR/zephyr-sdk/sdk_version" ]; then
        export ZEPHYR_SDK_INSTALL_DIR="$THIRD_PARTY_DIR/zephyr-sdk"
    elif [ -f "$TOOLS_DIR/zephyr-sdk/sdk_version" ]; then
        export ZEPHYR_SDK_INSTALL_DIR="$TOOLS_DIR/zephyr-sdk"
    elif [ -f "$PROJECT_ROOT/../zephyr-sdk/sdk_version" ]; then
        export ZEPHYR_SDK_INSTALL_DIR="$(cd "$PROJECT_ROOT/../zephyr-sdk" && pwd)"
    else
        # Check standard installation paths like ~/zephyr-sdk-* or /opt/zephyr-sdk*
        for candidate in "$HOME"/zephyr-sdk-* /opt/zephyr-sdk* /opt/toolchains/zephyr-sdk*; do
            if [ -f "$candidate/sdk_version" ]; then
                export ZEPHYR_SDK_INSTALL_DIR="$candidate"
                break
            fi
        done
    fi
fi

# Offer user-space Zephyr SDK installation if still missing
if [ -z "$ZEPHYR_SDK_INSTALL_DIR" ]; then
    _target_sdk_version="${ZEPHYR_SDK_VERSION:-}"
    if [ "${ZEPHYR_SDK_AUTO_INSTALL:-0}" = "1" ]; then
        install_zephyr_sdk_user "$_target_sdk_version"
    elif [ -t 0 ]; then
        echo ""
        echo "[WARN] Zephyr SDK was not found in standard locations."
        if [ -z "$_target_sdk_version" ]; then
            echo "[INFO] Checking latest Zephyr SDK release..."
            if ! _target_sdk_version="$(resolve_latest_zephyr_sdk_version)"; then
                echo "[WARN] Could not query GitHub releases; falling back to v${_target_sdk_version}."
            fi
        fi
        case "$_target_sdk_version" in
            0.*) ;;
            *)
                if [ -f "$ZEPHYR_BASE/VERSION" ] && grep -q "VERSION_MAJOR = 3" "$ZEPHYR_BASE/VERSION" 2>/dev/null; then
                    echo "[WARN] Latest SDK v${_target_sdk_version} may be incompatible with Zephyr 3.x (use ZEPHYR_SDK_VERSION=${DEFAULT_ZEPHYR_SDK_VERSION} if builds fail)."
                fi
                ;;
        esac
        read -r -p "Download & install Zephyr SDK v${_target_sdk_version} to \$HOME/zephyr-sdk-${_target_sdk_version} (user permissions, no sudo)? [y/N]: " _zephyr_sdk_reply
        case "$_zephyr_sdk_reply" in
            [yY]|[yY][eE][sS])
                install_zephyr_sdk_user "$_target_sdk_version"
                ;;
            *)
                echo "[INFO] Skipping automatic Zephyr SDK installation."
                ;;
        esac
        unset _zephyr_sdk_reply
    fi
    unset _target_sdk_version
fi

# Register Zephyr SDK with CMake if present
if [ -n "$ZEPHYR_SDK_INSTALL_DIR" ] && [ -f "$ZEPHYR_SDK_INSTALL_DIR/cmake/zephyr_sdk_export.cmake" ]; then
    if command -v cmake &>/dev/null; then
        cmake -P "$ZEPHYR_SDK_INSTALL_DIR/cmake/zephyr_sdk_export.cmake" &>/dev/null
    fi
fi

# ----------------------------------------------------------------------------
# 5. Ensure Required Hardware Modules if workspace manifest is active
# ----------------------------------------------------------------------------
if [ -d "$PROJECT_ROOT/.west" ] && command -v west &>/dev/null; then
    if [ ! -d "$PROJECT_ROOT/modules/hal/espressif/.git" ]; then
        echo "[INFO] Fetching hal_espressif module via west..."
        west update hal_espressif 2>/dev/null
    fi
    if [ ! -d "$PROJECT_ROOT/modules/crypto/tinycrypt/.git" ]; then
        echo "[INFO] Fetching tinycrypt module via west..."
        west update tinycrypt 2>/dev/null
    fi
    if [ ! -f "$PROJECT_ROOT/modules/hal/espressif/zephyr/blobs/lib/esp32c3/libbtdm_app.a" ]; then
        echo "[INFO] Fetching hal_espressif binary blobs via west..."
        west blobs fetch hal_espressif 2>/dev/null
    fi
    if [ ! -d "$PROJECT_ROOT/modules/hal/rpi_pico/.git" ]; then
        echo "[INFO] Fetching hal_rpi_pico module via west..."
        west update hal_rpi_pico 2>/dev/null
    fi
    if [ ! -d "$PROJECT_ROOT/modules/hal/cmsis/.git" ]; then
        echo "[INFO] Fetching cmsis module via west..."
        west update cmsis 2>/dev/null
    fi
fi

# ----------------------------------------------------------------------------
# 6. Status Report
# ----------------------------------------------------------------------------
echo ""
echo "[STATUS] Environment Configuration:"
echo "  - ZEPHYR_BASE:            $ZEPHYR_BASE"
if [ -n "$ZEPHYR_SDK_INSTALL_DIR" ]; then
    echo "  - ZEPHYR_SDK_INSTALL_DIR: $ZEPHYR_SDK_INSTALL_DIR"
else
    echo "  - ZEPHYR_SDK_INSTALL_DIR: NOT FOUND"
    echo "    ----------------------------------------------------------------------"
    echo "    How to download and set up the Zephyr SDK:"
    echo "      1. Download the Zephyr SDK bundle for Linux (v0.16.8 or newer):"
    echo "         https://github.com/zephyrproject-rtos/sdk-ng/releases"
    echo "         e.g., zephyr-sdk-0.16.8_linux-x86_64.tar.xz"
    echo ""
    echo "      2. Extract it to your preferred directory (e.g. ~/zephyr-sdk-0.16.8)"
    echo ""
    echo "      3. Register the toolchain in your environment:"
    echo "         export ZEPHYR_SDK_INSTALL_DIR=~/zephyr-sdk-0.16.8"
    echo ""
    echo "      4. Run setup script inside the SDK:"
    echo "         cd ~/zephyr-sdk-0.16.8 && ./setup.sh"
    echo "    ----------------------------------------------------------------------"
fi

if command -v west &>/dev/null; then
    echo "  - west:                   AVAILABLE"
else
    echo "  - west:                   NOT FOUND"
fi

if command -v cmake &>/dev/null; then
    echo "  - cmake:                  AVAILABLE"
else
    echo "  - cmake:                  NOT FOUND [Install via: sudo apt install cmake]"
fi

if command -v ninja &>/dev/null; then
    echo "  - ninja:                  AVAILABLE"
else
    echo "  - ninja:                  NOT FOUND [Install via: sudo apt install ninja-build]"
fi

echo "============================================================"
echo "MeshX Zephyr Environment Ready!"
echo "To build: meshx.py -b -H zephyr -B esp32c3_devkitm -N single_relay"
echo "============================================================"
echo ""

# ----------------------------------------------------------------------------
# 7. Call base MeshX environment setup script post-completion
# ----------------------------------------------------------------------------
if [ -f "$TOOLS_BIN_DIR/env.sh" ]; then
    source "$TOOLS_BIN_DIR/env.sh"
fi
