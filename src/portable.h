#pragma once

#include <windows.h>
#include <filesystem>

std::filesystem::path ExecutablePath();
std::filesystem::path PortableDataDirectory();
HFONT CreateInterfaceFont(HWND window);
