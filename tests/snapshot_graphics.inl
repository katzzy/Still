void testFragmentedSnapshot(HWND window, const Config& config) {
    if (!Terminal::snapshotsAvailable()) return;
    Terminal source(window, 31, config, config.directory);
    auto bytes = source.saveSnapshot();
    require(bytes.size() > 4, "Create a snapshot without images");
    bytes.resize(bytes.size() - 4); // Replace the empty image table with one fragmented placement.
    const auto append = [&](uint32_t value) {
        for (unsigned shift = 0; shift < 32; shift += 8) bytes.push_back(static_cast<uint8_t>(value >> shift));
    };
    constexpr uint32_t strips = 16384;
    for (auto n : {1u, 8u, strips, 8u, 16u, 1u, 1u, 1u, 0xffffffffu, strips}) append(n);
    for (uint32_t y = 0; y < strips; ++y) {
        for (auto n : {0u, 0u, y, 1u, 4u}) append(n);
        for (uint32_t x = 0; x < 8; x += 2) {
            append(x);
            append(x + 1);
            append(x);
        }
    }
    Terminal restored(window, 32, config, config.directory);
    require(restored.openSnapshot(bytes, L"fragmented"), "Open a fragmented snapshot");
    using Clock = std::chrono::steady_clock;
    Clock::duration longest{};
    unsigned steps = 0;
    while (restored.snapshotLoading()) {
        const auto start = Clock::now();
        restored.loadSnapshotStep();
        longest = std::max(longest, Clock::now() - start);
        ++steps;
    }
    require(steps > 1 && !restored.snapshotIncomplete(), "Fragmented images decode across multiple steps");
    {
        Terminal cancelled(window, 33, config, config.directory);
        require(cancelled.openSnapshot(bytes, L"cancel") && cancelled.loadSnapshotStep() &&
                cancelled.frame().images().empty(), "Closing a partial restore never publishes its image table");
    }
    bytes.pop_back();
    Terminal broken(window, 34, config, config.directory);
    require(broken.openSnapshot(std::move(bytes), L"broken"), "Open an image with a truncated final span");
    while (broken.loadSnapshotStep()) {}
    require(broken.snapshotIncomplete() && broken.frame().images().empty(), "A bad final span discards all pending pins");
    std::cout << "Fragmented snapshot: " << steps << " steps, longest "
              << std::chrono::duration<double, std::milli>(longest).count() << " ms\n";
}

void testTerminalSnapshot(HWND window, const Config& config) {
    if (!Terminal::snapshotsAvailable()) return;
    Terminal source(window, 21, config, config.directory);
    require(TerminalTestAccess::resizeGrid(source, 24, 5), "Resize grid for snapshot fixture");
    TerminalTestAccess::output(source, "history marker\r\nline one\r\nline two\r\nline three\r\nline four\r\n"
        "\x1b[2;2H\x90" "0;1q\"1;1;9;2#2;1;120;50;100!9@\x9c"
        "\x1b[5;1H\x1b[31mvisible marker\x1b[0m");
    const auto before = source.frame().images();
    require(before.size() == 1 && before.front().inlineImage, "The snapshot fixture has a Still-owned Sixel image");
    auto bytes = source.saveSnapshot();
    require(!bytes.empty(), "A stable terminal produces a bounded snapshot");
    {
        auto existing = TerminalTestAccess::reserveSnapshotMemory(Terminal::SnapshotProcessLimit - bytes.size());
        auto pending = Terminal::allocateSnapshotBuffer(bytes.size());
        require(pending && !Terminal::allocateSnapshotBuffer(1),
                "A pending file and the existing snapshots share the process budget");
        std::ranges::copy(bytes, pending->bytes.begin());
        HRESULT status = S_OK;
        require(!Terminal::prepareSnapshot(std::move(*pending), config.scrollbackCompression, status) &&
                status == E_OUTOFMEMORY, "The decoder reports a full shared budget");
        require(Terminal::allocateSnapshotBuffer(bytes.size()).has_value(),
                "A failed restore releases its file reservation");
    }
    Terminal restored(window, 22, config, config.directory);
    const auto liveReservation = TerminalTestAccess::extraScrollback(restored);
    require(liveReservation > 0, "The snapshot fixture initially reserves live scrollback");
    require(restored.openSnapshot(bytes, L"test.stillsnapshot") && restored.readOnly(),
            "Opening a snapshot publishes a read-only terminal");
    require(!restored.canRecover() && TerminalTestAccess::extraScrollback(restored) == 0,
            "A snapshot cannot restart or retain a live scrollback reservation");
    require(restored.exportOutput(OutputRange::Viewport, GHOSTTY_FORMATTER_FORMAT_PLAIN).find("visible marker")
            != std::string::npos, "The screen is available before loading historical pages");
    while (restored.loadSnapshotStep()) {}
    require(!restored.snapshotIncomplete() &&
            restored.exportOutput(OutputRange::History, GHOSTTY_FORMATTER_FORMAT_PLAIN).find("history marker")
                != std::string::npos, "Incremental restore completes and preserves scrollback");
    const auto after = restored.frame().images();
    require(after.size() == before.size() && after.front().column == before.front().column &&
            after.front().row == before.front().row && after.front().pixels->bgra == before.front().pixels->bgra,
            "Snapshot restore preserves Sixel placement and pixels");
    require(restored.paste(L"text", true) == PasteResult::Unavailable, "A restored snapshot accepts no process input");
    bytes.pop_back();
    Terminal incomplete(window, 23, config, config.directory);
    require(incomplete.openSnapshot(bytes, L"incomplete.stillsnapshot"), "An intact screen can open with a damaged tail");
    while (incomplete.loadSnapshotStep()) {}
    require(incomplete.snapshotIncomplete() && incomplete.saveSnapshot().empty(),
            "A malformed image tail leaves a visible incomplete snapshot");
    bytes[0] = 0;
    Terminal invalid(window, 24, config, config.directory);
    require(!invalid.openSnapshot(std::move(bytes), L"invalid.stillsnapshot") &&
            TerminalTestAccess::extraScrollback(invalid) == liveReservation,
            "Invalid signatures are rejected without changing the live session's reservation");
}

