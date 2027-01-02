void testGraphicsTransport(HWND window, const Config& config, const std::filesystem::path& scratch) {
    std::wstring module(32768, L'\0');
    const auto size = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()));
    require(size && size < module.size(), "Resolve graphics probe executable");
    module.resize(size);
    LaunchProfile profile{L"Graphics probe", module, L"--graphics-probe", scratch.wstring()};
    std::string output;
    Terminal probe(window, 9, config, profile.directory, std::nullopt, &profile);
    TerminalTestAccess::recordOutput(probe, output);
    probe.start();
    waitUntil([&] { return probe.finished() || screen(probe).find(L"STILL_GRAPHICS_READY") != std::wstring::npos; },
              "Graphics probe emits queries and images");
    require(!probe.finished(), "Graphics probe waits for terminal replies");
    waitUntil([&] { return probe.frame().images().size() == 2; }, "Both ConPTY image protocols reach the frame");
    const auto images = probe.frame().images();
    require(images.size() == 2 && images[0].pixels->bgra == std::vector<uint8_t>{0, 0, 255, 255} &&
            images[1].row == 1 && images[1].width == 8 && images[1].height == 8,
            "ConPTY displays both protocols selected after capability queries");
    require(probe.paste(ProbeEnd, false) == PasteResult::Queued, "Send graphics probe completion marker");
    waitUntil([&] { return probe.finished(); }, "Graphics probe reads its replies");
    require(probe.status() == L"Graphics probe exited (0).", "Graphics probe exits successfully");
    std::ifstream file(scratch / L"graphics-replies.txt", std::ios::binary);
    std::string cursor;
    std::getline(file, cursor);
    const std::string replies{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    const auto printWire = [](std::string_view label, std::string_view bytes) {
        std::cerr << label;
        for (unsigned char c : bytes) {
            if (c >= 32 && c < 127) std::cerr << c;
            else std::cerr << '<' << static_cast<unsigned>(c) << '>';
        }
        std::cerr << '\n';
    };
    printWire("ConPTY output: ", output);
    printWire("Child replies: ", replies);
    std::cerr << "Child cursor after images: " << cursor << '\n';
    require(replies.find("\x1b_Gi=126,e=T,C=1,U=1;OK\x1b\\") != replies.npos,
            "Kitty features are reported through ConPTY");
    require(cursor == "1,1", "ConPTY synchronizes its cursor after the Sixel and iTerm2 images");
}

void testSlowImageJobs(HWND window, const Config& config) {
    Terminal one(window, 10, config, L""), two(window, 11, config, L"");
    constexpr std::string_view image = "\x1b]1337;File=inline=1;doNotMoveCursor=1:"
        "R0lGODlhAQABAIAAAAAAAAAA/ywAAAAAAQABAAACAkwBADs=\x07";
    constexpr auto variable = L"STILL_TEST_STALLED_IMAGE_WORKER";
    struct RestoreDelay {
        ~RestoreDelay() { SetEnvironmentVariableW(L"STILL_TEST_STALLED_IMAGE_WORKER", nullptr); }
    } restore;
    require(SetEnvironmentVariableW(variable, L"1") != FALSE, "Enable the stalled decoder fixture");
    const auto start = GetTickCount64();
    TerminalTestAccess::output(one, std::string(image) + "\x1b[2;1HMEDIA_ONE");
    TerminalTestAccess::output(two, std::string(image) + "\x1b[2;1HMEDIA_TWO");
    require(screen(one).find(L"MEDIA_ONE") != std::wstring::npos &&
            screen(two).find(L"MEDIA_TWO") != std::wstring::npos && GetTickCount64() - start < 400,
            "Same-read text appears while both decoder processes are stalled");
    require(one.frame().images().empty() && two.frame().images().empty() &&
            one.frameDelay() && two.frameDelay(), "Stalled images stay pending without blocking either session");
    waitUntil([&] {
        one.frame();
        two.frame();
        return !one.frameDelay() && !two.frameDelay();
    }, "The watchdog retires both stalled decoder processes", 2500);
    require(SetEnvironmentVariableW(variable, nullptr) != FALSE, "Restore normal decoder execution");
    TerminalTestAccess::output(one, "\x1b[H" + std::string(image));
    waitUntil([&] { return !one.frame().images().empty(); }, "A healthy image can decode after both timeouts");
}

void testLargeDownload(HWND window, const Config& config) {
    Terminal term(window, 10, config, L"");
    const std::vector<uint8_t> bytes(still::ImageBytesPerSession, 0x5A);
    const auto encoded = still::graphics_protocol::encodeBase64(bytes);
    TerminalTestAccess::output(term, "\x1b]1337;File=:" + encoded + "\x07");
    TerminalTestAccess::output(term, "\x1b]1337;File=:QQ==\x07");
    auto download = term.takeDownload();
    require(download && download->bytes == bytes && !term.takeDownload(),
            "A full-size iTerm2 download survives a second request while its slot is occupied");
}

