// Russian text (#43): .int files in game\Localization\RUS (any subfolder), one per localization
// package, named like the package's last path part (Localization\PreGameMenus -> PreGameMenus.int;
// .int, .rus, .rut and .txt are read), and .rus files in game\System\Localization (the PC version's
// folder). UTF-16 with BOM, UTF-8, or Windows-1251 without BOM.
// Lines: [Section], Key=Value (a value in double quotes loses them; \n is a line break), ; or // comments.
// tools/loc_template.py writes the English files from the game as templates.
#include <platform/win32_compat.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include <runtime.h>
#include <localization.h>
#include <settings.h>

namespace
{
std::string Lower(std::string s)
{
    for (char& c : s)
        c = char(tolower(uint8_t(c)));
    return s;
}

// Windows-1251 0x80-0xFF -> Unicode.
const char16_t kCp1251[128] = { 0x0402, 0x0403, 0x201A, 0x0453, 0x201E, 0x2026, 0x2020, 0x2021, 0x20AC, 0x2030, 0x0409, 0x2039, 0x040A,
    0x040C, 0x040B, 0x040F, 0x0452, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x0098, 0x2122, 0x0459, 0x203A, 0x045A, 0x045C,
    0x045B, 0x045F, 0x00A0, 0x040E, 0x045E, 0x0408, 0x00A4, 0x0490, 0x00A6, 0x00A7, 0x0401, 0x00A9, 0x0404, 0x00AB, 0x00AC, 0x00AD, 0x00AE,
    0x0407, 0x00B0, 0x00B1, 0x0406, 0x0456, 0x0491, 0x00B5, 0x00B6, 0x00B7, 0x0451, 0x2116, 0x0454, 0x00BB, 0x0458, 0x0405, 0x0455, 0x0457,
    0x0410, 0x0411, 0x0412, 0x0413, 0x0414, 0x0415, 0x0416, 0x0417, 0x0418, 0x0419, 0x041A, 0x041B, 0x041C, 0x041D, 0x041E, 0x041F, 0x0420,
    0x0421, 0x0422, 0x0423, 0x0424, 0x0425, 0x0426, 0x0427, 0x0428, 0x0429, 0x042A, 0x042B, 0x042C, 0x042D, 0x042E, 0x042F, 0x0430, 0x0431,
    0x0432, 0x0433, 0x0434, 0x0435, 0x0436, 0x0437, 0x0438, 0x0439, 0x043A, 0x043B, 0x043C, 0x043D, 0x043E, 0x043F, 0x0440, 0x0441, 0x0442,
    0x0443, 0x0444, 0x0445, 0x0446, 0x0447, 0x0448, 0x0449, 0x044A, 0x044B, 0x044C, 0x044D, 0x044E, 0x044F };

// UTF-8 -> UTF-16; false if the bytes are not valid UTF-8.
bool FromUtf8(const std::string& in, std::u16string& out)
{
    out.clear();
    for (size_t i = 0; i < in.size();)
    {
        const uint8_t c = uint8_t(in[i]);
        uint32_t cp, n;
        if (c < 0x80)
            cp = c, n = 1;
        else if ((c & 0xE0) == 0xC0)
            cp = c & 0x1F, n = 2;
        else if ((c & 0xF0) == 0xE0)
            cp = c & 0x0F, n = 3;
        else if ((c & 0xF8) == 0xF0)
            cp = c & 0x07, n = 4;
        else
            return false;
        if (i + n > in.size())
            return false;
        for (uint32_t k = 1; k < n; k++)
        {
            const uint8_t cc = uint8_t(in[i + k]);
            if ((cc & 0xC0) != 0x80)
                return false;
            cp = cp << 6 | (cc & 0x3F);
        }
        if (cp >= 0x10000)
            out += char16_t(0xD800 + ((cp - 0x10000) >> 10)), out += char16_t(0xDC00 + ((cp - 0x10000) & 0x3FF));
        else
            out += char16_t(cp);
        i += n;
    }
    return true;
}

std::u16string Decode(const std::string& bytes)
{
    std::u16string text;
    const auto* b = (const uint8_t*)bytes.data();
    if (bytes.size() >= 2 && ((b[0] == 0xFF && b[1] == 0xFE) || (b[0] == 0xFE && b[1] == 0xFF)))
    {
        const bool le = b[0] == 0xFF;
        for (size_t i = 2; i + 1 < bytes.size(); i += 2)
            text += char16_t(le ? (b[i] | b[i + 1] << 8) : (b[i] << 8 | b[i + 1]));
        return text;
    }
    const size_t skip = bytes.size() >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF ? 3 : 0;
    if (FromUtf8(bytes.substr(skip), text))
        return text;
    text.clear();
    for (uint8_t c : bytes)
        text += c < 0x80 ? char16_t(c) : kCp1251[c - 0x80];
    return text;
}

std::string Ascii(const std::u16string& s)
{
    std::string out;
    for (char16_t c : s)
        out += c < 0x80 ? char(tolower(c)) : '?';
    return out;
}

std::u16string Trim(const std::u16string& s)
{
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == 0xFEFF))
        a++;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r'))
        b--;
    return s.substr(a, b - a);
}

