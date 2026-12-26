// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 jaka
// unit_fat12.cpp - regression tests for the FAT12 core (src/fat12.cpp).
//
// Covers behaviour that the round-trip scripts cannot see:
//   - hostile images stay within a memory budget (peak heap measured by
//     replacing operator new) and are flagged as damaged,
//   - reads past the end of a truncated image are data errors,
//   - volume labels round-trip through CP437,
//   - generated short names match a reviewed golden list,
//   - directory-tree building gives a byte-identical image,
//   - building a big directory takes linear, not quadratic/cubic, time,
//   - Build refuses trees that Image::Open could not list completely,
//   - Build refuses two files that map to the same FAT name,
//   - lfn=off and copied boot sectors (boot code is kept),
//   - stored short names are kept on rebuild,
//   - DOS 1.x disks (no BPB) are detected, without a label from boot code.
//
// Build without AddressSanitizer (it replaces operator new itself):
//   g++ -std=c++17 -O2 -fsanitize=undefined tests/unit_fat12.cpp src/fat12.cpp
// Run from anywhere:   unit_fat12 <repo>/tests
// After a deliberate change to short-name generation, review and refresh
// the golden list with:   unit_fat12 <repo>/tests --update-golden
#include "../src/fat12.h"

#include <malloc.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <new>
#include <set>
#include <sstream>
#include <string>
#include <vector>

// ------------------------------------------------------------ heap tracking

namespace {
size_t g_live = 0, g_peak = 0; // bytes; the tests are single-threaded

void *Alloc(size_t n)
{
  void *p = std::malloc(n ? n : 1);
  if (!p) throw std::bad_alloc();
  g_live += malloc_usable_size(p);
  if (g_live > g_peak) g_peak = g_live;
  return p;
}
void Free(void *p) noexcept
{
  if (!p) return;
  g_live -= malloc_usable_size(p);
  std::free(p);
}
} // namespace

void *operator new(size_t n)
{
  return Alloc(n);
}
void *operator new[](size_t n)
{
  return Alloc(n);
}
void operator delete(void *p) noexcept
{
  Free(p);
}
void operator delete[](void *p) noexcept
{
  Free(p);
}
void operator delete(void *p, size_t) noexcept
{
  Free(p);
}
void operator delete[](void *p, size_t) noexcept
{
  Free(p);
}

// ------------------------------------------------------------ helpers

