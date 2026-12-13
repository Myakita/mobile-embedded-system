// IP path choice (K-8): every case of protocol/vectors/ip-paths/ip-paths-v1.json, fed one event at a time,
// with current() compared after each event.
#include "../ip_paths.hpp"
#include "test_util.hpp"
#include "ut.hpp"

#include <json-c/json.h>

#include <cstddef>
#include <string>
#include <vector>

namespace
{
json_object* member(json_object* item, const char* key)
{
    json_object* value = nullptr;
    return json_object_object_get_ex(item, key, &value) ? value : nullptr;
}

std::vector<std::string> strings(json_object* array)
{
    std::vector<std::string> out;
    for (std::size_t i = 0; i < json_object_array_length(array); ++i)
    {
        out.push_back(json_object_get_string(json_object_array_get_idx(array, i)));
    }
    return out;
}

// Returns false for a malformed case (missing arrays, events and selected of different length, bad event).
bool check_case(json_object* item)
{
    json_object* paths = member(item, "paths");
    json_object* events = member(item, "events");
    json_object* selected = member(item, "selected");
    if (paths == nullptr || events == nullptr || selected == nullptr)
    {
        return false;
    }
    const auto expected = strings(selected);
    if (json_object_array_length(events) != expected.size())
    {
        return false;
    }
    PathSelector selector(strings(paths));
    for (std::size_t i = 0; i < expected.size(); ++i)
    {
        json_object* event = json_object_array_get_idx(events, i);
        if (json_object_array_length(event) != 2)
        {
            return false;
        }
        const std::string action = json_object_get_string(json_object_array_get_idx(event, 0));
        const std::string path = json_object_get_string(json_object_array_get_idx(event, 1));
        if (action != "down" && action != "up")
        {
            return false;
        }
        if (action == "down")
        {
            selector.down(path);
        }
        else
        {
            selector.up(path);
        }
        CHECK_EQ(selector.current(), expected[i]);
    }
    if (ut::failures() != 0)
    {
        std::fprintf(stderr, "  in case %s\n", testutil::text(item, "name").c_str());
    }
    return true;
}

void every_case_of_the_vector_file()
{
    json_object* root = testutil::load_vectors("ip-paths/ip-paths-v1.json");
    CHECK(root != nullptr);
    if (root == nullptr)
    {
        return;
    }
    std::size_t checked = 0;
    for (std::size_t i = 0; i < json_object_array_length(root); ++i)
    {
        if (check_case(json_object_array_get_idx(root, i)))
        {
            ++checked;
        }
    }
    CHECK_EQ(checked, json_object_array_length(root));
    CHECK_EQ(json_object_array_length(root), std::size_t(9));
    json_object_put(root);
}

void known_names_only()
{
    PathSelector selector({"wifi", "lte"});
    CHECK(selector.known("wifi"));
    CHECK(selector.known("lte"));
    CHECK(!selector.known("sat"));
    CHECK(!selector.known(""));
}

// A name that is not in the list changes nothing, neither while a path works nor when all are down.
void unknown_name_changes_nothing()
{
    PathSelector working({"wifi", "lte"});
    working.down("zz");
    working.up("zz");
    CHECK_EQ(working.current(), std::string("wifi"));

    PathSelector all_down({"wifi", "lte"});
    all_down.down("wifi");
    all_down.down("lte");
    CHECK_EQ(all_down.current(), std::string("ALL_PATHS_DOWN"));
    all_down.down("zz");
    all_down.up("zz");
    CHECK_EQ(all_down.current(), std::string("ALL_PATHS_DOWN"));
}
} // namespace

int main()
{
    static const ut::Case cases[] = {
        {"every_case_of_the_vector_file", every_case_of_the_vector_file},
        {"known_names_only", known_names_only},
        {"unknown_name_changes_nothing", unknown_name_changes_nothing},
    };
    return ut::run(cases);
}
