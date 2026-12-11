#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <emmintrin.h>
#include <intrin.h>
#include <winioctl.h>
#include <psapi.h>
#include <sddl.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <execution>
#include <fstream>
#include <numeric>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "advapi32.lib")

namespace {

std::string Utf8(const wchar_t* s, int n) {
  if (n <= 0) return {};
  int len = WideCharToMultiByte(CP_UTF8, 0, s, n, nullptr, 0, nullptr, nullptr);
  std::string out(len, '\0');
  WideCharToMultiByte(CP_UTF8, 0, s, n, out.data(), len, nullptr, nullptr);
  return out;
}
std::string Utf8(const std::wstring& s) { return Utf8(s.data(), (int)s.size()); }

std::wstring Wide(const std::string& s) {
  if (s.empty()) return {};
  int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
  std::wstring out(len, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), out.data(), len);
  return out;
}

struct FoldTable {
  unsigned char t[256];
  FoldTable() { for (int i = 0; i < 256; ++i) t[i] = (unsigned char)((i >= 'A' && i <= 'Z') ? i + 32 : i); }
} const kFold;
inline unsigned char Fold(char c) { return kFold.t[(unsigned char)c]; }

std::string FoldStr(const std::string& s) {
  std::string out(s);
  for (char& c : out) c = (char)Fold(c);
  return out;
}

constexpr uint8_t kUsed = 1, kDir = 2, kHidden = 4, kSystem = 8;
constexpr uint32_t kRootRecord = 5;

constexpr uint32_t kMaxRecords = 1u << 28;
struct Entry {
  uint32_t pf = 0;
  uint32_t nameOff = 0;
  uint32_t mask = 0;
  uint32_t parent() const { return pf & (kMaxRecords - 1); }
  uint8_t flags() const { return (uint8_t)(pf >> 28); }
  void Set(uint32_t parent, uint8_t flags) { pf = (parent & (kMaxRecords - 1)) | ((uint32_t)flags << 28); }
};
static_assert(sizeof(Entry) == 12, "Entry is packed into 12 bytes");

inline uint32_t NameLen(const char* nm) {
  uint8_t b = (uint8_t)nm[-1];
  if (b < 255) return b;
  uint16_t l;
  memcpy(&l, nm - 3, 2);
  return l;
}
inline size_t StoredSize(size_t n) { return n + (n >= 255 ? 4 : 2); }

inline uint32_t CharBit(unsigned char c) {
  if (c >= 'A' && c <= 'Z') c += 32;
  if (c >= 'a' && c <= 'z') return 1u << (c - 'a');
  if (c >= '0' && c <= '9') return 1u << 26;
  if (c == '.') return 1u << 27;
  if (c == '_' || c == '-' || c == ' ') return 1u << 28;
  if (c >= 0x80) return 1u << 29;
  return 1u << 30;
}
uint32_t CharMask(const char* s, size_t n) {
  uint32_t m = 0;
  for (size_t i = 0; i < n; ++i) m |= CharBit((unsigned char)s[i]);
  return m;
}

struct Volume {
  wchar_t letter = 0;
  HANDLE h = INVALID_HANDLE_VALUE;
  uint64_t journalId = 0;
  USN nextUsn = 0;
  std::vector<Entry> entries;
  std::vector<char> names;
  size_t garbage = 0;
  uint32_t live = 0;
  double scanMs = 0;
  std::vector<uint32_t> intern;
  SRWLOCK lock = SRWLOCK_INIT;
};

uint32_t HashName(const char* p, size_t n) {
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < n; ++i) h = (h ^ (unsigned char)p[i]) * 16777619u;
  return h;
}

void InternBegin(Volume& v, size_t expected) {
  size_t cap = 1 << 16;
  while (cap < expected * 2) cap <<= 1;
  v.intern.assign(cap, 0);
}
void InternEnd(Volume& v) { std::vector<uint32_t>().swap(v.intern); }

uint32_t StoreName(Volume& v, const char* p, size_t n) {
  size_t free = SIZE_MAX;
  if (!v.intern.empty()) {
    size_t mask = v.intern.size() - 1;
    for (size_t i = HashName(p, n) & mask;; i = (i + 1) & mask) {
      uint32_t slot = v.intern[i];
      if (!slot) {
        free = i;
        break;
      }
      const char* q = v.names.data() + slot - 1;
      if (memcmp(q, p, n) == 0 && q[n] == '\0') return slot - 1;
    }
  }
  if (v.names.capacity() < v.names.size() + n + 4) v.names.reserve(v.names.size() + n + 4 + std::max<size_t>(v.names.size() / 32, 256 << 10));
  if (n >= 255) {
    uint16_t l = (uint16_t)n;
    v.names.insert(v.names.end(), (const char*)&l, (const char*)&l + 2);
    v.names.push_back((char)-1);
  } else {
    v.names.push_back((char)n);
  }
  uint32_t off = (uint32_t)v.names.size();
  v.names.insert(v.names.end(), p, p + n);
  v.names.push_back('\0');
  if (free != SIZE_MAX) v.intern[free] = off + 1;
  return off;
}

inline uint32_t Record(DWORDLONG frn) { return (uint32_t)(frn & 0xFFFFFFFFFFFFull); }

