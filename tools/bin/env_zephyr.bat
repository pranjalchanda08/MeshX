@echo off
:: ============================================================================
:: MeshX Zephyr Environment Setup & Automation Script (Windows Batch)
::
:: Strictly anchors workspace config inside the repository (third_party/, tools/):
::   - ZEPHYR_BASE:            %PROJECT_ROOT%\third_party\zephyr (or external path)
::   - ZEPHYR_SDK_INSTALL_DIR: %USERPROFILE%\zephyr-sdk-<ver> (or external/workspace path)
::   - West Workspace:         %PROJECT_ROOT%\.west
::   - Hardware Modules:       %PROJECT_ROOT%\modules
::   - Local Tools:            %PROJECT_ROOT%\tools\bin
::
:: Usage:
::   call tools\bin\env_zephyr.bat [optional_sdk_source_path]
::
:: Prerequisites:
::   - Python 3.10+ (with pip)
::   - git (for cloning ZEPHYR_BASE / west modules)
::   - curl and 7-Zip (or tar with .7z support) for Zephyr SDK download/extract
::
:: Automatic User-Space Setup (no admin required):
::   - Python packages: west, kconfiglib, pyelftools, cmake, ninja (pip --user)
::   - ZEPHYR_BASE:     searches env/standard paths/third_party\zephyr;
::                      prompts to shallow-clone into third_party\zephyr if missing
::   - Zephyr SDK:      searches env/standard paths/%USERPROFILE%\zephyr-sdk-*;
::                      if missing, queries latest release on GitHub (fallback 0.16.8),
::                      warns on 1.x+ with Zephyr 3.x, and prompts to install into
::                      %USERPROFILE%\zephyr-sdk-<version> (runs setup.cmd /c)
::   - West modules:    fetches hal_espressif (+ blobs), tinycrypt, hal_rpi_pico, cmsis
::
:: Optional Environment Variables:
::   ZEPHYR_BASE=<path>          Use an existing Zephyr RTOS checkout
::   ZEPHYR_BRANCH=<branch>      Branch to clone if ZEPHYR_BASE is missing (default: v3.7-branch)
::   ZEPHYR_AUTO_INSTALL=1       Clone ZEPHYR_BASE without prompting (unattended)
::   ZEPHYR_SDK_INSTALL_DIR=<p>  Use an existing Zephyr SDK directory
::   ZEPHYR_SDK_VERSION=<ver>    Pin SDK version (skips GitHub latest lookup; e.g. 0.16.8)
::   ZEPHYR_SDK_AUTO_INSTALL=1   Download & install Zephyr SDK without prompting
:: ============================================================================

for %%I in ("%~dp0..\..") do set "PROJECT_ROOT=%%~fI"
set "SCRIPTS_DIR=%PROJECT_ROOT%\tools\scripts"
set "TOOLS_BIN_DIR=%PROJECT_ROOT%\tools\bin"
set "THIRD_PARTY_DIR=%PROJECT_ROOT%\third_party"
set "TOOLS_DIR=%PROJECT_ROOT%\tools"

echo ============================================================
echo MeshX Zephyr Environment Setup
echo Project Root: %PROJECT_ROOT%
echo ============================================================

:: ----------------------------------------------------------------------------
:: 1. Python Discovery & PATH Configuration
:: ----------------------------------------------------------------------------
python --version >nul 2>&1
if %errorlevel% neq 0 (
    python3 --version >nul 2>&1
    if %errorlevel% neq 0 (
        :: Check standard Windows Python installation locations
        if exist "%LOCALAPPDATA%\Microsoft\WindowsApps\python.exe" (
            set "PATH=%LOCALAPPDATA%\Microsoft\WindowsApps;%PATH%"
        ) else if exist "%ProgramFiles%\Python313\python.exe" (
            set "PATH=%ProgramFiles%\Python313;%ProgramFiles%\Python313\Scripts;%PATH%"
        ) else if exist "%ProgramFiles%\Python312\python.exe" (
            set "PATH=%ProgramFiles%\Python312;%ProgramFiles%\Python312\Scripts;%PATH%"
        ) else if exist "%ProgramFiles%\Python311\python.exe" (
            set "PATH=%ProgramFiles%\Python311;%ProgramFiles%\Python311\Scripts;%PATH%"
        ) else if exist "%ProgramFiles%\Python310\python.exe" (
            set "PATH=%ProgramFiles%\Python310;%ProgramFiles%\Python310\Scripts;%PATH%"
        ) else (
            for /d %%P in ("%LOCALAPPDATA%\Programs\Python\Python*") do (
                if exist "%%P\python.exe" (
                    set "PATH=%%P;%%P\Scripts;%PATH%"
                )
            )
        )
    )
)

