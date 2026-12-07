@echo off
rem Fuzzes the JSON reader and writer (json_view_fuzz.cpp) with libFuzzer and AddressSanitizer.
rem Run from the repository: tests\fuzz\run_fuzz.cmd [seconds]
rem Builds build\fuzz\json_view_fuzz.exe with LLVM's clang-cl, then runs it on tests\fuzz\corpus\json
rem (new inputs it finds go to build\fuzz\corpus; a failing one to build\fuzz\crash-*), at idle priority.
rem libFuzzer's library is built with the static runtime and without the standard library's
rem AddressSanitizer annotations: the harness is built to match (/MT, annotations off). The
rem Visual Studio 2022 toolset is used: it has stl_asan.lib (the Build Tools 18 here do not).
setlocal
set SECONDS=%1
if "%SECONDS%"=="" set SECONDS=600
set LLVM=C:\Program Files\LLVM
for /d %%V in ("%LLVM%\lib\clang\*") do set RUNTIME=%%V\lib\windows
for /d %%T in ("C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Tools\MSVC\*") do set VCTOOLS=%%T
if not exist build\fuzz\corpus mkdir build\fuzz\corpus
"%LLVM%\bin\clang-cl.exe" /nologo /vctoolsdir "%VCTOOLS%" /std:c++20 /EHsc /MT /O2 /Zi ^
  /D_DISABLE_STRING_ANNOTATION /D_DISABLE_VECTOR_ANNOTATION -fsanitize=fuzzer,address ^
  /I src /I src\core /Fo:build\fuzz\ /Fe:build\fuzz\json_view_fuzz.exe ^
  tests\fuzz\json_view_fuzz.cpp src\core\json\view.cpp src\core\json\writer.cpp src\core\json.cpp
if errorlevel 1 (
  echo fuzz build failed
  exit /b 1
)
set PATH=%RUNTIME%;%PATH%
start "" /low /b /wait build\fuzz\json_view_fuzz.exe build\fuzz\corpus tests\fuzz\corpus\json ^
  -dict=tests\fuzz\json.dict -max_total_time=%SECONDS% -max_len=4096 -timeout=10 -rss_limit_mb=2048 ^
  -artifact_prefix=build\fuzz\ -print_final_stats=1
echo fuzz exit %errorlevel%
