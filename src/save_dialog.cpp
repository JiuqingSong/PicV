#include "save_dialog.h"

#include <commctrl.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <map>

#include "encode/encoder.h"
#include "resource.h"

using Microsoft::WRL::ComPtr;

namespace picv {
namespace {

constexpr ImageFormat kFormats[] = {ImageFormat::Jpeg, ImageFormat::Png, ImageFormat::WebP, ImageFormat::Avif,
                                    ImageFormat::Jxl,  ImageFormat::Bmp, ImageFormat::Tiff, ImageFormat::Gif};

// 本次运行中记住的选择
struct Memory {
    bool used = false;
    ImageFormat format = ImageFormat::Jpeg;
    std::map<ImageFormat, int> quality = {
        {ImageFormat::Jpeg, 90}, {ImageFormat::WebP, 85}, {ImageFormat::Avif, 70}, {ImageFormat::Jxl, 90}};
    int pngLevel = 6;
    bool lossless = false;
    bool keepExif = true;
    bool lock = true;
};
Memory g_memory;

struct DialogState {
    const SaveDialogInput* input;
    SaveRequest* out;
    ImageFormat format;
    bool updating = false;        // 程序在改控件内容，忽略由此产生的变化通知
    std::wstring confirmedPath;   // 已在"浏览"对话框中确认过覆盖的路径
};

int FormatIndex(ImageFormat f) {
    for (int i = 0; i < int(std::size(kFormats)); ++i) {
        if (kFormats[i] == f) return i;
    }
    return 0;
}

std::wstring ExtensionOf(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/"), dot = path.find_last_of(L'.');
    return (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash)) ? L"" : path.substr(dot + 1);
}

std::wstring ReplaceExtension(const std::wstring& path, const wchar_t* ext) {
    const std::wstring old = ExtensionOf(path);
    return (old.empty() ? path : path.substr(0, path.size() - old.size() - 1)) + L"." + ext;
}

// 扩展名对应的可保存格式；不认识返回 Unknown
ImageFormat FormatFromExtension(const std::wstring& ext) {
    for (ImageFormat f : kFormats) {
        if (_wcsicmp(ext.c_str(), FormatExtension(f)) == 0) return f;
    }
    if (_wcsicmp(ext.c_str(), L"jpeg") == 0 || _wcsicmp(ext.c_str(), L"jpe") == 0) return ImageFormat::Jpeg;
    if (_wcsicmp(ext.c_str(), L"tiff") == 0) return ImageFormat::Tiff;
    return ImageFormat::Unknown;
}

bool FileExists(const std::wstring& path) {
    const DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

// 默认路径：原图所在文件夹、同名、新扩展名；已存在则加 " (2)"、" (3)"…，避免无意中覆盖
std::wstring DefaultPath(const std::wstring& source, ImageFormat format) {
    std::wstring base = ReplaceExtension(source, FormatExtension(format));
    if (!FileExists(base)) return base;
    const std::wstring stem = base.substr(0, base.size() - ExtensionOf(base).size() - 1);
    for (int i = 2; i < 1000; ++i) {
        std::wstring candidate = stem + L" (" + std::to_wstring(i) + L")." + FormatExtension(format);
        if (!FileExists(candidate)) return candidate;
    }
    return base;
}

std::wstring GetText(HWND dlg, int id) {
    const int n = GetWindowTextLengthW(GetDlgItem(dlg, id));
    std::wstring s(size_t(n) + 1, L'\0');
    GetDlgItemTextW(dlg, id, s.data(), n + 1);
    s.resize(size_t(n));
    return s;
}

void SetIntSilently(HWND dlg, DialogState* st, int id, int value) {
    st->updating = true;
    SetDlgItemInt(dlg, id, UINT(value), FALSE);
    st->updating = false;
}

// 把当前滑块的值记到当前格式名下
void RememberQuality(HWND dlg, DialogState* st) {
    const int v = int(SendDlgItemMessageW(dlg, IDC_QUALITY, TBM_GETPOS, 0, 0));
    if (st->format == ImageFormat::Png) {
        g_memory.pngLevel = v;
    } else if (FormatHasQuality(st->format)) {
        g_memory.quality[st->format] = v;
    }
}

// 按所选格式启用/禁用各选项并更新说明文字
void UpdateFormatUi(HWND dlg, DialogState* st) {
    const ImageFormat f = st->format;
    const bool png = f == ImageFormat::Png;
    const bool canLossless = FormatSupportsLossless(f);
    const bool lossless = canLossless && IsDlgButtonChecked(dlg, IDC_LOSSLESS) == BST_CHECKED;
    const bool hasSlider = (FormatHasQuality(f) || png) && !lossless;

    SetDlgItemTextW(dlg, IDC_QLABEL, png ? L"压缩：" : L"质量：");
    SendDlgItemMessageW(dlg, IDC_QUALITY, TBM_SETRANGE, TRUE, png ? MAKELPARAM(0, 9) : MAKELPARAM(1, 100));
    const int value = png ? g_memory.pngLevel : (FormatHasQuality(f) ? g_memory.quality[f] : 100);
    SendDlgItemMessageW(dlg, IDC_QUALITY, TBM_SETPOS, TRUE, value);
    SetIntSilently(dlg, st, IDC_QVALUE, value);
    EnableWindow(GetDlgItem(dlg, IDC_QUALITY), hasSlider);
    EnableWindow(GetDlgItem(dlg, IDC_QVALUE), hasSlider);
    EnableWindow(GetDlgItem(dlg, IDC_QLABEL), hasSlider);

    const wchar_t* hint = L"";
    if (png) {
        hint = L"压缩级别 0–9：越大文件越小、保存越慢，不影响画质";
    } else if (lossless) {
        hint = L"无损压缩：画质与原图完全相同，文件较大";
    } else if (f == ImageFormat::Jpeg) {
        hint = L"建议 85–95；90 及以上不做色度抽样，色彩细节更好";
    } else if (f == ImageFormat::WebP) {
        hint = L"建议 75–90";
    } else if (f == ImageFormat::Avif) {
        hint = L"建议 60–80；AVIF 在同等画质下文件最小，但保存较慢";
    } else if (f == ImageFormat::Jxl) {
        hint = L"建议 80–95";
    } else {
        hint = L"该格式没有质量选项（无损保存）";
    }
    SetDlgItemTextW(dlg, IDC_QHINT, hint);

    EnableWindow(GetDlgItem(dlg, IDC_LOSSLESS), canLossless);
    EnableWindow(GetDlgItem(dlg, IDC_EXIF), FormatSupportsExif(f));

    const wchar_t* note = L"";
    if (st->input->hasAlpha && f == ImageFormat::Jpeg) {
        note = L"图片含透明部分，JPEG 不支持透明，透明处将以白色填充。";
    } else if (f == ImageFormat::Gif) {
        note = st->input->hasAlpha ? L"GIF 只有 256 色，照片颜色会有损失，半透明边缘会变粗糙。"
                                   : L"GIF 只有 256 色，照片颜色会有损失。";
    }
    SetDlgItemTextW(dlg, IDC_NOTE, note);
}

void SetFormat(HWND dlg, DialogState* st, ImageFormat f, bool updatePath) {
    st->format = f;
    SendDlgItemMessageW(dlg, IDC_FORMAT, CB_SETCURSEL, FormatIndex(f), 0);
    if (updatePath) SetDlgItemTextW(dlg, IDC_PATH, ReplaceExtension(GetText(dlg, IDC_PATH), FormatExtension(f)).c_str());
    UpdateFormatUi(dlg, st);
}

// 改了宽（或高）且保持比例时，按原图比例算出另一边
void SyncAspect(HWND dlg, DialogState* st, bool fromWidth) {
    if (st->updating || IsDlgButtonChecked(dlg, IDC_LOCK) != BST_CHECKED) return;
    const double ratio = double(st->input->height) / st->input->width;
    BOOL ok = FALSE;
    const int v = int(GetDlgItemInt(dlg, fromWidth ? IDC_WIDTH : IDC_HEIGHT, &ok, FALSE));
    if (!ok || v <= 0) return;
    const int other = std::max(1, int(std::lround(fromWidth ? v * ratio : v / ratio)));
    SetIntSilently(dlg, st, fromWidth ? IDC_HEIGHT : IDC_WIDTH, other);
}

void Browse(HWND dlg, DialogState* st) {
    ComPtr<IFileSaveDialog> fd;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&fd)))) return;
    static const COMDLG_FILTERSPEC types[] = {
        {L"JPEG (*.jpg)", L"*.jpg;*.jpeg"}, {L"PNG (*.png)", L"*.png"},       {L"WebP (*.webp)", L"*.webp"},
        {L"AVIF (*.avif)", L"*.avif"},      {L"JPEG XL (*.jxl)", L"*.jxl"},   {L"BMP (*.bmp)", L"*.bmp"},
        {L"TIFF (*.tif)", L"*.tif;*.tiff"}, {L"GIF (*.gif)", L"*.gif"},
    };
    fd->SetFileTypes(UINT(std::size(types)), types);
    fd->SetFileTypeIndex(UINT(FormatIndex(st->format) + 1));
    fd->SetDefaultExtension(FormatExtension(st->format));
    fd->SetTitle(L"另存为");
    DWORD options = 0;
    fd->GetOptions(&options);
    fd->SetOptions(options | FOS_OVERWRITEPROMPT | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    const std::wstring current = GetText(dlg, IDC_PATH);
    const size_t slash = current.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        ComPtr<IShellItem> folder;
        if (SUCCEEDED(SHCreateItemFromParsingName(current.substr(0, slash).c_str(), nullptr, IID_PPV_ARGS(&folder)))) {
            fd->SetFolder(folder.Get());
        }
        fd->SetFileName(current.substr(slash + 1).c_str());
    }
    ComPtr<IShellItem> result;
    PWSTR chosen = nullptr;
    if (FAILED(fd->Show(dlg)) || FAILED(fd->GetResult(&result)) ||
        FAILED(result->GetDisplayName(SIGDN_FILESYSPATH, &chosen))) {
        return;
    }
    std::wstring path = chosen;
    CoTaskMemFree(chosen);
    // 格式以文件名的扩展名为准（用户可能直接输入了 .png），否则用所选的文件类型
    ImageFormat f = FormatFromExtension(ExtensionOf(path));
    if (f == ImageFormat::Unknown) {
        UINT index = 1;
        fd->GetFileTypeIndex(&index);
        f = kFormats[std::clamp<UINT>(index, 1, UINT(std::size(kFormats))) - 1];
        path = ReplaceExtension(path, FormatExtension(f));
    }
    RememberQuality(dlg, st);
    SetDlgItemTextW(dlg, IDC_PATH, path.c_str());
    SetFormat(dlg, st, f, false);
    st->confirmedPath = path;  // 覆盖已在保存对话框中确认过
}