:: Re-verify Python
python --version >nul 2>&1
if %errorlevel% neq 0 (
    python3 --version >nul 2>&1
    if %errorlevel% neq 0 (
        echo [ERROR] Python could not be found. Please install Python 3.10+ and add it to PATH.
        exit /b 1
    )
)

:: Add tools\scripts and tools\bin (wget shim, portable tools) to PATH
set "PATH=%SCRIPTS_DIR%;%TOOLS_BIN_DIR%;%PATH%"

:: Add Python user Scripts (where pip installs tools like west, kconfiglib) to PATH
for /f "delims=" %%I in ('python -c "import site, os, sys; v='Python' + str(sys.version_info.major) + str(sys.version_info.minor); p1=os.path.join(site.getuserbase(), v, 'Scripts'); p2=os.path.join(site.getuserbase(), 'Scripts'); print(p1 if os.path.exists(p1) else (p2 if os.path.exists(p2) else ''))" 2^>nul') do (
    if "%%I" neq "" (
        set "PATH=%%I;%PATH%"
    )
)

:: Ensure .PY is in PATHEXT for Python script tools (e.g. esptool.py)
echo %PATHEXT% | findstr /I "\.PY" >nul 2>&1
if %errorlevel% neq 0 (
    set "PATHEXT=%PATHEXT%;.PY;.py"
)

:: ----------------------------------------------------------------------------
:: 2. Auto-detect CMake and Ninja
:: ----------------------------------------------------------------------------
where cmake >nul 2>&1
if %errorlevel% neq 0 (
    if exist "%ProgramFiles%\CMake\bin\cmake.exe" (
        set "PATH=%ProgramFiles%\CMake\bin;%PATH%"
    ) else if exist "%ProgramFiles(x86)%\CMake\bin\cmake.exe" (
        set "PATH=%ProgramFiles(x86)%\CMake\bin;%PATH%"
    ) else if exist "%LOCALAPPDATA%\Microsoft\WinGet\Links\cmake.exe" (
        set "PATH=%LOCALAPPDATA%\Microsoft\WinGet\Links;%PATH%"
    )
)

where ninja >nul 2>&1
if %errorlevel% neq 0 (
    for /f "delims=" %%I in ('python -c "import ninja; print(ninja.BIN_DIR)" 2^>nul') do (
        if exist "%%I\ninja.exe" set "PATH=%%I;%PATH%"
    )
)

where ninja >nul 2>&1
if %errorlevel% neq 0 (
    if exist "%LOCALAPPDATA%\Microsoft\WinGet\Links\ninja.exe" (
        set "PATH=%LOCALAPPDATA%\Microsoft\WinGet\Links;%PATH%"
    ) else if exist "%ProgramFiles%\Ninja\ninja.exe" (
        set "PATH=%ProgramFiles%\Ninja;%PATH%"
    ) else (
        for /d %%N in ("%LOCALAPPDATA%\Microsoft\WinGet\Packages\Ninja-build.Ninja*") do (
            if exist "%%N\ninja.exe" set "PATH=%%N;%PATH%"
        )
    )
)

:: ----------------------------------------------------------------------------
:: 3. Auto-Install Required Python Packages (west, kconfiglib, pyelftools, cmake, ninja)
:: ----------------------------------------------------------------------------
where west >nul 2>&1
if %errorlevel% neq 0 (
    echo [INFO] Installing 'west' meta-tool via pip...
    python -m pip install --user west
)

python -c "import kconfiglib" >nul 2>&1
if %errorlevel% neq 0 (
    echo [INFO] Installing Kconfiglib ^& Zephyr dependencies...
    python -m pip install --user kconfiglib pyelftools
)

where cmake >nul 2>&1
if %errorlevel% neq 0 (
    echo [INFO] CMake not found. Installing via pip...
    python -m pip install --user cmake
    for /f "delims=" %%I in ('python -c "import cmake; print(cmake.CMAKE_BIN_DIR)" 2^>nul') do (
        if exist "%%I\cmake.exe" set "PATH=%%I;%PATH%"
    )
)

