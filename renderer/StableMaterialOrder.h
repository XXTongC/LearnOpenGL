#pragma once

#include <cstddef>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace GLframework
{
    // Group by material identity without assigning meaning to its address.
    // Each material's group appears when first seen in the stable input.
    template<class MaterialAt>
    std::vector<std::size_t> stableMaterialOrder(std::size_t count, MaterialAt materialAt)
    {
        using Key = std::remove_cvref_t<decltype(materialAt(std::size_t{}))>;
        std::unordered_map<Key, std::size_t> groups;
        std::vector<std::vector<std::size_t>> members;
        groups.reserve(count);
        members.reserve(count);
        for (std::size_t index = 0; index < count; ++index)
        {
            const auto [group, inserted] = groups.try_emplace(materialAt(index), members.size());
            if (inserted) members.emplace_back();
            members[group->second].push_back(index);
        }
        std::vector<std::size_t> order;
        order.reserve(count);
        for (const auto& memberList : members)
            order.insert(order.end(), memberList.begin(), memberList.end());
        return order;
    }
}
