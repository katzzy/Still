#include "config.h"

#include <array>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <random>

namespace {
using Random = std::mt19937;

std::string mutate(std::string input, Random& random, std::string_view syntax = "%:/\\\"- abcdef0123456789") {
    constexpr size_t maxLength = 1024;
    const auto edits = 1 + random() % 16;
    for (unsigned edit = 0; edit < edits; ++edit) {
        const auto position = random() % (input.size() + 1);
        const bool useSyntax = random() % 2 != 0;
        const auto byte = useSyntax ? syntax[random() % syntax.size()] : static_cast<char>(random() & 0xff);
        switch (random() % 3) {
        case 0:
            if (input.size() < maxLength) input.insert(position, 1, byte);
            break;
        case 1:
            input.erase(position, 1 + random() % 8);
            break;
        case 2:
            if (position < input.size()) input[position] = byte;
            break;
        }
    }
    return input;
}

bool directoryInvariant(std::string_view input) {
    const auto directory = localDirectory(input);
    if (directory.empty()) return true;
    return input.find('\0') == input.npos &&
           directory.size() >= 3 && directory[1] == L':' && directory[2] == L'\\' &&
           directory.find_first_of(L'/') == directory.npos &&
           directory.find(L'\0') == directory.npos &&
           localDirectory(narrow(directory)) == directory;
}

bool launchInvariant(std::string_view input) {
    const auto command = L"Still.exe " + widen(input);
    std::wstring error;
    const auto options = parseLaunchOptions(command.c_str(), error);
    if (!options) return !error.empty();
    return error.empty() && !(options->shell && !options->profile.empty()) &&
           (!options->help || (!options->shell && options->profile.empty() && options->directory.empty())) &&
           (options->directory.empty() || directoryExists(options->directory));
}

bool iniInvariant(const std::string& input) {
    std::wstring error;
    const auto doc = decodeIniDocument(input, error);
    if (!doc) return !error.empty();
    if (!error.empty() || doc->text.contains(L'\0')) return false;
    const auto sections = doc->readSections(error);
    if (!error.empty()) return sections.empty();
    for (const auto& [section, fields] : sections) {
        if (section.empty()) return false;
        for (const auto& [key, value] : fields)
            if (key.empty()) return false;
    }
    return true;
}

bool documentInvariant(std::string input) {
    std::wstring error;
    auto document = decodeConfigDocument(std::move(input), error);
    if (!document) return !error.empty();
    const auto initial = parseConfig(*document, error);
    if (initial.has_value() != error.empty()) return false;
    const auto edited = document->edited({{L"terminal", L"padding", {}, L"7"}}, error);
    if (!edited || !error.empty() || edited->value(L"terminal", L"padding") != L"7" ||
        edited->section(L"shortcuts") != document->section(L"shortcuts")) return false;
    if (!initial) return true;
    const auto strict = parseConfig(*edited, error);
    return strict && error.empty() && strict->padding == 7;
}

bool readNumber(std::string_view text, uint32_t& value) {
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size();
}
}