void Put(Volume& v, DWORDLONG frn, DWORDLONG parentFrn, const wchar_t* name, int nchars, DWORD attrs) {
  uint32_t rec = Record(frn);
  if (rec >= kMaxRecords) return;
  if (rec >= v.entries.size()) {
    size_t n = (size_t)rec + 1 + std::min<size_t>(rec / 64, 1 << 16);
    v.entries.reserve(n);
    v.entries.resize(n);
  }
  Entry& e = v.entries[rec];
  uint8_t flags = kUsed | ((attrs & FILE_ATTRIBUTE_DIRECTORY) ? kDir : 0) |
                  ((attrs & FILE_ATTRIBUTE_HIDDEN) ? kHidden : 0) | ((attrs & FILE_ATTRIBUTE_SYSTEM) ? kSystem : 0);
  std::string u = Utf8(name, nchars);
  if (u.size() > 0xFFFF) u.resize(0xFFFF);
  if (e.flags() & kUsed) {
    const uint32_t len = NameLen(&v.names[e.nameOff]);
    if (len == u.size() && memcmp(&v.names[e.nameOff], u.data(), u.size()) == 0) {
      e.Set(Record(parentFrn), flags);
      return;
    }
    v.garbage += StoredSize(len);
  } else {
    v.live++;
  }
  e.nameOff = StoreName(v, u.data(), u.size());
  e.mask = CharMask(u.data(), u.size());
  e.Set(Record(parentFrn), flags);
}

void Remove(Volume& v, DWORDLONG frn) {
  uint32_t rec = Record(frn);
  if (rec >= v.entries.size() || !(v.entries[rec].flags() & kUsed)) return;
  v.garbage += StoredSize(NameLen(&v.names[v.entries[rec].nameOff]));
  v.entries[rec].Set(v.entries[rec].parent(), 0);
  v.live--;
}

void Compact(Volume& v) {
  std::vector<char> old;
  old.swap(v.names);
  v.names.reserve(old.size() - std::min(old.size(), v.garbage) + 4096);
  InternBegin(v, v.live);
  for (Entry& e : v.entries)
    if (e.flags() & kUsed) e.nameOff = StoreName(v, old.data() + e.nameOff, NameLen(old.data() + e.nameOff));
  InternEnd(v);
  v.names.shrink_to_fit();
  v.garbage = 0;
}

bool OpenVolume(Volume& v) {
  wchar_t path[] = L"\\\\.\\X:";
  path[4] = v.letter;
  v.h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
  return v.h != INVALID_HANDLE_VALUE;
}

bool QueryJournal(Volume& v, USN_JOURNAL_DATA_V0& jd) {
  DWORD got = 0;
  if (DeviceIoControl(v.h, FSCTL_QUERY_USN_JOURNAL, nullptr, 0, &jd, sizeof jd, &got, nullptr)) return true;
  DWORD err = GetLastError();
  if (err != ERROR_JOURNAL_NOT_ACTIVE && err != ERROR_JOURNAL_DELETE_IN_PROGRESS) return false;
  CREATE_USN_JOURNAL_DATA create{32ull << 20, 8ull << 20};
  if (!DeviceIoControl(v.h, FSCTL_CREATE_USN_JOURNAL, &create, sizeof create, nullptr, 0, &got, nullptr)) return false;
  return DeviceIoControl(v.h, FSCTL_QUERY_USN_JOURNAL, nullptr, 0, &jd, sizeof jd, &got, nullptr) != 0;
}

bool Scan(Volume& v) {
  LARGE_INTEGER f, t0, t1;
  QueryPerformanceFrequency(&f);
  QueryPerformanceCounter(&t0);
  USN_JOURNAL_DATA_V0 jd{};
  if (!QueryJournal(v, jd)) return false;
  v.journalId = jd.UsnJournalID;
  v.nextUsn = jd.NextUsn;
  v.entries.clear();
  v.names.clear();
  v.garbage = 0;
  v.live = 0;

  NTFS_VOLUME_DATA_BUFFER nv{};
  DWORD got = 0;
  if (DeviceIoControl(v.h, FSCTL_GET_NTFS_VOLUME_DATA, nullptr, 0, &nv, sizeof nv, &got, nullptr) && nv.BytesPerFileRecordSegment) {
    size_t records = (size_t)(nv.MftValidDataLength.QuadPart / nv.BytesPerFileRecordSegment);
    v.entries.resize(records);
    v.names.reserve(records * 12);
  }
  InternBegin(v, v.entries.size() ? v.entries.size() : (1u << 21));

  MFT_ENUM_DATA_V0 med{0, 0, jd.NextUsn};
  std::vector<BYTE> buf(1 << 20);
  while (DeviceIoControl(v.h, FSCTL_ENUM_USN_DATA, &med, sizeof med, buf.data(), (DWORD)buf.size(), &got, nullptr)) {
    if (got <= sizeof(USN)) break;
    for (BYTE* p = buf.data() + sizeof(USN); p < buf.data() + got;) {
      auto* r = (USN_RECORD_V2*)p;
      if (r->RecordLength == 0) break;
      if (r->MajorVersion == 2)
        Put(v, r->FileReferenceNumber, r->ParentFileReferenceNumber, (wchar_t*)(p + r->FileNameOffset),
            r->FileNameLength / 2, r->FileAttributes);
      p += r->RecordLength;
    }
    med.StartFileReferenceNumber = *(DWORDLONG*)buf.data();
  }
  InternEnd(v);
  v.names.shrink_to_fit();
  QueryPerformanceCounter(&t1);
  v.scanMs = 1000.0 * (t1.QuadPart - t0.QuadPart) / f.QuadPart;
  return GetLastError() == ERROR_HANDLE_EOF || got > 0;
}

