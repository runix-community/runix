// What each screen shows, apart from how it is drawn: the console UI (ui.cpp)
// and the graphical one (gui.cpp) both read it, so they say the same things.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "app.hpp"

namespace view {

/// The installer's colors by meaning; each front end picks the shades.
enum class Tint {
    Accent,
    Light,
    Muted,
    Warn,
    Error,
    Blue,
    Magenta,
    Cyan,
    LightMagenta,
    LightYellow,
    LightCyan,
    Black,
};

/// The line under a screen's title, untranslated.
const char* subtitle(const App& app);

/// The wizard's steps that apply to this install, and where the current
/// screen is among them (steps.size() when it is not a wizard step).
struct Steps {
    std::vector<Screen> steps;
    std::size_t current = 0;
};
Steps steps(const App& app);

/// A piece of the disk map.
struct Segment {
    std::string label;
    /// What the bar itself shows: a role, a partition name, or "free".
    std::string short_label;
    std::string detail;
    std::uint64_t size = 0;
    Tint tint = Tint::Muted;
    bool free = false;
};

/// The disk after an automatic install.
std::vector<Segment> automatic_segments(std::uint64_t disk_size);
/// The disk as it is now, colored by the roles chosen so far.
std::vector<Segment> manual_segments(const App& app, std::uint64_t disk_size);
std::uint64_t total_size(const std::vector<Segment>& segments);
std::uint64_t disk_size(const App& app);

/// "boot" or "root" when the partition has that role, else nullptr.
const char* role(const App& app, const system_probe::Partition& partition, Tint& tint);
/// "ext4, Linux filesystem", "empty"...
std::string describe(const system_probe::Partition& partition);
std::string base_name(const std::string& path);
/// What the partitions screen says under the list.
struct Status {
    std::string text;
    Tint tint = Tint::Muted;
    bool bold = false;
};
Status partitions_status(const App& app);
/// The partition list's role column: "boot, format", "mounted"...
Status partition_tag(const App& app, const system_probe::Partition& partition);

/// What the review screen warns will be erased, translated.
std::string erase_warning(const App& app);

enum class Phase { Done, Failed, Current, Pending };
Phase phase(const App& app, std::size_t index);

/// mm:ss since the install started, or how long it took.
std::string elapsed(const App& app);

}  // namespace view
