#include "folder.h"

#include <windows.h>
#include <shlwapi.h>

#include <algorithm>

#include "formats.h"

namespace picv {

std::vector<std::wstring> ListImagesInFolder(const std::wstring& filePath) {
    const size_t slash = filePath.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return {filePath};
    const std::wstring dir = filePath.substr(0, slash + 1);
    const std::wstring self = filePath.substr(slash + 1);

    std::vector<std::wstring> names;
    bool sawSelf = false;
    WIN32_FIND_DATAW fd;
    HANDLE find = FindFirstFileExW((dir + L"*").c_str(), FindExInfoBasic, &fd,
                                   FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            const bool isSelf = _wcsicmp(fd.cFileName, self.c_str()) == 0;
            if (isSelf) {
                sawSelf = true;
            } else if ((fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) ||
                       !IsSupportedImageFile(fd.cFileName)) {
                continue;
            }
            names.emplace_back(fd.cFileName);
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    if (!sawSelf) names.push_back(self);

    std::sort(names.begin(), names.end(), [](const std::wstring& a, const std::wstring& b) {
        return StrCmpLogicalW(a.c_str(), b.c_str()) < 0;
    });
    std::vector<std::wstring> files;
    files.reserve(names.size());
    for (auto& name : names) files.push_back(dir + name);
    return files;
}

long long FindPath(const std::vector<std::wstring>& files, const std::wstring& path) {
    for (size_t i = 0; i < files.size(); ++i) {
        if (CompareStringOrdinal(files[i].c_str(), int(files[i].size()), path.c_str(),
                                 int(path.size()), TRUE) == CSTR_EQUAL) {
            return (long long)i;
        }
    }
    return -1;
}

}  // namespace picv