int main(int argc, char** argv) {
    uint32_t seed = 127355, cases = 20000;
    if (argc > 3 || (argc > 1 && !readNumber(argv[1], seed)) ||
        (argc > 2 && (!readNumber(argv[2], cases) || !cases || cases > 1000000))) {
        std::fputs("Usage: still-config-fuzz [seed] [cases, 1-1000000]\n", stderr);
        return 2;
    }
    const auto systemRoot = environment(L"SystemRoot");
    if (systemRoot.size() < 3) {
        std::fputs("The fuzz fixture needs a Windows system drive.\n", stderr);
        return 2;
    }
    const auto root = narrow(std::wstring_view(systemRoot).substr(0, 3));
    const auto drive = root.substr(0, 1);
    const auto localUri = "file://localhost/" + drive + "%3A/";
    const auto remoteUri = "file://still-fuzz.invalid/" + drive + ":/";
    if (localDirectory(localUri) != widen(root) || !localDirectory(remoteUri).empty() ||
        !localDirectory(localUri + "%00").empty()) {
        std::fputs("The directory parser failed the local, remote, or null-byte seed check.\n", stderr);
        return 1;
    }
    const std::array<std::string, 9> directories{
        "", root, "/" + drive + "/", localUri, remoteUri,
        "file:///" + drive + ":/%E4%B8%AD%20%25", localUri + "%", localUri + "%00",
        localUri + std::string(1024 - localUri.size(), '%'),
    };
    constexpr std::array<std::string_view, 9> launches{
        "", "--help", "--shell cmd", "--shell", "--profile \"Build Tools\"",
        "--shell powershell --profile work", "--profile \"unterminated", "--unknown",
        "--working-directory \".\"",
    };
    const std::array<std::pair<std::string, bool>, 8> documents{{
        {"version = 2", true},
        {"version=2\n[window]\npadding=5\npadding=17\n", false},
        {"\xef\xbb\xbf# note\r\nversion=2\r\n[font]\r\nfont='等宽'\r\n", true},
        {"version=2\n[profiles.Tools]\nexecutable='cmd.exe'\n", true},
        {"version=2\n[keybindings]\n\"terminal.copy\"='Ctrl+Shift+C'\n", true},
        {"\xef\xbb\xbf\xff", false},
        {"\xff\xfe" "x", false},
        {std::string("[terminal]\0", 11), false},
    }};
    for (const auto& [input, decodes] : documents) {
        std::wstring error;
        if (decodeConfigDocument(input, error).has_value() != decodes || !documentInvariant(input)) {
            std::fputs("Configuration document failed an unmutated seed check.\n", stderr);
            return 1;
        }
    }
    constexpr std::array<std::string_view, 4> legacy{
        "[terminal]\npadding=5\npadding=17\n", "[profile:Tools]\nexecutable=cmd.exe\n",
        "\xef\xbb\xbf[shortcuts]\r\ncopy=Ctrl+C\r\n", "[environment:Tools]\nEDITOR=notepad\n"
    };
    std::wstring error;
    const auto duplicates = decodeIniDocument(std::string(legacy.front()), error);
    if (!duplicates || duplicates->readSections(error) !=
        ConfigSections{{L"terminal", {{L"padding", L"5"}, {L"padding", L"17"}}}} || !error.empty()) {
        std::fputs("INI parsing must preserve duplicate fields for import review.\n", stderr);
        return 1;
    }
    Random iniRandom(seed);
    Random random(seed);
    Random documentRandom(seed);
    for (uint32_t i = 0; i < cases; ++i) {
        const auto directory = mutate(directories[random() % directories.size()], random);
        const auto launch = mutate(std::string(launches[random() % launches.size()]), random);
        if (!directoryInvariant(directory) || !launchInvariant(launch)) {
            std::fprintf(stderr, "Configuration fuzz invariant failed. Seed %u, case %u.\n", seed, i + 1);
            return 1;
        }
        const auto ini = legacy[iniRandom() % legacy.size()];
        if (!iniInvariant(mutate(std::string(ini), iniRandom, "[];=\r\n abcdef0123456789"))) {
            std::fprintf(stderr, "INI invariant failed. Seed %u, case %u.\n", seed, i + 1);
            return 1;
        }
        const auto& seedDocument = documents[documentRandom() % documents.size()].first;
        const auto document = mutate(seedDocument, documentRandom, "%:/\\\"-[]=;\r\n abcdef0123456789");
        if (!documentInvariant(document)) {
            std::fprintf(stderr, "Configuration document invariant failed. Seed %u, case %u.\n", seed, i + 1);
            return 1;
        }
    }
    std::printf("Configuration fuzz seed %u passed %u cases per parser.\n", seed, cases);
    return 0;
}
