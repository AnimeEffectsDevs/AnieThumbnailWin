#include "anie_format.h"

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace {

bool WriteBmp(const wchar_t* aPath, const std::vector<std::uint8_t>& aBgra, int aWidth, int aHeight) {
    const DWORD pixelBytes = DWORD(aWidth) * DWORD(aHeight) * 4u;
    BITMAPFILEHEADER fileHeader = {};
    fileHeader.bfType = 0x4D42;
    fileHeader.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    fileHeader.bfSize = fileHeader.bfOffBits + pixelBytes;

    BITMAPINFOHEADER info = {};
    info.biSize = sizeof(info);
    info.biWidth = aWidth;
    info.biHeight = aHeight;
    info.biPlanes = 1;
    info.biBitCount = 32;
    info.biCompression = BI_RGB;
    info.biSizeImage = pixelBytes;

    HANDLE file = CreateFileW(
        aPath,
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    if (file == INVALID_HANDLE_VALUE)
        return false;

    DWORD written = 0;
    bool ok = WriteFile(file, &fileHeader, sizeof(fileHeader), &written, nullptr) &&
              written == sizeof(fileHeader);
    ok = ok && WriteFile(file, &info, sizeof(info), &written, nullptr) && written == sizeof(info);

    // A BMP stores rows bottom-up; the renderer produces them top-down.
    for (int y = aHeight - 1; ok && y >= 0; --y) {
        const std::uint8_t* row = aBgra.data() + std::size_t(y) * aWidth * 4u;
        ok = WriteFile(file, row, DWORD(aWidth) * 4u, &written, nullptr) && written == DWORD(aWidth) * 4u;
    }
    CloseHandle(file);
    return ok;
}

} // namespace

int wmain(int aArgc, wchar_t** aArgv) {
    if (aArgc < 3 || aArgc > 4) {
        std::fwprintf(
            stderr,
            L"usage: anie_thumb_cli <input.anie> <output.bmp> [max_size]\n"
            L"       max_size defaults to 256 (longest edge).\n"
        );
        return 2;
    }

    int maxSize = 256;
    if (aArgc == 4) {
        wchar_t* end = nullptr;
        const long value = std::wcstol(aArgv[3], &end, 10);
        if (!end || *end || value <= 0 || value > 4096) {
            std::fwprintf(stderr, L"invalid max_size\n");
            return 2;
        }
        maxSize = static_cast<int>(value);
    }

    std::vector<std::uint8_t> data;
    if (!anie::ReadFileBytes(aArgv[1], data)) {
        std::fwprintf(stderr, L"failed to read %ls\n", aArgv[1]);
        return 1;
    }

    std::vector<std::uint8_t> pixels;
    int width = 0;
    int height = 0;
    if (!anie::RenderThumbnail(data.data(), data.size(), maxSize, pixels, width, height)) {
        std::fwprintf(stderr, L"not a readable ANIMFX project or no thumbnail could be rendered\n");
        return 1;
    }
    if (!WriteBmp(aArgv[2], pixels, width, height)) {
        std::fwprintf(stderr, L"failed to write %ls\n", aArgv[2]);
        return 1;
    }

    std::wprintf(L"%ls: %dx%d\n", aArgv[2], width, height);
    return 0;
}
