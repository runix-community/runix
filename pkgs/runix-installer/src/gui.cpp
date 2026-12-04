// runix-installer-gui: the installer in a window, drawn with vw in blxshell's
// style. Everything it asks and does comes from the same App as the console
// installer (app.cpp); this file only draws App's state and turns clicks and
// keys into the keys the console installer reads, so both behave alike.
#include <vw/vw.hpp>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <clocale>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <sys/eventfd.h>
#include <thread>
#include <tuple>
#include <unistd.h>
#include <vector>

#include "app.hpp"
#include "games.hpp"
#include "i18n.hpp"
#include "install.hpp"
#include "process.hpp"
#include "report.hpp"
#include "system.hpp"
#include "util.hpp"
#include "view.hpp"

namespace {

// --- Look -------------------------------------------------------------------
// blxshell's dark scheme, with the Runix green as the accent.

namespace colour {
const vw::Color surface = vw::rgb(0x101419);
const vw::Color container = vw::rgb(0x1b2732);
const vw::Color container_low = vw::rgb(0x172129);
const vw::Color container_high = vw::rgb(0x2a3947);
const vw::Color container_highest = vw::rgb(0x334654);
const vw::Color text = vw::rgb(0xeaf1f6);
const vw::Color muted = vw::rgb(0x93a9b9);
const vw::Color outline = vw::rgb(0x3f5362);
const vw::Color accent = vw::rgb(0x2fd07f);
const vw::Color accent_text = vw::rgb(0x00391c);
const vw::Color accent_container = vw::rgb(0x173d2a);
const vw::Color scrim = vw::rgba(0x080b0ecc);
}  // namespace colour

constexpr const char* display_font = "Rubik";
constexpr const char* body_font = "Google Sans Flex";
constexpr const char* mono_font = "monospace";

constexpr float row_height = 46;
constexpr float radius = 14;
constexpr float content_width = 760;

vw::Color tint(view::Tint tint) {
    switch (tint) {
        case view::Tint::Accent: return colour::accent;
        case view::Tint::Light: return colour::text;
        case view::Tint::Muted: return colour::muted;
        case view::Tint::Warn: return vw::rgb(0xf0c060);
        case view::Tint::Error: return vw::rgb(0xff8f94);
        case view::Tint::Blue: return vw::rgb(0x74aef0);
        case view::Tint::Magenta: return vw::rgb(0xcc9ef0);
        case view::Tint::Cyan: return vw::rgb(0x66d6c6);
        case view::Tint::LightMagenta: return vw::rgb(0xe3c4ff);
        case view::Tint::LightYellow: return vw::rgb(0xf5d98a);
        case view::Tint::LightCyan: return vw::rgb(0x9ae8dc);
        case view::Tint::Black: return colour::surface;
    }
    return colour::text;
}

vw::Color role_colour(games::Role role) {
    switch (role) {
        case games::Role::Empty:
        case games::Role::Muted: return colour::muted;
        case games::Role::Accent: return colour::accent;
        case games::Role::Light: return colour::text;
        case games::Role::Warn: return tint(view::Tint::Warn);
        case games::Role::Error: return tint(view::Tint::Error);
        case games::Role::Blue: return tint(view::Tint::Blue);
        case games::Role::Magenta: return tint(view::Tint::Magenta);
        case games::Role::Cyan: return tint(view::Tint::Cyan);
    }
    return colour::text;
}

// --- State outside App --------------------------------------------------------

App* installer = nullptr;
std::shared_ptr<Queue> queue_holder;
std::string logo_path;
std::string terminal;

/// cfdisk and the chroot run in a terminal window on a thread; the result
/// comes back here and the queue's eventfd wakes the window.
std::mutex external_mutex;
std::optional<std::string> external_result;
std::atomic<bool> external_running = false;
int wake_fd = -1;

void wake() {
    std::uint64_t one = 1;
    [[maybe_unused]] auto written = write(wake_fd, &one, sizeof one);
}

/// The first terminal found, for cfdisk and the chroot.
std::string find_terminal() {
    if (const char* chosen = std::getenv("RUNIX_TERMINAL"); chosen && *chosen) return chosen;
    for (const char* name : {"ghostty", "foot", "alacritty", "kitty", "xterm"}) {
        if (process::stdout_of({"sh", "-c", std::string("command -v ") + name})) return name;
    }
    return "";
}

void start_external(const External& external) {
    external_running = true;
    std::thread([external] {
        std::string error;
        std::vector<std::string> command = external_command(external);
        if (terminal.empty()) {
            error = tr("No terminal was found to run this in.");
        } else {
            std::vector<std::string> arguments{terminal};
            // foot and kitty take the command as it is; the others after -e.
            std::string name = terminal.substr(terminal.rfind('/') + 1);
            if (name != "foot" && name != "kitty") arguments.push_back("-e");
            arguments.insert(arguments.end(), command.begin(), command.end());
            if (!process::interactive(arguments, error)) error = "Could not open " + terminal + ": " + error;
        }
        {
            std::lock_guard lock(external_mutex);
            external_result = error;
        }
        external_running = false;
        wake();
    }).detach();
}

// --- Keys -------------------------------------------------------------------

std::optional<Key> key_of(const vw::KeyEvent& event) {
    const std::string& name = event.name;
    if (event.ctrl && (name == "c" || name == "C")) return Key::of(Key::Code::CtrlC);
    if (name == "Return" || name == "KP_Enter") return Key::of(Key::Code::Enter);
    if (name == "Escape") return Key::of(Key::Code::Esc);
    if (name == "Up") return Key::of(Key::Code::Up);
    if (name == "Down") return Key::of(Key::Code::Down);
    if (name == "Left") return Key::of(Key::Code::Left);
    if (name == "Right") return Key::of(Key::Code::Right);
    if (name == "ISO_Left_Tab" || (name == "Tab" && event.shift)) return Key::of(Key::Code::BackTab);
    if (name == "Tab") return Key::of(Key::Code::Tab);
    if (name == "BackSpace") return Key::of(Key::Code::Backspace);
    if (name == "Prior") return Key::of(Key::Code::PageUp);
    if (name == "Next") return Key::of(Key::Code::PageDown);
    if (event.ctrl || event.alt || event.super) return std::nullopt;
    if (!event.text.empty() && static_cast<unsigned char>(event.text[0]) >= 32) return Key::character(event.text);
    return std::nullopt;
}

void press(Key key) { installer->on_key(key); }

/// A hint's key ("enter", "esc", "r") as the key it stands for; hints that
/// describe several keys ("up/down", "type") are not buttons.
std::optional<Key> hint_key(const std::string& key) {
    if (key == "enter") return Key::of(Key::Code::Enter);
    if (key == "esc") return Key::of(Key::Code::Esc);
    if (key == "tab") return Key::of(Key::Code::Tab);
    if (key == "ctrl+c") return Key::of(Key::Code::CtrlC);
    if (key.size() == 1) return Key::character(key);
    return std::nullopt;
}

// --- Drawing helpers ----------------------------------------------------------

struct Text {
    std::string text;
    float size = 15;
    vw::Color colour = colour::text;
    int weight = vw::weight::regular;
    const char* font = body_font;
    float max_width = 0;
    int max_lines = 0;
};

vw::Widget text(vw::Ui& ui, const Text& props, float x, float y) {
    vw::Widget widget = ui.text({.text = props.text, .font = props.font, .size = props.size,
                                 .weight = props.weight, .color = props.colour, .max_width = props.max_width,
                                 .max_lines = props.max_lines});
    ui.move(widget, x, y);
    return widget;
}

/// A filled, rounded button; returns its width.
float button(vw::Ui& ui, const std::string& label, float x, float y, bool primary, std::function<void()> action,
             bool enabled = true) {
    vw::Widget caption = ui.text({.text = label, .font = body_font, .size = 14, .weight = vw::weight::medium,
                                  .color = primary && enabled ? colour::accent_text
                                                              : (enabled ? colour::text : colour::muted)});
    float width = caption.width + 36;
    float height = 40;
    vw::Color fill = primary && enabled ? colour::accent : colour::container_high;
    vw::Widget box = ui.rectangle(
        {.width = width, .height = height, .radius = height / 2, .color = fill,
         .input = enabled ? vw::Input{.on_click = [action](const vw::ClickEvent&) { action(); },
                                      .hover = vw::Hover{.color = primary ? vw::rgb(0x56e39a) : colour::container_highest}}
                          : vw::Input{}});
    ui.move(box, x, y);
    // The caption was built first; draw it again on top of the box.
    ui.hide(caption);
    vw::Widget shown = ui.text({.text = label, .font = body_font, .size = 14, .weight = vw::weight::medium,
                                .color = primary && enabled ? colour::accent_text
                                                            : (enabled ? colour::text : colour::muted)});
    ui.move(shown, x + (width - shown.width) / 2, y + (height - shown.height) / 2);
    return width;
}

struct Area {
    float x = 0, y = 0, w = 0, h = 0;
    /// Splits off `height` from the top.
    Area take(float height) {
        height = std::clamp(height, 0.0F, std::max(h, 0.0F));
        Area top{x, y, w, height};
        y += height;
        h -= height;
        return top;
    }
};

/// Keeps the selected row of a list in view, like the console's choice_list.
void keep_visible(ListState& state, std::size_t count, std::size_t rows) {
    if (rows == 0) return;
    if (state.selected) {
        std::size_t selected = std::min(*state.selected, count ? count - 1 : 0);
        if (selected < state.offset) state.offset = selected;
        if (selected >= state.offset + rows) state.offset = selected + 1 - rows;
    }
    if (state.offset > count) state.offset = 0;
}

struct Row {
    std::string name;
    std::string detail;
    vw::Color detail_colour = colour::muted;
    /// Shown dimmed and not clickable, like Wi-Fi without a wireless card.
    bool disabled = false;
    /// A group heading between choices, not a choice itself.
    bool heading = false;
};

/// A list of choices: a click selects a row, and a click on the selected row
/// continues, as Enter would. `pick` defaults to selecting the row.
void choices(vw::Ui& ui, Area area, const std::vector<Row>& rows, ListState& state,
             std::function<void(std::size_t)> pick = {}, float name_width = 200) {
    auto visible = static_cast<std::size_t>(std::max(1.0F, area.h / (row_height + 4)));
    keep_visible(state, rows.size(), visible);
    // The wheel moves the selection, as the arrow keys do. Under the rows: vw
    // gives a click to the topmost widget, but the wheel to the topmost one
    // with a scroll handler, so this takes only the wheel.
    vw::Widget wheel = ui.hit_area({.width = area.w, .height = area.h,
                                    .input = {.on_scroll = [](const vw::ScrollEvent& event) {
                                        press(Key::of(event.delta > 0 ? Key::Code::Down : Key::Code::Up));
                                    }}});
    ui.move(wheel, area.x, area.y);
    float y = area.y;
    for (std::size_t index = state.offset; index < rows.size() && index < state.offset + visible; ++index) {
        const Row& row = rows[index];
        if (row.heading) {
            text(ui, {.text = row.name, .size = 12, .colour = colour::muted, .weight = vw::weight::semibold},
                 area.x + 6, y + row_height - 22);
            y += row_height + 4;
            continue;
        }
        bool selected = state.selected == index;
        vw::Input input;
        if (!row.disabled) {
            // The handler runs after this build, so it keeps no reference to
            // `state`, which may be a copy (the desktop list's).
            ListState* list = pick ? nullptr : &state;
            input.on_click = [selected, list, index, pick](const vw::ClickEvent&) {
                if (selected) {
                    press(Key::of(Key::Code::Enter));
                } else if (pick) {
                    pick(index);
                } else {
                    list->select(index);
                }
            };
            input.hover = vw::Hover{.color = selected ? colour::accent_container : colour::container_high};
        }
        vw::Widget box = ui.rectangle({.width = area.w, .height = row_height, .radius = radius,
                                       .color = selected ? colour::accent_container : colour::container_low,
                                       .input = input});
        ui.move(box, area.x, y);
        if (selected) {
            vw::Widget mark = ui.rectangle({.width = 4, .height = row_height - 20, .radius = 2, .color = colour::accent});
            ui.move(mark, area.x + 8, y + 10);
        }
        vw::Color name_colour = row.disabled ? colour::muted : (selected ? colour::accent : colour::text);
        vw::Widget name = ui.text({.text = row.name, .font = body_font, .size = 15,
                                   .weight = selected ? vw::weight::semibold : vw::weight::medium,
                                   .color = name_colour, .max_width = name_width, .max_lines = 1});
        ui.move(name, area.x + 22, y + (row_height - name.height) / 2);
        if (!row.detail.empty()) {
            vw::Widget detail = ui.text({.text = row.detail, .font = body_font, .size = 13,
                                         .color = row.detail_colour, .max_width = area.w - name_width - 44,
                                         .max_lines = 1});
            ui.move(detail, area.x + 22 + name_width + 12, y + (row_height - detail.height) / 2);
        }
        y += row_height + 4;
    }
}

std::vector<Row> rows_of(auto values, auto name, auto detail) {
    std::vector<Row> rows;
    for (auto value : values) rows.push_back({tr(name(value)), detail(value)});
    return rows;
}

/// A labelled text box showing an App Input; typing reaches it through the
/// key handler. `focus` is called when it is clicked.
float field(vw::Ui& ui, const std::string& label, const Input& input, bool focused, float x, float y, float width,
            std::function<void()> focus = {}) {
    text(ui, {.text = label, .size = 13, .colour = focused ? colour::accent : colour::muted,
              .weight = vw::weight::medium},
         x + 4, y);
    float box_y = y + 22;
    vw::Input click;
    if (focus) click.on_click = [focus](const vw::ClickEvent&) { focus(); };
    vw::Widget box = ui.rectangle({.width = width, .height = 44, .radius = 12, .color = colour::container_low,
                                   .border_width = focused ? 2.0F : 1.0F,
                                   .border_color = focused ? colour::accent : colour::outline, .input = click});
    ui.move(box, x, box_y);
    std::string shown = input.display();
    vw::Widget value = ui.text({.text = shown, .font = body_font, .size = 15, .color = colour::text,
                                .max_width = width - 32, .max_lines = 1, .ellipsize = "start"});
    ui.move(value, x + 14, box_y + (44 - value.height) / 2);
    if (focused) {
        vw::Widget caret = ui.rectangle({.width = 2, .height = 20, .radius = 1, .color = colour::accent});
        ui.move(caret, x + 14 + value.width + 2, box_y + 12);
    }
    return 22 + 44;
}

/// Wrapped text; returns its height.
float paragraph(vw::Ui& ui, const std::string& value, float x, float y, float width, vw::Color colour_value,
                float size = 14, int weight = vw::weight::regular) {
    if (value.empty()) return 0;
    vw::Widget widget = text(ui, {.text = value, .size = size, .colour = colour_value, .weight = weight,
                                  .max_width = width},
                             x, y);
    return widget.height;
}

// --- Screens ----------------------------------------------------------------

void draw_welcome(vw::Ui& ui, Area area) {
    float y = area.y + std::max(24.0F, area.h / 2 - 220);
    float centre = area.x + area.w / 2;
    if (!logo_path.empty()) {
        try {
            vw::Widget logo = ui.image({.path = logo_path, .width = 120, .height = 120,
                                        .fit = vw::ImageFit::contain});
            ui.move(logo, centre - 60, y);
        } catch (const std::exception&) {
        }
    }
    y += 140;
    vw::Widget name = ui.text({.text = "Runix", .font = display_font, .size = 44, .weight = vw::weight::bold,
                               .color = colour::text});
    ui.move(name, centre - name.width / 2, y);
    y += name.height + 4;
    vw::Widget tagline = ui.text({.text = tr("A NixOS that runs on runit."), .font = body_font, .size = 16,
                                  .color = colour::muted});
    ui.move(tagline, centre - tagline.width / 2, y);
    y += tagline.height + 28;
    vw::Widget body = ui.text(
        {.text = tr("This installs Runix on a whole disk. Nothing is changed until you confirm on the last screen."),
         .font = body_font, .size = 15, .color = colour::text, .max_width = 460, .align = "center"});
    ui.move(body, centre - body.width / 2, y);
    y += body.height + 32;
    vw::Widget probe = ui.text({.text = tr("begin"), .font = body_font, .size = 14});
    ui.hide(probe);
    float begin_width = probe.width + 36;
    button(ui, tr("begin"), centre - begin_width / 2, y, true, [] { press(Key::of(Key::Code::Enter)); });
    y += 64;
    if (i18n::languages().size() > 1) {
        std::string language = "English";
        for (const auto& entry : i18n::languages())
            if (entry.code == i18n::current()) language = entry.name;
        vw::Widget current = ui.text({.text = tr("Language") + ": " + language, .font = body_font, .size = 14,
                                      .color = colour::accent,
                                      .input = {.on_click = [](const vw::ClickEvent&) { press(Key::character("l")); }}});
        ui.move(current, centre - current.width / 2, y);
    }
}

void draw_network(vw::Ui& ui, App& app, Area area) {
    std::string status;
    std::string detail;
    view::Tint status_tint = view::Tint::Accent;
    if (app.connecting) {
        status = i18n::format("Joining {}...", {*app.connecting});
        status_tint = view::Tint::Warn;
    } else if (app.online == OnlineState::Online) {
        status = tr("Online");
        if (!app.mirror.empty()) detail = i18n::format("through the mirror {}", {app.mirror});
    } else if (app.online == OnlineState::Checking) {
        status = tr("Checking the connection...");
        detail = tr("tries mirrors if blocked");
        status_tint = view::Tint::Warn;
    } else {
        status = tr("Offline");
        detail = tr("wired networks connect by themselves");
        status_tint = view::Tint::Error;
    }
    Area line = area.take(28);
    vw::Widget dot = ui.rectangle({.width = 10, .height = 10, .radius = 5, .color = tint(status_tint)});
    ui.move(dot, line.x + 4, line.y + 7);
    vw::Widget label = text(ui, {.text = status, .size = 16, .colour = tint(status_tint), .weight = vw::weight::semibold},
                            line.x + 22, line.y);
    if (!detail.empty()) text(ui, {.text = detail, .size = 14, .colour = colour::muted}, line.x + 34 + label.width, line.y + 2);
    if (app.online == OnlineState::Online && !app.mirror.empty()) {
        area.take(paragraph(ui, tr("cache.nixos.org is blocked or slow here, as in Russia."), area.x, area.y, area.w,
                            tint(view::Tint::Warn)) + 4);
        area.take(paragraph(ui, tr("Tried every mirror; the fastest working one is used."), area.x, area.y, area.w,
                            colour::muted));
    }
    area.take(16);
    if (!app.wireless) {
        paragraph(ui, tr("No wireless card found."), area.x, area.y, area.w, colour::muted);
        return;
    }
    if (app.networks.empty()) {
        paragraph(ui, app.scanning ? tr("Looking for Wi-Fi networks...") : tr("No Wi-Fi networks found. Press r to scan again."),
                  area.x, area.y, area.w, colour::muted);
        return;
    }
    std::vector<Row> rows;
    for (const auto& network : app.networks) rows.push_back({network.ssid, tr(network.secured ? N_("secured") : N_("open"))});
    choices(ui, area, rows, app.network_list, {}, 320);
}

void draw_disks(vw::Ui& ui, App& app, Area area) {
    if (app.disks.empty()) {
        area.take(paragraph(ui, tr("No usable disk was found."), area.x, area.y, area.w, tint(view::Tint::Warn), 16,
                            vw::weight::semibold) + 8);
        paragraph(ui, i18n::format("Runix needs a writable disk of at least {}. Press r to look again.",
                                   {util::format_size(system_probe::minimum_disk_bytes)}),
                  area.x, area.y, area.w, colour::muted);
        return;
    }
    std::vector<Row> rows;
    for (const auto& disk : app.disks) rows.push_back({disk.path + "   " + util::format_size(disk.size), disk.model});
    choices(ui, area, rows, app.disk_list, {}, 260);
}

/// The whole disk as one rounded bar, each segment labelled when it fits,
/// with a legend under it.
float disk_map(vw::Ui& ui, const std::vector<view::Segment>& segments, Area area, bool legend) {
    std::uint64_t total = view::total_size(segments);
    float bar = 44;
    vw::Widget back = ui.rectangle({.width = area.w, .height = bar, .radius = radius, .color = colour::container_low});
    ui.move(back, area.x, area.y);
    float x = area.x;
    float gap = 3;
    float room = area.w - gap * static_cast<float>(segments.empty() ? 0 : segments.size() - 1);
    for (const auto& segment : segments) {
        float width = total ? std::max(8.0F, room * static_cast<float>(static_cast<double>(segment.size) / static_cast<double>(total)))
                            : 0;
        width = std::min(width, area.x + area.w - x);
        vw::Color fill = segment.free ? colour::container_high : tint(segment.tint);
        vw::Widget box = ui.rectangle({.width = width, .height = bar, .radius = 10, .color = fill});
        ui.move(box, x, area.y);
        std::string label = segment.short_label + " " + util::percent(segment.size, total);
        vw::Widget caption = ui.text({.text = label, .font = body_font, .size = 13, .weight = vw::weight::semibold,
                                      .color = segment.free ? colour::muted : colour::surface});
        if (caption.width + 12 <= width) {
            ui.move(caption, x + (width - caption.width) / 2, area.y + (bar - caption.height) / 2);
        } else {
            ui.hide(caption);
        }
        x += width + gap;
    }
    float height = bar;
    if (!legend) return height;
    float y = area.y + bar + 16;
    for (const auto& segment : segments) {
        vw::Widget swatch = ui.rectangle({.width = 12, .height = 12, .radius = 4,
                                          .color = segment.free ? colour::container_high : tint(segment.tint)});
        ui.move(swatch, area.x + 4, y + 4);
        text(ui, {.text = segment.label, .size = 14, .weight = vw::weight::medium, .max_width = 150, .max_lines = 1},
             area.x + 26, y);
        text(ui, {.text = util::format_size(segment.size), .size = 14}, area.x + 190, y);
        text(ui, {.text = util::percent(segment.size, total), .size = 14, .weight = vw::weight::semibold},
             area.x + 290, y);
        text(ui, {.text = segment.detail, .size = 13, .colour = colour::muted, .max_width = area.w - 370,
                  .max_lines = 1},
             area.x + 360, y + 1);
        y += 26;
    }
    return y - area.y;
}

void draw_partitioning(vw::Ui& ui, App& app, Area area) {
    std::vector<Row> rows{{tr("Automatic"), tr("erase the whole disk and partition it for you")},
                          {tr("Manual"), tr("use existing partitions, or make them in cfdisk")}};
    choices(ui, area.take(2 * (row_height + 4)), rows, app.partitioning_list, {}, 160);
    area.take(20);
    std::uint64_t size = view::disk_size(app);
    disk_map(ui, app.manual() ? view::manual_segments(app, size) : view::automatic_segments(size), area, true);
}

void draw_partitions(vw::Ui& ui, App& app, Area area) {
    area.take(disk_map(ui, view::manual_segments(app, view::disk_size(app)), area, false) + 20);
    Area status = {area.x, area.y + std::max(0.0F, area.h - 44), area.w, 44};
    area.h = std::max(0.0F, area.h - 52);
    if (app.partitions.empty()) {
        paragraph(ui, tr("This disk has no partitions yet. Press e to create them in cfdisk."), area.x, area.y, area.w,
                  colour::muted);
    } else {
        std::vector<Row> rows;
        for (const auto& partition : app.partitions) {
            auto tag = view::partition_tag(app, partition);
            std::string detail = view::describe(partition);
            if (!tag.text.empty()) detail += "  ·  " + tag.text;
            rows.push_back({partition.path + "   " + util::format_size(partition.size), detail,
                            tag.text.empty() ? colour::muted : tint(tag.tint)});
        }
        choices(ui, area, rows, app.partition_list, {}, 240);
    }
    auto note = view::partitions_status(app);
    paragraph(ui, note.text, status.x, status.y, status.w, tint(note.tint), 14,
              note.bold ? vw::weight::semibold : vw::weight::regular);
}

void draw_desktop(vw::Ui& ui, App& app, Area area) {
    // Headings are rows of their own, so the selection maps between the
    // choice and its row.
    std::vector<Row> rows;
    std::vector<std::optional<std::size_t>> choice_of;
    std::optional<std::size_t> selected_row;
    const char* heading = nullptr;
    for (std::size_t index = 0; index < config::desktops.size(); ++index) {
        auto desktop = config::desktops[index];
        if (const char* group = config::group(desktop); !heading || std::string(group) != heading) {
            rows.push_back({tr(group), "", colour::muted, false, true});
            choice_of.push_back(std::nullopt);
            heading = group;
        }
        if (app.desktop_list.selected == index) selected_row = rows.size();
        rows.push_back({tr(config::name(desktop)), tr(config::description(desktop))});
        choice_of.push_back(index);
    }
    ListState state{selected_row, app.desktop_list.offset};
    if (selected_row && *selected_row > 0 && rows[*selected_row - 1].heading && *selected_row - 1 < state.offset)
        state.offset = *selected_row - 1;
    choices(ui, area, rows, state,
            [&app, choice_of](std::size_t row) {
                if (choice_of[row]) app.desktop_list.select(*choice_of[row]);
            },
            220);
    app.desktop_list.offset = state.offset;
}

void draw_connection(vw::Ui& ui, App& app, Area area) {
    std::vector<Row> rows;
    for (auto network : config::networks) {
        bool missing = network == config::Network::Wifi && !app.wireless;
        rows.push_back({tr(config::name(network)), missing ? tr("no wireless card") : "", colour::muted, missing});
    }
    choices(ui, area, rows, app.connection_list, {}, 380);
}

void draw_devices(vw::Ui& ui, App& app, Area area) {
    auto suggested = config::suggested_device_manager(app.connection());
    std::vector<Row> rows;
    for (auto manager : config::device_managers) {
        std::string detail = tr(config::description(manager));
        if (manager == suggested) detail += "  " + tr("(suggested)");
        rows.push_back({config::name(manager), detail});
    }
    choices(ui, area, rows, app.device_list,
            [&app](std::size_t index) {
                app.device_list.select(index);
                app.device_chosen = true;
            },
            120);
}

void draw_account(vw::Ui& ui, App& app, Area area) {
    float width = std::min(area.w, 460.0F);
    const std::array<std::pair<const char*, Input*>, 4> fields{{
        {N_("Host name"), &app.host},
        {N_("User name"), &app.user},
        {N_("Password"), &app.password},
        {N_("Confirm password"), &app.confirm},
    }};
    for (std::size_t index = 0; index < fields.size(); ++index) {
        area.take(field(ui, tr(fields[index].first), *fields[index].second, app.focus == index, area.x, area.y, width,
                        [&app, index] { app.focus = index; }) +
                  14);
    }
    if (app.form_error) paragraph(ui, *app.form_error, area.x, area.y, area.w, tint(view::Tint::Error));
}

void draw_server(vw::Ui& ui, App& app, Area area) {
    const std::array<std::tuple<const char*, Input*, const char*>, 3> fields{{
        {N_("Domain"), &app.domain, N_("served from /srv/www/DOMAIN; empty serves only your local network")},
        {N_("Tunnel ID"), &app.tunnel_id, N_("from cloudflared tunnel create; turns the Cloudflare Tunnel on")},
        {N_("SSH public key"), &app.ssh_key, N_("logins with this key only; empty keeps password logins")},
    }};
    for (std::size_t index = 0; index < fields.size(); ++index) {
        auto [label, input, note] = fields[index];
        area.take(field(ui, tr(label), *input, app.server_focus == index, area.x, area.y, area.w,
                        [&app, index] { app.server_focus = index; }) +
                  4);
        area.take(paragraph(ui, tr(note), area.x + 4, area.y, area.w, colour::muted, 13) + 14);
    }
    if (app.server_error) paragraph(ui, *app.server_error, area.x, area.y, area.w, tint(view::Tint::Error));
}

void draw_timezone(vw::Ui& ui, App& app, Area area) {
    area.take(field(ui, tr("Search"), app.zone_filter, true, area.x, area.y, area.w) + 16);
    std::vector<Row> rows;
    for (const auto& zone : app.visible_zones()) rows.push_back({zone, ""});
    if (rows.empty()) {
        paragraph(ui, tr("No time zone matches."), area.x, area.y, area.w, colour::muted);
        return;
    }
    choices(ui, area, rows, app.zone_list, {}, area.w - 60);
}

void draw_review(vw::Ui& ui, App& app, Area area) {
    auto summary = app.summary();
    float card = static_cast<float>(summary.size()) * 26 + 28;
    vw::Widget box = ui.rectangle({.width = area.w, .height = card, .radius = 18, .color = colour::container_low});
    ui.move(box, area.x, area.y);
    float y = area.y + 14;
    for (const auto& [label, value] : summary) {
        text(ui, {.text = tr(label), .size = 14, .colour = colour::muted}, area.x + 20, y);
        text(ui, {.text = value, .size = 14, .weight = vw::weight::medium, .max_width = area.w - 200, .max_lines = 1},
             area.x + 180, y);
        y += 26;
    }
    area.take(card + 16);
    area.take(paragraph(ui, view::erase_warning(app), area.x, area.y, area.w, tint(view::Tint::Error), 15,
                        vw::weight::semibold) +
              14);
    area.take(field(ui, i18n::format("Type {}", {confirmation_word}), app.confirmation, true, area.x, area.y,
                    std::min(area.w, 320.0F)) +
              12);
    if (app.confirmation.value == confirmation_word)
        paragraph(ui, tr("Press Enter to install."), area.x, area.y, area.w, colour::accent, 15, vw::weight::semibold);
}

float progress(vw::Ui& ui, App& app, Area area) {
    double fraction = app.overall_progress();
    char label[48];
    std::snprintf(label, sizeof label, "%d%%  ·  %s", static_cast<int>(fraction * 100), view::elapsed(app).c_str());
    vw::Widget caption = text(ui, {.text = label, .size = 14, .weight = vw::weight::semibold}, 0, 0);
    float bar_width = area.w - caption.width - 16;
    ui.move(caption, area.x + bar_width + 16, area.y);
    vw::Widget track = ui.rectangle({.width = bar_width, .height = 10, .radius = 5, .color = colour::container_high});
    ui.move(track, area.x, area.y + 6);
    float filled = std::max(10.0F, bar_width * static_cast<float>(fraction));
    vw::Widget fill = ui.rectangle({.width = filled, .height = 10, .radius = 5, .color = colour::accent});
    ui.move(fill, area.x, area.y + 6);
    return 24;
}

float phases(vw::Ui& ui, App& app, Area area) {
    float y = area.y;
    for (std::size_t index = 0; index < install::phases.size(); ++index) {
        auto state = view::phase(app, index);
        vw::Color dot = state == view::Phase::Done      ? colour::accent
                        : state == view::Phase::Failed  ? tint(view::Tint::Error)
                        : state == view::Phase::Current ? colour::text
                                                        : colour::container_highest;
        float pulse = state == view::Phase::Current ? 3.0F * static_cast<float>(app.frame % 10 < 5) : 0.0F;
        vw::Widget mark = ui.rectangle({.width = 10 + pulse, .height = 10 + pulse, .radius = 6, .color = dot});
        ui.move(mark, area.x + 4 - pulse / 2, y + 6 - pulse / 2);
        text(ui, {.text = tr(install::phases[index]), .size = 14,
                  .colour = state == view::Phase::Pending ? colour::muted : colour::text,
                  .weight = state == view::Phase::Current ? vw::weight::semibold : vw::weight::regular},
             area.x + 24, y);
        y += 24;
    }
    return y - area.y;
}

void log_view(vw::Ui& ui, App& app, Area area) {
    if (area.h < 40) return;
    vw::Widget box = ui.rectangle({.width = area.w, .height = area.h, .radius = 14, .color = colour::container_low,
                                   .input = {.on_scroll = [](const vw::ScrollEvent& event) {
                                       press(Key::of(event.delta > 0 ? Key::Code::PageDown : Key::Code::PageUp));
                                   }}});
    ui.move(box, area.x, area.y);
    float line = 17;
    auto rows = static_cast<std::size_t>(std::max(0.0F, (area.h - 20) / line));
    std::size_t end = app.log.size() > app.scroll ? app.log.size() - app.scroll : 0;
    std::size_t start = end > rows ? end - rows : 0;
    float y = area.y + 10;
    for (std::size_t index = start; index < end; ++index) {
        text(ui, {.text = app.log[index], .size = 12, .colour = colour::muted, .font = mono_font,
                  .max_width = area.w - 24, .max_lines = 1},
             area.x + 12, y);
        y += line;
    }
}

/// Any game's board, drawn cell by cell in a monospace grid.
void draw_game(vw::Ui& ui, App& app, Area area) {
    games::Frame frame = app.game->frame();
    vw::Widget probe = ui.text({.text = "0000000000", .font = mono_font, .size = 16});
    ui.hide(probe);
    float cell_w = probe.width / 10;
    float cell_h = probe.height;
    float width = cell_w * static_cast<float>(frame.width) + 24;
    float height = cell_h * static_cast<float>(frame.height) + 24;
    float x0 = area.x + std::max(0.0F, (area.w - width) / 2);
    vw::Widget board = ui.rectangle({.width = width, .height = height, .radius = 16, .color = colour::container_low,
                                     .border_width = 1, .border_color = colour::outline});
    ui.move(board, x0, area.y);
    for (int y = 0; y < frame.height; ++y) {
        // Runs of one role, so each row is a few text widgets.
        int x = 0;
        while (x < frame.width) {
            const games::Cell& first = frame.at(x, y);
            std::string run;
            int start = x;
            while (x < frame.width && frame.at(x, y).role == first.role && frame.at(x, y).bold == first.bold) {
                run += frame.at(x, y).glyph;
                ++x;
            }
            if (run.find_first_not_of(' ') == std::string::npos) continue;
            text(ui, {.text = run, .size = 16, .colour = role_colour(first.role),
                      .weight = first.bold ? vw::weight::bold : vw::weight::regular, .font = mono_font},
                 x0 + 12 + cell_w * static_cast<float>(start), area.y + 12 + cell_h * static_cast<float>(y));
        }
    }
    std::string banner = frame.banner;
    vw::Color banner_colour = role_colour(frame.banner_role);
    if (app.done_while_playing) {
        banner = tr("Runix is installed · press Enter");
        banner_colour = colour::accent;
    }
    if (!banner.empty()) {
        vw::Widget caption = ui.text({.text = banner, .font = body_font, .size = 16, .weight = vw::weight::bold,
                                      .color = colour::surface});
        vw::Widget pill = ui.rectangle({.width = caption.width + 32, .height = caption.height + 16, .radius = 999,
                                        .color = banner_colour});
        float px = x0 + (width - caption.width - 32) / 2;
        float py = area.y + (height - caption.height - 16) / 2;
        ui.move(pill, px, py);
        ui.hide(caption);
        vw::Widget shown = ui.text({.text = banner, .font = body_font, .size = 16, .weight = vw::weight::bold,
                                    .color = colour::surface});
        ui.move(shown, px + 16, py + 8);
    }
    std::string status = frame.status;
    int best = app.best_score(app.game_index);
    if (best > 0) status = i18n::format("best {}", {std::to_string(best)}) + "   " + status;
    text(ui, {.text = status, .size = 13, .colour = colour::muted}, x0 + 4, area.y + height + 8);
    // The board size that fits here, for the next game started.
    app.game_columns = std::clamp(static_cast<int>((area.w - 24) / cell_w), 20, 60);
    app.game_rows = std::clamp(static_cast<int>((area.h - 60) / cell_h), 6, 14);
}

void draw_hub(vw::Ui& ui, App& app, Area area) {
    Area heading = area.take(30);
    vw::Widget title = text(ui, {.text = tr("Games"), .size = 17, .weight = vw::weight::semibold}, heading.x, heading.y);
    text(ui, {.text = tr("while Nix installs; the install keeps going"), .size = 13, .colour = colour::muted},
         heading.x + title.width + 12, heading.y + 3);
    std::vector<Row> rows;
    const auto& entries = games::catalog();
    for (std::size_t index = 0; index < entries.size(); ++index) {
        std::string detail = tr(entries[index].description);
        int best = app.best_score(index);
        if (best > 0) detail += "  ·  " + i18n::format("best {}", {std::to_string(best)});
        rows.push_back({tr(entries[index].name), detail});
    }
    choices(ui, area.take(static_cast<float>(rows.size()) * (row_height + 4)), rows, app.hub_list, {}, 140);
    if (app.done_while_playing) {
        area.take(12);
        paragraph(ui, tr("Runix is installed · press Enter"), area.x, area.y, area.w, colour::accent, 15,
                  vw::weight::semibold);
    }
}

void draw_installing(vw::Ui& ui, App& app, Area area) {
    if (app.in_games()) {
        std::size_t current = std::min(app.phase, install::phases.size() - 1);
        Area line = area.take(26);
        vw::Widget name = text(ui, {.text = tr(install::phases[current]), .size = 15, .weight = vw::weight::semibold},
                               line.x, line.y);
        text(ui, {.text = i18n::format("step {} of {}", {std::to_string(current + 1), std::to_string(install::phases.size())}),
                  .size = 13, .colour = colour::muted},
             line.x + name.width + 12, line.y + 2);
        area.take(progress(ui, app, area.take(24)) + 12);
        if (app.game) {
            draw_game(ui, app, area);
        } else {
            draw_hub(ui, app, area);
        }
        return;
    }
    Area left = area;
    left.w = std::min(260.0F, area.w * 0.4F);
    phases(ui, app, left);
    Area right{area.x + left.w + 20, area.y, area.w - left.w - 20, area.h};
    right.take(progress(ui, app, right.take(24)) + 10);
    if (!app.nix.summary.empty() || !app.nix.current.empty()) {
        right.take(paragraph(ui, app.nix.summary, right.x, right.y, right.w, colour::text, 14, vw::weight::semibold) + 2);
        right.take(text(ui, {.text = app.nix.current, .size = 13, .colour = colour::muted, .max_width = right.w,
                             .max_lines = 1},
                        right.x, right.y)
                       .height +
                   12);
    }
    log_view(ui, app, right);
}

void draw_failed(vw::Ui& ui, App& app, Area area) {
    area.take(paragraph(ui, app.error.value_or(tr("The installation failed.")), area.x, area.y, area.w,
                        tint(view::Tint::Error), 15, vw::weight::semibold) +
              6);
    area.take(paragraph(ui, i18n::format("Full log: {}", {install::log_path}), area.x, area.y, area.w, colour::muted, 13) + 6);
    if (app.uploading) {
        area.take(paragraph(ui, tr("Uploading the log..."), area.x, area.y, area.w, tint(view::Tint::Warn)) + 6);
    } else if (app.upload_url) {
        area.take(paragraph(ui, tr("Log uploaded:") + " " + *app.upload_url, area.x, area.y, area.w, colour::accent, 14,
                            vw::weight::semibold) +
                  4);
        area.take(paragraph(ui, i18n::format("Open an issue at {} and include this link.", {report::issues_url}), area.x,
                            area.y, area.w, colour::muted, 13) +
                  6);
    } else if (app.upload_error) {
        area.take(paragraph(ui, i18n::format("Upload failed: {}", {*app.upload_error}), area.x, area.y, area.w,
                            tint(view::Tint::Error)) +
                  6);
    }
    area.take(10);
    Area left = area;
    left.w = std::min(260.0F, area.w * 0.4F);
    phases(ui, app, left);
    Area right{area.x + left.w + 20, area.y, area.w - left.w - 20, area.h};
    log_view(ui, app, right);
}

void draw_done(vw::Ui& ui, App& app, Area area) {
    area.take(paragraph(ui, tr("Runix is installed."), area.x, area.y, area.w, colour::accent, 20, vw::weight::bold) + 4);
    area.take(paragraph(ui, i18n::format("Finished in {}.", {view::elapsed(app)}), area.x, area.y, area.w, colour::muted) + 18);
    std::vector<Row> rows;
    for (const char* action : done_actions) rows.push_back({tr(action), ""});
    choices(ui, area, rows, app.done_list, {}, area.w - 60);
}

void draw_content(vw::Ui& ui, App& app, Area area) {
    switch (app.screen) {
        case Screen::Welcome: break;
        case Screen::Network: draw_network(ui, app, area); break;
        case Screen::Disk: draw_disks(ui, app, area); break;
        case Screen::Bootloader:
            choices(ui, area,
                    rows_of(config::loaders, [](auto value) { return config::name(value); },
                            [](auto value) { return tr(config::description(value)); }),
                    app.bootloader_list, {}, 140);
            break;
        case Screen::Kernel:
            choices(ui, area,
                    rows_of(config::kernels, [](auto value) { return config::name(value); },
                            [](auto value) { return tr(config::description(value)); }),
                    app.kernel_list, {}, 200);
            break;
        case Screen::Partitioning: draw_partitioning(ui, app, area); break;
        case Screen::Partitions: draw_partitions(ui, app, area); break;
        case Screen::Filesystem: {
            std::size_t count = config::filesystems.size();
            choices(ui, area.take(static_cast<float>(count) * (row_height + 4)),
                    rows_of(config::filesystems, [](auto value) { return config::name(value); },
                            [](auto value) { return tr(config::description(value)); }),
                    app.filesystem_list, {}, 140);
            area.take(10);
            if (app.filesystem_error)
                paragraph(ui, *app.filesystem_error, area.x, area.y, area.w, tint(view::Tint::Error));
            break;
        }
        case Screen::Account: draw_account(ui, app, area); break;
        case Screen::Timezone: draw_timezone(ui, app, area); break;
        case Screen::Desktop: draw_desktop(ui, app, area); break;
        case Screen::Server: draw_server(ui, app, area); break;
        case Screen::Connection: draw_connection(ui, app, area); break;
        case Screen::Devices: draw_devices(ui, app, area); break;
        case Screen::Review: draw_review(ui, app, area); break;
        case Screen::Installing: draw_installing(ui, app, area); break;
        case Screen::Failed: draw_failed(ui, app, area); break;
        case Screen::Done: draw_done(ui, app, area); break;
    }
}

/// Step dots, the title and the line under it; returns their height.
float header(vw::Ui& ui, App& app, Area area) {
    float y = area.y;
    if (!logo_path.empty()) {
        try {
            vw::Widget logo = ui.image({.path = logo_path, .width = 28, .height = 28, .fit = vw::ImageFit::contain});
            ui.move(logo, area.x, y);
        } catch (const std::exception&) {
        }
    }
    text(ui, {.text = "Runix", .size = 17, .weight = vw::weight::bold, .font = display_font}, area.x + 38, y + 2);
    // The steps, as dots growing into a pill for the current one.
    auto [steps, current] = view::steps(app);
    bool found = current < steps.size();
    float x = area.x + area.w;
    std::vector<std::pair<float, vw::Color>> dots;
    float total = 0;
    for (std::size_t index = 0; index < steps.size(); ++index) {
        float width = found && index == current ? 22.0F : 8.0F;
        vw::Color colour_value = !found || index < current ? colour::accent
                                 : index == current        ? colour::text
                                                           : colour::container_highest;
        dots.push_back({width, colour_value});
        total += width + 6;
    }
    if (found) {
        vw::Widget count = text(ui, {.text = std::to_string(current + 1) + "/" + std::to_string(steps.size()), .size = 13,
                                     .colour = colour::muted},
                                0, 0);
        x -= count.width;
        ui.move(count, x, y + 6);
        x -= 12;
    }
    x -= total;
    for (auto [width, colour_value] : dots) {
        vw::Widget dot = ui.rectangle({.width = width, .height = 8, .radius = 4, .color = colour_value});
        ui.move(dot, x, y + 10);
        x += width + 6;
    }
    y += 52;
    vw::Color heading = app.screen == Screen::Failed ? tint(view::Tint::Error) : colour::text;
    vw::Widget title_widget = text(ui, {.text = tr(title(app.screen)), .size = 30, .colour = heading,
                                        .weight = vw::weight::semibold, .font = display_font},
                                   area.x, y);
    y += title_widget.height + 6;
    y += paragraph(ui, tr(view::subtitle(app)), area.x, y, area.w, colour::muted, 15);
    return y - area.y + 24;
}

/// The hints as buttons: each sends its key, so they do what the console
/// installer's keys do. Enter is the main action.
void footer(vw::Ui& ui, App& app, Area area) {
    auto hints = app.hints();
    float x = area.x + area.w;
    // Right to left: the main action ends up rightmost.
    std::vector<std::pair<std::string, std::string>> buttons;
    std::string legend;
    for (const auto& [key, action] : hints) {
        if (hint_key(key)) {
            buttons.push_back({key, tr(action)});
        } else {
            if (!legend.empty()) legend += "   ·   ";
            legend += key + " " + tr(action);
        }
    }
    std::stable_partition(buttons.begin(), buttons.end(), [](const auto& entry) { return entry.first != "enter"; });
    for (auto it = buttons.rbegin(); it != buttons.rend(); ++it) {
        const auto& [key, label] = *it;
        vw::Widget probe = ui.text({.text = label, .font = body_font, .size = 14, .weight = vw::weight::medium});
        ui.hide(probe);
        float width = probe.width + 36;
        x -= width;
        bool enabled = !(app.screen == Screen::Review && key == "enter" && app.confirmation.value != confirmation_word);
        Key pressed = *hint_key(key);
        button(ui, label, x, area.y, key == "enter", [pressed] { press(pressed); }, enabled);
        x -= 10;
    }
    if (!legend.empty()) text(ui, {.text = legend, .size = 12, .colour = colour::muted, .max_width = x - area.x - 16}, area.x, area.y + 12);
}

void draw_modal(vw::Ui& ui, App& app, float width, float height) {
    if (!app.modal) return;
    const Modal& modal = *app.modal;
    vw::Widget scrim = ui.rectangle({.width = width, .height = height, .color = colour::scrim,
                                     .input = {.on_click = [](const vw::ClickEvent&) {}}});
    ui.move(scrim, 0, 0);
    float card_w = std::min(520.0F, width - 48);
    std::string heading;
    std::vector<std::string> lines;
    bool with_field = false;
    std::string label;
    switch (modal.kind) {
        case Modal::Kind::Quit:
            heading = tr("Exit installer");
            lines = {tr("Exit to a shell?"), tr("Run runix-installer to start again.")};
            break;
        case Modal::Kind::WifiName:
            heading = tr("Other network");
            with_field = true;
            label = tr("Network name");
            break;
        case Modal::Kind::WifiPassword:
            heading = tr("Join Wi-Fi");
            lines = {i18n::format("Password for {}", {modal.ssid}), tr("Leave it empty for an open network.")};
            with_field = true;
            label = tr("Password");
            break;
        case Modal::Kind::UploadLog: {
            heading = tr("Upload log");
            std::string service = app.options.paste_url;
            if (auto scheme = service.find("://"); scheme != std::string::npos) service = service.substr(scheme + 3);
            if (!service.empty() && service.back() == '/') service.pop_back();
            lines = {i18n::format("Upload the install log to {}? Anyone with the link can read it. Your host and "
                                  "user names are replaced; disk names and package versions stay.",
                                  {service})};
            break;
        }
        case Modal::Kind::Notice:
            heading = tr("Notice");
            lines = {modal.text};
            break;
    }
    // Laid out once off-screen to learn the height, then placed.
    float inner = card_w - 48;
    float body = 0;
    for (const auto& line : lines) {
        vw::Widget widget = ui.text({.text = line, .font = body_font, .size = 14, .color = colour::text, .max_width = inner});
        ui.hide(widget);
        body += widget.height + 8;
    }
    float card_h = 24 + 36 + body + (with_field ? 76 : 0) + 64;
    float cx = (width - card_w) / 2;
    float cy = (height - card_h) / 2;
    vw::Widget card = ui.rectangle({.width = card_w, .height = card_h, .radius = 24, .color = colour::container,
                                    .border_width = 1, .border_color = colour::outline});
    ui.move(card, cx, cy);
    float y = cy + 24;
    y += text(ui, {.text = heading, .size = 20, .weight = vw::weight::semibold, .font = display_font}, cx + 24, y).height + 12;
    for (std::size_t index = 0; index < lines.size(); ++index) {
        y += paragraph(ui, lines[index], cx + 24, y, inner, index == 0 ? colour::text : colour::muted) + 8;
    }
    if (with_field) y += field(ui, label, modal.input, true, cx + 24, y, inner) + 10;
    float bx = cx + card_w - 24;
    for (auto [key, action] : {std::pair{Key::Code::Enter, N_("confirm")}, std::pair{Key::Code::Esc, N_("cancel")}}) {
        std::string caption = tr(modal.kind == Modal::Kind::UploadLog && key == Key::Code::Enter ? N_("upload") : action);
        vw::Widget probe = ui.text({.text = caption, .font = body_font, .size = 14, .weight = vw::weight::medium});
        ui.hide(probe);
        bx -= probe.width + 36;
        button(ui, caption, bx, cy + card_h - 60, key == Key::Code::Enter, [key] { press(Key::of(key)); });
        bx -= 10;
    }
}

/// While cfdisk or the chroot is open in a terminal window.
void draw_external(vw::Ui& ui, float width, float height) {
    vw::Widget scrim = ui.rectangle({.width = width, .height = height, .color = colour::scrim,
                                     .input = {.on_click = [](const vw::ClickEvent&) {}}});
    ui.move(scrim, 0, 0);
    vw::Widget message = ui.text({.text = tr("Finish in the terminal window, then close it to come back."),
                                  .font = body_font, .size = 16, .weight = vw::weight::medium, .color = colour::text,
                                  .max_width = width - 96, .align = "center"});
    ui.move(message, (width - message.width) / 2, (height - message.height) / 2);
}

void build(vw::Ui& ui) {
    App& app = *installer;
    while (auto message = queue_holder->pop()) app.on_message(std::move(*message));
    {
        std::lock_guard lock(external_mutex);
        if (external_result) {
            app.after_external(*external_result);
            external_result.reset();
        }
    }
    if (app.external && !external_running) {
        External external = *app.external;
        app.external.reset();
        start_external(external);
    }
    app.tick();
    if (app.exit) {
        // Ends vw's loop; main then reboots or powers off as asked.
        std::raise(SIGTERM);
        return;
    }
    ++app.frame;

    vw::Size size = vw::toplevel_size();
    float width = size.width ? static_cast<float>(size.width) : 980.0F;
    float height = size.height ? static_cast<float>(size.height) : 720.0F;
    ui.rectangle({.width = width, .height = height, .color = colour::surface});

    float column = std::min(content_width, width - 64);
    Area page{(width - column) / 2, 28, column, height - 28 - 24};
    Area foot{page.x, height - 24 - 40, column, 40};
    page.h -= 40 + 20;
    if (app.screen == Screen::Welcome) {
        draw_welcome(ui, page);
    } else {
        float top = header(ui, app, page);
        page.take(top);
        draw_content(ui, app, page);
    }
    if (app.screen != Screen::Welcome) footer(ui, app, foot);
    if (app.options.demo) {
        vw::Widget badge = ui.text({.text = tr("DEMO · no disks will be changed"), .font = body_font, .size = 12,
                                    .weight = vw::weight::semibold, .color = colour::surface});
        vw::Widget pill = ui.rectangle({.width = badge.width + 20, .height = badge.height + 8, .radius = 999,
                                        .color = tint(view::Tint::Warn)});
        ui.move(pill, width - badge.width - 32, 12);
        ui.hide(badge);
        vw::Widget shown = ui.text({.text = tr("DEMO · no disks will be changed"), .font = body_font, .size = 12,
                                    .weight = vw::weight::semibold, .color = colour::surface});
        ui.move(shown, width - badge.width - 22, 16);
    }
    draw_modal(ui, app, width, height);
    if (external_running) draw_external(ui, width, height);

    ui.keyboard([](const vw::KeyEvent& event) {
        if (external_running) return true;
        // Pasting, for SSH keys and Wi-Fi passwords.
        if (event.ctrl && (event.name == "v" || event.name == "V")) {
            std::string pasted = vw::clipboard_text().value_or("");
            for (char& character : pasted)
                if (character == '\n' || character == '\r') character = ' ';
            if (!pasted.empty()) press(Key::character(pasted));
            return true;
        }
        if (auto key = key_of(event)) press(*key);
        return true;
    });
    ui.toplevel({.width = 980, .height = 720,
                 .refresh_interval = app.playing() ? 0.02 : (app.screen == Screen::Installing ? 0.25 : 0.1),
                 .title = tr("Install Runix"), .app_id = "runix-installer",
                 .on_close = [] {
                     // Closing the window mid-install would leave half a system.
                     if (installer->screen == Screen::Installing) return;
                     if (!installer->exit) installer->exit = Exit::Shell;
                     std::raise(SIGTERM);
                 }});
}

}  // namespace