where ninja >nul 2>&1
if %errorlevel% neq 0 (
    echo [INFO] Ninja not found. Installing via pip...
    python -m pip install --user ninja
    for /f "delims=" %%I in ('python -c "import ninja; print(ninja.BIN_DIR)" 2^>nul') do (
        if exist "%%I\ninja.exe" set "PATH=%%I;%PATH%"
    )
)

:: ----------------------------------------------------------------------------
:: 4. Locate Zephyr RTOS (External System Path or Workspace Fallback)
:: ----------------------------------------------------------------------------
if defined ZEPHYR_BASE (
    :: Strip surrounding quotes if present
    set "ZEPHYR_BASE=%ZEPHYR_BASE:"=%"
    if exist "%ZEPHYR_BASE%\VERSION" (
        echo [INFO] Using external ZEPHYR_BASE: %ZEPHYR_BASE%
    ) else (
        echo [WARN] ZEPHYR_BASE is set to '%ZEPHYR_BASE%', but VERSION was not found.
        set "ZEPHYR_BASE="
    )
)

if not defined ZEPHYR_BASE (
    if exist "D:\Zephyr_Project\zephyr\VERSION" (
        set "ZEPHYR_BASE=D:\Zephyr_Project\zephyr"
    ) else if exist "%THIRD_PARTY_DIR%\zephyr\VERSION" (
        set "ZEPHYR_BASE=%THIRD_PARTY_DIR%\zephyr"
    ) else if exist "%PROJECT_ROOT%\..\zephyr\VERSION" (
        for %%I in ("%PROJECT_ROOT%\..\zephyr") do set "ZEPHYR_BASE=%%~fI"
    )
)

if not defined ZEPHYR_BASE call :prompt_clone_zephyr
if not defined ZEPHYR_BASE goto :no_zephyr_base
goto :zephyr_base_ok

:no_zephyr_base
echo.
echo ============================================================================
echo [ERROR] ZEPHYR_BASE is not defined!
echo ============================================================================
echo Zephyr RTOS was not detected in environment or workspace.
echo.
echo How to install Zephyr:
echo   1. Clone Zephyr RTOS to your preferred location [e.g. D:\Zephyr_Project\zephyr]:
echo        git clone --depth 1 --branch v3.7-branch https://github.com/zephyrproject-rtos/zephyr.git D:\Zephyr_Project\zephyr
echo.
echo   2. Set the environment variable in your terminal or Windows System Variables:
echo        set ZEPHYR_BASE=D:\Zephyr_Project\zephyr
echo        setx ZEPHYR_BASE "D:\Zephyr_Project\zephyr"
echo.
echo   3. Re-run this script:
echo        tools\bin\env_zephyr.bat
echo ============================================================================
echo.
exit /b 1

:zephyr_base_ok

:: Ensure root .west workspace configuration points to current ZEPHYR_BASE
if not exist "%PROJECT_ROOT%\.west" mkdir "%PROJECT_ROOT%\.west"
python -c "import os, sys; z=os.environ.get('ZEPHYR_BASE',''); r=os.environ.get('PROJECT_ROOT',''); rel=os.path.relpath(z, r).replace('\\\\','/') if z and r else z; open(os.path.join(r, '.west', 'config'), 'w').write(f'[manifest]\npath = {rel}\nfile = west.yml\n\n[zephyr]\nbase = {rel}\n')"


:: ----------------------------------------------------------------------------
:: 5. Locate Zephyr SDK Toolchain (External System Path or Workspace Fallback)
:: ----------------------------------------------------------------------------
:: Also accept ZEPHYR_SDK_INSTALL as alias for ZEPHYR_SDK_INSTALL_DIR
if not defined ZEPHYR_SDK_INSTALL_DIR (
    if defined ZEPHYR_SDK_INSTALL (
        set "ZEPHYR_SDK_INSTALL_DIR=%ZEPHYR_SDK_INSTALL%"
    )
)

if defined ZEPHYR_SDK_INSTALL_DIR (
    set "ZEPHYR_SDK_INSTALL_DIR=%ZEPHYR_SDK_INSTALL_DIR:"=%"
    if exist "%ZEPHYR_SDK_INSTALL_DIR%\sdk_version" (
        echo [INFO] Using external ZEPHYR_SDK_INSTALL_DIR: %ZEPHYR_SDK_INSTALL_DIR%
    ) else (
        echo [WARN] ZEPHYR_SDK_INSTALL_DIR is set to '%ZEPHYR_SDK_INSTALL_DIR%', but sdk_version was not found.
        set "ZEPHYR_SDK_INSTALL_DIR="
    )
)

