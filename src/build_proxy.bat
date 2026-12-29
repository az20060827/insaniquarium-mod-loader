@echo off
cd /d "%~dp0"
set VCT=D:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Tools\MSVC\14.29.30133
set SDK=C:\Program Files (x86)\Windows Kits\10
set VER=10.0.26100.0
set INCLUDE=%VCT%\include;%SDK%\Include\%VER%\um;%SDK%\Include\%VER%\shared;%SDK%\Include\%VER%\winrt;%SDK%\Include\%VER%\cppwinrt;%SDK%\Include\%VER%\ucrt
set PATH=%VCT%\bin\Hostx86\x86;%PATH%
set LIB=%VCT%\lib\x86;%SDK%\Lib\%VER%\um;%SDK%\Lib\%VER%\ucrt\x86
"%VCT%\bin\Hostx86\x86\cl.exe" /nologo /LD /MT /O2 /EHsc /utf-8 wsock32_proxy.cpp fs_takeover.cpp /link /LIBPATH:"%SDK%\Lib\%VER%\um\x86" /LIBPATH:"%SDK%\Lib\%VER%\ucrt\x86" /LIBPATH:"%VCT%\lib\x86" kernel32.lib user32.lib gdi32.lib shell32.lib advapi32.lib /OUT:wsock32.dll
if exist wsock32.dll (echo BUILD OK: wsock32.dll) else (echo BUILD FAILED)