void Follow(Volume* v) {
  std::vector<BYTE> buf(64 * 1024);
  for (;;) {
    READ_USN_JOURNAL_DATA_V0 rd{};
    rd.StartUsn = v->nextUsn;
    rd.ReasonMask = USN_REASON_FILE_CREATE | USN_REASON_FILE_DELETE | USN_REASON_RENAME_NEW_NAME | USN_REASON_BASIC_INFO_CHANGE;
    rd.BytesToWaitFor = 1;
    rd.UsnJournalID = v->journalId;
    DWORD got = 0;
    if (!DeviceIoControl(v->h, FSCTL_READ_USN_JOURNAL, &rd, sizeof rd, buf.data(), (DWORD)buf.size(), &got, nullptr)) {
      DWORD err = GetLastError();
      if (err == ERROR_JOURNAL_ENTRY_DELETED || err == ERROR_JOURNAL_NOT_ACTIVE || err == ERROR_JOURNAL_DELETE_IN_PROGRESS) {
        AcquireSRWLockExclusive(&v->lock);
        Scan(*v);
        ReleaseSRWLockExclusive(&v->lock);
        continue;
      }
      Sleep(5000);
      continue;
    }
    if (got < sizeof(USN)) continue;
    AcquireSRWLockExclusive(&v->lock);
    for (BYTE* p = buf.data() + sizeof(USN); p < buf.data() + got;) {
      auto* r = (USN_RECORD_V2*)p;
      if (r->RecordLength == 0) break;
      if (r->MajorVersion == 2) {
        if (r->Reason & USN_REASON_FILE_DELETE) Remove(*v, r->FileReferenceNumber);
        else Put(*v, r->FileReferenceNumber, r->ParentFileReferenceNumber, (wchar_t*)(p + r->FileNameOffset),
                 r->FileNameLength / 2, r->FileAttributes);
      }
      p += r->RecordLength;
    }
    v->nextUsn = *(USN*)buf.data();
    if (v->garbage > (8u << 20) && v->garbage > v->names.size() / 4) Compact(*v);
    ReleaseSRWLockExclusive(&v->lock);
  }
}

std::vector<Volume*> OpenAllVolumes() {
  std::vector<Volume*> out;
  DWORD mask = GetLogicalDrives();
  for (int i = 0; i < 26; ++i) {
    if (!(mask & (1u << i))) continue;
    wchar_t root[] = L"X:\\";
    root[0] = (wchar_t)(L'A' + i);
    if (GetDriveTypeW(root) != DRIVE_FIXED) continue;
    wchar_t fs[32] = {};
    if (!GetVolumeInformationW(root, nullptr, 0, nullptr, nullptr, nullptr, fs, 32) || wcscmp(fs, L"NTFS") != 0) continue;
    auto* v = new Volume;
    v->letter = root[0];
    if (OpenVolume(*v)) out.push_back(v);
    else delete v;
  }
  return out;
}

struct Hit {
  int score;
  uint16_t vol;
  uint32_t rec;
};

inline __m128i Load16(const char* p, int avail) {
  if (avail >= 16) return _mm_loadu_si128((const __m128i*)p);
  alignas(16) char b[16] = {};
  if (avail > 0) memcpy(b, p, avail);
  return _mm_load_si128((const __m128i*)b);
}

int FindFolded(const char* name, int len, const std::string& q) {
  const int qlen = (int)q.size(), last = len - qlen;
  if (last < 0) return -1;
  const __m128i lowerBit = _mm_set1_epi8(0x20);
  const __m128i f = _mm_set1_epi8((char)(q[0] | 0x20)), l = _mm_set1_epi8((char)(q[qlen - 1] | 0x20));
  for (int i = 0; i <= last; i += 16) {
    __m128i a = _mm_or_si128(Load16(name + i, len - i), lowerBit);
    __m128i b = _mm_or_si128(Load16(name + i + qlen - 1, len - i - qlen + 1), lowerBit);
    unsigned m = (unsigned)_mm_movemask_epi8(_mm_and_si128(_mm_cmpeq_epi8(a, f), _mm_cmpeq_epi8(b, l)));
    if (last - i < 15) m &= (1u << (last - i + 1)) - 1;
    while (m) {
      unsigned long bit;
      _BitScanForward(&bit, m);
      m &= m - 1;
      int p = i + (int)bit, k = 0;
      while (k < qlen && Fold(name[p + k]) == (unsigned char)q[k]) ++k;
      if (k == qlen) return p;
    }
  }
  return -1;
}

int ScoreName(const char* name, int len, const std::string& q) {
  const int qlen = (int)q.size();
  const int i = FindFolded(name, len, q);
  if (i < 0) return -1;
  int s;
  if (i == 0 && qlen == len) s = 1000;
  else if (i == 0 && name[qlen] == '.') s = 950;
  else if (i == 0) s = 800;
  else {
    char a = name[i - 1], b = name[i];
    bool word = strchr(" _-.()[]{}+,", a) != nullptr || (a >= 'a' && a <= 'z' && b >= 'A' && b <= 'Z');
    s = word ? 600 : 400;
  }
  return s - std::min(len, 120);
}

bool IsNoisyFolder(const char* n, int len) {
  static const char* kNoisy[] = {"node_modules", ".git", "$recycle.bin", "winsxs", "__pycache__", ".vs", "temp", "tmp",
                                 "cache", "obj", ".cache", "packages", "installer", "servicing", "$windows.~ws"};
  for (const char* k : kNoisy) {
    int kl = (int)strlen(k);
    if (kl != len) continue;
    int i = 0;
    while (i < len && Fold(n[i]) == (unsigned char)k[i]) ++i;
    if (i == len) return true;
  }
  return false;
}

