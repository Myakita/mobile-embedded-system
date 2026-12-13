#include "ip_paths.hpp"

#include <algorithm>
#include <utility>

namespace
{
const std::string ALL_PATHS_DOWN_NAME = "ALL_PATHS_DOWN";
} // namespace

PathSelector::PathSelector(std::vector<std::string> names)
    : names_(std::move(names)),
      down_(names_.size(), false)
{
}

void PathSelector::down(const std::string& name)
{
    const std::size_t index = index_of(name);
    if (index == names_.size())
    {
        return;
    }
    down_[index] = true;
    if (current_ == index)
    {
        reselect();
    }
}

void PathSelector::up(const std::string& name)
{
    const std::size_t index = index_of(name);
    if (index == names_.size())
    {
        return;
    }
    down_[index] = false;
    if (!has_current())
    {
        reselect();
    }
}

const std::string& PathSelector::current() const
{
    return has_current() ? names_[current_] : ALL_PATHS_DOWN_NAME;
}

bool PathSelector::known(const std::string& name) const { return index_of(name) != names_.size(); }

std::size_t PathSelector::index_of(const std::string& name) const
{
    const auto found = std::find(names_.begin(), names_.end(), name);
    return static_cast<std::size_t>(found - names_.begin());
}

void PathSelector::reselect()
{
    for (std::size_t i = 0; i < names_.size(); ++i)
    {
        if (!down_[i])
        {
            current_ = i;
            return;
        }
    }
    current_ = names_.size();
}
