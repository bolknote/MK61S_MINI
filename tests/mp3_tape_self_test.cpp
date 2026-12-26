#include <array>
#include <cassert>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#include "lcd_color.hpp"
#include "lcd_index4_pairs.hpp"
#include "builtin_font.hpp"

#define main mp3_app_entry
#include "../examples/portable-apps/MP3/main.cpp"
#undef main

const mk61_app_api* mk61_api;

namespace {
std::array<uint8_t, 32> keyboard{};
std::array<std::vector<uint8_t>, 2> assets;
std::array<uint16_t, 320 * 320> pixels;
std::vector<uint8_t> psram;
unsigned sd_reads = 0, lcd_pixels = 0;
unsigned buffer_bytes = 0, lcd_calls = 0;
unsigned now_ms = 0;
bool emulate_busy = false, busy = false;
bool scroll = false, transaction = false, finish_busy = false, fault = false;
unsigned commits = 0;

uint32_t call(uint32_t operation, uint32_t a, uint32_t b, uint32_t, void* data) {
    if (operation == MK61_SERVICE_FONT) {
        builtin_font::Raster raster{};
        if (!builtin_font::decode(builtin_font::FaceId::FONT_5X8, b, raster)) return 0;
        auto& glyph = *static_cast<mk61_service_glyph*>(data);
        glyph = {};
        glyph.width = raster.width;
        glyph.height = raster.height;
        for (unsigned y = 0; y < raster.height; ++y)
            for (unsigned x = 0; x < raster.width; ++x)
                if (fmk::bitmapPixel(raster.data, raster.width, x, y)) glyph.pixels[y] |= 0x80u >> x;
        return 1;
    }
    if (operation == MK61_SERVICE_COLOR_DISPLAY && scroll) {
        if (a == MK61_COLOR_SCROLL_BEGIN) {
            const auto& region = *static_cast<mk61_service_color_scroll*>(data);
            assert(!transaction && !region.top && !region.offset && region.height == 320);
            transaction = finish_busy = true;
            return commits ? 1 : 3;
        }
        assert(transaction);
        if (a == MK61_COLOR_SCROLL_END) {
            if (finish_busy) { finish_busy = false; return 2; }
            if (fault) { fault = false; return 0; }
            transaction = false;
            ++commits;
            return 1;
        }
    }
    if (operation == MK61_SERVICE_KEYBOARD) {
        assert(a == MK61_SERVICE_KEY_BITMAP && b == keyboard.size());
        std::memcpy(data, keyboard.data(), keyboard.size());
        return 1;
    }
    if (operation == MK61_SERVICE_FILE_BYTES) {
        const auto& request = *static_cast<mk61_service_file_bytes*>(data);
        const bool cassette = !std::strcmp(request.path, "CASSETTE.TV");
        if (!cassette && std::strcmp(request.path, "REEL.TV")) return 0;
        const auto& asset = assets[!cassette];
        if (a == MK61_FILE_BYTES_STAT) {
            auto& info = *static_cast<mk61_service_file_info*>(request.data);
            info = {};
            info.size = asset.size();
            return 1;
        }
        assert(a == MK61_FILE_BYTES_READ);
        if (request.offset > asset.size() || request.size > asset.size() - request.offset) return 0;
        ++sd_reads;
        std::memcpy(request.data, asset.data() + request.offset, request.size);
        return 1;
    }
    if (operation == MK61_SERVICE_CAPABILITIES) return MK61_SERVICE_CAP_BUFFERS;
    if (operation == MK61_SERVICE_BUFFER) {
        auto& buffer = *static_cast<mk61_service_buffer*>(data);
        if (a == MK61_BUFFER_ACQUIRE) {
            assert(buffer.access == MK61_BUFFER_EXTERNAL && psram.empty());
            psram.resize(buffer.size);
            buffer.handle = 1;
            buffer.storage = MK61_BUFFER_PSRAM;
            return 1;
        }
        assert(buffer.handle == 1 && !psram.empty());
        if (a == MK61_BUFFER_RELEASE) {
            psram.clear();
            return 1;
        }
        assert(buffer.offset <= psram.size() && buffer.size <= psram.size() - buffer.offset);
        buffer_bytes += buffer.size;
        auto* address = psram.data() + buffer.offset;
        if (a == MK61_BUFFER_READ) std::memcpy(buffer.data, address, buffer.size);
        else {
            assert(a == MK61_BUFFER_WRITE);
            std::memcpy(address, buffer.data, buffer.size);
        }
        return 1;
    }
    if (operation == MK61_SERVICE_COLOR_DISPLAY && a == MK61_COLOR_PRESENT) {
        if (emulate_busy && busy) { busy = false; return 2; }
        const auto& frame = *static_cast<mk61_service_color_frame*>(data);
        using namespace picocalc::lcd;
        assert(valid_color(frame));
        if (transaction) {
            // Both the first paint and the moving centre bands must stay on
            // the same LCD path, including retries after panel backpressure.
            assert(frame.width <= 160 && frame.x / 160 == (frame.x + frame.width - 1) / 160);
        }
        assert(frame.height <= mp3::strip_height && (frame.format & MK61_COLOR_PRESERVE_OUTSIDE));
        const Rect area{frame.x, frame.y, frame.width, frame.height};
        // Full renders use the scalar reference. For cropped strips exercise
        // the panel worker's actual packed INDEX4 expansion and row stride.
        static Index4Pairs pairs;
        pairs.refresh(frame.palette);
        for (unsigned row = 0; row < frame.height; ++row) {
            auto* out = pixels.data() + (frame.y + row) * mp3::screen_width + frame.x;
            if (frame.width >= Index4Pairs::pixels_per_step && frame.width < mp3::screen_width)
                pairs.line(frame, area, row, out, [] {});
            else color_scanline(frame, area, row, out);
        }
        lcd_pixels += frame.width * frame.height;
        ++lcd_calls;
        busy = true;
        return 1;
    }
    return 0;
}

void press(mp3::Player& player, unsigned key) {
    keyboard[key / 8] = 1u << (key & 7);
    player.keyboard();
    keyboard[key / 8] = 0;
    player.keyboard();
}

void cache(mp3::Screen& screen) {
    const unsigned before = sd_reads;
    screen.begin_cache();
    assert(sd_reads == before);
    while (screen.cache_step()) {}
}

const auto& render(mp3::Screen& screen, unsigned position, unsigned time, bool playing, bool full = false,
                   const char* status = nullptr, unsigned volume = 100, const char* artist = M8("Малая волна")) {
    constexpr unsigned duration = 160;
    screen.tape_pose(position, duration, time, playing ? 0xfb0007a0 : 0);
    for (unsigned y = 0; y < 320; y += mp3::strip_height) {
        for (unsigned layer = 0; layer < 3; ++layer) assert(screen.read_tape_band(y, layer, !full));
        screen.paint_tape(y, M8("Ночной сигнал"), artist, position, duration, volume, playing, false, 0, status);
        unsigned result, attempts = 0;
        do {
            assert(++attempts <= 3);
            result = full ? screen.present(y, mp3::strip_height) : screen.present_tape(y);
        } while (result == 2);
        assert(result == 1);
    }
    return pixels;
}

void check_prepared_reels(const mk61_app_services& services) {
    mp3::Screen cached{}, reference{};
    mp3::TapeArtBuffer art{}, disk_art{};
    uint8_t strip[mp3::tape_band_bytes], disk_strip[mp3::tape_band_bytes];
    cached.begin(&services, strip, &art);
    reference.begin(&services, disk_strip, &disk_art);
    cache(cached);
    assert(cached.select_tape(mp3::TapeView::reel) && reference.select_tape(mp3::TapeView::reel));

    unsigned transferred = 0, windows = 0;
    for (unsigned frame = 0; frame <= 160; ++frame) {
        const unsigned time = frame * 33, pos = 35 + time / 1000;
        if (frame == 80) {
            // Leave a real left-half update on the LCD and abandon its pending right half.
            for (auto* screen : {&cached, &reference}) screen->tape_pose(pos, 160, time - 10, 0);
            for (unsigned layer = 0; layer < 3; ++layer) assert(cached.read_tape_band(16, layer, true));
            busy = false;
            assert(cached.present_tape(16) == 2);
        }
        sd_reads = buffer_bytes = lcd_calls = 0;
        const auto image = render(cached, pos, time, true);
        assert(sd_reads == 0);
        if (frame) { transferred += buffer_bytes; windows += lcd_calls; }
        pixels.fill(0xdead);
        assert(render(reference, pos, time, true, true) == image);
    }
    // Full-screen comparison above includes five extra stationary UI strips per frame.
    assert(transferred / 160 < 75000 && windows / 160 < 22);
    cached.release_tapes();
}

void check_reel_cadence(const mk61_app_services& services, mp3::Workspace& work, bool use_psram) {
    mp3::Player player{};
    mp3::TapeArtBuffer art{};
    player.services = &services;
    player.work = &work;
    player.playing = true;
    work.decoder.eof = true;
    player.screen.begin(&services, work.strip, &art);
    if (use_psram) cache(player.screen);
    assert(player.screen.select_tape(mp3::TapeView::reel));
    player.lcd_hz = 24000000;
    const auto draw = [&](unsigned at) {
        now_ms = at;
        unsigned steps = 0;
        // A cold band takes three SD steps and up to three submit attempts
        // for its two windows. A busy END can resume straight into the
        // transport refresh and first rotation, or retry a failed paint.
        constexpr unsigned paint_steps = (mp3::screen_width / mp3::strip_height) * 6 + 2;
        const unsigned limit = !at ? 3 * paint_steps : fault ? 2 * paint_steps : paint_steps;
        do {
            player.draw();
            assert(!player.display_failed && ++steps <= limit);
        } while (player.draw_y < player.draw_end || player.lcd_open);
    };
    player.redraw();
    draw(0);
    draw(0); // Transport refresh.
    draw(0);
    assert(player.reel_frames == 1 && player.next_frame == 33);
    draw(32);
    assert(player.reel_frames == 1);
    draw(35);
    assert(player.reel_frames == 2 && player.next_frame == 66);
    player.lcd_hz = 12000000;
    draw(66);
    draw(132);
    assert(player.reel_frames == 3 && player.next_frame == 133);
    draw(133);
    assert(player.reel_frames == 4 && player.reel_ms == 133);
    player.playing = false;
    draw(140);
    draw(1000);
    assert(player.reel_frames == 4 && player.reel_ms == 140);
    if (scroll) {
        lcd_pixels = 0;
        fault = true;
        player.refresh_deck();
        draw(1001);
        assert(!fault && !transaction && commits >= 7 && lcd_pixels >= 320 * 320);
    }
    player.screen.release_tapes();
}
}

