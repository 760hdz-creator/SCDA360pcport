// scda-setup (Linux): the installer's job without the GUI. Reads the player's Xbox 360 disc image
// (or a folder already extracted from it), copies the files to <install>/game, checks
// SC4_Offline.xex, then runs scda-xex-dump (next to this tool) to build SC4_Offline.img and
// SC4_Offline.xexhdr. Same checks as tools/installer/installer.cpp.
//   scda-setup <disc.iso | extracted folder> [install dir, default: this tool's folder]
#include <platform/sha256.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace
{
const char* kExpectedXexSha256 = "86d32713b57feb6631f0810a9416046beb3a2157084498e61f5b59b669e82a93";
const char* kExpectedImageSha256 = "01193b2556abc03506ad9c0d40f30b04ce27d027e27a59cf786eeb90b53aea4e";
constexpr uint32_t kSector = 2048;
constexpr uint64_t kXgdBases[] = { 0, 0x18300000, 0xFD90000, 0x2080000 }; // xiso, XGD3, XGD2, XGD1

struct Entry { std::string path; uint32_t sector, size; bool dir; };

bool ReadAt(FILE* f, uint64_t off, void* buf, size_t size)
{
    return fseeko(f, off_t(off), SEEK_SET) == 0 && fread(buf, 1, size, f) == size;
}

bool FindVolume(FILE* f, uint64_t& base, uint32_t& rootSector, uint32_t& rootSize)
{
    for (uint64_t b : kXgdBases)
    {
        uint8_t vd[28];
        if (ReadAt(f, b + 32ull * kSector, vd, sizeof(vd)) && !memcmp(vd, "MICROSOFT*XBOX*MEDIA", 20))
        {
            base = b;
            memcpy(&rootSector, vd + 20, 4);
            memcpy(&rootSize, vd + 24, 4);
            return true;
        }
    }
    return false;
}

// XDVDFS directory: a binary tree of entries {u16 left, u16 right (dword offsets), u32 sector, u32 size, u8 attr, u8 nameLen, name}.
void WalkDir(FILE* f, uint64_t base, uint32_t sector, uint32_t size, const std::string& prefix, std::vector<Entry>& out, int depth = 0)
{
    if (depth > 32 || size == 0 || size > 64 * 1024 * 1024)
        return;
    std::vector<uint8_t> data(size);
    if (!ReadAt(f, base + uint64_t(sector) * kSector, data.data(), size))
        return;
    std::vector<uint32_t> stack{ 0 };
    std::vector<bool> seen(size / 4 + 1);
    while (!stack.empty())
    {
        const uint32_t off = stack.back();
        stack.pop_back();
        if (off * 4 + 14 > size || seen[off])
            continue;
        seen[off] = true;
        const uint8_t* e = data.data() + off * 4;
        uint16_t left, right;
        uint32_t esec, esize;
        memcpy(&left, e, 2), memcpy(&right, e + 2, 2), memcpy(&esec, e + 4, 4), memcpy(&esize, e + 8, 4);
        const uint8_t attr = e[12], nlen = e[13];
        if (left == 0xFFFF && right == 0xFFFF && esec == 0xFFFFFFFF)
            continue; // padding
        if (off * 4 + 14 + nlen > size)
            continue;
        const std::string name(reinterpret_cast<const char*>(e + 14), nlen);
        if (name.empty() || name == "." || name == ".." || name.find('/') != std::string::npos)
            continue;
        const std::string path = prefix + name;
        out.push_back({ path, esec, esize, (attr & 0x10) != 0 });
        if (attr & 0x10)
            WalkDir(f, base, esec, esize, path + "/", out, depth + 1);
        for (uint16_t next : { left, right })
            if (next != 0 && next != 0xFFFF)
                stack.push_back(next);
    }
}

std::string Sha256File(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    uint8_t d[32];
    Sha256Digest(data.data(), data.size(), d);
    std::string hex;
    char tmp[3];
    for (uint8_t b : d)
        snprintf(tmp, 3, "%02x", b), hex += tmp;
    return hex;
}

fs::path SelfDir()
{
    std::error_code ec;
    const fs::path exe = fs::read_symlink("/proc/self/exe", ec);
    return ec ? fs::current_path() : exe.parent_path();
}

int Fail(const std::string& msg)
{
    fprintf(stderr, "scda-setup: %s\n", msg.c_str());
    return 1;
}

// Disc image -> game/. Returns an error message, empty on success.
std::string ExtractIso(const fs::path& iso, const fs::path& game)
{
    FILE* f = fopen(iso.c_str(), "rb");
    if (!f)
        return "cannot open " + iso.string();
    uint64_t base;
    uint32_t rootSector, rootSize;
    if (!FindVolume(f, base, rootSector, rootSize))
    {
        fclose(f);
        return "not an Xbox 360 disc image (no XDVDFS volume)";
    }
    std::vector<Entry> entries;
    WalkDir(f, base, rootSector, rootSize, "", entries);
    uint64_t total = 0, done = 0;
    bool hasXex = false;
    for (auto& e : entries)
        total += e.dir ? 0 : e.size, hasXex |= !e.dir && e.path == "SC4_Offline.xex";
    if (!hasXex)
    {
        fclose(f);
        return "SC4_Offline.xex not found: this is not Splinter Cell: Double Agent";
    }
    std::vector<uint8_t> buf(4 << 20);
    int lastPct = -1;
    for (auto& e : entries)
    {
        const fs::path out = game / e.path;
        if (e.dir)
        {
            fs::create_directories(out);
            continue;
        }
        fs::create_directories(out.parent_path());
        FILE* o = fopen(out.c_str(), "wb");
        if (!o)
        {
            fclose(f);
            return "cannot write " + out.string();
        }
        uint64_t off = base + uint64_t(e.sector) * kSector;
        for (uint32_t left = e.size; left;)
        {
            const size_t n = std::min<size_t>(left, buf.size());
            if (!ReadAt(f, off, buf.data(), n) || fwrite(buf.data(), 1, n, o) != n)
            {
                fclose(o), fclose(f);
                return "failed extracting " + e.path;
            }
            off += n, left -= uint32_t(n), done += n;
            const int pct = int(total ? done * 100 / total : 100);
            if (pct != lastPct)
                printf("\rExtracting %3d%%", pct), fflush(stdout), lastPct = pct;
        }
        fclose(o);
    }
    printf("\n");
    fclose(f);
    return {};
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 2 || !strcmp(argv[1], "-h") || !strcmp(argv[1], "--help"))
    {
        printf("usage: scda-setup <disc.iso | extracted disc folder> [install dir]\n"
               "Builds <install dir>/game from your own Splinter Cell: Double Agent (Xbox 360) disc.\n");
        return argc < 2;
    }
    const fs::path src = argv[1], dir = argc > 2 ? fs::path(argv[2]) : SelfDir(), game = dir / "game";
    std::error_code ec;
    fs::create_directories(game, ec);
    if (ec)
        return Fail("cannot create " + game.string());
    if (fs::is_directory(src))
    {
        if (!fs::exists(src / "SC4_Offline.xex"))
            return Fail("SC4_Offline.xex not found in " + src.string());
        if (fs::weakly_canonical(src) != fs::weakly_canonical(game))
        {
            printf("Copying %s\n", src.c_str());
            fs::copy(src, game, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
            if (ec)
                return Fail("copy failed: " + ec.message());
        }
    }
    else if (std::string err = ExtractIso(src, game); !err.empty())
        return Fail(err);

    printf("Checking SC4_Offline.xex\n");
    if (Sha256File(game / "SC4_Offline.xex") != kExpectedXexSha256)
        return Fail("SC4_Offline.xex does not match the supported version (V1, Title 555307D7)");

    printf("Building SC4_Offline.img\n");
    const fs::path tool = SelfDir() / "scda-xex-dump";
    const std::string cmd = "'" + tool.string() + "' '" + (game / "SC4_Offline.xex").string() + "' --out-img '" +
                            (game / "SC4_Offline.img").string() + "' --out-header '" + (game / "SC4_Offline.xexhdr").string() + "' > /dev/null";
    for (const fs::path& p : { tool, game })
        if (p.string().find('\'') != std::string::npos)
            return Fail("paths with ' are not supported: " + p.string());
    if (system(cmd.c_str()) != 0 || Sha256File(game / "SC4_Offline.img") != kExpectedImageSha256)
        return Fail("failed building SC4_Offline.img from SC4_Offline.xex");
    printf("Done. Start the game with %s/scda.sh\n", dir.c_str());
    return 0;
}