:: If argument supplied, check if it points to an SDK
if "%~1" neq "" (
    if exist "%~f1\sdk_version" (
        set "ZEPHYR_SDK_INSTALL_DIR=%~f1"
    )
)

if not defined ZEPHYR_SDK_INSTALL_DIR (
    if exist "D:\Zephyr_Project\zephyr-sdk\sdk_version" (
        set "ZEPHYR_SDK_INSTALL_DIR=D:\Zephyr_Project\zephyr-sdk"
    ) else if exist "%USERPROFILE%\zephyr-sdk\sdk_version" (
        set "ZEPHYR_SDK_INSTALL_DIR=%USERPROFILE%\zephyr-sdk"
    ) else if exist "%THIRD_PARTY_DIR%\zephyr-sdk\sdk_version" (
        set "ZEPHYR_SDK_INSTALL_DIR=%THIRD_PARTY_DIR%\zephyr-sdk"
    ) else if exist "%TOOLS_DIR%\zephyr-sdk\sdk_version" (
        set "ZEPHYR_SDK_INSTALL_DIR=%TOOLS_DIR%\zephyr-sdk"
    ) else if exist "%PROJECT_ROOT%\..\zephyr-sdk\sdk_version" (
        for %%I in ("%PROJECT_ROOT%\..\zephyr-sdk") do set "ZEPHYR_SDK_INSTALL_DIR=%%~fI"
    ) else (
        for /d %%D in ("%USERPROFILE%\zephyr-sdk-*") do (
            if not defined ZEPHYR_SDK_INSTALL_DIR (
                if exist "%%~fD\sdk_version" set "ZEPHYR_SDK_INSTALL_DIR=%%~fD"
            )
        )
    )
)

set "DEFAULT_ZEPHYR_SDK_VERSION=0.16.8"
set "ZEPHYR_SDK_RELEASES_API=https://api.github.com/repos/zephyrproject-rtos/sdk-ng/releases/latest"
set "ZEPHYR_SDK_API_TIMEOUT_SEC=10"
set "ZEPHYR_SDK_TARGET_ARCHS=riscv64-zephyr-elf xtensa-espressif_esp32_zephyr-elf arm-zephyr-eabi"

:: Offer user-space Zephyr SDK installation if still missing
if not defined ZEPHYR_SDK_INSTALL_DIR call :prompt_install_zephyr_sdk

:: Register Zephyr SDK with CMake if present
if defined ZEPHYR_SDK_INSTALL_DIR (
    if exist "%ZEPHYR_SDK_INSTALL_DIR%\cmake\zephyr_sdk_export.cmake" (
        where cmake >nul 2>&1
        if %errorlevel% equ 0 (
            cmake -P "%ZEPHYR_SDK_INSTALL_DIR%\cmake\zephyr_sdk_export.cmake" >nul 2>&1
        )
    )
)

:: ----------------------------------------------------------------------------
:: 6. Ensure Required Hardware Modules if workspace manifest is active
:: ----------------------------------------------------------------------------
if exist "%PROJECT_ROOT%\.west" (
    if not exist "%PROJECT_ROOT%\modules\hal\espressif\.git" (
        echo [INFO] Fetching hal_espressif module via west...
        west update hal_espressif 2>nul
    )
    if not exist "%PROJECT_ROOT%\modules\crypto\tinycrypt\.git" (
        echo [INFO] Fetching tinycrypt module via west...
        west update tinycrypt 2>nul
    )
    if not exist "%PROJECT_ROOT%\modules\hal\espressif\zephyr\blobs\lib\esp32c3\libbtdm_app.a" (
        echo [INFO] Fetching hal_espressif binary blobs via west...
        west blobs fetch hal_espressif 2>nul
    )
    if not exist "%PROJECT_ROOT%\modules\hal\rpi_pico\.git" (
        echo [INFO] Fetching hal_rpi_pico module via west...
        west update hal_rpi_pico 2>nul
    )
    if not exist "%PROJECT_ROOT%\modules\hal\cmsis\.git" (
        echo [INFO] Fetching cmsis module via west...
        west update cmsis 2>nul
    )
)