std::string PathOf(const Volume& v, uint32_t rec, int* penalty) {
  std::vector<uint32_t> chain;
  for (uint32_t r = rec; r != kRootRecord && r < v.entries.size() && (v.entries[r].flags() & kUsed) && chain.size() < 256;) {
    chain.push_back(r);
    uint32_t p = v.entries[r].parent();
    if (p == r) break;
    r = p;
  }
  std::string path(1, (char)v.letter);
  path += ":";
  int pen = 0;
  for (size_t i = chain.size(); i-- > 0;) {
    const Entry& e = v.entries[chain[i]];
    const char* n = &v.names[e.nameOff];
    const int len = (int)NameLen(n);
    path += "\\";
    path.append(n, len);
    if (i > 0) {
      if (IsNoisyFolder(n, len)) pen += 300;
      if (i == chain.size() - 1 && len == 7 && _strnicmp(n, "Windows", 7) == 0) pen += 300;
      if (len == 7 && _strnicmp(n, "AppData", 7) == 0) pen += 150;
      if (e.flags() & (kHidden | kSystem)) pen += 100;
    }
  }
  if (penalty) *penalty = pen + (int)chain.size() * 4;
  return path;
}

struct Result {
  std::string path;
  int score;
  bool dir;
};

struct SearchCache {
  std::string q;
  std::vector<Hit> hits;
  bool complete = false;
};
double NowMsEarly() {
  static LARGE_INTEGER f = [] { LARGE_INTEGER x; QueryPerformanceFrequency(&x); return x; }();
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return 1000.0 * t.QuadPart / f.QuadPart;
}
struct SearchProfile { double scan = 0, post = 0; size_t hits = 0, threads = 0; bool cached = false; };
thread_local SearchProfile g_prof;
constexpr size_t kChunkHitCap = 1 << 16;