namespace {

int g_failures = 0;

void Check(bool cond, const std::string &what)
{
  std::printf("  %s %s\n", cond ? "ok  " : "FAIL", what.c_str());
  if (!cond) g_failures++;
}

std::vector<uint8_t> ReadFileBytes(const std::string &path)
{
  std::ifstream f(path, std::ios::binary);
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

std::u16string U(const std::string &s) // Latin-1 / ASCII literal to UTF-16
{
  std::u16string r;
  for (unsigned char c : s) r += (char16_t)c;
  return r;
}

std::string Num(size_t v)
{
  return std::to_string(v);
}

double Seconds(std::chrono::steady_clock::time_point since)
{
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - since).count();
}

uint64_t Fnv1a(const std::vector<uint8_t> &d)
{
  uint64_t h = 1469598103934665603ull;
  for (uint8_t b : d) h = (h ^ b) * 1099511628211ull;
  return h;
}

fat12::BuildOptions FixedOptions(uint32_t kb)
{
  fat12::BuildOptions o;
  if (!fat12::GeometryForSizeKB(kb, o.geo)) std::abort();
  o.serial = 0x12345678;
  o.nowTicks = fat12::DosToTicks(0x5021, 0); // 2020-01-01
  return o;
}

// Opens `path` and reports peak heap use; budget in MiB.
void HostileImage(const std::string &path, size_t budgetMiB, size_t maxItems, bool incomplete)
{
  const std::vector<uint8_t> data = ReadFileBytes(path);
  if (data.empty()) {
    Check(false, "read " + path);
    return;
  }
  const size_t base = g_live;
  g_peak = g_live;
  fat12::Image img;
  const auto t = std::chrono::steady_clock::now();
  const bool ok = img.Open(data);
  const double secs = Seconds(t);
  // Read every file too: that is what 7z t / 7z x does next.
  std::vector<uint8_t> out;
  for (size_t i = 0; i < img.Items().size(); i++) (void)img.ReadFile(i, out);
  const size_t peakKiB = (g_peak - base) >> 10;
  const std::string name = path.substr(path.rfind('/') + 1);
  Check(ok && img.HeadersWarning(), name + ": opens, flagged as damaged");
  Check(img.ListingIncomplete() == incomplete,
        name + (incomplete ? ": listing flagged incomplete (update refused)" : ": listing not flagged incomplete"));
  Check(peakKiB <= budgetMiB << 10,
        name + ": peak heap " + Num(peakKiB) + " KiB (budget " + Num(budgetMiB) + " MiB)");
  Check(img.Items().size() <= maxItems, name + ": " + Num(img.Items().size()) + " items (max " + Num(maxItems) + ")");
  Check(secs < 1.0, name + ": opened in " + std::to_string(secs) + " s");
}

// ------------------------------------------------------------ tests

void TestHostileImages(const std::string &tests)
{
  std::printf("hostile images\n");
  // 24 KiB file whose BPB claims ~2 GiB: must not be padded to that size.
  HostileImage(tests + "/fuzz_regress/huge-claimed-size.img", 8, 0, false);
  // Cross-linked directories that fan out 16x per level: must not expand.
  // A sane image parses each directory cluster once, so items <= data/32.
  HostileImage(tests + "/fuzz_regress/cross-linked-dirs.img", 16, 1474560 / 32, true);
  // Folders nested deeper than Open descends (found by libFuzzer).
  HostileImage(tests + "/fuzz_regress/deep-folders.img", 16, 1474560 / 32, true);
}

void TestTruncatedRead()
{
  std::printf("truncated image\n");
  fat12::BuildOptions o = FixedOptions(1440);
  std::vector<fat12::NewItem> items(2);
  items[0].path = u"first.bin";
  items[0].data.assign(4096, 1);
  items[1].path = u"second.bin";
  items[1].data.assign(4096, 2);
  std::vector<uint8_t> img;
  std::string err;
  if (!fat12::Build(o, items, img, &err)) return Check(false, "build: " + err);
  // Files are contiguous from cluster 2: cut the image inside second.bin.
  img.resize((33 + 8 + 3) * 512);
  fat12::Image im;
  Check(im.Open(img) && im.HeadersWarning(), "truncated image opens with a warning");
  // Every entry is still listed (a file past the cut fails on its own), so
  // the image may be updated: some tools save images with the unused end cut.
  Check(!im.ListingIncomplete(), "truncated image is listed completely");
  std::vector<uint8_t> out;
  Check(im.Items().size() == 2 && im.ReadFile(0, out) && out == items[0].data, "file before the cut reads ok");
  Check(im.Items().size() == 2 && !im.ReadFile(1, out), "file past the cut is a data error, not zeros");
}

void TestLabels()
{
  std::printf("volume labels\n");
  struct Case {
    std::u16string label, expect;
    const char *what;
  };
  const Case cases[] = {
      {u"DISKé", u"DISKé", "CP437 letter (e acute) survives"},
      {u"σDISK", u"σDISK", "label starting with byte 0xE5 (sigma) survives"},
      {u"A中B", u"A_B", "character outside CP437 becomes '_'"},
      {u"PLAIN", u"PLAIN", "ASCII label"},
  };
  for (const Case &c : cases) {
    fat12::BuildOptions o = FixedOptions(1440);
    o.label = c.label;
    std::vector<uint8_t> img, img2;
    std::vector<fat12::NewItem> none;
    fat12::Build(o, none, img, nullptr);
    fat12::Image a;
    const bool ok1 = a.Open(img) && a.VolumeLabel() == c.expect;
    // Round trip like an update does: label and boot sector from the old image.
    o.label = a.VolumeLabel();
    o.bootSector = &a.Raw();
    fat12::Build(o, none, img2, nullptr);
    fat12::Image b;
    const bool ok2 = b.Open(img2) && b.VolumeLabel() == c.expect;
    Check(ok1 && ok2, c.what);
  }
}

// Short names for a deliberately awkward set of names, one per line.
std::string ShortNameListing()
{
  fat12::BuildOptions o = FixedOptions(2880);
  std::vector<fat12::NewItem> it;
  // Build rejects two files whose names differ only in case; the first
  // spelling is the one that ends up in the directory, so skip the rest.
  std::set<std::string> seen;
  auto add = [&](const std::string &p, bool dir = false) {
    std::string key = p;
    for (char &c : key)
      if (c >= 'a' && c <= 'z') c = (char)(c - 32);
    if (!seen.insert(key).second) return;
    fat12::NewItem n;
    n.path = U(p);
    n.isDir = dir;
    it.push_back(n);
  };
  const char *bases[] = {"Long file name", "long file NAME", "LongFi", "a b", "My.Document.v2", "x"};
  const char *exts[] = {".txt", ".TXT", ".text", "", ".tx t"};
  for (int d = 0; d < 2; d++) {
    const std::string pre = d ? "sub/" : "top/";
    for (const char *b : bases)
      for (const char *e : exts)
        for (int i = 0; i < 40; i++) add(pre + b + std::to_string(i) + e);
    for (int i = 0; i < 30; i++) add(pre + "LONGFI~" + std::to_string(i) + ".TXT"); // tails already taken
    for (int i = 0; i < 15; i++) add(pre + "Long file name.txt" + std::string((size_t)i, 'x'));
    add(pre + ".hidden");
    add(pre + "..x..");
    add(pre + "README.txt");
    add(pre + "readme.TXT2");
    const std::string uni = "\xDCn\xEF"; // Latin-1 U+00DC, U+00EF ("Uni" with diacritics)
    add(pre + uni + "code name.txt");
    add(pre + uni + "code name2.txt");
    add(pre + "Dir One", true);
  }
  std::vector<uint8_t> img;
  std::string err;
  if (!fat12::Build(o, it, img, &err)) return "build failed: " + err + "\n";
  fat12::Image im;
  if (!im.Open(img)) return "open failed\n";
  std::string s;
  for (const fat12::Entry &e : im.Items()) {
    for (char16_t c : e.shortName) s += (char)(c < 0x80 ? c : '?');
    s += '\n';
  }
  return s;
}

void TestShortNames(const std::string &tests, bool update)
{
  std::printf("short names\n");
  const std::string golden = tests + "/golden/shortnames.txt";
  const std::string got = ShortNameListing();
  if (update) {
    std::ofstream(golden, std::ios::binary) << got;
    std::printf("  wrote %s - review the diff before committing\n", golden.c_str());
    return;
  }
  const std::vector<uint8_t> want = ReadFileBytes(golden);
  const bool same = std::string(want.begin(), want.end()) == got;
  Check(same, "short names match " + golden.substr(golden.rfind("tests/")));
  if (!same) {
    const std::string actual = golden + ".actual";
    std::ofstream(actual, std::ios::binary) << got;
    std::printf("       actual output written to %s; diff it against the golden file\n", actual.c_str());
  }

  bool lfn = false;
  uint8_t cf = 0;
  const std::vector<std::u16string> used = {u"LONGFI~1TXT", u"LONGFI~2TXT"};
  Check(fat12::MakeShortName(u"Long file name.txt", used, &lfn, &cf) == u"LONGFI~3TXT" && lfn,
        "MakeShortName skips taken tails");
  Check(fat12::MakeShortName(u"readme.txt", {}, &lfn, &cf) == u"README  TXT" && !lfn && cf == 0x18,
        "MakeShortName keeps lowercase 8.3 via case flags");
}

void TestTreeBuilding()
{
  std::printf("directory tree\n");
  fat12::BuildOptions o = FixedOptions(2880);
  o.label = u"TEST";
  std::vector<fat12::NewItem> it;
  int seq = 0;
  auto add = [&](const std::u16string &p, bool dir = false) {
    fat12::NewItem n;
    n.path = p;
    n.isDir = dir;
    n.data.assign((size_t)(seq % 7) * 100, (uint8_t)seq);
    seq++;
    it.push_back(n);
  };
  for (int i = 0; i < 300; i++) {
    add(u"Docs/Report " + U(std::to_string(i)) + u".txt");
    add(u"DOCS/sub/File" + U(std::to_string(i)));
  }
  // Was a case duplicate "docs/report 5.TXT" whose data won; duplicates are
  // now rejected (see below), so give the file that data to keep the image.
  it[10].data.assign((size_t)(seq % 7) * 100, (uint8_t)seq);
  seq++;
  // Was a case duplicate "Docs\\Sub\\file7" whose data won. Same image:
  // spell the original with backslashes and give it that data.
  it[15].path = u"DOCS\\sub\\File7";
  it[15].data.assign((size_t)(seq % 7) * 100, (uint8_t)seq);
  seq++;
  add(u"Café/x.txt"); // Latin-1 case folding: one directory
  add(u"CAFÉ/y.txt");
  add(u"café/Z.TXT");
  add(u"./a/./b/c.txt");
  add(u"a/B/d.txt");
  add(u"Ω/one"); // outside Latin-1: not folded, two directories
  add(u"ω/two");
  add(u"empty dir", true);
  add(u"EMPTY DIR/inner.txt");
  std::vector<uint8_t> img;
  std::string err;
  const bool ok = fat12::Build(o, it, img, &err);
  // Image produced by the original sibling-scan implementation, with the
  // volume label moved after the root files (1.1.0). If this
  // changes, the directory layout changed: check that it was intended.
  const uint64_t kExpected = 0x7f9afd5cfe3b5b99ull;
  char hex[32];
  std::snprintf(hex, sizeof hex, "%016llx", (unsigned long long)Fnv1a(img));
  Check(ok && Fnv1a(img) == kExpected, std::string("tree image unchanged (fnv1a ") + hex + ")");

  std::vector<fat12::NewItem> clash(2);
  clash[0].path = u"x/y";
  clash[1].path = u"X";
  err.clear();
  Check(!fat12::Build(o, clash, img, &err) && err == "name used both as file and directory: X",
        "file/directory name clash is rejected");

  // Two files that map to one FAT name: keeping either would lose the other.
  std::vector<fat12::NewItem> dup(2);
  dup[0].path = u"Docs/A.TXT";
  dup[1].path = u"docs/a.txt";
  err.clear();
  bool ok2 = fat12::Build(o, dup, img, &err);
  Check(!ok2 && err.find("two files have the same name") == 0,
        "files differing only in case are rejected (" + err + ")");
  dup[0].path = u"a?.txt"; // sanitized to "a_.txt"
  dup[1].path = u"a_.txt";
  err.clear();
  Check(!fat12::Build(o, dup, img, &err) && err.find("two files have the same name") == 0,
        "files sanitized to the same name are rejected");
  dup[0].path = u"Dir/x";
  dup[0].isDir = false;
  dup[1].path = u"DIR";
  dup[1].isDir = true;
  err.clear();
  Check(fat12::Build(o, dup, img, &err), "a folder named again in another case is merged");
}

void TestBigDirectoryTime()
{
  std::printf("big directory timing\n");
  const size_t n = 10000;
  fat12::BuildOptions o = FixedOptions(2880);
  std::vector<fat12::NewItem> it(n);
  for (size_t i = 0; i < n; i++) it[i].path = u"dir/Long file name " + U(std::to_string(i)) + u".txt";
  std::vector<uint8_t> img;
  std::string err;
  const auto t = std::chrono::steady_clock::now();
  const bool ok = fat12::Build(o, it, img, &err);
  const double secs = Seconds(t);
  // Linear code needs ~0.05 s; the old cubic code needed minutes.
  Check(ok && secs < 2.0, Num(n) + " similar names built in " + std::to_string(secs) + " s (limit 2 s)");
}

} // namespace

