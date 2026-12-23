#include "renderer/StableMaterialOrder.h"

#include <array>
#include <iostream>
#include <vector>

int main()
{
    const std::array<int, 3> materials{ 0, 1, 2 };
    const std::array<const int*, 7> first{
        &materials[2], &materials[0], &materials[2], nullptr,
        &materials[1], &materials[0], nullptr
    };
    // Reverse the address rank of the identities while preserving their
    // logical first-encounter order and sharing pattern.
    const std::array<const int*, 7> second{
        &materials[0], &materials[2], &materials[0], nullptr,
        &materials[1], &materials[2], nullptr
    };
    const std::vector<std::size_t> expected{ 0, 2, 1, 5, 3, 6, 4 };
    auto grouped = [](const auto& input)
    {
        return GLframework::stableMaterialOrder(input.size(), [&](std::size_t i) { return input[i]; });
    };
    if (grouped(first) != expected || grouped(second) != expected ||
        !GLframework::stableMaterialOrder(0, [&](std::size_t i) { return first[i]; }).empty())
        return 1;
    std::cout << "Stable material grouping passed\n";
}
