@echo off
setlocal
if "%~1"=="" (
    echo Usage: %~nx0 "prepared game directory" 1>&2
    exit /b 2
)
if exist "C:\msys64\clang64\bin\vulkan-1.dll" set "PATH=C:\msys64\clang64\bin;%PATH%"
set "WORK=%~f1"
if not defined DM_ROMFS set "DM_ROMFS=%WORK%\extract\RomFS.img"
if not defined DM_PC_SHADER_DIR set "DM_PC_SHADER_DIR=%WORK%\pc-spv-light"
if not defined DM_PC_PIPELINE_CACHE set "DM_PC_PIPELINE_CACHE=%WORK%\pc\vk-pipeline-win.cache"
if not defined DM_PC_ASYNC_PIPELINES set "DM_PC_ASYNC_PIPELINES=1"
if not defined DM_SAVE set "DM_SAVE=%WORK%\pc-save"
if not defined DM_PC_FPS set "DM_PC_FPS=60"
set "DM_PC_WINDOW=1"
if not "%DM_PC_RTSS%"=="0" call :enable_rtss
cd /d "%WORK%" || exit /b 1
"%WORK%\pc\build\aot\inkypaint-aot-run.exe" "%WORK%\pc\linked" --boot "%WORK%\profile\0100C2500FC20000\game.tsv"
exit /b %errorlevel%

:enable_rtss
set "RTSS_LAYER=%ProgramFiles(x86)%\RivaTuner Statistics Server\Vulkan\RTSSVkLayer64.json"
if not exist "%RTSS_LAYER%" exit /b 0
if defined VK_ADD_IMPLICIT_LAYER_PATH (
    set "VK_ADD_IMPLICIT_LAYER_PATH=%RTSS_LAYER%;%VK_ADD_IMPLICIT_LAYER_PATH%"
) else (
    set "VK_ADD_IMPLICIT_LAYER_PATH=%RTSS_LAYER%"
)
exit /b 0