// Build must never write an image that Image::Open then reports as damaged:
// 7-Zip would list it partially and a later update would drop the rest.
void TestBuildLimits()
{
  std::printf("build limits\n");
  const fat12::BuildOptions o = FixedOptions(1440);
  std::vector<uint8_t> img;
  std::string err;
  fat12::Image im;

  std::u16string deep; // 64 nested folders: the most Open descends into
  for (int i = 0; i < 64; i++) deep += U("d" + std::to_string(i)) + u"/";
  std::vector<fat12::NewItem> it(1);
  it[0].path = deep + u"f.txt";
  bool ok = fat12::Build(o, it, img, &err);
  Check(ok && im.Open(img) && !im.HeadersWarning() && im.Items().size() == 65,
        "file in 64 nested folders builds and reads back completely");
  it[0].path = deep + u"d64";
  it[0].isDir = true;
  ok = fat12::Build(o, it, img, &err);
  Check(!ok && err.find("folders nested more than 64 levels deep") == 0,
        "65 nested folders are rejected (" + err + ")");

  // About 16.6k path characters per file times 1100 files is more than the
  // total path length Image::Open accepts, yet it fits on a 1.44 MB disk.
  const std::u16string longName(250, u'n');
  std::u16string prefix;
  for (int i = 0; i < 64; i++) prefix += U(std::to_string(i % 10)) + longName + u"/";
  it.assign(1100, fat12::NewItem());
  for (size_t i = 0; i < it.size(); i++) it[i].path = prefix + U(std::to_string(1000 + i)) + longName;
  err.clear();
  ok = fat12::Build(o, it, img, &err);
  Check(!ok && err.find("could not be read back completely") != std::string::npos,
        "tree over the total path length limit is rejected (" + err + ")");

  // FAT allows 65536 entries per directory, "." and ".." included.
  const fat12::BuildOptions big = FixedOptions(8192);
  it.assign(65534, fat12::NewItem());
  for (size_t i = 0; i < it.size(); i++) it[i].path = U("D/F" + std::to_string(i));
  err.clear();
  ok = fat12::Build(big, it, img, &err);
  Check(ok && im.Open(img) && !im.HeadersWarning() && im.Items().size() == 65535,
        "folder with 65536 entries builds and reads back completely");

  // Hostile variant: the folder's cluster chain goes on past 65536 entries.
  // The extra entry is not listed, so the listing must be flagged incomplete.
  if (ok) {
    const fat12::Geometry &g = im.Geo();
    const uint32_t cb = g.ClusterBytes();
    const uint32_t last = im.Items()[0].firstCluster + 65536 * 32 / cb - 1;
    auto fatAt = [&](uint32_t c) { return img.data() + g.FirstFatSector() * g.bytesPerSector + c + c / 2; };
    auto getFat = [&](uint32_t c) {
      const uint8_t *q = fatAt(c);
      const uint16_t v = (uint16_t)(q[0] | (q[1] << 8));
      return (c & 1) ? (uint16_t)(v >> 4) : (uint16_t)(v & 0xFFF);
    };
    auto setFat = [&](uint32_t c, uint16_t v) {
      for (unsigned f = 0; f < g.numFats; f++) {
        uint8_t *q = fatAt(c) + f * g.sectorsPerFat * g.bytesPerSector;
        uint16_t w = (uint16_t)(q[0] | (q[1] << 8));
        w = (c & 1) ? (uint16_t)((w & 0x000F) | (v << 4)) : (uint16_t)((w & 0xF000) | (v & 0xFFF));
        q[0] = (uint8_t)w;
        q[1] = (uint8_t)(w >> 8);
      }
    };
    uint32_t extra = 2;
    while (getFat(extra) != 0) extra++;
    setFat(last, (uint16_t)extra);
    setFat(extra, 0xFFF);
    uint8_t *e = img.data() + (g.FirstDataSector() + (extra - 2) * g.sectorsPerCluster) * g.bytesPerSector;
    std::memcpy(e, "EXTRA   TXT", 11);
    e[11] = fat12::kAttrArchive;
    Check(im.Open(img) && im.ListingIncomplete(), "folder chain longer than 65536 entries is flagged incomplete");
  }

  it.push_back(fat12::NewItem());
  it.back().path = u"D/one more";
  err.clear();
  ok = fat12::Build(big, it, img, &err);
  Check(!ok && err.find("too many files in folder D") == 0, "folder over 65536 entries is rejected (" + err + ")");
}