:: Sync workspace modules into ZEPHYR_BASE parent workspace if needed
for %%Z in ("%ZEPHYR_BASE%\..") do set "ZEPHYR_PARENT=%%~fI"
if exist "%ZEPHYR_BASE%" (
    for %%Z in ("%ZEPHYR_BASE%\..") do (
        if not exist "%%~fZ\.west\config" (
            if not exist "%%~fZ\.west" mkdir "%%~fZ\.west"
            (
                echo [manifest]
                echo path = zephyr
                echo file = west.yml
                echo [zephyr]
                echo base = zephyr
            ) > "%%~fZ\.west\config"
        )
        if not exist "%%~fZ\modules" (
            if exist "%PROJECT_ROOT%\modules" (
                echo [INFO] Syncing modules to %%~fZ\modules...
                xcopy /E /I /Q /Y "%PROJECT_ROOT%\modules" "%%~fZ\modules" >nul 2>&1
            )
        )
    )
)

:: ----------------------------------------------------------------------------
:: 7. Status Report
:: ----------------------------------------------------------------------------
echo.
echo [STATUS] Environment Configuration:
echo   - ZEPHYR_BASE:            %ZEPHYR_BASE%
if defined ZEPHYR_SDK_INSTALL_DIR goto :sdk_found
goto :sdk_not_found

:sdk_found
echo   - ZEPHYR_SDK_INSTALL_DIR: %ZEPHYR_SDK_INSTALL_DIR%
goto :sdk_check_done

:sdk_not_found
echo   - ZEPHYR_SDK_INSTALL_DIR: NOT FOUND
echo     ----------------------------------------------------------------------
echo     How to download and set up the Zephyr SDK:
echo       1. Download the Zephyr SDK bundle for Windows [v0.16.8 or newer]:
echo          https://github.com/zephyrproject-rtos/sdk-ng/releases
echo          e.g., zephyr-sdk-0.16.8_windows-x86_64.7z
echo.
echo       2. Extract it to your preferred directory [e.g., D:\zephyr-sdk-0.16.8]
echo.
echo       3. Register the toolchain in your environment:
echo          set ZEPHYR_SDK_INSTALL_DIR=D:\zephyr-sdk-0.16.8
echo          setx ZEPHYR_SDK_INSTALL_DIR "D:\zephyr-sdk-0.16.8"
echo.
echo       4. Run setup script inside the SDK:
echo          cd /d D:\zephyr-sdk-0.16.8 ^&^& setup.cmd
echo     ----------------------------------------------------------------------

:sdk_check_done

where west >nul 2>&1
if %errorlevel% equ 0 (
    echo   - west:                   AVAILABLE
) else (
    echo   - west:                   NOT FOUND
)

where cmake >nul 2>&1
if %errorlevel% equ 0 (
    echo   - cmake:                  AVAILABLE
) else (
    echo   - cmake:                  NOT FOUND [Install via: winget install cmake]
)

where ninja >nul 2>&1
if %errorlevel% equ 0 (
    echo   - ninja:                  AVAILABLE
) else (
    echo   - ninja:                  NOT FOUND [Install via: winget install Ninja-build.Ninja]
)

where wget >nul 2>&1
if %errorlevel% equ 0 (
    echo   - wget:                   AVAILABLE [MeshX portable shim]
) else (
    echo   - wget:                   NOT FOUND
)

echo ============================================================
echo MeshX Zephyr Environment Ready!
echo To build: meshx.py -b -H zephyr -B esp32c3_devkitm -N single_relay
echo ============================================================
echo.

:: Call base MeshX environment setup script post-completion
if exist "%TOOLS_BIN_DIR%\env.bat" (
    call "%TOOLS_BIN_DIR%\env.bat"
)
goto :eof

