#include "bench_position.hpp"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace
{
constexpr double Pi = 3.14159265358979323846;
constexpr double Degree = Pi / 180.0;
constexpr double EarthRadius = 6371000.0;
constexpr double KnotToMetersPerSecond = 1852.0 / 3600.0;
constexpr double HoldSeconds = 3.0;

struct Position
{
    double latitude {};
    double longitude {};
    double speed {};
    double heading {};
};

std::optional<double> number(std::string_view input)
{
    if (input.empty())
    {
        return std::nullopt;
    }
    const std::string owned(input);
    char* end = nullptr;
    const double value = std::strtod(owned.c_str(), &end);
    if (end != owned.c_str() + owned.size() || !std::isfinite(value))
    {
        return std::nullopt;
    }
    return value;
}

std::optional<double> coordinate(
    std::string_view nmea, std::string_view hemisphere, char positive, char negative, double max_degrees)
{
    const auto raw = number(nmea);
    if (!raw || *raw < 0 || hemisphere.size() != 1 ||
        (hemisphere[0] != positive && hemisphere[0] != negative))
    {
        return std::nullopt;
    }
    const double degrees = std::floor(*raw / 100);
    const double minutes = *raw - degrees * 100;
    const double value = degrees + minutes / 60;
    if (minutes >= 60 || value > max_degrees)
    {
        return std::nullopt;
    }
    return hemisphere[0] == negative ? -value : value;
}

std::vector<std::string_view> rmc_fields(std::string_view sentence)
{
    const auto tail = sentence.find('*');
    if (sentence.empty() || sentence.front() != '$' || tail == sentence.npos || tail + 3 != sentence.size())
    {
        return {};
    }
    const auto data = sentence.substr(1, tail - 1);
    unsigned checksum = 0;
    for (unsigned char ch : data)
    {
        checksum ^= ch;
    }
    unsigned transmitted = 0;
    const auto* end = sentence.data() + sentence.size();
    const auto parsed = std::from_chars(sentence.data() + tail + 1, end, transmitted, 16);
    if (parsed.ec != std::errc {} || parsed.ptr != end || transmitted != checksum)
    {
        return {};
    }
    std::vector<std::string_view> fields;
    std::size_t start = 0;
    while (start <= data.size())
    {
        const auto comma = data.find(',', start);
        fields.push_back(data.substr(start, comma == data.npos ? comma : comma - start));
        if (comma == data.npos)
        {
            break;
        }
        start = comma + 1;
    }
    return fields;
}

std::optional<Position> parse_rmc(std::string_view sentence)
{
    const auto fields = rmc_fields(sentence);
    if (fields.size() < 9 || (fields[0] != "GPRMC" && fields[0] != "GNRMC") || fields[2] != "A")
    {
        return std::nullopt;
    }
    const auto lat = coordinate(fields[3], fields[4], 'N', 'S', 89);
    const auto lon = coordinate(fields[5], fields[6], 'E', 'W', 180);
    const auto speed = number(fields[7]);
    const auto heading = number(fields[8]);
    if (!lat || !lon || !speed || !heading || *speed < 0 || *speed > 1000 || *heading < 0 || *heading >= 360)
    {
        return std::nullopt;
    }
    return Position {*lat, *lon, *speed * KnotToMetersPerSecond, *heading};
}

class Replay
{
public:
    bool process(const std::string& line)
    {
        std::istringstream input(line);
        double time = 0;
        double acceleration = 0;
        double yaw_rate = 0;
        std::string sentence;
        if (!(input >> time >> acceleration >> yaw_rate >> sentence) || !(input >> std::ws).eof() ||
            !std::isfinite(time) || !std::isfinite(acceleration) || !std::isfinite(yaw_rate) ||
            std::abs(acceleration) > 100 || std::abs(yaw_rate) > 720 || time < 0 ||
            (previous_ && time <= *previous_))
        {
            return false;
        }
        const auto fix = parse_rmc(sentence);
        if (fix)
        {
            position_ = *fix;
            last_fix_ = time;
            emit(time, "GNSS");
        }
        else if (position_ && time - last_fix_ <= HoldSeconds)
        {
            advance(time - *previous_, acceleration, yaw_rate);
            emit(time, "IMU");
        }
        else
        {
            position_.reset();
            std::printf("%.3f UNKNOWN\n", time);
        }
        previous_ = time;
        return true;
    }

private:
    void advance(double elapsed, double acceleration, double yaw_rate)
    {
        auto& current = *position_;
        const double next_speed = std::fmax(0, current.speed + acceleration * elapsed);
        const double distance = (current.speed + next_speed) * elapsed / 2;
        const double midpoint_heading = (current.heading + yaw_rate * elapsed / 2) * Degree;
        const double current_latitude = current.latitude * Degree;
        current.latitude += distance * std::cos(midpoint_heading) / (EarthRadius * Degree);
        current.longitude +=
            distance * std::sin(midpoint_heading) / (EarthRadius * Degree * std::cos(current_latitude));
        current.speed = next_speed;
        current.heading = std::fmod(current.heading + yaw_rate * elapsed, 360.0);
        if (current.heading < 0)
        {
            current.heading += 360.0;
        }
    }

    void emit(double time, const char* quality) const
    {
        std::printf("%.3f %s %.8f %.8f %.3f\n",
                    time,
                    quality,
                    position_->latitude,
                    position_->longitude,
                    position_->heading);
    }

    std::optional<Position> position_;
    std::optional<double> previous_;
    double last_fix_ {};
};
} // namespace

int replay_bench_position(const char* fixture_path)
{
    std::ifstream input(fixture_path);
    Replay replay;
    std::string line;
    unsigned line_number = 0;
    while (std::getline(input, line))
    {
        ++line_number;
        if (line.empty() || line[0] == '#')
        {
            continue;
        }
        if (!replay.process(line))
        {
            std::fprintf(stderr, "edge bench: invalid position fixture at line %u\n", line_number);
            return 1;
        }
    }
    return input.eof() && line_number != 0 ? 0 : 1;
}
