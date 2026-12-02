#include "register.h"

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>

#include <string>

#include "formats.h"

namespace picv {
namespace {

constexpr wchar_t kProgId[] = L"picv.Image";
constexpr wchar_t kProgIdKey[] = L"Software\\Classes\\picv.Image";
constexpr wchar_t kAppKey[] = L"Software\\Classes\\Applications\\picv.exe";
constexpr wchar_t kCompanyKey[] = L"Software\\picv";
constexpr wchar_t kCapabilitiesKey[] = L"Software\\picv\\Capabilities";
constexpr wchar_t kRegisteredApps[] = L"Software\\RegisteredApplications";
constexpr wchar_t kAppName[] = L"picv";

bool SetString(const std::wstring& key, const wchar_t* name, const std::wstring& value) {
    return RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), name, REG_SZ, value.c_str(),
                           DWORD((value.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

bool Register(const std::wstring& exe) {
    const std::wstring command = L"\"" + exe + L"\" \"%1\"";
    const std::wstring icon = L"\"" + exe + L"\",0";
    bool ok = true;
    // ProgID：打开命令和图标
    ok &= SetString(kProgIdKey, nullptr, L"图片");
    ok &= SetString(std::wstring(kProgIdKey) + L"\\DefaultIcon", nullptr, icon);
    ok &= SetString(std::wstring(kProgIdKey) + L"\\shell\\open\\command", nullptr, command);
    // "打开方式"列表中显示的名称
    ok &= SetString(kAppKey, L"FriendlyAppName", kAppName);
    ok &= SetString(std::wstring(kAppKey) + L"\\shell\\open\\command", nullptr, command);
    // 应用的能力声明：出现在"设置 → 默认应用"里
    ok &= SetString(kCapabilitiesKey, L"ApplicationName", kAppName);
    ok &= SetString(kCapabilitiesKey, L"ApplicationDescription", L"快速、轻量的看图软件");
    ok &= SetString(kCapabilitiesKey, L"ApplicationIcon", icon);
    for (const wchar_t* ext : SupportedExtensions()) {
        const std::wstring dotted = std::wstring(L".") + ext;
        ok &= SetString(std::wstring(kCapabilitiesKey) + L"\\FileAssociations", dotted.c_str(), kProgId);
        ok &= SetString(std::wstring(kAppKey) + L"\\SupportedTypes", dotted.c_str(), L"");
        // 加入该扩展名的"打开方式"候选（不改变当前默认程序）
        ok &= RegSetKeyValueW(HKEY_CURRENT_USER, (L"Software\\Classes\\" + dotted + L"\\OpenWithProgids").c_str(),
                              kProgId, REG_NONE, nullptr, 0) == ERROR_SUCCESS;
    }
    ok &= SetString(kRegisteredApps, kAppName, kCapabilitiesKey);
    return ok;
}

void Unregister() {
    RegDeleteTreeW(HKEY_CURRENT_USER, kProgIdKey);
    RegDeleteKeyW(HKEY_CURRENT_USER, kProgIdKey);
    RegDeleteTreeW(HKEY_CURRENT_USER, kAppKey);
    RegDeleteKeyW(HKEY_CURRENT_USER, kAppKey);
    RegDeleteTreeW(HKEY_CURRENT_USER, kCompanyKey);
    RegDeleteKeyW(HKEY_CURRENT_USER, kCompanyKey);
    RegDeleteKeyValueW(HKEY_CURRENT_USER, kRegisteredApps, kAppName);
    for (const wchar_t* ext : SupportedExtensions()) {
        RegDeleteKeyValueW(HKEY_CURRENT_USER, (std::wstring(L"Software\\Classes\\.") + ext + L"\\OpenWithProgids").c_str(),
                           kProgId);
    }
}

}  // namespace

std::wstring RegisteredExePath() {
    wchar_t buf[MAX_PATH * 4];
    DWORD size = sizeof(buf);
    if (RegGetValueW(HKEY_CURRENT_USER, (std::wstring(kProgIdKey) + L"\\shell\\open\\command").c_str(), nullptr,
                     RRF_RT_REG_SZ, nullptr, buf, &size) != ERROR_SUCCESS) {
        return {};
    }
    // 命令形如 "C:\...\picv.exe" "%1"：取第一对引号中的路径
    const std::wstring cmd = buf;
    if (cmd.size() > 1 && cmd[0] == L'"') {
        const size_t end = cmd.find(L'"', 1);
        if (end != std::wstring::npos) return cmd.substr(1, end - 1);
    }
    return cmd;
}

int RegisterFileAssociations(bool unregister, bool quiet, HWND owner) {
    wchar_t exe[MAX_PATH * 4];
    GetModuleFileNameW(nullptr, exe, ARRAYSIZE(exe));
    if (unregister) {
        Unregister();
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
        if (!quiet) MessageBoxW(owner, L"已取消 picv 的文件关联。", kAppName, MB_ICONINFORMATION);
        return 0;
    }
    const bool ok = Register(exe);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    if (quiet) return ok ? 0 : 1;
    if (!ok) {
        MessageBoxW(owner, L"写入注册表失败。", kAppName, MB_ICONERROR);
        return 1;
    }
    const std::wstring msg = L"已注册 picv（" + std::to_wstring(SupportedExtensions().size()) +
                             L" 种扩展名）。\n\n点击“确定”后会打开 Windows 设置中的“默认应用 → picv”页面，"
                             L"请点击页面顶部的“设为默认值”。之后双击图片就会用 picv 打开。\n\n"
                             L"注意：以后如果移动了 picv.exe，需要重新注册（右键菜单“文件关联”，"
                             L"或运行 picv --register）。";
    MessageBoxW(owner, msg.c_str(), kAppName, MB_ICONINFORMATION);
    ShellExecuteW(nullptr, L"open", L"ms-settings:defaultapps?registeredAppUser=picv", nullptr, nullptr, SW_SHOWNORMAL);
    return 0;
}

}  // namespace picv
