#include <gtest/gtest.h>

#include <string_view>

#include "xfade/version.hpp"

TEST(Scaffold, CoreLibraryLinks) {
    EXPECT_EQ(std::string_view(xfade::version()), "0.1.0");
}