// lfn=off writes 8.3 names only; a copied boot sector keeps its boot code,
// including DOS 3.x code where DOS 4+ has the extended BPB (offsets 36-61).
void TestBuildOptions()
{
  std::printf("build options (lfn=off, boot sector)\n");
  fat12::BuildOptions o = FixedOptions(1440);
  std::vector<fat12::NewItem> it(2);
  it[0].path = u"A Long File Name.txt";
  it[1].path = u"readme.txt";
  o.lfn = false;
  std::vector<uint8_t> img;
  std::string err;
  bool ok = fat12::Build(o, it, img, &err);
  fat12::Image im;
  ok = ok && im.Open(img) && !im.HeadersWarning() && im.Items().size() == 2;
  const uint32_t root = 19 * 512;
  int lfnEntries = 0;
  for (uint32_t e = root; e < root + 224 * 32; e += 32)
    if (img[e] != 0 && img[e + 11] == 0x0F) lfnEntries++;
  Check(ok && lfnEntries == 0 && im.Items()[0].path == u"ALONGF~1.TXT" && im.Items()[1].path == u"README.TXT",
        "lfn=off: no LFN entries, uppercase 8.3 names");

  std::vector<uint8_t> boot(512, 0);
  boot[0] = 0xEB; // DOS 3.3 style: jump to 0x36, code from 0x24 on
  boot[1] = 0x34;
  boot[2] = 0x90;
  for (size_t i = 0x24; i < 510; i++) boot[i] = (uint8_t)(i * 7 + 3);
  boot[510] = 0x55;
  boot[511] = 0xAA;
  o = FixedOptions(1440);
  o.bootSector = &boot;
  ok = fat12::Build(o, it, img, &err) && im.Open(img) && !im.HeadersWarning();
  Check(ok && std::equal(boot.begin() + 0x24, boot.begin() + 510, img.begin() + 0x24) && img[19] == 0x40 &&
            img[20] == 0x0B,
        "DOS 3.3 boot sector: code kept, geometry written");
  boot[1] = 0x3C; // DOS 4+ style: jump to 0x3E, extended BPB in front of the code
  ok = fat12::Build(o, it, img, &err) && im.Open(img) && !im.HeadersWarning();
  Check(ok && std::equal(boot.begin() + 0x3E, boot.begin() + 510, img.begin() + 0x3E) && img[38] == 0x29,
        "DOS 4+ boot sector: code kept, extended BPB written");
}

