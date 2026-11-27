@echo off
setlocal
if "%~2"=="" (
    echo Usage: %~nx0 "prepared game directory" "shader translator" 1>&2
    exit /b 2
)
if exist "C:\msys64\clang64\bin\cmake.exe" set "PATH=C:\msys64\clang64\bin;%PATH%"
set "WORK=%~f1"
cmake --build "%WORK%\pc\build" --target inkypaint-aot-run --parallel 6 || exit /b 1
python "%~dp0export_pc_shader_pack.py" "%WORK%\shader-pkg" "%WORK%\pc-spv-light" ^
    --translator "%~f2" --facts "%WORK%\shader-facts.tsv" ^
    --prewarm-runner "%WORK%\pc\build\aot\inkypaint-aot-run.exe" --prewarm-linked "%WORK%\pc\linked" ^
    --prewarm-romfs "%WORK%\extract\RomFS.img" --prewarm-profile "%WORK%\profile\0100C2500FC20000\game.tsv" ^
    --pipeline-cache "%WORK%\pc\vk-pipeline-win.cache"
exit /b %errorlevel%