std::vector<Result> Search(std::vector<Volume*>& vols, const std::string& query, size_t want, SearchCache* cache = nullptr) {
  std::string q = FoldStr(query);
  while (!q.empty() && q.back() == ' ') q.pop_back();
  while (!q.empty() && q.front() == ' ') q.erase(q.begin());
  if (q.empty()) return {};
  std::vector<std::string> terms;
  for (size_t i = 0; i < q.size() && terms.size() < 8;) {
    size_t j = q.find(' ', i);
    if (j == std::string::npos) j = q.size();
    if (j > i) terms.push_back(q.substr(i, j - i));
    i = j + 1;
  }
  std::vector<uint32_t> tmasks;
  for (const std::string& t : terms) tmasks.push_back(CharMask(t.data(), t.size()));
  auto better = [](const Hit& a, const Hit& b) { return a.score > b.score; };
  auto scoreOne = [&](const Volume& v, uint32_t r, int& s) {
    const Entry& e = v.entries[r];
    if (!(e.flags() & kUsed)) return false;
    const char* names = v.names.data();
    const char* nm = names + e.nameOff;
    if (q.size() == 1) {
      if (Fold(nm[0]) != (unsigned char)q[0]) return false;
      const int len = (int)NameLen(nm);
      s = (len == 1 ? 1000 : 800) - std::min<int>(len, 120);
    } else {
      int best = -1, len = -1;
      uint32_t unmatched = 0;
      for (size_t t = 0; t < terms.size(); ++t) {
        int ts = -1;
        if ((e.mask & tmasks[t]) == tmasks[t]) {
          if (len < 0) len = (int)NameLen(nm);
          ts = ScoreName(nm, len, terms[t]);
        }
        if (ts >= 0) best = std::max(best, ts);
        else unmatched |= 1u << t;
      }
      if (best < 0) return false;
      if (unmatched) {
        uint32_t a = e.parent();
        for (int depth = 0; unmatched && a != kRootRecord && a < v.entries.size() && (v.entries[a].flags() & kUsed) && depth < 64; ++depth) {
          const Entry& f = v.entries[a];
          for (size_t t = 0; t < terms.size(); ++t)
            if ((unmatched & (1u << t)) && (f.mask & tmasks[t]) == tmasks[t] && ScoreName(names + f.nameOff, (int)NameLen(names + f.nameOff), terms[t]) >= 0)
              unmatched &= ~(1u << t);
          if (f.parent() == a) break;
          a = f.parent();
        }
        if (unmatched) return false;
        best -= 100;
      }
      s = best;
    }
    if (e.flags() & (kHidden | kSystem)) s -= 150;
    return true;
  };

  const size_t keep = want * 8;
  std::vector<Hit> all;
  bool complete = true;
  g_prof = {};
  double tScan = NowMsEarly();
  for (Volume* v : vols) AcquireSRWLockShared(&v->lock);
  if (cache && cache->complete && !cache->q.empty() && q.size() >= cache->q.size() && q.compare(0, cache->q.size(), cache->q) == 0) {
    const std::vector<Hit>& prev = cache->hits;
    const size_t chunk = 1 << 14, n = (prev.size() + chunk - 1) / chunk;
    std::vector<std::vector<Hit>> parts(n);
    std::vector<size_t> idx(n);
    std::iota(idx.begin(), idx.end(), 0);
    auto filter = [&](size_t c) {
      for (size_t i = c * chunk, e = std::min(prev.size(), i + chunk); i < e; ++i) {
        const Hit& h = prev[i];
        int sc;
        if (h.vol < vols.size() && h.rec < vols[h.vol]->entries.size() && scoreOne(*vols[h.vol], h.rec, sc)) parts[c].push_back({sc, h.vol, h.rec});
      }
    };
    if (n > 1) std::for_each(std::execution::par, idx.begin(), idx.end(), filter);
    else if (n == 1) filter(0);
    for (auto& p : parts) all.insert(all.end(), p.begin(), p.end());
  } else {
    struct Task { uint16_t vol; size_t from, to; };
    std::vector<Task> tasks;
    const size_t chunk = 1 << 16;
    for (size_t vi = 0; vi < vols.size(); ++vi)
      for (size_t r = 0, n = vols[vi]->entries.size(); r < n; r += chunk) tasks.push_back({(uint16_t)vi, r, std::min(n, r + chunk)});
    std::vector<std::vector<Hit>> parts(tasks.size());
    std::vector<char> truncated(tasks.size(), 0);
    std::vector<size_t> idx(tasks.size());
    std::iota(idx.begin(), idx.end(), 0);
    std::vector<DWORD> tids(tasks.size());
    std::for_each(std::execution::par, idx.begin(), idx.end(), [&](size_t t) {
      tids[t] = GetCurrentThreadId();
      const Task& task = tasks[t];
      const Volume& v = *vols[task.vol];
      auto& out = parts[t];
      for (size_t r = task.from; r < task.to; ++r) {
        int s;
        if (!scoreOne(v, (uint32_t)r, s)) continue;
        out.push_back({s, task.vol, (uint32_t)r});
        if (out.size() > kChunkHitCap) {
          std::nth_element(out.begin(), out.begin() + keep, out.end(), better);
          out.resize(keep);
          truncated[t] = 1;
        }
      }
    });
    std::sort(tids.begin(), tids.end());
    g_prof.threads = std::unique(tids.begin(), tids.end()) - tids.begin();
    for (auto& p : parts) all.insert(all.end(), p.begin(), p.end());
    for (char t : truncated) if (t) complete = false;
  }
  for (Volume* v : vols) ReleaseSRWLockShared(&v->lock);
  { size_t th = g_prof.threads; g_prof.scan = NowMsEarly() - tScan; g_prof.threads = th; }
  g_prof.hits = all.size();
  g_prof.cached = cache && cache->complete && !cache->q.empty() && cache->q.size() <= q.size();
  double tPost = NowMsEarly();
  const size_t top = std::min(keep, all.size());
  if (all.size() > keep) std::nth_element(all.begin(), all.begin() + keep, all.end(), better);
  std::vector<Hit> best(all.begin(), all.begin() + top);
  if (cache) {
    if (q.size() == 1) complete = false;
    cache->q = q;
    cache->complete = complete;
    if (complete) cache->hits = std::move(all); else cache->hits.clear();
  }
  std::vector<Result> out;
  out.reserve(best.size());
  for (const Hit& h : best) {
    Volume& v = *vols[h.vol];
    AcquireSRWLockShared(&v.lock);
    if (h.rec < v.entries.size() && (v.entries[h.rec].flags() & kUsed)) {
      int pen = 0;
      std::string p = PathOf(v, h.rec, &pen);
      out.push_back({std::move(p), h.score - pen, (v.entries[h.rec].flags() & kDir) != 0});
    }
    ReleaseSRWLockShared(&v.lock);
  }
  std::sort(out.begin(), out.end(), [](const Result& a, const Result& b) { return a.score > b.score; });
  if (out.size() > want) out.resize(want);
  g_prof.post = NowMsEarly() - tPost;
  return out;
}

double NowMs() {
  static LARGE_INTEGER f = [] { LARGE_INTEGER x; QueryPerformanceFrequency(&x); return x; }();
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return 1000.0 * t.QuadPart / f.QuadPart;
}

std::string JsonStr(const std::string& s) {
  std::string o = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if ((unsigned char)c < 0x20) { char b[8]; sprintf_s(b, "\\u%04x", c); o += b; }
    else o += c;
  }
  return o + "\"";
}