// An update passes each existing item's stored short name; Build keeps it, so
// deleting a sibling does not renumber the ~N names.
void TestKeptShortNames()
{
  std::printf("kept short names\n");
  fat12::BuildOptions o = FixedOptions(1440);
  std::vector<fat12::NewItem> it(3);
  it[0].path = u"Program Files";
  it[0].isDir = true;
  it[1].path = u"Program Data";
  it[1].isDir = true;
  it[2].path = u"readme.txt";
  std::vector<uint8_t> img;
  std::string err;
  fat12::Image im;
  bool ok = fat12::Build(o, it, img, &err) && im.Open(img) && im.Items().size() == 3;
  Check(ok && im.Items()[1].shortName == u"PROGRA~2", "second similar name gets ~2");

  // Delete "Program Files"; the others carry their short names over.
  std::vector<fat12::NewItem> kept(it.begin() + 1, it.end());
  kept[0].shortName = im.Items()[1].shortName;
  kept[1].shortName = im.Items()[2].shortName;
  fat12::NewItem added; // new item: its generated name must not take PROGRA~2
  added.path = u"Program Stuff";
  added.isDir = true;
  kept.push_back(added);
  ok = fat12::Build(o, kept, img, &err) && im.Open(img) && !im.HeadersWarning() && im.Items().size() == 3;
  Check(ok && im.Items()[0].path == u"Program Data" && im.Items()[0].shortName == u"PROGRA~2",
        "kept ~2 short name after deleting the ~1 sibling, LFN still there");
  Check(ok && im.Items()[1].path == u"readme.txt" && im.Items()[1].shortName == u"README.TXT",
        "kept exact 8.3 name keeps its lowercase spelling");
  Check(ok && im.Items()[2].shortName == u"PROGRA~1", "new item gets a free ~N name");

  // Unusable stored names (invalid, or a duplicate) fall back to generated ones.
  std::vector<fat12::NewItem> bad(2);
  bad[0].path = u"a b";
  bad[0].shortName = u"A B";
  bad[1].path = u"c";
  bad[1].shortName = u"A B";
  ok = fat12::Build(o, bad, img, &err) && im.Open(img) && !im.HeadersWarning() && im.Items().size() == 2;
  Check(ok && im.Items()[0].shortName == u"AB~1" && im.Items()[1].shortName == u"C",
        "invalid stored short names are regenerated");
}

