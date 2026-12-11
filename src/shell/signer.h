#pragma once
#include <windows.h>
#include <wintrust.h>
#include <softpub.h>
#include <cstring>
#include <string>
#include <vector>
#pragma comment(lib, "wintrust.lib")
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "version.lib")

namespace signer {

inline constexpr char kProfile[] = "1.3.6.1.4.1.311.97.537396867.106882147.660287068.290409589";
inline constexpr wchar_t kRoot[] = L"Microsoft Identity Verification Root Certificate Authority 2020";

inline bool HasProfile(PCCERT_CONTEXT c) {
  DWORD n = 0;
  if (!CertGetEnhancedKeyUsage(c, CERT_FIND_EXT_ONLY_ENHKEY_USAGE_FLAG, nullptr, &n) || n == 0) return false;
  std::vector<BYTE> b(n);
  auto* u = reinterpret_cast<PCERT_ENHKEY_USAGE>(b.data());
  if (!CertGetEnhancedKeyUsage(c, CERT_FIND_EXT_ONLY_ENHKEY_USAGE_FLAG, u, &n)) return false;
  for (DWORD i = 0; i < u->cUsageIdentifier; i++)
    if (strcmp(u->rgpszUsageIdentifier[i], kProfile) == 0) return true;
  return false;
}

inline bool IsRoot(PCCERT_CONTEXT c) {
  wchar_t name[256] = {};
  CertGetNameStringW(c, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, name, 256);
  return wcscmp(name, kRoot) == 0 &&
         CertCompareCertificateName(X509_ASN_ENCODING, &c->pCertInfo->Subject, &c->pCertInfo->Issuer);
}

inline bool ByStudioBlack(const wchar_t* file, bool online) {
  WINTRUST_FILE_INFO fi{};
  fi.cbStruct = sizeof fi;
  fi.pcwszFilePath = file;
  WINTRUST_DATA wd{};
  wd.cbStruct = sizeof wd;
  wd.dwUIChoice = WTD_UI_NONE;
  wd.fdwRevocationChecks = online ? WTD_REVOKE_WHOLECHAIN : WTD_REVOKE_NONE;
  wd.dwUnionChoice = WTD_CHOICE_FILE;
  wd.pFile = &fi;
  wd.dwStateAction = WTD_STATEACTION_VERIFY;
  wd.dwProvFlags = online ? WTD_REVOCATION_CHECK_CHAIN_EXCLUDE_ROOT : WTD_CACHE_ONLY_URL_RETRIEVAL;
  GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
  bool ok = WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &wd) == ERROR_SUCCESS;
  if (ok) {
    CRYPT_PROVIDER_DATA* pd = WTHelperProvDataFromStateData(wd.hWVTStateData);
    CRYPT_PROVIDER_SGNR* sg = pd ? WTHelperGetProvSignerFromChain(pd, 0, FALSE, 0) : nullptr;
    ok = sg && sg->csCertChain >= 2 && sg->pasCertChain && HasProfile(sg->pasCertChain[0].pCert) &&
         IsRoot(sg->pasCertChain[sg->csCertChain - 1].pCert);
  }
  wd.dwStateAction = WTD_STATEACTION_CLOSE;
  WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &wd);
  return ok;
}

inline bool Is(const wchar_t* file, const wchar_t* product, const std::wstring& version) {
  DWORD unused = 0, n = GetFileVersionInfoSizeW(file, &unused);
  if (!n) return false;
  std::vector<BYTE> b(n);
  if (!GetFileVersionInfoW(file, 0, n, b.data())) return false;
  wchar_t* v = nullptr;
  UINT len = 0;
  if (!VerQueryValueW(b.data(), L"\\StringFileInfo\\040904b0\\ProductName", reinterpret_cast<void**>(&v), &len) || !v ||
      wcscmp(v, product) != 0)
    return false;
  return VerQueryValueW(b.data(), L"\\StringFileInfo\\040904b0\\FileVersion", reinterpret_cast<void**>(&v), &len) && v &&
         version == v;
}

inline bool Release(const wchar_t* file, const wchar_t* product, const std::wstring& version, bool online) {
  return Is(file, product, version) && ByStudioBlack(file, online);
}

}
