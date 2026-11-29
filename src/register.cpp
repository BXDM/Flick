#include "register.h"

#include "common.h"  // windows.h 必须在 shellapi.h 之前

#include <shellapi.h>
#include <shlobj.h>

#include <string>

#include "res/resource.h"

namespace kt {
namespace {

const wchar_t kAppName[] = L"Flick";
const wchar_t kCapabilities[] = L"Software\\Flick\\Capabilities";
const wchar_t* const kExts[] = {L".jpg", L".jpeg", L".jpe", L".jfif", L".png",  L".bmp",  L".dib",  L".gif", L".tif",
                                L".tiff", L".ico", L".webp", L".heic", L".heif", L".avif", L".jxr", L".wdp", L".jxl", L".svg"};
// 每个扩展名用哪个类型图标（resource.h 里 IDI_FT_*）
int iconIdFor(const std::wstring& ext) {
    static const struct { const wchar_t* ext; int id; } map[] = {
        {L".jpg", IDI_FT_JPG},   {L".jpeg", IDI_FT_JPG},  {L".jpe", IDI_FT_JPG},  {L".jfif", IDI_FT_JPG},
        {L".png", IDI_FT_PNG},   {L".gif", IDI_FT_GIF},   {L".svg", IDI_FT_SVG},  {L".webp", IDI_FT_WEBP},
        {L".heic", IDI_FT_HEIC}, {L".heif", IDI_FT_HEIC}, {L".avif", IDI_FT_AVIF}, {L".tif", IDI_FT_TIFF},
        {L".tiff", IDI_FT_TIFF}, {L".bmp", IDI_FT_BMP},   {L".dib", IDI_FT_BMP},  {L".ico", IDI_FT_ICO},
        {L".jxl", IDI_FT_JXL},   {L".jxr", IDI_FT_JXR},   {L".wdp", IDI_FT_JXR}};
    for (auto& m : map)
        if (ext == m.ext) return m.id;
    return IDI_FT_JPG;
}

// 本模块路径：Flick.exe，或被 Python 加载时的 Flick.dll（图标资源都在这里）
std::wstring modulePath() {
    std::wstring p(MAX_PATH, L'\0');
    for (;;) {
        DWORD n = GetModuleFileNameW(selfModule(), p.data(), DWORD(p.size()));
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

std::wstring progIdFor(const wchar_t* ext) { return std::wstring(L"Flick") + ext; }  // 如 Flick.jpg

}  // namespace

int registerApp(bool quiet, const std::wstring& openCommand) {
    const HKEY cu = HKEY_CURRENT_USER;
    const std::wstring classes = L"Software\\Classes\\";
    std::wstring exe = modulePath();  // 图标来源
    std::wstring command = openCommand.empty() ? L"\"" + exe + L"\" \"%1\"" : openCommand;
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
        // 文件图标：Flick 自带的类型图标（负数 = 按资源 ID 取，不受图标在 exe 里的排序影响）
        ok &= setString(cu, pk + L"\\DefaultIcon", nullptr, L"\"" + exe + L"\",-" + std::to_wstring(iconIdFor(ext)));
        ok &= setString(cu, pk + L"\\shell\\open\\command", nullptr, command);
        // "打开方式"里的名字和图标。不写的话由命令里的 exe 决定——Python 版会显示成 pythonw
        ok &= setString(cu, pk + L"\\Application", L"ApplicationName", kAppName);
        ok &= setString(cu, pk + L"\\Application", L"ApplicationIcon", L"\"" + exe + L"\",0");
        ok &= setString(cu, pk + L"\\shell\\open", L"FriendlyAppName", kAppName);
        ok &= setString(cu, classes + ext + L"\\OpenWithProgids", progId.c_str(), L"");
        ok &= setString(cu, app + L"\\SupportedTypes", ext, L"");
        ok &= setString(cu, std::wstring(kCapabilities) + L"\\FileAssociations", ext, progId);
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);

    if (quiet) return ok ? 0 : 1;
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

int unregisterApp(bool quiet) {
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
    if (!quiet) MessageBoxW(nullptr, L"已撤销 Flick 的文件关联注册。", kAppName, MB_ICONINFORMATION);
    return 0;
}

}  // namespace kt