void testInlineGraphics(HWND window, const Config& config) {
    Terminal term(window, 10, config, L"");
    require(TerminalTestAccess::resizeGrid(term, 20, 6), "Resize grid for inline graphics");
    const auto write = [&](std::string_view bytes) { TerminalTestAccess::output(term, bytes); };
    write("\x1b[2;2H\x90" "0;1q\"1;1;9;2#2;1;120;50;100!9@\x9c");
    require(term.frame().images().size() == 1 && term.frame().images()[0].column == 1 &&
            term.frame().images()[0].pixels->bgra[2] == 255 && term.frame().images()[0].pixels->bgra[39] == 0,
            "Sixel parses C1 strings, the HLS palette, repeat counts and transparency");
    write("\x1b[2;2H\x1b[X");
    require(term.frame().images().size() == 1 && term.frame().images()[0].column == 2 &&
            term.frame().images()[0].sourceX == 8,
            "Erasing a Sixel cell leaves the part in the next cell");
    write("\x1b[2;2H\x1b[@");
    require(term.frame().images().size() == 1 && term.frame().images()[0].column == 3 &&
            term.frame().images()[0].sourceX == 8, "Inserting a character moves Sixel pixels without recropping");
    write("\x1b[P");
    require(term.frame().images().size() == 1 && term.frame().images()[0].column == 2,
            "Deleting a character shifts Sixel pixels back");
    write("\x1b[?1049h");
    require(term.frame().images().empty(), "The alternate screen starts without primary-screen Sixel images");
    write("\x1b[?1049l");
    require(term.frame().images().size() == 1, "Leaving the alternate screen restores primary-screen images");
    write("\x1b[H\x1b[2J\x1b]1337;MultipartFile=inline=1;width=1;height=1;doNotMoveCursor=1\x07");
    write("\x1b]1337;FilePart=R0lGODlhAQABAIAAAP8AAAAA/yH/C05FVFNDQVBFMi4wAwEAAAAh+QQEDwAAACwA\x1b\\");
    require(term.frame().images().empty(), "No iTerm2 image is shown before the end of a multipart transfer");
    write("\x1b]1337;FilePart=AAAAAQABAAACAkQBACH5BAQPAAAALAAAAAABAAEAAAICTAEAOw==\x07"
          "\x1b]1337;FileEnd\x1b");
    write("\\");
    waitUntil([&] { return !term.frame().images().empty(); }, "The multipart GIF finishes decoding");
    require(term.frame().images().size() == 1 && term.frame().images()[0].pixels->bgra[2] == 255 &&
            term.frameDelay() > 0, "iTerm2 joins multipart data and schedules animated GIF frames");
    waitUntil([&] {
        const auto images = term.frame().images();
        return !images.empty() && images[0].pixels->bgra[0] == 255;
    }, "The GIF advances without additional terminal output");
    write("\x1b]1337;File=name=Li5cY2hlY2sudHh0:QQ==\x07");
    const auto download = term.takeDownload();
    require(download && download->name == L".._check.txt" && download->bytes == std::vector<uint8_t>{'A'},
            "iTerm2 downloads preserve contents and strip path separators from the proposed name");
    write("\x1b]1337;MultipartFile=inline=0\x07\x1b]1337;FilePart=QQ==\x07"
          "\x1b]1337;FilePart=Qg==\x07\x1b]1337;FileEnd\x07");
    const auto parts = term.takeDownload();
    require(parts && parts->bytes == std::vector<uint8_t>{'A', 'B'},
            "iTerm2 can join independently encoded FilePart chunks");
    term.clearScreen();
    require(term.frame().images().empty(), "The clear-screen command removes the inline image");
    write("\x1bPtmux;\x1b\x1b]1337;File=inline=1;doNotMoveCursor=1:"
          "R0lGODlhAQABAIAAAAAAAAAA/ywAAAAAAQABAAACAkwBADs=\x07\x1b\\");
    waitUntil([&] { return !term.frame().images().empty(); }, "The tmux inline image finishes decoding");
    require(term.frame().images().size() == 1 && term.frame().images()[0].pixels->bgra[0] == 255,
            "The OSC 1337 payload inside tmux DCS passthrough is decoded");
    {
        Terminal wrap(window, 11, config, L"");
        require(TerminalTestAccess::resizeGrid(wrap, 4, 1), "Resize to one row for inline overwrite");
        TerminalTestAccess::output(wrap,
            "\x1b]1337;File=inline=1;width=4;height=1;preserveAspectRatio=0;doNotMoveCursor=1:"
            "R0lGODlhAQABAIAAAAAAAAAA/ywAAAAAAQABAAACAkwBADs=\x07");
        waitUntil([&] { return wrap.frame().images().size() == 1; }, "The inline image covers the one-row grid");
        TerminalTestAccess::output(wrap, "abcde");
        require(wrap.frame().images().empty(), "Text wrapping on the bottom row clears overwritten pixels");
        wrap.scroll(-1);
        require(screen(wrap).starts_with(L"abcd") && wrap.frame().images().empty(),
                "Scrollback cannot resurrect the overwritten image");
    }
    write("\x1b[H\x1b[2J\x1b]1337;File=inline=1:invalid\x18ok");
    require(term.frame().images().empty() && screen(term).starts_with(L"ok"),
            "Cancelling an OSC 1337 transfer leaves subsequent output intact");
    write("\x1b]7400;unhandled\x1b");
    write("]1337;File=:Qg==\x1b");
    write("\\");
    const auto following = term.takeDownload();
    require(following && following->bytes == std::vector<uint8_t>{'B'},
            "A custom OSC reaches Still after interrupting a delegated OSC across reads");
}