int Bench(const wchar_t* targetsPath, const wchar_t* outPath) {
  std::string json = "{\n";
  double t0 = NowMs();
  std::vector<Volume*> vols = OpenAllVolumes();
  if (vols.empty()) {
    std::ofstream(outPath) << "{\"error\":\"no NTFS volume could be opened; this needs admin\"}\n";
    return 1;
  }
  json += "  \"volumes\": [\n";
  size_t files = 0, entryBytes = 0, nameBytes = 0;
  for (size_t i = 0; i < vols.size(); ++i) {
    Volume& v = *vols[i];
    bool ok = Scan(v);
    files += v.live;
    entryBytes += v.entries.capacity() * sizeof(Entry);
    nameBytes += v.names.capacity();
    char line[256];
    sprintf_s(line, "    {\"drive\":\"%c:\",\"ok\":%s,\"files\":%u,\"scanMs\":%.0f,\"entriesMB\":%.1f,\"namesMB\":%.1f}%s\n",
              (char)v.letter, ok ? "true" : "false", v.live, v.scanMs, v.entries.capacity() * (double)sizeof(Entry) / 1048576,
              v.names.capacity() / 1048576.0, i + 1 < vols.size() ? "," : "");
    json += line;
  }
  json += "  ],\n";
  double indexMs = NowMs() - t0;

  PROCESS_MEMORY_COUNTERS_EX pm{};
  pm.cb = sizeof pm;
  GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pm, sizeof pm);
  char line[512];
  sprintf_s(line, "  \"files\": %zu,\n  \"indexMs\": %.0f,\n  \"dataMB\": %.1f,\n  \"privateMB\": %.1f,\n  \"mbPerMillionFiles\": %.1f,\n",
            files, indexMs, (entryBytes + nameBytes) / 1048576.0, pm.PrivateUsage / 1048576.0,
            files ? pm.PrivateUsage / 1048576.0 / (files / 1e6) : 0.0);
  json += line;

  Search(vols, "warmup", 20);

  std::wifstream tf(targetsPath);
  std::vector<std::string> targets;
  for (std::wstring l; std::getline(tf, l);) {
    while (!l.empty() && (l.back() == L'\r' || l.back() == L' ')) l.pop_back();
    if (!l.empty() && l[0] != L'#') targets.push_back(Utf8(l));
  }
  int found = 0, top1 = 0;
  std::vector<double> full, keys, firstKeys;
  struct Slow { double ms, scan, post; size_t hits, threads; bool cached; std::string q; };
  std::vector<Slow> slow;
  json += "  \"targets\": [\n";
  for (size_t i = 0; i < targets.size(); ++i) {
    const std::string& t = targets[i];
    std::string name = t.substr(t.find_last_of('\\') + 1);
    double a = NowMs();
    auto res = Search(vols, name, 20);
    double ms = NowMs() - a;
    full.push_back(ms);
    int rank = 0;
    for (size_t k = 0; k < res.size(); ++k)
      if (_stricmp(res[k].path.c_str(), t.c_str()) == 0) { rank = (int)k + 1; break; }
    if (rank) found++;
    if (rank == 1) top1++;
    SearchCache typing;
    for (size_t k = 1; k <= name.size(); ++k) {
      double b = NowMs();
      Search(vols, name.substr(0, k), 20, &typing);
      keys.push_back(NowMs() - b);
      if (k == 1) firstKeys.push_back(keys.back());
      slow.push_back({keys.back(), g_prof.scan, g_prof.post, g_prof.hits, g_prof.threads, g_prof.cached, name.substr(0, k)});
    }
    sprintf_s(line, "    {\"name\":%s,\"rank\":%d,\"ms\":%.2f,\"top\":%s}%s\n", JsonStr(name).c_str(), rank, ms,
              JsonStr(res.empty() ? "" : res[0].path).c_str(), i + 1 < targets.size() ? "," : "");
    json += line;
  }
  json += "  ],\n";
  std::sort(slow.begin(), slow.end(), [](const Slow& a, const Slow& b) { return a.ms > b.ms; });
  json += "  \"slowestKeys\": [\n";
  for (size_t i = 0; i < slow.size() && i < 12; ++i) {
    sprintf_s(line, "    {\"q\":%s,\"ms\":%.2f,\"scan\":%.2f,\"post\":%.2f,\"hits\":%zu,\"threads\":%zu,\"cached\":%s}%s\n", JsonStr(slow[i].q).c_str(), slow[i].ms,
              slow[i].scan, slow[i].post, slow[i].hits, slow[i].threads, slow[i].cached ? "true" : "false", i + 1 < std::min<size_t>(slow.size(), 12) ? "," : "");
    json += line;
  }
  json += "  ],\n";
  auto avg = [](const std::vector<double>& x) { return x.empty() ? 0.0 : std::accumulate(x.begin(), x.end(), 0.0) / x.size(); };
  auto pct = [](std::vector<double> x, double p) { if (x.empty()) return 0.0; std::sort(x.begin(), x.end()); return x[(size_t)(p * (x.size() - 1))]; };
  sprintf_s(line, "  \"found\": %d,\n  \"top1\": %d,\n  \"total\": %zu,\n  \"searchAvgMs\": %.2f,\n  \"keystrokeAvgMs\": %.2f,\n  \"keystrokeP95Ms\": %.2f,\n  \"keystrokeMaxMs\": %.2f,\n  \"firstKeyAvgMs\": %.2f,\n",
            found, top1, targets.size(), avg(full), avg(keys), pct(keys, 0.95), pct(keys, 1.0), avg(firstKeys));
  json += line;

  for (Volume* v : vols) std::thread(Follow, v).detach();
  wchar_t probeDir[MAX_PATH];
  GetModuleFileNameW(nullptr, probeDir, MAX_PATH);
  *wcsrchr(probeDir, L'\\') = 0;
  wchar_t probeName[64];
  swprintf_s(probeName, L"umbra-probe-%08x.txt", GetTickCount());
  std::wstring probe = std::wstring(probeDir) + L"\\" + probeName;
  std::string probeQ = Utf8(probeName);
  double c0 = NowMs(), seenMs = -1, goneMs = -1;
  HANDLE f = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f != INVALID_HANDLE_VALUE) {
    CloseHandle(f);
    for (int i = 0; i < 300 && seenMs < 0; ++i) { if (!Search(vols, probeQ, 1).empty()) seenMs = NowMs() - c0; else Sleep(10); }
    double d0 = NowMs();
    DeleteFileW(probe.c_str());
    for (int i = 0; i < 300 && goneMs < 0; ++i) { if (Search(vols, probeQ, 1).empty()) goneMs = NowMs() - d0; else Sleep(10); }
  }
  sprintf_s(line, "  \"newFileFoundMs\": %.0f,\n  \"deletedFileGoneMs\": %.0f\n}\n", seenMs, goneMs);
  json += line;
  std::ofstream(outPath, std::ios::binary) << json;
  return 0;
}