bool Finish(HWND dlg, DialogState* st) {
    std::wstring path = GetText(dlg, IDC_PATH);
    path.erase(0, path.find_first_not_of(L" \t"));
    path.erase(path.find_last_not_of(L" \t") + 1);
    if (path.empty()) {
        MessageBoxW(dlg, L"请输入要保存的文件名。", L"另存为", MB_ICONINFORMATION);
        return false;
    }
    // 只写了文件名时，保存到原图所在的文件夹
    if (path.find_first_of(L"\\/") == std::wstring::npos) {
        const std::wstring& src = st->input->sourcePath;
        path = src.substr(0, src.find_last_of(L"\\/") + 1) + path;
    }
    // 扩展名与格式不符时改成该格式的扩展名
    if (FormatFromExtension(ExtensionOf(path)) != st->format) path = ReplaceExtension(path, FormatExtension(st->format));

    BOOL okW = FALSE, okH = FALSE;
    const UINT w = GetDlgItemInt(dlg, IDC_WIDTH, &okW, FALSE), h = GetDlgItemInt(dlg, IDC_HEIGHT, &okH, FALSE);
    if (!okW || !okH || w == 0 || h == 0 || w > 65535 || h > 65535 || uint64_t(w) * h > kMaxDecodePixels) {
        MessageBoxW(dlg, L"尺寸无效：宽和高须在 1–65535 之间，且总像素不超过 4 亿。", L"另存为", MB_ICONINFORMATION);
        return false;
    }
    if (FileExists(path) && _wcsicmp(path.c_str(), st->confirmedPath.c_str()) != 0) {
        const bool isSource = _wcsicmp(path.c_str(), st->input->sourcePath.c_str()) == 0;
        const std::wstring msg = L"“" + path.substr(path.find_last_of(L"\\/") + 1) + L"”已存在" +
                                 (isSource ? L"（就是当前正在查看的图片）" : L"") + L"，要覆盖吗？";
        if (MessageBoxW(dlg, msg.c_str(), L"另存为", MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES) return false;
    }

    RememberQuality(dlg, st);
    g_memory.used = true;
    g_memory.format = st->format;
    g_memory.lossless = IsDlgButtonChecked(dlg, IDC_LOSSLESS) == BST_CHECKED;
    g_memory.keepExif = IsDlgButtonChecked(dlg, IDC_EXIF) == BST_CHECKED;
    g_memory.lock = IsDlgButtonChecked(dlg, IDC_LOCK) == BST_CHECKED;

    SaveRequest& r = *st->out;
    r.path = path;
    r.format = st->format;
    r.width = w;
    r.height = h;
    r.quality = std::clamp(g_memory.quality[st->format], 1, 100);
    r.pngLevel = g_memory.pngLevel;
    r.lossless = FormatSupportsLossless(st->format) && g_memory.lossless;
    r.keepExif = FormatSupportsExif(st->format) && g_memory.keepExif;
    return true;
}

INT_PTR CALLBACK DialogProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<DialogState*>(GetWindowLongPtrW(dlg, DWLP_USER));
    switch (msg) {
        case WM_INITDIALOG: {
            st = reinterpret_cast<DialogState*>(lp);
            SetWindowLongPtrW(dlg, DWLP_USER, lp);
            for (ImageFormat f : kFormats) SendDlgItemMessageW(dlg, IDC_FORMAT, CB_ADDSTRING, 0, LPARAM(FormatName(f)));
            const SaveDialogInput& in = *st->input;
            ImageFormat f = g_memory.used ? g_memory.format
                                          : CanEncode(in.sourceFormat) ? in.sourceFormat
                                          : (in.hasAlpha ? ImageFormat::Png : ImageFormat::Jpeg);
            SetDlgItemTextW(dlg, IDC_PATH, DefaultPath(in.sourcePath, f).c_str());
            SetIntSilently(dlg, st, IDC_WIDTH, int(in.width));
            SetIntSilently(dlg, st, IDC_HEIGHT, int(in.height));
            wchar_t info[96];
            swprintf_s(info, L"原始尺寸：%u × %u 像素", in.width, in.height);
            SetDlgItemTextW(dlg, IDC_ORIGINFO, info);
            CheckDlgButton(dlg, IDC_LOCK, g_memory.lock ? BST_CHECKED : BST_UNCHECKED);
            CheckDlgButton(dlg, IDC_LOSSLESS, g_memory.lossless ? BST_CHECKED : BST_UNCHECKED);
            CheckDlgButton(dlg, IDC_EXIF, g_memory.keepExif ? BST_CHECKED : BST_UNCHECKED);
            SetFormat(dlg, st, f, false);
            // 选中文件名（不含扩展名），方便直接改名
            const std::wstring path = GetText(dlg, IDC_PATH);
            const size_t start = path.find_last_of(L"\\/") + 1, dot = path.find_last_of(L'.');
            SetFocus(GetDlgItem(dlg, IDC_PATH));
            SendDlgItemMessageW(dlg, IDC_PATH, EM_SETSEL, start, dot == std::wstring::npos ? path.size() : dot);
            return FALSE;  // 已自行设置焦点
        }
        case WM_HSCROLL:
            if (st && reinterpret_cast<HWND>(lp) == GetDlgItem(dlg, IDC_QUALITY)) {
                SetIntSilently(dlg, st, IDC_QVALUE, int(SendDlgItemMessageW(dlg, IDC_QUALITY, TBM_GETPOS, 0, 0)));
            }
            return TRUE;
        case WM_COMMAND:
            if (!st) break;
            switch (LOWORD(wp)) {
                case IDC_FORMAT:
                    if (HIWORD(wp) == CBN_SELCHANGE) {
                        RememberQuality(dlg, st);
                        const int i = int(SendDlgItemMessageW(dlg, IDC_FORMAT, CB_GETCURSEL, 0, 0));
                        SetFormat(dlg, st, kFormats[std::clamp(i, 0, int(std::size(kFormats)) - 1)], true);
                    }
                    return TRUE;
                case IDC_WIDTH:
                case IDC_HEIGHT:
                    if (HIWORD(wp) == EN_CHANGE) SyncAspect(dlg, st, LOWORD(wp) == IDC_WIDTH);
                    return TRUE;
                case IDC_LOCK:
                    SyncAspect(dlg, st, true);
                    return TRUE;
                case IDC_ORIGINAL:
                    SetIntSilently(dlg, st, IDC_WIDTH, int(st->input->width));
                    SetIntSilently(dlg, st, IDC_HEIGHT, int(st->input->height));
                    return TRUE;
                case IDC_QVALUE:
                    if (HIWORD(wp) == EN_CHANGE && !st->updating) {
                        BOOL ok = FALSE;
                        const int v = int(GetDlgItemInt(dlg, IDC_QVALUE, &ok, FALSE));
                        if (ok) SendDlgItemMessageW(dlg, IDC_QUALITY, TBM_SETPOS, TRUE, v);
                    }
                    return TRUE;
                case IDC_LOSSLESS:
                    RememberQuality(dlg, st);
                    UpdateFormatUi(dlg, st);
                    return TRUE;
                case IDC_BROWSE:
                    Browse(dlg, st);
                    return TRUE;
                case IDOK:
                    if (Finish(dlg, st)) EndDialog(dlg, IDOK);
                    return TRUE;
                case IDCANCEL:
                    RememberQuality(dlg, st);
                    EndDialog(dlg, IDCANCEL);
                    return TRUE;
            }
            break;
    }
    return FALSE;
}

}  // namespace

bool ShowSaveDialog(HWND owner, const SaveDialogInput& input, SaveRequest& out) {
    static bool initialized = false;
    if (!initialized) {
        INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_BAR_CLASSES | ICC_STANDARD_CLASSES};
        InitCommonControlsEx(&icc);
        initialized = true;
    }
    if (input.width == 0 || input.height == 0) return false;
    DialogState st{&input, &out, ImageFormat::Jpeg};
    return DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_SAVE), owner, DialogProc,
                           reinterpret_cast<LPARAM>(&st)) == IDOK;
}

}  // namespace picv