std::string encodeImageFixture(std::string_view bytes) {
    DWORD size = 0;
    constexpr auto flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
    const auto* data = reinterpret_cast<const BYTE*>(bytes.data());
    require(CryptBinaryToStringA(data, static_cast<DWORD>(bytes.size()), flags, nullptr, &size) != FALSE,
            "Measure encoded image fixture");
    std::string result(size, '\0');
    require(CryptBinaryToStringA(data, static_cast<DWORD>(bytes.size()), flags, result.data(), &size) != FALSE,
            "Encode image fixture");
    result.resize(size);
    return result;
}

std::string makePdfFixture() {
    std::string pdf = "%PDF-1.4\n";
    const std::array<std::string_view, 4> objects{
        "<< /Type /Catalog /Pages 2 0 R >>",
        "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 32 32] /Resources << >> /Contents 4 0 R >>",
        "<< /Length 24 >>\nstream\n1 0 0 rg\n0 0 32 32 re\nf\nendstream"};
    std::string xref = "xref\n0 5\n0000000000 65535 f \n";
    for (size_t i = 0; i < objects.size(); ++i) {
        const auto offset = std::to_string(pdf.size());
        xref += std::string(10 - offset.size(), '0') + offset + " 00000 n \n";
        pdf += std::to_string(i + 1) + " 0 obj\n" + std::string(objects[i]) + "\nendobj\n";
    }
    return pdf + xref + "trailer\n<< /Size 5 /Root 1 0 R >>\nstartxref\n" +
           std::to_string(pdf.size()) + "\n%%EOF\n";
}

void testInlineMedia(HWND window, const Config& config, bool videoOnly) {
    Terminal session(window, 12, config, L"");
    const auto show = [&](std::string_view encoded) {
        TerminalTestAccess::output(session, "\x1b[H\x1b]1337;File=inline=1;doNotMoveCursor=1:" +
                                           std::string(encoded) + "\x07");
    };
    // Allow the worker its full watchdog interval plus process startup and frame publication.
    const auto waitForMedia = [&](const char* timeout, const char* missing) {
        waitUntil([&] {
            if (!session.frame().images().empty()) return true;
            require(session.frameDelay() != 0, missing);
            return false;
        }, timeout, still::MediaDecodeTimeoutMs + 1000);
    };
    if (!videoOnly) {
        show(encodeImageFixture(makePdfFixture()));
        waitForMedia("The PDF finishes decoding", "PDF decoding ended without publishing an image");
        const auto pdf = session.frame().images();
        require(!pdf.empty() && pdf[0].pixels->width >= 32 && pdf[0].pixels->bgra[2] == 255,
                "iTerm2 rasterizes the first PDF page in the terminal");
        return;
    }
    const auto reference = environment(L"STILL_TEST_INLINE_VIDEO");
    if (reference.empty()) return;
    std::ifstream input(std::filesystem::path(reference), std::ios::binary);
    require(static_cast<bool>(input), "Open the reference video");
    show(encodeImageFixture(std::string(std::istreambuf_iterator<char>(input), {})));
    waitForMedia("The video finishes decoding", "Video decoding ended without publishing an image");
    const auto video = session.frame().images();
    require(!video.empty() && session.frameDelay() > 0, "The reference video produces timed inline frames");
    const auto first = video[0].pixels;
    waitUntil([&] {
        const auto images = session.frame().images();
        return !images.empty() && images[0].pixels != first;
    }, "The inline video plays without additional terminal output");
}
