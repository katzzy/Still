#include "terminal_graphics.h"
#include "terminal_graphics_util.h"
#include "terminal_vt.h"
#include "kitty_image.h"

#include <utility>

using namespace still::graphics_protocol;


namespace {

std::string encodeBase64(std::span<const uint8_t> bytes) {
    DWORD length = 0;
    constexpr auto flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
    if (!CryptBinaryToStringA(bytes.data(), static_cast<DWORD>(bytes.size()), flags, nullptr, &length)) return {};
    std::string result(length, '\0');
    if (!CryptBinaryToStringA(bytes.data(), static_cast<DWORD>(bytes.size()), flags, result.data(), &length)) return {};
    result.resize(length);
    return result;
}

using KittyKeys = std::array<std::string_view, 128>;

KittyKeys kittyKeys(std::string_view text) {
    KittyKeys keys{};
    while (!text.empty()) {
        const auto field = part(text, ',');
        if (field.size() >= 3 && field[1] == '=' && static_cast<unsigned char>(field[0]) < keys.size())
            keys[static_cast<unsigned char>(field[0])] = field.substr(2);
    }
    return keys;
}

std::vector<uint8_t> sharedImage(const KittyKeys& keys, std::string_view encodedName) {
    if (encodedName.size() > 4096) return {};
    const auto name = base64(encodedName);
    if (std::ranges::find(name, 0) != name.end()) return {};
    const auto path = widen(still::view({name.data(), name.size()}));
    if (path.empty()) return {};
    const HANDLE mapping = OpenFileMappingW(FILE_MAP_READ, FALSE, path.c_str());
    if (!mapping) return {};
    const auto offset = number(keys['O']);
    size_t length = number(keys['S']);
    const auto format = number(keys['f'], 32);
    if (!length && keys['o'].empty() && format != 100) {
        const auto width = number(keys['s']), height = number(keys['v']);
        if (width && height && width <= 8192 && height <= 8192)
            length = size_t{width} * height * std::max(1u, format / 8);
    }
    if (length > still::ImageBytesPerSession) {
        CloseHandle(mapping);
        return {};
    }
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    const auto aligned = offset - offset % system.dwAllocationGranularity;
    const auto remainder = offset - aligned;
    const auto* region = static_cast<const uint8_t*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, aligned,
        length ? length + remainder : 0));
    CloseHandle(mapping);
    if (!region) return {};
    const auto unmap = [](const uint8_t* view) { UnmapViewOfFile(view); };
    const std::unique_ptr<const uint8_t, decltype(unmap)> cleanup(region, unmap);
    if (!length) {
        MEMORY_BASIC_INFORMATION info{};
        if (!VirtualQuery(region, &info, sizeof(info)) || remainder >= info.RegionSize ||
            info.RegionSize - remainder > still::ImageBytesPerSession) return {};
        length = info.RegionSize - remainder;
    }
    return {region + remainder, region + remainder + length};
}

std::string kittyId(const KittyKeys& keys) {
    std::string result;
    for (const auto key : {'i', 'I', 'p'}) {
        if (!number(keys[key])) continue;
        if (!result.empty()) result += ',';
        result += key;
        result += '=';
        result += keys[key];
    }
    return result;
}

std::string_view supportedKittyKeys(char action) {
    switch (action) {
    case 't': case 'q': return "ftsvSOoN";
    case 'T': return "ftsvSOoNxywhXYcrCUzPQHVp";
    case 'p': return "xywhXYcrCUzPQHVp";
    case 'd': return "dxyrzp";
    case 'f': return "ftsvSOoNxycrzXY";
    case 'c': return "crxywhXYC";
    case 'a': return "srzcv";
    default: return {};
    }
}

bool supportedKittyValue(char action, char key, std::string_view value) {
    if (value.empty() || value == "0") return false;
    if (key == 't') return value == "f" || value == "t" || value == "s";
    if (key == 'f') return value == "24" || value == "100" ||
        (action != 'f' && (value == "8" || value == "16"));
    if (key == 'o') return value == "z";
    if (key == 'd') return value.size() == 1 && std::string_view("AcCfFiInNpPqQrRxXyYzZ").find(value) != value.npos;
    if (key == 'C' || key == 'U' || (key == 'X' && action == 'f')) return value == "1";
    if (key == 's' && action == 'a') return value == "1" || value == "2" || value == "3";
    if (key == 'z' || key == 'H' || key == 'V') {
        int32_t signedValue = 0;
        const auto end = value.data() + value.size();
        const auto parsed = std::from_chars(value.data(), end, signedValue);
        return parsed.ec == std::errc{} && parsed.ptr == end && signedValue != 0;
    }
    return number(value) != 0;
}

}

