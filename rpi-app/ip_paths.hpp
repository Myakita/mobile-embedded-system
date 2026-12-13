#pragma once

#include <cstddef>
#include <string>
#include <vector>

// Choice of the active IP path for one MQTT session (K-8, protocol/spec/ip-paths-v1.md, rules 1-7).
// Names are in priority order; the first one is the start. A path that goes down makes the first
// working path current; a path that comes back is taken only when nothing works. No failback.
class PathSelector
{
public:
    explicit PathSelector(std::vector<std::string> names);

    // Unknown names are ignored: they change nothing.
    void down(const std::string& name);
    void up(const std::string& name);

    // The current path name, or "ALL_PATHS_DOWN" when no path works.
    const std::string& current() const;
    bool known(const std::string& name) const;

private:
    std::size_t index_of(const std::string& name) const;
    bool has_current() const { return current_ < names_.size(); }
    void reselect();

    std::vector<std::string> names_;
    std::vector<bool> down_;
    std::size_t current_ {0}; // index into names_, or names_.size() when ALL_PATHS_DOWN
};