constexpr wchar_t kPipeName[] = L"\\\\.\\pipe\\umbra-index";
constexpr wchar_t kServiceName[] = L"UmbraIndex";
constexpr DWORD kMaxRequest = 2048, kMaxResponse = 512 * 1024;

std::vector<Volume*> g_vols;
SERVICE_STATUS_HANDLE g_statusHandle = nullptr;
HANDLE g_stop = nullptr;

bool ClientCanSee(const std::string& path) {
  std::wstring w = L"\\\\?\\" + Wide(path);
  WIN32_FILE_ATTRIBUTE_DATA d;
  return GetFileAttributesExW(w.c_str(), GetFileExInfoStandard, &d) != 0;
}

void ServeClient(HANDLE pipe) {
  SearchCache cache;
  std::vector<char> req(kMaxRequest);
  for (;;) {
    DWORD got = 0;
    if (!ReadFile(pipe, req.data(), kMaxRequest, &got, nullptr)) break;
    if (got >= 2 && req[0] == 'F' && req[1] == '1') {
      cache = SearchCache{};
      const uint32_t none = 0;
      DWORD put = 0;
      if (!WriteFile(pipe, &none, 4, &put, nullptr)) break;
      continue;
    }
    if (got < 4 || req[0] != 'Q' || req[1] != '1') break;
    uint16_t want;
    memcpy(&want, &req[2], 2);
    want = (uint16_t)std::clamp<int>(want, 1, 50);
    std::string q(req.data() + 4, got - 4);
    auto res = Search(g_vols, q, (size_t)want * 2, &cache);
    std::string out(4, '\0');
    uint32_t count = 0;
    if (ImpersonateNamedPipeClient(pipe)) {
      for (const Result& r : res) {
        if (count >= want) break;
        if (r.path.size() > 4096 || out.size() + r.path.size() + 7 > kMaxResponse) continue;
        if (!ClientCanSee(r.path)) continue;
        out.push_back(r.dir ? 1 : 0);
        int32_t sc = r.score;
        out.append((const char*)&sc, 4);
        uint16_t n = (uint16_t)r.path.size();
        out.append((const char*)&n, 2);
        out += r.path;
        count++;
      }
      if (!RevertToSelf()) ExitProcess(1);
    }
    memcpy(out.data(), &count, 4);
    DWORD put = 0;
    if (!WriteFile(pipe, out.data(), (DWORD)out.size(), &put, nullptr)) break;
  }
  FlushFileBuffers(pipe);
  DisconnectNamedPipe(pipe);
  CloseHandle(pipe);
}

void PipeServer() {
  PSECURITY_DESCRIPTOR sd = nullptr;
  if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;0x12008b;;;IU)",
                                                            SDDL_REVISION_1, &sd, nullptr)) return;
  SECURITY_ATTRIBUTES sa{sizeof sa, sd, FALSE};
  bool first = true;
  for (;;) {
    HANDLE p = CreateNamedPipeW(kPipeName, PIPE_ACCESS_DUPLEX | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0),
                                PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                16, kMaxResponse, kMaxRequest, 0, &sa);
    if (p == INVALID_HANDLE_VALUE) {
      if (first) return;
      Sleep(200);
      continue;
    }
    first = false;
    if (ConnectNamedPipe(p, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED) std::thread(ServeClient, p).detach();
    else CloseHandle(p);
  }
}

void StartIndex() {
  SetPriorityClass(GetCurrentProcess(), PROCESS_MODE_BACKGROUND_BEGIN);
  g_vols = OpenAllVolumes();
  for (Volume* v : g_vols) Scan(*v);
  SetPriorityClass(GetCurrentProcess(), PROCESS_MODE_BACKGROUND_END);
  for (Volume* v : g_vols) std::thread(Follow, v).detach();
  std::thread(PipeServer).detach();
}

void ReportStatus(DWORD state) {
  SERVICE_STATUS st{};
  st.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
  st.dwCurrentState = state;
  st.dwControlsAccepted = state == SERVICE_RUNNING ? (SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN) : 0;
  st.dwWaitHint = state == SERVICE_RUNNING || state == SERVICE_STOPPED ? 0 : 3000;
  SetServiceStatus(g_statusHandle, &st);
}

void WINAPI ServiceCtrl(DWORD ctrl) {
  if (ctrl == SERVICE_CONTROL_STOP || ctrl == SERVICE_CONTROL_SHUTDOWN) {
    ReportStatus(SERVICE_STOP_PENDING);
    SetEvent(g_stop);
  }
}

void WINAPI ServiceMain(DWORD, LPWSTR*) {
  g_statusHandle = RegisterServiceCtrlHandlerW(kServiceName, ServiceCtrl);
  if (!g_statusHandle) return;
  g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  ReportStatus(SERVICE_RUNNING);
  std::thread(StartIndex).detach();
  WaitForSingleObject(g_stop, INFINITE);
  ReportStatus(SERVICE_STOPPED);
}

struct PipeAnswer {
  std::string path;
  bool dir;
};

HANDLE ConnectIndex() {
  HANDLE h = INVALID_HANDLE_VALUE;
  for (int i = 0; i < 50 && h == INVALID_HANDLE_VALUE; ++i) {
    h = CreateFileW(kPipeName, FILE_GENERIC_READ | FILE_WRITE_DATA, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) { if (GetLastError() == ERROR_PIPE_BUSY) WaitNamedPipeW(kPipeName, 2000); else Sleep(200); }
  }
  return h;
}

