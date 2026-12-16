@echo off
rem Configure and build the PC port (port\CMakeLists.txt; 64-bit, docs/PORT_64BIT.md) into port\build64 with
rem Visual Studio. Run from the repo root.
rem   port\build.bat            configure + build everything
rem   port\build.bat game       build only the game C library (fast iteration on compile errors)
rem The build never downloads anything. A new checkout first gets vcpkg (port\vcpkg) and libultraship's packages, once:
rem   git clone https://github.com/microsoft/vcpkg port\vcpkg && port\vcpkg\bootstrap-vcpkg.bat
rem   port\vcpkg\vcpkg install zlib bzip2 sdl3 glew libzip nlohmann-json tinyxml2 spdlog --triplet x64-windows-static --overlay-triplets=port\vcpkg-triplets
rem (port\vcpkg-triplets: SDL3's source file names without the build folder's path, which held the user name)
setlocal
rem Visual Studio 2026 (any edition): VS if set, else the newest install vswhere knows
if not defined VS (
  for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -version [18^,19^) -property installationPath`) do set "VS=%%i"
)
if not defined VS set VS=C:\Program Files\Microsoft Visual Studio\18\Community
set PATH=%VS%\Common7\IDE\CommonExtensions\Microsoft\TeamFoundation\Team Explorer\Git\cmd;C:\Program Files (x86)\Microsoft Visual Studio\Installer;%PATH%
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set VCPKG_ROOT=%~dp0vcpkg
set CMAKE=%VS%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe
py "%~dp0gen_sources.py" || exit /b 1
py "%~dp0gen_stubs.py" || exit /b 1
py "%~dp0gen_data.py" || exit /b 1
rem our changes to libultraship (N64 addresses in display lists): apply once to the pinned checkout
rem (a fresh checkout gets the patch; a checkout already patched, or being edited, is left alone)
git -C "%~dp0libultraship" apply --ignore-whitespace --check "%~dp0patches\libultraship.patch" >nul 2>&1 && git -C "%~dp0libultraship" apply --ignore-whitespace "%~dp0patches\libultraship.patch"
if not exist "%~dp0build64\CMakeCache.txt" (
  "%CMAKE%" -S "%~dp0." -B "%~dp0build64" -G "Visual Studio 18 2026" -A x64 || exit /b 1
)
if "%1"=="game" (
  "%CMAKE%" --build "%~dp0build64" --config Release --target xg2game -- /m /v:m || exit /b 1
) else (
  "%CMAKE%" --build "%~dp0build64" --config Release -- /m /v:m || exit /b 1
)
echo BUILD OK