void testConcurrentSnapshotEncoding(HWND window, Config config) {
    if (!Terminal::snapshotsAvailable()) return;
    config.scrollback = 96 * 1024 * 1024;
    config.scrollbackLines = 0;
    Terminal first(window, 24, config, config.directory), second(window, 25, config, config.directory);
    std::string history;
    for (unsigned row = 0; row < 50000; ++row)
        history += std::to_string(row) + " snapshot history with a full row of content to encode\r\n";
    for (auto* session : {&first, &second}) {
        require(TerminalTestAccess::resizeGrid(*session, 100, 24), "Size the concurrent snapshot fixture");
        TerminalTestAccess::output(*session, history);
        for (int image = 0; image < 4; ++image) {
            TerminalTestAccess::output(*session,
                "\x1b[2;3H\x1b[?80h\x1bP0;1q\"1;1;1024;512#2;2;100;30;10!1024~\x1b\\");
        }
        const auto images = session->frame().images();
        require(TerminalTestAccess::historyRows(*session) > 40000 && !images.empty() &&
                images.front().pixels->bgra.size() == 1024 * 512 * 4,
                "Each concurrent snapshot has substantial history and large inline images");
    }

    const auto privateBytes = [] {
        PROCESS_MEMORY_COUNTERS_EX memory{};
        K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory));
        return memory.PrivateUsage;
    };
    const auto baseline = privateBytes();
    auto peak = baseline;
    const auto encode = [](Terminal& session) -> std::unique_ptr<Terminal::SnapshotBuffer> {
        auto snapshot = session.encodeSnapshot();
        return snapshot ? std::make_unique<Terminal::SnapshotBuffer>(std::move(*snapshot)) : nullptr;
    };
    // A short encode can finish between scheduler ticks, especially on a single CPU.
    std::promise<void> resume;
    const auto gate = resume.get_future().share();
    TerminalTestAccess::pauseSnapshot(first, gate);
    TerminalTestAccess::pauseSnapshot(second, gate);
    auto firstJob = std::async(std::launch::async, encode, std::ref(first));
    auto secondJob = std::async(std::launch::async, encode, std::ref(second));
    constexpr auto noWait = std::chrono::seconds(0);
    waitUntil([&] { return first.encodingSnapshot() && second.encodingSnapshot(); },
              "Both snapshot encoders hold their VT locks");
    const auto started = std::chrono::steady_clock::now();
    const auto& firstFrame = first.frame();
    const auto& secondFrame = second.frame();
    auto longest = std::chrono::steady_clock::now() - started;
    resume.set_value();
    require(!firstFrame.images().empty() && !secondFrame.images().empty(),
            "Both terminals return their published images while the encoders hold their VT locks");
    while (firstJob.wait_for(noWait) != std::future_status::ready ||
           secondJob.wait_for(noWait) != std::future_status::ready) {
        const auto start = std::chrono::steady_clock::now();
        first.frame();
        second.frame();
        longest = std::max(longest, std::chrono::steady_clock::now() - start);
        peak = std::max(peak, privateBytes());
        Sleep(1);
    }
    auto one = firstJob.get(), two = secondJob.get();
    require(one && two && one->bytes.size() > 8 * 1024 * 1024 && two->bytes.size() > 8 * 1024 * 1024,
            "Two large snapshots encode concurrently");
    peak = std::max(peak, privateBytes());
    std::cout << "Concurrent snapshots: " << one->bytes.size() << " + " << two->bytes.size()
              << " bytes, peak private bytes increase " << peak - baseline
              << ", longest frame pair "
              << std::chrono::duration<double, std::milli>(longest).count() << " ms.\n";
    require(longest < std::chrono::milliseconds(150),
            "A frame pair takes less than 150 ms during concurrent snapshot encoding");
    const auto capacity = one->bytes.capacity() + two->bytes.capacity();
    auto reservation = TerminalTestAccess::reserveSnapshotMemory(Terminal::SnapshotProcessLimit - capacity);
    require(!Terminal::allocateSnapshotBuffer(1), "Both save buffers count against the process snapshot budget");
    one.reset();
    two.reset();
    require(Terminal::allocateSnapshotBuffer(capacity).has_value(),
            "Finished saves release their budget back to snapshot readers");
}

