# Sourced by scripts/setup.sh: puts a C++20 toolchain, CMake and Ninja on PATH and sets SHREK_CXX.
#  - SHREK_CXX already set, or g++ with cmake and ninja on PATH (MSYS2 UCRT64, Linux): used as they are.
#  - Windows without them: Visual Studio 2022 (Build Tools are enough, with the "C++ Clang tools" component), found with
#    vswhere: its environment (vcvars64), its clang++, and the CMake and Ninja it bundles.
shrek_have() { command -v "$1" >/dev/null 2>&1; }

if [ -z "${SHREK_CXX:-}" ] && shrek_have g++ && shrek_have cmake && shrek_have ninja; then
  SHREK_CXX=g++
fi
if [ -z "${SHREK_CXX:-}" ] && [ "${OS:-}" = "Windows_NT" ]; then
  vswhere="/c/Program Files (x86)/Microsoft Visual Studio/Installer/vswhere.exe"
  [ -x "$vswhere" ] || { echo "toolchain: no GCC/CMake/Ninja on PATH and no Visual Studio (vswhere) found" >&2; return 1; }
  vs=$("$vswhere" -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | tr -d '\r')
  [ -n "$vs" ] || { echo "toolchain: Visual Studio has no C++ tools (VC.Tools.x86.x64)" >&2; return 1; }
  vsu=$(cygpath -u "$vs")
  [ -x "$vsu/VC/Tools/Llvm/x64/bin/clang++.exe" ] || {
    echo "toolchain: install Visual Studio's \"C++ Clang tools for Windows\" component (clang++), or MSYS2 UCRT64 GCC" >&2; return 1; }
  bat=$(mktemp --suffix=.bat)
  printf '@call "%s\\VC\\Auxiliary\\Build\\vcvars64.bat" >nul\r\n@set\r\n' "$vs" > "$bat"
  envdump=$(cmd.exe //c "$(cygpath -w "$bat")" 2>/dev/null | tr -d '\r')
  rm -f "$bat"
  vspath=
  while IFS='=' read -r k v; do
    case "$k" in
      INCLUDE|LIB|LIBPATH|WindowsSdkDir|WindowsSDKVersion|VCToolsInstallDir|UCRTVersion|UniversalCRTSdkDir|VSINSTALLDIR|VCINSTALLDIR) export "$k=$v";;
      Path|PATH) vspath=$v;;
    esac
  done <<EOV
$envdump
EOV
  [ -n "$vspath" ] || { echo "toolchain: vcvars64.bat gave no environment" >&2; return 1; }
  export PATH="$vsu/VC/Tools/Llvm/x64/bin:$vsu/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin:$vsu/Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja:$(cygpath -p "$vspath"):$PATH"
  SHREK_CXX=clang++
fi
[ -n "${SHREK_CXX:-}" ] || { echo "toolchain: need a C++20 compiler (GCC 13+ or clang 17+), CMake 3.20+ and Ninja" >&2; return 1; }
export SHREK_CXX
