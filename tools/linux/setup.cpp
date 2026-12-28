// scda-setup (Linux): the installer's job without the GUI. Reads the player's Xbox 360 disc image
// (or a folder already extracted from it), copies the files to <install>/game, checks
// SC4_Offline.xex, then runs scda-xex-dump (next to this tool) to build SC4_Offline.img and
// SC4_Offline.xexhdr. Same checks as tools/installer/installer.cpp.
//   scda-setup <disc.iso | extracted folder> [install dir, default: this tool's folder]
// RecompLauncher (recomplauncher.json, same arguments as SCDA_Setup.exe):
//   scda-setup --prepare --game=<disc.iso> --data=<folder>   sets the game up in folder, "progress 0.4 Text" lines
//   scda-setup --play --data=<folder>                        starts it
#include <platform/sha256.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

#ifndef SCDA_VERSION
#define SCDA_VERSION "dev"
#endif

namespace fs = std::filesystem;

namespace
{
const char* kExpectedXexSha256 = "86d32713b57feb6631f0810a9416046beb3a2157084498e61f5b59b669e82a93";
const char* kExpectedImageSha256 = "01193b2556abc03506ad9c0d40f30b04ce27d027e27a59cf786eeb90b53aea4e";
constexpr uint32_t kSector = 2048;
constexpr uint64_t kXgdBases[] = { 0, 0x18300000, 0xFD90000, 0x2080000 }; // xiso, XGD3, XGD2, XGD1

bool g_prepare; // --prepare: whole "progress <0-1> <text>" lines instead of a counter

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
            {
                if (g_prepare)
                    printf("progress %.3f Copying the game from your disc\n", pct * 0.0095);
                else
                    printf("\rExtracting %3d%%", pct);
                fflush(stdout), lastPct = pct;
            }
        }
        fclose(o);
    }
    if (!g_prepare)
        printf("\n");
    fclose(f);
    return {};
}

void Step(double at, const char* text)
{
    if (g_prepare)
        printf("progress %.3f %s\n", at, text);
    else
        printf("%s\n", text);
    fflush(stdout);
}

// Checks game/SC4_Offline.xex and builds SC4_Offline.img from it. Returns an error message, empty on success.
std::string BuildImage(const fs::path& game)
{
    Step(0.955, "Checking SC4_Offline.xex");
    if (Sha256File(game / "SC4_Offline.xex") != kExpectedXexSha256)
        return "SC4_Offline.xex does not match the supported version (V1, Title 555307D7)";
    Step(0.965, "Building SC4_Offline.img");
    const std::string tool = SelfDir() / "scda-xex-dump", xex = game / "SC4_Offline.xex", img = game / "SC4_Offline.img",
                      header = game / "SC4_Offline.xexhdr";
    int status = -1;
    if (const pid_t pid = fork(); pid == 0)
    {
        if (!freopen("/dev/null", "w", stdout))
            _exit(127);
        execl(tool.c_str(), tool.c_str(), xex.c_str(), "--out-img", img.c_str(), "--out-header", header.c_str(), nullptr);
        _exit(127);
    }
    else if (pid > 0)
        waitpid(pid, &status, 0);
    if (status != 0 || Sha256File(img) != kExpectedImageSha256)
    {
        std::error_code ec;
        fs::remove(img, ec); // never leave a bad image that looks like a finished setup
        return "failed building SC4_Offline.img from SC4_Offline.xex";
    }
    return {};
}

// Copies one program file into place. Through a temporary name: a running program cannot be overwritten.
bool PutFile(const fs::path& from, const fs::path& to)
{
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    const fs::path tmp = to.string() + ".new";
    fs::copy_file(from, tmp, fs::copy_options::overwrite_existing, ec);
    if (!ec)
        fs::rename(tmp, to, ec);
    return !ec;
}

// A new release only replaces the program; the game data stay and the disc is not needed.
int Prepare(const std::string& iso, const fs::path& dir)
{
    if (dir.empty())
        return Fail("--prepare needs --data=<folder>"), 2;
    g_prepare = true;
    const fs::path game = dir / "game", version = dir / "version.txt", self = SelfDir();
    const bool haveGame = fs::exists(game / "SC4_Offline.img");
    std::string have;
    std::ifstream(version) >> have;
    if (haveGame && have == SCDA_VERSION && fs::exists(dir / "scda"))
    {
        Step(1, "Already set up");
        return 0;
    }
    std::error_code ec;
    fs::remove(version, ec); // written again only when this run finishes
    fs::create_directories(game, ec);
    if (ec)
        return Fail("cannot create " + game.string());
    if (!haveGame)
    {
        if (iso.empty())
            return Fail("Pick your Splinter Cell: Double Agent disc image again on the game's page.");
        if (std::string err = ExtractIso(iso, game); !err.empty())
            return Fail(err);
        if (std::string err = BuildImage(game); !err.empty())
            return Fail(err);
    }
    Step(0.98, "Copying the program");
    if (!PutFile(self / "scda", dir / "scda"))
        return Fail("cannot write " + (dir / "scda").string());
    for (const auto& lib : fs::directory_iterator(self / "lib", ec))
        if (!PutFile(lib.path(), dir / "lib" / lib.path().filename()))
            return Fail("cannot write " + (dir / "lib" / lib.path().filename()).string());
    if (ec)
        return Fail("cannot read " + (self / "lib").string());
    std::ofstream out(version);
    out << SCDA_VERSION << "\n";
    out.close();
    if (!out)
        return Fail("cannot write " + version.string());
    Step(1, "Ready to play");
    return 0;
}

// Becomes the game (exec), so the launcher sees its exit code and can stop it. 2 = not set up yet.
int Play(const fs::path& dir)
{
    if (dir.empty() || !fs::exists(dir / "scda") || !fs::exists(dir / "game" / "SC4_Offline.img"))
        return 2;
    const char* old = getenv("LD_LIBRARY_PATH");
    setenv("LD_LIBRARY_PATH", ((dir / "lib").string() + (old && *old ? std::string(":") + old : "")).c_str(), 1);
    setenv("DXVK_LOG_PATH", dir.c_str(), 0);
    setenv("SCDA_NO_UPDATE_CHECK", "1", 1); // the launcher brings the updates
    if (chdir(dir.c_str()) == 0)
        execl((dir / "scda").c_str(), "scda", nullptr);
    return Fail("cannot start " + (dir / "scda").string());
}
} // namespace

int main(int argc, char** argv)
{
    bool prepare = false, play = false;
    std::string iso, data;
    for (int i = 1; i < argc; i++)
    {
        prepare |= !strcmp(argv[i], "--prepare");
        play |= !strcmp(argv[i], "--play");
        if (!strncmp(argv[i], "--game=", 7))
            iso = argv[i] + 7;
        if (!strncmp(argv[i], "--data=", 7))
            data = argv[i] + 7;
    }
    if (prepare || play)
    {
        const fs::path dir = data.empty() ? fs::path() : fs::absolute(data);
        return prepare ? Prepare(iso, dir) : Play(dir);
    }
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

    if (std::string err = BuildImage(game); !err.empty())
        return Fail(err);
    printf("Done. Start the game with %s/scda.sh\n", dir.c_str());
    return 0;
}