int main(int argc, char** argv) {
    assert(argc == 3);
    for (unsigned i = 0; i < assets.size(); ++i) {
        std::ifstream stream(argv[i + 1], std::ios::binary);
        assets[i].assign(std::istreambuf_iterator<char>(stream), {});
        assert(!assets[i].empty());
    }
    mk61_app_services services{};
    services.call = call;
    services.format = [](char* out, uint32_t count, const char* fmt, va_list args) {
        return std::vsnprintf(out, count, fmt, args);
    };
    mp3::Workspace work{};
    mp3::Player player{};
    player.services = &services;
    player.work = &work;
    player.have_track = player.playing = true;
    player.seek_seconds = 26;
    player.current = 1;
    work.queue.reset();
    work.queue.volume(100);
    work.queue.play();
    assert(work.queue.push(0x1234fedcu));
    mp3::TapeArtBuffer art{};
    mk61_app_api api{};
    api.service = [] {};
    api.millis_ms = [] { return now_ms; };
    mk61_api = &api;
    player.screen.begin(&services, work.strip, &art);
    cache(player.screen);
    assert(sd_reads && !psram.empty());
    sd_reads = 0;
    using mp3::TapeView;
    assert(player.screen.select_tape(TapeView::cassette));
    const auto cassette = render(player.screen, 26, 0, true);
    assert(render(player.screen, 26, 550, true) != cassette);
    press(player, 'v');
    assert(player.screen.tape_view() == TapeView::reel);
    assert(player.seek_seconds == 26 && player.current == 1 && player.playing && !player.paused);
    assert(work.queue.queued() == 1);
    const auto reel = render(player.screen, 26, 550, true);
    for (const char* note : {M8("44,1 кГц / 10 бит"), M8("Динамики")}) {
        const auto status = render(player.screen, 26, 550, true, true, note);
        const auto no_artist = render(player.screen, 26, 550, true, true, note, 100, "");
        const auto quieter = render(player.screen, 26, 550, true, true, note, 95);
        const auto differs = [](const auto& x, const auto& y, unsigned top, unsigned bottom) {
            return !std::equal(x.begin() + top * 320, x.begin() + bottom * 320, y.begin() + top * 320);
        };
        assert(!differs(reel, status, 0, 268) && differs(reel, status, 268, 276));
        assert(differs(status, no_artist, 255, 263) && !differs(status, no_artist, 263, 320));
        assert(differs(status, quieter, 268, 276));
    }
    render(player.screen, 26, 550, true, true);
    lcd_pixels = 0;
    emulate_busy = true;
    const auto rotated = render(player.screen, 26, 650, true);
    assert(rotated != reel && lcd_pixels && lcd_pixels < 46118);
    const unsigned reel_pixels = lcd_pixels;
    lcd_pixels = 0;
    assert(render(player.screen, 26, 650, true) == rotated && lcd_pixels == 0);
    assert(render(player.screen, 26, 650, true, true) == rotated);
    assert(reel != cassette && render(player.screen, 154, 650, true) != reel);
    press(player, 'V');
    assert(player.screen.tape_view() == TapeView::cassette && player.playing);
    assert(mp3::StereoQueue::consume(&work.queue) == 0x1234fedcu);
    assert(work.queue.push(0x1234fedcu));
    press(player, ' ');
    assert(player.paused && !player.playing);
    for (unsigned i = 0; i < 2; ++i) {
        press(player, 'v');
        assert(player.screen.tape_view() == (i ? TapeView::cassette : TapeView::reel));
        assert(player.paused && !player.playing && player.played_seconds() == 26 && player.current == 1);
        const auto paused = render(player.screen, 26, 650, false);
        assert(render(player.screen, 26, 650, false) == paused);
        assert(mp3::StereoQueue::consume(&work.queue) == 0 && work.queue.queued() == 1);
    }
    press(player, ' ');
    assert(!player.paused && work.queue.queued() == 1);
    assert(sd_reads == 0);
    const auto cached_frame = render(player.screen, 26, 650, false);
    player.screen.release_tapes();
    assert(psram.empty());
    assert(render(player.screen, 26, 650, false) == cached_frame && sd_reads > 0);
    check_prepared_reels(services);
    check_reel_cadence(services, work, true);
    scroll = true;
    check_reel_cadence(services, work, true);
    check_reel_cadence(services, work, false);
    scroll = false;
    mp3::Player tuning{};
    tuning.services = &services;
    tuning.work = &work;
    press(tuning, 'q');
    assert(tuning.quality == mp3::Quality::standard);
    tuning.hires_available = true;
    press(tuning, 'q');
    assert(tuning.quality == mp3::Quality::hires && tuning.sample_rate() == mp3::output_rate);
    press(tuning, 'q');
    assert(tuning.quality == mp3::Quality::full && tuning.sample_rate() == mp3::full_rate);
    press(tuning, 's');
    assert(tuning.speakers && tuning.quality == mp3::Quality::full);
    press(tuning, 'Q');
    assert(tuning.speakers && tuning.quality == mp3::Quality::standard);
    std::printf("MP3 tape views: rotation, winding, pause, V, identical cached/SD raster. "
                "Reel step submitted %u pixels; zero SD reads with warm PSRAM.\n", reel_pixels);
}
