// setup_jpov.c — 一键把 JPOV 自签名代码签名身份装进本机受信任存储。
//
// 行为：
//   1. 不是管理员 → ShellExecuteExW("runas") 提权重启自己（双击即可）；
//   2. 把内嵌的 DER 证书（构建时由 build_setup_jpov.sh 从 identities/<name>/*.cer
//      嵌入为 kSetupCert）加入本机（LocalMachine）的「受信任的根证书颁发机构」和
//      「受信任的发布者」两个存储；
//   3. 回读两个存储确认写入成功，MessageBoxW 报告结果。
//
// 两个存储都要装：Root 让证书链可信，TrustedPublisher 让发布者被认可。
// 重复运行是幂等的（CERT_STORE_ADD_REPLACE_EXISTING）。
#define _WIN32_WINNT 0x0600
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincrypt.h>
#include <shellapi.h>
#include <shlobj.h>

#include "setup_cert.h"

static const wchar_t kAppTitle[] = L"JPOV 身份安装";

static BOOL AddCertToSystemStore(const wchar_t* store_name, PCCERT_CONTEXT cert) {
    HCERTSTORE store = CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0,
                                     CERT_SYSTEM_STORE_LOCAL_MACHINE, store_name);
    if (store == NULL) {
        return FALSE;
    }
    BOOL ok = CertAddCertificateContextToStore(store, cert,
                                               CERT_STORE_ADD_REPLACE_EXISTING, NULL);
    CertCloseStore(store, 0);
    return ok;
}

static BOOL IsCertInSystemStore(const wchar_t* store_name, PCCERT_CONTEXT cert) {
    HCERTSTORE store = CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0,
                                     CERT_SYSTEM_STORE_LOCAL_MACHINE, store_name);
    if (store == NULL) {
        return FALSE;
    }
    PCCERT_CONTEXT found = CertFindCertificateInStore(
        store, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, 0, CERT_FIND_EXISTING, cert, NULL);
    BOOL ok = (found != NULL);
    if (found != NULL) {
        CertFreeCertificateContext(found);
    }
    CertCloseStore(store, 0);
    return ok;
}

static void ShowError(const wchar_t* text) {
    MessageBoxW(NULL, text, kAppTitle, MB_OK | MB_ICONERROR);
}

int WINAPI WinMain(HINSTANCE instance, HINSTANCE prev_instance, LPSTR cmd_line, int show) {
    (void)instance;
    (void)prev_instance;
    (void)cmd_line;
    (void)show;

    wchar_t self_path[MAX_PATH];
    DWORD path_len = GetModuleFileNameW(NULL, self_path, MAX_PATH);
    if (path_len == 0 || path_len >= MAX_PATH) {
        ShowError(L"无法取得 setup_jpov.exe 的路径。");
        return 1;
    }

    // 写 LocalMachine 证书存储需要管理员权限：没有就带 runas 重新启动自己。
    if (!IsUserAnAdmin()) {
        SHELLEXECUTEINFOW exec_info;
        ZeroMemory(&exec_info, sizeof(exec_info));
        exec_info.cbSize = sizeof(exec_info);
        exec_info.lpVerb = L"runas";
        exec_info.lpFile = self_path;
        exec_info.nShow = SW_SHOWNORMAL;
        if (ShellExecuteExW(&exec_info)) {
            return 0;
        }
        if (GetLastError() == ERROR_CANCELLED) {
            return 0;  // 用户取消了 UAC，不算错误
        }
        ShowError(L"无法以管理员身份重新启动。\n\n安装 JPOV 身份需要管理员权限（写入本机受信任证书存储）。");
        return 1;
    }

    PCCERT_CONTEXT cert = CertCreateCertificateContext(
        X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, kSetupCert, kSetupCert_len);
    if (cert == NULL) {
        ShowError(L"内嵌的 JPOV 证书无法解析。");
        return 1;
    }

    DWORD error_code = 0;
    if (!AddCertToSystemStore(L"Root", cert)) {
        error_code = GetLastError();
    } else if (!AddCertToSystemStore(L"TrustedPublisher", cert)) {
        error_code = GetLastError();
    } else if (!IsCertInSystemStore(L"Root", cert) ||
               !IsCertInSystemStore(L"TrustedPublisher", cert)) {
        error_code = GetLastError();
        if (error_code == 0) {
            error_code = ERROR_INVALID_DATA;
        }
    }
    CertFreeCertificateContext(cert);

    wchar_t message[512];
    if (error_code == 0) {
        wsprintfW(message,
                  L"JPOV 身份已安装。\n\n"
                  L"这台电脑现在信任发布者「JPOV」：之后由 JPOV 签名的 exe，"
                  L"UAC 会显示已验证的发布者 JPOV（不再是未知发布者）。\n\n"
                  L"注意：安装之前，本程序自己第一次弹出的 UAC 窗口仍会显示未知发布者，"
                  L"这是正常的。");
        MessageBoxW(NULL, message, kAppTitle, MB_OK | MB_ICONINFORMATION);
        return 0;
    }
    wsprintfW(message,
              L"安装失败（错误码 %lu）。\n\n"
              L"请以管理员身份重试；若仍失败，检查系统证书存储是否被策略锁定。",
              (unsigned long)error_code);
    MessageBoxW(NULL, message, kAppTitle, MB_OK | MB_ICONERROR);
    return 1;
}