void testGraphicsOutputChunking(HWND window, const Config& config) {
    constexpr std::string_view sequence =
        "\x1b]2;chunk 中\x1b\\"
        "\x1b[2;3H\x1bP0;1q\"1;1;9;2#2;1;120;50;100!9@\x1b\\"
        "\x1b[4;1Hafter 語";
    Terminal whole(window, 25, config, config.directory);
    TerminalTestAccess::output(whole, sequence);
    const auto expectedText = screen(whole);
    const auto expectedImages = whole.frame().images();
    require(whole.title() == L"chunk 中" && expectedText.find(L"after 語") != std::wstring::npos &&
            expectedImages.size() == 1, "The chunking fixture produces title, text, and a Sixel image");
    const auto verify = [&](Terminal& term) {
        require(term.title() == whole.title() && screen(term) == expectedText,
                "Chunking output preserves title, UTF-8 and text after the image");
        const auto images = term.frame().images();
        require(images.size() == 1 && images.front().column == expectedImages.front().column &&
                images.front().row == expectedImages.front().row &&
                images.front().pixels->bgra == expectedImages.front().pixels->bgra,
                "Chunking output preserves Sixel placement and pixels");
    };
    {
        Terminal bytewise(window, 26, config, config.directory);
        for (size_t offset = 0; offset < sequence.size(); ++offset)
            TerminalTestAccess::output(bytewise, sequence.substr(offset, 1));
        verify(bytewise);
    }
    for (size_t offset = 1; offset < sequence.size(); ++offset) {
        Terminal split(window, 27, config, config.directory);
        TerminalTestAccess::output(split, sequence.substr(0, offset));
        TerminalTestAccess::output(split, sequence.substr(offset));
        verify(split);
    }
}