bool AskIndex(HANDLE h, const std::string& q, uint16_t want, std::vector<PipeAnswer>& out) {
  static std::vector<char> buf(kMaxResponse);
  std::string req = "Q1";
  req.append((const char*)&want, 2);
  req += q;
  DWORD put = 0, got = 0;
  if (!WriteFile(h, req.data(), (DWORD)req.size(), &put, nullptr) || !ReadFile(h, buf.data(), (DWORD)buf.size(), &got, nullptr) || got < 4)
    return false;
  uint32_t count;
  memcpy(&count, buf.data(), 4);
  out.clear();
  for (size_t at = 4, i = 0; i < count && at + 7 <= got; ++i) {
    uint16_t n;
    memcpy(&n, &buf[at + 5], 2);
    bool dir = buf[at] != 0;
    at += 7;
    if (at + n > got) break;
    out.push_back({std::string(&buf[at], n), dir});
    at += n;
  }
  return true;
}

int QueryCli(const wchar_t* text) {
  HANDLE h = ConnectIndex();
  if (h == INVALID_HANDLE_VALUE) { fwprintf(stderr, L"The index is not running (error %lu)\n", GetLastError()); return 1; }
  std::vector<PipeAnswer> res;
  double t = NowMs();
  if (!AskIndex(h, Utf8(text, (int)wcslen(text)), 10, res)) { fwprintf(stderr, L"No answer from the index\n"); return 1; }
  double ms = NowMs() - t;
  SetConsoleOutputCP(CP_UTF8);
  printf("%zu results in %.2f ms\n", res.size(), ms);
  for (const PipeAnswer& r : res) printf("  %s%s\n", r.dir ? "[folder] " : "", r.path.c_str());
  CloseHandle(h);
  return 0;
}

int QueryBench(const wchar_t* targetsPath, const wchar_t* outPath) {
  HANDLE h = ConnectIndex();
  if (h == INVALID_HANDLE_VALUE) { std::ofstream(outPath) << "{\"error\":\"index not running\"}\n"; return 1; }
  std::wifstream tf(targetsPath);
  std::vector<std::string> targets;
  for (std::wstring l; std::getline(tf, l);) {
    while (!l.empty() && (l.back() == L'\r' || l.back() == L' ')) l.pop_back();
    if (!l.empty() && l[0] != L'#') targets.push_back(Utf8(l));
  }
  std::vector<PipeAnswer> res;
  std::vector<double> full, keys;
  int found = 0, top1 = 0;
  AskIndex(h, "warmup", 12, res);
  for (const std::string& t : targets) {
    std::string name = t.substr(t.find_last_of('\\') + 1);
    for (size_t k = 1; k <= name.size(); ++k) {
      double a = NowMs();
      AskIndex(h, name.substr(0, k), 12, res);
      keys.push_back(NowMs() - a);
    }
    double a = NowMs();
    AskIndex(h, "\x01reset", 12, res);
    a = NowMs();
    AskIndex(h, name, 12, res);
    full.push_back(NowMs() - a);
    for (size_t i = 0; i < res.size(); ++i)
      if (_stricmp(res[i].path.c_str(), t.c_str()) == 0) { found++; if (i == 0) top1++; break; }
  }
  CloseHandle(h);
  auto avg = [](const std::vector<double>& x) { return x.empty() ? 0.0 : std::accumulate(x.begin(), x.end(), 0.0) / x.size(); };
  auto pct = [](std::vector<double> x, double p) { if (x.empty()) return 0.0; std::sort(x.begin(), x.end()); return x[(size_t)(p * (x.size() - 1))]; };
  char line[512];
  sprintf_s(line, "{\"engine\":\"Umbra index\",\"found\":%d,\"top1\":%d,\"total\":%zu,\"avgMs\":%.2f,\"keystrokeAvgMs\":%.2f,\"keystrokeP95Ms\":%.2f,\"keystrokeMaxMs\":%.2f}\n",
            found, top1, targets.size(), avg(full), avg(keys), pct(keys, 0.95), pct(keys, 1.0));
  std::ofstream(outPath, std::ios::binary) << line;
  return 0;
}
}

int wmain(int argc, wchar_t** argv) {
  if (argc >= 2 && wcscmp(argv[1], L"--service") == 0) {
    SERVICE_TABLE_ENTRYW table[] = {{(LPWSTR)kServiceName, ServiceMain}, {nullptr, nullptr}};
    return StartServiceCtrlDispatcherW(table) ? 0 : 1;
  }
  if (argc >= 2 && wcscmp(argv[1], L"--console") == 0) {
    StartIndex();
    fwprintf(stderr, L"Indexing; answering on %s. Ctrl+C to stop.\n", kPipeName);
    Sleep(INFINITE);
  }
  if (argc >= 3 && wcscmp(argv[1], L"--query") == 0) return QueryCli(argv[2]);
  if (argc >= 4 && wcscmp(argv[1], L"--querybench") == 0) return QueryBench(argv[2], argv[3]);
  if (argc >= 4 && wcscmp(argv[1], L"--bench") == 0) return Bench(argv[2], argv[3]);
  fwprintf(stderr, L"usage: umbra-index --service | --console | --query <text> | --querybench <targets.txt> <out.json> | --bench <targets.txt> <out.json>\n");
  return 2;
}