:: ----------------------------------------------------------------------------
:: Helper Subroutines for User-Space Zephyr SDK Auto-Installation
:: ----------------------------------------------------------------------------
:prompt_install_zephyr_sdk
set "_target_sdk_version=%ZEPHYR_SDK_VERSION%"
if "%ZEPHYR_SDK_AUTO_INSTALL%"=="1" (
    call :install_zephyr_sdk_user "%_target_sdk_version%"
    set "_target_sdk_version="
    goto :eof
)
echo.
echo [WARN] Zephyr SDK was not found in standard locations.
if not defined _target_sdk_version (
    echo [INFO] Checking latest Zephyr SDK release...
    call :resolve_latest_sdk _target_sdk_version
)
call :warn_sdk_compat "%_target_sdk_version%"
set "_zephyr_sdk_reply="
set /p "_zephyr_sdk_reply=Download & install Zephyr SDK v%_target_sdk_version% to %USERPROFILE%\zephyr-sdk-%_target_sdk_version% (user permissions, no admin)? [y/N]: "
if /i "%_zephyr_sdk_reply%"=="y" call :install_zephyr_sdk_user "%_target_sdk_version%"
if /i "%_zephyr_sdk_reply%"=="yes" call :install_zephyr_sdk_user "%_target_sdk_version%"
if /i not "%_zephyr_sdk_reply%"=="y" if /i not "%_zephyr_sdk_reply%"=="yes" echo [INFO] Skipping automatic Zephyr SDK installation.
set "_zephyr_sdk_reply="
set "_target_sdk_version="
goto :eof

:resolve_latest_sdk
set "_out_var=%~1"
set "_resolved_ver="
set "_py_cmd="
where python >nul 2>&1 && set "_py_cmd=python"
if not defined _py_cmd (
    where python3 >nul 2>&1 && set "_py_cmd=python3"
)
if defined _py_cmd (
    where curl >nul 2>&1
    if %errorlevel% equ 0 (
        for /f "usebackq delims=" %%V in (`curl -fsSL --max-time %ZEPHYR_SDK_API_TIMEOUT_SEC% "%ZEPHYR_SDK_RELEASES_API%" 2^>nul ^| %_py_cmd% -c "import json,sys; print(json.load(sys.stdin).get('tag_name','').lstrip('v'))" 2^>nul`) do (
            set "_resolved_ver=%%V"
        )
    )
)
if defined _resolved_ver (
    set "%_out_var%=%_resolved_ver%"
) else (
    echo [WARN] Could not query GitHub releases; falling back to v%DEFAULT_ZEPHYR_SDK_VERSION%.
    set "%_out_var%=%DEFAULT_ZEPHYR_SDK_VERSION%"
)
set "_out_var="
set "_resolved_ver="
set "_py_cmd="
goto :eof

:warn_sdk_compat
set "_chk_ver=%~1"
if "%_chk_ver:~0,2%" neq "0." (
    if exist "%ZEPHYR_BASE%\VERSION" (
        findstr /C:"VERSION_MAJOR = 3" "%ZEPHYR_BASE%\VERSION" >nul 2>&1
        if %errorlevel% equ 0 (
            echo [WARN] Latest SDK v%_chk_ver% may be incompatible with Zephyr 3.x ^(use ZEPHYR_SDK_VERSION=%DEFAULT_ZEPHYR_SDK_VERSION% if builds fail^).
        )
    )
)
set "_chk_ver="
goto :eof

:install_zephyr_sdk_user
set "_sdk_ver=%~1"
if not defined _sdk_ver (
    call :resolve_latest_sdk _sdk_ver
)
set "_sdk_dest=%USERPROFILE%\zephyr-sdk-%_sdk_ver%"
if exist "%_sdk_dest%\sdk_version" (
    echo [INFO] Zephyr SDK v%_sdk_ver% already exists at: %_sdk_dest%
    set "ZEPHYR_SDK_INSTALL_DIR=%_sdk_dest%"
    goto :install_sdk_cleanup
)

where curl >nul 2>&1
if %errorlevel% neq 0 (
    echo [ERROR] 'curl' is required to download the Zephyr SDK.
    goto :install_sdk_cleanup
)

set "_use_minimal=0"
if "%_sdk_ver:~0,2%"=="0." (
    set "_archive_name=zephyr-sdk-%_sdk_ver%_windows-x86_64_minimal.7z"
    set "_use_minimal=1"
) else (
    set "_archive_name=zephyr-sdk-%_sdk_ver%_windows-x86_64_gnu.7z"
)
set "_dl_url=https://github.com/zephyrproject-rtos/sdk-ng/releases/download/v%_sdk_ver%/%_archive_name%"
set "_tmp_archive=%USERPROFILE%\%_archive_name%"

echo [INFO] Downloading Zephyr SDK v%_sdk_ver% (user install, no admin)...
echo        URL:  %_dl_url%
echo        Dest: %_sdk_dest%

curl -fSL "%_dl_url%" -o "%_tmp_archive%"
if %errorlevel% neq 0 (
    echo [ERROR] Failed to download Zephyr SDK from %_dl_url%
    if exist "%_tmp_archive%" del /q "%_tmp_archive%"
    goto :install_sdk_cleanup
)