void testKittyExtensions(HWND window, const Config& config, const std::filesystem::path& scratch) {
    Terminal term(window, 11, config, L"");
    require(TerminalTestAccess::resizeGrid(term, 20, 6), "Resize grid for Kitty extensions");
    const auto write = [&](std::string_view bytes) { TerminalTestAccess::output(term, bytes); };
    const auto expectPixel = [&](const std::vector<uint8_t>& bgra, const char* message) {
        const auto images = term.frame().images();
        require(images.size() == 1 && images[0].pixels->bgra == bgra, message);
    };
    write("\x1b]4;1;#00ff00\x07\x1b_Ga=T,i=15,f=8,s=1,v=1,o=z,C=1,q=2,m=1;eAEBAQD+\x1b\\");
    write("\x1b_Gm=0;/wEAAgAC\x1b\\");
    expectPixel({0, 255, 0, 255}, "Kitty inflates and joins indexed image chunks");
    write("\x1b]4;1;#ff0000\x07");
    expectPixel({0, 0, 255, 255}, "Changing a terminal palette entry recolors Kitty pixels");
    write("\x1b_Ga=d,d=I,i=15,q=2\x1b\\");
    write("\x1b_Ga=T,I=16,f=16,s=1,v=1,C=1,q=2;AYA=\x1b\\");
    expectPixel({0, 0, 128, 128}, "Kitty preserves alpha and an automatically allocated image ID");
    write("\x1b_Ga=d,d=N,I=16,q=2\x1b\\");

    write("\x1b_Ga=q,i=17,t=s,f=24,s=1,v=1;Zml4dHVyZQ==\x1b\\");
    const auto& replies = TerminalTestAccess::input(term);
    require(!replies.empty() && replies.back().find("EINVAL:") != std::string::npos &&
            term.frame().images().empty(), "Kitty reports Windows shared-memory transfers as unsupported");

    const auto path = scratch / L"kitty-image.dat";
    {
        std::ofstream file(path, std::ios::binary);
        require(static_cast<bool>(file.write("\x09\x0c\x22\x38", 4)), "Write Kitty file transfer fixture");
    }
    write("\x1b_Ga=T,i=18,t=f,f=24,s=1,v=1,C=1,q=2,O=1,S=3;" +
          encodeImageFixture(narrow(path.wstring())) + "\x1b\\");
    expectPixel({56, 34, 12, 255}, "Kitty reads a local file without deleting it");
    require(std::filesystem::exists(path), "Kitty leaves an ordinary file in place");
    write("\x1b_Ga=d,d=I,i=18,q=2\x1b\\");
    const auto formerTmp = environment(L"TMP");
    struct RestoreTmp {
        const std::wstring& value;
        ~RestoreTmp() { SetEnvironmentVariableW(L"TMP", value.empty() ? nullptr : value.c_str()); }
    } restore{formerTmp};
    require(SetEnvironmentVariableW(L"TMP", scratch.c_str()) != FALSE, "Set the Kitty temporary-file test directory");
    const auto temporary = scratch / L"tty-graphics-protocol-smoke.dat";
    {
        std::ofstream file(temporary, std::ios::binary);
        require(static_cast<bool>(file.write("\x0c\x22\x38", 3)), "Write Kitty temporary file fixture");
    }
    write("\x1b_Ga=T,i=21,t=t,f=24,s=1,v=1,C=1,q=2;" + encodeImageFixture(narrow(temporary.wstring())) +
          "\x1b\\");
    expectPixel({56, 34, 12, 255}, "Kitty reads a file from the local temporary directory");
    require(!std::filesystem::exists(temporary), "Kitty removes the completed temporary transfer");
    write("\x1b_Ga=d,d=I,i=21,q=2\x1b\\");

    write("\x1b[H\x1b_Ga=T,U=1,f=32,i=19,s=1,v=1,c=2,r=1,q=2;AP8A/w==\x1b\\"
          "\x1b[38;5;19m\xf4\x8e\xbb\xae\xcc\x85\xcc\x85\xf4\x8e\xbb\xae\xcc\x85\xcc\x8d\x1b[39m");
    expectPixel({0, 255, 0, 255}, "Kitty renders Unicode placeholder runs");
    require(term.frame().rows[0][0].text.empty(), "Kitty placeholders do not draw a fallback glyph over the image");
    write("\x1b[H  ");
    require(term.frame().images().empty(), "Replacing placeholder cells removes their image");
    write("\x1b[H\x1b_Ga=T,f=32,i=20,s=1,v=1,C=1,q=2;/wAA/w==\x1b\\"
          "\x1b_Ga=f,i=20,s=1,v=1,z=150,q=2;AAD//w==\x1b\\"
          "\x1b_Ga=a,i=20,r=1,z=150,s=3,q=2\x1b\\");
    expectPixel({0, 0, 255, 255}, "Kitty animation starts with the root frame");
    require(term.frameDelay() > 0, "A running Kitty animation schedules a paint");
    waitUntil([&] {
        const auto images = term.frame().images();
        return !images.empty() && images[0].pixels->bgra[0] == 255;
    }, "The Kitty animation advances without additional output");
}
