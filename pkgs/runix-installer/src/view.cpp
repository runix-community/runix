#include "view.hpp"

#include <algorithm>
#include <array>
#include <cstdio>

#include "i18n.hpp"
#include "install.hpp"

namespace view {

const char* subtitle(const App& app) {
    switch (app.screen) {
        case Screen::Network: return N_("Runix downloads its packages while installing.");
        case Screen::Disk: return N_("Choose the disk to install Runix on.");
        case Screen::Bootloader:
            return app.boot_mode == config::BootMode::Efi
                       ? N_("This machine boots with UEFI. Both loaders list every Runix generation.")
                       : N_("This machine boots with legacy BIOS. Both loaders list every Runix generation.");
        case Screen::Kernel: return N_("CachyOS kernels come from a separate binary cache, added for you.");
        case Screen::Partitioning: return N_("Let the installer partition the disk, or pick partitions yourself.");
        case Screen::Partitions: return N_("Mark a boot and a root partition. Others are left alone.");
        case Screen::Filesystem: return N_("Choose a filesystem for the root partition.");
        case Screen::Account: return N_("Name this computer and create your administrator account.");
        case Screen::Timezone: return N_("Type to search, then pick yours.");
        case Screen::Desktop: return N_("Desktops take longer to install.");
        case Screen::Server: return N_("All optional; each one can be added to configuration.nix later.");
        case Screen::Connection:
            return app.wireless ? N_("Wi-Fi keeps the network you joined here. NetworkManager needs udevd.")
                                : N_("NetworkManager needs udevd, suggested on the next screen.");
        case Screen::Devices: return N_("What handles devices. The suggestion fits the connection you chose.");
        case Screen::Review: return N_("Last chance to go back. Nothing has changed yet.");
        case Screen::Installing: return N_("This takes a while. Keep the computer powered on.");
        case Screen::Failed: return N_("Nothing past the failed step was run.");
        case Screen::Done: return N_("Remove the installation medium, then reboot.");
        case Screen::Welcome: return "";
    }
    return "";
}

Steps steps(const App& app) {
    Steps result;
    for (Screen step : wizard)
        if (app.applicable(step)) result.steps.push_back(step);
    auto found = std::find(result.steps.begin(), result.steps.end(), app.screen);
    result.current = static_cast<std::size_t>(found - result.steps.begin());
    return result;
}

namespace {

/// Partitions without a role cycle through these; red is kept for errors.
constexpr std::array<Tint, 6> other_tints{
    Tint::Magenta, Tint::Warn, Tint::Cyan, Tint::LightMagenta, Tint::LightYellow, Tint::LightCyan,
};

}  // namespace

std::vector<Segment> automatic_segments(std::uint64_t disk_size) {
    std::uint64_t boot = std::min(install::boot_size, disk_size);
    return {
        {"boot", tr("boot"), tr("FAT32, kernels and the boot loader"), boot, Tint::Blue, false},
        {"root", tr("root"), tr("the system, your files and the Nix store"), disk_size - boot, Tint::Accent, false},
    };
}

const char* role(const App& app, const system_probe::Partition& partition, Tint& tint) {
    if (app.boot_partition == partition.path) {
        tint = Tint::Blue;
        return "boot";
    }
    if (app.root_partition == partition.path) {
        tint = Tint::Accent;
        return "root";
    }
    return nullptr;
}

std::string describe(const system_probe::Partition& partition) {
    std::string fstype = partition.fstype.value_or("empty");
    return partition.kind ? fstype + ", " + *partition.kind : fstype;
}

std::string base_name(const std::string& path) {
    auto slash = path.rfind('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::vector<Segment> manual_segments(const App& app, std::uint64_t disk_size) {
    std::vector<Segment> segments;
    std::size_t next_tint = 0;
    std::uint64_t used = 0;
    for (const auto& partition : app.partitions) {
        used += partition.size;
        std::string name = base_name(partition.path);
        Tint tint = Tint::Magenta;
        Segment segment;
        if (const char* chosen = role(app, partition, tint)) {
            segment.label = name + " " + chosen;
            segment.short_label = chosen;
        } else {
            tint = other_tints[next_tint++ % other_tints.size()];
            segment.label = name;
            segment.short_label = name;
        }
        segment.detail = describe(partition);
        segment.size = partition.size;
        segment.tint = tint;
        segments.push_back(segment);
    }
    std::uint64_t free = disk_size > used ? disk_size - used : 0;
    // GPT and alignment always leave a few MiB, which is not worth showing.
    if (free > 16ull * 1024 * 1024) {
        segments.push_back({"unallocated", tr("free"), tr("create partitions here with cfdisk"), free, Tint::Muted, true});
    }
    return segments;
}

std::uint64_t total_size(const std::vector<Segment>& segments) {
    std::uint64_t total = 0;
    for (const auto& segment : segments) total += segment.size;
    return total;
}

std::uint64_t disk_size(const App& app) {
    const auto* disk = app.disk();
    return disk ? disk->size : 0;
}

Status partitions_status(const App& app) {
    const auto* root = app.partition(app.root_partition);
    if (app.partition_error) return {*app.partition_error, Tint::Error, false};
    if (root && root->fstype)
        return {i18n::format("{} holds {} data. It will be erased.", {root->path, *root->fstype}), Tint::Warn, true};
    return {tr("Only the boot and root partitions are touched."), Tint::Muted, false};
}

Status partition_tag(const App& app, const system_probe::Partition& partition) {
    Tint tint = Tint::Muted;
    if (const char* chosen = role(app, partition, tint)) {
        std::string tag = std::string(chosen) == "boot" ? tr(app.format_boot ? N_("boot, format") : N_("boot, keep"))
                                                        : tr("root, format");
        return {tag, tint, true};
    }
    if (partition.mounted) return {tr("mounted"), Tint::Warn, false};
    return {};
}

std::string erase_warning(const App& app) {
    auto layout = app.layout();
    if (layout.kind == install::DiskLayout::Kind::Automatic) return tr("All data on this disk will be destroyed.");
    if (layout.format_boot) return i18n::format("All data on {} and {} will be destroyed.", {layout.boot, layout.root});
    return i18n::format("All data on {} will be destroyed.", {layout.root});
}

Phase phase(const App& app, std::size_t index) {
    if (index < app.phase || app.phase_done) return Phase::Done;
    if (index == app.phase && app.error) return Phase::Failed;
    if (index == app.phase) return Phase::Current;
    return Phase::Pending;
}

std::string elapsed(const App& app) {
    App::Clock::duration time{};
    if (app.finished) {
        time = *app.finished;
    } else if (app.started) {
        time = App::Clock::now() - *app.started;
    }
    auto seconds = std::chrono::duration_cast<std::chrono::seconds>(time).count();
    char buffer[32];
    std::snprintf(buffer, sizeof buffer, "%02lld:%02lld", static_cast<long long>(seconds / 60),
                  static_cast<long long>(seconds % 60));
    return buffer;
}

}  // namespace view