int main(int argc, char** argv) {
    bool demo = false;
    bool demo_fail = false;
    std::optional<std::string> language;
    for (int index = 1; index < argc; ++index) {
        std::string argument = argv[index];
        if (argument == "--demo") {
            demo = true;
        } else if (argument == "--demo-fail") {
            demo = true;
            demo_fail = true;
        } else if (argument == "--language" && index + 1 < argc) {
            language = argv[++index];
        } else if (argument == "-h" || argument == "--help") {
            std::fputs("Usage: runix-installer-gui [--demo] [--demo-fail] [--language CODE]\n"
                       "The same installer as runix-installer, in a window.\n",
                       stdout);
            return 0;
        } else {
            std::fprintf(stderr, "runix-installer-gui: unknown argument: %s\n", argument.c_str());
            return 2;
        }
    }
    if (!demo && geteuid() != 0) {
        std::fputs("runix-installer-gui: run this as root, or use --demo to try the interface\n", stderr);
        return 1;
    }
    std::signal(SIGPIPE, SIG_IGN);
    std::setlocale(LC_ALL, "");

    auto env = [](const char* name) -> std::optional<std::string> {
        const char* value = std::getenv(name);
        return value ? std::optional<std::string>(value) : std::nullopt;
    };
    Options options;
    options.demo = demo;
    options.demo_fail = demo_fail;
    options.paste_url = env("RUNIX_LOG_PASTE_URL").value_or(report::default_paste_url);
    options.flake = env("RUNIX_INSTALL_FLAKE").value_or("github:runix-community/runix");
    options.zoneinfo = system_probe::find_zoneinfo(
        {env("RUNIX_ZONEINFO"), env("TZDIR"), std::string("/usr/share/zoneinfo"), std::string("/etc/zoneinfo")});
    if (auto directories = env("RUNIX_INSTALLER_TRANSLATIONS")) {
        const std::string& list = *directories;
        for (std::size_t start = 0; start <= list.size();) {
            std::size_t end = list.find(':', start);
            if (end == std::string::npos) end = list.size();
            if (end > start)
                for (const auto& problem : i18n::load(list.substr(start, end - start)))
                    std::fprintf(stderr, "runix-installer-gui: %s\n", problem.c_str());
            start = end + 1;
        }
    }
    if (auto path = env("RUNIX_INSTALLER_SETTINGS")) {
        std::ifstream file(*path);
        std::stringstream text_stream;
        text_stream << file.rdbuf();
        std::string problem = file ? read_defaults(text_stream.str(), options.defaults) : "cannot be read";
        if (!problem.empty()) std::fprintf(stderr, "runix-installer-gui: %s: %s\n", path->c_str(), problem.c_str());
    }
    if (!language) language = env("RUNIX_INSTALLER_LANGUAGE");
    if (language) options.defaults.language = *language;
    if (!options.defaults.language.empty() && !i18n::use(options.defaults.language))
        std::fprintf(stderr, "runix-installer-gui: no translation for %s, using English\n",
                     options.defaults.language.c_str());
    logo_path = env("RUNIX_INSTALLER_LOGO").value_or("");
    terminal = find_terminal();

    wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    queue_holder = std::make_shared<Queue>();
    queue_holder->notify(wake_fd);
    App app(std::move(options), queue_holder);
    installer = &app;

    int status = 0;
    {
        vw::App window(build);
        window.on_event(wake_fd, [] {
            std::uint64_t count = 0;
            while (read(wake_fd, &count, sizeof count) > 0) {
            }
            return true;
        });
        status = window.run();
    }
    Exit result = app.exit.value_or(Exit::Shell);
    installer = nullptr;
    const char* power = nullptr;
    if (result == Exit::Reboot) power = "reboot";
    if (result == Exit::Poweroff) power = "poweroff";
    if (!power) return status;
    if (demo) {
        std::printf("demo: would run %s\n", power);
        return 0;
    }
    std::string path = std::string("/run/current-system/bin/") + power;
    execl(path.c_str(), power, static_cast<char*>(nullptr));
    std::fprintf(stderr, "runix-installer-gui: could not %s: %s\n", power, std::strerror(errno));
    return 1;
}