echo [INFO] Extracting %_archive_name% into %USERPROFILE%...
set "_extracted=0"
where 7z >nul 2>&1
if %errorlevel% equ 0 (
    7z x -y -o"%USERPROFILE%" "%_tmp_archive%" >nul
    if %errorlevel% equ 0 set "_extracted=1"
) else (
    where tar >nul 2>&1
    if %errorlevel% equ 0 (
        tar -xf "%_tmp_archive%" -C "%USERPROFILE%"
        if %errorlevel% equ 0 set "_extracted=1"
    )
)
if "%_extracted%"=="0" (
    echo [ERROR] Failed to extract %_tmp_archive% ^(install 7-Zip or ensure tar supports .7z^).
    if exist "%_tmp_archive%" del /q "%_tmp_archive%"
    goto :install_sdk_cleanup
)
if exist "%_tmp_archive%" del /q "%_tmp_archive%"

if not exist "%_sdk_dest%\setup.cmd" (
    echo [ERROR] Expected setup script not found at %_sdk_dest%\setup.cmd
    goto :install_sdk_cleanup
)

set "_setup_args=/c"
if "%_use_minimal%"=="1" (
    for %%T in (%ZEPHYR_SDK_TARGET_ARCHS%) do call :append_setup_target "%%T"
)
echo [INFO] Running %_sdk_dest%\setup.cmd %_setup_args%...
pushd "%_sdk_dest%"
call setup.cmd %_setup_args%
set "_setup_rc=%errorlevel%"
popd
if %_setup_rc% neq 0 (
    echo [ERROR] Zephyr SDK setup.cmd failed with exit code %_setup_rc%.
    goto :install_sdk_cleanup
)

set "ZEPHYR_SDK_INSTALL_DIR=%_sdk_dest%"
echo [INFO] Zephyr SDK v%_sdk_ver% installed at %ZEPHYR_SDK_INSTALL_DIR%

:install_sdk_cleanup
set "_sdk_ver="
set "_sdk_dest="
set "_use_minimal="
set "_archive_name="
set "_dl_url="
set "_tmp_archive="
set "_extracted="
set "_setup_args="
set "_setup_rc="
goto :eof

:append_setup_target
set "_setup_args=%_setup_args% /t %~1"
goto :eof

:prompt_clone_zephyr
if defined ZEPHYR_BRANCH (
    set "_zephyr_branch=%ZEPHYR_BRANCH%"
) else (
    set "_zephyr_branch=v3.7-branch"
)
set "_zephyr_dest=%THIRD_PARTY_DIR%\zephyr"
if "%ZEPHYR_AUTO_INSTALL%"=="1" (
    call :clone_zephyr_repo "%_zephyr_branch%" "%_zephyr_dest%"
    set "_zephyr_branch="
    set "_zephyr_dest="
    goto :eof
)
echo.
echo [WARN] Zephyr RTOS (ZEPHYR_BASE) was not detected in environment or workspace.
set "_zephyr_clone_reply="
set /p "_zephyr_clone_reply=Clone Zephyr RTOS (%_zephyr_branch%) into %_zephyr_dest%? [y/N]: "
if /i "%_zephyr_clone_reply%"=="y" call :clone_zephyr_repo "%_zephyr_branch%" "%_zephyr_dest%"
if /i "%_zephyr_clone_reply%"=="yes" call :clone_zephyr_repo "%_zephyr_branch%" "%_zephyr_dest%"
if /i not "%_zephyr_clone_reply%"=="y" if /i not "%_zephyr_clone_reply%"=="yes" echo [INFO] Skipping Zephyr RTOS clone.
set "_zephyr_clone_reply="
set "_zephyr_branch="
set "_zephyr_dest="
goto :eof

:clone_zephyr_repo
where git >nul 2>&1
if %errorlevel% neq 0 (
    echo [ERROR] 'git' is required to clone Zephyr RTOS.
    goto :eof
)
echo [INFO] Cloning Zephyr RTOS (%~1) into %~2...
git clone --depth 1 --branch "%~1" https://github.com/zephyrproject-rtos/zephyr.git "%~2"
if %errorlevel% equ 0 (
    set "ZEPHYR_BASE=%~2"
    echo [INFO] ZEPHYR_BASE set to: %~2
) else (
    echo [ERROR] Failed to clone Zephyr RTOS into %~2.
)
goto :eof

