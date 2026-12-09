#!/bin/bash
# Builds Chrono and its installer, release/Chrono_2.0.2_x64-setup.exe, with the NSIS that Tauri keeps
# (MAKENSIS names another makensis.exe).
# TEST=<name> makes one that only writes under HKCU\Software\<name> (see installer/chrono.nsi).
set -e
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$root"
cmd.exe /c build.cmd
mkdir -p "$root/release"
out="$root/release/Chrono_2.0.2_x64-setup${TEST:+-$TEST}.exe"
nsis="${MAKENSIS:-$(wslpath "$(cmd.exe /c 'echo %LOCALAPPDATA%' 2>/dev/null | tr -d '\r')")/tauri/NSIS/makensis.exe}"
cd installer
"$nsis" /V2 /INPUTCHARSET UTF8 ${TEST:+"/DTEST=$TEST"} "/DOUT=$(wslpath -w "$root/release")\\$(basename "$out")" chrono.nsi
ls -la "$out"