void TerminalGraphics::handleKitty(Terminal& session, std::string_view sequence) {
    auto payload = sequence;
    auto control = part(payload, ';');
    auto keys = kittyKeys(control);
    auto action = keys['a'].empty() ? "t" : keys['a'];
    const auto reply = [&](std::string fields, std::string_view status) {
        const auto quiet = number(keys['q']);
        if (fields.empty() || quiet >= 2 || (quiet == 1 && status == "OK")) return;
        std::string response = "\x1b_G" + fields + ";";
        response += status;
        session.send(response + "\x1b\\", Terminal::InputPriority::Reply);
    };
    if (action == "q" && !keys['e'].empty()) {
        if (!number(keys['i']) || !keys['I'].empty()) {
            reply(kittyId(keys), "EINVAL:Invalid feature query image ID");
            return;
        }
        auto fields = "i=" + std::string(keys['i']);
        if (keys['e'].size() == 1) {
            const auto target = keys['e'].front();
            const auto supported = supportedKittyKeys(target);
            if (!supported.empty()) {
                fields += ",e=";
                fields += target;
                for (const char key : supported) {
                    if (!supportedKittyValue(target, key, keys[key])) continue;
                    fields += ',';
                    fields += key;
                    fields += '=';
                    fields += keys[key];
                }
            }
        }
        reply(std::move(fields), "OK");
        return;
    }
    std::optional<Transfer> assembled;
    if (indexedTransfer_) {
        const auto continuation = keys['a'].empty() && keys['f'].empty() && keys['i'].empty() &&
                                  keys['I'].empty() && keys['t'].empty() && !keys['m'].empty();
        if (continuation) {
            if (payload.size() > EncodedLimit - indexedTransfer_->payload.size()) {
                const auto previous = kittyKeys(indexedTransfer_->options);
                if (number(previous['q']) < 2 && !kittyId(previous).empty())
                    session.send("\x1b_G" + kittyId(previous) + ";ENOSPC:Image data exceeds the session limit\x1b\\",
                                 Terminal::InputPriority::Reply);
                indexedTransfer_.reset();
                return;
            }
            indexedTransfer_->payload.append(payload);
            if (keys['m'] == "1") return;
            assembled = std::exchange(indexedTransfer_, std::nullopt);
            const auto quiet = keys['q'];
            control = assembled->options;
            payload = assembled->payload;
            keys = kittyKeys(control);
            keys['m'] = "0";
            if (!quiet.empty()) keys['q'] = quiet;
            action = keys['a'].empty() ? "t" : keys['a'];
        } else indexedTransfer_.reset();
    }
    const auto transmit = action == "t" || action == "T" || action == "q" || action == "f";
    const bool indexed = transmit && (keys['f'] == "8" || keys['f'] == "16");
    auto terminal = session.terminal_;
    const auto graphics = [&] {
        return data<GhosttyKittyGraphics>(terminal, GHOSTTY_TERMINAL_DATA_KITTY_GRAPHICS);
    };
    const auto animatingIndexed = [&] {
        if (indexed) return true;
        const auto id = number(keys['i']);
        if (!id || indexed_.empty()) return false;
        const auto image = ghostty_kitty_graphics_image(graphics(), id);
        uint64_t generation = 0;
        return image && ghostty_kitty_graphics_image_get(image, GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_GENERATION,
                                                         &generation) == GHOSTTY_SUCCESS &&
               indexed_.contains(generation);
    };
    if ((action == "f" || action == "a" || action == "c") && animatingIndexed()) {
        reply(kittyId(keys), "EINVAL:Animation frames cannot use indexed colors");
        return;
    }
    const auto medium = keys['t'];
    const bool shared = transmit && medium == "s";
    const bool file = transmit && (medium == "f" || medium == "t");
    if (!indexed && !shared && !file) {
        feed(session.terminal_, "\x1b_G" + std::string(sequence) + "\x1b\\");
        return;
    }
    if (indexed && (medium.empty() || medium == "d") && keys['m'] == "1") {
        indexedTransfer_ = Transfer{std::string(control), std::string(payload)};
        return;
    }
    std::vector<uint8_t> bytes;
    if (shared) bytes = sharedImage(keys, payload);
    else if (file) {
        const auto name = base64(payload);
        bytes = still::readKittyImage(still::view({name.data(), name.size()}),
                                      number(keys['O']), number(keys['S']), medium == "t");
    } else if (medium.empty() || medium == "d") bytes = base64(payload);
    if (bytes.empty()) {
        reply(kittyId(keys), medium.empty() || medium == "d"
            ? "EINVAL:Invalid image data" : "EBADF:Failed to read image file");
        return;
    }
    const bool anonymous = keys['i'].empty() && keys['I'].empty();
    uint32_t id = number(keys['i']);
    if (indexed) {
        const auto width = number(keys['s']), height = number(keys['v']);
        const unsigned channels = keys['f'] == "16" ? 2 : 1;
        const auto count = size_t{width} * height;
        if (!count || count > still::ImageBytesPerSession / 4 || width > 8192 || height > 8192 ||
            (!keys['o'].empty() && keys['o'] != "z")) {
            reply(kittyId(keys), "EINVAL:Invalid indexed image dimensions or compression");
            return;
        }
        if (keys['o'] == "z") bytes = still::inflateKittyImage(bytes, count * channels, shared && !number(keys['S']));
        if (bytes.size() != count * channels) {
            reply(kittyId(keys), "EINVAL:Incorrect indexed image data length");
            return;
        }
        bytes.resize(count * 4);
        for (size_t pixel = count; pixel-- > 0;) {
            const auto index = bytes[pixel * channels];
            const auto opacity = channels == 2 ? bytes[pixel * channels + 1] : uint8_t{255};
            bytes[pixel * 4] = index;
            bytes[pixel * 4 + 1] = 0;
            bytes[pixel * 4 + 2] = 0;
            bytes[pixel * 4 + 3] = opacity;
        }
        if (anonymous && action != "q") {
            const auto storage = graphics();
            do { id = nextKittyId_--; } while (ghostty_kitty_graphics_image(storage, id));
        }
        if (action == "q") {
            if (id && keys['I'].empty()) reply(kittyId(keys), "OK");
            else reply(kittyId(keys), "EINVAL:Invalid query image ID");
            return;
        }
    }

    std::string header;
    const auto append = [&](std::string_view field) {
        if (!header.empty()) header += ',';
        header += field;
    };
    auto remaining = control;
    while (!remaining.empty()) {
        const auto field = part(remaining, ',');
        if (field.starts_with("O=") || field.starts_with("m=") || field.starts_with("q=")) continue;
        if (field.starts_with("S=") && (keys['f'] != "100" || keys['o'] != "z")) continue;
        if (indexed && (field.starts_with("f=") || field.starts_with("o="))) continue;
        append(field.starts_with("t=") ? "t=d" : field);
    }
    if (indexed) {
        append("f=32");
        if (anonymous && id) append("i=" + std::to_string(id));
    }
    const bool captureId = indexed && !keys['I'].empty();
    const auto quiet = captureId ? "q=0" : anonymous && indexed ? "q=2" :
        "q=" + std::string(keys['q'].empty() ? "0" : keys['q']);
    append(quiet);
    const auto encoded = encodeBase64(bytes);
    if (encoded.empty()) {
        reply(kittyId(keys), "EBADF:Failed to read image file");
        return;
    }
    if (action == "q") {
        feed(terminal, "\x1b_G" + header + ";" + encoded + "\x1b\\");
        return;
    }
    uint64_t priorGeneration = 0;
    if (indexed && id) {
        if (const auto previous = ghostty_kitty_graphics_image(graphics(), id)) {
            ghostty_kitty_graphics_image_get(previous, GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_GENERATION, &priorGeneration);
        }
    }
    std::string response;
    struct ResetCapture {
        std::string*& pointer;
        ~ResetCapture() { pointer = nullptr; }
    } reset{session.kittyReply_};
    if (captureId) session.kittyReply_ = &response;
    for (size_t offset = 0; offset < encoded.size(); offset += 4096) {
        const auto chunk = std::string_view(encoded).substr(offset, 4096);
        auto command = "\x1b_G" + (offset ? quiet : header);
        command += offset + chunk.size() < encoded.size() ? ",m=1;" : ",m=0;";
        command += chunk;
        feed(terminal, command + "\x1b\\");
    }
    session.kittyReply_ = nullptr;
    if (captureId && response.starts_with("\x1b_G")) {
        std::string_view value(response);
        value.remove_prefix(3);
        const auto fields = kittyKeys(part(value, ';'));
        if (value.starts_with("OK")) id = number(fields['i']);
        const auto originalQuiet = number(keys['q']);
        if (originalQuiet == 0 || (originalQuiet == 1 && !id))
            session.send(response, Terminal::InputPriority::Reply);
    }
    if (!indexed || !id) return;
    const auto storage = graphics();
    const auto active = screen(terminal);
    std::erase_if(indexed_, [&](const auto& entry) {
        if (entry.second.screen != active) return false;
        uint64_t generation = 0;
        const auto image = ghostty_kitty_graphics_image(storage, entry.second.id);
        return !image || ghostty_kitty_graphics_image_get(image, GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_GENERATION,
                                                          &generation) != GHOSTTY_SUCCESS || generation != entry.first;
    });
    if (const auto image = ghostty_kitty_graphics_image(storage, id)) {
        uint64_t generation = 0;
        if (ghostty_kitty_graphics_image_get(image, GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_GENERATION, &generation)
            == GHOSTTY_SUCCESS && generation != priorGeneration) indexed_[generation] = {id, active};
    }
}
