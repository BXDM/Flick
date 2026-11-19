#include "register.h"

#include "common.h"  // windows.h 必须在 shellapi.h 之前

#include <shellapi.h>
#include <shlobj.h>

#include <string>

namespace kt {
namespace {

const wchar_t kAppName[] = L"Flick";
const wchar_t kCapabilities[] = L"Software\\Flick\\Capabilities";
const wchar_t* const kExts[] = {L".jpg", L".jpeg", L".jpe", L".jfif", L".png",  L".bmp",  L".dib",  L".gif", L".tif",
                                L".tiff", L".ico", L".webp", L".heic", L".heif", L".avif", L".jxr", L".wdp", L".jxl", L".svg"};
// 系统里找不到原来的图标时用的通用图片图标（与系统 jpegfile 相同）
const wchar_t kFallbackIcon[] = L"%SystemRoot%\\System32\\imageres.dll,-72";

std::wstring exePath() {
    std::wstring p(MAX_PATH, L'\0');
    for (;;) {
        DWORD n = GetModuleFileNameW(nullptr, p.data(), DWORD(p.size()));
        if (n < p.size()) {
            p.resize(n);
            return p;
        }
        p.resize(p.size() * 2);
    }
}

bool setString(HKEY root, const std::wstring& key, const wchar_t* name, const std::wstring& value,
               DWORD type = REG_SZ) {
    return RegSetKeyValueW(root, key.c_str(), name, type, value.c_str(),
                           DWORD((value.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

std::wstring getString(HKEY root, const std::wstring& key, const wchar_t* name) {
    DWORD bytes = 0;
    if (RegGetValueW(root, key.c_str(), name, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND, nullptr, nullptr,
                     &bytes) != ERROR_SUCCESS || bytes < sizeof(wchar_t))
        return {};
    std::wstring v(bytes / sizeof(wchar_t), L'\0');
    if (RegGetValueW(root, key.c_str(), name, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND, nullptr, v.data(),
                     &bytes) != ERROR_SUCCESS)
        return {};
    v.resize(wcsnlen(v.c_str(), v.size()));
    return v;
}

// 沿用系统给这个扩展名配的图标：HKLM\Software\Classes\.ext 的默认 ProgID → 它的 DefaultIcon。
std::wstring systemIconFor(const wchar_t* ext) {
    std::wstring progId = getString(HKEY_LOCAL_MACHINE, std::wstring(L"Software\\Classes\\") + ext, nullptr);
    if (!progId.empty()) {
        std::wstring icon = getString(HKEY_LOCAL_MACHINE, L"Software\\Classes\\" + progId + L"\\DefaultIcon", nullptr);
        if (!icon.empty() && icon != L"%1") return icon;
    }
    return kFallbackIcon;
}

std::wstring progIdFor(const wchar_t* ext) { return std::wstring(L"Flick") + ext; }  // 如 Flick.jpg

}  // namespace

int registerApp() {
    const HKEY cu = HKEY_CURRENT_USER;
    const std::wstring classes = L"Software\\Classes\\";
    std::wstring exe = exePath();
    std::wstring command = L"\"" + exe + L"\" \"%1\"";
    bool ok = true;

    // "打开方式"里显示的名字和图标
    std::wstring app = classes + L"Applications\\Flick.exe";
    ok &= setString(cu, app, L"FriendlyAppName", kAppName);
    ok &= setString(cu, app + L"\\DefaultIcon", nullptr, L"\"" + exe + L"\",0");
    ok &= setString(cu, app + L"\\shell\\open\\command", nullptr, command);

    // 默认应用的能力声明
    ok &= setString(cu, kCapabilities, L"ApplicationName", kAppName);
    ok &= setString(cu, kCapabilities, L"ApplicationDescription", L"快速看图");
    ok &= setString(cu, kCapabilities, L"ApplicationIcon", L"\"" + exe + L"\",0");
    ok &= setString(cu, L"Software\\RegisteredApplications", kAppName, kCapabilities);

    for (const wchar_t* ext : kExts) {
        std::wstring progId = progIdFor(ext);
        std::wstring pk = classes + progId;
        // 类型名也沿用系统的（如"JPEG 图像"），资源管理器"类型"一列不变
        std::wstring sysProg = getString(HKEY_LOCAL_MACHINE, classes + ext, nullptr);
        std::wstring typeName = sysProg.empty() ? std::wstring() : getString(HKEY_LOCAL_MACHINE, classes + sysProg, nullptr);
        ok &= setString(cu, pk, nullptr, typeName.empty() ? std::wstring(ext + 1) + L" 图片" : typeName);
        ok &= setString(cu, pk + L"\\DefaultIcon", nullptr, systemIconFor(ext), REG_EXPAND_SZ);  // 文件图标沿用系统
        ok &= setString(cu, pk + L"\\shell\\open\\command", nullptr, command);
        ok &= setString(cu, classes + ext + L"\\OpenWithProgids", progId.c_str(), L"");
        ok &= setString(cu, app + L"\\SupportedTypes", ext, L"");
        ok &= setString(cu, std::wstring(kCapabilities) + L"\\FileAssociations", ext, progId);
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);

    if (!ok) {
        MessageBoxW(nullptr, L"注册时有部分注册表项写入失败。", kAppName, MB_ICONWARNING);
        return 1;
    }
    int r = MessageBoxW(nullptr,
                        L"已注册到\"打开方式\"和\"默认应用\"。\n\n"
                        L"要设为默认看图软件：在\"设置 → 应用 → 默认应用 → 照片查看器\"里选 Flick，"
                        L"或右键图片 → 打开方式 → 选择其他应用 → 勾选\"始终使用此应用\"。\n\n"
                        L"现在打开\"默认应用\"设置吗？",
                        kAppName, MB_ICONINFORMATION | MB_YESNO);
    if (r == IDYES) ShellExecuteW(nullptr, L"open", L"ms-settings:defaultapps", nullptr, nullptr, SW_SHOWNORMAL);
    return 0;
}

int unregisterApp() {
    const HKEY cu = HKEY_CURRENT_USER;
    const std::wstring classes = L"Software\\Classes\\";
    RegDeleteTreeW(cu, (classes + L"Applications\\Flick.exe").c_str());
    RegDeleteTreeW(cu, L"Software\\Flick");
    RegDeleteKeyValueW(cu, L"Software\\RegisteredApplications", kAppName);
    for (const wchar_t* ext : kExts) {
        std::wstring progId = progIdFor(ext);
        RegDeleteTreeW(cu, (classes + progId).c_str());
        RegDeleteKeyValueW(cu, (classes + ext + L"\\OpenWithProgids").c_str(), progId.c_str());
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    MessageBoxW(nullptr, L"已撤销 Flick 的文件关联注册。", kAppName, MB_ICONINFORMATION);
    return 0;
}

}  // namespace kt
