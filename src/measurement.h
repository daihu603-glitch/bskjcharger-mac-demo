#pragma once

#include <array>
#include <cmath>
#include <optional>
#include <utility>

struct Measurement {
    double elapsed = 0;
    std::array<double, 4> value{};
};

inline Measurement demoMeasurement(double time,
    const std::optional<std::pair<double, double>> &input = std::nullopt)
{
    const auto voltage = input ? input->first : 20.072 + .026 * std::sin(time * .24) + .008 * std::cos(time * 1.3);
    const auto current = input ? input->second : 3.002 + .048 * std::sin(time * .15) + .009 * std::cos(time * .92);
    return {time, {voltage, current, voltage * current, 40.8 + .4 * std::sin(time * .07)}};
}