// DOS 1.x disks have no BPB and often no 55 AA. Offsets 36-61 are boot code
// there, so 0x29 at offset 38 must not be taken for an extended BPB.
void TestDos1Disks()
{
  std::printf("DOS 1.x disks (no BPB)\n");
  fat12::BuildOptions o = FixedOptions(160);
  std::vector<fat12::NewItem> it(1);
  it[0].path = u"HELLO.TXT";
  it[0].data = {'h', 'i'};
  std::vector<uint8_t> img;
  std::string err;
  if (!fat12::Build(o, it, img, &err)) return Check(false, "build 160 KB image: " + err);
  for (size_t i = 3; i < 62; i++) img[i] = (uint8_t)(0x90 + i); // boot code where the BPB would be
  img[38] = 0x29;
  for (size_t i = 0; i < 11; i++) img[43 + i] = (uint8_t)('A' + i);
  img[510] = img[511] = 0;
  fat12::Image im;
  bool ok = im.Open(img) && !im.HeadersWarning() && im.Items().size() == 1 && im.Items()[0].path == u"HELLO.TXT";
  Check(ok && im.Geo().totalSectors == 320, "opens by size and media byte");
  Check(ok && im.VolumeLabel().empty() && im.VolumeSerial() == 0, "no label or serial read from the boot code");
  Check(fat12::IsArc(img.data(), img.size()) == 1, "IsArc accepts it (needed for unknown file extensions)");
  Check(fat12::IsArc(img.data(), 514) == 2, "IsArc needs the FAT's first bytes");
  img[512] = 0xF0; // not a DOS 1.x media byte
  Check(fat12::IsArc(img.data(), img.size()) == 0 && !im.Open(img), "other media bytes are rejected");
  std::vector<uint8_t> zeros(4096, 0);
  Check(fat12::IsArc(zeros.data(), zeros.size()) == 0, "IsArc rejects zeros");

  // Rebuilding with writeBpb = false copies the boot sector unchanged.
  img[512] = 0xFE;
  const std::vector<uint8_t> boot(img.begin(), img.begin() + 512);
  o.bootSector = &boot;
  o.writeBpb = false;
  it.resize(2);
  it[1].path = u"MORE.TXT";
  it[1].data = {'m'};
  std::vector<uint8_t> img2;
  ok = fat12::Build(o, it, img2, &err) && im.Open(img2) && !im.HeadersWarning() && im.Items().size() == 2;
  Check(ok && !im.HasBpb() && std::equal(boot.begin(), boot.end(), img2.begin()),
        "rebuild keeps the boot sector byte for byte, still read as DOS 1.x");
  o.bootSector = nullptr;
  ok = fat12::Build(o, it, img2, &err);
  Check(!ok && err == "no boot sector to keep", "writeBpb = false needs a boot sector (" + err + ")");
}

int main(int argc, char **argv)
{
  if (argc < 2) {
    std::fprintf(stderr, "usage: unit_fat12 <repo>/tests [--update-golden]\n");
    return 2;
  }
  const std::string tests = argv[1];
  const bool update = argc > 2 && std::string(argv[2]) == "--update-golden";
  std::setvbuf(stdout, nullptr, _IOLBF, 0); // results stay visible if a slow test is killed
  if (update) {
    TestShortNames(tests, true);
    return 0;
  }
  TestHostileImages(tests);
  TestTruncatedRead();
  TestLabels();
  TestShortNames(tests, update);
  TestTreeBuilding();
  TestBigDirectoryTime();
  TestBuildLimits();
  TestBuildOptions();
  TestKeptShortNames();
  TestDos1Disks();
  std::printf(g_failures ? "SOME UNIT TESTS FAILED\n" : "ALL UNIT TESTS PASSED\n");
  return g_failures ? 1 : 0;
}