// package (lower) -> "section\nkey" (lower) -> text
using Table = std::map<std::string, std::map<std::string, std::u16string>>;

// dir/name in any case (Linux file systems tell Rus and RUS apart).
std::filesystem::path Child(const std::filesystem::path& dir, const std::string& name)
{
    std::error_code ec;
    for (auto it = std::filesystem::directory_iterator(dir, ec); !ec && it != std::filesystem::directory_iterator(); it.increment(ec))
        if (Lower(it->path().filename().string()) == Lower(name))
            return it->path();
    return dir / name;
}

// Reads every file under dir whose extension is in exts (";.rus;" form) into the table.
void LoadDir(Table& table, const std::filesystem::path& dir, const std::string& exts)
{
    std::error_code ec;
    size_t files = 0, entries = 0;
    for (auto it = std::filesystem::recursive_directory_iterator(dir, ec); !ec && it != std::filesystem::recursive_directory_iterator();
         it.increment(ec))
    {
        if (!it->is_regular_file(ec))
            continue;
        const std::string ext = Lower(it->path().extension().string());
        if (exts.find(";" + ext + ";") == std::string::npos)
            continue;
        std::ifstream in(it->path(), std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        auto& package = table[Lower(it->path().stem().string())];
        files++;
        const std::u16string text = Decode(bytes);
        std::string section;
        for (size_t p = 0; p < text.size();)
        {
            size_t e = text.find(u'\n', p);
            if (e == std::u16string::npos)
                e = text.size();
            const std::u16string line = Trim(text.substr(p, e - p));
            p = e + 1;
            if (line.empty() || line[0] == ';' || (line.size() > 1 && line[0] == '/' && line[1] == '/'))
                continue;
            if (line[0] == '[')
            {
                const size_t close = line.find(u']');
                section = Ascii(line.substr(1, close == std::u16string::npos ? std::u16string::npos : close - 1));
                continue;
            }
            const size_t eq = line.find(u'=');
            if (eq == std::u16string::npos)
                continue;
            std::u16string value = Trim(line.substr(eq + 1));
            if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
                value = value.substr(1, value.size() - 2);
            for (size_t n; (n = value.find(u"\\n")) != std::u16string::npos;) // like the game's own loader
                value.replace(n, 2, u"\n");
            package[section + "\n" + Ascii(Trim(line.substr(0, eq)))] = value;
            entries++;
        }
    }
    RuntimeLog("[loc] Russian: %zu files, %zu strings from %s\n", files, entries, dir.string().c_str());
}

Table Load()
{
    Table table;
    char exe[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    const auto game = std::filesystem::path(exe).parent_path() / "game";
    // The PC version's layout (GitHub #8): every language in one folder, <package>.int is the English one,
    // so only .rus counts there. Localization\RUS is read second and wins.
    LoadDir(table, Child(Child(game, "System"), "Localization"), ";.rus;");
    LoadDir(table, Child(Child(game, "Localization"), "RUS"), ";.int;.rus;.rut;.txt;");
    return table;
}
} // namespace

bool RussianText(const std::u16string& package, const std::u16string& section, const std::u16string& key, std::u16string& out)
{
    if (!RussianLanguage())
        return false;
    static const Table table = Load();
    std::string name = Ascii(package);
    if (const size_t slash = name.find_last_of("\\/"); slash != std::string::npos)
        name = name.substr(slash + 1);
    const auto pkg = table.find(name);
    if (pkg == table.end())
        return false;
    const auto it = pkg->second.find(Ascii(section) + "\n" + Ascii(key));
    if (it == pkg->second.end())
        return false;
    out = it->second;
    return true;
}
